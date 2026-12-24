/**
 * Distributed actor runtime: node protocol codecs, the stream transport
 * (multi-peer, handshake checks, liveness), named send / remote whereis,
 * hash maps on the wire, and a node in a separate etai process.
 */

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nng/nng.h>

#include "eta/nng/wire_format.h"
#include "eta/runtime/actor/actor_system.h"
#include "eta/runtime/actor/node_protocol.h"
#include "eta/runtime/actor/node_transport.h"
#include "eta/runtime/factory.h"
#include "eta/runtime/hash_table_ops.h"
#include "eta/runtime/memory/heap.h"
#include "eta/runtime/memory/intern_table.h"
#include "eta/runtime/nanbox.h"

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#ifndef ETA_ETAI_PATH
#define ETA_ETAI_PATH ""
#endif
#ifndef ETA_STDLIB_DIR
#define ETA_STDLIB_DIR ""
#endif

namespace fs = std::filesystem;

namespace {

using eta::runtime::actor::ActorSystem;
using eta::runtime::actor::NodeTransport;
using eta::runtime::memory::heap::Heap;
using eta::runtime::memory::heap::ObjectKind;
using eta::runtime::memory::intern::InternTable;
using eta::runtime::nanbox::LispVal;
using eta::runtime::types::Pid;
namespace proto = eta::runtime::actor::protocol;
namespace factory = eta::runtime::memory::factory;
namespace ops = eta::runtime::nanbox::ops;
namespace hash_table = eta::runtime::hash_table;

constexpr auto kLoopback = "tcp://127.0.0.1:0";

template <typename Predicate>
[[nodiscard]] bool wait_until(
    Predicate&& predicate,
    std::chrono::milliseconds timeout = std::chrono::milliseconds(3000)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return predicate();
}

[[nodiscard]] bool contains(std::string_view text, std::string_view needle) {
    return text.find(needle) != std::string_view::npos;
}

[[nodiscard]] Pid make_pid(std::uint64_t node, std::uint64_t actor, std::uint32_t incarnation) {
    return Pid{.node_id = node, .actor_id = actor, .incarnation = incarnation};
}

[[nodiscard]] bool same_pid(const Pid& a, const Pid& b) {
    return a.node_id == b.node_id && a.actor_id == b.actor_id && a.incarnation == b.incarnation;
}

struct Codec {
    Heap heap{4u * 1024u * 1024u};
    InternTable intern{};

    [[nodiscard]] std::vector<std::uint8_t> encode(LispVal value) {
        auto bytes = eta::nng::serialize_binary_strict(value, heap, intern);
        BOOST_REQUIRE_MESSAGE(bytes.has_value(), "serialize failed");
        return std::move(*bytes);
    }

    [[nodiscard]] std::vector<std::uint8_t> fixnum(std::int64_t v) {
        auto value = factory::make_fixnum(heap, v);
        BOOST_REQUIRE(value.has_value());
        return encode(*value);
    }

    [[nodiscard]] LispVal symbol(std::string_view name) {
        auto value = factory::make_symbol(intern, std::string(name));
        BOOST_REQUIRE(value.has_value());
        return *value;
    }

    [[nodiscard]] LispVal list(std::initializer_list<LispVal> items) {
        LispVal out = eta::runtime::nanbox::Nil;
        std::vector<LispVal> values(items);
        for (auto it = values.rbegin(); it != values.rend(); ++it) {
            auto cell = factory::make_cons(heap, *it, out);
            BOOST_REQUIRE(cell.has_value());
            out = *cell;
        }
        return out;
    }

    [[nodiscard]] std::optional<std::int64_t> as_fixnum(std::span<const std::uint8_t> payload) {
        auto decoded = eta::nng::deserialize_binary(payload, heap, intern);
        if (!decoded.has_value()) return std::nullopt;
        auto value = ops::decode<std::int64_t>(*decoded);
        if (!value.has_value()) return std::nullopt;
        return *value;
    }

    [[nodiscard]] std::optional<std::string> symbol_name(LispVal value) {
        if (!ops::is_boxed(value) || ops::tag(value) != eta::runtime::nanbox::Tag::Symbol) return std::nullopt;
        auto text = intern.get_string(ops::payload(value));
        if (!text.has_value()) return std::nullopt;
        return std::string(*text);
    }

    [[nodiscard]] std::vector<LispVal> list_items(LispVal value) {
        std::vector<LispVal> out;
        while (ops::is_boxed(value) && ops::tag(value) == eta::runtime::nanbox::Tag::HeapObject) {
            auto* cell = heap.try_get_as<ObjectKind::Cons, eta::runtime::types::Cons>(ops::payload(value));
            if (!cell) break;
            out.push_back(cell->car);
            value = cell->cdr;
        }
        return out;
    }
};

/// Two configured systems, each with a main-thread actor.
struct NodePair {
    ActorSystem server{};
    ActorSystem client{};
    Pid server_pid{};
    Pid client_pid{};
    std::string endpoint{};

    explicit NodePair(const std::string& cookie = "pair-cookie") {
        auto s = server.register_current_thread_actor();
        auto c = client.register_current_thread_actor();
        BOOST_REQUIRE(s.has_value());
        BOOST_REQUIRE(c.has_value());
        server_pid = *s;
        client_pid = *c;
        std::string error;
        BOOST_REQUIRE(server.configure_node("eta@server", cookie, &error));
        BOOST_REQUIRE(client.configure_node("eta@client", cookie, &error));
        BOOST_REQUIRE_MESSAGE(server.node_listen(kLoopback, &error, &endpoint), error);
    }

    void connect() {
        std::string error;
        BOOST_REQUIRE_MESSAGE(client.node_connect(endpoint, &error), error);
        BOOST_REQUIRE(wait_until([&] {
            return server.connected_nodes().size() == 1u && client.connected_nodes().size() == 1u;
        }));
    }
};

/// A hand-driven peer on an nng byte stream, for protocol-level tests.
class RawPeer {
public:
    RawPeer() = default;
    RawPeer(const RawPeer&) = delete;
    RawPeer& operator=(const RawPeer&) = delete;
    ~RawPeer() {
        close();
        if (aio_) nng_aio_free(aio_);
        if (stream_) nng_stream_free(stream_);
    }

    [[nodiscard]] bool dial(const std::string& endpoint) {
        if (nng_aio_alloc(&aio_, nullptr, nullptr) != 0) return false;
        nng_stream_dialer* dialer = nullptr;
        if (nng_stream_dialer_alloc(&dialer, endpoint.c_str()) != 0) return false;
        nng_aio_set_timeout(aio_, 3000);
        nng_stream_dialer_dial(dialer, aio_);
        nng_aio_wait(aio_);
        const int rv = nng_aio_result(aio_);
        if (rv == 0) stream_ = static_cast<nng_stream*>(nng_aio_get_output(aio_, 0));
        nng_stream_dialer_free(dialer);
        return rv == 0 && stream_ != nullptr;
    }

    [[nodiscard]] bool write_frame(const std::vector<std::uint8_t>& frame) {
        std::vector<std::uint8_t> bytes;
        const auto size = static_cast<std::uint32_t>(frame.size());
        for (int shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<std::uint8_t>((size >> shift) & 0xffu));
        bytes.insert(bytes.end(), frame.begin(), frame.end());
        return io(bytes.data(), bytes.size(), /*send=*/true, 3000);
    }

    /// Next frame that is not a Tick, or nullopt on timeout / close.
    [[nodiscard]] std::optional<std::vector<std::uint8_t>> read_frame(int timeout_ms = 3000) {
        for (;;) {
            std::uint8_t prefix[4];
            if (!io(prefix, 4, /*send=*/false, timeout_ms)) return std::nullopt;
            const std::uint32_t size = prefix[0] | (prefix[1] << 8u) | (prefix[2] << 16u)
                | (static_cast<std::uint32_t>(prefix[3]) << 24u);
            std::vector<std::uint8_t> frame(size);
            if (size > 0 && !io(frame.data(), size, /*send=*/false, timeout_ms)) return std::nullopt;
            if (proto::peek_frame_type(frame) != proto::FrameType::Tick) return frame;
        }
    }

    /// Send Hello and return the HelloAck.
    [[nodiscard]] std::optional<proto::HelloAck> handshake(proto::Hello hello) {
        if (!write_frame(proto::encode(hello))) return std::nullopt;
        auto frame = read_frame();
        if (!frame) return std::nullopt;
        return proto::decode_hello_ack(*frame);
    }

    void close() {
        if (stream_ && !closed_) {
            closed_ = true;
            nng_stream_close(stream_);
        }
    }

private:
    [[nodiscard]] bool io(std::uint8_t* data, std::size_t size, bool send, int timeout_ms) {
        std::size_t done = 0;
        while (done < size) {
            nng_iov iov{};
            iov.iov_buf = data + done;
            iov.iov_len = size - done;
            if (nng_aio_set_iov(aio_, 1, &iov) != 0) return false;
            nng_aio_set_timeout(aio_, timeout_ms);
            if (send) {
                nng_stream_send(stream_, aio_);
            } else {
                nng_stream_recv(stream_, aio_);
            }
            nng_aio_wait(aio_);
            if (nng_aio_result(aio_) != 0) return false;
            const auto count = nng_aio_count(aio_);
            if (count == 0) return false;
            done += count;
        }
        return true;
    }

    nng_stream* stream_{nullptr};
    nng_aio* aio_{nullptr};
    bool closed_{false};
};

[[nodiscard]] proto::Hello valid_hello(std::string name, std::string cookie, std::uint64_t node_id = 0xabcdef01ULL) {
    proto::Hello hello;
    hello.feature_flags = proto::kFeaturesSupported;
    hello.node_id = node_id;
    hello.node_name = std::move(name);
    hello.cookie = std::move(cookie);
    hello.runtime_version = NodeTransport::runtime_version();
    return hello;
}

/// Receive messages until one of @p kind arrives (others are skipped).
[[nodiscard]] std::optional<ActorSystem::Message> receive_kind(
    ActorSystem& system,
    const Pid& pid,
    ActorSystem::Message::Kind kind,
    std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (left.count() <= 0) return std::nullopt;
        auto message = system.receive(pid, left);
        if (!message.has_value()) return std::nullopt;
        if (message->kind == kind) return message;
    }
}

} // namespace

