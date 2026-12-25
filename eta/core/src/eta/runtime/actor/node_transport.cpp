#include "eta/runtime/actor/node_transport.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <expected>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <nng/nng.h>

#include "eta/runtime/actor/node_protocol.h"
#include "eta/runtime/nng_init.h"

#ifndef ETA_RUNTIME_VERSION
#define ETA_RUNTIME_VERSION "0.0.0-unknown"
#endif

namespace eta::runtime::actor {

namespace {

namespace proto = protocol;

constexpr auto kHandshakeTimeout = std::chrono::seconds(3);
constexpr auto kDefaultTick = std::chrono::milliseconds(1000);
constexpr auto kMinimumTick = std::chrono::milliseconds(10);
constexpr std::size_t kDefaultMaxFrameBytes = 256u * 1024u * 1024u;
constexpr std::size_t kDefaultMaxSendQueueBytes = 64u * 1024u * 1024u;
/// How long disconnect and shutdown wait for queued frames to be sent.
constexpr auto kFlushTimeout = std::chrono::seconds(3);
constexpr auto kReconnectFirst = std::chrono::milliseconds(100);
constexpr auto kReconnectMax = std::chrono::seconds(30);
constexpr int kSilenceTicks = 4;

[[nodiscard]] bool env_flag(const char* name) {
    const char* value = std::getenv(name);
    if (!value) return false;
    const std::string_view v(value);
    return v == "1" || v == "true" || v == "TRUE" || v == "yes" || v == "on";
}

[[nodiscard]] std::optional<long long> env_integer(const char* name) {
    const char* value = std::getenv(name);
    if (!value || value[0] == '\0') return std::nullopt;
    char* end = nullptr;
    const long long parsed = std::strtoll(value, &end, 10);
    if (end == value || (end && *end != '\0')) return std::nullopt;
    return parsed;
}

[[nodiscard]] std::string lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

struct ParsedEndpoint {
    std::string scheme{};  ///< "tcp", "tcp4", "tcp6", "tls+tcp", "tls+tcp4", "tls+tcp6", "ipc"
    std::string host{};    ///< tcp only, brackets removed
    std::string port{};    ///< tcp only

    [[nodiscard]] bool tls() const { return scheme.rfind("tls+", 0) == 0; }
};

/**
 * @brief Split an endpoint into scheme, host and port, accepting only the
 *        transports the node layer supports.
 */
[[nodiscard]] std::expected<ParsedEndpoint, std::string> parse_endpoint(std::string_view endpoint) {
    const auto sep = endpoint.find("://");
    if (sep == std::string_view::npos) {
        return std::unexpected("endpoint must look like tcp://host:port, tls+tcp://host:port or ipc://name");
    }
    ParsedEndpoint out;
    out.scheme = lower(endpoint.substr(0, sep));
    const auto rest = endpoint.substr(sep + 3);

    if (out.scheme == "ipc") {
        if (rest.empty()) return std::unexpected("ipc endpoint needs a name");
        return out;
    }
    if (out.scheme == "inproc") {
        return std::unexpected("inproc:// is not supported for nodes; use tcp://127.0.0.1:0 or ipc://");
    }
    const std::string_view base = out.tls() ? std::string_view(out.scheme).substr(4) : out.scheme;
    if (base != "tcp" && base != "tcp4" && base != "tcp6") {
        return std::unexpected("unsupported endpoint scheme '" + out.scheme + "'");
    }

    if (!rest.empty() && rest.front() == '[') {
        const auto close = rest.find(']');
        if (close == std::string_view::npos) return std::unexpected("unterminated [ in tcp host");
        out.host = std::string(rest.substr(1, close - 1));
        const auto after = rest.substr(close + 1);
        if (after.size() < 2 || after.front() != ':') return std::unexpected("tcp endpoint needs :port");
        out.port = std::string(after.substr(1));
    } else {
        const auto colon = rest.rfind(':');
        if (colon == std::string_view::npos) return std::unexpected("tcp endpoint needs :port");
        out.host = std::string(rest.substr(0, colon));
        out.port = std::string(rest.substr(colon + 1));
    }
    if (out.port.empty()) return std::unexpected("tcp endpoint needs :port");
    return out;
}

[[nodiscard]] std::string nng_error(int rv) {
    // nng 2 returns both int and nng_err; the codes are the same.
    return std::string(nng_strerror(static_cast<nng_err>(rv)));
}

[[nodiscard]] bool is_loopback_host(std::string_view host) {
    const auto h = lower(host);
    if (h == "localhost" || h == "::1" || h == "0:0:0:0:0:0:0:1") return true;
    return h.rfind("127.", 0) == 0;
}

/**
 * @brief Refuse plain TCP beyond this machine unless explicitly allowed:
 *        the cookie would travel in clear. TLS and ipc:// are always allowed.
 */
[[nodiscard]] std::optional<std::string> check_endpoint_policy(
    const ParsedEndpoint& endpoint,
    bool allow_insecure_remote) {
    if (endpoint.scheme == "ipc" || endpoint.tls()) return std::nullopt;
    if (is_loopback_host(endpoint.host)) return std::nullopt;
    if (allow_insecure_remote || env_flag("ETA_NODE_INSECURE")) return std::nullopt;
    return "plain tcp to non-loopback host '" + endpoint.host
        + "' is refused: it is not encrypted. Use tls+tcp://, a loopback address or ipc://, "
          "or allow it explicitly with 'insecure #t or ETA_NODE_INSECURE=1 on a trusted network";
}

struct TlsFiles {
    std::string cert{};
    std::string key{};
    std::string ca{};
};

struct TlsConfigFree {
    void operator()(nng_tls_config* config) const { nng_tls_config_free(config); }
};
using TlsConfig = std::unique_ptr<nng_tls_config, TlsConfigFree>;

[[nodiscard]] std::expected<std::string, std::string> read_pem(const std::string& path, std::string_view what) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::unexpected("cannot read the TLS " + std::string(what) + " file '" + path + "'");
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

/**
 * @brief Mutual TLS: present this node's certificate and require the peer's,
 *        checked against the CA. A dialler also checks that the server's
 *        certificate names `server_name` (the endpoint's host).
 */
[[nodiscard]] std::expected<TlsConfig, std::string> make_tls_config(
    const TlsFiles& files,
    nng_tls_mode mode,
    const std::string& server_name) {
    if (files.cert.empty() || files.key.empty() || files.ca.empty()) {
        return std::unexpected("tls+tcp:// needs 'tls-cert, 'tls-key and 'tls-ca");
    }
    auto cert = read_pem(files.cert, "certificate");
    if (!cert) return std::unexpected(cert.error());
    auto key = read_pem(files.key, "key");
    if (!key) return std::unexpected(key.error());
    auto ca = read_pem(files.ca, "CA");
    if (!ca) return std::unexpected(ca.error());

    nng_tls_config* raw = nullptr;
    if (int rv = nng_tls_config_alloc(&raw, mode); rv != 0) return std::unexpected(nng_error(rv));
    TlsConfig config(raw);
    if (int rv = nng_tls_config_ca_chain(config.get(), ca->c_str(), nullptr); rv != 0) {
        return std::unexpected("TLS CA '" + files.ca + "': " + nng_error(rv));
    }
    if (int rv = nng_tls_config_own_cert(config.get(), cert->c_str(), key->c_str(), nullptr); rv != 0) {
        return std::unexpected("TLS certificate '" + files.cert + "' or key '" + files.key + "': " + nng_error(rv));
    }
    if (int rv = nng_tls_config_auth_mode(config.get(), NNG_TLS_AUTH_MODE_REQUIRED); rv != 0) {
        return std::unexpected(nng_error(rv));
    }
    if (mode == NNG_TLS_MODE_CLIENT) {
        if (int rv = nng_tls_config_server_name(config.get(), server_name.c_str()); rv != 0) {
            return std::unexpected(nng_error(rv));
        }
    }
    return config;
}

/// Owning wrapper for an nng aio.
struct Aio {
    nng_aio* aio{nullptr};

    Aio() = default;
    Aio(const Aio&) = delete;
    Aio& operator=(const Aio&) = delete;
    ~Aio() {
        if (aio) nng_aio_free(aio);
    }

