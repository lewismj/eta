#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <vector>

#include "eta/runtime/actor/mailbox.h"
#include "eta/runtime/types/pid.h"

namespace eta::runtime::actor {

/// What a trace event records.
enum class TraceEventKind : std::uint8_t {
    Spawn,    ///< pid spawned peer (pid is empty when no actor spawned it).
    Exit,     ///< pid exited; reason says why.
    Link,     ///< pid linked to peer.
    Unlink,   ///< pid unlinked from peer.
    Send,     ///< pid sent a message of `size` bytes to peer.
    Receive,  ///< pid took a message of `size` bytes from its mailbox.
    In,       ///< pid was scheduled in: a slice, or its thread, started.
    Out,      ///< pid was scheduled out; detail is its yield reason.
    Crash,    ///< pid failed; reason says why (also sent to crash_reports_to watchers).
};

inline constexpr std::uint32_t kTraceEventKindCount = 9;
inline constexpr std::uint32_t kTraceAllKinds = (1u << kTraceEventKindCount) - 1u;

[[nodiscard]] constexpr std::uint32_t trace_kind_bit(TraceEventKind kind) noexcept {
    return 1u << static_cast<std::uint32_t>(kind);
}

struct TraceEvent {
    TraceEventKind kind{TraceEventKind::Send};
    /// For Out, the yield reason (ActorSystem::YieldReason).
    std::uint8_t detail{0};
    /// Nanoseconds since the trace started.
    std::int64_t time_ns{0};
    types::Pid pid{};
    types::Pid peer{};
    /// Message size in bytes, for Send and Receive.
    std::uint64_t size{0};
    /// The message itself, for Send and Receive, only when the trace asks for contents.
    std::shared_ptr<const Mailbox::BinaryMessage> contents{};
    /// For Exit and Crash.
    std::shared_ptr<const Mailbox::ExitReason> reason{};
};

struct TraceOptions {
    /// Event kinds to record (trace_kind_bit of each).
    std::uint32_t kinds{kTraceAllKinds};
    /// Actors to trace: an event is kept when its pid or its peer is one of
    /// them. Empty traces every actor.
    std::vector<types::Pid> pids{};
    /// Keep message contents for Send and Receive.
    bool contents{false};
    /// Events each thread keeps; when full, the oldest is dropped.
    std::size_t buffer_size{16384};
};

/**
 * @brief Records actor events while a trace is running.
 *
 * Off by default: then an event costs one relaxed load (enabled()). Each
 * thread that records writes to its own fixed-size ring, so threads do not
 * share a buffer; when a ring is full the oldest event goes and is counted.
 * Recording never waits: a ring that the collector is reading, or a trace
 * being started or stopped, drops the event and counts it instead.
 */
class Tracer {
public:
    Tracer() = default;
    Tracer(const Tracer&) = delete;
    Tracer& operator=(const Tracer&) = delete;

    /// The one check made for every event.
    [[nodiscard]] bool enabled() const noexcept {
        return enabled_.load(std::memory_order_relaxed);
    }

    /// Start a trace, replacing (and discarding) any trace already running.
    void start(TraceOptions options);

    /// Stop the trace; returns the events not yet collected, oldest first.
    std::vector<TraceEvent> stop();

    /// The events recorded since the last collect, oldest first; the trace runs on.
    std::vector<TraceEvent> collect();

    /// Events dropped by the running (or last) trace: rings that were full or busy.
    [[nodiscard]] std::uint64_t dropped() const noexcept;

    /// Record one event, if the running trace wants it. Never waits.
    void record(
        TraceEventKind kind,
        const types::Pid& pid,
        const types::Pid& peer,
        std::uint64_t size,
        std::uint8_t detail,
        const Mailbox::BinaryMessage* contents,
        const Mailbox::ExitReason* reason) noexcept;

private:
    void record_unchecked(
        TraceEventKind kind,
        const types::Pid& pid,
        const types::Pid& peer,
        std::uint64_t size,
        std::uint8_t detail,
        const Mailbox::BinaryMessage* contents,
        const Mailbox::ExitReason* reason);

    struct Ring {
        std::thread::id owner{};
        std::mutex mutex;
        /// Grows as events come, up to capacity; then head is the oldest.
        std::vector<TraceEvent> events;
        std::size_t head{0};
        std::size_t capacity{0};
    };

    struct Session {
        std::uint64_t id{0};
        TraceOptions options{};
        std::chrono::steady_clock::time_point started{};
        std::mutex rings_mutex;
        std::vector<std::shared_ptr<Ring>> rings{};
        std::atomic<std::uint64_t> dropped{0};
    };

    [[nodiscard]] static bool wanted(
        const TraceOptions& options,
        TraceEventKind kind,
        const types::Pid& pid,
        const types::Pid& peer) noexcept;
    Ring* ring_for_this_thread(Session& session);
    static std::vector<TraceEvent> drain(Session& session);

    std::atomic<bool> enabled_{false};
    /// Shared by recorders (try_lock_shared only), exclusive to start and stop.
    mutable std::shared_mutex session_mutex_;
    std::unique_ptr<Session> session_{};
    /// Kept after stop, so dropped() still answers.
    std::atomic<std::uint64_t> last_dropped_{0};
    /// Events lost because recording them failed (out of memory).
    std::atomic<std::uint64_t> dropped_unrecorded_{0};
};

} // namespace eta::runtime::actor