BOOST_AUTO_TEST_SUITE(actor_distribution_tests)

// ---------------------------------------------------------------------------
// Node identity
// ---------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(node_ids_are_random_nonzero_and_distinct) {
    std::set<std::uint64_t> ids;
    bool any_large = false;
    for (int i = 0; i < 16; ++i) {
        ActorSystem system;
        const auto id = system.local_node_id();
        BOOST_TEST(id != 0u);
        // Fits an immediate fixnum, so Eta code sees a plain non-negative integer.
        BOOST_TEST(id < (std::uint64_t{1} << 46));
        any_large = any_large || id > 0xffffffffULL;
        ids.insert(id);
    }
    BOOST_TEST(ids.size() == 16u);
    // A per-process counter would give 1, 2, 3, ...: ids must not collide across processes.
    BOOST_TEST(any_large);
}

BOOST_AUTO_TEST_CASE(node_id_for_testing_is_used_and_names_default_from_it) {
    ActorSystem system(ActorSystem::NodeIdForTesting{0x1234u});
    BOOST_TEST(system.local_node_id() == 0x1234u);
    BOOST_TEST(system.node_name() == "eta@node-1234");
    auto pid = system.register_current_thread_actor();
    BOOST_REQUIRE(pid.has_value());
    BOOST_TEST(pid->node_id == 0x1234u);
}

// ---------------------------------------------------------------------------
// Protocol codecs
// ---------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(protocol_frames_round_trip) {
    const auto a = make_pid(0x1111222233334444ULL, 7, 3);
    const auto b = make_pid(0x5555666677778888ULL, 9, 1);

    auto hello = valid_hello("eta@x", "secret", 42);
    hello.fingerprint = "lock-abc";
    hello.tick_ms = 250;
    auto hello_back = proto::decode_hello(proto::encode(hello));
    BOOST_REQUIRE(hello_back.has_value());
    BOOST_TEST(hello_back->feature_flags == proto::kFeaturesSupported);
    BOOST_TEST(hello_back->node_id == 42u);
    BOOST_TEST(hello_back->tick_ms == 250u);
    BOOST_TEST(hello_back->node_name == "eta@x");
    BOOST_TEST(hello_back->cookie == "secret");
    BOOST_TEST(hello_back->runtime_version == NodeTransport::runtime_version());
    BOOST_TEST(hello_back->fingerprint == "lock-abc");

    proto::HelloAck ack;
    ack.feature_flags = proto::kFeaturesSupported;
    ack.status = proto::HandshakeStatus::DuplicateNode;
    ack.node_id = 99;
    ack.tick_ms = 1000;
    ack.node_name = "eta@y";
    ack.runtime_version = "1.2.3";
    ack.fingerprint = "fp";
    ack.detail = "why";
    auto ack_back = proto::decode_hello_ack(proto::encode(ack));
    BOOST_REQUIRE(ack_back.has_value());
    BOOST_TEST(static_cast<int>(ack_back->status) == static_cast<int>(proto::HandshakeStatus::DuplicateNode));
    BOOST_TEST(ack_back->node_id == 99u);
    BOOST_TEST(ack_back->tick_ms == 1000u);
    BOOST_TEST(ack_back->node_name == "eta@y");
    BOOST_TEST(ack_back->runtime_version == "1.2.3");
    BOOST_TEST(ack_back->fingerprint == "fp");
    BOOST_TEST(ack_back->detail == "why");

    proto::ActorMessage message;
    message.feature_flags = proto::kFeatureRemoteSend;
    message.from = a;
    message.to = b;
    message.payload = {1, 2, 3, 0, 255};
    auto message_back = proto::decode_actor_message(proto::encode(message));
    BOOST_REQUIRE(message_back.has_value());
    BOOST_TEST(same_pid(message_back->from, a));
    BOOST_TEST(same_pid(message_back->to, b));
    BOOST_TEST(message_back->payload == message.payload);

    proto::MonitorControl control;
    control.monitor_ref = 77;
    control.watcher = a;
    control.target = b;
    for (auto type : {proto::FrameType::MonitorRequest, proto::FrameType::DemonitorRequest}) {
        auto control_back = proto::decode_monitor_control(proto::encode(type, control), type);
        BOOST_REQUIRE(control_back.has_value());
        BOOST_TEST(control_back->monitor_ref == 77u);
        BOOST_TEST(same_pid(control_back->watcher, a));
        BOOST_TEST(same_pid(control_back->target, b));
    }
    // A monitor request is not a demonitor request.
    BOOST_TEST(!proto::decode_monitor_control(
        proto::encode(proto::FrameType::MonitorRequest, control), proto::FrameType::DemonitorRequest).has_value());

    proto::Down down;
    down.monitor_ref = 5;
    down.watcher = a;
    down.target = b;
    down.reason_kind = 6;
    down.reason_payload = {9, 8, 7};
    auto down_back = proto::decode_down(proto::encode(down));
    BOOST_REQUIRE(down_back.has_value());
    BOOST_TEST(down_back->monitor_ref == 5u);
    BOOST_TEST(down_back->reason_kind == 6u);
    BOOST_TEST(down_back->reason_payload == down.reason_payload);

    proto::NamedMessage named;
    named.from = a;
    named.name = "eta_node_agent";
    named.payload = {4, 5};
    auto named_back = proto::decode_named_message(proto::encode(named));
    BOOST_REQUIRE(named_back.has_value());
    BOOST_TEST(same_pid(named_back->from, a));
    BOOST_TEST(named_back->name == "eta_node_agent");
    BOOST_TEST(named_back->payload == named.payload);

    proto::WhereisRequest request;
    request.request_id = 0xfedcba9876543210ULL;
    request.name = "svc";
    auto request_back = proto::decode_whereis_request(proto::encode(request));
    BOOST_REQUIRE(request_back.has_value());
    BOOST_TEST(request_back->request_id == request.request_id);
    BOOST_TEST(request_back->name == "svc");

    proto::WhereisReply reply;
    reply.request_id = 12;
    reply.found = true;
    reply.pid = b;
    auto reply_back = proto::decode_whereis_reply(proto::encode(reply));
    BOOST_REQUIRE(reply_back.has_value());
    BOOST_TEST(reply_back->found);
    BOOST_TEST(same_pid(reply_back->pid, b));
    reply.found = false;
    auto not_found = proto::decode_whereis_reply(proto::encode(reply));
    BOOST_REQUIRE(not_found.has_value());
    BOOST_TEST(!not_found->found);

    const auto tick = proto::encode_tick(proto::kFeatureTick);
    BOOST_TEST(proto::decode_tick(tick));
    const auto tick_type = proto::peek_frame_type(tick);
    BOOST_REQUIRE(tick_type.has_value());
    BOOST_TEST(static_cast<int>(*tick_type) == static_cast<int>(proto::FrameType::Tick));
}

BOOST_AUTO_TEST_CASE(protocol_rejects_truncated_trailing_and_mistyped_frames) {
    proto::NamedMessage named;
    named.from = make_pid(1, 2, 3);
    named.name = "svc";
    named.payload = {1, 2, 3, 4};
    const auto frame = proto::encode(named);

    for (std::size_t n = 0; n < frame.size(); ++n) {
        std::span<const std::uint8_t> prefix(frame.data(), n);
        BOOST_TEST(!proto::decode_named_message(prefix).has_value(), "prefix of length " << n << " decoded");
    }
    auto trailing = frame;
    trailing.push_back(0);
    BOOST_TEST(!proto::decode_named_message(trailing).has_value());

    // Right body, wrong type.
    BOOST_TEST(!proto::decode_actor_message(frame).has_value());
    BOOST_TEST(!proto::decode_hello(frame).has_value());

    // Another protocol version is not readable.
    auto other_version = proto::encode(valid_hello("eta@x", "c"));
    other_version[0] = static_cast<std::uint8_t>(proto::kProtocolVersion + 1);
    BOOST_TEST(!proto::decode_hello(other_version).has_value());

    const auto hello = proto::encode(valid_hello("eta@x", "c"));
    for (std::size_t n = 0; n < hello.size(); ++n) {
        BOOST_TEST(!proto::decode_hello(std::span<const std::uint8_t>(hello.data(), n)).has_value());
    }
    BOOST_TEST(!proto::peek_frame_type(std::span<const std::uint8_t>()).has_value());
}

BOOST_AUTO_TEST_CASE(protocol_release_and_cookie_comparison) {
    BOOST_TEST(proto::release_of("v0.2.0") == "0.2.0");
    BOOST_TEST(proto::release_of("0.2.0") == "0.2.0");
    BOOST_TEST(proto::release_of("v0.2.0-14-gabc123-dirty") == "0.2.0");
    BOOST_TEST(proto::release_of("v0.2.0-14-gabc123") == proto::release_of("v0.2.0"));
    BOOST_TEST(proto::release_of("v0.3.0") != proto::release_of("v0.2.0"));

    BOOST_TEST(proto::constant_time_equal("abc", "abc"));
    BOOST_TEST(!proto::constant_time_equal("abc", "abd"));
    BOOST_TEST(!proto::constant_time_equal("abc", "abcd"));
    BOOST_TEST(proto::constant_time_equal("", ""));
}

