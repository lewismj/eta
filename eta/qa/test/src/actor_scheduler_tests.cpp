#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>

#include "eta/runtime/actor/actor_system.h"
#include "eta/runtime/actor/scheduler.h"

namespace {

template <typename Predicate>
[[nodiscard]] bool wait_until(
    Predicate&& predicate,
    std::chrono::milliseconds timeout = std::chrono::milliseconds(1500)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return predicate();
}

} // namespace

BOOST_AUTO_TEST_SUITE(actor_scheduler_tests)

BOOST_AUTO_TEST_CASE(scheduler_queue_order_and_work_steal_are_deterministic) {
    using eta::runtime::actor::Scheduler;
    using eta::runtime::types::Pid;

    Scheduler scheduler(2);

    const Pid first{.node_id = 1, .actor_id = 1, .incarnation = 1};
    const Pid second{.node_id = 1, .actor_id = 2, .incarnation = 1};
    const Pid global{.node_id = 1, .actor_id = 3, .incarnation = 1};
    const Pid stolen{.node_id = 1, .actor_id = 4, .incarnation = 1};

    BOOST_TEST(scheduler.enqueue_for_worker(0, first));
    BOOST_TEST(scheduler.enqueue_for_worker(0, second));
    BOOST_TEST(scheduler.enqueue(global));
    BOOST_TEST(scheduler.enqueue_for_worker(0, stolen));

    auto first_dequeued = scheduler.try_dequeue_for_worker(0);
    BOOST_REQUIRE(first_dequeued.has_value());
    BOOST_TEST(first_dequeued->node_id == first.node_id);
    BOOST_TEST(first_dequeued->actor_id == first.actor_id);
    BOOST_TEST(first_dequeued->incarnation == first.incarnation);

    auto second_dequeued = scheduler.try_dequeue_for_worker(0);
    BOOST_REQUIRE(second_dequeued.has_value());
    BOOST_TEST(second_dequeued->node_id == second.node_id);
    BOOST_TEST(second_dequeued->actor_id == second.actor_id);
    BOOST_TEST(second_dequeued->incarnation == second.incarnation);

    auto global_dequeued = scheduler.try_dequeue_for_worker(1);
    BOOST_REQUIRE(global_dequeued.has_value());
    BOOST_TEST(global_dequeued->node_id == global.node_id);
    BOOST_TEST(global_dequeued->actor_id == global.actor_id);
    BOOST_TEST(global_dequeued->incarnation == global.incarnation);

    auto stolen_dequeued = scheduler.try_dequeue_for_worker(1);
    BOOST_REQUIRE(stolen_dequeued.has_value());
    BOOST_TEST(stolen_dequeued->node_id == stolen.node_id);
    BOOST_TEST(stolen_dequeued->actor_id == stolen.actor_id);
    BOOST_TEST(stolen_dequeued->incarnation == stolen.incarnation);

    auto stats = scheduler.stats_snapshot();
    BOOST_TEST(stats.runnable_queue_depth == 0u);
    BOOST_TEST(stats.global_queue_depth == 0u);
    BOOST_TEST(stats.enqueued == 4u);
    BOOST_TEST(stats.dequeued == 4u);
    BOOST_TEST(stats.steals >= 1u);
}

BOOST_AUTO_TEST_CASE(actor_run_state_transitions_and_shadow_scheduler_metrics_are_visible) {
    using eta::runtime::actor::ActorSystem;

    ActorSystem system;
    auto main_pid = system.register_current_thread_actor();
    BOOST_REQUIRE(main_pid.has_value());

    system.set_scheduler_mode(ActorSystem::SchedulerMode::PoolShadow);

    auto worker_pid = system.spawn([&system, parent = *main_pid](const eta::runtime::types::Pid& pid) {
        ActorSystem::BinaryMessage started{0x01u};
        (void)system.send(parent, std::move(started));

        auto wake = system.receive(pid, std::nullopt);
        if (!wake.has_value()) return;

        const auto running_until =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(75);
        while (std::chrono::steady_clock::now() < running_until) {
            std::this_thread::yield();
        }
    });
    BOOST_REQUIRE(worker_pid.has_value());

    auto started = system.receive(*main_pid, std::chrono::milliseconds(1000));
    BOOST_REQUIRE(started.has_value());

    const bool observed_waiting = wait_until([&] {
        auto info = system.process_info(*worker_pid);
        return info.has_value()
            && info->run_state == ActorSystem::RunState::Waiting;
    });
    BOOST_REQUIRE(observed_waiting);

    const auto stats_before = system.scheduler_stats();
    BOOST_TEST(
        static_cast<int>(stats_before.mode)
        == static_cast<int>(ActorSystem::SchedulerMode::PoolShadow));

    ActorSystem::BinaryMessage wake{0x7fu};
    BOOST_TEST(system.send(*worker_pid, std::move(wake)));

    const bool observed_running = wait_until([&] {
        auto info = system.process_info(*worker_pid);
        return info.has_value()
            && info->run_state == ActorSystem::RunState::Running;
    });
    BOOST_REQUIRE(observed_running);

    /// An exited actor has no process info.
    const bool observed_exited = wait_until([&] {
        return !system.process_info(*worker_pid).has_value();
    }, std::chrono::milliseconds(2500));
    BOOST_REQUIRE(observed_exited);

    const auto stats_after = system.scheduler_stats();
    BOOST_TEST(stats_after.enqueued >= stats_before.enqueued + 1u);
    BOOST_TEST(stats_after.dequeued >= stats_before.dequeued + 1u);
    BOOST_TEST(stats_after.stall_handoffs == 0u);
}

namespace {

/**
 * A dispatch stands in for an actor slice. A "long" one blocks on a gate the
 * test opens, like a native call (LightGBM training, a sleep) that holds its
 * scheduler thread. Records which pids ran, on which threads, and how many
 * are running at once.
 */
class DispatchRecorder {
public:
    using Pid = eta::runtime::types::Pid;

    explicit DispatchRecorder(std::set<std::uint64_t> long_ids)
        : long_ids_(std::move(long_ids)), gate_(gate_promise_.get_future().share()) {}