    [[nodiscard]] bool init() {
        return nng_aio_alloc(&aio, nullptr, nullptr) == 0;
    }
};

/**
 * @brief Read exactly @p size bytes, or fail.
 * @return 0, or an nng error (NNG_ETIMEDOUT when @p timeout_ms passed with
 *         the bytes incomplete, NNG_ECLOSED when the peer closed).
 */
int stream_read_exact(
    nng_stream* stream,
    nng_aio* aio,
    std::uint8_t* buffer,
    std::size_t size,
    nng_duration timeout_ms) {
    std::size_t received = 0;
    while (received < size) {
        nng_iov iov{};
        iov.iov_buf = buffer + received;
        iov.iov_len = size - received;
        if (int rv = nng_aio_set_iov(aio, 1, &iov); rv != 0) return rv;
        nng_aio_set_timeout(aio, timeout_ms);
        nng_stream_recv(stream, aio);
        nng_aio_wait(aio);
        if (int rv = nng_aio_result(aio); rv != 0) return rv;
        const auto count = nng_aio_count(aio);
        if (count == 0) return NNG_ECLOSED;
        received += count;
    }
    return 0;
}

int stream_write_all(
    nng_stream* stream,
    nng_aio* aio,
    const std::uint8_t* buffer,
    std::size_t size,
    nng_duration timeout_ms) {
    std::size_t sent = 0;
    while (sent < size) {
        nng_iov iov{};
        iov.iov_buf = const_cast<std::uint8_t*>(buffer + sent);
        iov.iov_len = size - sent;
        if (int rv = nng_aio_set_iov(aio, 1, &iov); rv != 0) return rv;
        nng_aio_set_timeout(aio, timeout_ms);
        nng_stream_send(stream, aio);
        nng_aio_wait(aio);
        if (int rv = nng_aio_result(aio); rv != 0) return rv;
        const auto count = nng_aio_count(aio);
        if (count == 0) return NNG_ECLOSED;
        sent += count;
    }
    return 0;
}

/// Read one length-prefixed frame.
int stream_read_frame(
    nng_stream* stream,
    nng_aio* aio,
    std::vector<std::uint8_t>& frame,
    std::size_t max_frame_bytes,
    nng_duration timeout_ms) {
    std::uint8_t prefix[4];
    if (int rv = stream_read_exact(stream, aio, prefix, sizeof(prefix), timeout_ms); rv != 0) {
        return rv;
    }
    const std::uint32_t size = static_cast<std::uint32_t>(prefix[0])
        | (static_cast<std::uint32_t>(prefix[1]) << 8u)
        | (static_cast<std::uint32_t>(prefix[2]) << 16u)
        | (static_cast<std::uint32_t>(prefix[3]) << 24u);
    if (size == 0 || size > max_frame_bytes) return NNG_EMSGSIZE;
    frame.resize(size);
    return stream_read_exact(stream, aio, frame.data(), size, timeout_ms);
}

[[nodiscard]] std::vector<std::uint8_t> with_length_prefix(const std::vector<std::uint8_t>& frame) {
    std::vector<std::uint8_t> out;
    out.reserve(frame.size() + 4);
    const auto size = static_cast<std::uint32_t>(frame.size());
    out.push_back(static_cast<std::uint8_t>(size & 0xffu));
    out.push_back(static_cast<std::uint8_t>((size >> 8u) & 0xffu));
    out.push_back(static_cast<std::uint8_t>((size >> 16u) & 0xffu));
    out.push_back(static_cast<std::uint8_t>((size >> 24u) & 0xffu));
    out.insert(out.end(), frame.begin(), frame.end());
    return out;
}

// Streams take these from their dialer or listener. Not every transport has
// them (ipc does not); failures are fine.
void tune(nng_stream_dialer* dialer) {
    (void)nng_stream_dialer_set_bool(dialer, NNG_OPT_TCP_NODELAY, true);
    (void)nng_stream_dialer_set_bool(dialer, NNG_OPT_TCP_KEEPALIVE, true);
}

void tune(nng_stream_listener* listener) {
    (void)nng_stream_listener_set_bool(listener, NNG_OPT_TCP_NODELAY, true);
    (void)nng_stream_listener_set_bool(listener, NNG_OPT_TCP_KEEPALIVE, true);
}

[[nodiscard]] std::string describe_status(proto::HandshakeStatus status, const std::string& detail) {
    std::string base;
    switch (status) {
        case proto::HandshakeStatus::Ok: return {};
        case proto::HandshakeStatus::BadCookie: base = "remote node rejected cookie"; break;
        case proto::HandshakeStatus::Incompatible: base = "remote node rejected protocol version or feature flags"; break;
        case proto::HandshakeStatus::DuplicateNode: base = "remote node rejected duplicate node id or name"; break;
        case proto::HandshakeStatus::VersionMismatch: base = "remote node rejected runtime version or fingerprint"; break;
    }
    if (!detail.empty()) base += ": " + detail;
    return base;
}

} // namespace

class NodeTransport::Impl {
public:
    struct Connection {
        nng_stream* stream{nullptr};
        Aio recv_aio{};
        Aio send_aio{};
        std::atomic<bool> closed{false};
        /// Frames for the writer thread, each with its length prefix. After the
        /// handshake only the writer writes to the stream.
        std::mutex queue_mutex{};
        std::condition_variable queue_cv{};
        std::deque<std::vector<std::uint8_t>> queue{};
        std::size_t queued_bytes{0};
        bool writing{false};
        std::thread writer{};
        /// Dialled with reconnect: dial again when lost (see NodeTransport::connect).
        bool reconnect{false};
        /// Closed by disconnect_node or shutdown, so not to be reconnected.
        std::atomic<bool> closed_on_purpose{false};
        /// The entry in reconnecting_ made when this connection was lost, or 0
        /// (guarded by mutex_).
        std::uint64_t reconnect_id{0};
        /// Set by whoever unregisters the peer first, so node-down fires once.
        std::atomic<bool> unregistered{false};
        bool registered{false};
        std::string endpoint{};
        std::uint64_t remote_node_id{0};
        std::string remote_node_name{};
        std::uint32_t remote_feature_flags{0};
        /// The peer's tick interval from its handshake; 0 if it sent none.
        std::atomic<std::uint32_t> remote_tick_ms{0};

        ~Connection() {
            if (recv_aio.aio) nng_aio_stop(recv_aio.aio);
            if (send_aio.aio) nng_aio_stop(send_aio.aio);
            if (stream) nng_stream_free(stream);
        }
    };

    struct Listener {
        nng_stream_listener* listener{nullptr};
        Aio accept_aio{};
        std::thread thread{};
        std::string bound_endpoint{};

        ~Listener() {
            if (listener) nng_stream_listener_free(listener);
        }
    };

    struct PendingWhereis {
        std::uint64_t node_id{0};
        bool done{false};
        bool failed{false};
        std::optional<types::Pid> pid{};
    };

    Impl(std::uint64_t local_node_id, NodeTransport::Callbacks callbacks)
        : local_node_id_(local_node_id),
          callbacks_(std::move(callbacks)) {
        if (auto tick = env_integer("ETA_NODE_TICK_MS"); tick.has_value() && *tick > 0) {
            tick_interval_ = std::max(kMinimumTick, std::chrono::milliseconds(*tick));
        }
        if (auto max_frame = env_integer("ETA_NODE_MAX_FRAME_BYTES"); max_frame.has_value() && *max_frame > 64) {
            max_frame_bytes_ = static_cast<std::size_t>(*max_frame);
        }
        if (auto queue = env_integer("ETA_NODE_SEND_QUEUE_BYTES"); queue.has_value() && *queue > 0) {
            max_send_queue_bytes_ = static_cast<std::size_t>(*queue);
        }
        allow_version_mismatch_ = env_flag("ETA_NODE_ALLOW_VERSION_MISMATCH");
        ticker_ = std::thread([this] { ticker_loop(); });
    }

    ~Impl() {
        shutdown();
    }

    [[nodiscard]] bool configure(
        std::string node_name,
        std::string cookie,
        std::string* error_message) {
        if (node_name.empty()) {
            if (error_message) *error_message = "node name must be non-empty";
            return false;
        }

        std::lock_guard lock(mutex_);
        // The same identity again (e.g. a second node-listen) is not a change.
        if (node_name == node_name_ && cookie == cookie_) return true;
        if (!nodes_by_id_.empty()) {
            if (error_message) *error_message = "cannot reconfigure while connected";
            return false;
        }

        node_name_ = std::move(node_name);
        cookie_ = std::move(cookie);
        return true;
    }

