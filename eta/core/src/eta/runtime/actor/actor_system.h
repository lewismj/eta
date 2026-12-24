#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#include "eta/runtime/actor/mailbox.h"
#include "eta/runtime/actor/node_transport.h"
#include "eta/runtime/actor/timed_mutex.h"
#include "eta/runtime/actor/trace.h"
#include "eta/runtime/types/pid.h"

namespace eta::runtime::actor {

class Scheduler;

/// What happens to a message that comes to a mailbox at its limit.
enum class MailboxFullAction : std::uint8_t {
    /// Drop the message; the sender's send/checked says mailbox-full.
    Refuse,
    /// Drop the message and stop the receiver with reason mailbox-full.
    Stop,
};

/**
 * @brief Links and monitors set up by spawn before the new actor can run, so
 * none of its exits is missed (a link or monitor made after spawn returns can
 * find the actor already gone).
 */
struct SpawnOptions {
    /// Link the new actor to this one, which must be alive.
    std::optional<types::Pid> link_to{};
    /// This actor, which must be alive, monitors the new one.
    std::optional<types::Pid> monitor_by{};
    /// Receives the monitor's reference when monitor_by is set.
    std::uint64_t* monitor_ref_out{nullptr};
    /// Most messages the mailbox holds; 0 is no limit. Exit and DOWN
    /// signals are never refused and do not count.
    std::size_t mailbox_limit{0};
    MailboxFullAction on_full{MailboxFullAction::Refuse};
};

/**
 * @brief Runtime owner for local actors and their mailboxes.
 */
class ActorSystem {
public:
    using BinaryMessage = Mailbox::BinaryMessage;
    using Message = Mailbox::Message;
    using MessageMatcher = Mailbox::Matcher;
    using ExitReason = Mailbox::ExitReason;
    using MonitorRef = std::uint64_t;
    using ActorEntry = std::function<void(const types::Pid&)>;

    enum class SendStatus : std::uint8_t {
        Delivered,
        NoSuchPid,
        DeadPid,
        NoRoute,
        TransportError,
        /// The target's mailbox is at its limit: the message was dropped
        /// (and, if the limit says stop, the target stopped).
        MailboxFull,
        /// The send queue to the target's node is at its limit: the message
        /// was dropped.
        PeerBusy,
    };

    enum class YieldReason : std::uint8_t {
        None,
        BudgetExhausted,
        BlockedOnReceive,
        Finished,
        Error,
    };

    enum class SchedulerMode : std::uint8_t {
        ThreadPerActor,
        Pool,
        PoolShadow,
    };

    enum class RunState : std::uint8_t {
        Runnable,
        Running,
        Waiting,
        Exited,
    };

    struct ConnectedNode {
        std::uint64_t node_id{0};
        std::string node_name{};
        std::string endpoint{};
    };

    struct ProcessInfo {
        types::Pid pid{};
        bool alive{false};
        std::size_t mailbox_length{0};
        std::string registered_name{};
        std::vector<types::Pid> links{};
        std::vector<MonitorRef> monitors{};
        std::uint64_t reductions{0};
        RunState run_state{RunState::Runnable};
        YieldReason last_yield_reason{YieldReason::None};
    };

    struct SchedulerStats {
        SchedulerMode mode{SchedulerMode::ThreadPerActor};
        /// Scheduler threads (0 in thread-per-actor mode), and actors alive now.
        std::uint64_t worker_count{0};
        std::uint64_t live_actors{0};
        std::uint64_t runnable_queue_depth{0};
        std::uint64_t scheduler_wakeups{0};
        std::uint64_t enqueued{0};
        std::uint64_t dequeued{0};
        std::uint64_t steals{0};
        std::uint64_t global_queue_depth{0};
        /// Scheduler slots handed to a new thread because a call stalled them.
        std::uint64_t stall_handoffs{0};
        /// The system-wide lock, and the run-queue locks (see Scheduler::StatsSnapshot).
        TimedMutex::Stats system_lock{};
        TimedMutex::Stats global_queue_lock{};
        TimedMutex::Stats worker_queue_locks{};
        /// Threads handed off and still inside their long call.
        std::uint64_t stalled_threads{0};
    };

