#include "heap.h"
#include "cons_pool.h"
#include <eta/runtime/types/guardian.h>
#include <algorithm>
#include <cstdlib>
#include <iostream>

namespace eta::runtime::memory::heap {

    /// construction / destruction

    Heap::Heap(const size_t max_heap_soft_limit,
               const size_t initial_cons_capacity)
        : max_heap_soft_limit_(max_heap_soft_limit)
    {
        /// ConsPool claims a contiguous ID range from next_id.
        cons_pool_ = std::make_unique<ConsPool>(std::max<size_t>(initial_cons_capacity, 1), next_id);

        if (const char* torture = std::getenv("ETA_GC_TORTURE"); torture && *torture) {
            set_gc_torture_interval(static_cast<std::uint32_t>(std::strtoul(torture, nullptr, 10)));
        }
    }

    Heap::~Heap() {
        /// Signal host-side holders first: object destructors below may release them.
        alive_->store(false, std::memory_order_release);

        /// The unique_ptr<ConsPool> destructor frees slab memory automatically.

        /// General-heap entries may have non-trivial destructors.
        for (const auto& [id, entry] : objects_) {
            if (entry.ptr && entry.destructor) {
                try {
                    entry.destructor(entry.ptr);
                } catch (...) {
                    /// Policy: never allow stored destructors to invoke std::terminate
                }
            }
        }
    }

    /// pinned host roots

    void Heap::pin(LispVal v) {
        if (!nanbox::ops::is_boxed(v) || nanbox::ops::tag(v) != nanbox::Tag::HeapObject) return;
        std::lock_guard lock(pinned_mutex_);
        ++pinned_roots_[v];
    }

    void Heap::unpin(LispVal v) {
        if (!nanbox::ops::is_boxed(v) || nanbox::ops::tag(v) != nanbox::Tag::HeapObject) return;
        std::lock_guard lock(pinned_mutex_);
        auto it = pinned_roots_.find(v);
        if (it == pinned_roots_.end()) return;
        if (--it->second == 0) pinned_roots_.erase(it);
    }

    /// pool-accelerated cons allocation

    std::expected<ObjectId, HeapError> Heap::alloc_cons(LispVal car, LispVal cdr) {
        /// Reject allocations during GC
        [[unlikely]] if (gc_in_progress_) {
            return std::unexpected(HeapError::GCInProgress);
        }

        [[unlikely]] if (should_torture_collect()) {
            gc_callback_();
        }

        /// Soft-limit check (same logic as the general allocate path)
        if (total_heap_bytes + sizeof(types::Cons) > max_heap_soft_limit_) {
            if (gc_callback_) {
                gc_callback_();
                if (total_heap_bytes + sizeof(types::Cons) > max_heap_soft_limit_) {
                    return std::unexpected(HeapError::SoftHeapLimitExceeded);
                }
            } else {
                return std::unexpected(HeapError::SoftHeapLimitExceeded);
            }
        }

        auto result = cons_pool_->alloc(car, cdr);
        if (result.has_value()) {
            total_heap_bytes += sizeof(types::Cons);
#ifdef ETA_BENCH_COUNTERS
            ++allocations_;
#endif
            eta::runtime::prof::runtime_profiler().on_allocation(sizeof(types::Cons));
        }
        return result;
    }

    /// finalizer registration / queue

    std::expected<void, HeapError> Heap::register_finalizer(const ObjectId id, const LispVal proc) {
        /**
         * ObjectId reuse in the cons pool makes finalizer delivery ambiguous.
         * Keep v1 scope to general-heap objects only.
         */
        if (cons_pool_ && cons_pool_->owns(id)) {
            return std::unexpected(HeapError::UnexpectedObjectKind);
        }

        HeapEntry entry{};
        if (!try_get(id, entry)) {
            return std::unexpected(HeapError::ObjectIdNotFound);
        }

        std::lock_guard lock(finalizer_mutex_);
        finalizer_table_[id] = proc; ///< re-registration replaces prior proc
        return {};
    }

    bool Heap::remove_finalizer(const ObjectId id) {
        std::lock_guard lock(finalizer_mutex_);
        return finalizer_table_.erase(id) > 0;
    }

    std::optional<LispVal> Heap::fetch_finalizer(const ObjectId id) const {
        std::lock_guard lock(finalizer_mutex_);
        const auto it = finalizer_table_.find(id);
        if (it == finalizer_table_.end()) return std::nullopt;
        return it->second;
    }

    std::vector<std::pair<ObjectId, LispVal>> Heap::finalizer_table_snapshot() const {
        std::vector<std::pair<ObjectId, LispVal>> out;
        std::lock_guard lock(finalizer_mutex_);
        out.reserve(finalizer_table_.size());
        for (const auto& [id, proc] : finalizer_table_) {
            out.emplace_back(id, proc);
        }
        return out;
    }

