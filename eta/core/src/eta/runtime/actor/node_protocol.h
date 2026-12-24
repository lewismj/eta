#pragma once

/**
 * @file node_protocol.h
 * @brief Frames exchanged between distributed actor nodes (protocol v2).
 *
 * Every frame starts with a header: protocol version (u8), frame type (u8),
 * feature flags (u32). All integers are little-endian; strings are a u32
 * length followed by UTF-8 bytes; a PID is node id (u64), actor id (u64),
 * incarnation (u32). On a stream each frame is preceded by its length as a
 * u32 (see NodeTransport).
 *
 * Decoders are strict: a frame must be exactly as long as its fields, so a
 * truncated or padded frame is rejected rather than half-read.
 *
 * Header-only so that tests and fuzzers can build and check frames without a
 * live transport.
 */

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "eta/runtime/types/pid.h"

namespace eta::runtime::actor::protocol {

/// Version 1 was the single-peer PAIR transport; v2 is not compatible with it.
inline constexpr std::uint8_t kProtocolVersion = 2;

inline constexpr std::uint32_t kFeatureRemoteSend = 1u << 0;
inline constexpr std::uint32_t kFeatureRemoteMonitor = 1u << 1;
inline constexpr std::uint32_t kFeatureNamedSend = 1u << 2;
inline constexpr std::uint32_t kFeatureWhereis = 1u << 3;
inline constexpr std::uint32_t kFeatureTick = 1u << 4;
inline constexpr std::uint32_t kFeatureHashMapWire = 1u << 5;
inline constexpr std::uint32_t kFeatureRemoteLink = 1u << 6;

/// Features this build implements. A peer must offer every one of them.
inline constexpr std::uint32_t kFeaturesSupported =
    kFeatureRemoteSend | kFeatureRemoteMonitor | kFeatureNamedSend
    | kFeatureWhereis | kFeatureTick | kFeatureHashMapWire | kFeatureRemoteLink;

enum class FrameType : std::uint8_t {
    Hello = 1,
    HelloAck = 2,
    ActorMessage = 3,
    MonitorRequest = 4,
    DemonitorRequest = 5,
    DownSignal = 6,
    NamedMessage = 7,
    WhereisRequest = 8,
    WhereisReply = 9,
    Tick = 10,
    LinkRequest = 11,
    UnlinkRequest = 12,
    ExitSignal = 13,
};

enum class HandshakeStatus : std::uint8_t {
    Ok = 0,
    BadCookie = 1,
    Incompatible = 2,     ///< protocol version or feature flags
    DuplicateNode = 3,    ///< node id or name already connected (or equal to ours)
    VersionMismatch = 4,  ///< runtime release or application fingerprint differ
};

struct Hello {
    std::uint32_t feature_flags{0};
    std::uint64_t node_id{0};
    std::uint32_t tick_ms{0};  ///< sender's liveness tick; the peer waits for the slower of the two
    std::string node_name{};
    std::string cookie{};
    std::string runtime_version{};
    std::string fingerprint{};
};

struct HelloAck {
    std::uint32_t feature_flags{0};
    HandshakeStatus status{HandshakeStatus::Incompatible};
    std::uint64_t node_id{0};
    std::uint32_t tick_ms{0};
    std::string node_name{};
    std::string runtime_version{};
    std::string fingerprint{};
    std::string detail{};  ///< why the handshake was refused; empty when Ok
};

struct ActorMessage {
    std::uint32_t feature_flags{0};
    types::Pid from{};
    types::Pid to{};
    std::vector<std::uint8_t> payload{};
};

struct MonitorControl {
    std::uint32_t feature_flags{0};
    std::uint64_t monitor_ref{0};
    types::Pid watcher{};
    types::Pid target{};
};

struct Down {
    std::uint32_t feature_flags{0};
    std::uint64_t monitor_ref{0};
    types::Pid watcher{};
    types::Pid target{};
    std::uint8_t reason_kind{0};
    std::vector<std::uint8_t> reason_payload{};
};

/// Link or unlink @c from (on the sender) and @c to (on the receiver).
struct LinkControl {
    std::uint32_t feature_flags{0};
    types::Pid from{};
    types::Pid to{};
};

/// An exit signal along a link: @c from exited with this reason. The reason
/// is encoded as in Down.
struct Exit {
    std::uint32_t feature_flags{0};
    types::Pid from{};
    types::Pid to{};
    std::uint8_t reason_kind{0};
    std::vector<std::uint8_t> reason_payload{};
};

/// A message for whatever process is registered under @c name on the receiver.
struct NamedMessage {
    std::uint32_t feature_flags{0};
    types::Pid from{};
    std::string name{};
    std::vector<std::uint8_t> payload{};
};

struct WhereisRequest {
    std::uint32_t feature_flags{0};
    std::uint64_t request_id{0};
    std::string name{};
};

struct WhereisReply {
    std::uint32_t feature_flags{0};
    std::uint64_t request_id{0};
    bool found{false};
    types::Pid pid{};
};

namespace detail {

inline void write_u8(std::vector<std::uint8_t>& out, std::uint8_t value) {
    out.push_back(value);
}

inline void write_u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>((value >> (8u * static_cast<unsigned>(i))) & 0xffu));
    }
}