    ActorSystem();
    /**
     * @brief Construct with a chosen node id. For tests of node-id handling
     *        only; normal construction picks a random id.
     */
    struct NodeIdForTesting {
        std::uint64_t value{0};
    };
    explicit ActorSystem(NodeIdForTesting node_id);
    ~ActorSystem();

    ActorSystem(const ActorSystem&) = delete;
    ActorSystem& operator=(const ActorSystem&) = delete;
    ActorSystem(ActorSystem&&) = delete;
    ActorSystem& operator=(ActorSystem&&) = delete;

    /**
     * @brief Register the current thread as an actor.
     */
    [[nodiscard]] std::expected<types::Pid, std::string> register_current_thread_actor();

    /**
     * @brief Spawn one actor thread with a fresh PID.
     */
    [[nodiscard]] std::expected<types::Pid, std::string> spawn(
        ActorEntry entry,
        const SpawnOptions& options = {});

    /**
     * @brief Bind/unbind actor identity for the current thread.
     */
    [[nodiscard]] bool bind_current_thread_pid(const types::Pid& pid);
    void unbind_current_thread_pid();

    /**
     * @brief Current thread PID for this actor system.
     */
    [[nodiscard]] std::optional<types::Pid> current_pid() const;
    /// The calling thread runs an actor that has exited (killed, say) but is still executing.
    [[nodiscard]] bool current_actor_exited() const;

    /**
     * @brief Send a binary payload to one actor mailbox.
     */
    [[nodiscard]] bool send(const types::Pid& pid, BinaryMessage message);

    /**
     * @brief Send one payload and return delivery status.
     */
    [[nodiscard]] SendStatus send_checked(const types::Pid& pid, BinaryMessage message);

    /**
     * @brief Return local node name used for distributed transport.
     */
    [[nodiscard]] std::string node_name() const;

    /**
     * @brief Return local node id used in PIDs.
     */
    [[nodiscard]] std::uint64_t local_node_id() const noexcept;

    /**
     * @brief Configure local node identity and cookie for transport handshakes.
     */
    [[nodiscard]] bool configure_node(
        std::string node_name,
        std::string cookie,
        std::string* error_message = nullptr);

    /**
     * @brief Transport settings beyond identity (fingerprint, tick interval,
     *        insecure remote tcp, version tolerance, frame limit).
     */
    void apply_node_settings(const NodeTransport::Settings& settings);

    /**
     * @brief Accept remote node connections on @p endpoint (any number of peers).
     * @param bound_endpoint Receives the endpoint peers should dial, with the
     *        real port when @p endpoint asked for port 0.
     */
    [[nodiscard]] bool node_listen(
        std::string endpoint,
        std::string* error_message = nullptr,
        std::string* bound_endpoint = nullptr);

    /// Endpoints this node listens on, as peers should dial them.
    [[nodiscard]] std::vector<std::string> node_listen_endpoints() const;

    /**
     * @brief Connect to one remote node endpoint; returns once the handshake
     *        has completed or failed. With @p reconnect, a connection lost
     *        later is dialled again (see NodeTransport::connect).
     */
    [[nodiscard]] bool node_connect(
        std::string endpoint,
        std::string* error_message = nullptr,
        bool reconnect = false);

    /**
     * @brief Send to the process registered as @p name on node @p node_name
     *        (the local node when it names this node).
     */
    [[nodiscard]] SendStatus send_named(
        std::string_view node_name,
        std::string_view name,
        BinaryMessage message);

    /**
     * @brief Look up a registered name on another node (or this one).
     * @return The PID, std::nullopt when the name is not registered there, or
     *         an error when the node cannot be asked.
     */
    [[nodiscard]] std::expected<std::optional<types::Pid>, std::string> whereis_on(
        std::string_view node_name,
        std::string_view name,
        std::chrono::milliseconds timeout);

    /**
     * @brief Disconnect one node by name.
     */
    [[nodiscard]] bool disconnect_node(std::string_view node_name);

    /**
     * @brief Snapshot connected node metadata.
     */
    [[nodiscard]] std::vector<ConnectedNode> connected_nodes() const;

    /**
     * @brief Set trap-exit mode for one actor.
     */
    [[nodiscard]] bool set_trap_exit(const types::Pid& pid, bool enabled);