    void operator()(const Pid& pid, std::size_t /*worker_index*/) {
        {
            std::lock_guard lock(mutex_);
            ++runs_[pid.actor_id];
            threads_[pid.actor_id] = std::this_thread::get_id();
            ++running_;
            max_running_ = std::max(max_running_, running_);
        }
        if (long_ids_.contains(pid.actor_id)) {
            started_long_.fetch_add(1, std::memory_order_acq_rel);
            gate_.wait();
        }
        std::lock_guard lock(mutex_);
        --running_;
        ++finished_;
    }

    void open_gate() { gate_promise_.set_value(); }

    [[nodiscard]] int started_long() const { return started_long_.load(std::memory_order_acquire); }

    [[nodiscard]] int runs(std::uint64_t id) const {
        std::lock_guard lock(mutex_);
        const auto it = runs_.find(id);
        return it == runs_.end() ? 0 : it->second;
    }

    [[nodiscard]] std::thread::id thread_of(std::uint64_t id) const {
        std::lock_guard lock(mutex_);
        return threads_.at(id);
    }

    [[nodiscard]] int finished() const {
        std::lock_guard lock(mutex_);
        return finished_;
    }

    [[nodiscard]] int max_running() const {
        std::lock_guard lock(mutex_);
        return max_running_;
    }

private:
    std::set<std::uint64_t> long_ids_;
    std::promise<void> gate_promise_;
    std::shared_future<void> gate_;
    std::atomic<int> started_long_{0};
    mutable std::mutex mutex_;
    std::map<std::uint64_t, int> runs_;
    std::map<std::uint64_t, std::thread::id> threads_;
    int running_{0};
    int max_running_{0};
    int finished_{0};
};

[[nodiscard]] eta::runtime::types::Pid test_pid(std::uint64_t id) {
    return eta::runtime::types::Pid{.node_id = 1, .actor_id = id, .incarnation = 1};
}

[[nodiscard]] eta::runtime::actor::Scheduler::Options stall_options(
    std::chrono::milliseconds threshold,
    std::size_t max_stalled_threads = 256) {
    eta::runtime::actor::Scheduler::Options options;
    options.stall_threshold = threshold;
    options.max_stalled_threads = max_stalled_threads;
    return options;
}

} // namespace

/// The bug this replaces: nothing has to mark the long call. The queued actor
/// runs while the long one is still inside its call on its own thread.
BOOST_AUTO_TEST_CASE(scheduler_hands_off_a_stalled_slot_so_queued_actors_run) {
    using eta::runtime::actor::Scheduler;

    DispatchRecorder recorder({1});
    Scheduler scheduler(
        /*worker_count=*/1,
        [&recorder](const Scheduler::Runnable& pid, std::size_t worker) { recorder(pid, worker); },
        stall_options(std::chrono::milliseconds(10)));
    scheduler.start();

    BOOST_REQUIRE(scheduler.enqueue(test_pid(1)));
    BOOST_REQUIRE(wait_until([&] { return recorder.started_long() == 1; }));
    BOOST_REQUIRE(scheduler.enqueue(test_pid(2)));

    /// Pid 2 runs although the only slot's thread is still inside pid 1.
    BOOST_REQUIRE(wait_until([&] { return recorder.finished() == 1; }));
    BOOST_TEST(recorder.runs(2) == 1);
    BOOST_TEST(recorder.thread_of(1) != recorder.thread_of(2));

    auto stats = scheduler.stats_snapshot();
    BOOST_TEST(stats.stall_handoffs == 1u);
    BOOST_TEST(stats.stalled_threads == 1u);

    /// The long call finishes on the thread it started on; that thread
    /// then retires instead of taking more work.
    recorder.open_gate();
    BOOST_REQUIRE(wait_until([&] { return recorder.finished() == 2; }));
    BOOST_REQUIRE(wait_until([&] { return scheduler.stats_snapshot().stalled_threads == 0u; }));

    /// The slot still has exactly one thread serving it: later work runs once each.
    for (std::uint64_t id = 10; id < 30; ++id) {
        BOOST_REQUIRE(scheduler.enqueue(test_pid(id)));
    }
    BOOST_REQUIRE(wait_until([&] { return recorder.finished() == 22; }));
    for (std::uint64_t id = 10; id < 30; ++id) {
        BOOST_TEST(recorder.runs(id) == 1);
    }
    BOOST_TEST(recorder.max_running() <= 2);

    scheduler.shutdown();
}

BOOST_AUTO_TEST_CASE(scheduler_does_not_hand_off_when_nothing_is_queued) {
    using eta::runtime::actor::Scheduler;

    DispatchRecorder recorder({1});
    Scheduler scheduler(
        /*worker_count=*/1,
        [&recorder](const Scheduler::Runnable& pid, std::size_t worker) { recorder(pid, worker); },
        stall_options(std::chrono::milliseconds(5)));
    scheduler.start();

    BOOST_REQUIRE(scheduler.enqueue(test_pid(1)));
    BOOST_REQUIRE(wait_until([&] { return recorder.started_long() == 1; }));
    /// Many thresholds pass with nothing waiting: no thread is started.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    BOOST_TEST(scheduler.stats_snapshot().stall_handoffs == 0u);

    recorder.open_gate();
    BOOST_REQUIRE(wait_until([&] { return recorder.finished() == 1; }));
    scheduler.shutdown();
    BOOST_TEST(scheduler.stats_snapshot().stall_handoffs == 0u);
}

BOOST_AUTO_TEST_CASE(scheduler_hands_off_only_after_the_threshold) {
    using eta::runtime::actor::Scheduler;

    DispatchRecorder recorder({1});
    Scheduler scheduler(
        /*worker_count=*/1,
        [&recorder](const Scheduler::Runnable& pid, std::size_t worker) { recorder(pid, worker); },
        stall_options(std::chrono::milliseconds(400)));
    scheduler.start();

    const auto began = std::chrono::steady_clock::now();
    BOOST_REQUIRE(scheduler.enqueue(test_pid(1)));
    BOOST_REQUIRE(wait_until([&] { return recorder.started_long() == 1; }));
    BOOST_REQUIRE(scheduler.enqueue(test_pid(2)));

    BOOST_REQUIRE(wait_until([&] { return recorder.runs(2) == 1; }, std::chrono::milliseconds(3000)));
    BOOST_TEST((std::chrono::steady_clock::now() - began >= std::chrono::milliseconds(400)));
    BOOST_TEST(scheduler.stats_snapshot().stall_handoffs == 1u);

    recorder.open_gate();
    BOOST_REQUIRE(wait_until([&] { return recorder.finished() == 2; }));
    scheduler.shutdown();
}