    void apply_settings(const Settings& settings) {
        std::lock_guard lock(mutex_);
        if (settings.fingerprint.has_value()) fingerprint_ = *settings.fingerprint;
        if (settings.tick_interval.has_value()) {
            tick_interval_ = std::max(kMinimumTick, *settings.tick_interval);
        }
        if (settings.allow_insecure_remote.has_value()) allow_insecure_remote_ = *settings.allow_insecure_remote;
        if (settings.allow_version_mismatch.has_value()) allow_version_mismatch_ = *settings.allow_version_mismatch;
        if (settings.max_frame_bytes.has_value() && *settings.max_frame_bytes > 64) {
            max_frame_bytes_ = *settings.max_frame_bytes;
        }
        if (settings.max_send_queue_bytes.has_value() && *settings.max_send_queue_bytes > 0) {
            max_send_queue_bytes_ = *settings.max_send_queue_bytes;
        }
        if (settings.tls_cert_file.has_value()) tls_files_.cert = *settings.tls_cert_file;
        if (settings.tls_key_file.has_value()) tls_files_.key = *settings.tls_key_file;
        if (settings.tls_ca_file.has_value()) tls_files_.ca = *settings.tls_ca_file;
        ++settings_generation_;
        ticker_cv_.notify_all();
    }

    [[nodiscard]] std::string node_name() const {
        std::lock_guard lock(mutex_);
        return node_name_;
    }

    [[nodiscard]] std::uint64_t local_node_id() const noexcept {
        return local_node_id_;
    }

    [[nodiscard]] bool listen(
        std::string endpoint,
        std::string* error_message,
        std::string* bound_endpoint) {
        const auto fail = [error_message](std::string message) {
            if (error_message) *error_message = "node-listen: " + std::move(message);
            return false;
        };

        auto parsed = parse_endpoint(endpoint);
        if (!parsed) return fail(parsed.error());
        if (int rv = ensure_nng_initialized(); rv != 0) return fail(nng_error(rv));
        TlsFiles tls_files;
        {
            std::lock_guard lock(mutex_);
            if (shutting_down_) return fail("transport is shut down");
            if (node_name_.empty()) return fail("node is not configured");
            if (auto refused = check_endpoint_policy(*parsed, allow_insecure_remote_)) {
                return fail(*refused);
            }
            tls_files = tls_files_;
        }

        auto listener = std::make_shared<Listener>();
        if (int rv = nng_stream_listener_alloc(&listener->listener, endpoint.c_str()); rv != 0) {
            listener->listener = nullptr;
            return fail(nng_error(rv));
        }
        tune(listener->listener);
        if (parsed->tls()) {
            auto config = make_tls_config(tls_files, NNG_TLS_MODE_SERVER, {});
            if (!config) return fail(config.error());
            if (int rv = nng_stream_listener_set_tls(listener->listener, config->get()); rv != 0) {
                return fail(nng_error(rv));
            }
        }
        if (int rv = nng_stream_listener_listen(listener->listener); rv != 0) {
            return fail(nng_error(rv));
        }
        if (!listener->accept_aio.init()) return fail("out of memory");

        listener->bound_endpoint = endpoint;
        if (parsed->scheme != "ipc") {
            int port = 0;
            if (nng_stream_listener_get_int(listener->listener, NNG_OPT_BOUND_PORT, &port) == 0
                && port > 0) {
                const bool v6 = parsed->host.find(':') != std::string::npos;
                listener->bound_endpoint = parsed->scheme + "://"
                    + (v6 ? "[" + parsed->host + "]" : parsed->host)
                    + ":" + std::to_string(port);
            }
        }

        {
            std::lock_guard lock(mutex_);
            if (shutting_down_) {
                nng_stream_listener_close(listener->listener);
                return fail("transport is shut down");
            }
            listeners_.push_back(listener);
        }

        listener->thread = std::thread([this, listener] { accept_loop(listener); });
        if (bound_endpoint) *bound_endpoint = listener->bound_endpoint;
        return true;
    }

    [[nodiscard]] std::vector<std::string> listen_endpoints() const {
        std::lock_guard lock(mutex_);
        std::vector<std::string> out;
        out.reserve(listeners_.size());
        for (const auto& listener : listeners_) out.push_back(listener->bound_endpoint);
        return out;
    }

    /**
     * @p redial_of is the reconnecting_ id when reconnect_loop dials: the
     * connection is then registered only if that reconnect is still wanted,
     * so a disconnect_node during the handshake is not undone.
     */
    [[nodiscard]] bool connect(std::string endpoint, std::string* error_message, bool reconnect = false,
                               std::uint64_t redial_of = 0) {
        const auto fail = [error_message](std::string message) {
            if (error_message) *error_message = "node-connect: " + std::move(message);
            return false;
        };

        auto parsed = parse_endpoint(endpoint);
        if (!parsed) return fail(parsed.error());
        if (int rv = ensure_nng_initialized(); rv != 0) return fail(nng_error(rv));

        proto::Hello hello;
        TlsFiles tls_files;
        std::size_t max_frame = 0;
        bool allow_mismatch = false;
        {
            std::lock_guard lock(mutex_);
            if (shutting_down_) return fail("transport is shut down");
            if (node_name_.empty()) return fail("node is not configured");
            if (auto refused = check_endpoint_policy(*parsed, allow_insecure_remote_)) {
                return fail(*refused);
            }
            hello.feature_flags = proto::kFeaturesSupported;
            hello.node_id = local_node_id_;
            hello.tick_ms = static_cast<std::uint32_t>(tick_interval_.count());
            hello.node_name = node_name_;
            hello.cookie = cookie_;
            hello.runtime_version = NodeTransport::runtime_version();
            hello.fingerprint = fingerprint_;
            max_frame = max_frame_bytes_;
            allow_mismatch = allow_version_mismatch_;
            tls_files = tls_files_;
        }

        nng_stream_dialer* dialer = nullptr;
        if (int rv = nng_stream_dialer_alloc(&dialer, endpoint.c_str()); rv != 0) {
            return fail(nng_error(rv));
        }
        tune(dialer);
        if (parsed->tls()) {
            auto config = make_tls_config(tls_files, NNG_TLS_MODE_CLIENT, parsed->host);
            int rv = config ? nng_stream_dialer_set_tls(dialer, config->get()) : 0;
            if (!config || rv != 0) {
                nng_stream_dialer_free(dialer);
                return fail(config ? nng_error(rv) : config.error());
            }
        }
        Aio dial_aio;
        if (!dial_aio.init()) {
            nng_stream_dialer_free(dialer);
            return fail("out of memory");
        }
        nng_aio_set_timeout(dial_aio.aio, static_cast<nng_duration>(
            std::chrono::duration_cast<std::chrono::milliseconds>(kHandshakeTimeout).count()));
        nng_stream_dialer_dial(dialer, dial_aio.aio);
        nng_aio_wait(dial_aio.aio);
        if (int rv = nng_aio_result(dial_aio.aio); rv != 0) {
            nng_stream_dialer_free(dialer);
            return fail(nng_error(rv));
        }
        auto* stream = static_cast<nng_stream*>(nng_aio_get_output(dial_aio.aio, 0));
        nng_stream_dialer_free(dialer);
        if (!stream) return fail("dial produced no stream");

        auto connection = std::make_shared<Connection>();
        connection->stream = stream;
        connection->endpoint = endpoint;
        connection->reconnect = reconnect;
        if (!connection->recv_aio.init() || !connection->send_aio.init()) {
            return fail("out of memory");
        }

        const auto handshake_ms = static_cast<nng_duration>(
            std::chrono::duration_cast<std::chrono::milliseconds>(kHandshakeTimeout).count());
        const auto hello_frame = with_length_prefix(proto::encode(hello));
        if (int rv = stream_write_all(
                stream, connection->send_aio.aio, hello_frame.data(), hello_frame.size(), handshake_ms);
            rv != 0) {
            return fail(nng_error(rv));
        }

        // The listener registers us before it acknowledges, so its ticker may
        // get a Tick in first: skip those until the HelloAck arrives.
        std::vector<std::uint8_t> frame;
        const auto deadline = std::chrono::steady_clock::now() + kHandshakeTimeout;
        for (;;) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now());
            if (left.count() <= 0) return fail("handshake timeout");
            if (int rv = stream_read_frame(
                    stream, connection->recv_aio.aio, frame, max_frame,
                    static_cast<nng_duration>(left.count()));
                rv != 0) {
                return fail(rv == NNG_ETIMEDOUT ? std::string("handshake timeout") : nng_error(rv));
            }
            if (proto::peek_frame_type(frame) != proto::FrameType::Tick) break;
        }
        auto ack = proto::decode_hello_ack(frame);
        if (!ack.has_value()) {
            return fail("remote node sent an unreadable handshake (different protocol version?)");
        }
        if (ack->status != proto::HandshakeStatus::Ok) {
            return fail(describe_status(ack->status, ack->detail));
        }
        if ((ack->feature_flags & proto::kFeaturesSupported) != proto::kFeaturesSupported) {
            return fail("remote node lacks required features");
        }
        // The listener checked us; check it too, so both sides agree.
        if (auto mismatch = version_mismatch(ack->runtime_version, ack->fingerprint, allow_mismatch)) {
            return fail(*mismatch);
        }