// ---------------------------------------------------------------------------
// Endpoints
// ---------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(listen_on_port_zero_reports_the_bound_endpoint) {
    ActorSystem system;
    std::string error;
    BOOST_REQUIRE(system.configure_node("eta@listener", "c", &error));
    std::string first;
    std::string second;
    BOOST_REQUIRE_MESSAGE(system.node_listen(kLoopback, &error, &first), error);
    BOOST_REQUIRE_MESSAGE(system.node_listen(kLoopback, &error, &second), error);
    BOOST_TEST(first.rfind("tcp://127.0.0.1:", 0) == 0u);
    BOOST_TEST(first != "tcp://127.0.0.1:0");
    BOOST_TEST(first != second);
    const auto endpoints = system.node_listen_endpoints();
    BOOST_TEST(endpoints.size() == 2u);
    BOOST_TEST((std::find(endpoints.begin(), endpoints.end(), first) != endpoints.end()));
}

BOOST_AUTO_TEST_CASE(endpoint_policy_rejects_unsupported_and_insecure_endpoints) {
    ActorSystem system;
    std::string error;
    BOOST_REQUIRE(system.configure_node("eta@policy", "c", &error));

    BOOST_TEST(!system.node_listen("inproc://x", &error));
    BOOST_TEST(contains(error, "inproc"));
    // tls+tcp needs this node's certificate, key and CA, beyond loopback too.
    BOOST_TEST(!system.node_listen("tls+tcp://127.0.0.1:0", &error));
    BOOST_TEST(contains(error, "'tls-cert"));
    BOOST_TEST(!system.node_connect("tls+tcp://192.0.2.1:9", &error));
    BOOST_TEST(contains(error, "'tls-cert"));
    BOOST_TEST(!system.node_listen("udp://127.0.0.1:0", &error));
    BOOST_TEST(!system.node_listen("tcp://127.0.0.1", &error));
    BOOST_TEST(!system.node_listen("127.0.0.1:9000", &error));

    // Plain tcp beyond loopback: refused before any network activity.
    BOOST_TEST(!system.node_listen("tcp://0.0.0.0:0", &error));
    BOOST_TEST(contains(error, "insecure"));
    BOOST_TEST(!system.node_connect("tcp://192.0.2.1:9", &error));
    BOOST_TEST(contains(error, "insecure"));

    NodeTransport::Settings settings;
    settings.allow_insecure_remote = true;
    system.apply_node_settings(settings);
    std::string bound;
    BOOST_TEST(system.node_listen("tcp://0.0.0.0:0", &error, &bound), error);
    BOOST_TEST(bound.rfind("tcp://0.0.0.0:", 0) == 0u);
}

BOOST_AUTO_TEST_CASE(connect_to_a_closed_port_fails_with_a_message) {
    ActorSystem system;
    std::string error;
    BOOST_REQUIRE(system.configure_node("eta@lonely", "c", &error));
    BOOST_TEST(!system.node_connect("tcp://127.0.0.1:1", &error));
    BOOST_TEST(!error.empty());
}

// ---------------------------------------------------------------------------
// TLS (fixtures/tls: a test CA and node certificates for 127.0.0.1)
// ---------------------------------------------------------------------------

namespace {

[[nodiscard]] NodeTransport::Settings tls_settings(std::string_view name, std::string_view ca = "ca.pem") {
    const fs::path dir = fs::path(ETA_TEST_FIXTURES_DIR) / "tls";
    NodeTransport::Settings settings;
    settings.tls_cert_file = (dir / (std::string(name) + ".pem")).string();
    settings.tls_key_file = (dir / (std::string(name) + ".key")).string();
    settings.tls_ca_file = (dir / ca).string();
    return settings;
}

}  // namespace

BOOST_AUTO_TEST_CASE(nodes_with_certificates_from_one_ca_talk_over_tls) {
    NodePair pair;
    pair.server.apply_node_settings(tls_settings("node"));
    pair.client.apply_node_settings(tls_settings("node"));
    std::string error;
    std::string endpoint;
    BOOST_REQUIRE_MESSAGE(pair.server.node_listen("tls+tcp://127.0.0.1:0", &error, &endpoint), error);
    BOOST_TEST(endpoint.rfind("tls+tcp://127.0.0.1:", 0) == 0u);
    BOOST_REQUIRE_MESSAGE(pair.client.node_connect(endpoint, &error), error);
    BOOST_REQUIRE(wait_until([&] {
        return pair.server.connected_nodes().size() == 1u && pair.client.connected_nodes().size() == 1u;
    }));

    Codec codec;
    BOOST_TEST(static_cast<int>(pair.client.send_checked(pair.server_pid, codec.fixnum(41)))
               == static_cast<int>(ActorSystem::SendStatus::Delivered));
    auto there = pair.server.receive(pair.server_pid, std::chrono::milliseconds(3000));
    BOOST_REQUIRE(there.has_value());
    BOOST_TEST((codec.as_fixnum(there->payload) == 41));
    BOOST_TEST(static_cast<int>(pair.server.send_checked(pair.client_pid, codec.fixnum(42)))
               == static_cast<int>(ActorSystem::SendStatus::Delivered));
    auto back = pair.client.receive(pair.client_pid, std::chrono::milliseconds(3000));
    BOOST_REQUIRE(back.has_value());
    BOOST_TEST((codec.as_fixnum(back->payload) == 42));
}

BOOST_AUTO_TEST_CASE(a_tls_node_refuses_a_peer_whose_certificate_is_from_another_ca) {
    // The client's certificate is from another CA: the server refuses it.
    {
        NodePair pair;
        pair.server.apply_node_settings(tls_settings("node"));
        pair.client.apply_node_settings(tls_settings("other"));
        std::string error;
        std::string endpoint;
        BOOST_REQUIRE_MESSAGE(pair.server.node_listen("tls+tcp://127.0.0.1:0", &error, &endpoint), error);
        BOOST_TEST(!pair.client.node_connect(endpoint, &error));
        BOOST_TEST(pair.server.connected_nodes().empty());
        BOOST_TEST(pair.client.connected_nodes().empty());
    }
    // The server's certificate is from another CA: the client refuses it.
    {
        NodePair pair;
        pair.server.apply_node_settings(tls_settings("other"));
        pair.client.apply_node_settings(tls_settings("node"));
        std::string error;
        std::string endpoint;
        BOOST_REQUIRE_MESSAGE(pair.server.node_listen("tls+tcp://127.0.0.1:0", &error, &endpoint), error);
        BOOST_TEST(!pair.client.node_connect(endpoint, &error));
        BOOST_TEST(pair.server.connected_nodes().empty());
        BOOST_TEST(pair.client.connected_nodes().empty());
    }
}

BOOST_AUTO_TEST_CASE(a_plain_tcp_peer_cannot_join_a_tls_listener) {
    NodePair pair;
    pair.server.apply_node_settings(tls_settings("node"));
    std::string error;
    std::string endpoint;
    BOOST_REQUIRE_MESSAGE(pair.server.node_listen("tls+tcp://127.0.0.1:0", &error, &endpoint), error);
    const std::string plain = "tcp://" + endpoint.substr(std::string_view("tls+tcp://").size());
    BOOST_TEST(!pair.client.node_connect(plain, &error));
    BOOST_TEST(pair.server.connected_nodes().empty());
}

BOOST_AUTO_TEST_CASE(a_missing_tls_file_is_named_in_the_error) {
    NodePair pair;
    auto settings = tls_settings("node");
    settings.tls_key_file = (fs::path(ETA_TEST_FIXTURES_DIR) / "tls" / "missing.key").string();
    pair.server.apply_node_settings(settings);
    std::string error;
    BOOST_TEST(!pair.server.node_listen("tls+tcp://127.0.0.1:0", &error));
    BOOST_TEST(contains(error, "missing.key"));
}

// ---------------------------------------------------------------------------
// Multi-peer routing
// ---------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(three_node_mesh_routes_between_every_pair) {
    ActorSystem a;
    ActorSystem b;
    ActorSystem c;
    auto pa = a.register_current_thread_actor();
    auto pb = b.register_current_thread_actor();
    auto pc = c.register_current_thread_actor();
    BOOST_REQUIRE(pa && pb && pc);

    std::string error;
    BOOST_REQUIRE(a.configure_node("eta@a", "mesh", &error));
    BOOST_REQUIRE(b.configure_node("eta@b", "mesh", &error));
    BOOST_REQUIRE(c.configure_node("eta@c", "mesh", &error));

    std::string a_endpoint;
    std::string b_endpoint;
    BOOST_REQUIRE_MESSAGE(a.node_listen(kLoopback, &error, &a_endpoint), error);
    BOOST_REQUIRE_MESSAGE(b.node_listen(kLoopback, &error, &b_endpoint), error);
    BOOST_REQUIRE_MESSAGE(b.node_connect(a_endpoint, &error), error);
    BOOST_REQUIRE_MESSAGE(c.node_connect(a_endpoint, &error), error);
    BOOST_REQUIRE_MESSAGE(c.node_connect(b_endpoint, &error), error);

    BOOST_REQUIRE(wait_until([&] {
        return a.connected_nodes().size() == 2u && b.connected_nodes().size() == 2u
            && c.connected_nodes().size() == 2u;
    }));

    Codec codec;
    struct Route {
        ActorSystem* from;
        ActorSystem* to;
        Pid to_pid;
        std::int64_t value;
    };
    const std::vector<Route> routes{
        {&a, &b, *pb, 1}, {&b, &a, *pa, 2}, {&a, &c, *pc, 3},
        {&c, &a, *pa, 4}, {&b, &c, *pc, 5}, {&c, &b, *pb, 6}};
    for (const auto& route : routes) {
        const auto status = route.from->send_checked(route.to_pid, codec.fixnum(route.value));
        BOOST_TEST(static_cast<int>(status) == static_cast<int>(ActorSystem::SendStatus::Delivered));
        auto message = route.to->receive(route.to_pid, std::chrono::milliseconds(3000));
        BOOST_REQUIRE(message.has_value());
        BOOST_TEST((codec.as_fixnum(message->payload) == route.value));
    }

    // Losing one peer leaves the others connected.
    BOOST_TEST(c.disconnect_node("eta@a"));
    BOOST_TEST(wait_until([&] { return a.connected_nodes().size() == 1u && c.connected_nodes().size() == 1u; }));
    BOOST_TEST(b.connected_nodes().size() == 2u);
    const auto status = c.send_checked(*pb, codec.fixnum(7));
    BOOST_TEST(static_cast<int>(status) == static_cast<int>(ActorSystem::SendStatus::Delivered));
    auto still = b.receive(*pb, std::chrono::milliseconds(3000));
    BOOST_REQUIRE(still.has_value());
    BOOST_TEST((codec.as_fixnum(still->payload) == 7));

    const auto no_route = c.send_checked(*pa, codec.fixnum(8));
    BOOST_TEST(static_cast<int>(no_route) == static_cast<int>(ActorSystem::SendStatus::NoRoute));
}