inline void write_u64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<std::uint8_t>(value & 0xffu));
        value >>= 8u;
    }
}

inline void write_string(std::vector<std::uint8_t>& out, std::string_view value) {
    write_u32(out, static_cast<std::uint32_t>(value.size()));
    out.insert(out.end(), value.begin(), value.end());
}

inline void write_bytes(std::vector<std::uint8_t>& out, std::span<const std::uint8_t> value) {
    write_u32(out, static_cast<std::uint32_t>(value.size()));
    out.insert(out.end(), value.begin(), value.end());
}

inline void write_pid(std::vector<std::uint8_t>& out, const types::Pid& pid) {
    write_u64(out, pid.node_id);
    write_u64(out, pid.actor_id);
    write_u32(out, pid.incarnation);
}

inline void write_header(std::vector<std::uint8_t>& out, FrameType type, std::uint32_t flags) {
    write_u8(out, kProtocolVersion);
    write_u8(out, static_cast<std::uint8_t>(type));
    write_u32(out, flags);
}

struct Reader {
    std::span<const std::uint8_t> data;
    std::size_t cursor{0};

    [[nodiscard]] bool u8(std::uint8_t& out) {
        if (cursor >= data.size()) return false;
        out = data[cursor++];
        return true;
    }

    [[nodiscard]] bool u32(std::uint32_t& out) {
        if (data.size() - cursor < 4 || cursor > data.size()) return false;
        out = 0;
        for (int i = 0; i < 4; ++i) {
            out |= static_cast<std::uint32_t>(data[cursor + static_cast<std::size_t>(i)])
                << (8u * static_cast<unsigned>(i));
        }
        cursor += 4;
        return true;
    }

    [[nodiscard]] bool u64(std::uint64_t& out) {
        if (data.size() - cursor < 8 || cursor > data.size()) return false;
        out = 0;
        for (int i = 0; i < 8; ++i) {
            out |= static_cast<std::uint64_t>(data[cursor + static_cast<std::size_t>(i)])
                << (8u * static_cast<unsigned>(i));
        }
        cursor += 8;
        return true;
    }

    [[nodiscard]] bool string(std::string& out) {
        std::uint32_t size = 0;
        if (!u32(size)) return false;
        if (data.size() - cursor < size) return false;
        out.assign(reinterpret_cast<const char*>(data.data() + cursor), size);
        cursor += size;
        return true;
    }

    [[nodiscard]] bool bytes(std::vector<std::uint8_t>& out) {
        std::uint32_t size = 0;
        if (!u32(size)) return false;
        if (data.size() - cursor < size) return false;
        out.assign(
            data.begin() + static_cast<std::ptrdiff_t>(cursor),
            data.begin() + static_cast<std::ptrdiff_t>(cursor + size));
        cursor += size;
        return true;
    }

    [[nodiscard]] bool pid(types::Pid& out) {
        return u64(out.node_id) && u64(out.actor_id) && u32(out.incarnation);
    }