BOOST_AUTO_TEST_CASE(scheduler_with_zero_threshold_never_hands_off) {
    using eta::runtime::actor::Scheduler;

    DispatchRecorder recorder({1});
    Scheduler scheduler(
        /*worker_count=*/1,
        [&recorder](const Scheduler::Runnable& pid, std::size_t worker) { recorder(pid, worker); },
        stall_options(std::chrono::milliseconds(0)));
    scheduler.start();

    BOOST_REQUIRE(scheduler.enqueue(test_pid(1)));
    BOOST_REQUIRE(wait_until([&] { return recorder.started_long() == 1; }));
    BOOST_REQUIRE(scheduler.enqueue(test_pid(2)));

    /// Pid 2 waits behind the long call: the off switch keeps 0.3.5 behaviour.
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    BOOST_TEST(recorder.runs(2) == 0);
    BOOST_TEST(scheduler.stats_snapshot().stall_handoffs == 0u);

    recorder.open_gate();
    BOOST_REQUIRE(wait_until([&] { return recorder.finished() == 2; }));
    BOOST_TEST(recorder.thread_of(1) == recorder.thread_of(2));
    scheduler.shutdown();
}

BOOST_AUTO_TEST_CASE(scheduler_caps_the_number_of_stalled_threads) {
    using eta::runtime::actor::Scheduler;

    DispatchRecorder recorder({1, 2});
    Scheduler scheduler(
        /*worker_count=*/1,
        [&recorder](const Scheduler::Runnable& pid, std::size_t worker) { recorder(pid, worker); },
        stall_options(std::chrono::milliseconds(10), /*max_stalled_threads=*/1));
    scheduler.start();

    BOOST_REQUIRE(scheduler.enqueue(test_pid(1)));
    BOOST_REQUIRE(wait_until([&] { return recorder.started_long() == 1; }));
    BOOST_REQUIRE(scheduler.enqueue(test_pid(2)));
    /// One handoff: pid 2 starts on the new thread and is long too.
    BOOST_REQUIRE(wait_until([&] { return recorder.started_long() == 2; }));
    BOOST_REQUIRE(scheduler.enqueue(test_pid(3)));

    /// The cap is reached: pid 3 waits, though the slot is stalled again.
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    BOOST_TEST(recorder.runs(3) == 0);
    auto stats = scheduler.stats_snapshot();
    BOOST_TEST(stats.stall_handoffs == 1u);
    BOOST_TEST(stats.stalled_threads == 1u);

    recorder.open_gate();
    BOOST_REQUIRE(wait_until([&] { return recorder.finished() == 3; }));
    BOOST_TEST(recorder.runs(3) == 1);
    scheduler.shutdown();
}

BOOST_AUTO_TEST_CASE(scheduler_hands_off_each_stalled_slot_for_queued_work) {
    using eta::runtime::actor::Scheduler;

    /// Four slots all stuck in long calls, eight short actors queued.
    DispatchRecorder recorder({1, 2, 3, 4});
    Scheduler scheduler(
        /*worker_count=*/4,
        [&recorder](const Scheduler::Runnable& pid, std::size_t worker) { recorder(pid, worker); },
        stall_options(std::chrono::milliseconds(10)));
    scheduler.start();

    for (std::uint64_t id = 1; id <= 4; ++id) {
        BOOST_REQUIRE(scheduler.enqueue(test_pid(id)));
    }
    BOOST_REQUIRE(wait_until([&] { return recorder.started_long() == 4; }));
    for (std::uint64_t id = 100; id < 108; ++id) {
        BOOST_REQUIRE(scheduler.enqueue(test_pid(id)));
    }

    BOOST_REQUIRE(wait_until([&] { return recorder.finished() == 8; }));
    for (std::uint64_t id = 100; id < 108; ++id) {
        BOOST_TEST(recorder.runs(id) == 1);
    }
    auto stats = scheduler.stats_snapshot();
    BOOST_TEST(stats.stall_handoffs >= 1u);
    BOOST_TEST(stats.stall_handoffs <= 4u);
    BOOST_TEST(stats.stalled_threads == stats.stall_handoffs);

    recorder.open_gate();
    BOOST_REQUIRE(wait_until([&] { return recorder.finished() == 12; }));
    BOOST_REQUIRE(wait_until([&] { return scheduler.stats_snapshot().stalled_threads == 0u; }));
    scheduler.shutdown();
}

BOOST_AUTO_TEST_CASE(scheduler_shutdown_waits_for_a_stalled_thread) {
    using eta::runtime::actor::Scheduler;

    DispatchRecorder recorder({1});
    Scheduler scheduler(
        /*worker_count=*/1,
        [&recorder](const Scheduler::Runnable& pid, std::size_t worker) { recorder(pid, worker); },
        stall_options(std::chrono::milliseconds(10)));
    scheduler.start();

    BOOST_REQUIRE(scheduler.enqueue(test_pid(1)));
    BOOST_REQUIRE(wait_until([&] { return recorder.started_long() == 1; }));
    BOOST_REQUIRE(scheduler.enqueue(test_pid(2)));
    BOOST_REQUIRE(wait_until([&] { return recorder.runs(2) == 1; }));

    std::thread opener([&recorder] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        recorder.open_gate();
    });
    scheduler.shutdown();
    /// Shutdown joined every thread, the stalled one included.
    BOOST_TEST(recorder.finished() == 2);
    BOOST_TEST(scheduler.stats_snapshot().stalled_threads == 0u);
    BOOST_TEST(!scheduler.enqueue(test_pid(3)));
    opener.join();
}

/**
 * An exited actor's entry owns its whole runtime (heap, intern table, VM), so
 * it must not be kept until the system shuts down. `owned` stands in for it.
 */
BOOST_AUTO_TEST_CASE(finished_actor_frees_what_its_entry_owns) {
    using eta::runtime::actor::ActorSystem;

    for (const auto mode :
         {ActorSystem::SchedulerMode::Pool, ActorSystem::SchedulerMode::ThreadPerActor}) {
        ActorSystem system;
        BOOST_REQUIRE(system.register_current_thread_actor().has_value());
        system.set_scheduler_mode(mode);

        auto owned = std::make_shared<int>(1);
        const std::weak_ptr<int> watch = owned;
        auto pid = system.spawn(
            [owned = std::move(owned)](const eta::runtime::types::Pid&) { (void)*owned; });
        BOOST_REQUIRE(pid.has_value());

        BOOST_TEST(wait_until([&] { return watch.expired(); }));

        /// The record goes too.
        BOOST_TEST(wait_until([&] { return system.list_processes().size() == 1u; }));
        BOOST_TEST(!system.process_info(*pid).has_value());
        system.shutdown();
    }
}