BOOST_AUTO_TEST_CASE(many_concurrent_senders_over_one_link_deliver_everything) {
    NodePair pair;
    pair.connect();
    constexpr int kThreads = 4;
    constexpr int kPerThread = 250;
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&pair, t] {
            Codec codec;
            for (int i = 0; i < kPerThread; ++i) {
                (void)pair.client.send_checked(pair.server_pid, codec.fixnum(t * kPerThread + i));
            }
        });
    }
    for (auto& thread : threads) thread.join();

    Codec codec;
    std::set<std::int64_t> seen;
    for (int i = 0; i < kThreads * kPerThread; ++i) {
        auto message = pair.server.receive(pair.server_pid, std::chrono::milliseconds(5000));
        BOOST_REQUIRE(message.has_value());
        auto value = codec.as_fixnum(message->payload);
        BOOST_REQUIRE(value.has_value());
        seen.insert(*value);
    }
    BOOST_TEST(seen.size() == static_cast<std::size_t>(kThreads * kPerThread));
}

BOOST_AUTO_TEST_CASE(a_peer_that_stops_reading_never_holds_up_a_sender) {
    NodePair pair;
    NodeTransport::Settings settings;
    settings.max_send_queue_bytes = 256u * 1024u;
    pair.server.apply_node_settings(settings);

    // A peer that completes the handshake, then never reads again.
    RawPeer stalled;
    BOOST_REQUIRE(stalled.dial(pair.endpoint));
    auto ack = stalled.handshake(valid_hello("eta@stalled", "pair-cookie"));
    BOOST_REQUIRE(ack.has_value());
    BOOST_REQUIRE(static_cast<int>(ack->status) == static_cast<int>(proto::HandshakeStatus::Ok));
    BOOST_REQUIRE(wait_until([&] { return pair.server.connected_nodes().size() == 1u; }));
    const Pid remote{.node_id = 0xabcdef01ULL, .actor_id = 1, .incarnation = 1};

    // Once the socket buffers are full, the queue fills and sends are
    // refused: no send waits for the peer.
    const std::vector<std::uint8_t> payload(64u * 1024u, 0x5a);
    bool refused = false;
    auto slowest = std::chrono::steady_clock::duration::zero();
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < 4000 && !refused; ++i) {
        const auto before = std::chrono::steady_clock::now();
        const auto status = pair.server.send_checked(remote, payload);
        slowest = std::max(slowest, std::chrono::steady_clock::now() - before);
        if (status == ActorSystem::SendStatus::PeerBusy) {
            refused = true;
        } else {
            BOOST_REQUIRE(status == ActorSystem::SendStatus::Delivered);
        }
    }
    BOOST_TEST(refused);
    BOOST_TEST((slowest < std::chrono::milliseconds(500)));
    BOOST_TEST((std::chrono::steady_clock::now() - started < std::chrono::seconds(3)));
    BOOST_TEST(pair.server.connected_nodes().size() == 1u);
    stalled.close();
}

BOOST_AUTO_TEST_CASE(messages_queued_before_a_disconnect_are_delivered) {
    NodePair pair;
    pair.connect();
    Codec codec;
    constexpr int kCount = 500;
    for (int i = 0; i < kCount; ++i) {
        BOOST_REQUIRE(pair.client.send_checked(pair.server_pid, codec.fixnum(i)) == ActorSystem::SendStatus::Delivered);
    }
    BOOST_TEST(pair.client.disconnect_node("eta@server"));
    for (int i = 0; i < kCount; ++i) {
        auto message = pair.server.receive(pair.server_pid, std::chrono::milliseconds(5000));
        BOOST_REQUIRE(message.has_value());
        BOOST_TEST(codec.as_fixnum(message->payload).value_or(-1) == i);
    }
}

// ---------------------------------------------------------------------------
// Links between nodes
// ---------------------------------------------------------------------------

namespace {

[[nodiscard]] bool linked_to(const ActorSystem& system, const Pid& pid, const Pid& other) {
    auto info = system.process_info(pid);
    return info.has_value() && std::find(info->links.begin(), info->links.end(), other) != info->links.end();
}

[[nodiscard]] ActorSystem::ExitReason error_reason(std::string message) {
    ActorSystem::ExitReason reason;
    reason.kind = ActorSystem::ExitReason::Kind::Error;
    reason.message = std::move(message);
    return reason;
}

} // namespace

BOOST_AUTO_TEST_CASE(link_frames_round_trip) {
    proto::LinkControl link;
    link.feature_flags = proto::kFeatureRemoteLink;
    link.from = Pid{.node_id = 1, .actor_id = 2, .incarnation = 3};
    link.to = Pid{.node_id = 4, .actor_id = 5, .incarnation = 6};
    auto decoded = proto::decode_link_control(
        proto::encode(proto::FrameType::LinkRequest, link), proto::FrameType::LinkRequest);
    BOOST_REQUIRE(decoded.has_value());
    BOOST_TEST((decoded->from == link.from && decoded->to == link.to));
    BOOST_TEST(!proto::decode_link_control(
        proto::encode(proto::FrameType::UnlinkRequest, link), proto::FrameType::LinkRequest).has_value());

    proto::Exit exit;
    exit.feature_flags = proto::kFeatureRemoteLink;
    exit.from = link.from;
    exit.to = link.to;
    exit.reason_kind = 3;
    exit.reason_payload = {'b', 'o', 'o', 'm'};
    auto frame = proto::encode(exit);
    BOOST_TEST((proto::peek_frame_type(frame) == proto::FrameType::ExitSignal));
    auto back = proto::decode_exit(frame);
    BOOST_REQUIRE(back.has_value());
    BOOST_TEST((back->from == exit.from && back->to == exit.to));
    BOOST_TEST(back->reason_kind == 3);
    BOOST_TEST((back->reason_payload == exit.reason_payload));
    frame.pop_back();
    BOOST_TEST(!proto::decode_exit(frame).has_value());
}

BOOST_AUTO_TEST_CASE(a_remote_link_passes_an_error_exit_to_a_trapping_actor) {
    NodePair pair;
    pair.connect();
    BOOST_REQUIRE(pair.client.set_trap_exit(pair.client_pid, true));
    BOOST_REQUIRE(pair.client.link(pair.client_pid, pair.server_pid));
    BOOST_TEST(linked_to(pair.client, pair.client_pid, pair.server_pid));
    BOOST_REQUIRE(wait_until([&] { return linked_to(pair.server, pair.server_pid, pair.client_pid); }));

    BOOST_REQUIRE(pair.server.signal_exit(std::nullopt, pair.server_pid, error_reason("boom"), false));

    auto exit = receive_kind(pair.client, pair.client_pid, ActorSystem::Message::Kind::ExitSignal,
                             std::chrono::milliseconds(3000));
    BOOST_REQUIRE(exit.has_value());
    BOOST_TEST((exit->from == pair.server_pid));
    BOOST_TEST(static_cast<int>(exit->reason.kind) == static_cast<int>(ActorSystem::ExitReason::Kind::Error));
    BOOST_TEST(exit->reason.message == "boom");
    BOOST_TEST(!linked_to(pair.client, pair.client_pid, pair.server_pid));
}

BOOST_AUTO_TEST_CASE(a_normal_exit_removes_a_remote_link_without_a_signal) {
    NodePair pair;
    pair.connect();
    BOOST_REQUIRE(pair.client.set_trap_exit(pair.client_pid, true));
    BOOST_REQUIRE(pair.client.link(pair.client_pid, pair.server_pid));
    BOOST_REQUIRE(wait_until([&] { return linked_to(pair.server, pair.server_pid, pair.client_pid); }));

    ActorSystem::ExitReason normal;
    pair.server.complete_actor(pair.server_pid, normal);

    BOOST_REQUIRE(wait_until([&] { return !linked_to(pair.client, pair.client_pid, pair.server_pid); }));
    BOOST_TEST(!receive_kind(pair.client, pair.client_pid, ActorSystem::Message::Kind::ExitSignal,
                             std::chrono::milliseconds(300)).has_value());
    BOOST_TEST(pair.client.pid_exists(pair.client_pid));
}

BOOST_AUTO_TEST_CASE(unlink_on_one_node_removes_the_link_on_both) {
    NodePair pair;
    pair.connect();
    BOOST_REQUIRE(pair.client.link(pair.client_pid, pair.server_pid));
    BOOST_REQUIRE(wait_until([&] { return linked_to(pair.server, pair.server_pid, pair.client_pid); }));
    BOOST_TEST(pair.client.unlink(pair.client_pid, pair.server_pid));
    BOOST_REQUIRE(wait_until([&] { return !linked_to(pair.server, pair.server_pid, pair.client_pid); }));

    // With the link gone, the server's failure leaves the client alone.
    BOOST_REQUIRE(pair.server.signal_exit(std::nullopt, pair.server_pid, error_reason("boom"), false));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    BOOST_TEST(pair.client.pid_exists(pair.client_pid));
}