    void Heap::enqueue_pending_finalizer(const LispVal obj, const LispVal proc) {
        std::lock_guard lock(finalizer_mutex_);
        pending_finalizers_.push_back(PendingFinalizer{
            .obj = obj,
            .proc = proc,
        });
        pending_finalizer_hint_.store(pending_finalizers_.size(), std::memory_order_relaxed);
    }

    std::optional<Heap::PendingFinalizer> Heap::dequeue_pending_finalizer() {
        std::lock_guard lock(finalizer_mutex_);
        if (pending_finalizers_.empty()) return std::nullopt;
        auto next = pending_finalizers_.front();
        pending_finalizers_.pop_front();
        pending_finalizer_hint_.store(pending_finalizers_.size(), std::memory_order_relaxed);
        return next;
    }

    std::size_t Heap::pending_finalizer_count() const {
        std::lock_guard lock(finalizer_mutex_);
        return pending_finalizers_.size();
    }

    std::vector<Heap::PendingFinalizer> Heap::pending_finalizers_snapshot() const {
        std::lock_guard lock(finalizer_mutex_);
        return {pending_finalizers_.begin(), pending_finalizers_.end()};
    }

    std::expected<void, HeapError> Heap::guardian_track(const ObjectId guardian_id, const ObjectId tracked_object_id) {
        HeapEntry guardian_entry{};
        if (!try_get(guardian_id, guardian_entry)) {
            return std::unexpected(HeapError::ObjectIdNotFound);
        }
        if (guardian_entry.header.kind != ObjectKind::Guardian) {
            return std::unexpected(HeapError::UnexpectedObjectKind);
        }

        /**
         * ObjectId reuse in the cons pool makes first-delivery ambiguous.
         * Keep v1 scope to general-heap objects only.
         */
        if (cons_pool_ && cons_pool_->owns(tracked_object_id)) {
            return std::unexpected(HeapError::UnexpectedObjectKind);
        }

        HeapEntry tracked_entry{};
        if (!try_get(tracked_object_id, tracked_entry)) {
            return std::unexpected(HeapError::ObjectIdNotFound);
        }

        std::lock_guard lock(guardian_mutex_);
        guardian_to_tracked_[guardian_id].insert(tracked_object_id);
        tracked_to_guardians_[tracked_object_id].insert(guardian_id);
        return {};
    }

    bool Heap::remove_guardian_tracking(const ObjectId guardian_id, const ObjectId tracked_object_id) {
        std::lock_guard lock(guardian_mutex_);
        bool removed = false;

        if (auto guardian_it = guardian_to_tracked_.find(guardian_id);
            guardian_it != guardian_to_tracked_.end()) {
            removed = guardian_it->second.erase(tracked_object_id) > 0 || removed;
            if (guardian_it->second.empty()) {
                guardian_to_tracked_.erase(guardian_it);
            }
        }

        if (auto tracked_it = tracked_to_guardians_.find(tracked_object_id);
            tracked_it != tracked_to_guardians_.end()) {
            removed = tracked_it->second.erase(guardian_id) > 0 || removed;
            if (tracked_it->second.empty()) {
                tracked_to_guardians_.erase(tracked_it);
            }
        }

        return removed;
    }

    std::vector<std::pair<ObjectId, ObjectId>> Heap::guardian_tracking_snapshot() const {
        std::vector<std::pair<ObjectId, ObjectId>> out;
        std::lock_guard lock(guardian_mutex_);

        for (const auto& [guardian_id, tracked] : guardian_to_tracked_) {
            for (const auto tracked_id : tracked) {
                out.emplace_back(guardian_id, tracked_id);
            }
        }

        return out;
    }

    bool Heap::enqueue_guardian_ready(const ObjectId guardian_id, const LispVal object) {
        std::lock_guard lock(guardian_mutex_);
        auto* guardian = try_get_as<ObjectKind::Guardian, types::Guardian>(guardian_id);
        if (!guardian) return false;

        guardian->ready_queue.push_back(object);
        return true;
    }

    std::optional<LispVal> Heap::dequeue_guardian_ready(const ObjectId guardian_id) {
        std::lock_guard lock(guardian_mutex_);
        auto* guardian = try_get_as<ObjectKind::Guardian, types::Guardian>(guardian_id);
        if (!guardian || guardian->ready_queue.empty()) return std::nullopt;

        auto value = guardian->ready_queue.front();
        guardian->ready_queue.pop_front();
        return value;
    }

    void Heap::erase_pending_finalizers_for_object_unsafe(const ObjectId id) {
        pending_finalizers_.erase(
            std::remove_if(
                pending_finalizers_.begin(),
                pending_finalizers_.end(),
                [id](const PendingFinalizer& pending) {
                    return ops::is_boxed(pending.obj)
                           && ops::tag(pending.obj) == Tag::HeapObject
                           && static_cast<ObjectId>(ops::payload(pending.obj)) == id;
                }),
            pending_finalizers_.end());
        pending_finalizer_hint_.store(pending_finalizers_.size(), std::memory_order_relaxed);
    }

