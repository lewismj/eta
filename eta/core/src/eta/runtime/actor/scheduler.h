#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "eta/runtime/actor/timed_mutex.h"
#include "eta/runtime/types/pid.h"

namespace eta::runtime::actor {

/**
 * @brief Actor scheduler with per-worker queues, work stealing and stall
 * handoff.
 *
 * Each of the `worker_count` slots owns one run queue and is served by one
 * thread at a time. Everything an actor calls, native code included, runs
 * inline on that thread: a call never moves to another thread, so a native
 * library sees one thread for the whole call and the actor's heap is only
 * touched by the thread running it.
 *
 * A long native call (LightGBM training, a sleep, a solver) would hold its
 * slot and stall the actors queued behind it. A monitor thread watches for
 * that: when a slot has been inside one dispatch for longer than
 * `stall_threshold` while work is queued, it hands the slot to a new
 * thread. The stalled thread finishes its actor's slice and then exits
 * instead of taking more work. Nothing needs to be marked as long-running.
 */
class Scheduler {
public:
    using Runnable = types::Pid;
    using DispatchFn = std::function<void(const Runnable&, std::size_t worker_index)>;

    struct Options {
        /// How long one dispatch may hold a slot, with work queued, before
        /// the slot is handed to a new thread. Zero turns handoff off.
        std::chrono::milliseconds stall_threshold{std::chrono::milliseconds(10)};
        /// The most threads that may be stalled (handed off and still in
        /// their call) at once. When reached, slots are not handed off
        /// until one of those calls returns.
        std::size_t max_stalled_threads{256};
    };

    struct StatsSnapshot {
        std::uint64_t runnable_queue_depth{0};
        std::uint64_t scheduler_wakeups{0};
        std::uint64_t enqueued{0};
        std::uint64_t dequeued{0};
        std::uint64_t steals{0};
        std::uint64_t global_queue_depth{0};
        /// Slots handed to a new thread since start.
        std::uint64_t stall_handoffs{0};
        /// The global run queue's lock, and the workers' own run-queue locks summed.
        TimedMutex::Stats global_queue_lock{};
        TimedMutex::Stats worker_queue_locks{};
        /// Handed-off threads still inside their call.
        std::uint64_t stalled_threads{0};
    };

    explicit Scheduler(std::size_t worker_count, DispatchFn dispatch = {});
    Scheduler(std::size_t worker_count, DispatchFn dispatch, Options options);
    ~Scheduler();

    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;
    Scheduler(Scheduler&&) = delete;
    Scheduler& operator=(Scheduler&&) = delete;

    /**
     * @brief Start worker threads and the stall monitor.
     */
    void start();

    /**
     * @brief Stop the monitor and join every worker thread. A thread still
     * inside a long call is joined when that call returns.
     */
    void shutdown();

    /**
     * @brief Enqueue runnable work on the global fallback queue.
     */
    [[nodiscard]] bool enqueue(Runnable pid);

    /**
     * @brief Enqueue runnable work on one worker-local queue.
     */
    [[nodiscard]] bool enqueue_for_worker(std::size_t worker_index, Runnable pid);

    /**
     * @brief Enqueue on the calling worker's own queue when called from one of
     * this scheduler's workers (an actor woken by a message from another stays
     * near it; idle workers steal), else on the global queue.
     */
    [[nodiscard]] bool enqueue_from_current_thread(Runnable pid);

    /**
     * @brief Deterministic dequeue helper for tests.
     */
    [[nodiscard]] std::optional<Runnable> try_dequeue_for_worker(std::size_t worker_index);

    /**
     * @brief Deterministic global-queue dequeue helper for tests.
     */
    [[nodiscard]] std::optional<Runnable> try_dequeue_global();

    [[nodiscard]] std::size_t worker_count() const noexcept;
    [[nodiscard]] const Options& options() const noexcept;
    [[nodiscard]] StatsSnapshot stats_snapshot() const;

private:
    struct RunQueue {
        mutable TimedMutex mutex{};
        std::deque<Runnable> entries{};
    };

    /**
     * One scheduling slot. `owner` names the thread that serves it; the
     * monitor bumps it to hand the slot to a new thread. `busy_since_ns`
     * is when the owner's current dispatch began (steady clock), or zero
     * while it is not dispatching. Both change under `mutex`.
     */
    struct Slot {
        std::mutex mutex{};
        std::uint64_t owner{0};
        std::int64_t busy_since_ns{0};
    };

    struct WorkerThread {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> finished;
    };

    [[nodiscard]] std::optional<Runnable> try_dequeue_internal(
        std::size_t worker_index,
        bool allow_steal);
    void spawn_worker_unsafe(std::size_t worker_index, std::uint64_t owner);
    void worker_loop(std::size_t worker_index,
                     std::uint64_t owner,
                     std::shared_ptr<std::atomic<bool>> finished);
    void monitor_loop();
    void hand_off_stalled_slots();
    void join_finished_threads();

    std::vector<RunQueue> run_queues_{};
    std::vector<Slot> slots_{};
    RunQueue global_queue_{};
    DispatchFn dispatch_{};
    Options options_{};

    std::mutex threads_mutex_{};
    std::vector<WorkerThread> threads_{};
    std::thread monitor_{};
    std::mutex monitor_mutex_{};
    std::condition_variable monitor_cv_{};

    std::mutex wait_mutex_{};
    std::condition_variable wait_cv_{};
    std::atomic<bool> running_{false};
    std::atomic<bool> stopping_{false};

    std::atomic<std::uint64_t> runnable_queue_depth_{0};
    std::atomic<std::uint64_t> scheduler_wakeups_{0};
    std::atomic<std::uint64_t> enqueued_{0};
    std::atomic<std::uint64_t> dequeued_{0};
    std::atomic<std::uint64_t> steals_{0};
    std::atomic<std::uint64_t> stall_handoffs_{0};
    std::atomic<std::uint64_t> stalled_threads_{0};
};

} // namespace eta::runtime::actor