BOOST_AUTO_TEST_CASE(a_lost_node_breaks_links_with_noconnection_on_both_sides) {
    NodePair pair;
    pair.connect();
    BOOST_REQUIRE(pair.client.set_trap_exit(pair.client_pid, true));
    BOOST_REQUIRE(pair.client.link(pair.client_pid, pair.server_pid));
    BOOST_REQUIRE(wait_until([&] { return linked_to(pair.server, pair.server_pid, pair.client_pid); }));

    BOOST_TEST(pair.client.disconnect_node("eta@server"));

    // The trapping client hears of it; the server's actor, not trapping, exits.
    auto exit = receive_kind(pair.client, pair.client_pid, ActorSystem::Message::Kind::ExitSignal,
                             std::chrono::milliseconds(3000));
    BOOST_REQUIRE(exit.has_value());
    BOOST_TEST((exit->from == pair.server_pid));
    BOOST_TEST(static_cast<int>(exit->reason.kind) == static_cast<int>(ActorSystem::ExitReason::Kind::NoConnection));
    BOOST_TEST(wait_until([&] { return !pair.server.pid_exists(pair.server_pid); }));
}

BOOST_AUTO_TEST_CASE(a_link_to_an_actor_that_is_not_there_breaks_with_noproc) {
    NodePair pair;
    pair.connect();
    BOOST_REQUIRE(pair.client.set_trap_exit(pair.client_pid, true));
    const Pid gone{.node_id = pair.server_pid.node_id, .actor_id = 999999, .incarnation = 1};
    BOOST_REQUIRE(pair.client.link(pair.client_pid, gone));

    auto exit = receive_kind(pair.client, pair.client_pid, ActorSystem::Message::Kind::ExitSignal,
                             std::chrono::milliseconds(3000));
    BOOST_REQUIRE(exit.has_value());
    BOOST_TEST((exit->from == gone));
    BOOST_TEST(static_cast<int>(exit->reason.kind) == static_cast<int>(ActorSystem::ExitReason::Kind::NoProc));
    BOOST_TEST(!linked_to(pair.client, pair.client_pid, gone));
}

BOOST_AUTO_TEST_CASE(a_connection_made_with_reconnect_comes_back_after_a_loss) {
    NodePair pair;
    auto monitor = pair.client.monitor_node(pair.client_pid, "eta@server");
    BOOST_REQUIRE(monitor.has_value());
    std::string error;
    BOOST_REQUIRE_MESSAGE(pair.client.node_connect(pair.endpoint, &error, /*reconnect=*/true), error);
    BOOST_REQUIRE(receive_kind(pair.client, pair.client_pid, ActorSystem::Message::Kind::NodeUp,
                               std::chrono::milliseconds(3000)).has_value());

    // Lost from the other side: the client reports it down, then dials again.
    BOOST_TEST(pair.server.disconnect_node("eta@client"));
    BOOST_REQUIRE(receive_kind(pair.client, pair.client_pid, ActorSystem::Message::Kind::NodeDown,
                               std::chrono::milliseconds(3000)).has_value());
    BOOST_REQUIRE(receive_kind(pair.client, pair.client_pid, ActorSystem::Message::Kind::NodeUp,
                               std::chrono::milliseconds(5000)).has_value());
    BOOST_TEST(pair.client.connected_nodes().size() == 1u);
    Codec codec;
    BOOST_TEST((pair.client.send_checked(pair.server_pid, codec.fixnum(1)) == ActorSystem::SendStatus::Delivered));
    auto message = pair.server.receive(pair.server_pid, std::chrono::milliseconds(3000));
    BOOST_REQUIRE(message.has_value());
    BOOST_TEST(codec.as_fixnum(message->payload).value_or(-1) == 1);
}

BOOST_AUTO_TEST_CASE(disconnect_node_stops_a_reconnect) {
    NodePair pair;
    std::string error;
    BOOST_REQUIRE_MESSAGE(pair.client.node_connect(pair.endpoint, &error, /*reconnect=*/true), error);
    BOOST_REQUIRE(wait_until([&] { return pair.client.connected_nodes().size() == 1u; }));

    // Closed on purpose: not dialled again.
    BOOST_TEST(pair.client.disconnect_node("eta@server"));
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    BOOST_TEST(pair.client.connected_nodes().empty());

    // Lost, then cancelled while it waits to dial again.
    BOOST_REQUIRE_MESSAGE(pair.client.node_connect(pair.endpoint, &error, /*reconnect=*/true), error);
    BOOST_REQUIRE(wait_until([&] { return pair.client.connected_nodes().size() == 1u; }));
    BOOST_TEST(pair.server.disconnect_node("eta@client"));
    BOOST_REQUIRE(wait_until([&] { return pair.client.connected_nodes().empty(); }));
    BOOST_TEST(pair.client.disconnect_node("eta@server"));
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    BOOST_TEST(pair.client.connected_nodes().empty());
}

// ---------------------------------------------------------------------------
// Handshake refusals
// ---------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(duplicate_node_name_is_refused_and_existing_link_survives) {
    NodePair pair;
    pair.connect();

    ActorSystem impostor;
    std::string error;
    BOOST_REQUIRE(impostor.configure_node("eta@client", "pair-cookie", &error));
    BOOST_TEST(!impostor.node_connect(pair.endpoint, &error));
    BOOST_TEST(contains(error, "duplicate"));
    BOOST_TEST(contains(error, "eta@client"));

    BOOST_TEST(pair.server.connected_nodes().size() == 1u);
    Codec codec;
    const auto status = pair.client.send_checked(pair.server_pid, codec.fixnum(11));
    BOOST_TEST(static_cast<int>(status) == static_cast<int>(ActorSystem::SendStatus::Delivered));
    auto message = pair.server.receive(pair.server_pid, std::chrono::milliseconds(3000));
    BOOST_REQUIRE(message.has_value());
    BOOST_TEST((codec.as_fixnum(message->payload) == 11));
}

BOOST_AUTO_TEST_CASE(peer_with_our_node_id_is_refused) {
    ActorSystem server(ActorSystem::NodeIdForTesting{0x77u});
    ActorSystem client(ActorSystem::NodeIdForTesting{0x77u});
    std::string error;
    BOOST_REQUIRE(server.configure_node("eta@same-id-server", "c", &error));
    BOOST_REQUIRE(client.configure_node("eta@same-id-client", "c", &error));
    std::string endpoint;
    BOOST_REQUIRE(server.node_listen(kLoopback, &error, &endpoint));
    BOOST_TEST(!client.node_connect(endpoint, &error));
    BOOST_TEST(contains(error, "node id"));
    BOOST_TEST(server.connected_nodes().empty());
    BOOST_TEST(client.connected_nodes().empty());
}

BOOST_AUTO_TEST_CASE(peer_with_our_node_name_is_refused) {
    ActorSystem server;
    ActorSystem client;
    std::string error;
    BOOST_REQUIRE(server.configure_node("eta@twin", "c", &error));
    BOOST_REQUIRE(client.configure_node("eta@twin", "c", &error));
    std::string endpoint;
    BOOST_REQUIRE(server.node_listen(kLoopback, &error, &endpoint));
    BOOST_TEST(!client.node_connect(endpoint, &error));
    BOOST_TEST(contains(error, "eta@twin"));
}

BOOST_AUTO_TEST_CASE(fingerprint_mismatch_is_refused_and_match_is_accepted) {
    NodePair pair;
    NodeTransport::Settings server_settings;
    server_settings.fingerprint = "lock-aaa";
    pair.server.apply_node_settings(server_settings);

    NodeTransport::Settings client_settings;
    client_settings.fingerprint = "lock-bbb";
    pair.client.apply_node_settings(client_settings);

    std::string error;
    BOOST_TEST(!pair.client.node_connect(pair.endpoint, &error));
    BOOST_TEST(contains(error, "fingerprint"));
    BOOST_TEST(pair.server.connected_nodes().empty());

    client_settings.fingerprint = "lock-aaa";
    pair.client.apply_node_settings(client_settings);
    pair.connect();
}

BOOST_AUTO_TEST_CASE(raw_peer_with_other_runtime_release_gets_version_mismatch) {
    NodePair pair;
    RawPeer raw;
    BOOST_REQUIRE(raw.dial(pair.endpoint));
    auto hello = valid_hello("eta@raw", "pair-cookie");
    hello.runtime_version = "v999.0.0";
    auto ack = raw.handshake(hello);
    BOOST_REQUIRE(ack.has_value());
    BOOST_TEST(static_cast<int>(ack->status) == static_cast<int>(proto::HandshakeStatus::VersionMismatch));
    BOOST_TEST(contains(ack->detail, "999.0.0"));
    BOOST_TEST(pair.server.connected_nodes().empty());

    // Tolerated when asked for.
    NodeTransport::Settings settings;
    settings.allow_version_mismatch = true;
    pair.server.apply_node_settings(settings);
    RawPeer tolerated;
    BOOST_REQUIRE(tolerated.dial(pair.endpoint));
    auto ok = tolerated.handshake(hello);
    BOOST_REQUIRE(ok.has_value());
    BOOST_TEST(static_cast<int>(ok->status) == static_cast<int>(proto::HandshakeStatus::Ok));
    BOOST_TEST(ok->node_name == "eta@server");
}

