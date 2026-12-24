#include "eta/runtime/actor/actor_system.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <deque>
#include <exception>
#include <iostream>
#include <limits>
#include <random>
#include <sstream>
#include <utility>

#include "eta/runtime/actor/node_transport.h"
#include "eta/runtime/actor/scheduler.h"

namespace eta::runtime::actor {

namespace {

struct ThreadActorBinding {
    const ActorSystem* system{nullptr};
    types::Pid pid{};
    bool active{false};
    std::atomic<std::uint64_t>* reductions_counter{nullptr};
    std::atomic<ActorSystem::YieldReason>* yield_reason{nullptr};
};

thread_local ThreadActorBinding g_thread_actor_binding{};
std::atomic<std::uint64_t> g_next_node_id{1};

/// What an exception escaping an actor's entry says about itself. Call only inside a catch.
[[nodiscard]] std::string describe_current_exception() {
    try {
        throw;
    } catch (const std::exception& e) {
        return e.what();
    } catch (...) {
        return "unknown exception";
    }
}

[[nodiscard]] std::size_t hash_combine(std::size_t seed, std::size_t value) noexcept {
    seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
    return seed;
}

void apply_outbox_messages(
    std::vector<std::pair<std::shared_ptr<Mailbox>, ActorSystem::Message>>& outbox) {
    for (auto& [mailbox, message] : outbox) {
        if (!mailbox) continue;
        (void)mailbox->push(std::move(message));
    }
    outbox.clear();
}

/// Like parse_size_t_env, but an explicit 0 is a valid setting (to turn a
/// pool off) instead of meaning "use the default".
[[nodiscard]] std::size_t parse_count_env_allow_zero(
    const char* name,
    std::size_t default_value) noexcept {
    const char* value = std::getenv(name);
    if (!value || value[0] == '\0') return default_value;

    char* end = nullptr;
    errno = 0;
    const auto parsed = std::strtoull(value, &end, 10);
    if (end == value || errno == ERANGE) return default_value;
    if (end && *end != '\0') return default_value;

    constexpr auto kMaxSizeT = static_cast<unsigned long long>(
        (std::numeric_limits<std::size_t>::max)());
    if (parsed > kMaxSizeT) return default_value;
    return static_cast<std::size_t>(parsed);
}

[[nodiscard]] std::size_t parse_size_t_env(
    const char* name,
    std::size_t default_value) noexcept {
    const char* value = std::getenv(name);
    if (!value || value[0] == '\0') return default_value;

    char* end = nullptr;
    errno = 0;
    const auto parsed = std::strtoull(value, &end, 10);
    if (end == value || errno == ERANGE) return default_value;
    if (end && *end != '\0') return default_value;
    if (parsed == 0ULL) return default_value;

    constexpr auto kMaxSizeT = static_cast<unsigned long long>(
        (std::numeric_limits<std::size_t>::max)());
    if (parsed > kMaxSizeT) return default_value;
    return static_cast<std::size_t>(parsed);
}

[[nodiscard]] bool pid_less(const types::Pid& lhs, const types::Pid& rhs) noexcept {
    if (lhs.node_id != rhs.node_id) return lhs.node_id < rhs.node_id;
    if (lhs.actor_id != rhs.actor_id) return lhs.actor_id < rhs.actor_id;
    return lhs.incarnation < rhs.incarnation;
}

} // namespace

ActorSystem::ActorSystem()
    : local_node_id_(allocate_local_node_id()) {
    init_node_transport();
}

ActorSystem::ActorSystem(NodeIdForTesting node_id)
    : local_node_id_(node_id.value != 0 ? node_id.value : allocate_local_node_id()) {
    init_node_transport();
}

void ActorSystem::init_node_transport() {
    {
        std::ostringstream name;
        name << "eta@node-" << std::hex << local_node_id_;
        node_name_ = name.str();
    }
    node_transport_ = std::make_unique<NodeTransport>(
        local_node_id_,
        NodeTransport::Callbacks{
            .deliver_message = [this](const types::Pid& pid, BinaryMessage payload) {
                return deliver_remote_payload(pid, std::move(payload));
            },
            .deliver_named = [this](const std::string& name, BinaryMessage payload) {
                return deliver_named_payload(name, std::move(payload));
            },
            .lookup_name = [this](const std::string& name) {
                return whereis(name);
            },
            .remote_monitor = [this](
                                  const types::Pid& watcher,
                                  const types::Pid& target,
                                  MonitorRef ref) {
                handle_remote_monitor_request(watcher, target, ref);
            },
            .remote_demonitor = [this](
                                    const types::Pid& watcher,
                                    const types::Pid& target,
                                    MonitorRef ref) {
                handle_remote_demonitor_request(watcher, target, ref);
            },
            .remote_down = [this](const NodeTransport::RemoteDownSignal& signal) {
                handle_remote_down_signal(signal);
            },
            .remote_link = [this](const types::Pid& from, const types::Pid& to) {
                handle_remote_link(from, to);
            },
            .remote_unlink = [this](const types::Pid& from, const types::Pid& to) {
                handle_remote_unlink(from, to);
            },
            .remote_exit = [this](const NodeTransport::RemoteExitSignal& signal) {
                handle_remote_exit(
                    signal.from, signal.to, decode_remote_reason(signal.reason_kind, signal.reason_payload));
            },
            .node_up = [this](const NodeTransport::ConnectedNode& node) {
                handle_node_up(node);
            },
            .node_down = [this](
                             const NodeTransport::ConnectedNode& node,
                             NodeTransport::NodeDownReason reason) {
                handle_node_down(node, reason);
            },
        });
    if (node_transport_) {
        (void)node_transport_->configure(node_name_, node_cookie_, nullptr);
    }
}

ActorSystem::~ActorSystem() {
    shutdown();
    /// A spawn that raced an earlier shutdown may have left a thread here.
    join_finished_threads();
    /// The destroying thread (usually the main actor's) lets go of its record,
    /// so a later system at this address does not find it.
    unbind_current_thread_pid();
}

std::expected<types::Pid, std::string> ActorSystem::register_current_thread_actor() {
    if (auto pid = current_pid(); pid.has_value()) {
        return *pid;
    }

    auto process = std::make_shared<ActorProcess>();
    {
        std::lock_guard lock(mutex_);
        if (shutting_down_.load(std::memory_order_acquire)) {
            return std::unexpected("actor system is shutting down");
        }
        process->pid = allocate_pid_unsafe();
        process->is_main_thread_actor = true;
        processes_.emplace(process->pid, process);
        directory_.insert(process);
    }

    if (!bind_current_thread_pid(process->pid)) {
        std::lock_guard lock(mutex_);
        processes_.erase(process->pid);
        directory_.erase(process->pid, process.get());
        return std::unexpected("failed to bind main actor thread");
    }
    return process->pid;
}

std::expected<types::Pid, std::string> ActorSystem::spawn(
    ActorEntry entry,
    const SpawnOptions& options) {
    if (!entry) {
        return std::unexpected("spawn requires a non-empty actor entrypoint");
    }

    join_finished_threads();

    auto process = std::make_shared<ActorProcess>();
    bool pool_managed = false;
    MonitorRef created_ref = 0;
    {
        std::lock_guard lock(mutex_);
        if (shutting_down_.load(std::memory_order_acquire)) {
            return std::unexpected("actor system is shutting down");
        }
        if (scheduler_mode_ == SchedulerMode::Pool && !scheduler_) {
            return std::unexpected("scheduler pool is not available");
        }
        std::shared_ptr<ActorProcess> linker;
        std::shared_ptr<ActorProcess> watcher;
        if (options.link_to.has_value()) {
            linker = lookup_process_unsafe(*options.link_to);
            if (!linker || !linker->alive.load(std::memory_order_acquire)) {
                return std::unexpected("spawn: the actor to link to is not alive");
            }
        }
        if (options.monitor_by.has_value()) {
            watcher = lookup_process_unsafe(*options.monitor_by);
            if (!watcher || !watcher->alive.load(std::memory_order_acquire)) {
                return std::unexpected("spawn: the monitoring actor is not alive");
            }
        }

        process->pid = allocate_pid_unsafe();
        process->entry = std::move(entry);
        process->mailbox_limit = options.mailbox_limit;
        process->on_full = options.on_full;
        pool_managed = scheduler_mode_ == SchedulerMode::Pool;
        process->managed_by_scheduler = pool_managed;
        processes_.emplace(process->pid, process);
        directory_.insert(process);

        /// Before the actor can run: under this lock, nothing can end it yet.
        if (tracer_.enabled()) trace(TraceEventKind::Spawn, current_pid().value_or(types::Pid{}), process->pid);
        if (linker) {
            linker->links.insert(process->pid);
            process->links.insert(linker->pid);
            trace(TraceEventKind::Link, linker->pid, process->pid);
        }
        if (watcher) {
            MonitorRef ref = next_monitor_ref_.fetch_add(1, std::memory_order_relaxed);
            if (ref == 0) ref = next_monitor_ref_.fetch_add(1, std::memory_order_relaxed);
            watcher->monitors.insert(ref);
            MonitorSubscription subscription;
            subscription.ref = ref;
            subscription.watcher = watcher->pid;
            subscription.target = process->pid;
            subscription.kind = MonitorSubscription::Kind::LocalProcess;
            add_monitor_unsafe(subscription);
            created_ref = ref;
            if (options.monitor_ref_out) *options.monitor_ref_out = ref;
        }
        enqueue_runnable_unsafe(process);
    }

    if (pool_managed) {
        return process->pid;
    }

    std::thread worker;
    try {
        worker = std::thread([this, process]() mutable {
                const auto pid = process->pid;
                ExitReason reason;
                reason.kind = ExitReason::Kind::Normal;

                if (!bind_current_thread_pid(pid)) {
                    reason.kind = ExitReason::Kind::Error;
                } else {
                    trace(TraceEventKind::In, pid);
                    try {
                        process->entry(pid);
                        /// The entry returns normally from a failure it recorded.
                        if (process->last_yield_reason.load(std::memory_order_relaxed)
                            == YieldReason::Error) {
                            reason = error_reason_for(pid, "actor failed");
                        }
                    } catch (...) {
                        reason = error_reason_for(pid, describe_current_exception());
                    }
                }

                if (tracer_.enabled()) trace(
                    TraceEventKind::Out,
                    pid,
                    {},
                    0,
                    static_cast<std::uint8_t>(process->last_yield_reason.load(std::memory_order_relaxed)));
                report_crash(pid, reason);
                complete_actor(pid, reason);
                unbind_current_thread_pid();

                /// Only this thread runs the entry, and it has returned.
                std::vector<RetiredActor> retired;
                {
                    std::lock_guard lock(mutex_);
                    retire_actor_unsafe(*process, retired);
                }
                free_retired_actors(retired);

                /// Last, so whoever joins this thread does not wait for the heap to be freed.
                std::lock_guard lock(mutex_);
                forget_actor_unsafe(process);
            });
    } catch (...) {
        std::lock_guard lock(mutex_);
        /// Undo what spawn set up: the caller gets no pid, so no DOWN or EXIT either.
        if (created_ref != 0) erase_monitor_unsafe(created_ref);
        if (options.link_to.has_value()) {
            if (auto linker = lookup_process_unsafe(*options.link_to)) {
                linker->links.erase(process->pid);
            }
        }
        processes_.erase(process->pid);
        directory_.erase(process->pid, process.get());
        return std::unexpected("failed to create actor thread");
    }

    {
        std::lock_guard lock(mutex_);
        /// The thread may already have finished, or shutdown already taken the
        /// other threads: either way nobody will look in `worker` for it.
        if (process->thread_finished || shutting_down_.load(std::memory_order_acquire)) {
            finished_threads_.push_back(std::move(worker));
        } else {
            process->worker = std::move(worker);
        }
    }

    return process->pid;
}

thread_local std::shared_ptr<ActorSystem::ActorProcess> ActorSystem::t_bound_process_{};

bool ActorSystem::bind_current_thread_pid(const types::Pid& pid) {
    std::lock_guard lock(mutex_);
    auto process = lookup_process_unsafe(pid);
    if (!process) return false;
    if (!process->alive.load(std::memory_order_acquire)) return false;
    bind_process_unsafe(process);
    return true;
}

void ActorSystem::bind_process_unsafe(const std::shared_ptr<ActorProcess>& process) {
    g_thread_actor_binding.system = this;
    g_thread_actor_binding.pid = process->pid;
    g_thread_actor_binding.active = true;
    g_thread_actor_binding.reductions_counter = &process->reductions;
    g_thread_actor_binding.yield_reason = &process->last_yield_reason;
    t_bound_process_ = process;
    process->run_state.store(RunState::Running, std::memory_order_relaxed);
    process->last_yield_reason.store(
        YieldReason::None,
        std::memory_order_relaxed);
}

void ActorSystem::unbind_current_thread_pid() {
    if (g_thread_actor_binding.system != this) return;
    g_thread_actor_binding.system = nullptr;
    g_thread_actor_binding.pid = {};
    g_thread_actor_binding.active = false;
    g_thread_actor_binding.reductions_counter = nullptr;
    g_thread_actor_binding.yield_reason = nullptr;
    t_bound_process_.reset();
}

ActorSystem::ActorProcess* ActorSystem::bound_process(const types::Pid& pid) const noexcept {
    if (g_thread_actor_binding.system != this || !g_thread_actor_binding.active) return nullptr;
    if (!(g_thread_actor_binding.pid == pid)) return nullptr;
    return t_bound_process_.get();
}

/**
 * A receive by the bound actor itself that does not wait: the pool's
 * receive, which suspends instead. It changes no state a sender reads (a
 * sender wakes only a Waiting actor, and a running one is not Waiting), so
 * it needs no lock. A receive that may wait marks the actor Waiting under
 * mutex_, so that a sender's wake-up cannot be missed: that keeps the lock.
 */
ActorSystem::ActorProcess* ActorSystem::bound_process_for_non_blocking_receive(
    const types::Pid& pid,
    std::optional<std::chrono::milliseconds> timeout) const noexcept {
    if (!timeout.has_value() || timeout->count() > 0) return nullptr;
    return bound_process(pid);
}

void ActorSystem::mark_own_process_after_receive(ActorProcess& process) noexcept {
    process.run_state.store(
        process.alive.load(std::memory_order_acquire) ? RunState::Running : RunState::Exited,
        std::memory_order_relaxed);
}

std::optional<types::Pid> ActorSystem::current_pid() const {
    if (g_thread_actor_binding.system != this || !g_thread_actor_binding.active) {
        return std::nullopt;
    }
    return g_thread_actor_binding.pid;
}

bool ActorSystem::send(const types::Pid& pid, BinaryMessage message) {
    return send_checked(pid, std::move(message)) == SendStatus::Delivered;
}

/**
 * True when the calling thread runs an actor that has already exited, e.g.
 * one that was killed (or killed itself) and has not reached a point where
 * its code stops. Such an actor must not be observed doing anything more:
 * its monitors already have DOWN, so a message from it after that would
 * contradict the DOWN (a worker pool would see a result from a worker it
 * had written off).
 */
bool ActorSystem::current_actor_exited() const {
    const auto pid = current_pid();
    if (!pid.has_value()) return false;
    const auto* process = bound_process(*pid);
    return process && !process->alive.load(std::memory_order_acquire);
}

ActorSystem::SendStatus ActorSystem::send_checked(const types::Pid& pid, BinaryMessage message) {
    // A send from an exited actor is dropped; as for any send, the sender is not told.
    if (current_actor_exited()) return SendStatus::Delivered;
    if (tracer_.enabled()) trace(
        TraceEventKind::Send,
        current_pid().value_or(types::Pid{}),
        pid,
        message.size(),
        0,
        &message);

    if (pid.node_id == local_node_id_) {
        /// The common case, on the pool: no mutex_ at all.
        if (auto fast = try_send_local_fast(pid, message); fast.has_value()) return *fast;

        std::vector<std::pair<std::shared_ptr<Mailbox>, Message>> outbox;
        std::vector<RemoteSignal> remote_signals;
        std::vector<RemoteMonitorSubscription> remote_demonitors;
        std::vector<RetiredActor> retired;
        SendStatus status = SendStatus::NoSuchPid;
        {
            std::lock_guard lock(mutex_);
            auto process = lookup_process_unsafe(pid);
            if (!process) {
                status = SendStatus::NoSuchPid;
            } else if (!process->alive.load(std::memory_order_acquire)) {
                status = SendStatus::DeadPid;
            } else {
                status = deliver_payload_unsafe(
                    pid,
                    std::move(message),
                    outbox,
                    remote_signals,
                    remote_demonitors,
                    retired);
            }
        }
        apply_outbox_messages(outbox);
        apply_remote_demonitors(remote_demonitors);
        apply_remote_signals(remote_signals);
        free_retired_actors(retired);
        return status;
    }

    if (!node_transport_) {
        return SendStatus::NoRoute;
    }

    auto sender = current_pid();
    const types::Pid from = sender.value_or(types::Pid{
        .node_id = local_node_id_,
        .actor_id = 0,
        .incarnation = 0});
    auto result = node_transport_->send_remote(from, pid, std::move(message));
    switch (result.code) {
        case NodeTransport::SendResultCode::Delivered:
            return SendStatus::Delivered;
        case NodeTransport::SendResultCode::NoRoute:
            return SendStatus::NoRoute;
        case NodeTransport::SendResultCode::TransportError:
            return SendStatus::TransportError;
        case NodeTransport::SendResultCode::PeerBusy:
            return SendStatus::PeerBusy;
    }
    return SendStatus::TransportError;
}

std::string ActorSystem::node_name() const {
    std::lock_guard lock(mutex_);
    return node_name_;
}

std::uint64_t ActorSystem::local_node_id() const noexcept {
    return local_node_id_;
}

bool ActorSystem::configure_node(
    std::string node_name,
    std::string cookie,
    std::string* error_message) {
    if (node_name.empty()) {
        if (error_message) *error_message = "node name must be non-empty";
        return false;
    }
    if (!node_transport_) {
        if (error_message) *error_message = "node transport is unavailable";
        return false;
    }

    if (!node_transport_->configure(node_name, cookie, error_message)) {
        return false;
    }

    {
        std::lock_guard lock(mutex_);
        node_name_ = std::move(node_name);
        node_cookie_ = std::move(cookie);
    }
    return true;
}

void ActorSystem::apply_node_settings(const NodeTransport::Settings& settings) {
    if (node_transport_) node_transport_->apply_settings(settings);
}

bool ActorSystem::node_listen(
    std::string endpoint,
    std::string* error_message,
    std::string* bound_endpoint) {
    if (!node_transport_) {
        if (error_message) *error_message = "node transport is unavailable";
        return false;
    }
    return node_transport_->listen(std::move(endpoint), error_message, bound_endpoint);
}

std::vector<std::string> ActorSystem::node_listen_endpoints() const {
    if (!node_transport_) return {};
    return node_transport_->listen_endpoints();
}

ActorSystem::SendStatus ActorSystem::send_named(
    std::string_view node_name,
    std::string_view name,
    BinaryMessage message) {
    if (current_actor_exited()) return SendStatus::Delivered;
    if (node_name == this->node_name()) {
        auto pid = whereis(name);
        if (!pid.has_value()) return SendStatus::NoSuchPid;
        return send_checked(*pid, std::move(message));
    }
    if (!node_transport_) return SendStatus::NoRoute;

    const types::Pid from = current_pid().value_or(types::Pid{
        .node_id = local_node_id_,
        .actor_id = 0,
        .incarnation = 0});
    auto result = node_transport_->send_named(from, node_name, name, std::move(message));
    switch (result.code) {
        case NodeTransport::SendResultCode::Delivered:
            return SendStatus::Delivered;
        case NodeTransport::SendResultCode::NoRoute:
            return SendStatus::NoRoute;
        case NodeTransport::SendResultCode::TransportError:
            return SendStatus::TransportError;
        case NodeTransport::SendResultCode::PeerBusy:
            return SendStatus::PeerBusy;
    }
    return SendStatus::TransportError;
}

std::expected<std::optional<types::Pid>, std::string> ActorSystem::whereis_on(
    std::string_view node_name,
    std::string_view name,
    std::chrono::milliseconds timeout) {
    if (node_name == this->node_name()) return whereis(name);
    if (!node_transport_) return std::unexpected("node transport is unavailable");
    return node_transport_->whereis_remote(node_name, name, timeout);
}

bool ActorSystem::deliver_named_payload(const std::string& name, BinaryMessage payload) {
    auto pid = whereis(name);
    if (!pid.has_value()) return false;
    return deliver_remote_payload(*pid, std::move(payload));
}

bool ActorSystem::node_connect(
    std::string endpoint,
    std::string* error_message,
    bool reconnect) {
    if (!node_transport_) {
        if (error_message) *error_message = "node transport is unavailable";
        return false;
    }
    return node_transport_->connect(std::move(endpoint), error_message, reconnect);
}

bool ActorSystem::disconnect_node(std::string_view node_name) {
    if (!node_transport_) return false;
    return node_transport_->disconnect_node(node_name);
}

std::vector<ActorSystem::ConnectedNode> ActorSystem::connected_nodes() const {
    if (!node_transport_) return {};
    const auto nodes = node_transport_->connected_nodes();
    std::vector<ConnectedNode> out;
    out.reserve(nodes.size());
    for (const auto& node : nodes) {
        out.push_back(ConnectedNode{
            .node_id = node.node_id,
            .node_name = node.node_name,
            .endpoint = node.endpoint});
    }
    return out;
}

bool ActorSystem::deliver_remote_payload(const types::Pid& pid, BinaryMessage payload) {
    if (pid.node_id != local_node_id_) return false;

    std::vector<std::pair<std::shared_ptr<Mailbox>, Message>> outbox;
    std::vector<RemoteSignal> remote_signals;
    std::vector<RemoteMonitorSubscription> remote_demonitors;
    std::vector<RetiredActor> retired;
    bool queued = false;
    {
        std::lock_guard lock(mutex_);
        /// A remote sender is not told the mailbox was full: as for a lost frame.
        queued = deliver_payload_unsafe(
                     pid,
                     std::move(payload),
                     outbox,
                     remote_signals,
                     remote_demonitors,
                     retired)
            == SendStatus::Delivered;
    }
    apply_outbox_messages(outbox);
    apply_remote_demonitors(remote_demonitors);
    apply_remote_signals(remote_signals);
    free_retired_actors(retired);
    return queued;
}

bool ActorSystem::set_trap_exit(const types::Pid& pid, bool enabled) {
    std::lock_guard lock(mutex_);
    auto process = lookup_process_unsafe(pid);
    if (!process) return false;
    if (!process->alive.load(std::memory_order_acquire)) return false;
    process->trap_exit = enabled;
    return true;
}

bool ActorSystem::link(const types::Pid& lhs, const types::Pid& rhs) {
    // Either side may be on another node; the local one does the linking.
    if (lhs.node_id != local_node_id_ && rhs.node_id == local_node_id_) return link(rhs, lhs);
    const bool remote = rhs.node_id != local_node_id_;
    {
        std::lock_guard lock(mutex_);
        auto left = lookup_process_unsafe(lhs);
        if (!left || !left->alive.load(std::memory_order_acquire)) return false;

        if (lhs == rhs) return true;

        if (!remote) {
            auto right = lookup_process_unsafe(rhs);
            if (!right || !right->alive.load(std::memory_order_acquire)) return false;
            left->links.insert(rhs);
            right->links.insert(lhs);
            trace(TraceEventKind::Link, lhs, rhs);
            return true;
        }

        if (!node_transport_) return false;
        if (!left->links.insert(rhs).second) return true;
        trace(TraceEventKind::Link, lhs, rhs);
    }

    // The peer links back, or answers noproc; with no connection the link
    // breaks at once, as it would when the connection is lost.
    if (node_transport_->send_remote_link(lhs, rhs).code != NodeTransport::SendResultCode::Delivered) {
        ExitReason reason;
        reason.kind = ExitReason::Kind::NoConnection;
        handle_remote_exit(rhs, lhs, std::move(reason));
    }
    return true;
}

bool ActorSystem::unlink(const types::Pid& lhs, const types::Pid& rhs) {
    if (lhs.node_id != local_node_id_ && rhs.node_id == local_node_id_) return unlink(rhs, lhs);
    const bool remote = rhs.node_id != local_node_id_;
    bool changed = false;
    {
        std::lock_guard lock(mutex_);
        auto left = lookup_process_unsafe(lhs);
        if (left) changed = left->links.erase(rhs) > 0 || changed;
        if (!remote) {
            auto right = lookup_process_unsafe(rhs);
            if (right) changed = right->links.erase(lhs) > 0 || changed;
        }
        if (changed) trace(TraceEventKind::Unlink, lhs, rhs);
    }
    if (changed && remote && node_transport_) (void)node_transport_->send_remote_unlink(lhs, rhs);
    return changed;
}

std::optional<ActorSystem::MonitorRef> ActorSystem::monitor(
    const types::Pid& watcher,
    const types::Pid& target) {
    std::vector<std::pair<std::shared_ptr<Mailbox>, Message>> outbox;
    bool enqueue_remote_failure = false;

    MonitorRef ref = 0;
    {
        std::lock_guard lock(mutex_);

        auto watcher_process = lookup_process_unsafe(watcher);
        if (!watcher_process) return std::nullopt;
        if (!watcher_process->alive.load(std::memory_order_acquire)) return std::nullopt;

        ref = next_monitor_ref_.fetch_add(1, std::memory_order_relaxed);
        if (ref == 0) {
            ref = next_monitor_ref_.fetch_add(1, std::memory_order_relaxed);
            if (ref == 0) return std::nullopt;
        }

        watcher_process->monitors.insert(ref);
        MonitorSubscription subscription;
        subscription.ref = ref;
        subscription.watcher = watcher;
        subscription.target = target;
        subscription.kind = (target.node_id == local_node_id_)
            ? MonitorSubscription::Kind::LocalProcess
            : MonitorSubscription::Kind::RemoteProcess;
        add_monitor_unsafe(subscription);

        if (subscription.kind == MonitorSubscription::Kind::LocalProcess) {
            auto target_process = lookup_process_unsafe(target);
            if (!target_process || !target_process->alive.load(std::memory_order_acquire)) {
                erase_monitor_unsafe(ref);
                ExitReason down_reason;
                down_reason.kind = ExitReason::Kind::NoProc;
                (void)enqueue_message_unsafe(
                    watcher,
                    Message::make_down(ref, target, down_reason),
                    outbox);
            }
        } else if (!node_transport_) {
            erase_monitor_unsafe(ref);
            enqueue_remote_failure = true;
        }
    }

    if (!enqueue_remote_failure && target.node_id != local_node_id_ && node_transport_) {
        auto sent = node_transport_->send_remote_monitor(watcher, target, ref);
        if (sent.code != NodeTransport::SendResultCode::Delivered) {
            enqueue_remote_failure = true;
        }
    }

    if (enqueue_remote_failure) {
        std::lock_guard lock(mutex_);
        auto monitor_it = monitor_refs_.find(ref);
        if (monitor_it != monitor_refs_.end() && monitor_it->second.watcher == watcher) {
            erase_monitor_unsafe(ref);
            ExitReason down_reason;
            down_reason.kind = ExitReason::Kind::NoConnection;
            (void)enqueue_message_unsafe(
                watcher,
                Message::make_down(ref, target, down_reason),
                outbox);
        }
    }

    apply_outbox_messages(outbox);
    return ref;
}

std::optional<ActorSystem::MonitorRef> ActorSystem::monitor_node(
    const types::Pid& watcher,
    std::string node_name) {
    if (node_name.empty()) return std::nullopt;

    std::vector<std::pair<std::shared_ptr<Mailbox>, Message>> outbox;
    MonitorRef ref = 0;

    {
        std::lock_guard lock(mutex_);
        auto watcher_process = lookup_process_unsafe(watcher);
        if (!watcher_process) return std::nullopt;
        if (!watcher_process->alive.load(std::memory_order_acquire)) return std::nullopt;

        ref = next_monitor_ref_.fetch_add(1, std::memory_order_relaxed);
        if (ref == 0) {
            ref = next_monitor_ref_.fetch_add(1, std::memory_order_relaxed);
            if (ref == 0) return std::nullopt;
        }

        watcher_process->monitors.insert(ref);
        MonitorSubscription subscription;
        subscription.ref = ref;
        subscription.watcher = watcher;
        subscription.kind = MonitorSubscription::Kind::Node;
        subscription.node_name = node_name;
        add_monitor_unsafe(std::move(subscription));
    }

    if (node_transport_) {
        const auto nodes = node_transport_->connected_nodes();
        auto found = std::find_if(nodes.begin(), nodes.end(), [&node_name](const auto& node) {
            return node.node_name == node_name;
        });
        if (found != nodes.end()) {
            std::lock_guard lock(mutex_);
            (void)enqueue_message_unsafe(
                watcher,
                Message::make_node_up(ref, found->node_name, found->node_id),
                outbox);
        }
    }

    apply_outbox_messages(outbox);
    return ref;
}

bool ActorSystem::demonitor(
    const types::Pid& watcher,
    MonitorRef ref,
    bool flush_down_message) {
    std::shared_ptr<Mailbox> watcher_mailbox;
    std::optional<MonitorSubscription> removed_subscription;
    bool removed = false;

    {
        std::lock_guard lock(mutex_);
        auto watcher_process = lookup_process_unsafe(watcher);
        if (!watcher_process) return false;
        if (!watcher_process->alive.load(std::memory_order_acquire)) return false;

        watcher_mailbox = watcher_process->mailbox;

        if (watcher_process->monitors.contains(ref)) {
            auto monitor_it = monitor_refs_.find(ref);
            if (monitor_it != monitor_refs_.end()) {
                removed_subscription = monitor_it->second;
            }
            erase_monitor_unsafe(ref);
            removed = true;
        }
    }

    if (removed
        && removed_subscription.has_value()
        && removed_subscription->kind == MonitorSubscription::Kind::RemoteProcess
        && node_transport_) {
        (void)node_transport_->send_remote_demonitor(
            watcher,
            removed_subscription->target,
            ref);
    }

    if (flush_down_message && watcher_mailbox) {
        flush_monitor_messages_unsafe(watcher_mailbox, ref, flush_down_message);
    }

    return removed;
}

bool ActorSystem::signal_exit(
    const std::optional<types::Pid>& from,
    const types::Pid& target,
    ExitReason reason,
    bool untrappable) {
    std::vector<std::pair<std::shared_ptr<Mailbox>, Message>> outbox;
    std::vector<RemoteSignal> remote_signals;
    std::vector<RemoteMonitorSubscription> remote_demonitors;
    std::vector<RetiredActor> retired;
    bool handled = false;

    {
        std::lock_guard lock(mutex_);

        auto target_process = lookup_process_unsafe(target);
        if (!target_process) return false;
        if (!target_process->alive.load(std::memory_order_acquire)) return false;

        const bool self_signal = from.has_value() && *from == target;
        if (!self_signal && !untrappable && is_normal_exit(reason)) {
            handled = true;
        } else if (!self_signal && !untrappable && target_process->trap_exit && from.has_value()) {
            handled = enqueue_message_unsafe(
                target,
                Message::make_exit(*from, std::move(reason)),
                outbox);
        } else {
            terminate_actor_chain_unsafe(
                target,
                std::move(reason),
                outbox,
                remote_signals,
                remote_demonitors,
                retired);
            handled = true;
        }
    }

    apply_outbox_messages(outbox);
    apply_remote_demonitors(remote_demonitors);
    apply_remote_signals(remote_signals);
    free_retired_actors(retired);
    return handled;
}

void ActorSystem::complete_actor(const types::Pid& pid, ExitReason reason) {
    std::vector<std::pair<std::shared_ptr<Mailbox>, Message>> outbox;
    std::vector<RemoteSignal> remote_signals;
    std::vector<RemoteMonitorSubscription> remote_demonitors;
    std::vector<RetiredActor> retired;
    {
        std::lock_guard lock(mutex_);
        terminate_actor_chain_unsafe(
            pid,
            std::move(reason),
            outbox,
            remote_signals,
            remote_demonitors,
            retired);
    }
    apply_outbox_messages(outbox);
    apply_remote_demonitors(remote_demonitors);
    apply_remote_signals(remote_signals);
    free_retired_actors(retired);
}

bool ActorSystem::current_actor_is_scheduled() const {
    const auto pid = current_pid();
    if (!pid.has_value()) return false;
    /// Set at spawn, before the actor is published, and never changed.
    const auto* process = bound_process(*pid);
    return process && process->managed_by_scheduler;
}

void ActorSystem::prepare_receive_suspend(
    const types::Pid& pid,
    std::size_t seen_mailbox_size,
    std::optional<std::chrono::steady_clock::time_point> deadline) {
    /// Read only by this actor's own dispatch, on this thread, when its slice ends.
    if (auto* process = bound_process(pid)) {
        process->receive_seen_size.store(seen_mailbox_size, std::memory_order_release);
        process->receive_suspended.store(true, std::memory_order_release);
    } else {
        std::lock_guard lock(mutex_);
        auto found = lookup_process_unsafe(pid);
        if (!found) return;
        found->receive_seen_size.store(seen_mailbox_size, std::memory_order_release);
        found->receive_suspended.store(true, std::memory_order_release);
    }
    if (!deadline.has_value()) return;

    std::lock_guard timer_lock(receive_timer_mutex_);
    if (receive_timer_stop_) return;
    /// A receive resumed early suspends again with the same deadline: one timer is enough.
    auto [first, last] = receive_timers_.equal_range(*deadline);
    for (auto it = first; it != last; ++it) {
        if (it->second == pid) return;
    }
    receive_timers_.emplace(*deadline, pid);
    if (!receive_timer_thread_.joinable()) {
        receive_timer_thread_ = std::thread([this] { receive_timer_loop(); });
    }
    receive_timer_cv_.notify_one();
}

void ActorSystem::receive_timer_loop() {
    std::unique_lock lock(receive_timer_mutex_);
    while (!receive_timer_stop_) {
        if (receive_timers_.empty()) {
            receive_timer_cv_.wait(lock);
            continue;
        }
        const auto next = receive_timers_.begin()->first;
        if (std::chrono::steady_clock::now() < next) {
            receive_timer_cv_.wait_until(lock, next);
            continue;
        }
        std::vector<types::Pid> due;
        const auto now = std::chrono::steady_clock::now();
        while (!receive_timers_.empty() && receive_timers_.begin()->first <= now) {
            due.push_back(receive_timers_.begin()->second);
            receive_timers_.erase(receive_timers_.begin());
        }
        lock.unlock();
        for (const auto& pid : due) notify_external_runnable(pid);
        lock.lock();
    }
}

std::optional<ActorSystem::Message> ActorSystem::receive(
    const types::Pid& pid,
    std::optional<std::chrono::milliseconds> timeout) {
    if (auto* own = bound_process_for_non_blocking_receive(pid, timeout)) {
        auto message = own->mailbox->pop(timeout);
        mark_own_process_after_receive(*own);
        trace_receive(pid, message);
        return message;
    }

    std::shared_ptr<Mailbox> mailbox;
    std::shared_ptr<ActorProcess> process;
    {
        std::lock_guard lock(mutex_);
        process = lookup_process_unsafe(pid);
        if (!process) return std::nullopt;
        mailbox = process->mailbox;
        mark_process_waiting_if_blocking_receive_unsafe(process, timeout);
    }

    auto message = mailbox->pop(timeout);

    {
        std::lock_guard lock(mutex_);
        auto refreshed = lookup_process_unsafe(pid);
        if (!refreshed) return message;
        if (refreshed->alive.load(std::memory_order_acquire)) {
            mark_process_running_unsafe(refreshed);
        } else {
            mark_process_exited_unsafe(refreshed);
        }
    }

    trace_receive(pid, message);
    return message;
}

std::expected<std::optional<ActorSystem::Message>, error::RuntimeError>
ActorSystem::receive_matching(
    const types::Pid& pid,
    std::optional<std::chrono::milliseconds> timeout,
    const MessageMatcher& matcher) {
    if (auto* own = bound_process_for_non_blocking_receive(pid, timeout)) {
        auto matched = own->mailbox->pop_matching(timeout, matcher);
        mark_own_process_after_receive(*own);
        if (matched.has_value()) trace_receive(pid, *matched);
        return matched;
    }

    std::shared_ptr<Mailbox> mailbox;
    std::shared_ptr<ActorProcess> process;
    {
        std::lock_guard lock(mutex_);
        process = lookup_process_unsafe(pid);
        if (!process) return std::optional<Message>{};
        mailbox = process->mailbox;
        mark_process_waiting_if_blocking_receive_unsafe(process, timeout);
    }

    auto matched = mailbox->pop_matching(timeout, matcher);

    {
        std::lock_guard lock(mutex_);
        auto refreshed = lookup_process_unsafe(pid);
        if (refreshed) {
            if (refreshed->alive.load(std::memory_order_acquire)) {
                mark_process_running_unsafe(refreshed);
            } else {
                mark_process_exited_unsafe(refreshed);
            }
        }
    }

    if (matched.has_value()) trace_receive(pid, *matched);
    return matched;
}

std::optional<std::size_t> ActorSystem::mailbox_size(const types::Pid& pid) const {
    if (const auto* own = bound_process(pid)) return own->mailbox->size();
    std::shared_ptr<Mailbox> mailbox;
    {
        std::lock_guard lock(mutex_);
        auto process = lookup_process_unsafe(pid);
        if (!process) return std::nullopt;
        mailbox = process->mailbox;
    }
    return mailbox->size();
}

std::optional<ActorSystem::ProcessInfo> ActorSystem::process_info(
    const types::Pid& pid) const {
    std::shared_ptr<ActorProcess> process;
    ProcessInfo info;
    {
        std::lock_guard lock(mutex_);
        process = lookup_process_unsafe(pid);
        /// An exited actor is gone, even while its code winds down.
        if (!process || !process->alive.load(std::memory_order_acquire)) return std::nullopt;

        info.pid = process->pid;
        info.alive = process->alive.load(std::memory_order_acquire);
        info.registered_name = process->registered_name;
        info.reductions = process->reductions.load(std::memory_order_relaxed);
        info.run_state = process->run_state.load(std::memory_order_relaxed);
        info.last_yield_reason = process->last_yield_reason.load(std::memory_order_relaxed);

        info.links.reserve(process->links.size());
        for (const auto& linked_pid : process->links) {
            info.links.push_back(linked_pid);
        }

        info.monitors.reserve(process->monitors.size());
        for (const auto ref : process->monitors) {
            info.monitors.push_back(ref);
        }
    }

    info.mailbox_length = process->mailbox->size();

    std::sort(
        info.links.begin(),
        info.links.end(),
        pid_less);
    std::sort(info.monitors.begin(), info.monitors.end());
    return info;
}

std::vector<ActorSystem::ProcessInfo> ActorSystem::list_processes() const {
    std::vector<ProcessInfo> infos;
    {
        std::lock_guard lock(mutex_);
        infos.reserve(processes_.size());
        for (const auto& [_, process] : processes_) {
            if (!process) continue;

            ProcessInfo info;
            info.pid = process->pid;
            info.alive = process->alive.load(std::memory_order_acquire);
            info.mailbox_length = process->mailbox->size();
            info.registered_name = process->registered_name;
            info.reductions = process->reductions.load(std::memory_order_relaxed);
            info.run_state = process->run_state.load(std::memory_order_relaxed);
            info.last_yield_reason = process->last_yield_reason.load(std::memory_order_relaxed);

            info.links.reserve(process->links.size());
            for (const auto& linked_pid : process->links) {
                info.links.push_back(linked_pid);
            }
            std::sort(info.links.begin(), info.links.end(), pid_less);

            info.monitors.reserve(process->monitors.size());
            for (const auto ref : process->monitors) {
                info.monitors.push_back(ref);
            }
            std::sort(info.monitors.begin(), info.monitors.end());

            infos.push_back(std::move(info));
        }
    }

    std::sort(
        infos.begin(),
        infos.end(),
        [](const ProcessInfo& lhs, const ProcessInfo& rhs) {
            return pid_less(lhs.pid, rhs.pid);
        });
    return infos;
}

void ActorSystem::set_scheduler_mode(SchedulerMode mode) {
    std::lock_guard lock(mutex_);

    if (scheduler_) {
        scheduler_->shutdown();
        scheduler_.reset();
    }

    scheduler_mode_ = mode;
    published_scheduler_mode_.store(mode, std::memory_order_release);

    if (mode == SchedulerMode::ThreadPerActor) return;

    /**
     * Every call an actor makes runs on its own scheduler thread. When one
     * call holds a scheduler for longer than the stall threshold while
     * other actors are queued, the scheduler hands that slot to a new
     * thread (see Scheduler). ETA_ACTOR_STALL_THRESHOLD_MS=0 turns that
     * off; ETA_ACTOR_MAX_STALLED_THREADS caps the threads stalled at once.
     */
    Scheduler::Options scheduler_options;
    scheduler_options.stall_threshold = std::chrono::milliseconds(parse_count_env_allow_zero(
        "ETA_ACTOR_STALL_THRESHOLD_MS",
        static_cast<std::size_t>(scheduler_options.stall_threshold.count())));
    scheduler_options.max_stalled_threads = parse_size_t_env(
        "ETA_ACTOR_MAX_STALLED_THREADS",
        scheduler_options.max_stalled_threads);

    Scheduler::DispatchFn dispatch{};
    if (mode == SchedulerMode::Pool) {
        dispatch = [this](const types::Pid& pid, std::size_t worker_index) {
            dispatch_pool_runnable(pid, worker_index);
        };
    } else {
        dispatch = [this](const types::Pid& pid, std::size_t) {
            dispatch_shadow_runnable(pid);
        };
    }

    scheduler_ = std::make_unique<Scheduler>(
        default_scheduler_worker_count(),
        std::move(dispatch),
        scheduler_options);
    scheduler_->start();
}

ActorSystem::SchedulerMode ActorSystem::scheduler_mode() const {
    return published_scheduler_mode_.load(std::memory_order_acquire);
}

ActorSystem::SchedulerStats ActorSystem::scheduler_stats() const {
    std::lock_guard lock(mutex_);
    SchedulerStats stats;
    stats.mode = scheduler_mode_;
    stats.system_lock = mutex_.stats();
    for (const auto& [_, process] : processes_) {
        if (process && process->alive.load(std::memory_order_acquire)) ++stats.live_actors;
    }
    if (!scheduler_) return stats;

    stats.worker_count = scheduler_->worker_count();
    const auto snapshot = scheduler_->stats_snapshot();
    stats.runnable_queue_depth = snapshot.runnable_queue_depth;
    stats.scheduler_wakeups = snapshot.scheduler_wakeups;
    stats.enqueued = snapshot.enqueued;
    stats.dequeued = snapshot.dequeued;
    stats.steals = snapshot.steals;
    stats.global_queue_depth = snapshot.global_queue_depth;
    stats.stall_handoffs = snapshot.stall_handoffs;
    stats.stalled_threads = snapshot.stalled_threads;
    stats.global_queue_lock = snapshot.global_queue_lock;
    stats.worker_queue_locks = snapshot.worker_queue_locks;
    return stats;
}

void ActorSystem::notify_external_runnable(const types::Pid& pid) {
    /// Timers wake actors often: found through the directory, under the actor's state lock.
    auto process = directory_.find(pid);
    if (!process) return;
    std::lock_guard state(process->state_mutex);
    if (!process->alive.load(std::memory_order_acquire)) return;
    if (scheduler_mode_ == SchedulerMode::Pool && !process->managed_by_scheduler) return;

    process->run_state.store(RunState::Runnable, std::memory_order_relaxed);
    if (scheduler_mode_ == SchedulerMode::Pool) {
        if (process->in_dispatch.load(std::memory_order_acquire)) return;
        enqueue_runnable_unsafe(process);
        return;
    }
    if (scheduler_mode_ == SchedulerMode::PoolShadow) {
        enqueue_runnable_unsafe(process);
    }
}

bool ActorSystem::pid_exists(const types::Pid& pid) const {
    std::lock_guard lock(mutex_);
    auto process = lookup_process_unsafe(pid);
    if (!process) return false;
    return process->alive.load(std::memory_order_acquire);
}

bool ActorSystem::register_name(std::string name, const types::Pid& pid) {
    if (name.empty()) return false;

    std::lock_guard lock(mutex_);

    auto process = lookup_process_unsafe(pid);
    if (!process) return false;
    if (!process->alive.load(std::memory_order_acquire)) return false;

    auto by_name = registry_by_name_.find(name);
    if (by_name != registry_by_name_.end() && by_name->second != pid) {
        return false;
    }

    auto by_pid = registry_by_pid_.find(pid);
    if (by_pid != registry_by_pid_.end() && by_pid->second != name) {
        return false;
    }

    if (process->registered_name.empty()) {
        process->registered_name = name;
    } else if (process->registered_name != name) {
        return false;
    }

    registry_by_name_[name] = pid;
    registry_by_pid_[pid] = std::move(name);
    return true;
}

bool ActorSystem::unregister_name(std::string_view name) {
    if (name.empty()) return false;

    std::lock_guard lock(mutex_);

    auto by_name = registry_by_name_.find(std::string(name));
    if (by_name == registry_by_name_.end()) return false;

    const auto pid = by_name->second;
    registry_by_name_.erase(by_name);

    auto by_pid = registry_by_pid_.find(pid);
    if (by_pid != registry_by_pid_.end()) {
        registry_by_pid_.erase(by_pid);
    }

    auto process = lookup_process_unsafe(pid);
    if (process) {
        process->registered_name.clear();
    }
    return true;
}

std::optional<types::Pid> ActorSystem::whereis(std::string_view name) const {
    if (name.empty()) return std::nullopt;

    std::lock_guard lock(mutex_);
    auto it = registry_by_name_.find(std::string(name));
    if (it == registry_by_name_.end()) return std::nullopt;

    auto process = lookup_process_unsafe(it->second);
    if (!process) return std::nullopt;
    if (!process->alive.load(std::memory_order_acquire)) return std::nullopt;
    return it->second;
}

std::vector<std::string> ActorSystem::registered_names() const {
    std::lock_guard lock(mutex_);

    std::vector<std::string> names;
    names.reserve(registry_by_name_.size());
    for (const auto& [name, _] : registry_by_name_) {
        names.push_back(name);
    }

    std::sort(names.begin(), names.end());
    return names;
}

void ActorSystem::dispatch_pool_runnable(const types::Pid& pid, std::size_t worker_index) {
    /// Found and started without mutex_: the actor's own state lock is enough.
    auto process = directory_.find(pid);
    if (!process) return;
    {
        std::lock_guard state(process->state_mutex);
        process->run_queue_enqueued.store(false, std::memory_order_relaxed);
        if (!process->managed_by_scheduler) return;
        if (!process->alive.load(std::memory_order_acquire)) {
            process->in_dispatch.store(false, std::memory_order_relaxed);
            return;
        }
        if (process->run_state.load(std::memory_order_relaxed) != RunState::Runnable) {
            return;
        }
        process->in_dispatch.store(true, std::memory_order_release);
        bind_process_unsafe(process);
    }

    ExitReason reason;
    reason.kind = ExitReason::Kind::Normal;

    trace(TraceEventKind::In, pid);
    try {
        process->entry(pid);
    } catch (...) {
        reason = error_reason_for(pid, describe_current_exception());
    }
    if (tracer_.enabled()) trace(
        TraceEventKind::Out,
        pid,
        {},
        0,
        static_cast<std::uint8_t>(process->last_yield_reason.load(std::memory_order_relaxed)));

    /**
     * The actor's state lock ends the slice: it clears in_dispatch and, for
     * an actor that yielded, queues it again or marks it Waiting. A sender
     * wakes the actor under the same lock, so a message sent meanwhile is
     * seen here or wakes the actor, never neither. An exit decides under it
     * too whether the slice or the exit retires the actor.
     */
    YieldReason yield_reason = YieldReason::None;
    bool alive = false;
    std::vector<RetiredActor> retired;
    {
        std::lock_guard state(process->state_mutex);
        process->in_dispatch.store(false, std::memory_order_release);
        alive = process->alive.load(std::memory_order_acquire);
        yield_reason = process->last_yield_reason.load(std::memory_order_relaxed);
        if (alive && reason.kind != ExitReason::Kind::Error) {
            requeue_after_yield_unsafe(process, yield_reason);
        }
    }
    if (!alive) {
        /// Killed while its slice ran: the kill left the entry and the record to us.
        std::lock_guard lock(mutex_);
        retire_actor_unsafe(*process, retired);
        forget_actor_unsafe(process);
    }

    unbind_current_thread_pid();
    free_retired_actors(retired);

    if (reason.kind == ExitReason::Kind::Error) {
        report_crash(pid, reason);
        complete_actor(pid, reason);
        return;
    }
    if (!alive) return;

    if (yield_reason == YieldReason::BudgetExhausted
        || yield_reason == YieldReason::BlockedOnReceive) {
        return;
    }

    if (yield_reason == YieldReason::Error) {
        reason = error_reason_for(pid, "actor failed");
        report_crash(pid, reason);
        complete_actor(pid, reason);
        return;
    }

    complete_actor(pid, reason);
}

void ActorSystem::requeue_after_yield_unsafe(
    const std::shared_ptr<ActorProcess>& process,
    YieldReason yield_reason) {
    if (yield_reason == YieldReason::BudgetExhausted) {
        /**
         * Out of budget: to the back of the global queue, as before, so busy
         * actors take turns with everything else. On its own worker's queue
         * it would come round again before anything queued globally (new
         * actors, timer wake-ups), which waits for every 61st pick.
         */
        process->run_state.store(RunState::Runnable, std::memory_order_relaxed);
        enqueue_runnable_unsafe(process, std::nullopt, /*to_global_queue=*/true);
        return;
    }
    if (yield_reason != YieldReason::BlockedOnReceive) return;

    /**
     * A receive that suspended has already looked at the first `seen`
     * messages and wanted none of them: only a newer one (or its
     * deadline's timer) makes it worth running again.
     */
    const bool receive_suspended =
        process->receive_suspended.exchange(false, std::memory_order_acq_rel);
    const std::size_t seen = receive_suspended
        ? process->receive_seen_size.load(std::memory_order_acquire)
        : 0;
    if (process->run_state.load(std::memory_order_relaxed) == RunState::Runnable) {
        enqueue_runnable_unsafe(process);
        return;
    }
    if (process->mailbox->size() > seen) {
        process->run_state.store(RunState::Runnable, std::memory_order_relaxed);
        enqueue_runnable_unsafe(process);
    } else {
        process->run_state.store(RunState::Waiting, std::memory_order_relaxed);
    }
}

void ActorSystem::dispatch_shadow_runnable(const types::Pid& pid) {
    std::lock_guard lock(mutex_);
    auto process = lookup_process_unsafe(pid);
    if (!process) return;
    process->run_queue_enqueued.store(false, std::memory_order_relaxed);
}

void ActorSystem::mark_process_waiting_if_blocking_receive_unsafe(
    const std::shared_ptr<ActorProcess>& process,
    std::optional<std::chrono::milliseconds> timeout) {
    if (!process) return;
    if (!process->alive.load(std::memory_order_acquire)) return;

    const bool potentially_blocking_receive =
        !timeout.has_value() || timeout->count() > 0;
    if (!potentially_blocking_receive) return;
    std::lock_guard state(process->state_mutex);
    if (process->mailbox->size() > 0) return;
    process->run_state.store(RunState::Waiting, std::memory_order_relaxed);
}

void ActorSystem::mark_process_running_unsafe(const std::shared_ptr<ActorProcess>& process) {
    if (!process) return;
    if (!process->alive.load(std::memory_order_acquire)) return;
    process->run_state.store(RunState::Running, std::memory_order_relaxed);
}

void ActorSystem::mark_process_exited_unsafe(const std::shared_ptr<ActorProcess>& process) {
    if (!process) return;
    process->run_state.store(RunState::Exited, std::memory_order_relaxed);
}

void ActorSystem::mark_process_runnable_from_message_unsafe(
    const std::shared_ptr<ActorProcess>& process) {
    if (!process) return;
    std::lock_guard state(process->state_mutex);
    mark_process_runnable_from_message_locked(process);
}

/**
 * Wake a Waiting actor for a message just queued. With the actor's dispatch
 * ending under the same state lock (requeue_after_yield_unsafe), a message
 * is either seen there, in the mailbox, or finds the actor Waiting here.
 */
void ActorSystem::mark_process_runnable_from_message_locked(
    const std::shared_ptr<ActorProcess>& process) {
    if (!process) return;
    if (!process->alive.load(std::memory_order_acquire)) return;

    const auto previous = process->run_state.load(std::memory_order_relaxed);
    if (previous != RunState::Waiting) return;

    process->run_state.store(RunState::Runnable, std::memory_order_relaxed);
    if (scheduler_mode_ == SchedulerMode::Pool) {
        if (!process->managed_by_scheduler) return;
        if (process->in_dispatch.load(std::memory_order_acquire)) return;
    }
    enqueue_runnable_unsafe(process);
}

void ActorSystem::enqueue_runnable_unsafe(
    const std::shared_ptr<ActorProcess>& process,
    std::optional<std::size_t> preferred_worker_index,
    bool to_global_queue) {
    if (!process) return;
    if (scheduler_mode_ != SchedulerMode::Pool && scheduler_mode_ != SchedulerMode::PoolShadow) {
        return;
    }
    if (scheduler_mode_ == SchedulerMode::Pool && !process->managed_by_scheduler) return;
    if (!scheduler_) return;

    if (process->run_queue_enqueued.exchange(true, std::memory_order_acq_rel)) return;

    bool queued = false;
    if (scheduler_mode_ == SchedulerMode::Pool && preferred_worker_index.has_value()) {
        queued = scheduler_->enqueue_for_worker(*preferred_worker_index, process->pid);
    } else if (scheduler_mode_ == SchedulerMode::Pool && !to_global_queue) {
        /// Woken from a worker: onto that worker's own queue (others steal it if idle).
        queued = scheduler_->enqueue_from_current_thread(process->pid);
    } else {
        queued = scheduler_->enqueue(process->pid);
    }
    if (!queued) {
        process->run_queue_enqueued.store(false, std::memory_order_release);
    }
}

std::size_t ActorSystem::default_scheduler_worker_count() noexcept {
    if (const auto configured = parse_size_t_env("ETA_ACTOR_SCHEDULERS", 0u);
        configured > 0) {
        return configured;
    }
    const auto concurrency = std::thread::hardware_concurrency();
    return concurrency == 0 ? 1u : static_cast<std::size_t>(concurrency);
}

void ActorSystem::add_current_thread_reductions(std::uint64_t units) noexcept {
    if (units == 0) return;
    if (g_thread_actor_binding.system != this || !g_thread_actor_binding.active) {
        return;
    }
    auto* reductions_counter = g_thread_actor_binding.reductions_counter;
    if (!reductions_counter) return;
    reductions_counter->fetch_add(units, std::memory_order_relaxed);
}

void ActorSystem::set_current_thread_last_yield_reason(YieldReason reason) noexcept {
    if (g_thread_actor_binding.system != this || !g_thread_actor_binding.active) {
        return;
    }
    auto* yield_reason = g_thread_actor_binding.yield_reason;
    if (!yield_reason) return;
    yield_reason->store(reason, std::memory_order_relaxed);
}

void ActorSystem::shutdown() {
    if (shutting_down_.exchange(true, std::memory_order_acq_rel)) return;
    {
        std::lock_guard timer_lock(receive_timer_mutex_);
        receive_timer_stop_ = true;
        receive_timers_.clear();
    }
    receive_timer_cv_.notify_all();
    if (receive_timer_thread_.joinable()
        && receive_timer_thread_.get_id() != std::this_thread::get_id()) {
        receive_timer_thread_.join();
    }
    if (node_transport_) {
        node_transport_->shutdown();
    }

    std::vector<std::thread> workers;
    {
        std::lock_guard lock(mutex_);
        monitor_refs_.clear();
        local_monitors_by_target_.clear();
        remote_watchers_by_target_.clear();
        registry_by_name_.clear();
        registry_by_pid_.clear();
        for (const auto& [_, process] : processes_) {
            {
                std::lock_guard state(process->state_mutex);
                process->alive.store(false, std::memory_order_release);
                process->run_state.store(RunState::Exited, std::memory_order_relaxed);
                process->run_queue_enqueued.store(false, std::memory_order_relaxed);
                process->in_dispatch.store(false, std::memory_order_relaxed);
            }
            process->links.clear();
            process->monitors.clear();
            process->registered_name.clear();
            process->mailbox->close();
            /// Taken under the lock: a finishing thread moves its own handle under it too.
            if (process->worker.joinable()) workers.push_back(std::move(process->worker));
        }
    }

    if (scheduler_) {
        scheduler_->shutdown();
        scheduler_.reset();
    }

    const auto current_thread = std::this_thread::get_id();
    for (auto& worker : workers) {
        if (worker.get_id() == current_thread) {
            worker.detach();
        } else {
            worker.join();
        }
    }

    {
        std::lock_guard lock(mutex_);
        processes_.clear();
        directory_.clear();
    }
    join_finished_threads();

    unbind_current_thread_pid();
}

ActorSystem::ProcessDirectory::Shard& ActorSystem::ProcessDirectory::shard_for(
    const types::Pid& pid) const noexcept {
    /// Actor ids are handed out in order, so they spread evenly over the shards.
    return shards_[static_cast<std::size_t>(pid.actor_id % kShards)];
}

std::shared_ptr<ActorSystem::ActorProcess> ActorSystem::ProcessDirectory::find(
    const types::Pid& pid) const {
    auto& shard = shard_for(pid);
    std::lock_guard lock(shard.mutex);
    auto it = shard.entries.find(pid);
    return it == shard.entries.end() ? nullptr : it->second;
}

void ActorSystem::ProcessDirectory::insert(const std::shared_ptr<ActorProcess>& process) {
    auto& shard = shard_for(process->pid);
    std::lock_guard lock(shard.mutex);
    shard.entries.insert_or_assign(process->pid, process);
}

void ActorSystem::ProcessDirectory::erase(const types::Pid& pid, const ActorProcess* expected) {
    auto& shard = shard_for(pid);
    std::lock_guard lock(shard.mutex);
    auto it = shard.entries.find(pid);
    if (it == shard.entries.end()) return;
    if (expected && it->second.get() != expected) return;
    shard.entries.erase(it);
}

void ActorSystem::ProcessDirectory::clear() {
    for (auto& shard : shards_) {
        std::lock_guard lock(shard.mutex);
        shard.entries.clear();
    }
}

std::size_t ActorSystem::PidHasher::operator()(const types::Pid& pid) const noexcept {
    std::size_t seed = std::hash<std::uint64_t>{}(pid.node_id);
    seed = hash_combine(seed, std::hash<std::uint64_t>{}(pid.actor_id));
    seed = hash_combine(seed, std::hash<std::uint32_t>{}(pid.incarnation));
    return seed;
}

types::Pid ActorSystem::allocate_pid_unsafe() {
    types::Pid pid;
    pid.node_id = local_node_id_;
    pid.actor_id = next_actor_id_.fetch_add(1, std::memory_order_relaxed);
    pid.incarnation = 1;
    return pid;
}

std::shared_ptr<ActorSystem::ActorProcess> ActorSystem::lookup_process_unsafe(
    const types::Pid& pid) const {
    auto it = processes_.find(pid);
    if (it == processes_.end()) return nullptr;
    return it->second;
}

bool ActorSystem::enqueue_message_unsafe(
    const types::Pid& pid,
    Message message,
    std::vector<std::pair<std::shared_ptr<Mailbox>, Message>>& outbox) {
    auto process = lookup_process_unsafe(pid);
    if (!process) return false;
    std::lock_guard state(process->state_mutex);
    if (!process->alive.load(std::memory_order_acquire)) return false;
    return enqueue_message_locked(process, std::move(message), outbox);
}

bool ActorSystem::enqueue_message_locked(
    const std::shared_ptr<ActorProcess>& process,
    Message message,
    std::vector<std::pair<std::shared_ptr<Mailbox>, Message>>& outbox) {
    /// Counted now, under the state lock, so a limit holds even before the push.
    const bool payload = message.kind == Message::Kind::Payload;
    if (payload) process->mailbox->reserve_payload();
    if (scheduler_mode_ == SchedulerMode::Pool) {
        const bool pushed = process->mailbox->push(std::move(message));
        if (!pushed) {
            if (payload) process->mailbox->release_payload();
            return false;
        }
        mark_process_runnable_from_message_locked(process);
        return true;
    }

    mark_process_runnable_from_message_locked(process);
    outbox.emplace_back(process->mailbox, std::move(message));
    return true;
}

ActorSystem::Admission ActorSystem::admit_payload_locked(const ActorProcess& process) {
    if (process.mailbox_limit == 0) return Admission::Admit;
    if (process.mailbox->payload_count() < process.mailbox_limit) return Admission::Admit;
    return process.on_full == MailboxFullAction::Stop ? Admission::Stop : Admission::Refuse;
}

std::optional<ActorSystem::SendStatus> ActorSystem::try_send_local_fast(
    const types::Pid& pid,
    BinaryMessage& message) {
    if (published_scheduler_mode_.load(std::memory_order_acquire) != SchedulerMode::Pool) {
        return std::nullopt;
    }
    auto process = directory_.find(pid);
    if (!process) return SendStatus::NoSuchPid;

    std::lock_guard state(process->state_mutex);
    if (!process->alive.load(std::memory_order_acquire)) return SendStatus::DeadPid;
    switch (admit_payload_locked(*process)) {
        case Admission::Admit:
            break;
        case Admission::Refuse:
            return SendStatus::MailboxFull;
        case Admission::Stop:
            return std::nullopt;  // ending the actor needs mutex_
    }
    /// On the pool nothing goes to the outbox: the message is pushed here.
    std::vector<std::pair<std::shared_ptr<Mailbox>, Message>> unused_outbox;
    return enqueue_message_locked(process, Message::make_payload(std::move(message)), unused_outbox)
        ? SendStatus::Delivered
        : SendStatus::DeadPid;
}

ActorSystem::SendStatus ActorSystem::deliver_payload_unsafe(
    const types::Pid& pid,
    BinaryMessage message,
    std::vector<std::pair<std::shared_ptr<Mailbox>, Message>>& outbox,
    std::vector<RemoteSignal>& remote_signals,
    std::vector<RemoteMonitorSubscription>& remote_demonitors,
    std::vector<RetiredActor>& retired) {
    auto process = lookup_process_unsafe(pid);
    if (!process) return SendStatus::DeadPid;
    Admission admission = Admission::Admit;
    {
        /// Admitted and counted under one hold of the state lock, so senders on
        /// the fast path (which do not take mutex_) cannot overshoot the limit.
        std::lock_guard state(process->state_mutex);
        if (!process->alive.load(std::memory_order_acquire)) return SendStatus::DeadPid;
        admission = admit_payload_locked(*process);
        if (admission == Admission::Admit) {
            return enqueue_message_locked(process, Message::make_payload(std::move(message)), outbox)
                ? SendStatus::Delivered
                : SendStatus::DeadPid;
        }
    }
    switch (admission) {
        case Admission::Admit:
        case Admission::Refuse:
            return SendStatus::MailboxFull;
        case Admission::Stop: {
            ExitReason reason;
            reason.kind = ExitReason::Kind::MailboxFull;
            terminate_actor_chain_unsafe(
                pid,
                std::move(reason),
                outbox,
                remote_signals,
                remote_demonitors,
                retired);
            return SendStatus::MailboxFull;
        }
    }
    return SendStatus::DeadPid;
}

bool ActorSystem::set_mailbox_limit(
    const types::Pid& pid,
    std::size_t limit,
    MailboxFullAction on_full) {
    std::lock_guard lock(mutex_);
    auto process = lookup_process_unsafe(pid);
    if (!process) return false;
    /// Under the state lock: senders on the fast path read the limit under it.
    std::lock_guard state(process->state_mutex);
    if (!process->alive.load(std::memory_order_acquire)) return false;
    process->mailbox_limit = limit;
    process->on_full = on_full;
    return true;
}

void ActorSystem::erase_monitor_unsafe(MonitorRef ref) {
    auto monitor_it = monitor_refs_.find(ref);
    if (monitor_it == monitor_refs_.end()) return;

    const auto watcher = monitor_it->second.watcher;
    auto watcher_process = lookup_process_unsafe(watcher);
    if (watcher_process) {
        watcher_process->monitors.erase(ref);
    }
    drop_monitor_unsafe(ref);
}

void ActorSystem::add_monitor_unsafe(MonitorSubscription subscription) {
    const auto ref = subscription.ref;
    if (subscription.kind == MonitorSubscription::Kind::LocalProcess) {
        local_monitors_by_target_[subscription.target].insert(ref);
    }
    monitor_refs_[ref] = std::move(subscription);
}

void ActorSystem::drop_monitor_unsafe(MonitorRef ref) {
    auto monitor_it = monitor_refs_.find(ref);
    if (monitor_it == monitor_refs_.end()) return;
    if (monitor_it->second.kind == MonitorSubscription::Kind::LocalProcess) {
        auto watched = local_monitors_by_target_.find(monitor_it->second.target);
        if (watched != local_monitors_by_target_.end()) {
            watched->second.erase(ref);
            if (watched->second.empty()) local_monitors_by_target_.erase(watched);
        }
    }
    monitor_refs_.erase(monitor_it);
}

void ActorSystem::flush_monitor_messages_unsafe(
    const std::shared_ptr<Mailbox>& mailbox,
    MonitorRef ref,
    bool flush_down_message) {
    if (!flush_down_message || !mailbox) return;
    (void)mailbox->erase_if([ref](const Message& message) {
        if (message.monitor_ref != ref) return false;
        return message.kind == Message::Kind::DownSignal
            || message.kind == Message::Kind::NodeUp
            || message.kind == Message::Kind::NodeDown;
    });
}

void ActorSystem::handle_remote_monitor_request(
    const types::Pid& watcher,
    const types::Pid& target,
    MonitorRef ref) {
    bool target_alive = false;
    {
        std::lock_guard lock(mutex_);
        if (target.node_id != local_node_id_) return;
        auto process = lookup_process_unsafe(target);
        target_alive = process && process->alive.load(std::memory_order_acquire);
        if (target_alive) {
            auto& subscribers = remote_watchers_by_target_[target];
            const auto existing = std::find_if(
                subscribers.begin(),
                subscribers.end(),
                [watcher, ref](const RemoteMonitorSubscription& subscription) {
                    return subscription.watcher == watcher && subscription.ref == ref;
                });
            if (existing == subscribers.end()) {
                subscribers.push_back(RemoteMonitorSubscription{
                    .ref = ref,
                    .watcher = watcher,
                    .target = target});
            }
        }
    }

    if (target_alive || !node_transport_) return;

    NodeTransport::RemoteDownSignal signal;
    signal.watcher = watcher;
    signal.target = target;
    signal.monitor_ref = ref;
    signal.reason_kind = NodeTransport::RemoteDownReasonKind::NoProc;
    (void)node_transport_->send_remote_down(std::move(signal));
}

void ActorSystem::handle_remote_demonitor_request(
    const types::Pid& watcher,
    const types::Pid& target,
    MonitorRef ref) {
    std::lock_guard lock(mutex_);
    auto by_target = remote_watchers_by_target_.find(target);
    if (by_target == remote_watchers_by_target_.end()) return;

    auto& subscribers = by_target->second;
    subscribers.erase(
        std::remove_if(
            subscribers.begin(),
            subscribers.end(),
            [watcher, ref](const RemoteMonitorSubscription& subscription) {
                return subscription.watcher == watcher && subscription.ref == ref;
            }),
        subscribers.end());

    if (subscribers.empty()) {
        remote_watchers_by_target_.erase(by_target);
    }
}

void ActorSystem::handle_remote_down_signal(const NodeTransport::RemoteDownSignal& signal) {
    std::vector<std::pair<std::shared_ptr<Mailbox>, Message>> outbox;
    {
        std::lock_guard lock(mutex_);
        auto monitor_it = monitor_refs_.find(signal.monitor_ref);
        if (monitor_it == monitor_refs_.end()) return;

        const auto subscription = monitor_it->second;
        if (subscription.kind != MonitorSubscription::Kind::RemoteProcess) return;
        if (subscription.watcher != signal.watcher) return;
        if (subscription.target != signal.target) return;

        erase_monitor_unsafe(signal.monitor_ref);
        const auto reason = decode_remote_reason(signal.reason_kind, signal.reason_payload);
        (void)enqueue_message_unsafe(
            subscription.watcher,
            Message::make_down(signal.monitor_ref, signal.target, reason),
            outbox);
    }
    apply_outbox_messages(outbox);
}

void ActorSystem::handle_remote_link(const types::Pid& from, const types::Pid& to) {
    bool alive = false;
    {
        std::lock_guard lock(mutex_);
        auto process = lookup_process_unsafe(to);
        alive = process && process->alive.load(std::memory_order_acquire);
        if (alive && process->links.insert(from).second) trace(TraceEventKind::Link, to, from);
    }
    if (alive || !node_transport_) return;

    // Linking to an actor that has gone: the link breaks at once with noproc.
    NodeTransport::RemoteExitSignal signal;
    signal.from = to;
    signal.to = from;
    signal.reason_kind = NodeTransport::RemoteDownReasonKind::NoProc;
    (void)node_transport_->send_remote_exit(std::move(signal));
}

void ActorSystem::handle_remote_unlink(const types::Pid& from, const types::Pid& to) {
    std::lock_guard lock(mutex_);
    auto process = lookup_process_unsafe(to);
    if (process && process->links.erase(from) > 0) trace(TraceEventKind::Unlink, to, from);
}

void ActorSystem::handle_remote_exit(const types::Pid& from, const types::Pid& to, ExitReason reason) {
    std::vector<std::pair<std::shared_ptr<Mailbox>, Message>> outbox;
    std::vector<RemoteSignal> remote_signals;
    std::vector<RemoteMonitorSubscription> remote_demonitors;
    std::vector<RetiredActor> retired;
    {
        std::lock_guard lock(mutex_);
        auto process = lookup_process_unsafe(to);
        if (!process || !process->alive.load(std::memory_order_acquire)) return;
        // Not linked (any more): an unlink crossed this signal on the wire.
        if (process->links.erase(from) == 0) return;
        // As along a local link.
        if (is_normal_exit(reason)) return;
        if (process->trap_exit) {
            (void)enqueue_message_unsafe(to, Message::make_exit(from, std::move(reason)), outbox);
        } else {
            terminate_actor_chain_unsafe(to, std::move(reason), outbox, remote_signals, remote_demonitors, retired);
        }
    }
    apply_outbox_messages(outbox);
    apply_remote_demonitors(remote_demonitors);
    apply_remote_signals(remote_signals);
    free_retired_actors(retired);
}

void ActorSystem::handle_node_up(const NodeTransport::ConnectedNode& node) {
    std::vector<std::pair<std::shared_ptr<Mailbox>, Message>> outbox;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [ref, subscription] : monitor_refs_) {
            if (subscription.kind != MonitorSubscription::Kind::Node) continue;
            if (subscription.node_name != node.node_name) continue;
            (void)enqueue_message_unsafe(
                subscription.watcher,
                Message::make_node_up(ref, node.node_name, node.node_id),
                outbox);
        }
    }
    apply_outbox_messages(outbox);
}