/**
 * Exited actors leave nothing behind: after many short-lived actors the
 * process table is back to its starting size and every entry was freed. In
 * thread-per-actor mode each thread is joined; one left unjoined would end
 * the program when its handle is destroyed.
 */
BOOST_AUTO_TEST_CASE(many_short_lived_actors_leave_nothing_behind) {
    using eta::runtime::actor::ActorSystem;

    const std::vector<std::pair<ActorSystem::SchedulerMode, int>> runs{
        {ActorSystem::SchedulerMode::Pool, 100000},
        {ActorSystem::SchedulerMode::ThreadPerActor, 5000},
    };
    for (const auto& [mode, count] : runs) {
        ActorSystem system;
        BOOST_REQUIRE(system.register_current_thread_actor().has_value());
        system.set_scheduler_mode(mode);
        const auto start_size = system.list_processes().size();

        auto owned = std::make_shared<int>(1);
        std::atomic<int> ran{0};
        for (int i = 0; i < count; ++i) {
            auto pid = system.spawn(
                [owned, &ran](const eta::runtime::types::Pid&) {
                    (void)*owned;
                    ran.fetch_add(1, std::memory_order_relaxed);
                });
            BOOST_REQUIRE(pid.has_value());
        }

        BOOST_TEST(wait_until(
            [&] { return ran.load() == count && owned.use_count() == 1; },
            std::chrono::milliseconds(60000)));
        BOOST_TEST(wait_until(
            [&] { return system.list_processes().size() == start_size; },
            std::chrono::milliseconds(10000)));
        system.shutdown();
    }
}

/// Monitoring an actor that has gone gives DOWN at once, with reason noproc.
BOOST_AUTO_TEST_CASE(monitor_of_exited_actor_gives_down_noproc) {
    using eta::runtime::actor::ActorSystem;

    for (const auto mode :
         {ActorSystem::SchedulerMode::Pool, ActorSystem::SchedulerMode::ThreadPerActor}) {
        ActorSystem system;
        auto main_pid = system.register_current_thread_actor();
        BOOST_REQUIRE(main_pid.has_value());
        system.set_scheduler_mode(mode);

        auto pid = system.spawn([](const eta::runtime::types::Pid&) {});
        BOOST_REQUIRE(pid.has_value());
        BOOST_REQUIRE(wait_until([&] { return !system.pid_exists(*pid); }));

        auto ref = system.monitor(*main_pid, *pid);
        BOOST_REQUIRE(ref.has_value());
        auto down = system.receive(*main_pid, std::chrono::milliseconds(1000));
        BOOST_REQUIRE(down.has_value());
        BOOST_TEST(
            static_cast<int>(down->kind)
            == static_cast<int>(ActorSystem::Message::Kind::DownSignal));
        BOOST_TEST(down->monitor_ref == *ref);
        BOOST_TEST(
            static_cast<int>(down->reason.kind)
            == static_cast<int>(ActorSystem::ExitReason::Kind::NoProc));
        system.shutdown();
    }
}

BOOST_AUTO_TEST_CASE(actor_killed_while_waiting_frees_what_its_entry_owns) {
    using eta::runtime::actor::ActorSystem;

    ActorSystem system;
    BOOST_REQUIRE(system.register_current_thread_actor().has_value());
    system.set_scheduler_mode(ActorSystem::SchedulerMode::Pool);

    auto owned = std::make_shared<int>(1);
    const std::weak_ptr<int> watch = owned;
    auto pid = system.spawn(
        [&system, owned = std::move(owned)](const eta::runtime::types::Pid&) {
            (void)*owned;
            /// The slice ends as a blocked receive does: the actor waits.
            system.set_current_thread_last_yield_reason(ActorSystem::YieldReason::BlockedOnReceive);
        });
    BOOST_REQUIRE(pid.has_value());
    BOOST_REQUIRE(wait_until([&] {
        const auto info = system.process_info(*pid);
        return info.has_value() && info->run_state == ActorSystem::RunState::Waiting;
    }));
    BOOST_TEST(!watch.expired());

    ActorSystem::ExitReason killed;
    killed.kind = ActorSystem::ExitReason::Kind::Killed;
    BOOST_REQUIRE(system.signal_exit(std::nullopt, *pid, killed, /*untrappable=*/true));
    BOOST_TEST(wait_until([&] { return watch.expired(); }));
    system.shutdown();
}

/**
 * An actor that fails says why: DOWN and EXIT carry the message and place,
 * in both modes (thread-per-actor used to report a failure as normal), and
 * one crash report goes to the reporter.
 */
BOOST_AUTO_TEST_CASE(failed_actor_exits_with_its_message_and_location) {
    using eta::runtime::actor::ActorSystem;

    for (const auto mode :
         {ActorSystem::SchedulerMode::Pool, ActorSystem::SchedulerMode::ThreadPerActor}) {
        ActorSystem system;
        auto main_pid = system.register_current_thread_actor();
        BOOST_REQUIRE(main_pid.has_value());
        system.set_scheduler_mode(mode);
        BOOST_REQUIRE(system.set_trap_exit(*main_pid, true));

        std::mutex reports_mutex;
        std::vector<ActorSystem::CrashReport> reports;
        system.set_crash_reporter([&](const ActorSystem::CrashReport& report) {
            std::lock_guard lock(reports_mutex);
            reports.push_back(report);
        });

        std::promise<void> gate;
        auto opened = gate.get_future().share();
        auto pid = system.spawn([&system, opened](const eta::runtime::types::Pid&) {
            opened.wait();
            system.fail_current_actor("boom 42", "probe.eta:4:52");
        });
        BOOST_REQUIRE(pid.has_value());
        BOOST_REQUIRE(system.link(*main_pid, *pid));
        auto ref = system.monitor(*main_pid, *pid);
        BOOST_REQUIRE(ref.has_value());
        gate.set_value();

        bool saw_down = false;
        bool saw_exit = false;
        for (int i = 0; i < 2; ++i) {
            auto message = system.receive(*main_pid, std::chrono::milliseconds(2000));
            BOOST_REQUIRE(message.has_value());
            BOOST_TEST(
                static_cast<int>(message->reason.kind)
                == static_cast<int>(ActorSystem::ExitReason::Kind::Error));
            BOOST_TEST(message->reason.message == "boom 42");
            BOOST_TEST(message->reason.location == "probe.eta:4:52");
            if (message->kind == ActorSystem::Message::Kind::DownSignal) saw_down = true;
            if (message->kind == ActorSystem::Message::Kind::ExitSignal) saw_exit = true;
        }
        BOOST_TEST(saw_down);
        BOOST_TEST(saw_exit);

        {
            std::lock_guard lock(reports_mutex);
            BOOST_REQUIRE(reports.size() == 1u);
            BOOST_TEST((reports[0].pid == *pid));
            BOOST_TEST(reports[0].message == "boom 42");
            BOOST_TEST(reports[0].location == "probe.eta:4:52");
        }
        system.shutdown();
    }
}