BOOST_AUTO_TEST_CASE(raw_peer_with_bad_cookie_or_old_protocol_is_refused) {
    NodePair pair;
    auto monitor = pair.server.monitor_node(pair.server_pid, "eta@raw");
    BOOST_REQUIRE(monitor.has_value());

    RawPeer bad_cookie;
    BOOST_REQUIRE(bad_cookie.dial(pair.endpoint));
    auto ack = bad_cookie.handshake(valid_hello("eta@raw", "wrong"));
    BOOST_REQUIRE(ack.has_value());
    BOOST_TEST(static_cast<int>(ack->status) == static_cast<int>(proto::HandshakeStatus::BadCookie));
    // The cookie itself is never echoed back.
    BOOST_TEST(!contains(ack->detail, "pair-cookie"));

    auto down = receive_kind(pair.server, pair.server_pid, ActorSystem::Message::Kind::NodeDown,
                             std::chrono::milliseconds(3000));
    BOOST_REQUIRE(down.has_value());
    BOOST_TEST(static_cast<int>(down->reason.kind) == static_cast<int>(ActorSystem::ExitReason::Kind::BadCookie));

    RawPeer old_protocol;
    BOOST_REQUIRE(old_protocol.dial(pair.endpoint));
    auto frame = proto::encode(valid_hello("eta@raw", "pair-cookie"));
    frame[0] = 1;  // protocol version 1
    BOOST_REQUIRE(old_protocol.write_frame(frame));
    auto reply = old_protocol.read_frame();
    BOOST_REQUIRE(reply.has_value());
    auto old_ack = proto::decode_hello_ack(*reply);
    BOOST_REQUIRE(old_ack.has_value());
    BOOST_TEST(static_cast<int>(old_ack->status) == static_cast<int>(proto::HandshakeStatus::Incompatible));

    RawPeer missing_features;
    BOOST_REQUIRE(missing_features.dial(pair.endpoint));
    auto partial = valid_hello("eta@raw", "pair-cookie");
    partial.feature_flags = proto::kFeatureRemoteSend;
    auto partial_ack = missing_features.handshake(partial);
    BOOST_REQUIRE(partial_ack.has_value());
    BOOST_TEST(static_cast<int>(partial_ack->status) == static_cast<int>(proto::HandshakeStatus::Incompatible));

    BOOST_TEST(pair.server.connected_nodes().empty());
}

BOOST_AUTO_TEST_CASE(oversized_frame_closes_the_connection) {
    NodePair pair;
    // Set before the peer connects: a read already waiting keeps the old limit.
    NodeTransport::Settings settings;
    settings.max_frame_bytes = 1024;
    pair.server.apply_node_settings(settings);

    RawPeer raw;
    BOOST_REQUIRE(raw.dial(pair.endpoint));
    auto ack = raw.handshake(valid_hello("eta@raw", "pair-cookie"));
    BOOST_REQUIRE(ack.has_value());
    BOOST_REQUIRE(static_cast<int>(ack->status) == static_cast<int>(proto::HandshakeStatus::Ok));
    BOOST_REQUIRE(wait_until([&] { return pair.server.connected_nodes().size() == 1u; }));

    proto::ActorMessage message;
    message.from = make_pid(0xabcdef01ULL, 1, 0);
    message.to = pair.server_pid;
    message.payload.assign(4096, 0x42);
    BOOST_REQUIRE(raw.write_frame(proto::encode(message)));
    BOOST_TEST(wait_until([&] { return pair.server.connected_nodes().empty(); }));
}

// ---------------------------------------------------------------------------
// Liveness
// ---------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(silent_peer_is_declared_down_after_missed_ticks) {
    NodePair pair;
    NodeTransport::Settings settings;
    settings.tick_interval = std::chrono::milliseconds(50);
    pair.server.apply_node_settings(settings);
    auto monitor = pair.server.monitor_node(pair.server_pid, "eta@silent");
    BOOST_REQUIRE(monitor.has_value());

    RawPeer silent;
    BOOST_REQUIRE(silent.dial(pair.endpoint));
    auto ack = silent.handshake(valid_hello("eta@silent", "pair-cookie"));
    BOOST_REQUIRE(ack.has_value());
    BOOST_REQUIRE(static_cast<int>(ack->status) == static_cast<int>(proto::HandshakeStatus::Ok));

    auto up = receive_kind(pair.server, pair.server_pid, ActorSystem::Message::Kind::NodeUp,
                           std::chrono::milliseconds(3000));
    BOOST_REQUIRE(up.has_value());

    // The raw peer never sends a Tick: four silent intervals mean down.
    const auto started = std::chrono::steady_clock::now();
    auto down = receive_kind(pair.server, pair.server_pid, ActorSystem::Message::Kind::NodeDown,
                             std::chrono::milliseconds(3000));
    BOOST_REQUIRE(down.has_value());
    BOOST_TEST(down->node_name == "eta@silent");
    BOOST_TEST(static_cast<int>(down->reason.kind) == static_cast<int>(ActorSystem::ExitReason::Kind::NoConnection));
    BOOST_TEST((std::chrono::steady_clock::now() - started < std::chrono::milliseconds(2000)));
    BOOST_TEST(pair.server.connected_nodes().empty());
}

BOOST_AUTO_TEST_CASE(ticking_peers_stay_connected_while_idle) {
    NodePair pair;
    NodeTransport::Settings settings;
    settings.tick_interval = std::chrono::milliseconds(100);
    pair.server.apply_node_settings(settings);
    pair.client.apply_node_settings(settings);
    pair.connect();
    // Ten intervals, more than twice the silence limit, with no traffic but ticks.
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    BOOST_TEST(pair.server.connected_nodes().size() == 1u);
    BOOST_TEST(pair.client.connected_nodes().size() == 1u);
}

BOOST_AUTO_TEST_CASE(peers_with_different_ticks_stay_connected) {
    // The client ticks every 400 ms; the server would give up after 4 x 50 ms
    // of silence if it went by its own tick. It must wait for the slower one.
    NodePair pair;
    NodeTransport::Settings fast;
    fast.tick_interval = std::chrono::milliseconds(50);
    NodeTransport::Settings slow;
    slow.tick_interval = std::chrono::milliseconds(400);
    pair.server.apply_node_settings(fast);
    pair.client.apply_node_settings(slow);
    pair.connect();
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    BOOST_TEST(pair.server.connected_nodes().size() == 1u);
    BOOST_TEST(pair.client.connected_nodes().size() == 1u);
}

BOOST_AUTO_TEST_CASE(peer_shutdown_reports_nodedown_and_down_for_its_actors) {
    ActorSystem server;
    auto server_pid = server.register_current_thread_actor();
    BOOST_REQUIRE(server_pid.has_value());
    std::string error;
    BOOST_REQUIRE(server.configure_node("eta@server", "c", &error));
    std::string endpoint;
    BOOST_REQUIRE(server.node_listen(kLoopback, &error, &endpoint));
    auto node_monitor = server.monitor_node(*server_pid, "eta@leaving");
    BOOST_REQUIRE(node_monitor.has_value());

    auto leaving = std::make_unique<ActorSystem>();
    BOOST_REQUIRE(leaving->configure_node("eta@leaving", "c", &error));
    BOOST_REQUIRE(leaving->node_connect(endpoint, &error));
    auto worker = leaving->spawn([system = leaving.get()](const Pid& pid) {
        (void)system->receive(pid, std::nullopt);
    });
    BOOST_REQUIRE(worker.has_value());
    BOOST_REQUIRE(wait_until([&] { return server.connected_nodes().size() == 1u; }));
    auto monitor_ref = server.monitor(*server_pid, *worker);
    BOOST_REQUIRE(monitor_ref.has_value());

    leaving.reset();

    bool saw_nodedown = false;
    bool saw_down = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while ((!saw_nodedown || !saw_down) && std::chrono::steady_clock::now() < deadline) {
        auto message = server.receive(*server_pid, std::chrono::milliseconds(500));
        if (!message) continue;
        if (message->kind == ActorSystem::Message::Kind::NodeDown) {
            BOOST_TEST(message->node_name == "eta@leaving");
            saw_nodedown = true;
        } else if (message->kind == ActorSystem::Message::Kind::DownSignal) {
            // The leaving node may report its actors' exit before closing
            // (shutdown) or not at all (noconnection): either way, exactly one DOWN.
            BOOST_TEST(message->monitor_ref == *monitor_ref);
            BOOST_TEST(!saw_down);
            saw_down = true;
        }
    }
    BOOST_TEST(saw_nodedown);
    BOOST_TEST(saw_down);
    BOOST_TEST(!server.receive(*server_pid, std::chrono::milliseconds(200)).has_value());
}

// ---------------------------------------------------------------------------
// Named send and remote whereis
// ---------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(named_send_and_whereis_on_resolve_on_the_remote_node) {
    NodePair pair;
    pair.connect();
    BOOST_REQUIRE(pair.server.register_name("svc", pair.server_pid));

    auto found = pair.client.whereis_on("eta@server", "svc", std::chrono::milliseconds(3000));
    BOOST_REQUIRE_MESSAGE(found.has_value(), found.error());
    BOOST_REQUIRE(found->has_value());
    BOOST_TEST(same_pid(**found, pair.server_pid));

    auto missing = pair.client.whereis_on("eta@server", "nobody", std::chrono::milliseconds(3000));
    BOOST_REQUIRE(missing.has_value());
    BOOST_TEST(!missing->has_value());

    auto no_node = pair.client.whereis_on("eta@elsewhere", "svc", std::chrono::milliseconds(100));
    BOOST_TEST(!no_node.has_value());

    // Our own node name resolves locally without the network.
    BOOST_REQUIRE(pair.client.register_name("local-svc", pair.client_pid));
    auto local = pair.client.whereis_on("eta@client", "local-svc", std::chrono::milliseconds(100));
    BOOST_REQUIRE(local.has_value() && local->has_value());
    BOOST_TEST(same_pid(**local, pair.client_pid));

    Codec codec;
    const auto status = pair.client.send_named("eta@server", "svc", codec.fixnum(314));
    BOOST_TEST(static_cast<int>(status) == static_cast<int>(ActorSystem::SendStatus::Delivered));
    auto message = pair.server.receive(pair.server_pid, std::chrono::milliseconds(3000));
    BOOST_REQUIRE(message.has_value());
    BOOST_TEST((codec.as_fixnum(message->payload) == 314));

    // An unknown name on the remote node is dropped, like a send to a dead pid.
    BOOST_TEST(static_cast<int>(pair.client.send_named("eta@server", "nobody", codec.fixnum(1)))
               == static_cast<int>(ActorSystem::SendStatus::Delivered));
    BOOST_TEST(!pair.server.receive(pair.server_pid, std::chrono::milliseconds(200)).has_value());

    BOOST_TEST(static_cast<int>(pair.client.send_named("eta@elsewhere", "svc", codec.fixnum(1)))
               == static_cast<int>(ActorSystem::SendStatus::NoRoute));
    BOOST_TEST(static_cast<int>(pair.client.send_named("eta@client", "nobody", codec.fixnum(1)))
               == static_cast<int>(ActorSystem::SendStatus::NoSuchPid));
}