    /**
     * @brief Limit how many messages @p pid's mailbox holds (0: no limit).
     * A message that comes when it is full is dropped, and @p on_full says
     * what else happens. Messages already queued stay.
     */
    [[nodiscard]] bool set_mailbox_limit(
        const types::Pid& pid,
        std::size_t limit,
        MailboxFullAction on_full);

    /**
     * @brief Link two actors bidirectionally.
     */
    [[nodiscard]] bool link(const types::Pid& lhs, const types::Pid& rhs);

    /**
     * @brief Remove a bidirectional link.
     */
    [[nodiscard]] bool unlink(const types::Pid& lhs, const types::Pid& rhs);

    /**
     * @brief Register one monitor from @p watcher to @p target.
     */
    [[nodiscard]] std::optional<MonitorRef> monitor(
        const types::Pid& watcher,
        const types::Pid& target);
    /**
     * @brief Register one node lifecycle monitor for @p node_name.
     */
    [[nodiscard]] std::optional<MonitorRef> monitor_node(
        const types::Pid& watcher,
        std::string node_name);

    /**
     * @brief Remove a monitor reference owned by @p watcher.
     */
    [[nodiscard]] bool demonitor(
        const types::Pid& watcher,
        MonitorRef ref,
        bool flush_down_message);

    /**
     * @brief Deliver one exit signal to @p target.
     */
    [[nodiscard]] bool signal_exit(
        const std::optional<types::Pid>& from,
        const types::Pid& target,
        ExitReason reason,
        bool untrappable);

    /**
     * @brief Mark one actor as terminated and run link/monitor propagation.
     */
    void complete_actor(const types::Pid& pid, ExitReason reason);

    /**
     * @brief Receive from one mailbox (FIFO head).
     */
    [[nodiscard]] std::optional<Message> receive(
        const types::Pid& pid,
        std::optional<std::chrono::milliseconds> timeout);

    /**
     * @brief Receive the first message that satisfies @p matcher.
     */
    [[nodiscard]] std::expected<std::optional<Message>, error::RuntimeError> receive_matching(
        const types::Pid& pid,
        std::optional<std::chrono::milliseconds> timeout,
        const MessageMatcher& matcher);

    [[nodiscard]] std::optional<std::size_t> mailbox_size(const types::Pid& pid) const;
    [[nodiscard]] std::optional<ProcessInfo> process_info(const types::Pid& pid) const;
    [[nodiscard]] std::vector<ProcessInfo> list_processes() const;
    void set_scheduler_mode(SchedulerMode mode);
    [[nodiscard]] SchedulerMode scheduler_mode() const;
    [[nodiscard]] SchedulerStats scheduler_stats() const;
    /**
     * @brief Mark one actor runnable due to an external event (a receive
     * deadline passing).
     */
    void notify_external_runnable(const types::Pid& pid);

    /**
     * @brief True when this thread runs an actor that the pool scheduler
     * dispatches (so its receive may suspend instead of blocking).
     */
    [[nodiscard]] bool current_actor_is_scheduled() const;

    /**
     * @brief Record that actor `pid` is about to suspend in a receive that
     * found no message, having seen `seen_mailbox_size` messages before it
     * looked (none of which it wanted). The scheduler parks it until a
     * message beyond those arrives, or until `deadline`, when a timer
     * makes it runnable so the receive can time out.
     */
    void prepare_receive_suspend(
        const types::Pid& pid,
        std::size_t seen_mailbox_size,
        std::optional<std::chrono::steady_clock::time_point> deadline);

    [[nodiscard]] bool pid_exists(const types::Pid& pid) const;
    [[nodiscard]] bool register_name(std::string name, const types::Pid& pid);
    [[nodiscard]] bool unregister_name(std::string_view name);
    [[nodiscard]] std::optional<types::Pid> whereis(std::string_view name) const;
    [[nodiscard]] std::vector<std::string> registered_names() const;

    /**
     * @brief Add reduction units to the actor currently bound to this thread.
     */
    void add_current_thread_reductions(std::uint64_t units) noexcept;

    /**
     * @brief Update last yield reason for the actor bound to this thread.
     */
    void set_current_thread_last_yield_reason(YieldReason reason) noexcept;

    /**
     * @brief End the current slice of the actor bound to this thread as a
     * failure: it exits with reason error, carrying @p message and, when
     * known, @p location ("file:line:col").
     */
    void fail_current_actor(std::string message, std::string location);

