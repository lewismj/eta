#pragma once

#include <memory>
#include <unordered_map>
#include <functional>
#include <deque>
#include <mutex>
#include <vector>
#include <optional>
#include <string>
#include <string_view>
#include "eta/semantics/core_ir.h"
#include "eta/runtime/vm/bytecode.h"
#include "eta/semantics/semantic_analyzer.h"

#include "eta/runtime/memory/heap.h"
#include "eta/runtime/memory/intern_table.h"

namespace eta::semantics {

/**
 * Registry to own BytecodeFunction objects with stable addresses.
 * Solves the dangling pointer issue when storing BytecodeFunction* in Closures.
 * Functions are accessed by index (uint32_t) rather than raw pointers for type safety.
 * Append-only registry with stable function addresses.
 */
class BytecodeFunctionRegistry {
public:
    BytecodeFunctionRegistry() = default;

    /// Move-only (`std::mutex` is not movable, so we transfer the data manually).
    /// std::deque's move keeps element addresses, so index_by_ptr_ stays valid.
    BytecodeFunctionRegistry(BytecodeFunctionRegistry&& other) noexcept
        : functions_(std::move(other.functions_)),
          index_by_ptr_(std::move(other.index_by_ptr_)) {}

    BytecodeFunctionRegistry& operator=(BytecodeFunctionRegistry&& other) noexcept {
        if (this != &other) {
            functions_ = std::move(other.functions_);
            index_by_ptr_ = std::move(other.index_by_ptr_);
            serialized_cache_.clear();
        }
        return *this;
    }

    BytecodeFunctionRegistry(const BytecodeFunctionRegistry&) = delete;
    BytecodeFunctionRegistry& operator=(const BytecodeFunctionRegistry&) = delete;

    /**
     * Adds a BytecodeFunction and returns its index in the registry.
     * Thread-safe: uses exclusive lock.
     */
    uint32_t add(runtime::vm::BytecodeFunction&& func) {
        std::unique_lock lock(mutex_);
        uint32_t idx = static_cast<uint32_t>(functions_.size());
        functions_.push_back(std::move(func));
        index_by_ptr_.emplace(&functions_.back(), idx);
        return idx;
    }

    /**
     * Index of a function owned by this registry, in O(1).
     * Thread-safe: uses exclusive lock.
     */
    std::optional<uint32_t> index_of(const runtime::vm::BytecodeFunction* func) const {
        std::unique_lock lock(mutex_);
        if (auto it = index_by_ptr_.find(func); it != index_by_ptr_.end()) return it->second;
        return std::nullopt;
    }

    /**
     * Get a function by index. Returns nullptr if index is out of bounds.
     * Lock-free read path; callers must not race with registry mutation.
     */
    const runtime::vm::BytecodeFunction* get(uint32_t index) const {
        if (index < functions_.size()) {
            return &functions_[index];
        }
        return nullptr;
    }

    /**
     * Get a mutable function by index.
     * Thread-safe: uses exclusive lock.
     */
    runtime::vm::BytecodeFunction* get_mut(uint32_t index) {
        std::unique_lock lock(mutex_);
        /// The caller may rewrite the function, so drop anything derived from it.
        serialized_cache_.clear();
        if (index < functions_.size()) {
            return &functions_[index];
        }
        return nullptr;
    }

    /**
     * Record that the bytecode verifier passed a function.  The code is
     * unchanged, so unlike get_mut() this keeps the serialized-bytes cache.
     */
    void mark_verified(uint32_t index, std::uint32_t max_stack_depth) {
        std::unique_lock lock(mutex_);
        if (index < functions_.size()) {
            functions_[index].verified = true;
            functions_[index].max_stack_depth = max_stack_depth;
        }
    }

    /**
     * Get all functions (for iteration). Caller must ensure no concurrent modifications.
     * Note: Returns reference - caller should not hold while other threads might modify.
     */
    const std::deque<runtime::vm::BytecodeFunction>& all() const { return functions_; }