void ActorSystem::handle_node_down(
    const NodeTransport::ConnectedNode& node,
    NodeTransport::NodeDownReason reason) {
    std::vector<std::pair<std::shared_ptr<Mailbox>, Message>> outbox;
    /// (local actor, actor on the lost node) for every link between them.
    std::vector<std::pair<types::Pid, types::Pid>> broken_links;
    std::vector<MonitorRef> remote_process_refs;
    {
        std::lock_guard lock(mutex_);

        for (const auto& [_, process] : processes_) {
            if (!process->alive.load(std::memory_order_acquire)) continue;
            for (const auto& linked : process->links) {
                if (linked.node_id == node.node_id) broken_links.emplace_back(process->pid, linked);
            }
        }

        for (auto it = remote_watchers_by_target_.begin(); it != remote_watchers_by_target_.end();) {
            auto& subscribers = it->second;
            subscribers.erase(
                std::remove_if(
                    subscribers.begin(),
                    subscribers.end(),
                    [&node](const RemoteMonitorSubscription& subscription) {
                        return subscription.watcher.node_id == node.node_id;
                    }),
                subscribers.end());
            if (subscribers.empty()) {
                it = remote_watchers_by_target_.erase(it);
            } else {
                ++it;
            }
        }

        for (const auto& [ref, subscription] : monitor_refs_) {
            if (subscription.kind == MonitorSubscription::Kind::Node
                && subscription.node_name == node.node_name) {
                (void)enqueue_message_unsafe(
                    subscription.watcher,
                    Message::make_node_down(ref, node.node_name, map_node_down_reason(reason)),
                    outbox);
            }

            if (subscription.kind == MonitorSubscription::Kind::RemoteProcess
                && subscription.target.node_id == node.node_id) {
                remote_process_refs.push_back(ref);
            }
        }

        for (const auto ref : remote_process_refs) {
            auto monitor_it = monitor_refs_.find(ref);
            if (monitor_it == monitor_refs_.end()) continue;
            const auto subscription = monitor_it->second;
            erase_monitor_unsafe(ref);
            ExitReason down_reason;
            down_reason.kind = ExitReason::Kind::NoConnection;
            (void)enqueue_message_unsafe(
                subscription.watcher,
                Message::make_down(ref, subscription.target, down_reason),
                outbox);
        }
    }
    apply_outbox_messages(outbox);
    // Links to the lost node break as if its actors had exited with noconnection.
    for (const auto& [local, lost] : broken_links) {
        ExitReason link_reason;
        link_reason.kind = ExitReason::Kind::NoConnection;
        handle_remote_exit(lost, local, std::move(link_reason));
    }
}