    /// Read the header and check version and type; yields the flags.
    [[nodiscard]] bool header(FrameType expected, std::uint32_t& flags) {
        std::uint8_t version = 0;
        std::uint8_t type = 0;
        if (!u8(version) || !u8(type) || !u32(flags)) return false;
        return version == kProtocolVersion && type == static_cast<std::uint8_t>(expected);
    }

    [[nodiscard]] bool at_end() const noexcept { return cursor == data.size(); }
};

} // namespace detail

/// Frame type of @p frame if its header carries this protocol version.
[[nodiscard]] inline std::optional<FrameType> peek_frame_type(std::span<const std::uint8_t> frame) {
    if (frame.size() < 6) return std::nullopt;
    if (frame[0] != kProtocolVersion) return std::nullopt;
    const auto type = frame[1];
    if (type < static_cast<std::uint8_t>(FrameType::Hello)
        || type > static_cast<std::uint8_t>(FrameType::ExitSignal)) {
        return std::nullopt;
    }
    return static_cast<FrameType>(type);
}

[[nodiscard]] inline std::vector<std::uint8_t> encode(const Hello& v) {
    std::vector<std::uint8_t> out;
    out.reserve(64 + v.node_name.size() + v.cookie.size() + v.runtime_version.size() + v.fingerprint.size());
    detail::write_header(out, FrameType::Hello, v.feature_flags);
    detail::write_u64(out, v.node_id);
    detail::write_u32(out, v.tick_ms);
    detail::write_string(out, v.node_name);
    detail::write_string(out, v.cookie);
    detail::write_string(out, v.runtime_version);
    detail::write_string(out, v.fingerprint);
    return out;
}

[[nodiscard]] inline std::optional<Hello> decode_hello(std::span<const std::uint8_t> frame) {
    detail::Reader r{frame};
    Hello v;
    if (!r.header(FrameType::Hello, v.feature_flags)) return std::nullopt;
    if (!r.u64(v.node_id) || !r.u32(v.tick_ms) || !r.string(v.node_name) || !r.string(v.cookie)
        || !r.string(v.runtime_version) || !r.string(v.fingerprint)) {
        return std::nullopt;
    }
    if (!r.at_end()) return std::nullopt;
    return v;
}

[[nodiscard]] inline std::vector<std::uint8_t> encode(const HelloAck& v) {
    std::vector<std::uint8_t> out;
    out.reserve(64 + v.node_name.size() + v.runtime_version.size() + v.fingerprint.size() + v.detail.size());
    detail::write_header(out, FrameType::HelloAck, v.feature_flags);
    detail::write_u8(out, static_cast<std::uint8_t>(v.status));
    detail::write_u64(out, v.node_id);
    detail::write_u32(out, v.tick_ms);
    detail::write_string(out, v.node_name);
    detail::write_string(out, v.runtime_version);
    detail::write_string(out, v.fingerprint);
    detail::write_string(out, v.detail);
    return out;
}

[[nodiscard]] inline std::optional<HelloAck> decode_hello_ack(std::span<const std::uint8_t> frame) {
    detail::Reader r{frame};
    HelloAck v;
    std::uint8_t status = 0;
    if (!r.header(FrameType::HelloAck, v.feature_flags)) return std::nullopt;
    if (!r.u8(status)) return std::nullopt;
    if (status > static_cast<std::uint8_t>(HandshakeStatus::VersionMismatch)) return std::nullopt;
    v.status = static_cast<HandshakeStatus>(status);
    if (!r.u64(v.node_id) || !r.u32(v.tick_ms) || !r.string(v.node_name) || !r.string(v.runtime_version)
        || !r.string(v.fingerprint) || !r.string(v.detail)) {
        return std::nullopt;
    }
    if (!r.at_end()) return std::nullopt;
    return v;
}

[[nodiscard]] inline std::vector<std::uint8_t> encode(const ActorMessage& v) {
    std::vector<std::uint8_t> out;
    out.reserve(64 + v.payload.size());
    detail::write_header(out, FrameType::ActorMessage, v.feature_flags);
    detail::write_pid(out, v.from);
    detail::write_pid(out, v.to);
    detail::write_bytes(out, v.payload);
    return out;
}