        connection->remote_node_id = ack->node_id;
        connection->remote_tick_ms.store(ack->tick_ms, std::memory_order_relaxed);
        connection->remote_node_name = std::move(ack->node_name);
        connection->remote_feature_flags = ack->feature_flags;

        std::optional<ConnectedNode> node_up;
        {
            std::lock_guard lock(mutex_);
            if (shutting_down_) return fail("transport is shut down");
            if (redial_of != 0 &&
                std::none_of(reconnecting_.begin(), reconnecting_.end(),
                             [redial_of](const auto& entry) { return entry.second == redial_of; })) {
                return fail("reconnect cancelled");
            }
            if (auto dup = duplicate_reason_locked(connection->remote_node_id, connection->remote_node_name)) {
                return fail(*dup);
            }
            node_up = register_locked(connection);
            all_connections_.push_back(connection);
            ++active_connections_;
        }

        start_writer(connection);
        start_reader(connection);
        if (node_up.has_value() && callbacks_.node_up) callbacks_.node_up(*node_up);
        return true;
    }

    [[nodiscard]] bool disconnect_node(std::string_view node_name) {
        std::shared_ptr<Connection> connection;
        bool was_reconnecting = false;
        {
            std::lock_guard lock(mutex_);
            was_reconnecting = reconnecting_.erase(std::string(node_name)) > 0;
            auto by_name = ids_by_name_.find(std::string(node_name));
            if (by_name != ids_by_name_.end()) {
                auto by_id = connections_by_id_.find(by_name->second);
                if (by_id != connections_by_id_.end()) connection = by_id->second;
            }
            /**
             * Under the lock, so a loss being unregistered at the same moment
             * either sees this and plans no reconnect, or has already planned
             * one, which was erased above.
             */
            if (connection) connection->closed_on_purpose.store(true, std::memory_order_release);
        }
        if (was_reconnecting) reconnect_cv_.notify_all();
        if (!connection) return was_reconnecting;
        flush(*connection, std::chrono::steady_clock::now() + kFlushTimeout);
        // Report the node down now, so callers see it gone when this returns.
        unregister_and_notify(connection, NodeDownReason::Disconnected);
        close_stream(*connection);
        return true;
    }

    [[nodiscard]] std::vector<ConnectedNode> connected_nodes() const {
        std::lock_guard lock(mutex_);
        std::vector<ConnectedNode> out;
        out.reserve(nodes_by_id_.size());
        for (const auto& [_, node] : nodes_by_id_) out.push_back(node);
        std::sort(out.begin(), out.end(), [](const ConnectedNode& lhs, const ConnectedNode& rhs) {
            return lhs.node_name < rhs.node_name;
        });
        return out;
    }

    [[nodiscard]] SendResult send_remote(
        const types::Pid& from,
        const types::Pid& to,
        BinaryMessage payload) {
        auto connection = route_by_id(to.node_id);
        if (!connection) return no_route("no connection to destination node");

        proto::ActorMessage message;
        message.feature_flags = proto::kFeatureRemoteSend;
        message.from = from;
        message.to = to;
        message.payload = std::move(payload);
        return send_frame(connection, proto::encode(message), true);
    }

    [[nodiscard]] SendResult send_named(
        const types::Pid& from,
        std::string_view node_name,
        std::string_view name,
        BinaryMessage payload) {
        auto connection = route_by_name(node_name);
        if (!connection) return no_route("not connected to node '" + std::string(node_name) + "'");

        proto::NamedMessage message;
        message.feature_flags = proto::kFeatureNamedSend;
        message.from = from;
        message.name = std::string(name);
        message.payload = std::move(payload);
        return send_frame(connection, proto::encode(message), true);
    }

    [[nodiscard]] std::expected<std::optional<types::Pid>, std::string> whereis_remote(
        std::string_view node_name,
        std::string_view name,
        std::chrono::milliseconds timeout) {
        auto connection = route_by_name(node_name);
        if (!connection) {
            return std::unexpected("not connected to node '" + std::string(node_name) + "'");
        }

        const auto request_id = next_request_id_.fetch_add(1, std::memory_order_relaxed);
        {
            std::lock_guard lock(whereis_mutex_);
            pending_whereis_[request_id] = PendingWhereis{.node_id = connection->remote_node_id};
        }

        proto::WhereisRequest request;
        request.feature_flags = proto::kFeatureWhereis;
        request.request_id = request_id;
        request.name = std::string(name);
        auto sent = send_frame(connection, proto::encode(request));
        if (sent.code != SendResultCode::Delivered) {
            std::lock_guard lock(whereis_mutex_);
            pending_whereis_.erase(request_id);
            return std::unexpected(sent.detail.empty() ? std::string("send failed") : sent.detail);
        }

        std::unique_lock lock(whereis_mutex_);
        const bool answered = whereis_cv_.wait_for(lock, timeout, [&] {
            auto it = pending_whereis_.find(request_id);
            return it == pending_whereis_.end() || it->second.done;
        });
        auto it = pending_whereis_.find(request_id);
        if (it == pending_whereis_.end()) return std::unexpected("whereis request was dropped");
        const auto result = it->second;
        pending_whereis_.erase(it);
        if (!answered || !result.done) return std::unexpected("whereis timed out");
        if (result.failed) return std::unexpected("connection to node lost");
        return result.pid;
    }

    [[nodiscard]] SendResult send_remote_monitor(
        const types::Pid& watcher,
        const types::Pid& target,
        MonitorRef monitor_ref) {
        auto connection = route_by_id(target.node_id);
        if (!connection) return no_route("no connection to target node");

        proto::MonitorControl message;
        message.feature_flags = proto::kFeatureRemoteMonitor;
        message.monitor_ref = monitor_ref;
        message.watcher = watcher;
        message.target = target;
        return send_frame(connection, proto::encode(proto::FrameType::MonitorRequest, message));
    }

    [[nodiscard]] SendResult send_remote_demonitor(
        const types::Pid& watcher,
        const types::Pid& target,
        MonitorRef monitor_ref) {
        auto connection = route_by_id(target.node_id);
        if (!connection) return no_route("no connection to target node");

        proto::MonitorControl message;
        message.feature_flags = proto::kFeatureRemoteMonitor;
        message.monitor_ref = monitor_ref;
        message.watcher = watcher;
        message.target = target;
        return send_frame(connection, proto::encode(proto::FrameType::DemonitorRequest, message));
    }

    [[nodiscard]] SendResult send_remote_down(RemoteDownSignal signal) {
        auto connection = route_by_id(signal.watcher.node_id);
        if (!connection) return no_route("no connection to watcher node");

        proto::Down message;
        message.feature_flags = proto::kFeatureRemoteMonitor;
        message.monitor_ref = signal.monitor_ref;
        message.watcher = signal.watcher;
        message.target = signal.target;
        message.reason_kind = static_cast<std::uint8_t>(signal.reason_kind);
        message.reason_payload = std::move(signal.reason_payload);
        return send_frame(connection, proto::encode(message));
    }

    [[nodiscard]] SendResult send_remote_link(const types::Pid& from, const types::Pid& to, bool link) {
        auto connection = route_by_id(to.node_id);
        if (!connection) return no_route("no connection to the linked node");
        proto::LinkControl message;
        message.feature_flags = proto::kFeatureRemoteLink;
        message.from = from;
        message.to = to;
        return send_frame(
            connection,
            proto::encode(link ? proto::FrameType::LinkRequest : proto::FrameType::UnlinkRequest, message));
    }

    [[nodiscard]] SendResult send_remote_exit(RemoteExitSignal signal) {
        auto connection = route_by_id(signal.to.node_id);
        if (!connection) return no_route("no connection to the linked node");
        proto::Exit message;
        message.feature_flags = proto::kFeatureRemoteLink;
        message.from = signal.from;
        message.to = signal.to;
        message.reason_kind = static_cast<std::uint8_t>(signal.reason_kind);
        message.reason_payload = std::move(signal.reason_payload);
        return send_frame(connection, proto::encode(message));
    }

    void shutdown() {
        std::vector<std::shared_ptr<Listener>> listeners;
        std::vector<std::shared_ptr<Connection>> connections;
        if (shutdown_called_.exchange(true, std::memory_order_acq_rel)) return;
        {
            std::lock_guard lock(mutex_);
            shutting_down_ = true;
            listeners.swap(listeners_);
            connections.assign(all_connections_.begin(), all_connections_.end());
        }
        ticker_cv_.notify_all();
        reconnect_cv_.notify_all();
        if (ticker_.joinable() && ticker_.get_id() != std::this_thread::get_id()) ticker_.join();

        for (auto& listener : listeners) {
            nng_stream_listener_close(listener->listener);
            if (listener->thread.joinable()) listener->thread.join();
        }

        // Let queued frames go out first (an actor that sent and then exited
        // expects them delivered), within one bound for all peers.
        const auto flush_deadline = std::chrono::steady_clock::now() + kFlushTimeout;
        for (auto& connection : connections) {
            connection->closed_on_purpose.store(true, std::memory_order_release);
            flush(*connection, flush_deadline);
        }

        for (auto& connection : connections) {
            unregister_and_notify(connection, NodeDownReason::Disconnected);
            close_stream(*connection);
        }

        // Reader and reconnect threads are detached; wait until every one has finished with us.
        std::unique_lock lock(mutex_);
        threads_cv_.wait(lock, [this] { return active_connections_ == 0; });
        all_connections_.clear();
    }