void ActorSystem::apply_remote_signals(
    std::vector<RemoteSignal>& remote_signals) {
    if (!node_transport_) return;
    for (auto& signal : remote_signals) {
        if (auto* down = std::get_if<NodeTransport::RemoteDownSignal>(&signal)) {
            (void)node_transport_->send_remote_down(std::move(*down));
        } else {
            (void)node_transport_->send_remote_exit(std::get<NodeTransport::RemoteExitSignal>(std::move(signal)));
        }
    }
    remote_signals.clear();
}

void ActorSystem::apply_remote_demonitors(
    std::vector<RemoteMonitorSubscription>& remote_demonitors) {
    if (!node_transport_) return;
    for (const auto& subscription : remote_demonitors) {
        (void)node_transport_->send_remote_demonitor(
            subscription.watcher,
            subscription.target,
            subscription.ref);
    }
    remote_demonitors.clear();
}

void ActorSystem::terminate_actor_chain_unsafe(
    const types::Pid& initial_pid,
    ExitReason reason,
    std::vector<std::pair<std::shared_ptr<Mailbox>, Message>>& outbox,
    std::vector<RemoteSignal>& remote_signals,
    std::vector<RemoteMonitorSubscription>& remote_demonitors,
    std::vector<RetiredActor>& retired) {
    std::deque<std::pair<types::Pid, ExitReason>> pending;
    pending.emplace_back(initial_pid, std::move(reason));

    while (!pending.empty()) {
        auto [pid, current_reason] = std::move(pending.front());
        pending.pop_front();

        auto process = lookup_process_unsafe(pid);
        if (!process) continue;

        /**
         * A pool actor between slices will not run again, so its runtime and
         * its record can go now. One inside a slice (killed while running, or
         * killing itself) is still using them: dispatch_pool_runnable retires
         * it when the slice returns. An actor with its own thread is retired
         * there. `process` keeps the record alive for the rest of this pass.
         * Whether it is in a slice is read under its state lock, the lock
         * under which the slice starts and ends.
         */
        bool retire_now = false;
        {
            std::lock_guard state(process->state_mutex);
            if (!process->alive.load(std::memory_order_acquire)) continue;
            process->alive.store(false, std::memory_order_release);
            trace(TraceEventKind::Exit, pid, {}, 0, 0, nullptr, &current_reason);
            process->run_state.store(RunState::Exited, std::memory_order_relaxed);
            retire_now = process->managed_by_scheduler
                && !process->in_dispatch.load(std::memory_order_acquire);
        }
        process->mailbox->close();

        if (retire_now) {
            retire_actor_unsafe(*process, retired);
            forget_actor_unsafe(process);
        }

        if (!process->registered_name.empty()) {
            registry_by_name_.erase(process->registered_name);
            process->registered_name.clear();
        }
        registry_by_pid_.erase(pid);

        std::vector<types::Pid> linked_pids;
        linked_pids.reserve(process->links.size());
        for (const auto& linked : process->links) {
            linked_pids.push_back(linked);
        }
        process->links.clear();

        for (const auto& linked_pid : linked_pids) {
            if (linked_pid.node_id != local_node_id_) {
                // Every exit, normal ones too: the other side drops the link.
                NodeTransport::RemoteExitSignal signal;
                signal.from = pid;
                signal.to = linked_pid;
                signal.reason_kind = encode_remote_down_reason(current_reason);
                signal.reason_payload = remote_reason_payload(current_reason);
                remote_signals.push_back(std::move(signal));
                continue;
            }
            auto linked_process = lookup_process_unsafe(linked_pid);
            if (!linked_process) continue;
            linked_process->links.erase(pid);
        }

        std::vector<MonitorRef> owned_refs;
        owned_refs.reserve(process->monitors.size());
        for (const auto ref : process->monitors) {
            owned_refs.push_back(ref);
        }
        process->monitors.clear();
        for (const auto ref : owned_refs) {
            auto monitor_it = monitor_refs_.find(ref);
            if (monitor_it != monitor_refs_.end()) {
                if (monitor_it->second.kind == MonitorSubscription::Kind::RemoteProcess) {
                    remote_demonitors.push_back(RemoteMonitorSubscription{
                        .ref = ref,
                        .watcher = monitor_it->second.watcher,
                        .target = monitor_it->second.target});
                }
            }
            drop_monitor_unsafe(ref);
        }

        /// Its watchers, found through the index, in the order they began watching.
        std::vector<MonitorSubscription> down_watchers;
        std::vector<MonitorRef> down_refs;
        if (auto watched = local_monitors_by_target_.find(pid);
            watched != local_monitors_by_target_.end()) {
            down_refs.assign(watched->second.begin(), watched->second.end());
            std::sort(down_refs.begin(), down_refs.end());
            for (const auto ref : down_refs) {
                auto monitor_it = monitor_refs_.find(ref);
                if (monitor_it != monitor_refs_.end()) down_watchers.push_back(monitor_it->second);
            }
        }

        for (const auto ref : down_refs) {
            erase_monitor_unsafe(ref);
        }

        const auto down_reason = normalize_down_reason(current_reason);
        for (const auto& watcher : down_watchers) {
            (void)enqueue_message_unsafe(
                watcher.watcher,
                Message::make_down(watcher.ref, pid, down_reason),
                outbox);
        }

        auto remote_it = remote_watchers_by_target_.find(pid);
        if (remote_it != remote_watchers_by_target_.end()) {
            for (const auto& watcher : remote_it->second) {
                NodeTransport::RemoteDownSignal signal;
                signal.watcher = watcher.watcher;
                signal.target = pid;
                signal.monitor_ref = watcher.ref;
                signal.reason_kind = encode_remote_down_reason(down_reason);
                signal.reason_payload = remote_reason_payload(down_reason);
                remote_signals.push_back(std::move(signal));
            }
            remote_watchers_by_target_.erase(remote_it);
        }

        if (is_normal_exit(current_reason)) continue;

        for (const auto& linked_pid : linked_pids) {
            auto linked_process = lookup_process_unsafe(linked_pid);
            if (!linked_process) continue;
            if (!linked_process->alive.load(std::memory_order_acquire)) continue;

            if (linked_process->trap_exit) {
                (void)enqueue_message_unsafe(
                    linked_pid,
                    Message::make_exit(pid, current_reason),
                    outbox);
            } else {
                pending.emplace_back(linked_pid, current_reason);
            }
        }
    }
}

