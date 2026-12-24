#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "eta/runtime/types/pid.h"

namespace eta::runtime::actor {

/**
 * @brief Node-to-node transport for distributed actor messages.
 *
 * One node holds any number of peer connections: it may listen on several
 * endpoints and connect to several peers. Each connection is an nng byte
 * stream (tcp:// or ipc://) carrying length-prefixed frames
 * (see node_protocol.h).
 *
 * Handshake: the connecting side sends Hello (node id, name, cookie, runtime
 * version, application fingerprint, feature flags); the listening side
 * answers HelloAck. A connection is refused when the cookie differs, the
 * protocol or features differ, the runtime release or fingerprint differ,
 * or the peer's node id or name equals ours or an already connected node's.
 *
 * Liveness: every connection sends a Tick frame each tick interval; a
 * connection that receives nothing for four intervals is declared down.
 *
 * Plain tcp:// is accepted only for loopback hosts unless insecure remote
 * connections are allowed (ETA_NODE_INSECURE=1 or allow_insecure_remote):
 * there is no transport encryption in this build.
 */
class NodeTransport {
public:
    using BinaryMessage = std::vector<std::uint8_t>;
    using MonitorRef = std::uint64_t;

    struct ConnectedNode {
        std::uint64_t node_id{0};
        std::string node_name{};
        std::string endpoint{};
    };

    enum class NodeDownReason : std::uint8_t {
        Disconnected,
        BadCookie,
        Incompatible,
        Timeout,
    };

    enum class RemoteDownReasonKind : std::uint8_t {
        Normal,
        Shutdown,
        Killed,
        Error,
        NoConnection,
        BadCookie,
        Custom,
        /// Added after Custom so older values keep their numbers on the wire.
        NoProc,
        MailboxFull,
    };

    struct RemoteDownSignal {
        types::Pid watcher{};
        types::Pid target{};
        MonitorRef monitor_ref{0};
        RemoteDownReasonKind reason_kind{RemoteDownReasonKind::Error};
        BinaryMessage reason_payload{};
    };

    using DeliverCallback = std::function<bool(const types::Pid&, BinaryMessage)>;
    using DeliverNamedCallback = std::function<bool(const std::string&, BinaryMessage)>;
    using LookupNameCallback = std::function<std::optional<types::Pid>(const std::string&)>;
    using RemoteMonitorCallback =
        std::function<void(const types::Pid&, const types::Pid&, MonitorRef)>;
    using RemoteDemonitorCallback =
        std::function<void(const types::Pid&, const types::Pid&, MonitorRef)>;
    using RemoteDownCallback = std::function<void(const RemoteDownSignal&)>;
    using NodeUpCallback = std::function<void(const ConnectedNode&)>;
    using NodeDownCallback = std::function<void(const ConnectedNode&, NodeDownReason)>;

    struct Callbacks {
        DeliverCallback deliver_message{};
        DeliverNamedCallback deliver_named{};
        LookupNameCallback lookup_name{};
        RemoteMonitorCallback remote_monitor{};
        RemoteDemonitorCallback remote_demonitor{};
        RemoteDownCallback remote_down{};
        NodeUpCallback node_up{};
        NodeDownCallback node_down{};
    };

    /**
     * @brief Settings beyond identity. Unset fields keep their value.
     */
    struct Settings {
        /// Must equal the peer's (e.g. a package lock hash). Empty matches empty.
        std::optional<std::string> fingerprint{};
        /// Tick period; a peer silent for four periods is down. Minimum 10 ms.
        std::optional<std::chrono::milliseconds> tick_interval{};
        /// Allow plain tcp:// to non-loopback hosts.
        std::optional<bool> allow_insecure_remote{};
        /// Accept peers of another runtime release.
        std::optional<bool> allow_version_mismatch{};
        /// Largest frame accepted from a peer, in bytes.
        std::optional<std::size_t> max_frame_bytes{};
    };

    enum class SendResultCode : std::uint8_t {
        Delivered,
        NoRoute,
        TransportError,
    };

    struct SendResult {
        SendResultCode code{SendResultCode::TransportError};
        std::string detail{};
    };

    NodeTransport(
        std::uint64_t local_node_id,
        Callbacks callbacks);
    ~NodeTransport();

    NodeTransport(const NodeTransport&) = delete;
    NodeTransport& operator=(const NodeTransport&) = delete;
    NodeTransport(NodeTransport&&) = delete;
    NodeTransport& operator=(NodeTransport&&) = delete;

    /**
     * @brief Set node name and cookie. Refused while peers are connected.
     */
    [[nodiscard]] bool configure(
        std::string node_name,
        std::string cookie,
        std::string* error_message = nullptr);

    void apply_settings(const Settings& settings);

    [[nodiscard]] std::string node_name() const;
    [[nodiscard]] std::uint64_t local_node_id() const noexcept;

    /// Runtime version this node announces in its handshake.
    [[nodiscard]] static std::string runtime_version();

    /**
     * @brief Accept peer connections on @p endpoint.
     * @param bound_endpoint Receives the endpoint peers should dial, with the
     *        actual port when @p endpoint asked for port 0.
     */
    [[nodiscard]] bool listen(
        std::string endpoint,
        std::string* error_message = nullptr,
        std::string* bound_endpoint = nullptr);

    /// Endpoints currently listened on, as peers should dial them.
    [[nodiscard]] std::vector<std::string> listen_endpoints() const;

    /**
     * @brief Connect to the node listening on @p endpoint and complete the
     *        handshake before returning.
     */
    [[nodiscard]] bool connect(
        std::string endpoint,
        std::string* error_message = nullptr);

    [[nodiscard]] bool disconnect_node(std::string_view node_name);
    [[nodiscard]] std::vector<ConnectedNode> connected_nodes() const;

    [[nodiscard]] SendResult send_remote(
        const types::Pid& from,
        const types::Pid& to,
        BinaryMessage payload);

    /**
     * @brief Send to the process registered as @p name on node @p node_name.
     *
     * Delivered means the frame left this node; as with any message, an
     * unknown name on the receiver drops it.
     */
    [[nodiscard]] SendResult send_named(
        const types::Pid& from,
        std::string_view node_name,
        std::string_view name,
        BinaryMessage payload);

    /**
     * @brief Ask node @p node_name which process is registered as @p name.
     * @return The PID, std::nullopt when nothing is registered under the
     *         name, or an error (no such node, timeout, connection lost).
     */
    [[nodiscard]] std::expected<std::optional<types::Pid>, std::string> whereis_remote(
        std::string_view node_name,
        std::string_view name,
        std::chrono::milliseconds timeout);

    [[nodiscard]] SendResult send_remote_monitor(
        const types::Pid& watcher,
        const types::Pid& target,
        MonitorRef monitor_ref);
    [[nodiscard]] SendResult send_remote_demonitor(
        const types::Pid& watcher,
        const types::Pid& target,
        MonitorRef monitor_ref);
    [[nodiscard]] SendResult send_remote_down(RemoteDownSignal signal);

    void shutdown();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace eta::runtime::actor