[[nodiscard]] inline std::optional<ActorMessage> decode_actor_message(std::span<const std::uint8_t> frame) {
    detail::Reader r{frame};
    ActorMessage v;
    if (!r.header(FrameType::ActorMessage, v.feature_flags)) return std::nullopt;
    if (!r.pid(v.from) || !r.pid(v.to) || !r.bytes(v.payload)) return std::nullopt;
    if (!r.at_end()) return std::nullopt;
    return v;
}

/// @p type must be MonitorRequest or DemonitorRequest.
[[nodiscard]] inline std::vector<std::uint8_t> encode(FrameType type, const MonitorControl& v) {
    std::vector<std::uint8_t> out;
    out.reserve(64);
    detail::write_header(out, type, v.feature_flags);
    detail::write_u64(out, v.monitor_ref);
    detail::write_pid(out, v.watcher);
    detail::write_pid(out, v.target);
    return out;
}

[[nodiscard]] inline std::optional<MonitorControl> decode_monitor_control(
    std::span<const std::uint8_t> frame,
    FrameType expected) {
    detail::Reader r{frame};
    MonitorControl v;
    if (!r.header(expected, v.feature_flags)) return std::nullopt;
    if (!r.u64(v.monitor_ref) || !r.pid(v.watcher) || !r.pid(v.target)) return std::nullopt;
    if (!r.at_end()) return std::nullopt;
    return v;
}

[[nodiscard]] inline std::vector<std::uint8_t> encode(const Down& v) {
    std::vector<std::uint8_t> out;
    out.reserve(80 + v.reason_payload.size());
    detail::write_header(out, FrameType::DownSignal, v.feature_flags);
    detail::write_u64(out, v.monitor_ref);
    detail::write_pid(out, v.watcher);
    detail::write_pid(out, v.target);
    detail::write_u8(out, v.reason_kind);
    detail::write_bytes(out, v.reason_payload);
    return out;
}

[[nodiscard]] inline std::optional<Down> decode_down(std::span<const std::uint8_t> frame) {
    detail::Reader r{frame};
    Down v;
    if (!r.header(FrameType::DownSignal, v.feature_flags)) return std::nullopt;
    if (!r.u64(v.monitor_ref) || !r.pid(v.watcher) || !r.pid(v.target)
        || !r.u8(v.reason_kind) || !r.bytes(v.reason_payload)) {
        return std::nullopt;
    }
    if (!r.at_end()) return std::nullopt;
    return v;
}

/// @p type must be LinkRequest or UnlinkRequest.
[[nodiscard]] inline std::vector<std::uint8_t> encode(FrameType type, const LinkControl& v) {
    std::vector<std::uint8_t> out;
    out.reserve(56);
    detail::write_header(out, type, v.feature_flags);
    detail::write_pid(out, v.from);
    detail::write_pid(out, v.to);
    return out;
}

[[nodiscard]] inline std::optional<LinkControl> decode_link_control(
    std::span<const std::uint8_t> frame,
    FrameType expected) {
    detail::Reader r{frame};
    LinkControl v;
    if (!r.header(expected, v.feature_flags)) return std::nullopt;
    if (!r.pid(v.from) || !r.pid(v.to)) return std::nullopt;
    if (!r.at_end()) return std::nullopt;
    return v;
}

[[nodiscard]] inline std::vector<std::uint8_t> encode(const Exit& v) {
    std::vector<std::uint8_t> out;
    out.reserve(64 + v.reason_payload.size());
    detail::write_header(out, FrameType::ExitSignal, v.feature_flags);
    detail::write_pid(out, v.from);
    detail::write_pid(out, v.to);
    detail::write_u8(out, v.reason_kind);
    detail::write_bytes(out, v.reason_payload);
    return out;
}

[[nodiscard]] inline std::optional<Exit> decode_exit(std::span<const std::uint8_t> frame) {
    detail::Reader r{frame};
    Exit v;
    if (!r.header(FrameType::ExitSignal, v.feature_flags)) return std::nullopt;
    if (!r.pid(v.from) || !r.pid(v.to) || !r.u8(v.reason_kind) || !r.bytes(v.reason_payload)) {
        return std::nullopt;
    }
    if (!r.at_end()) return std::nullopt;
    return v;
}