void ActorSystem::retire_actor_unsafe(
    ActorProcess& process,
    std::vector<RetiredActor>& retired) {
    if (!process.entry) return;
    retired.push_back(RetiredActor{
        .entry = std::exchange(process.entry, nullptr),
        .mailbox = process.mailbox});
}

void ActorSystem::fail_current_actor(std::string message, std::string location) {
    const auto pid = current_pid();
    if (!pid.has_value()) return;
    {
        std::lock_guard lock(mutex_);
        if (auto process = lookup_process_unsafe(*pid)) {
            process->error_message = std::move(message);
            process->error_location = std::move(location);
        }
    }
    set_current_thread_last_yield_reason(YieldReason::Error);
}

ActorSystem::ExitReason ActorSystem::error_reason_for(
    const types::Pid& pid,
    std::string fallback_message) {
    ExitReason reason;
    reason.kind = ExitReason::Kind::Error;
    std::lock_guard lock(mutex_);
    if (auto process = lookup_process_unsafe(pid); process && !process->error_message.empty()) {
        reason.message = process->error_message;
        reason.location = process->error_location;
    } else {
        reason.message = std::move(fallback_message);
    }
    return reason;
}

void ActorSystem::set_crash_reporter(CrashReporter reporter) {
    std::lock_guard lock(crash_reporter_mutex_);
    crash_reporter_ = std::move(reporter);
}