/**
 * A link and a monitor asked for at spawn are in place before the actor
 * runs: an actor that fails at once still gives DOWN and EXIT with its
 * reason, never noproc. Spawn refuses a link to an actor that is not alive.
 */
BOOST_AUTO_TEST_CASE(spawn_links_and_monitors_before_the_actor_runs) {
    using eta::runtime::actor::ActorSystem;
    using eta::runtime::actor::SpawnOptions;

    for (const auto mode :
         {ActorSystem::SchedulerMode::Pool, ActorSystem::SchedulerMode::ThreadPerActor}) {
        ActorSystem system;
        auto main_pid = system.register_current_thread_actor();
        BOOST_REQUIRE(main_pid.has_value());
        system.set_scheduler_mode(mode);
        BOOST_REQUIRE(system.set_trap_exit(*main_pid, true));
        system.set_crash_reporter([](const ActorSystem::CrashReport&) {});

        for (int round = 0; round < 200; ++round) {
            std::uint64_t ref = 0;
            SpawnOptions options;
            options.link_to = *main_pid;
            options.monitor_by = *main_pid;
            options.monitor_ref_out = &ref;
            auto pid = system.spawn(
                [&system](const eta::runtime::types::Pid&) {
                    system.fail_current_actor("at once", "");
                },
                options);
            BOOST_REQUIRE(pid.has_value());
            BOOST_REQUIRE(ref != 0u);

            bool saw_down = false;
            bool saw_exit = false;
            for (int i = 0; i < 2; ++i) {
                auto message = system.receive(*main_pid, std::chrono::milliseconds(2000));
                BOOST_REQUIRE(message.has_value());
                BOOST_REQUIRE(
                    static_cast<int>(message->reason.kind)
                    == static_cast<int>(ActorSystem::ExitReason::Kind::Error));
                BOOST_REQUIRE(message->reason.message == "at once");
                if (message->kind == ActorSystem::Message::Kind::DownSignal) {
                    BOOST_REQUIRE(message->monitor_ref == ref);
                    saw_down = true;
                }
                if (message->kind == ActorSystem::Message::Kind::ExitSignal) saw_exit = true;
            }
            BOOST_REQUIRE(saw_down);
            BOOST_REQUIRE(saw_exit);
        }

        /// An actor that has gone cannot be linked to or monitor anything.
        auto gone = system.spawn([](const eta::runtime::types::Pid&) {});
        BOOST_REQUIRE(gone.has_value());
        BOOST_REQUIRE(wait_until([&] { return !system.pid_exists(*gone); }));
        SpawnOptions to_gone;
        to_gone.link_to = *gone;
        auto refused = system.spawn([](const eta::runtime::types::Pid&) {}, to_gone);
        BOOST_TEST(!refused.has_value());
        SpawnOptions by_gone;
        by_gone.monitor_by = *gone;
        refused = system.spawn([](const eta::runtime::types::Pid&) {}, by_gone);
        BOOST_TEST(!refused.has_value());
        system.shutdown();
    }
}

/**
 * A mailbox at its limit refuses messages, and takes them again once read;
 * EXIT and DOWN get in even when it is full.
 */
BOOST_AUTO_TEST_CASE(mailbox_limit_refuses_messages_but_not_signals) {
    using eta::runtime::actor::ActorSystem;
    using eta::runtime::actor::MailboxFullAction;
    using eta::runtime::actor::SpawnOptions;

    for (const auto mode :
         {ActorSystem::SchedulerMode::Pool, ActorSystem::SchedulerMode::ThreadPerActor}) {
        ActorSystem system;
        auto main_pid = system.register_current_thread_actor();
        BOOST_REQUIRE(main_pid.has_value());
        system.set_scheduler_mode(mode);
        BOOST_REQUIRE(system.set_trap_exit(*main_pid, true));
        system.set_crash_reporter([](const ActorSystem::CrashReport&) {});
        BOOST_REQUIRE(system.set_mailbox_limit(*main_pid, 3, MailboxFullAction::Refuse));

        const auto status = [](ActorSystem::SendStatus s) { return static_cast<int>(s); };
        for (std::uint8_t i = 0; i < 3; ++i) {
            BOOST_TEST(
                status(system.send_checked(*main_pid, {i}))
                == status(ActorSystem::SendStatus::Delivered));
        }
        BOOST_TEST(
            status(system.send_checked(*main_pid, {9}))
            == status(ActorSystem::SendStatus::MailboxFull));

        /// Full, but an actor that fails at once still reaches it twice.
        SpawnOptions options;
        options.link_to = *main_pid;
        options.monitor_by = *main_pid;
        auto pid = system.spawn(
            [&system](const eta::runtime::types::Pid&) { system.fail_current_actor("full", ""); },
            options);
        BOOST_REQUIRE(pid.has_value());

        int payloads = 0;
        int signals = 0;
        for (int i = 0; i < 5; ++i) {
            auto message = system.receive(*main_pid, std::chrono::milliseconds(2000));
            BOOST_REQUIRE(message.has_value());
            if (message->kind == ActorSystem::Message::Kind::Payload) {
                BOOST_TEST(message->payload.size() == 1u);
                BOOST_TEST(message->payload[0] < 3);
                ++payloads;
            } else {
                ++signals;
            }
        }
        BOOST_TEST(payloads == 3);
        BOOST_TEST(signals == 2);

        /// Read, so there is room again.
        BOOST_TEST(
            status(system.send_checked(*main_pid, {4}))
            == status(ActorSystem::SendStatus::Delivered));
        BOOST_REQUIRE(system.receive(*main_pid, std::chrono::milliseconds(1000)).has_value());

        /// No limit: anything goes.
        BOOST_REQUIRE(system.set_mailbox_limit(*main_pid, 0, MailboxFullAction::Refuse));
        for (std::uint8_t i = 0; i < 10; ++i) {
            BOOST_TEST(
                status(system.send_checked(*main_pid, {i}))
                == status(ActorSystem::SendStatus::Delivered));
        }
        for (int i = 0; i < 10; ++i) {
            BOOST_REQUIRE(system.receive(*main_pid, std::chrono::milliseconds(1000)).has_value());
        }
        system.shutdown();
    }
}

