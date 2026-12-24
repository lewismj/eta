#include "eta/runtime/actor/scheduler.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace eta::runtime::actor {

namespace {

/// The scheduler and worker slot the calling thread serves, if it is a worker.
thread_local const Scheduler* t_worker_scheduler = nullptr;
thread_local std::size_t t_worker_index = 0;

/// Steady-clock time in nanoseconds; never zero, which marks an idle slot.
[[nodiscard]] std::int64_t now_ns() noexcept {
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    return ns > 0 ? static_cast<std::int64_t>(ns) : 1;
}

} // namespace

Scheduler::Scheduler(std::size_t worker_count, DispatchFn dispatch)
    : Scheduler(worker_count, std::move(dispatch), Options{}) {}

Scheduler::Scheduler(std::size_t worker_count, DispatchFn dispatch, Options options)
    : run_queues_(worker_count == 0 ? 1u : worker_count),
      slots_(worker_count == 0 ? 1u : worker_count),
      dispatch_(std::move(dispatch)),
      options_(options) {}

Scheduler::~Scheduler() {
    shutdown();
}

void Scheduler::start() {
    if (running_.exchange(true, std::memory_order_acq_rel)) return;

    stopping_.store(false, std::memory_order_release);
    for (std::size_t worker_index = 0; worker_index < slots_.size(); ++worker_index) {
        std::lock_guard slot_lock(slots_[worker_index].mutex);
        spawn_worker_unsafe(worker_index, slots_[worker_index].owner);
    }

    if (options_.stall_threshold.count() > 0) {
        monitor_ = std::thread([this] { monitor_loop(); });
    }
}

void Scheduler::shutdown() {
    stopping_.store(true, std::memory_order_release);
    {
        std::lock_guard lock(monitor_mutex_);
    }
    monitor_cv_.notify_all();
    wait_cv_.notify_all();

    if (monitor_.joinable()) {
        if (monitor_.get_id() == std::this_thread::get_id()) {
            monitor_.detach();
        } else {
            monitor_.join();
        }
    }

    /// The monitor has stopped, so no thread is added after this swap.
    std::vector<WorkerThread> threads;
    {
        std::lock_guard lock(threads_mutex_);
        threads.swap(threads_);
    }
    for (auto& worker : threads) {
        if (!worker.thread.joinable()) continue;
        if (worker.thread.get_id() == std::this_thread::get_id()) {
            worker.thread.detach();
            continue;
        }
        worker.thread.join();
    }

    running_.store(false, std::memory_order_release);
}

bool Scheduler::enqueue(Runnable pid) {
    if (stopping_.load(std::memory_order_acquire)) return false;
    {
        std::lock_guard lock(global_queue_.mutex);
        global_queue_.entries.push_back(std::move(pid));
    }
    runnable_queue_depth_.fetch_add(1, std::memory_order_relaxed);
    enqueued_.fetch_add(1, std::memory_order_relaxed);
    wait_cv_.notify_one();
    return true;
}

bool Scheduler::enqueue_for_worker(std::size_t worker_index, Runnable pid) {
    if (stopping_.load(std::memory_order_acquire)) return false;
    if (worker_index >= run_queues_.size()) {
        return enqueue(std::move(pid));
    }

    {
        std::lock_guard lock(run_queues_[worker_index].mutex);
        run_queues_[worker_index].entries.push_back(std::move(pid));
    }
    runnable_queue_depth_.fetch_add(1, std::memory_order_relaxed);
    enqueued_.fetch_add(1, std::memory_order_relaxed);
    wait_cv_.notify_one();
    return true;
}

bool Scheduler::enqueue_from_current_thread(Runnable pid) {
    if (t_worker_scheduler == this) return enqueue_for_worker(t_worker_index, std::move(pid));
    return enqueue(std::move(pid));
}

std::optional<Scheduler::Runnable> Scheduler::try_dequeue_for_worker(std::size_t worker_index) {
    if (worker_index >= run_queues_.size()) return std::nullopt;
    return try_dequeue_internal(worker_index, true);
}

std::optional<Scheduler::Runnable> Scheduler::try_dequeue_global() {
    Runnable next;
    {
        std::lock_guard lock(global_queue_.mutex);
        if (global_queue_.entries.empty()) return std::nullopt;
        next = std::move(global_queue_.entries.front());
        global_queue_.entries.pop_front();
    }
    runnable_queue_depth_.fetch_sub(1, std::memory_order_relaxed);
    dequeued_.fetch_add(1, std::memory_order_relaxed);
    return next;
}