    /// One actor that died of an error: its own failure, not one passed on by a link.
    struct CrashReport {
        types::Pid pid{};
        std::string message{};
        std::string location{};
    };
    using CrashReporter = std::function<void(const CrashReport&)>;

    /**
     * @brief Send crash reports to @p reporter instead of stderr (a debugger
     * or host can show them its own way). An empty reporter restores stderr.
     * The reporter runs on the dying actor's thread, with no lock held.
     */
    void set_crash_reporter(CrashReporter reporter);

    /**
     * @brief Send `watcher` a CrashReport message for each actor that fails
     * from now on (or stop, with enabled false). The stderr report, or the
     * crash reporter, goes on as well. A watcher that exits is dropped.
     *
     * @return false when `watcher` is not a live actor on this node.
     */
    bool crash_reports_to(const types::Pid& watcher, bool enabled);

    /**
     * @brief Actor events for tracing: spawn, exit, link, unlink, send,
     * receive, and being scheduled in and out. Off until started; see Tracer.
     */
    [[nodiscard]] Tracer& tracer() noexcept { return tracer_; }

    /**
     * @brief Stop all mailboxes and join spawned worker threads.
     */
    void shutdown();

private:
    /// Records an event when a trace is running; otherwise one flag check.
    void trace(
        TraceEventKind kind,
        const types::Pid& pid,
        const types::Pid& peer = {},
        std::uint64_t size = 0,
        std::uint8_t detail = 0,
        const BinaryMessage* contents = nullptr,
        const ExitReason* reason = nullptr) {
        if (!tracer_.enabled()) [[likely]] return;
        tracer_.record(kind, pid, peer, size, detail, contents, reason);
    }

    /// A message taken from `pid`'s mailbox: payloads only, not EXIT or DOWN.
    void trace_receive(const types::Pid& pid, const std::optional<Message>& message) {
        if (!tracer_.enabled()) [[likely]] return;
        if (!message.has_value() || message->kind != Message::Kind::Payload) return;
        tracer_.record(
            TraceEventKind::Receive,
            pid,
            message->from,
            message->payload.size(),
            0,
            &message->payload,
            nullptr);
    }

    struct PidHasher {
        [[nodiscard]] std::size_t operator()(const types::Pid& pid) const noexcept;
    };

    struct MonitorSubscription {
        enum class Kind : std::uint8_t {
            LocalProcess,
            RemoteProcess,
            Node,
        };

        MonitorRef ref{0};
        types::Pid watcher{};
        types::Pid target{};
        Kind kind{Kind::LocalProcess};
        std::string node_name{};
    };

    struct RemoteMonitorSubscription {
        MonitorRef ref{0};
        types::Pid watcher{};
        types::Pid target{};
    };

    struct ActorProcess {
        types::Pid pid{};
        std::shared_ptr<Mailbox> mailbox{std::make_shared<Mailbox>()};
        std::thread worker{};
        ActorEntry entry{};
        bool managed_by_scheduler{false};
        std::atomic<bool> alive{true};
        std::atomic<bool> run_queue_enqueued{false};
        std::atomic<bool> in_dispatch{false};
        std::string registered_name{};
        bool is_main_thread_actor{false};
        bool trap_exit{false};
        std::unordered_set<types::Pid, PidHasher> links{};
        std::unordered_set<MonitorRef> monitors{};
        std::atomic<std::uint64_t> reductions{0};
        std::atomic<RunState> run_state{RunState::Runnable};
        std::atomic<YieldReason> last_yield_reason{YieldReason::None};
        /// Set by prepare_receive_suspend, read once when the slice ends.
        std::atomic<bool> receive_suspended{false};
        std::atomic<std::size_t> receive_seen_size{0};
        /// Thread-per-actor: the thread finished before spawn stored it in `worker`.
        bool thread_finished{false};
        /// Set by fail_current_actor; copied into the error exit reason.
        std::string error_message{};
        std::string error_location{};
        /// Payload messages the mailbox may hold; 0 is no limit.
        std::size_t mailbox_limit{0};
        MailboxFullAction on_full{MailboxFullAction::Refuse};
        /**
         * Guards what a sender and the actor's own dispatch decide together,
         * so that neither needs mutex_ for it: `alive` going false, the
         * changes of `run_state` that depend on what it was, `in_dispatch`,
         * the payload count checked against `mailbox_limit` (and the limit
         * itself). Taken after mutex_ when both are held, never before it.
         */
        mutable std::mutex state_mutex{};
    };