/// With 'stop, a message to a full mailbox ends its actor with reason mailbox-full.
BOOST_AUTO_TEST_CASE(mailbox_limit_stop_ends_the_flooded_actor) {
    using eta::runtime::actor::ActorSystem;
    using eta::runtime::actor::MailboxFullAction;
    using eta::runtime::actor::SpawnOptions;

    for (const auto mode :
         {ActorSystem::SchedulerMode::Pool, ActorSystem::SchedulerMode::ThreadPerActor}) {
        ActorSystem system;
        auto main_pid = system.register_current_thread_actor();
        BOOST_REQUIRE(main_pid.has_value());
        system.set_scheduler_mode(mode);

        std::promise<void> gate;
        auto opened = gate.get_future().share();
        std::uint64_t ref = 0;
        SpawnOptions options;
        options.monitor_by = *main_pid;
        options.monitor_ref_out = &ref;
        options.mailbox_limit = 2;
        options.on_full = MailboxFullAction::Stop;
        /// Never reads its mailbox.
        auto pid = system.spawn(
            [opened](const eta::runtime::types::Pid&) { opened.wait(); },
            options);
        BOOST_REQUIRE(pid.has_value());

        const auto status = [](ActorSystem::SendStatus s) { return static_cast<int>(s); };
        BOOST_TEST(
            status(system.send_checked(*pid, {1})) == status(ActorSystem::SendStatus::Delivered));
        BOOST_TEST(
            status(system.send_checked(*pid, {2})) == status(ActorSystem::SendStatus::Delivered));
        BOOST_TEST(
            status(system.send_checked(*pid, {3})) == status(ActorSystem::SendStatus::MailboxFull));

        auto down = system.receive(*main_pid, std::chrono::milliseconds(2000));
        BOOST_REQUIRE(down.has_value());
        BOOST_TEST(
            static_cast<int>(down->kind)
            == static_cast<int>(ActorSystem::Message::Kind::DownSignal));
        BOOST_TEST(down->monitor_ref == ref);
        BOOST_TEST(
            static_cast<int>(down->reason.kind)
            == static_cast<int>(ActorSystem::ExitReason::Kind::MailboxFull));
        BOOST_TEST(
            status(system.send_checked(*pid, {4})) != status(ActorSystem::SendStatus::Delivered));

        gate.set_value();
        system.shutdown();
    }
}

/**
 * An exit tells exactly the monitors still watching it, found by target:
 * not one removed by demonitor, not one whose watcher has exited.
 */
BOOST_AUTO_TEST_CASE(exit_reaches_only_the_monitors_still_watching) {
    using eta::runtime::actor::ActorSystem;

    for (const auto mode :
         {ActorSystem::SchedulerMode::Pool, ActorSystem::SchedulerMode::ThreadPerActor}) {
        ActorSystem system;
        auto main_pid = system.register_current_thread_actor();
        BOOST_REQUIRE(main_pid.has_value());
        system.set_scheduler_mode(mode);

        std::promise<void> gate;
        auto opened = gate.get_future().share();
        auto target = system.spawn([opened](const eta::runtime::types::Pid&) { opened.wait(); });
        BOOST_REQUIRE(target.has_value());

        auto first = system.monitor(*main_pid, *target);
        auto second = system.monitor(*main_pid, *target);
        auto dropped = system.monitor(*main_pid, *target);
        BOOST_REQUIRE(first.has_value());
        BOOST_REQUIRE(second.has_value());
        BOOST_REQUIRE(dropped.has_value());
        BOOST_REQUIRE(system.demonitor(*main_pid, *dropped, false));

        /// A watcher that monitors the target and exits at once.
        auto watcher = system.spawn([&system, t = *target](const eta::runtime::types::Pid& self) {
            (void)system.monitor(self, t);
        });
        BOOST_REQUIRE(watcher.has_value());
        BOOST_REQUIRE(wait_until([&] { return !system.pid_exists(*watcher); }));

        /// Many monitors on other targets do not matter.
        std::vector<eta::runtime::types::Pid> others;
        for (int i = 0; i < 200; ++i) {
            auto other = system.spawn([opened](const eta::runtime::types::Pid&) { opened.wait(); });
            BOOST_REQUIRE(other.has_value());
            BOOST_REQUIRE(system.monitor(*main_pid, *other).has_value());
            others.push_back(*other);
        }

        BOOST_REQUIRE(system.signal_exit(std::nullopt, *target, {}, true));
        std::vector<std::uint64_t> refs;
        for (int i = 0; i < 2; ++i) {
            auto down = system.receive(*main_pid, std::chrono::milliseconds(2000));
            BOOST_REQUIRE(down.has_value());
            BOOST_REQUIRE(
                static_cast<int>(down->kind)
                == static_cast<int>(ActorSystem::Message::Kind::DownSignal));
            BOOST_TEST((down->pid == *target));
            refs.push_back(down->monitor_ref);
        }
        BOOST_TEST(refs[0] == *first);
        BOOST_TEST(refs[1] == *second);
        BOOST_TEST(!system.receive(*main_pid, std::chrono::milliseconds(100)).has_value());

        gate.set_value();
        system.shutdown();
    }
}