bool ActorSystem::crash_reports_to(const types::Pid& watcher, bool enabled) {
    if (enabled && (watcher.node_id != local_node_id_ || !pid_exists(watcher))) return false;
    std::lock_guard lock(crash_reporter_mutex_);
    auto found = std::find(crash_watchers_.begin(), crash_watchers_.end(), watcher);
    if (enabled) {
        if (found == crash_watchers_.end()) crash_watchers_.push_back(watcher);
    } else if (found != crash_watchers_.end()) {
        crash_watchers_.erase(found);
    }
    return true;
}

void ActorSystem::report_crash(const types::Pid& pid, const ExitReason& reason) {
    if (reason.kind != ExitReason::Kind::Error) return;
    if (!pid_exists(pid)) return;
    trace(TraceEventKind::Crash, pid, {}, 0, 0, nullptr, &reason);
    CrashReport report{.pid = pid, .message = reason.message, .location = reason.location};
    CrashReporter reporter;
    std::vector<types::Pid> watchers;
    {
        std::lock_guard lock(crash_reporter_mutex_);
        reporter = crash_reporter_;
        watchers = crash_watchers_;
    }
    if (!watchers.empty()) {
        /// As a message, like DOWN: it always gets in, whatever the mailbox limit.
        std::vector<std::pair<std::shared_ptr<Mailbox>, Message>> outbox;
        std::vector<types::Pid> gone;
        {
            std::lock_guard lock(mutex_);
            for (const auto& watcher : watchers) {
                if (!enqueue_message_unsafe(watcher, Message::make_crash_report(pid, reason), outbox)) {
                    gone.push_back(watcher);
                }
            }
        }
        apply_outbox_messages(outbox);
        if (!gone.empty()) {
            std::lock_guard lock(crash_reporter_mutex_);
            std::erase_if(crash_watchers_, [&gone](const types::Pid& watcher) {
                return std::find(gone.begin(), gone.end(), watcher) != gone.end();
            });
        }
    }
    if (reporter) {
        reporter(report);
        return;
    }
    std::ostringstream line;
    line << "actor #<pid " << pid.node_id << "." << pid.actor_id << "." << pid.incarnation
         << "> failed: " << report.message;
    if (!report.location.empty()) line << " at " << report.location;
    line << "\n";
    std::cerr << line.str() << std::flush;
}