    /**
     * Actors by pid, split into shards with a lock each, so a sender or a
     * dispatch can find an actor without mutex_. Changed only under mutex_,
     * alongside processes_, so the two always agree.
     */
    class ProcessDirectory {
    public:
        [[nodiscard]] std::shared_ptr<ActorProcess> find(const types::Pid& pid) const;
        void insert(const std::shared_ptr<ActorProcess>& process);
        /// Erases `pid`'s entry if it is `expected` (or any entry, if null).
        void erase(const types::Pid& pid, const ActorProcess* expected = nullptr);
        void clear();

    private:
        static constexpr std::size_t kShards = 64;
        struct alignas(64) Shard {
            mutable std::mutex mutex{};
            std::unordered_map<types::Pid, std::shared_ptr<ActorProcess>, PidHasher> entries{};
        };
        [[nodiscard]] Shard& shard_for(const types::Pid& pid) const noexcept;
        mutable std::array<Shard, kShards> shards_{};
    };

    /// A signal for another node, sent after the lock is released: a DOWN
    /// for a remote monitor, or an exit signal along a link.
    using RemoteSignal = std::variant<NodeTransport::RemoteDownSignal, NodeTransport::RemoteExitSignal>;

    /// What an exited actor no longer needs: its entry, which owns the
    /// actor's runtime (heap, intern table, VM), and its unread messages.
    struct RetiredActor {
        ActorEntry entry{};
        std::shared_ptr<Mailbox> mailbox{};
    };

    [[nodiscard]] types::Pid allocate_pid_unsafe();
    [[nodiscard]] std::shared_ptr<ActorProcess> lookup_process_unsafe(const types::Pid& pid) const;
    /**
     * The record of the actor bound to the calling thread, if that actor is
     * `pid`; else null. While an actor is bound its record and mailbox stay
     * valid (the binding holds the record), so the actor's own receives and
     * mailbox reads need not take mutex_ to find them.
     */
    [[nodiscard]] ActorProcess* bound_process(const types::Pid& pid) const noexcept;
    [[nodiscard]] ActorProcess* bound_process_for_non_blocking_receive(
        const types::Pid& pid,
        std::optional<std::chrono::milliseconds> timeout) const noexcept;
    static void mark_own_process_after_receive(ActorProcess& process) noexcept;
    /// After a pool slice that yielded: queue the actor again, or mark it Waiting. Caller holds process->state_mutex.
    void requeue_after_yield_unsafe(
        const std::shared_ptr<ActorProcess>& process,
        YieldReason yield_reason);
    /// Bind the calling thread to `process`. Caller holds mutex_ or process->state_mutex.
    void bind_process_unsafe(const std::shared_ptr<ActorProcess>& process);
    /// The record behind the calling thread's binding (see bound_process).
    static thread_local std::shared_ptr<ActorProcess> t_bound_process_;

    /// Whether a payload message for @p pid finds room, under its limit.
    enum class Admission : std::uint8_t { Admit, Refuse, Stop };
    /// Caller holds process.state_mutex.
    [[nodiscard]] static Admission admit_payload_locked(const ActorProcess& process);

    /**
     * Send a payload to a local actor on the pool without mutex_: found
     * through directory_, admitted and queued under the actor's state lock.
     * Empty when the send needs mutex_ after all (not the pool, or a full
     * mailbox whose actor must stop); `message` is then untouched.
     */
    [[nodiscard]] std::optional<SendStatus> try_send_local_fast(
        const types::Pid& pid,
        BinaryMessage& message);
    /**
     * Queue `message` for `process` and wake it if it waits. Caller holds
     * process->state_mutex and has checked it alive. On the pool the
     * message is pushed now; otherwise it goes to `outbox`, for the caller
     * to push after unlocking. False if the mailbox has closed.
     */
    [[nodiscard]] bool enqueue_message_locked(
        const std::shared_ptr<ActorProcess>& process,
        Message message,
        std::vector<std::pair<std::shared_ptr<Mailbox>, Message>>& outbox);
    /// As mark_process_runnable_from_message_unsafe; caller holds process->state_mutex.
    void mark_process_runnable_from_message_locked(const std::shared_ptr<ActorProcess>& process);