/// A killed actor is not reported as a crash, even if its code then fails.
BOOST_AUTO_TEST_CASE(killed_actor_is_not_reported_as_a_crash) {
    using eta::runtime::actor::ActorSystem;

    for (const auto mode :
         {ActorSystem::SchedulerMode::Pool, ActorSystem::SchedulerMode::ThreadPerActor}) {
        ActorSystem system;
        BOOST_REQUIRE(system.register_current_thread_actor().has_value());
        system.set_scheduler_mode(mode);

        std::atomic<int> reports{0};
        system.set_crash_reporter([&](const ActorSystem::CrashReport&) { reports.fetch_add(1); });

        std::atomic<bool> started{false};
        std::promise<void> gate;
        auto opened = gate.get_future().share();
        auto pid = system.spawn([&system, &started, opened](const eta::runtime::types::Pid&) {
            started.store(true, std::memory_order_release);
            opened.wait();
            system.fail_current_actor("failed after the kill", "");
        });
        BOOST_REQUIRE(pid.has_value());
        BOOST_REQUIRE(wait_until([&] { return started.load(std::memory_order_acquire); }));

        ActorSystem::ExitReason killed;
        killed.kind = ActorSystem::ExitReason::Kind::Killed;
        BOOST_REQUIRE(system.signal_exit(std::nullopt, *pid, killed, /*untrappable=*/true));
        gate.set_value();
        BOOST_TEST(wait_until([&] { return system.list_processes().size() == 1u; }));
        BOOST_TEST(reports.load() == 0);
        system.shutdown();
    }
}

/// A kill must not free a runtime its actor is still using on another thread.
BOOST_AUTO_TEST_CASE(actor_killed_while_running_frees_its_entry_only_when_it_stops) {
    using eta::runtime::actor::ActorSystem;

    ActorSystem system;
    BOOST_REQUIRE(system.register_current_thread_actor().has_value());
    system.set_scheduler_mode(ActorSystem::SchedulerMode::Pool);

    std::atomic<bool> started{false};
    std::promise<void> gate;
    auto opened = gate.get_future().share();
    auto owned = std::make_shared<int>(1);
    const std::weak_ptr<int> watch = owned;
    auto pid = system.spawn(
        [&started, opened, owned = std::move(owned)](const eta::runtime::types::Pid&) {
            started.store(true, std::memory_order_release);
            opened.wait();
            (void)*owned;
        });
    BOOST_REQUIRE(pid.has_value());
    BOOST_REQUIRE(wait_until([&] { return started.load(std::memory_order_acquire); }));

    ActorSystem::ExitReason killed;
    killed.kind = ActorSystem::ExitReason::Kind::Killed;
    BOOST_TEST(system.signal_exit(std::nullopt, *pid, killed, /*untrappable=*/true));
    BOOST_TEST(!system.pid_exists(*pid));
    BOOST_TEST(!watch.expired());
    /// Its record stays while its code still runs, then goes.
    BOOST_TEST(system.list_processes().size() == 2u);

    gate.set_value();
    BOOST_TEST(wait_until([&] { return watch.expired(); }));
    BOOST_TEST(wait_until([&] { return system.list_processes().size() == 1u; }));
    system.shutdown();
}

/// Each kind of event, for both schedulers, and nothing while no trace runs.
BOOST_AUTO_TEST_CASE(trace_records_each_kind_of_event) {
    using eta::runtime::actor::ActorSystem;
    using eta::runtime::actor::TraceEvent;
    using eta::runtime::actor::TraceEventKind;
    using eta::runtime::actor::TraceOptions;

    for (const auto mode :
         {ActorSystem::SchedulerMode::Pool, ActorSystem::SchedulerMode::ThreadPerActor}) {
        ActorSystem system;
        auto main_pid = system.register_current_thread_actor();
        BOOST_REQUIRE(main_pid.has_value());
        system.set_scheduler_mode(mode);

        /// Off: a send records nothing.
        BOOST_TEST(system.send(*main_pid, {1}));
        BOOST_TEST(system.receive(*main_pid, std::chrono::milliseconds(1000)).has_value());
        BOOST_TEST(system.tracer().stop().empty());

        TraceOptions options;
        options.contents = true;
        system.tracer().start(options);

        auto child = system.spawn([&system](const eta::runtime::types::Pid& self) {
            (void)system.receive(self, std::chrono::milliseconds(5000));
        });
        BOOST_REQUIRE(child.has_value());
        BOOST_REQUIRE(system.link(*main_pid, *child));
        BOOST_REQUIRE(system.unlink(*main_pid, *child));
        BOOST_TEST(system.send(*child, {7, 8, 9}));
        BOOST_REQUIRE(wait_until([&] { return !system.pid_exists(*child); }));

        const auto events = system.tracer().stop();
        const auto find = [&](TraceEventKind kind) -> const TraceEvent* {
            for (const auto& event : events) {
                if (event.kind == kind && (event.pid == *child || event.peer == *child)) return &event;
            }
            return nullptr;
        };
        const auto* spawned = find(TraceEventKind::Spawn);
        const auto* linked = find(TraceEventKind::Link);
        const auto* unlinked = find(TraceEventKind::Unlink);
        const auto* sent = find(TraceEventKind::Send);
        const auto* received = find(TraceEventKind::Receive);
        const auto* in = find(TraceEventKind::In);
        const auto* out = find(TraceEventKind::Out);
        const auto* exited = find(TraceEventKind::Exit);
        BOOST_REQUIRE(spawned && linked && unlinked && sent && received && in && out && exited);
        BOOST_TEST((spawned->pid == *main_pid));
        BOOST_TEST((linked->pid == *main_pid));
        BOOST_TEST((sent->pid == *main_pid));
        BOOST_TEST(sent->size == 3u);
        BOOST_REQUIRE(sent->contents);
        BOOST_TEST((*sent->contents == ActorSystem::BinaryMessage{7, 8, 9}));
        BOOST_TEST(received->size == 3u);
        BOOST_REQUIRE(exited->reason);
        BOOST_TEST(
            static_cast<int>(exited->reason->kind)
            == static_cast<int>(ActorSystem::ExitReason::Kind::Normal));
        BOOST_TEST(spawned->time_ns <= exited->time_ns);
        BOOST_TEST(std::is_sorted(
            events.begin(),
            events.end(),
            [](const TraceEvent& lhs, const TraceEvent& rhs) { return lhs.time_ns < rhs.time_ns; }));
        system.shutdown();
    }
}