    /**
     * Push every heap-backed constant (quoted lists, vectors, ...) onto @p roots.
     * VM::collect_garbage does not mark function constants, so any GC callback
     * for a heap that holds compiled code must root them through this.
     */
    void push_constant_roots(runtime::memory::heap::Heap::ExternalRootFrame& roots) const {
        for (const auto& func : functions_) {
            for (auto c : func.constants) {
                if (runtime::nanbox::ops::is_boxed(c) &&
                    runtime::nanbox::ops::tag(c) == runtime::nanbox::Tag::HeapObject) {
                    roots.push(c);
                }
            }
        }
    }

    /// Thread-safe size query
    std::size_t size() const {
        std::unique_lock lock(mutex_);
        return functions_.size();
    }

    /**
     * Memo of serialized bytecode for a subset of this registry (used by actor
     * spawn so repeated spawns of the same thunk skip re-serialization). The key
     * is opaque to the registry; entries hold bytes only, never LispVals, so
     * they need no GC rooting. Cleared by get_mut(), since existing functions
     * may change; add() leaves it intact because existing entries are unchanged.
     */
    using SerializedBytes = std::shared_ptr<const std::vector<std::uint8_t>>;

    SerializedBytes find_serialized(const std::string& key) const {
        std::unique_lock lock(mutex_);
        if (auto it = serialized_cache_.find(key); it != serialized_cache_.end()) return it->second;
        return nullptr;
    }

    void store_serialized(std::string key, SerializedBytes bytes) const {
        static constexpr std::size_t kMaxSerializedEntries = 256;
        std::unique_lock lock(mutex_);
        if (serialized_cache_.size() >= kMaxSerializedEntries) serialized_cache_.clear();
        serialized_cache_.insert_or_assign(std::move(key), std::move(bytes));
    }

private:
    mutable std::mutex mutex_;
    std::deque<runtime::vm::BytecodeFunction> functions_;
    std::unordered_map<const runtime::vm::BytecodeFunction*, uint32_t> index_by_ptr_;
    mutable std::unordered_map<std::string, SerializedBytes> serialized_cache_;
};

class Emitter {
public:
    explicit Emitter(const ModuleSemantics& sem, 
                     runtime::memory::heap::Heap& heap,
                     runtime::memory::intern::InternTable& intern_table,
                     BytecodeFunctionRegistry& registry)
        : sem_(sem), heap_(heap), intern_table_(intern_table), registry_(registry),
          constant_roots_(heap.make_external_root_frame()) {}

    runtime::vm::BytecodeFunction* emit();

private:
    using Span = eta::reader::lexer::Span;

    const ModuleSemantics& sem_;
    runtime::memory::heap::Heap& heap_;
    runtime::memory::intern::InternTable& intern_table_;
    BytecodeFunctionRegistry& registry_;

    /**
     * A function's constants live in its Context until the function is added
     * to the registry, so registry-based GC roots do not see them yet.  Hold
     * every heap-backed constant here for the emitter's lifetime.
     */
    runtime::memory::heap::Heap::ExternalRootFrame constant_roots_;

    struct Context {
        runtime::vm::BytecodeFunction func;
        std::unordered_map<std::string, uint32_t> string_constant_cache;

        /// Slots and upvalue indices whose variable lives in a cell.
        std::vector<bool> local_cells;
        std::vector<bool> upval_cells;

        [[nodiscard]] bool is_cell(const core::Address& addr) const {
            if (const auto* local = std::get_if<core::Address::Local>(&addr.where))
                return local->slot < local_cells.size() && local_cells[local->slot];
            if (const auto* upval = std::get_if<core::Address::Upval>(&addr.where))
                return upval->slot < upval_cells.size() && upval_cells[upval->slot];
            return false;
        }