    /**
     * Queue a payload message for a local actor, under its mailbox limit:
     * Delivered, DeadPid, or MailboxFull (the actor stopped, if its limit
     * says so). Called with the lock held; what the stop sends is added to
     * the vectors, for the caller to apply after unlocking.
     */
    [[nodiscard]] SendStatus deliver_payload_unsafe(
        const types::Pid& pid,
        BinaryMessage message,
        std::vector<std::pair<std::shared_ptr<Mailbox>, Message>>& outbox,
        std::vector<RemoteSignal>& remote_signals,
        std::vector<RemoteMonitorSubscription>& remote_demonitors,
        std::vector<RetiredActor>& retired);
    [[nodiscard]] bool enqueue_message_unsafe(
        const types::Pid& pid,
        Message message,
        std::vector<std::pair<std::shared_ptr<Mailbox>, Message>>& outbox);
    [[nodiscard]] bool deliver_remote_payload(const types::Pid& pid, BinaryMessage payload);
    [[nodiscard]] bool deliver_named_payload(const std::string& name, BinaryMessage payload);
    [[nodiscard]] static std::uint64_t allocate_local_node_id();
    void init_node_transport();
    void erase_monitor_unsafe(MonitorRef ref);
    void flush_monitor_messages_unsafe(
        const std::shared_ptr<Mailbox>& mailbox,
        MonitorRef ref,
        bool flush_down_message);
    void handle_remote_monitor_request(
        const types::Pid& watcher,
        const types::Pid& target,
        MonitorRef ref);
    void handle_remote_demonitor_request(
        const types::Pid& watcher,
        const types::Pid& target,
        MonitorRef ref);
    void handle_remote_down_signal(const NodeTransport::RemoteDownSignal& signal);
    /// A peer linked its @p from to local @p to, or removed the link.
    void handle_remote_link(const types::Pid& from, const types::Pid& to);
    void handle_remote_unlink(const types::Pid& from, const types::Pid& to);
    /// Remote @p signal.from exited: pass it on to its local link as a local exit would.
    void handle_remote_exit(const types::Pid& from, const types::Pid& to, ExitReason reason);
    void handle_node_up(const NodeTransport::ConnectedNode& node);
    void handle_node_down(
        const NodeTransport::ConnectedNode& node,
        NodeTransport::NodeDownReason reason);
    void apply_remote_signals(
        std::vector<RemoteSignal>& remote_signals);
    void apply_remote_demonitors(
        std::vector<RemoteMonitorSubscription>& remote_demonitors);
    void terminate_actor_chain_unsafe(
        const types::Pid& initial_pid,
        ExitReason reason,
        std::vector<std::pair<std::shared_ptr<Mailbox>, Message>>& outbox,
        std::vector<RemoteSignal>& remote_signals,
        std::vector<RemoteMonitorSubscription>& remote_demonitors,
        std::vector<RetiredActor>& retired);
    /**
     * Take an exited actor's entry out of its record, which stays for
     * monitors and process_info. The caller makes sure the entry is not
     * running, and frees `retired` after releasing mutex_: destroying a heap
     * is slow and runs destructors of native objects.
     */
    static void retire_actor_unsafe(ActorProcess& process, std::vector<RetiredActor>& retired);
    /**
     * Forget an exited actor whose code has stopped for good: its record
     * leaves processes_, so the table holds only actors that can still run.
     * A thread-per-actor actor's thread goes to finished_threads_.
     */
    void forget_actor_unsafe(const std::shared_ptr<ActorProcess>& process);
    /// Join the threads of actors that have finished (see forget_actor_unsafe).
    void join_finished_threads();
    /// The error exit reason for an actor that failed, with what it recorded.
    [[nodiscard]] ExitReason error_reason_for(const types::Pid& pid, std::string fallback_message);
    /// Report an actor's own failure, unless it had already exited (killed, say).
    void report_crash(const types::Pid& pid, const ExitReason& reason);
    static void free_retired_actors(std::vector<RetiredActor>& retired);
    static bool is_normal_exit(const ExitReason& reason);
    static ExitReason normalize_down_reason(const ExitReason& reason);
    static NodeTransport::RemoteDownReasonKind encode_remote_down_reason(
        const ExitReason& reason);
    static ExitReason decode_remote_reason(
        NodeTransport::RemoteDownReasonKind kind,
        const BinaryMessage& payload);
    /// The bytes that go with a reason on the wire (see decode_remote_reason).
    static BinaryMessage remote_reason_payload(const ExitReason& reason);
    static ExitReason map_node_down_reason(NodeTransport::NodeDownReason reason);
    void dispatch_pool_runnable(const types::Pid& pid, std::size_t worker_index);
    void dispatch_shadow_runnable(const types::Pid& pid);
    void mark_process_waiting_if_blocking_receive_unsafe(
        const std::shared_ptr<ActorProcess>& process,
        std::optional<std::chrono::milliseconds> timeout);
    void mark_process_running_unsafe(const std::shared_ptr<ActorProcess>& process);
    void mark_process_exited_unsafe(const std::shared_ptr<ActorProcess>& process);
    void mark_process_runnable_from_message_unsafe(const std::shared_ptr<ActorProcess>& process);
    void enqueue_runnable_unsafe(
        const std::shared_ptr<ActorProcess>& process,
        std::optional<std::size_t> preferred_worker_index = std::nullopt,
        bool to_global_queue = false);
    [[nodiscard]] static std::size_t default_scheduler_worker_count() noexcept;

