#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>

namespace eta::runtime::actor {

/**
 * @brief A mutex that counts how often it is taken and how long takers wait.
 *
 * An uncontended lock costs one try_lock, as for std::mutex. Only a lock
 * that has to wait reads the clock. The counters are written by the thread
 * that holds the lock, so they need no atomic read-modify-write and add no
 * traffic of their own; any thread may read them.
 */
class TimedMutex {
public:
    struct Stats {
        std::uint64_t acquisitions{0};
        std::uint64_t contended{0};
        std::uint64_t wait_ns{0};
    };

    TimedMutex() = default;
    TimedMutex(const TimedMutex&) = delete;
    TimedMutex& operator=(const TimedMutex&) = delete;

    void lock() {
        if (mutex_.try_lock()) {
            bump(acquisitions_, 1);
            return;
        }
        const auto started = std::chrono::steady_clock::now();
        mutex_.lock();
        const auto waited = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - started).count();
        bump(acquisitions_, 1);
        bump(contended_, 1);
        bump(wait_ns_, waited > 0 ? static_cast<std::uint64_t>(waited) : 0u);
    }

    bool try_lock() {
        if (!mutex_.try_lock()) return false;
        bump(acquisitions_, 1);
        return true;
    }

    void unlock() { mutex_.unlock(); }

    [[nodiscard]] Stats stats() const noexcept {
        return Stats{
            acquisitions_.load(std::memory_order_relaxed),
            contended_.load(std::memory_order_relaxed),
            wait_ns_.load(std::memory_order_relaxed)};
    }

private:
    /// Only the lock holder writes, so a load and a store are enough.
    static void bump(std::atomic<std::uint64_t>& counter, std::uint64_t by) noexcept {
        counter.store(counter.load(std::memory_order_relaxed) + by, std::memory_order_relaxed);
    }

    std::mutex mutex_{};
    std::atomic<std::uint64_t> acquisitions_{0};
    std::atomic<std::uint64_t> contended_{0};
    std::atomic<std::uint64_t> wait_ns_{0};
};

} // namespace eta::runtime::actor