private:
    [[nodiscard]] static SendResult no_route(std::string detail) {
        return SendResult{.code = SendResultCode::NoRoute, .detail = std::move(detail)};
    }

    [[nodiscard]] std::shared_ptr<Connection> route_by_id(std::uint64_t node_id) const {
        std::lock_guard lock(mutex_);
        auto it = connections_by_id_.find(node_id);
        if (it == connections_by_id_.end()) return nullptr;
        return it->second;
    }

    [[nodiscard]] std::shared_ptr<Connection> route_by_name(std::string_view node_name) const {
        std::lock_guard lock(mutex_);
        auto by_name = ids_by_name_.find(std::string(node_name));
        if (by_name == ids_by_name_.end()) return nullptr;
        auto it = connections_by_id_.find(by_name->second);
        if (it == connections_by_id_.end()) return nullptr;
        return it->second;
    }

    [[nodiscard]] std::chrono::milliseconds silence_timeout() const {
        std::lock_guard lock(mutex_);
        return tick_interval_ * kSilenceTicks;
    }

    /// How long `connection` may stay silent: four of the slower of our tick and the peer's.
    [[nodiscard]] std::chrono::milliseconds silence_timeout(const Connection& connection) const {
        const auto remote = std::chrono::milliseconds(connection.remote_tick_ms.load(std::memory_order_relaxed));
        std::lock_guard lock(mutex_);
        return std::max(tick_interval_, remote) * kSilenceTicks;
    }

    /**
     * @brief Queue one frame for the connection's writer thread.
     *
     * Never waits on the peer. An actor message is refused (PeerBusy) when
     * the queue already holds frames and this one would take it past the
     * limit; control frames always go in, as dropping one would leave a
     * monitor or a whereis waiting for ever.
     */
    [[nodiscard]] SendResult send_frame(
        const std::shared_ptr<Connection>& connection,
        const std::vector<std::uint8_t>& frame,
        bool is_actor_message = false) {
        if (connection->closed.load(std::memory_order_acquire)) {
            return no_route("connection is closed");
        }
        std::size_t limit = 0;
        {
            std::lock_guard lock(mutex_);
            limit = max_send_queue_bytes_;
        }
        auto bytes = with_length_prefix(frame);
        {
            std::lock_guard queue_lock(connection->queue_mutex);
            if (connection->closed.load(std::memory_order_acquire)) {
                return no_route("connection is closed");
            }
            if (is_actor_message && connection->queued_bytes > 0
                && connection->queued_bytes + bytes.size() > limit) {
                return SendResult{
                    .code = SendResultCode::PeerBusy,
                    .detail = "the send queue to node '" + connection->remote_node_name + "' is full"};
            }
            connection->queued_bytes += bytes.size();
            connection->queue.push_back(std::move(bytes));
        }
        connection->queue_cv.notify_all();
        return SendResult{.code = SendResultCode::Delivered, .detail = {}};
    }

    /**
     * @brief Queue one Tick, unless the connection is already sending (that
     *        traffic keeps the peer's silence timer reset anyway).
     */
    void send_tick(const std::shared_ptr<Connection>& connection, const std::vector<std::uint8_t>& bytes) {
        {
            std::lock_guard queue_lock(connection->queue_mutex);
            if (connection->closed.load(std::memory_order_acquire)) return;
            if (connection->writing || !connection->queue.empty()) return;
            connection->queued_bytes += bytes.size();
            connection->queue.push_back(bytes);
        }
        connection->queue_cv.notify_all();
    }

    /**
     * @brief Write queued frames until the connection closes. A write that
     *        takes longer than the silence timeout closes the connection:
     *        the peer would declare us down by then anyway.
     */
    void writer_loop(const std::shared_ptr<Connection>& connection) {
        for (;;) {
            std::vector<std::uint8_t> bytes;
            {
                std::unique_lock queue_lock(connection->queue_mutex);
                connection->queue_cv.wait(queue_lock, [&] {
                    return connection->closed.load(std::memory_order_acquire) || !connection->queue.empty();
                });
                if (connection->closed.load(std::memory_order_acquire)) {
                    connection->queue.clear();
                    connection->queued_bytes = 0;
                    connection->queue_cv.notify_all();
                    return;
                }
                bytes = std::move(connection->queue.front());
                connection->queue.pop_front();
                connection->writing = true;
            }
            const auto timeout = static_cast<nng_duration>(std::max<std::int64_t>(
                silence_timeout().count(),
                std::chrono::duration_cast<std::chrono::milliseconds>(kHandshakeTimeout).count()));
            const int rv = stream_write_all(
                connection->stream, connection->send_aio.aio, bytes.data(), bytes.size(), timeout);
            {
                std::lock_guard queue_lock(connection->queue_mutex);
                connection->queued_bytes -= bytes.size();
                connection->writing = false;
            }
            connection->queue_cv.notify_all();
            if (rv != 0) close_stream(*connection);
        }
    }

    void start_writer(const std::shared_ptr<Connection>& connection) {
        connection->writer = std::thread([this, connection] { writer_loop(connection); });
    }

    /// Called by the connection's own thread once its reader is done.
    static void join_writer(Connection& connection) {
        if (connection.writer.joinable()) connection.writer.join();
    }

    /// Wait until everything queued has been written, the connection has
    /// closed, or `deadline` has passed.
    static void flush(Connection& connection, std::chrono::steady_clock::time_point deadline) {
        std::unique_lock queue_lock(connection.queue_mutex);
        connection.queue_cv.wait_until(queue_lock, deadline, [&] {
            return connection.closed.load(std::memory_order_acquire)
                || (connection.queue.empty() && !connection.writing);
        });
    }

    void close_stream(Connection& connection) {
        if (connection.closed.exchange(true, std::memory_order_acq_rel)) return;
        // Wake the writer (and any flush); the lock orders this with their checks.
        {
            std::lock_guard queue_lock(connection.queue_mutex);
        }
        connection.queue_cv.notify_all();
        // Aborts the reader's pending receive and any write; the threads then clean up.
        nng_stream_close(connection.stream);
    }

    /**
     * @brief Why a peer with this id and name cannot join, if it cannot.
     */
    [[nodiscard]] std::optional<std::string> duplicate_reason_locked(
        std::uint64_t node_id,
        const std::string& node_name) const {
        if (node_id == 0) return "peer sent node id 0";
        if (node_name.empty()) return "peer sent an empty node name";
        if (node_id == local_node_id_) return "peer has the same node id as this node";
        if (node_name == node_name_) return "peer has the same node name as this node ('" + node_name + "')";
        if (nodes_by_id_.contains(node_id)) return "a node with id " + std::to_string(node_id) + " is already connected";
        if (ids_by_name_.contains(node_name)) return "a node named '" + node_name + "' is already connected";
        return std::nullopt;
    }

    [[nodiscard]] std::optional<std::string> version_mismatch(
        const std::string& remote_version,
        const std::string& remote_fingerprint,
        bool allow_version_mismatch) const {
        std::string local_fingerprint;
        {
            std::lock_guard lock(mutex_);
            local_fingerprint = fingerprint_;
        }
        if (!allow_version_mismatch) {
            const auto local_release = proto::release_of(NodeTransport::runtime_version());
            const auto remote_release = proto::release_of(remote_version);
            if (local_release != remote_release) {
                return "runtime release " + remote_release + " differs from ours (" + local_release + ")";
            }
        }
        if (local_fingerprint != remote_fingerprint) {
            return "application fingerprint '" + remote_fingerprint + "' differs from ours ('"
                + local_fingerprint + "')";
        }
        return std::nullopt;
    }

    [[nodiscard]] std::optional<ConnectedNode> register_locked(const std::shared_ptr<Connection>& connection) {
        ConnectedNode node;
        node.node_id = connection->remote_node_id;
        node.node_name = connection->remote_node_name;
        node.endpoint = connection->endpoint;
        nodes_by_id_[node.node_id] = node;
        ids_by_name_[node.node_name] = node.node_id;
        connections_by_id_[node.node_id] = connection;
        connection->registered = true;
        return node;
    }

    /**
     * @brief Remove a registered peer and report it down, exactly once.
     */
    void unregister_and_notify(const std::shared_ptr<Connection>& connection, NodeDownReason reason) {
        if (connection->unregistered.exchange(true, std::memory_order_acq_rel)) return;
        std::optional<ConnectedNode> removed;
        {
            std::lock_guard lock(mutex_);
            if (connection->registered) {
                auto it = nodes_by_id_.find(connection->remote_node_id);
                if (it != nodes_by_id_.end()) {
                    removed = it->second;
                    nodes_by_id_.erase(it);
                }
                auto name_it = ids_by_name_.find(connection->remote_node_name);
                if (name_it != ids_by_name_.end() && name_it->second == connection->remote_node_id) {
                    ids_by_name_.erase(name_it);
                }
                auto conn_it = connections_by_id_.find(connection->remote_node_id);
                if (conn_it != connections_by_id_.end() && conn_it->second == connection) {
                    connections_by_id_.erase(conn_it);
                }
                /**
                 * Plan the reconnect in the same step that removes the node, so
                 * a disconnect_node from now on finds it in reconnecting_ and
                 * cancels it; maybe_reconnect starts the dialling later.
                 */
                if (connection->reconnect && !shutting_down_ &&
                    !connection->closed_on_purpose.load(std::memory_order_acquire)) {
                    connection->reconnect_id = ++next_reconnect_id_;
                    reconnecting_[connection->remote_node_name] = connection->reconnect_id;
                }
            }
        }
        fail_pending_whereis(connection->remote_node_id);
        if (removed.has_value() && callbacks_.node_down) callbacks_.node_down(*removed, reason);
    }

    void fail_pending_whereis(std::uint64_t node_id) {
        {
            std::lock_guard lock(whereis_mutex_);
            for (auto& [_, pending] : pending_whereis_) {
                if (pending.node_id == node_id && !pending.done) {
                    pending.done = true;
                    pending.failed = true;
                }
            }
        }
        whereis_cv_.notify_all();
    }

    void start_reader(const std::shared_ptr<Connection>& connection) {
        std::thread([this, connection] {
            reader_loop(connection);
            join_writer(*connection);
            maybe_reconnect(*connection);
            finish_connection_thread(connection);
        }).detach();
    }

    void finish_connection_thread(const std::shared_ptr<Connection>& connection) {
        std::lock_guard lock(mutex_);
        all_connections_.erase(
            std::remove(all_connections_.begin(), all_connections_.end(), connection),
            all_connections_.end());
        --active_connections_;
        threads_cv_.notify_all();
    }

    /**
     * @brief After a lost connection dialled with reconnect, start dialling
     *        its endpoint again: the reconnect unregister_and_notify planned,
     *        unless disconnect_node has cancelled it since.
     */
    void maybe_reconnect(const Connection& connection) {
        std::uint64_t id = 0;
        {
            std::lock_guard lock(mutex_);
            id = connection.reconnect_id;
            if (id == 0) return;
            auto it = reconnecting_.find(connection.remote_node_name);
            if (it == reconnecting_.end() || it->second != id) return;
            if (shutting_down_) {
                reconnecting_.erase(it);
                return;
            }
            ++active_connections_;
        }
        std::thread([this, endpoint = connection.endpoint, name = connection.remote_node_name, id] {
            reconnect_loop(endpoint, name, id);
        }).detach();
    }

    /**
     * @brief Dial @p endpoint with exponential backoff (and jitter, so many
     *        nodes that lost the same peer do not all dial at once) until
     *        connected, the reconnect is cancelled, or shutdown.
     */
    void reconnect_loop(const std::string& endpoint, const std::string& name, std::uint64_t id) {
        const auto wanted = [this, &name, id] {
            auto it = reconnecting_.find(name);
            return !shutting_down_ && it != reconnecting_.end() && it->second == id;
        };
        std::mt19937_64 random(id ^ static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count()));
        std::uniform_real_distribution<double> jitter(0.75, 1.25);
        std::chrono::milliseconds delay = kReconnectFirst;
        for (;;) {
            {
                std::unique_lock lock(mutex_);
                const auto wait = std::chrono::milliseconds(
                    static_cast<std::int64_t>(static_cast<double>(delay.count()) * jitter(random)));
                reconnect_cv_.wait_for(lock, wait, [&] { return !wanted(); });
                if (!wanted()) break;
            }
            std::string error;
            if (connect(endpoint, &error, true, id)) break;
            delay = std::min<std::chrono::milliseconds>(delay * 2, kReconnectMax);
        }
        {
            std::lock_guard lock(mutex_);
            if (auto it = reconnecting_.find(name); it != reconnecting_.end() && it->second == id) {
                reconnecting_.erase(it);
            }
            --active_connections_;
        }
        threads_cv_.notify_all();
    }

    void accept_loop(const std::shared_ptr<Listener>& listener) {
        for (;;) {
            nng_stream_listener_accept(listener->listener, listener->accept_aio.aio);
            nng_aio_wait(listener->accept_aio.aio);
            const int rv = nng_aio_result(listener->accept_aio.aio);
            if (rv == NNG_ECLOSED || rv == NNG_ECANCELED || rv == NNG_ESTOPPED) break;
            {
                std::lock_guard lock(mutex_);
                if (shutting_down_) {
                    if (rv == 0) {
                        auto* stream = static_cast<nng_stream*>(nng_aio_get_output(listener->accept_aio.aio, 0));
                        if (stream) nng_stream_free(stream);
                    }
                    break;
                }
            }
            if (rv != 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            auto* stream = static_cast<nng_stream*>(nng_aio_get_output(listener->accept_aio.aio, 0));
            if (!stream) continue;

            auto connection = std::make_shared<Connection>();
            connection->stream = stream;
            connection->endpoint = listener->bound_endpoint;
            if (!connection->recv_aio.init() || !connection->send_aio.init()) continue;

            {
                std::lock_guard lock(mutex_);
                ++active_connections_;
                all_connections_.push_back(connection);
            }
            std::thread([this, connection] {
                if (accept_handshake(connection)) {
                    start_writer(connection);
                    reader_loop(connection);
                    join_writer(*connection);
                }
                finish_connection_thread(connection);
            }).detach();
        }
    }

    void send_ack(
        const std::shared_ptr<Connection>& connection,
        proto::HandshakeStatus status,
        std::string detail) {
        proto::HelloAck ack;
        ack.feature_flags = proto::kFeaturesSupported;
        ack.status = status;
        ack.node_id = local_node_id_;
        ack.runtime_version = NodeTransport::runtime_version();
        ack.detail = std::move(detail);
        {
            std::lock_guard lock(mutex_);
            ack.node_name = node_name_;
            ack.fingerprint = fingerprint_;
            ack.tick_ms = static_cast<std::uint32_t>(tick_interval_.count());
        }
        // Written here, before the writer thread starts: the ack goes first.
        const auto bytes = with_length_prefix(proto::encode(ack));
        (void)stream_write_all(
            connection->stream,
            connection->send_aio.aio,
            bytes.data(),
            bytes.size(),
            static_cast<nng_duration>(
                std::chrono::duration_cast<std::chrono::milliseconds>(kHandshakeTimeout).count()));
    }

    /**
     * @brief Listener side of the handshake. On refusal the peer gets a
     *        HelloAck saying why, and node-down monitors hear about it.
     */
    [[nodiscard]] bool accept_handshake(const std::shared_ptr<Connection>& connection) {
        std::size_t max_frame = 0;
        bool allow_mismatch = false;
        std::string cookie;
        {
            std::lock_guard lock(mutex_);
            max_frame = max_frame_bytes_;
            allow_mismatch = allow_version_mismatch_;
            cookie = cookie_;
        }

        std::vector<std::uint8_t> frame;
        const auto handshake_ms = static_cast<nng_duration>(
            std::chrono::duration_cast<std::chrono::milliseconds>(kHandshakeTimeout).count());
        if (stream_read_frame(connection->stream, connection->recv_aio.aio, frame, max_frame, handshake_ms) != 0) {
            close_stream(*connection);
            return false;
        }

        const auto refuse = [&](proto::HandshakeStatus status,
                                std::string detail,
                                std::optional<NodeDownReason> report,
                                const proto::Hello* hello) {
            send_ack(connection, status, detail);
            if (report.has_value() && hello && callbacks_.node_down) {
                ConnectedNode node;
                node.node_id = hello->node_id;
                node.node_name = hello->node_name;
                node.endpoint = connection->endpoint;
                callbacks_.node_down(node, *report);
            }
            close_stream(*connection);
            return false;
        };

        auto hello = proto::decode_hello(frame);
        if (!hello.has_value()) {
            return refuse(proto::HandshakeStatus::Incompatible,
                          "unreadable hello (protocol version " + std::to_string(proto::kProtocolVersion)
                              + " expected)",
                          std::nullopt, nullptr);
        }
        if ((hello->feature_flags & proto::kFeaturesSupported) != proto::kFeaturesSupported) {
            return refuse(proto::HandshakeStatus::Incompatible, "missing required features",
                          NodeDownReason::Incompatible, &*hello);
        }
        if (!proto::constant_time_equal(hello->cookie, cookie)) {
            return refuse(proto::HandshakeStatus::BadCookie, {}, NodeDownReason::BadCookie, &*hello);
        }
        if (auto mismatch = version_mismatch(hello->runtime_version, hello->fingerprint, allow_mismatch)) {
            return refuse(proto::HandshakeStatus::VersionMismatch, *mismatch,
                          NodeDownReason::Incompatible, &*hello);
        }

        connection->remote_node_id = hello->node_id;
        connection->remote_tick_ms.store(hello->tick_ms, std::memory_order_relaxed);
        connection->remote_node_name = hello->node_name;
        connection->remote_feature_flags = hello->feature_flags;

        std::optional<ConnectedNode> node_up;
        std::optional<std::string> duplicate;
        bool stopping = false;
        {
            std::lock_guard lock(mutex_);
            stopping = shutting_down_;
            if (!stopping) {
                duplicate = duplicate_reason_locked(hello->node_id, hello->node_name);
                if (!duplicate) node_up = register_locked(connection);
            }
        }
        if (stopping) {
            close_stream(*connection);
            return false;
        }
        if (duplicate) {
            // Not reported as node-down: the node already connected is still up.
            return refuse(proto::HandshakeStatus::DuplicateNode, *duplicate, std::nullopt, nullptr);
        }

        // Register before acknowledging, so the peer can send at once.
        send_ack(connection, proto::HandshakeStatus::Ok, {});
        if (node_up.has_value() && callbacks_.node_up) callbacks_.node_up(*node_up);
        return true;
    }

    void reader_loop(const std::shared_ptr<Connection>& connection) {
        NodeDownReason reason = NodeDownReason::Disconnected;
        std::vector<std::uint8_t> frame;
        for (;;) {
            if (connection->closed.load(std::memory_order_acquire)) break;
            std::size_t max_frame = 0;
            {
                std::lock_guard lock(mutex_);
                max_frame = max_frame_bytes_;
            }
            const int rv = stream_read_frame(
                connection->stream,
                connection->recv_aio.aio,
                frame,
                max_frame,
                static_cast<nng_duration>(silence_timeout(*connection).count()));
            if (rv == NNG_ETIMEDOUT) {
                reason = NodeDownReason::Timeout;
                break;
            }
            if (rv != 0) break;
            handle_frame(connection, frame);
        }
        unregister_and_notify(connection, reason);
        close_stream(*connection);
    }

    void handle_frame(const std::shared_ptr<Connection>& connection, std::span<const std::uint8_t> frame) {
        const auto type = proto::peek_frame_type(frame);
        if (!type.has_value()) return;
        const auto remote_id = connection->remote_node_id;

        switch (*type) {
            case proto::FrameType::Tick:
                return;

            case proto::FrameType::ActorMessage: {
                auto message = proto::decode_actor_message(frame);
                if (!message || message->to.node_id != local_node_id_) return;
                if (callbacks_.deliver_message) {
                    (void)callbacks_.deliver_message(message->to, std::move(message->payload));
                }
                return;
            }

            case proto::FrameType::NamedMessage: {
                auto message = proto::decode_named_message(frame);
                if (!message) return;
                if (callbacks_.deliver_named) {
                    (void)callbacks_.deliver_named(message->name, std::move(message->payload));
                }
                return;
            }

            case proto::FrameType::WhereisRequest: {
                auto request = proto::decode_whereis_request(frame);
                if (!request) return;
                proto::WhereisReply reply;
                reply.feature_flags = proto::kFeatureWhereis;
                reply.request_id = request->request_id;
                if (callbacks_.lookup_name) {
                    if (auto pid = callbacks_.lookup_name(request->name)) {
                        reply.found = true;
                        reply.pid = *pid;
                    }
                }
                (void)send_frame(connection, proto::encode(reply));
                return;
            }

            case proto::FrameType::WhereisReply: {
                auto reply = proto::decode_whereis_reply(frame);
                if (!reply) return;
                {
                    std::lock_guard lock(whereis_mutex_);
                    auto it = pending_whereis_.find(reply->request_id);
                    if (it == pending_whereis_.end() || it->second.node_id != remote_id) return;
                    it->second.done = true;
                    if (reply->found) it->second.pid = reply->pid;
                }
                whereis_cv_.notify_all();
                return;
            }

            case proto::FrameType::MonitorRequest:
            case proto::FrameType::DemonitorRequest: {
                auto request = proto::decode_monitor_control(frame, *type);
                if (!request) return;
                if (request->target.node_id != local_node_id_) return;
                if (request->watcher.node_id != remote_id) return;
                if (*type == proto::FrameType::MonitorRequest) {
                    if (callbacks_.remote_monitor) {
                        callbacks_.remote_monitor(request->watcher, request->target, request->monitor_ref);
                    }
                } else if (callbacks_.remote_demonitor) {
                    callbacks_.remote_demonitor(request->watcher, request->target, request->monitor_ref);
                }
                return;
            }

            case proto::FrameType::DownSignal: {
                auto down = proto::decode_down(frame);
                if (!down) return;
                if (down->watcher.node_id != local_node_id_) return;
                if (down->target.node_id != remote_id) return;
                if (down->reason_kind > static_cast<std::uint8_t>(RemoteDownReasonKind::MailboxFull)) return;
                if (callbacks_.remote_down) {
                    RemoteDownSignal signal;
                    signal.watcher = down->watcher;
                    signal.target = down->target;
                    signal.monitor_ref = down->monitor_ref;
                    signal.reason_kind = static_cast<RemoteDownReasonKind>(down->reason_kind);
                    signal.reason_payload = std::move(down->reason_payload);
                    callbacks_.remote_down(signal);
                }
                return;
            }

            case proto::FrameType::LinkRequest:
            case proto::FrameType::UnlinkRequest: {
                auto request = proto::decode_link_control(frame, *type);
                if (!request) return;
                if (request->to.node_id != local_node_id_ || request->from.node_id != remote_id) return;
                const auto& callback = *type == proto::FrameType::LinkRequest
                    ? callbacks_.remote_link
                    : callbacks_.remote_unlink;
                if (callback) callback(request->from, request->to);
                return;
            }

            case proto::FrameType::ExitSignal: {
                auto exit = proto::decode_exit(frame);
                if (!exit) return;
                if (exit->to.node_id != local_node_id_ || exit->from.node_id != remote_id) return;
                if (exit->reason_kind > static_cast<std::uint8_t>(RemoteDownReasonKind::MailboxFull)) return;
                if (callbacks_.remote_exit) {
                    RemoteExitSignal signal;
                    signal.from = exit->from;
                    signal.to = exit->to;
                    signal.reason_kind = static_cast<RemoteDownReasonKind>(exit->reason_kind);
                    signal.reason_payload = std::move(exit->reason_payload);
                    callbacks_.remote_exit(signal);
                }
                return;
            }

            case proto::FrameType::Hello:
            case proto::FrameType::HelloAck:
                // Handshake frames after the handshake are a protocol error.
                close_stream(*connection);
                return;
        }
    }

    void ticker_loop() {
        std::unique_lock lock(mutex_);
        for (;;) {
            const auto interval = tick_interval_;
            const auto generation = settings_generation_;
            // Wake early on shutdown or new settings: a shorter tick must take
            // effect now, not after the old (longer) interval has run out.
            ticker_cv_.wait_for(lock, interval, [this, generation] {
                return shutting_down_ || settings_generation_ != generation;
            });
            if (shutting_down_) return;
            if (settings_generation_ != generation) continue;

            std::vector<std::shared_ptr<Connection>> peers;
            peers.reserve(connections_by_id_.size());
            for (const auto& [_, connection] : connections_by_id_) peers.push_back(connection);
            lock.unlock();
            const auto tick = with_length_prefix(proto::encode_tick(proto::kFeatureTick));
            for (const auto& peer : peers) send_tick(peer, tick);
            lock.lock();
        }
    }

    const std::uint64_t local_node_id_{0};
    NodeTransport::Callbacks callbacks_{};

    mutable std::mutex mutex_{};
    std::string node_name_{"nonode@local"};
    std::string cookie_{};
    std::string fingerprint_{};
    std::chrono::milliseconds tick_interval_{kDefaultTick};
    bool allow_insecure_remote_{false};
    bool allow_version_mismatch_{false};
    std::size_t max_frame_bytes_{kDefaultMaxFrameBytes};
    std::size_t max_send_queue_bytes_{kDefaultMaxSendQueueBytes};
    TlsFiles tls_files_{};
    bool shutting_down_{false};
    std::uint64_t settings_generation_{0};
    std::atomic<bool> shutdown_called_{false};

    std::vector<std::shared_ptr<Listener>> listeners_{};
    /// Every connection with a live thread, including ones still handshaking.
    std::vector<std::shared_ptr<Connection>> all_connections_{};
    std::unordered_map<std::uint64_t, std::shared_ptr<Connection>> connections_by_id_{};
    std::unordered_map<std::uint64_t, ConnectedNode> nodes_by_id_{};
    std::unordered_map<std::string, std::uint64_t> ids_by_name_{};
    std::size_t active_connections_{0};
    /// Nodes being dialled again after a loss, by name: the id of the reconnect
    /// thread for each. Erasing an entry stops that thread.
    std::unordered_map<std::string, std::uint64_t> reconnecting_{};
    std::uint64_t next_reconnect_id_{0};
    std::condition_variable reconnect_cv_{};
    std::condition_variable threads_cv_{};

    std::condition_variable ticker_cv_{};
    std::thread ticker_{};

    std::mutex whereis_mutex_{};
    std::condition_variable whereis_cv_{};
    std::unordered_map<std::uint64_t, PendingWhereis> pending_whereis_{};
    std::atomic<std::uint64_t> next_request_id_{1};
};