void ActorSystem::forget_actor_unsafe(const std::shared_ptr<ActorProcess>& process) {
    auto it = processes_.find(process->pid);
    if (it != processes_.end() && it->second == process) processes_.erase(it);
    directory_.erase(process->pid, process.get());
    if (process->worker.joinable()) {
        finished_threads_.push_back(std::move(process->worker));
    } else {
        process->thread_finished = true;
    }
}

void ActorSystem::join_finished_threads() {
    std::vector<std::thread> threads;
    {
        std::lock_guard lock(mutex_);
        threads.swap(finished_threads_);
    }
    const auto current_thread = std::this_thread::get_id();
    for (auto& thread : threads) {
        if (thread.get_id() == current_thread) {
            thread.detach();
        } else {
            thread.join();
        }
    }
}

void ActorSystem::free_retired_actors(std::vector<RetiredActor>& retired) {
    for (auto& actor : retired) {
        actor.entry = nullptr;
        (void)actor.mailbox->erase_if([](const Mailbox::Message&) { return true; });
    }
    retired.clear();
}

bool ActorSystem::is_normal_exit(const ExitReason& reason) {
    return reason.kind == ExitReason::Kind::Normal;
}

ActorSystem::ExitReason ActorSystem::normalize_down_reason(const ExitReason& reason) {
    if (reason.kind != ExitReason::Kind::Custom) return reason;
    return reason;
}