std::size_t Scheduler::worker_count() const noexcept {
    return run_queues_.size();
}

const Scheduler::Options& Scheduler::options() const noexcept {
    return options_;
}

Scheduler::StatsSnapshot Scheduler::stats_snapshot() const {
    StatsSnapshot snapshot;
    snapshot.runnable_queue_depth = runnable_queue_depth_.load(std::memory_order_relaxed);
    snapshot.scheduler_wakeups = scheduler_wakeups_.load(std::memory_order_relaxed);
    snapshot.enqueued = enqueued_.load(std::memory_order_relaxed);
    snapshot.dequeued = dequeued_.load(std::memory_order_relaxed);
    snapshot.steals = steals_.load(std::memory_order_relaxed);
    snapshot.stall_handoffs = stall_handoffs_.load(std::memory_order_relaxed);
    snapshot.stalled_threads = stalled_threads_.load(std::memory_order_relaxed);
    snapshot.global_queue_lock = global_queue_.mutex.stats();
    for (const auto& queue : run_queues_) {
        const auto lock_stats = queue.mutex.stats();
        snapshot.worker_queue_locks.acquisitions += lock_stats.acquisitions;
        snapshot.worker_queue_locks.contended += lock_stats.contended;
        snapshot.worker_queue_locks.wait_ns += lock_stats.wait_ns;
    }
    {
        std::lock_guard lock(global_queue_.mutex);
        snapshot.global_queue_depth =
            static_cast<std::uint64_t>(global_queue_.entries.size());
    }
    return snapshot;
}

std::optional<Scheduler::Runnable> Scheduler::try_dequeue_internal(
    std::size_t worker_index,
    bool allow_steal) {
    if (worker_index >= run_queues_.size()) return std::nullopt;

    {
        std::lock_guard lock(run_queues_[worker_index].mutex);
        if (!run_queues_[worker_index].entries.empty()) {
            auto next = std::move(run_queues_[worker_index].entries.front());
            run_queues_[worker_index].entries.pop_front();
            runnable_queue_depth_.fetch_sub(1, std::memory_order_relaxed);
            dequeued_.fetch_add(1, std::memory_order_relaxed);
            return next;
        }
    }

    {
        std::lock_guard lock(global_queue_.mutex);
        if (!global_queue_.entries.empty()) {
            auto next = std::move(global_queue_.entries.front());
            global_queue_.entries.pop_front();
            runnable_queue_depth_.fetch_sub(1, std::memory_order_relaxed);
            dequeued_.fetch_add(1, std::memory_order_relaxed);
            return next;
        }
    }

    if (!allow_steal) return std::nullopt;

    for (std::size_t offset = 1; offset < run_queues_.size(); ++offset) {
        const auto victim_index = (worker_index + offset) % run_queues_.size();
        std::lock_guard lock(run_queues_[victim_index].mutex);
        if (run_queues_[victim_index].entries.empty()) continue;

        auto stolen = std::move(run_queues_[victim_index].entries.back());
        run_queues_[victim_index].entries.pop_back();
        runnable_queue_depth_.fetch_sub(1, std::memory_order_relaxed);
        dequeued_.fetch_add(1, std::memory_order_relaxed);
        steals_.fetch_add(1, std::memory_order_relaxed);
        return stolen;
    }

    return std::nullopt;
}

/// Caller holds slots_[worker_index].mutex. Throws if the thread cannot start.
void Scheduler::spawn_worker_unsafe(std::size_t worker_index, std::uint64_t owner) {
    auto finished = std::make_shared<std::atomic<bool>>(false);
    std::thread thread([this, worker_index, owner, finished] {
        worker_loop(worker_index, owner, finished);
    });
    std::lock_guard lock(threads_mutex_);
    threads_.push_back(WorkerThread{std::move(thread), std::move(finished)});
}