NodeTransport::NodeTransport(
    std::uint64_t local_node_id,
    Callbacks callbacks)
    : impl_(std::make_unique<Impl>(local_node_id, std::move(callbacks))) {}

NodeTransport::~NodeTransport() = default;

bool NodeTransport::configure(
    std::string node_name,
    std::string cookie,
    std::string* error_message) {
    return impl_->configure(std::move(node_name), std::move(cookie), error_message);
}

void NodeTransport::apply_settings(const Settings& settings) {
    impl_->apply_settings(settings);
}

std::string NodeTransport::node_name() const {
    return impl_->node_name();
}

std::uint64_t NodeTransport::local_node_id() const noexcept {
    return impl_->local_node_id();
}

std::string NodeTransport::runtime_version() {
    return ETA_RUNTIME_VERSION;
}

bool NodeTransport::listen(
    std::string endpoint,
    std::string* error_message,
    std::string* bound_endpoint) {
    return impl_->listen(std::move(endpoint), error_message, bound_endpoint);
}

std::vector<std::string> NodeTransport::listen_endpoints() const {
    return impl_->listen_endpoints();
}

bool NodeTransport::connect(
    std::string endpoint,
    std::string* error_message,
    bool reconnect) {
    return impl_->connect(std::move(endpoint), error_message, reconnect);
}