NodeTransport::RemoteDownReasonKind ActorSystem::encode_remote_down_reason(
    const ExitReason& reason) {
    switch (reason.kind) {
        case ExitReason::Kind::Normal:
            return NodeTransport::RemoteDownReasonKind::Normal;
        case ExitReason::Kind::Shutdown:
            return NodeTransport::RemoteDownReasonKind::Shutdown;
        case ExitReason::Kind::Killed:
            return NodeTransport::RemoteDownReasonKind::Killed;
        case ExitReason::Kind::Error:
            return NodeTransport::RemoteDownReasonKind::Error;
        case ExitReason::Kind::NoConnection:
            return NodeTransport::RemoteDownReasonKind::NoConnection;
        case ExitReason::Kind::BadCookie:
            return NodeTransport::RemoteDownReasonKind::BadCookie;
        case ExitReason::Kind::Custom:
            return NodeTransport::RemoteDownReasonKind::Custom;
        case ExitReason::Kind::NoProc:
            return NodeTransport::RemoteDownReasonKind::NoProc;
        case ExitReason::Kind::MailboxFull:
            return NodeTransport::RemoteDownReasonKind::MailboxFull;
    }
    return NodeTransport::RemoteDownReasonKind::Error;
}

ActorSystem::BinaryMessage ActorSystem::remote_reason_payload(const ExitReason& reason) {
    if (reason.kind == ExitReason::Kind::Custom) return reason.payload;
    if (reason.kind != ExitReason::Kind::Error || (reason.message.empty() && reason.location.empty())) return {};
    /// message NUL location: a peer before 0.4.8 ignores it and sees plain error.
    BinaryMessage out(reason.message.begin(), reason.message.end());
    out.push_back(0u);
    out.insert(out.end(), reason.location.begin(), reason.location.end());
    return out;
}

