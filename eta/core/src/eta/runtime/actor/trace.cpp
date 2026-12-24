#include "eta/runtime/actor/trace.h"

#include <algorithm>
#include <utility>

namespace eta::runtime::actor {

namespace {

/// Unique across every Tracer, so a thread's cached ring is never taken for another trace's.
std::atomic<std::uint64_t> g_next_session_id{1};

struct ThreadRingCache {
    std::uint64_t session_id{0};
    void* ring{nullptr};
};

thread_local ThreadRingCache t_ring_cache{};

} // namespace

void Tracer::start(TraceOptions options) {
    if (options.buffer_size == 0) options.buffer_size = 1;
    auto session = std::make_unique<Session>();
    session->id = g_next_session_id.fetch_add(1, std::memory_order_relaxed);
    session->started = std::chrono::steady_clock::now();
    session->options = std::move(options);

    std::unique_lock lock(session_mutex_);
    session_ = std::move(session);
    last_dropped_.store(0, std::memory_order_relaxed);
    dropped_unrecorded_.store(0, std::memory_order_relaxed);
    enabled_.store(true, std::memory_order_release);
}

std::vector<TraceEvent> Tracer::stop() {
    std::unique_ptr<Session> session;
    {
        std::unique_lock lock(session_mutex_);
        enabled_.store(false, std::memory_order_release);
        session = std::move(session_);
    }
    if (!session) return {};
    /// No recorder can reach the session now: it was taken under the exclusive lock.
    auto events = drain(*session);
    last_dropped_.store(session->dropped.load(std::memory_order_relaxed), std::memory_order_relaxed);
    return events;
}

std::vector<TraceEvent> Tracer::collect() {
    std::shared_lock lock(session_mutex_);
    if (!session_) return {};
    return drain(*session_);
}

std::uint64_t Tracer::dropped() const noexcept {
    const auto lost = dropped_unrecorded_.load(std::memory_order_relaxed);
    std::shared_lock lock(session_mutex_);
    if (session_) return lost + session_->dropped.load(std::memory_order_relaxed);
    return lost + last_dropped_.load(std::memory_order_relaxed);
}

bool Tracer::wanted(
    const TraceOptions& options,
    TraceEventKind kind,
    const types::Pid& pid,
    const types::Pid& peer) noexcept {
    if ((options.kinds & trace_kind_bit(kind)) == 0) return false;
    if (options.pids.empty()) return true;
    for (const auto& traced : options.pids) {
        if (traced == pid || traced == peer) return true;
    }
    return false;
}

Tracer::Ring* Tracer::ring_for_this_thread(Session& session) {
    if (t_ring_cache.session_id == session.id) {
        return static_cast<Ring*>(t_ring_cache.ring);
    }
    const auto me = std::this_thread::get_id();
    /// Rare: the collector holds this lock only to copy the list.
    std::lock_guard lock(session.rings_mutex);
    /// A thread recording for two traces in turn keeps one ring in each.
    std::shared_ptr<Ring> ring;
    for (const auto& existing : session.rings) {
        if (existing->owner == me) {
            ring = existing;
            break;
        }
    }
    if (!ring) {
        ring = std::make_shared<Ring>();
        ring->owner = me;
        ring->capacity = session.options.buffer_size;
        session.rings.push_back(ring);
    }
    t_ring_cache.session_id = session.id;
    t_ring_cache.ring = ring.get();
    return ring.get();
}

void Tracer::record(
    TraceEventKind kind,
    const types::Pid& pid,
    const types::Pid& peer,
    std::uint64_t size,
    std::uint8_t detail,
    const Mailbox::BinaryMessage* contents,
    const Mailbox::ExitReason* reason) noexcept {
    try {
        record_unchecked(kind, pid, peer, size, detail, contents, reason);
    } catch (...) {
        /// Out of memory: the event is lost, never the actor. The count needs no lock.
        dropped_unrecorded_.fetch_add(1, std::memory_order_relaxed);
    }
}

void Tracer::record_unchecked(
    TraceEventKind kind,
    const types::Pid& pid,
    const types::Pid& peer,
    std::uint64_t size,
    std::uint8_t detail,
    const Mailbox::BinaryMessage* contents,
    const Mailbox::ExitReason* reason) {
    /// Starting or stopping holds the lock exclusively: then this event is not recorded.
    std::shared_lock lock(session_mutex_, std::try_to_lock);
    if (!lock.owns_lock() || !session_) return;
    auto& session = *session_;
    if (!wanted(session.options, kind, pid, peer)) return;

    TraceEvent event;
    event.kind = kind;
    event.detail = detail;
    event.time_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - session.started).count();
    event.pid = pid;
    event.peer = peer;
    event.size = size;
    if (contents && session.options.contents) {
        event.contents = std::make_shared<const Mailbox::BinaryMessage>(*contents);
    }
    if (reason) event.reason = std::make_shared<const Mailbox::ExitReason>(*reason);

    Ring* ring = ring_for_this_thread(session);
    std::unique_lock ring_lock(ring->mutex, std::try_to_lock);
    if (!ring_lock.owns_lock()) {
        /// The collector is reading this ring: drop rather than wait.
        session.dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    /// Memory follows the events recorded, not the threads that record.
    if (ring->events.size() < ring->capacity) {
        ring->events.push_back(std::move(event));
        return;
    }
    ring->events[ring->head] = std::move(event);
    ring->head = (ring->head + 1) % ring->capacity;
    session.dropped.fetch_add(1, std::memory_order_relaxed);
}

std::vector<TraceEvent> Tracer::drain(Session& session) {
    std::vector<std::shared_ptr<Ring>> rings;
    {
        std::lock_guard lock(session.rings_mutex);
        rings = session.rings;
    }
    std::vector<TraceEvent> events;
    for (const auto& ring : rings) {
        std::lock_guard lock(ring->mutex);
        const std::size_t size = ring->events.size();
        for (std::size_t i = 0; i < size; ++i) {
            events.push_back(std::move(ring->events[(ring->head + i) % size]));
        }
        /// Frees the ring's memory: a thread that has finished leaves only an empty ring.
        std::vector<TraceEvent>().swap(ring->events);
        ring->head = 0;
    }
    /// Each ring is in time order; across threads, order by time.
    std::stable_sort(events.begin(), events.end(), [](const TraceEvent& lhs, const TraceEvent& rhs) {
        return lhs.time_ns < rhs.time_ns;
    });
    return events;
}

} // namespace eta::runtime::actor