void Scheduler::worker_loop(std::size_t worker_index,
                            std::uint64_t owner,
                            std::shared_ptr<std::atomic<bool>> finished) {
    auto& slot = slots_[worker_index];
    t_worker_scheduler = this;
    t_worker_index = worker_index;
    /**
     * A worker serves its own queue first, and a message wakes its receiver
     * onto the sender's worker, so a busy worker might never empty its queue.
     * Every 61st pick looks at the global queue first, so actors queued there
     * (new ones, ones woken by a timer or from outside the pool) still run.
     */
    std::uint32_t picks = 0;
    for (;;) {
        std::optional<Runnable> runnable;
        if (++picks % 61u == 0u) runnable = try_dequeue_global();
        if (!runnable.has_value()) runnable = try_dequeue_internal(worker_index, true);
        if (runnable.has_value()) {
            {
                /// Only the slot's owner gets here: a replaced thread exits below.
                std::lock_guard lock(slot.mutex);
                slot.busy_since_ns = now_ns();
            }
            if (dispatch_) {
                dispatch_(*runnable, worker_index);
            }
            bool replaced = false;
            {
                std::lock_guard lock(slot.mutex);
                replaced = slot.owner != owner;
                if (!replaced) slot.busy_since_ns = 0;
            }
            if (replaced) {
                /// The slot went to a new thread while this one was in a long call.
                stalled_threads_.fetch_sub(1, std::memory_order_acq_rel);
                break;
            }
            continue;
        }

        if (stopping_.load(std::memory_order_acquire)) break;

        std::unique_lock wait_lock(wait_mutex_);
        wait_cv_.wait_for(wait_lock, std::chrono::milliseconds(10), [this] {
            return stopping_.load(std::memory_order_acquire)
                || runnable_queue_depth_.load(std::memory_order_relaxed) > 0;
        });
        scheduler_wakeups_.fetch_add(1, std::memory_order_relaxed);
    }
    t_worker_scheduler = nullptr;
    finished->store(true, std::memory_order_release);
}

void Scheduler::monitor_loop() {
    const auto tick = std::max<std::chrono::milliseconds>(
        std::chrono::milliseconds(1), options_.stall_threshold / 2);
    std::unique_lock lock(monitor_mutex_);
    for (;;) {
        monitor_cv_.wait_for(lock, tick, [this] {
            return stopping_.load(std::memory_order_acquire);
        });
        if (stopping_.load(std::memory_order_acquire)) break;
        lock.unlock();
        join_finished_threads();
        hand_off_stalled_slots();
        lock.lock();
    }
}

void Scheduler::hand_off_stalled_slots() {
    /// One new thread per queued actor at most: more would only sit idle.
    auto waiting = runnable_queue_depth_.load(std::memory_order_relaxed);
    if (waiting == 0) return;

    const auto now = now_ns();
    const auto threshold_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        options_.stall_threshold).count();

    for (auto& slot : slots_) {
        if (waiting == 0) return;
        if (stopping_.load(std::memory_order_acquire)) return;
        if (stalled_threads_.load(std::memory_order_acquire) >= options_.max_stalled_threads) {
            return;
        }

        std::lock_guard lock(slot.mutex);
        if (slot.busy_since_ns == 0) continue;
        if (now - slot.busy_since_ns < threshold_ns) continue;

        const auto worker_index = static_cast<std::size_t>(&slot - slots_.data());
        const auto new_owner = slot.owner + 1;
        try {
            spawn_worker_unsafe(worker_index, new_owner);
        } catch (...) {
            /// No thread to spare: leave the slot with its stalled thread.
            return;
        }
        /// The new thread blocks on this lock before its first dispatch.
        slot.owner = new_owner;
        slot.busy_since_ns = 0;
        stalled_threads_.fetch_add(1, std::memory_order_acq_rel);
        stall_handoffs_.fetch_add(1, std::memory_order_relaxed);
        --waiting;
    }
}

void Scheduler::join_finished_threads() {
    std::vector<std::thread> done;
    {
        std::lock_guard lock(threads_mutex_);
        auto it = std::partition(threads_.begin(), threads_.end(), [](const WorkerThread& worker) {
            return !worker.finished->load(std::memory_order_acquire);
        });
        for (auto finished = it; finished != threads_.end(); ++finished) {
            done.push_back(std::move(finished->thread));
        }
        threads_.erase(it, threads_.end());
    }
    for (auto& thread : done) {
        if (thread.joinable()) thread.join();
    }
}

} // namespace eta::runtime::actor