    void Heap::erase_guardian_tracking_for_object_unsafe(const ObjectId id) {
        const auto tracked_it = tracked_to_guardians_.find(id);
        if (tracked_it == tracked_to_guardians_.end()) return;

        for (const auto guardian_id : tracked_it->second) {
            if (const auto guardian_it = guardian_to_tracked_.find(guardian_id);
                guardian_it != guardian_to_tracked_.end()) {
                guardian_it->second.erase(id);
                if (guardian_it->second.empty()) {
                    guardian_to_tracked_.erase(guardian_it);
                }
            }
        }

        tracked_to_guardians_.erase(tracked_it);
    }

    void Heap::erase_guardian_tracking_for_guardian_unsafe(const ObjectId id) {
        const auto guardian_it = guardian_to_tracked_.find(id);
        if (guardian_it == guardian_to_tracked_.end()) return;

        for (const auto tracked_id : guardian_it->second) {
            if (const auto tracked_it = tracked_to_guardians_.find(tracked_id);
                tracked_it != tracked_to_guardians_.end()) {
                tracked_it->second.erase(id);
                if (tracked_it->second.empty()) {
                    tracked_to_guardians_.erase(tracked_it);
                }
            }
        }

        guardian_to_tracked_.erase(guardian_it);
    }

    /// deallocation (pool-aware)

    std::expected<void, HeapError> Heap::deallocate(const ObjectId id) {
        /// Fast path: pool-owned cons cell
        if (cons_pool_ && cons_pool_->owns(id)) {
            if (!cons_pool_->try_get(id)) {
                return std::unexpected(HeapError::ObjectIdNotFound);
            }
            cons_pool_->free_slot(id);
            total_heap_bytes -= sizeof(types::Cons);
            {
                std::lock_guard lock(finalizer_mutex_);
                finalizer_table_.erase(id);
                erase_pending_finalizers_for_object_unsafe(id);
            }
            {
                std::lock_guard lock(guardian_mutex_);
                erase_guardian_tracking_for_object_unsafe(id);
            }
            return {};
        }

        /// General-heap path
        const auto it = objects_.find(id);
        [[unlikely]] if (it == objects_.end()) {
            return std::unexpected(HeapError::ObjectIdNotFound);
        }
        const HeapEntry entry = it->second;

        [[unlikely]] if (entry.ptr == nullptr) {
            return std::unexpected(HeapError::NullPtrReference);
        }

        total_heap_bytes -= entry.size;

        /**
         * Erase from the map before calling the destructor, so a destructor
         * that reaches the heap cannot find the object it is destroying.
         */
        objects_.erase(it);
        {
            std::lock_guard lock(finalizer_mutex_);
            finalizer_table_.erase(id);
            erase_pending_finalizers_for_object_unsafe(id);
        }
        {
            std::lock_guard lock(guardian_mutex_);
            if (entry.header.kind == ObjectKind::Guardian) {
                erase_guardian_tracking_for_guardian_unsafe(id);
            } else {
                erase_guardian_tracking_for_object_unsafe(id);
            }
        }

        /// Now safe to destroy: the entry can no longer be found
        try {
            if (entry.destructor) {
                entry.destructor(entry.ptr);
            } else {
                ::operator delete(entry.ptr);
            }
        } catch (...) {
            /**
             * Destructor threw, but entry is already removed from map.
             * Memory may be leaked, but we maintain safety.
             */
            return std::unexpected(HeapError::FailedToDeallocateMemory);
        }

        return {};
    }

    /// iteration (pool + general)

    void Heap::for_each_entry(const std::function<void(ObjectId, HeapEntry&)>& fn) {
        /// Pool entries first (dense array walk)
        if (cons_pool_) {
            cons_pool_->for_each_live_entry(fn);
        }

        /// Then general-heap entries
        for (auto& [id, entry] : objects_) fn(id, entry);
    }

    /// lookup (pool-aware)

    bool Heap::try_get(ObjectId id, HeapEntry& out) const {
        /// Fast path: pool-owned cons cell
        if (cons_pool_ && cons_pool_->owns(id)) {
            return cons_pool_->try_get_entry(id, out);
        }

        /// General-heap path
        const auto it = objects_.find(id);
        if (it == objects_.end()) return false;
        out = it->second;
        return true;
    }

    bool Heap::with_entry(ObjectId id, const std::function<void(HeapEntry&)>& fn) {
        /// Fast path: pool-owned cons cell
        if (cons_pool_ && cons_pool_->owns(id)) {
            return cons_pool_->with_entry(id, fn);
        }

        /// General-heap path
        const auto it = objects_.find(id);
        if (it == objects_.end()) return false;
        fn(it->second);
        return true;
    }

    /// pool accessor

    ConsPool& Heap::cons_pool() { return *cons_pool_; }
    const ConsPool& Heap::cons_pool() const { return *cons_pool_; }

    /// pool sweep (updates total_heap_bytes)

    std::size_t Heap::sweep_cons_pool() {
        auto freed = cons_pool_->sweep();
        total_heap_bytes -= freed * sizeof(types::Cons);
        return freed;
    }
}