bool NodeTransport::disconnect_node(std::string_view node_name) {
    return impl_->disconnect_node(node_name);
}

std::vector<NodeTransport::ConnectedNode> NodeTransport::connected_nodes() const {
    return impl_->connected_nodes();
}

NodeTransport::SendResult NodeTransport::send_remote(
    const types::Pid& from,
    const types::Pid& to,
    BinaryMessage payload) {
    return impl_->send_remote(from, to, std::move(payload));
}

NodeTransport::SendResult NodeTransport::send_named(
    const types::Pid& from,
    std::string_view node_name,
    std::string_view name,
    BinaryMessage payload) {
    return impl_->send_named(from, node_name, name, std::move(payload));
}

std::expected<std::optional<types::Pid>, std::string> NodeTransport::whereis_remote(
    std::string_view node_name,
    std::string_view name,
    std::chrono::milliseconds timeout) {
    return impl_->whereis_remote(node_name, name, timeout);
}

NodeTransport::SendResult NodeTransport::send_remote_monitor(
    const types::Pid& watcher,
    const types::Pid& target,
    MonitorRef monitor_ref) {
    return impl_->send_remote_monitor(watcher, target, monitor_ref);
}

NodeTransport::SendResult NodeTransport::send_remote_demonitor(
    const types::Pid& watcher,
    const types::Pid& target,
    MonitorRef monitor_ref) {
    return impl_->send_remote_demonitor(watcher, target, monitor_ref);
}

NodeTransport::SendResult NodeTransport::send_remote_down(RemoteDownSignal signal) {
    return impl_->send_remote_down(std::move(signal));
}

NodeTransport::SendResult NodeTransport::send_remote_link(const types::Pid& from, const types::Pid& to) {
    return impl_->send_remote_link(from, to, true);
}

NodeTransport::SendResult NodeTransport::send_remote_unlink(const types::Pid& from, const types::Pid& to) {
    return impl_->send_remote_link(from, to, false);
}

NodeTransport::SendResult NodeTransport::send_remote_exit(RemoteExitSignal signal) {
    return impl_->send_remote_exit(std::move(signal));
}

void NodeTransport::shutdown() {
    impl_->shutdown();
}

} // namespace eta::runtime::actor