/// Only the chosen actors and kinds are kept.
BOOST_AUTO_TEST_CASE(trace_keeps_only_the_chosen_actors_and_kinds) {
    using eta::runtime::actor::ActorSystem;
    using eta::runtime::actor::TraceEventKind;
    using eta::runtime::actor::TraceOptions;
    using eta::runtime::actor::trace_kind_bit;

    ActorSystem system;
    auto main_pid = system.register_current_thread_actor();
    BOOST_REQUIRE(main_pid.has_value());
    system.set_scheduler_mode(ActorSystem::SchedulerMode::Pool);

    std::promise<void> gate;
    auto opened = gate.get_future().share();
    auto traced = system.spawn([opened](const eta::runtime::types::Pid&) { opened.wait(); });
    auto other = system.spawn([opened](const eta::runtime::types::Pid&) { opened.wait(); });
    BOOST_REQUIRE(traced.has_value() && other.has_value());

    TraceOptions options;
    options.pids = {*traced};
    options.kinds = trace_kind_bit(TraceEventKind::Send);
    system.tracer().start(options);
    BOOST_TEST(system.send(*traced, {1}));
    BOOST_TEST(system.send(*other, {2}));
    BOOST_REQUIRE(system.link(*main_pid, *traced));
    const auto events = system.tracer().stop();
    BOOST_REQUIRE(events.size() == 1u);
    BOOST_TEST((events[0].kind == TraceEventKind::Send));
    BOOST_TEST((events[0].peer == *traced));
    BOOST_TEST(!events[0].contents);

    gate.set_value();
    system.shutdown();
}

/**
 * Many threads record while another collects: every event is either
 * collected or counted as dropped, and a full ring keeps the newest.
 */
BOOST_AUTO_TEST_CASE(trace_rings_account_for_every_event_under_concurrency) {
    using eta::runtime::actor::TraceEventKind;
    using eta::runtime::actor::TraceOptions;
    using eta::runtime::actor::Tracer;

    Tracer tracer;
    BOOST_TEST(!tracer.enabled());
    TraceOptions options;
    options.buffer_size = 256;
    tracer.start(options);
    BOOST_TEST(tracer.enabled());

    constexpr int kThreads = 4;
    constexpr int kEvents = 20000;
    std::atomic<bool> done{false};
    std::size_t collected = 0;
    std::thread collector([&] {
        while (!done.load(std::memory_order_acquire)) {
            collected += tracer.collect().size();
            std::this_thread::yield();
        }
    });
    std::vector<std::thread> writers;
    for (int t = 0; t < kThreads; ++t) {
        writers.emplace_back([&tracer, t] {
            const eta::runtime::types::Pid pid{.node_id = 0, .actor_id = static_cast<std::uint64_t>(t + 1), .incarnation = 0};
            for (int i = 0; i < kEvents; ++i) {
                tracer.record(TraceEventKind::Send, pid, {}, static_cast<std::uint64_t>(i), 0, nullptr, nullptr);
            }
        });
    }
    for (auto& writer : writers) writer.join();
    done.store(true, std::memory_order_release);
    collector.join();
    const auto rest = tracer.stop();
    collected += rest.size();
    BOOST_TEST(!tracer.enabled());
    BOOST_TEST(collected + tracer.dropped() == static_cast<std::size_t>(kThreads * kEvents));

    /// One thread over a small ring: the last events stay.
    options.buffer_size = 4;
    tracer.start(options);
    for (std::uint64_t i = 0; i < 10; ++i) {
        tracer.record(TraceEventKind::Send, {.node_id = 0, .actor_id = 1, .incarnation = 0}, {}, i, 0, nullptr, nullptr);
    }
    const auto last = tracer.stop();
    BOOST_REQUIRE(last.size() == 4u);
    BOOST_TEST(last.front().size == 6u);
    BOOST_TEST(last.back().size == 9u);
    BOOST_TEST(tracer.dropped() == 6u);
}

/// A watcher gets a CrashReport message for a failure, not for a kill, and none once it stops.
BOOST_AUTO_TEST_CASE(crash_reports_come_as_messages_to_watchers) {
    using eta::runtime::actor::ActorSystem;

    for (const auto mode :
         {ActorSystem::SchedulerMode::Pool, ActorSystem::SchedulerMode::ThreadPerActor}) {
        ActorSystem system;
        system.set_crash_reporter([](const ActorSystem::CrashReport&) {});
        auto main_pid = system.register_current_thread_actor();
        BOOST_REQUIRE(main_pid.has_value());
        system.set_scheduler_mode(mode);

        BOOST_TEST(!system.crash_reports_to({.node_id = 0, .actor_id = 999999, .incarnation = 0}, true));
        BOOST_REQUIRE(system.crash_reports_to(*main_pid, true));

        auto failed = system.spawn([](const eta::runtime::types::Pid&) {
            throw std::runtime_error("watched failure");
        });
        BOOST_REQUIRE(failed.has_value());
        auto report = system.receive(*main_pid, std::chrono::milliseconds(5000));
        BOOST_REQUIRE(report.has_value());
        BOOST_TEST(
            static_cast<int>(report->kind)
            == static_cast<int>(ActorSystem::Message::Kind::CrashReport));
        BOOST_TEST((report->pid == *failed));
        BOOST_TEST(
            static_cast<int>(report->reason.kind)
            == static_cast<int>(ActorSystem::ExitReason::Kind::Error));
        BOOST_TEST(report->reason.message == "watched failure");

        std::promise<void> gate;
        auto opened = gate.get_future().share();
        auto killed = system.spawn([opened](const eta::runtime::types::Pid&) { opened.wait(); });
        BOOST_REQUIRE(killed.has_value());
        ActorSystem::ExitReason kill_reason;
        kill_reason.kind = ActorSystem::ExitReason::Kind::Killed;
        BOOST_REQUIRE(system.signal_exit(std::nullopt, *killed, kill_reason, /*untrappable=*/true));
        gate.set_value();
        BOOST_REQUIRE(wait_until([&] { return !system.pid_exists(*killed); }));

        BOOST_REQUIRE(system.crash_reports_to(*main_pid, false));
        auto unwatched = system.spawn([](const eta::runtime::types::Pid&) {
            throw std::runtime_error("unwatched failure");
        });
        BOOST_REQUIRE(unwatched.has_value());
        BOOST_REQUIRE(wait_until([&] { return !system.pid_exists(*unwatched); }));
        BOOST_TEST(!system.receive(*main_pid, std::chrono::milliseconds(200)).has_value());
        system.shutdown();
    }
}

BOOST_AUTO_TEST_SUITE_END()