ActorSystem::ExitReason ActorSystem::decode_remote_reason(
    NodeTransport::RemoteDownReasonKind kind,
    const BinaryMessage& payload) {
    ExitReason reason;
    switch (kind) {
        case NodeTransport::RemoteDownReasonKind::Normal:
            reason.kind = ExitReason::Kind::Normal;
            break;
        case NodeTransport::RemoteDownReasonKind::Shutdown:
            reason.kind = ExitReason::Kind::Shutdown;
            break;
        case NodeTransport::RemoteDownReasonKind::Killed:
            reason.kind = ExitReason::Kind::Killed;
            break;
        case NodeTransport::RemoteDownReasonKind::Error: {
            reason.kind = ExitReason::Kind::Error;
            const auto& in = payload;
            const auto nul = std::find(in.begin(), in.end(), std::uint8_t{0});
            reason.message.assign(in.begin(), nul);
            if (nul != in.end()) reason.location.assign(nul + 1, in.end());
            break;
        }
        case NodeTransport::RemoteDownReasonKind::NoConnection:
            reason.kind = ExitReason::Kind::NoConnection;
            break;
        case NodeTransport::RemoteDownReasonKind::BadCookie:
            reason.kind = ExitReason::Kind::BadCookie;
            break;
        case NodeTransport::RemoteDownReasonKind::Custom:
            reason.kind = ExitReason::Kind::Custom;
            reason.payload = payload;
            break;
        case NodeTransport::RemoteDownReasonKind::NoProc:
            reason.kind = ExitReason::Kind::NoProc;
            break;
        case NodeTransport::RemoteDownReasonKind::MailboxFull:
            reason.kind = ExitReason::Kind::MailboxFull;
            break;
    }
    return reason;
}

ActorSystem::ExitReason ActorSystem::map_node_down_reason(
    NodeTransport::NodeDownReason reason_kind) {
    ExitReason reason;
    switch (reason_kind) {
        case NodeTransport::NodeDownReason::Disconnected:
            reason.kind = ExitReason::Kind::NoConnection;
            break;
        case NodeTransport::NodeDownReason::BadCookie:
            reason.kind = ExitReason::Kind::BadCookie;
            break;
        case NodeTransport::NodeDownReason::Incompatible:
            reason.kind = ExitReason::Kind::Error;
            break;
        case NodeTransport::NodeDownReason::Timeout:
            reason.kind = ExitReason::Kind::NoConnection;
            break;
    }
    return reason;
}

/**
 * Node ids are carried in every PID, so they must differ between processes,
 * not just within one: a PID from another node with our id would be taken as
 * local. The id is random (entropy source, clock and a per-process counter
 * mixed through splitmix64), kept to 46 bits so Eta code sees it as an
 * ordinary non-negative fixnum; two of 100 nodes collide with probability
 * about 1e-10, and the handshake refuses a peer whose id equals ours.
 */
std::uint64_t ActorSystem::allocate_local_node_id() {
    auto mix = [](std::uint64_t x) {
        x += 0x9e3779b97f4a7c15ULL;
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
        return x ^ (x >> 31);
    };
    std::random_device rd;
    const std::uint64_t entropy =
        (static_cast<std::uint64_t>(rd()) << 32) ^ static_cast<std::uint64_t>(rd());
    const auto clock = static_cast<std::uint64_t>(
        std::chrono::high_resolution_clock::now().time_since_epoch().count());
    const auto counter = g_next_node_id.fetch_add(1, std::memory_order_relaxed);
    constexpr std::uint64_t kNodeIdMask = (std::uint64_t{1} << 46) - 1;
    std::uint64_t node_id = mix(entropy ^ mix(clock ^ mix(counter))) & kNodeIdMask;
    if (node_id == 0) node_id = (mix(counter + 1) & kNodeIdMask) | 1u;
    return node_id;
}

} // namespace eta::runtime::actor