        /**
         * Emit one instruction and record its source span.
         * Maintains the invariant source_map.size() == code.size().
         */
        void emit_instr(runtime::vm::OpCode op, std::uint32_t arg, const Span& span) {
            func.code.push_back({op, arg});
            func.source_map.push_back(span);
        }
    };

    void emit_node(const core::Node* node, Context& ctx);
    uint32_t emit_lambda(const core::Lambda& lambda, const Span& span,
                         const std::optional<std::string>& preferred_name = std::nullopt);

    /// Helper to emit load/store operations for different address types.
    /// For a variable in a cell, emit_address_load pushes the cell, not its value.
    void emit_address_load(const core::Address& addr, Context& ctx, const Span& span);
    void emit_address_store(const core::Address& addr, Context& ctx, const Span& span);

    /// Dedicated emit methods for each IR node type
    uint32_t add_const(runtime::nanbox::LispVal val, Context& ctx);
    uint32_t emit_load_const(runtime::nanbox::LispVal val, Context& ctx, const Span& span);
    void emit_const(const core::Const& n, Context& ctx, const Span& span);
    void emit_var(const core::Var& n, Context& ctx, const Span& span);
    void emit_call(const core::Call& n, bool tail, Context& ctx, const Span& span);
    void emit_let(const core::Let& n, Context& ctx, const Span& span);
    void emit_primitive_call(const core::PrimitiveCall& n, Context& ctx, const Span& span);
    void emit_if(const core::If& n, Context& ctx, const Span& span);
    void emit_begin(const core::Begin& n, Context& ctx, const Span& span);
    void emit_lambda_node(const core::Lambda& n, const Span& span, Context& ctx,
                          std::optional<std::string> preferred_name = std::nullopt);
    void emit_set(const core::Set& n, Context& ctx, const Span& span);
    void emit_values(const core::Values& n, Context& ctx, const Span& span);
    void emit_call_with_values(const core::CallWithValues& n, bool tail, Context& ctx, const Span& span);
    void emit_dynamic_wind(const core::DynamicWind& n, Context& ctx, const Span& span);
    void emit_call_cc(const core::CallCC& n, bool tail, Context& ctx, const Span& span);
    void emit_apply(const core::Apply& n, bool tail, Context& ctx, const Span& span);
    void emit_quote(const core::Quote& n, Context& ctx, const Span& span);
    void emit_raise(const core::Raise& n, Context& ctx, const Span& span);
    void emit_guard(const core::Guard& n, Context& ctx, const Span& span);
    void emit_make_logic_var(const core::MakeLogicVar& n, Context& ctx, const Span& span);
    void emit_unify(const core::Unify& n, Context& ctx, const Span& span);
    void emit_deref_lvar(const core::DerefLogicVar& n, Context& ctx, const Span& span);
    void emit_trail_mark(const core::TrailMark& n, Context& ctx, const Span& span);
    void emit_unwind_trail(const core::UnwindTrail& n, Context& ctx, const Span& span);
    void emit_copy_term(const core::CopyTerm& n, Context& ctx, const Span& span);

    struct ActiveLambdaContext {
        std::uint32_t entry_pc{0};
        std::vector<std::uint16_t> param_slots;
        std::vector<std::uint16_t> self_upval_slots;
        bool has_rest{false};
    };

    bool try_emit_self_tail_jump(const core::Call& n, Context& ctx, const Span& span);

    std::vector<ActiveLambdaContext> active_lambda_stack_;
    std::unordered_map<const core::Lambda*, std::vector<std::uint16_t>> pending_self_upval_slots_;

    [[nodiscard]] std::optional<std::string> resolve_binding_name(const core::Address& addr,
                                                                   const Context& ctx) const;
    [[nodiscard]] std::string named_function_label(std::string_view binding_name) const;
    [[nodiscard]] std::string anonymous_lambda_label(const Span& span) const;
};

} ///< namespace eta::semantics