    /// First, so it outlives everything that records into it.
    Tracer tracer_{};
    mutable TimedMutex mutex_{};
    /// Actors that can still run. An actor leaves when it has exited and its code has stopped.
    std::unordered_map<types::Pid, std::shared_ptr<ActorProcess>, PidHasher> processes_{};
    /// The same actors, for lookups that do not take mutex_ (see ProcessDirectory).
    ProcessDirectory directory_{};
    /// Threads of finished actors, joined by the next spawn or by shutdown.
    std::vector<std::thread> finished_threads_{};
    std::mutex crash_reporter_mutex_{};
    CrashReporter crash_reporter_{};
    /// Actors sent a CrashReport for each failure, under crash_reporter_mutex_.
    std::vector<types::Pid> crash_watchers_{};
    std::unordered_map<MonitorRef, MonitorSubscription> monitor_refs_{};
    /// Local process monitors by their target, so an exit finds its
    /// watchers without scanning every monitor. Kept by add_monitor_unsafe
    /// and drop_monitor_unsafe.
    std::unordered_map<types::Pid, std::unordered_set<MonitorRef>, PidHasher>
        local_monitors_by_target_{};

    void add_monitor_unsafe(MonitorSubscription subscription);
    /// Remove one monitor from monitor_refs_ and the index (not from its watcher's set).
    void drop_monitor_unsafe(MonitorRef ref);
    std::unordered_map<types::Pid, std::vector<RemoteMonitorSubscription>, PidHasher>
        remote_watchers_by_target_{};
    std::unordered_map<std::string, types::Pid> registry_by_name_{};
    std::unordered_map<types::Pid, std::string, PidHasher> registry_by_pid_{};
    std::uint64_t local_node_id_{0};
    std::string node_name_{"nonode@local"};
    std::string node_cookie_{};
    std::unique_ptr<NodeTransport> node_transport_{};
    std::atomic<std::uint64_t> next_actor_id_{1};
    std::atomic<MonitorRef> next_monitor_ref_{1};
    std::atomic<bool> shutting_down_{false};
    SchedulerMode scheduler_mode_{SchedulerMode::ThreadPerActor};
    /// A copy of scheduler_mode_ that scheduler_mode() reads without mutex_ (the VM asks often).
    std::atomic<SchedulerMode> published_scheduler_mode_{SchedulerMode::ThreadPerActor};
    std::unique_ptr<Scheduler> scheduler_{};

    /**
     * Receive deadlines: one thread, started on first use, makes each actor
     * runnable when its deadline passes. A wake-up for an actor that has
     * since moved on is harmless: its receive just finds nothing and
     * suspends again.
     */
    void receive_timer_loop();
    std::mutex receive_timer_mutex_{};
    std::condition_variable receive_timer_cv_{};
    std::multimap<std::chrono::steady_clock::time_point, types::Pid> receive_timers_{};
    std::thread receive_timer_thread_{};
    bool receive_timer_stop_{false};
};

} // namespace eta::runtime::actor