BOOST_AUTO_TEST_CASE(whereis_on_times_out_or_fails_when_the_peer_goes_away) {
    NodePair pair;
    RawPeer raw;
    BOOST_REQUIRE(raw.dial(pair.endpoint));
    auto ack = raw.handshake(valid_hello("eta@mute", "pair-cookie"));
    BOOST_REQUIRE(ack.has_value());
    BOOST_REQUIRE(wait_until([&] { return pair.server.connected_nodes().size() == 1u; }));

    // The raw peer never answers.
    auto timed_out = pair.server.whereis_on("eta@mute", "svc", std::chrono::milliseconds(150));
    BOOST_REQUIRE(!timed_out.has_value());
    BOOST_TEST(contains(timed_out.error(), "timed out"));

    auto pending = std::async(std::launch::async, [&] {
        return pair.server.whereis_on("eta@mute", "svc", std::chrono::milliseconds(10000));
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto closed_at = std::chrono::steady_clock::now();
    raw.close();
    BOOST_REQUIRE(pending.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    auto lost = pending.get();
    BOOST_REQUIRE(!lost.has_value());
    BOOST_TEST(contains(lost.error(), "lost"));
    BOOST_TEST((std::chrono::steady_clock::now() - closed_at < std::chrono::seconds(5)));
}

// ---------------------------------------------------------------------------
// Hash maps on the wire
// ---------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(hash_map_and_set_round_trip_across_intern_tables) {
    Codec sender;
    // The receiver interns other symbols first, so its symbol ids differ.
    Codec receiver;
    for (const char* name : {"zeta", "omega", "beta", "alpha"}) (void)receiver.symbol(name);

    std::vector<std::pair<LispVal, LispVal>> entries;
    const std::vector<std::string> names{"alpha", "beta", "gamma", "delta", "omega"};
    for (std::size_t i = 0; i < names.size(); ++i) {
        auto value = factory::make_fixnum(sender.heap, static_cast<std::int64_t>(i * 10));
        BOOST_REQUIRE(value.has_value());
        entries.emplace_back(sender.symbol(names[i]), *value);
    }
    auto string_key = factory::make_string(sender.heap, sender.intern, "text-key");
    BOOST_REQUIRE(string_key.has_value());
    auto string_value = factory::make_fixnum(sender.heap, 99);
    BOOST_REQUIRE(string_value.has_value());
    entries.emplace_back(*string_key, *string_value);

    auto table = hash_table::build_from_entries(sender.heap, sender.intern, entries, 12345u, "test");
    BOOST_REQUIRE(table.has_value());
    auto map = factory::make_hash_map(sender.heap, *table);
    BOOST_REQUIRE(map.has_value());

    std::vector<std::pair<LispVal, LispVal>> set_entries;
    for (const char* name : {"red", "green"}) {
        set_entries.emplace_back(sender.symbol(name), eta::runtime::nanbox::True);
    }
    auto set_table = hash_table::build_from_entries(sender.heap, sender.intern, set_entries, 777u, "test");
    BOOST_REQUIRE(set_table.has_value());
    auto set = factory::make_hash_set(sender.heap, eta::runtime::types::HashSet{.table = *set_table});
    BOOST_REQUIRE(set.has_value());

    // Inside a list, next to an empty map, to cover nesting.
    auto empty_table = hash_table::build_from_entries(sender.heap, sender.intern, {}, 1u, "test");
    BOOST_REQUIRE(empty_table.has_value());
    auto empty_map = factory::make_hash_map(sender.heap, *empty_table);
    BOOST_REQUIRE(empty_map.has_value());
    const auto payload = sender.encode(sender.list({*map, *set, *empty_map}));

    auto decoded = eta::nng::deserialize_binary(payload, receiver.heap, receiver.intern);
    BOOST_REQUIRE(decoded.has_value());
    const auto items = receiver.list_items(*decoded);
    BOOST_REQUIRE(items.size() == 3u);

    auto* decoded_map = receiver.heap.try_get_as<ObjectKind::HashMap, eta::runtime::types::HashMap>(
        ops::payload(items[0]));
    BOOST_REQUIRE(decoded_map != nullptr);
    BOOST_TEST(decoded_map->size == names.size() + 1u);
    for (std::size_t i = 0; i < names.size(); ++i) {
        auto slot = hash_table::find_hashed(receiver.heap, receiver.intern, *decoded_map, receiver.symbol(names[i]), "test");
        BOOST_REQUIRE(slot.has_value());
        BOOST_REQUIRE_MESSAGE(slot->has_value(), "key " << names[i] << " not found by hash");
        BOOST_TEST(ops::decode<std::int64_t>(decoded_map->values[**slot]).value_or(-1)
                   == static_cast<std::int64_t>(i * 10));
    }
    auto lookup_string = factory::make_string(receiver.heap, receiver.intern, "text-key");
    BOOST_REQUIRE(lookup_string.has_value());
    auto string_slot = hash_table::find_hashed(receiver.heap, receiver.intern, *decoded_map, *lookup_string, "test");
    BOOST_REQUIRE(string_slot.has_value() && string_slot->has_value());
    BOOST_TEST(ops::decode<std::int64_t>(decoded_map->values[**string_slot]).value_or(-1) == 99);
    auto absent = hash_table::find_hashed(receiver.heap, receiver.intern, *decoded_map, receiver.symbol("absent"), "test");
    BOOST_REQUIRE(absent.has_value());
    BOOST_TEST(!absent->has_value());

    auto* decoded_set = receiver.heap.try_get_as<ObjectKind::HashSet, eta::runtime::types::HashSet>(
        ops::payload(items[1]));
    BOOST_REQUIRE(decoded_set != nullptr);
    BOOST_TEST(decoded_set->table.size == 2u);
    auto red = hash_table::find_hashed(receiver.heap, receiver.intern, decoded_set->table, receiver.symbol("red"), "test");
    BOOST_REQUIRE(red.has_value());
    BOOST_TEST(red->has_value());

    auto* decoded_empty = receiver.heap.try_get_as<ObjectKind::HashMap, eta::runtime::types::HashMap>(
        ops::payload(items[2]));
    BOOST_REQUIRE(decoded_empty != nullptr);
    BOOST_TEST(decoded_empty->size == 0u);
}

BOOST_AUTO_TEST_CASE(truncated_hash_map_payload_is_rejected) {
    Codec sender;
    std::vector<std::pair<LispVal, LispVal>> entries;
    for (const char* name : {"a", "b", "c"}) {
        auto value = factory::make_fixnum(sender.heap, 1);
        BOOST_REQUIRE(value.has_value());
        entries.emplace_back(sender.symbol(name), *value);
    }
    auto table = hash_table::build_from_entries(sender.heap, sender.intern, entries, 1u, "test");
    BOOST_REQUIRE(table.has_value());
    auto map = factory::make_hash_map(sender.heap, *table);
    BOOST_REQUIRE(map.has_value());
    const auto payload = sender.encode(*map);

    Codec receiver;
    for (std::size_t n = 0; n < payload.size(); ++n) {
        auto decoded = eta::nng::deserialize_binary(
            std::span<const std::uint8_t>(payload.data(), n), receiver.heap, receiver.intern);
        BOOST_TEST(!decoded.has_value(), "prefix of length " << n << " decoded");
    }

    // A count far beyond the bytes present must fail, not allocate.
    auto forged = payload;
    // Header layout is internal; find the entry count (3, LE u32) right after the HashMap tag.
    bool patched = false;
    for (std::size_t i = 0; i + 4 < forged.size(); ++i) {
        if (forged[i] == 15 && forged[i + 1] == 3 && forged[i + 2] == 0 && forged[i + 3] == 0 && forged[i + 4] == 0) {
            forged[i + 1] = 0xff;
            forged[i + 2] = 0xff;
            forged[i + 3] = 0xff;
            forged[i + 4] = 0x7f;
            patched = true;
            break;
        }
    }
    BOOST_REQUIRE(patched);
    BOOST_TEST(!eta::nng::deserialize_binary(forged, receiver.heap, receiver.intern).has_value());
}

BOOST_AUTO_TEST_CASE(hash_map_message_crosses_the_transport) {
    NodePair pair;
    pair.connect();

    Codec sender;
    std::vector<std::pair<LispVal, LispVal>> entries;
    auto value = factory::make_fixnum(sender.heap, 2026);
    BOOST_REQUIRE(value.has_value());
    entries.emplace_back(sender.symbol("year"), *value);
    auto table = hash_table::build_from_entries(sender.heap, sender.intern, entries, 5u, "test");
    BOOST_REQUIRE(table.has_value());
    auto map = factory::make_hash_map(sender.heap, *table);
    BOOST_REQUIRE(map.has_value());

    const auto status = pair.client.send_checked(pair.server_pid, sender.encode(*map));
    BOOST_TEST(static_cast<int>(status) == static_cast<int>(ActorSystem::SendStatus::Delivered));
    auto message = pair.server.receive(pair.server_pid, std::chrono::milliseconds(3000));
    BOOST_REQUIRE(message.has_value());

    Codec receiver;
    (void)receiver.symbol("something-else-first");
    auto decoded = eta::nng::deserialize_binary(message->payload, receiver.heap, receiver.intern);
    BOOST_REQUIRE(decoded.has_value());
    auto* decoded_map = receiver.heap.try_get_as<ObjectKind::HashMap, eta::runtime::types::HashMap>(
        ops::payload(*decoded));
    BOOST_REQUIRE(decoded_map != nullptr);
    auto slot = hash_table::find_hashed(receiver.heap, receiver.intern, *decoded_map, receiver.symbol("year"), "test");
    BOOST_REQUIRE(slot.has_value() && slot->has_value());
    BOOST_TEST(ops::decode<std::int64_t>(decoded_map->values[**slot]).value_or(-1) == 2026);
}

// ---------------------------------------------------------------------------
// A node in another process
// ---------------------------------------------------------------------------

namespace {

class ChildProcess {
public:
    ChildProcess() = default;
    ChildProcess(const ChildProcess&) = delete;
    ChildProcess& operator=(const ChildProcess&) = delete;
    ~ChildProcess() { kill(); }

    [[nodiscard]] bool start(const std::vector<std::string>& args) {
#ifdef _WIN32
        std::vector<std::wstring> wide;
        for (const auto& arg : args) {
            auto w = fs::path(arg).wstring();
            if (w.find(L' ') != std::wstring::npos) w = L"\"" + w + L"\"";
            wide.push_back(std::move(w));
        }
        std::vector<const wchar_t*> argv;
        for (const auto& w : wide) argv.push_back(w.c_str());
        argv.push_back(nullptr);
        handle_ = _wspawnv(_P_NOWAIT, fs::path(args.front()).wstring().c_str(), argv.data());
        return handle_ != -1;
#else
        pid_ = ::fork();
        if (pid_ < 0) return false;
        if (pid_ == 0) {
            std::vector<char*> argv;
            for (const auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
            argv.push_back(nullptr);
            ::execv(args.front().c_str(), argv.data());
            ::_exit(127);
        }
        return true;
#endif
    }

    [[nodiscard]] bool running() const {
#ifdef _WIN32
        if (handle_ == -1) return false;
        DWORD code = 0;
        return GetExitCodeProcess(reinterpret_cast<HANDLE>(handle_), &code) && code == STILL_ACTIVE;
#else
        if (pid_ <= 0) return false;
        int status = 0;
        return ::waitpid(pid_, &status, WNOHANG) == 0;
#endif
    }

    void kill() {
#ifdef _WIN32
        if (handle_ != -1) {
            auto h = reinterpret_cast<HANDLE>(handle_);
            TerminateProcess(h, 1);
            WaitForSingleObject(h, 5000);
            CloseHandle(h);
            handle_ = -1;
        }
#else
        if (pid_ > 0) {
            ::kill(pid_, SIGKILL);
            int status = 0;
            ::waitpid(pid_, &status, 0);
            pid_ = -1;
        }
#endif
    }

private:
#ifdef _WIN32
    intptr_t handle_{-1};
#else
    pid_t pid_{-1};
#endif
};

[[nodiscard]] fs::path unique_temp_path(std::string_view stem, std::string_view ext) {
    static std::atomic<std::uint64_t> sequence{0};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    return fs::temp_directory_path()
        / (std::string(stem) + "_" + std::to_string(stamp) + "_"
           + std::to_string(sequence.fetch_add(1)) + std::string(ext));
}

struct RemoveOnExit {
    fs::path path;
    ~RemoveOnExit() {
        std::error_code ec;
        fs::remove(path, ec);
    }
};

[[nodiscard]] std::optional<std::string> read_ready_line(const fs::path& path) {
    std::ifstream in(path);
    if (!in) return std::nullopt;
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto newline = content.find('\n');
    if (newline == std::string::npos) return std::nullopt;
    return content.substr(0, newline);
}

} // namespace

BOOST_AUTO_TEST_CASE(node_in_another_etai_process_answers_whereis_send_and_reports_death) {
    const fs::path etai(ETA_ETAI_PATH);
    const fs::path stdlib(ETA_STDLIB_DIR);
    std::error_code ec;
    if (etai.empty() || !fs::exists(etai, ec) || stdlib.empty() || !fs::exists(stdlib, ec)) {
        BOOST_TEST_MESSAGE("etai or stdlib not found; skipping cross-process node test");
        return;
    }

    const auto script = unique_temp_path("eta_node_child", ".eta");
    const auto ready = unique_temp_path("eta_node_child_ready", ".txt");
    RemoveOnExit remove_script{script};
    RemoveOnExit remove_ready{ready};
    {
        std::ofstream out(script, std::ios::binary);
        out << "(module node_child_probe\n"
               "  (import std.actor std.actor.node)\n"
               "  (begin\n"
               "    (defun echo-loop ()\n"
               "      (let ((m (receive-after 'wait)))\n"
               "        (when (and (pair? m) (eq? (car m) 'echo))\n"
               "          (send (car (cdr m)) (list 'echoed (car (cdr (cdr m))))))\n"
               "        (echo-loop)))\n"
               "    (define bound (node-listen \"tcp://127.0.0.1:0\" 'name \"eta@xproc-child\"\n"
               "                    'cookie \"xproc-cookie\" 'tick-ms 100))\n"
               "    (register 'echo (spawn echo-loop))\n"
               "    (let ((port (open-output-file \"" << ready.generic_string() << "\")))\n"
               "      (write-string bound port)\n"
               "      (write-string \"\\n\" port)\n"
               "      (close-port port))\n"
               "    (let loop () (receive-after 'wait) (loop))))\n";
        BOOST_REQUIRE(static_cast<bool>(out));
    }

    ChildProcess child;
    BOOST_REQUIRE(child.start({etai.string(), "--path", stdlib.string(), script.string()}));

    std::optional<std::string> endpoint;
    BOOST_REQUIRE_MESSAGE(wait_until([&] {
        endpoint = read_ready_line(ready);
        return endpoint.has_value() || !child.running();
    }, std::chrono::milliseconds(30000)), "child node never became ready");
    BOOST_REQUIRE_MESSAGE(endpoint.has_value(), "child process exited before it was ready");

    ActorSystem parent;
    auto parent_pid = parent.register_current_thread_actor();
    BOOST_REQUIRE(parent_pid.has_value());
    std::string error;
    BOOST_REQUIRE(parent.configure_node("eta@xproc-parent", "xproc-cookie", &error));
    NodeTransport::Settings settings;
    settings.tick_interval = std::chrono::milliseconds(100);
    parent.apply_node_settings(settings);
    BOOST_REQUIRE_MESSAGE(parent.node_connect(*endpoint, &error), error);

    // The child's node id is random: not equal to ours, nonzero.
    const auto nodes = parent.connected_nodes();
    BOOST_REQUIRE(nodes.size() == 1u);
    BOOST_TEST(nodes.front().node_name == "eta@xproc-child");
    BOOST_TEST(nodes.front().node_id != 0u);
    BOOST_TEST(nodes.front().node_id != parent.local_node_id());

    auto echo = parent.whereis_on("eta@xproc-child", "echo", std::chrono::milliseconds(5000));
    BOOST_REQUIRE_MESSAGE(echo.has_value(), echo.error());
    BOOST_REQUIRE(echo->has_value());
    BOOST_TEST((*echo)->node_id == nodes.front().node_id);

    Codec codec;
    auto pid_value = factory::make_pid(codec.heap, *parent_pid);
    auto seven = factory::make_fixnum(codec.heap, 7);
    BOOST_REQUIRE(pid_value.has_value() && seven.has_value());
    const auto request = codec.encode(codec.list({codec.symbol("echo"), *pid_value, *seven}));

    for (int round = 0; round < 2; ++round) {
        const auto status = round == 0
            ? parent.send_checked(**echo, request)
            : parent.send_named("eta@xproc-child", "echo", request);
        BOOST_TEST(static_cast<int>(status) == static_cast<int>(ActorSystem::SendStatus::Delivered));
        auto reply = receive_kind(parent, *parent_pid, ActorSystem::Message::Kind::Payload,
                                  std::chrono::milliseconds(5000));
        BOOST_REQUIRE(reply.has_value());
        auto decoded = eta::nng::deserialize_binary(reply->payload, codec.heap, codec.intern);
        BOOST_REQUIRE(decoded.has_value());
        const auto items = codec.list_items(*decoded);
        BOOST_REQUIRE(items.size() == 2u);
        BOOST_TEST((codec.symbol_name(items[0]) == std::optional<std::string>("echoed")));
        BOOST_TEST(ops::decode<std::int64_t>(items[1]).value_or(-1) == 7);
    }

    auto node_monitor = parent.monitor_node(*parent_pid, "eta@xproc-child");
    auto actor_monitor = parent.monitor(*parent_pid, **echo);
    BOOST_REQUIRE(node_monitor.has_value());
    BOOST_REQUIRE(actor_monitor.has_value());

    child.kill();

    bool saw_nodedown = false;
    bool saw_down = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while ((!saw_nodedown || !saw_down) && std::chrono::steady_clock::now() < deadline) {
        auto message = parent.receive(*parent_pid, std::chrono::milliseconds(500));
        if (!message) continue;
        if (message->kind == ActorSystem::Message::Kind::NodeDown) {
            BOOST_TEST(message->node_name == "eta@xproc-child");
            saw_nodedown = true;
        } else if (message->kind == ActorSystem::Message::Kind::DownSignal) {
            BOOST_TEST(message->monitor_ref == *actor_monitor);
            BOOST_TEST(static_cast<int>(message->reason.kind)
                       == static_cast<int>(ActorSystem::ExitReason::Kind::NoConnection));
            saw_down = true;
        }
    }
    BOOST_TEST(saw_nodedown);
    BOOST_TEST(saw_down);
    BOOST_TEST(parent.connected_nodes().empty());
}

BOOST_AUTO_TEST_SUITE_END()