[[nodiscard]] inline std::vector<std::uint8_t> encode(const NamedMessage& v) {
    std::vector<std::uint8_t> out;
    out.reserve(64 + v.name.size() + v.payload.size());
    detail::write_header(out, FrameType::NamedMessage, v.feature_flags);
    detail::write_pid(out, v.from);
    detail::write_string(out, v.name);
    detail::write_bytes(out, v.payload);
    return out;
}

[[nodiscard]] inline std::optional<NamedMessage> decode_named_message(std::span<const std::uint8_t> frame) {
    detail::Reader r{frame};
    NamedMessage v;
    if (!r.header(FrameType::NamedMessage, v.feature_flags)) return std::nullopt;
    if (!r.pid(v.from) || !r.string(v.name) || !r.bytes(v.payload)) return std::nullopt;
    if (!r.at_end()) return std::nullopt;
    return v;
}

[[nodiscard]] inline std::vector<std::uint8_t> encode(const WhereisRequest& v) {
    std::vector<std::uint8_t> out;
    out.reserve(32 + v.name.size());
    detail::write_header(out, FrameType::WhereisRequest, v.feature_flags);
    detail::write_u64(out, v.request_id);
    detail::write_string(out, v.name);
    return out;
}

[[nodiscard]] inline std::optional<WhereisRequest> decode_whereis_request(std::span<const std::uint8_t> frame) {
    detail::Reader r{frame};
    WhereisRequest v;
    if (!r.header(FrameType::WhereisRequest, v.feature_flags)) return std::nullopt;
    if (!r.u64(v.request_id) || !r.string(v.name)) return std::nullopt;
    if (!r.at_end()) return std::nullopt;
    return v;
}

[[nodiscard]] inline std::vector<std::uint8_t> encode(const WhereisReply& v) {
    std::vector<std::uint8_t> out;
    out.reserve(48);
    detail::write_header(out, FrameType::WhereisReply, v.feature_flags);
    detail::write_u64(out, v.request_id);
    detail::write_u8(out, v.found ? 1u : 0u);
    detail::write_pid(out, v.found ? v.pid : types::Pid{});
    return out;
}

[[nodiscard]] inline std::optional<WhereisReply> decode_whereis_reply(std::span<const std::uint8_t> frame) {
    detail::Reader r{frame};
    WhereisReply v;
    std::uint8_t found = 0;
    if (!r.header(FrameType::WhereisReply, v.feature_flags)) return std::nullopt;
    if (!r.u64(v.request_id) || !r.u8(found) || !r.pid(v.pid)) return std::nullopt;
    if (found > 1u) return std::nullopt;
    if (!r.at_end()) return std::nullopt;
    v.found = found == 1u;
    return v;
}

[[nodiscard]] inline std::vector<std::uint8_t> encode_tick(std::uint32_t feature_flags) {
    std::vector<std::uint8_t> out;
    out.reserve(6);
    detail::write_header(out, FrameType::Tick, feature_flags);
    return out;
}

[[nodiscard]] inline bool decode_tick(std::span<const std::uint8_t> frame) {
    detail::Reader r{frame};
    std::uint32_t flags = 0;
    return r.header(FrameType::Tick, flags) && r.at_end();
}

/**
 * @brief The release part of a runtime version: "v0.2.1-5-gabc-dirty" and
 *        "0.2.1" both give "0.2.1".
 *
 * Nodes built from different commits of one release interoperate; nodes of
 * different releases do not, unless explicitly allowed.
 */
[[nodiscard]] inline std::string release_of(std::string_view version) {
    if (!version.empty() && (version.front() == 'v' || version.front() == 'V')) {
        version.remove_prefix(1);
    }
    const auto dash = version.find('-');
    if (dash != std::string_view::npos) version = version.substr(0, dash);
    return std::string(version);
}

/// Comparison whose time does not depend on where the inputs first differ.
[[nodiscard]] inline bool constant_time_equal(std::string_view a, std::string_view b) noexcept {
    unsigned char diff = static_cast<unsigned char>(a.size() != b.size());
    const std::size_t n = a.size() < b.size() ? a.size() : b.size();
    for (std::size_t i = 0; i < n; ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return diff == 0;
}

} // namespace eta::runtime::actor::protocol
