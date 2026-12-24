#pragma once

#include <vector>
#include <deque>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <condition_variable>
#include <mutex>
#include "eta/runtime/nanbox.h"
#include "eta/runtime/memory/heap.h"
#include "eta/runtime/memory/intern_table.h"
#include "eta/runtime/error.h"
#include "eta/runtime/types/logic_var.h"
#include "eta/runtime/types/pid.h"
#include "eta/reader/lexer.h"
#include "eta/runtime/clp/constraint_store.h"
#include "eta/runtime/clp/real_store.h"
#include "eta/runtime/prof/profiler.h"
#include "eta/runtime/primitive_runtime.h"
#include "bytecode.h"
#include "debug_state.h"   ///< DebugState, BreakLocation, StopEvent, StopReason

namespace eta::runtime::memory::gc { class MarkSweepGC; }
namespace eta::runtime::actor { class ActorSystem; struct SpawnOptions; }

namespace eta::runtime::vm {

using namespace eta::runtime::nanbox;
using namespace eta::runtime::memory::heap;
using namespace eta::runtime::memory::intern;
using namespace eta::runtime::error;

/**
 * BreakLocation, StopReason, StopEvent, StopCallback, VarEntry, FrameInfo
 * are now defined in debug_state.h and re-exported here.
 */

/// (name, raw value) pair returned by get_locals / get_upvalues.
struct VarEntry {
    std::string         name;
    nanbox::LispVal     value{nanbox::Nil};
    bool                is_param{false};
};

/// Shallow frame description for stack-trace display.
struct FrameInfo {
    std::string          func_name;
    reader::lexer::Span  span{};
    std::size_t          frame_index{0};
};

/// GC root category with the heap object IDs reachable from it.
struct GCRootInfo {
    std::string name;
    std::vector<memory::heap::ObjectId> object_ids;
};

enum class FrameKind : uint8_t {
    Normal,
    CallWithValuesConsumer,
    DynamicWindBody,
    DynamicWindAfter,
    DynamicWindCleanup,
    ExceptionUnwind,
    Sentinel,
    ContinuationJump,
};

struct Frame {
    const BytecodeFunction* func;
    uint32_t pc;
    uint32_t fp; ///< index of first local in stack
    LispVal closure;
    FrameKind kind{FrameKind::Normal};
    LispVal extra{0}; ///< Extra state (e.g., consumer for CallWithValues)
};

struct WindFrame {
    LispVal before;
    LispVal body;
    LispVal after;
};

/**
 * A single undoable mutation recorded by the unification / CLP machinery.
 *
 * The per-VM trail was generalised from a raw `std::vector<LispVal>`
 * (binding-only) to a tagged entry.  The `Attr` case records the InternId of
 * the module key, the previous value, and a `had_prev` flag so unwind can
 * distinguish "attribute previously unset" (erase) from "previously held
 * a value, possibly Nil" (reinstate prev_value).
 *
 * Domain changes are now trailed in the same stack via
 * `Kind::Domain` entries (carrying an `std::optional<clp::Domain>` snapshot of
 * the prior state).  This makes the binding trail the single source of truth
 *
 * `Kind::RealStore` snapshots the append-only CLP(R)
 * real-constraint log length.  Unwinding to this entry truncates the VM's
 * `RealStore` back to the prior length.
 *
 * `Kind::SimplexBound` snapshots one variable's asserted
 * simplex lower/upper bounds (`std::optional<clp::Bound>` pair). Unwinding
 * restores the prior pair without snapshotting the full tableau.
 */
struct TrailEntry {
    enum class Kind : std::uint8_t {
        Bind,    ///< LogicVar `var` was bound; on undo, reset binding to nullopt
        Attr,    ///< Attributed var: `var`'s attribute `module_key` was mutated
        Domain,  ///< CLP domain on the LogicVar `var` was installed/replaced/erased
        RealStore, ///< CLP(R) real-constraint log size snapshot
        SimplexBound, ///< CLP(R) simplex bound snapshot for one logic var id
    };
    Kind                              kind{Kind::Bind};
    LispVal                           var{nanbox::Nil};        ///< HeapObject ref to the LogicVar
    LispVal                           prev_value{nanbox::Nil}; ///< Attr: previous attr value (only if had_prev)
    memory::intern::InternId          module_key{0};           ///< Attr: which attribute slot
    bool                              had_prev{false};         ///< Attr/Domain/SimplexBound: was prev_* meaningful?
    std::optional<clp::Domain>        prev_domain{};
    std::size_t                       prev_real_store_size{0};
    std::optional<clp::Bound>         prev_simplex_lo{};
    std::optional<clp::Bound>         prev_simplex_hi{};
};

/// A live exception catch frame installed by SetupCatch.
struct CatchFrame {
    LispVal                     tag;          ///< symbol to match; Nil = catch-all
    const BytecodeFunction*     func;         ///< function where SetupCatch lives
    uint32_t                    handler_pc;   ///< pc to jump to on match
    uint32_t                    fp;           ///< frame pointer to restore
    LispVal                     closure;      ///< closure to restore
    std::size_t                 frame_count;  ///< frames_.size() to restore to
    uint32_t                    stack_top;    ///< stack_.size() before pushing caught value
    std::size_t                 wind_count;   ///< winding_stack_.size() to restore to
    std::size_t                 tape_count;   ///< active_tapes_.size() to restore to
};

/// Deferred state for entering a catch handler after dynamic-wind unwind.
struct PendingExceptionTransfer {
    const BytecodeFunction* func{nullptr};
    uint32_t                handler_pc{0};
    uint32_t                fp{0};
    LispVal                 closure{nanbox::Nil};
    std::size_t             frame_count{0};
    uint32_t                stack_top{0};
    std::size_t             wind_count{0};
    std::size_t             tape_count{0};
    LispVal                 payload{nanbox::Nil};
};

/// Result of dispatch_callee helper
enum class DispatchAction {
    Continue,       ///< Callee was primitive; result already pushed
    SetupFrame,     ///< Caller should set up a new frame (for Call)
    TailReuse,      ///< Caller should reuse current frame (for TailCall)
    NonLocalTransfer, ///< Control went to a catch handler or continuation; caller must not post-process result
};

struct DispatchResult {
    DispatchAction action;
    const BytecodeFunction* func{nullptr};
    LispVal closure{0};
};

/// Function resolver callback type - resolves function index to BytecodeFunction pointer
using FunctionResolver = std::function<const BytecodeFunction*(uint32_t)>;

class VM {
public:
    using ActorSpawnHook = std::function<std::expected<types::Pid, RuntimeError>(
        VM&, LispVal, const actor::SpawnOptions&)>;
    /// Makes the value of a lazy builtin global slot (see nanbox::make_lazy_builtin).
    using LazyGlobalResolver = std::function<std::expected<LispVal, RuntimeError>(std::uint32_t slot)>;

    enum class ExecuteSliceStatus : std::uint8_t {
        Finished,
        BudgetExhausted,
        BlockedOnReceive,
    };

    struct ExecuteSliceOptions {
        bool enable_yield{false};
        std::uint64_t reduction_budget{0};
    };

    struct ExecuteSliceResult {
        ExecuteSliceStatus status{ExecuteSliceStatus::Finished};
        LispVal value{nanbox::Nil};
    };

    struct ExecutionSnapshot {
        std::vector<LispVal> stack;
        std::vector<Frame> frames;
        std::vector<WindFrame> winding_stack;
        std::vector<LispVal> temp_roots;
        std::vector<CatchFrame> catch_stack;
        std::optional<PendingExceptionTransfer> pending_exception_transfer;
        std::vector<LispVal> pending_unwind_thunks;
        std::size_t pending_unwind_index{0};
        const BytecodeFunction* current_func{nullptr};
        uint32_t pc{0};
        uint32_t fp{0};
        LispVal current_closure{nanbox::Nil};
        ExecuteSliceOptions execute_slice_options{};
        const BytecodeFunction* active_slice_entry{nullptr};
        bool slice_active{false};
        std::uint64_t slice_reduction_budget_remaining{0};
        std::optional<ExecuteSliceStatus> pending_run_loop_status{};
    };

    class ExecutionScope {
    public:
        explicit ExecutionScope(VM& vm);
        ~ExecutionScope();

        ExecutionScope(const ExecutionScope&) = delete;
        ExecutionScope& operator=(const ExecutionScope&) = delete;
        ExecutionScope(ExecutionScope&&) = delete;
        ExecutionScope& operator=(ExecutionScope&&) = delete;

    private:
        VM& vm_;
        bool saved_{false};
    };

    VM(Heap& heap, InternTable& intern_table);
    ~VM();

    /// Set the function resolver for index-based function lookup
    void set_function_resolver(FunctionResolver resolver) {
        func_resolver_ = std::move(resolver);
    }

    /// Debug API

    /**
     * Any breakpoints already set via set_breakpoints() are forwarded to the
     * new DebugState so call order doesn't matter.
     */
    void set_stop_callback(StopCallback cb) {
        debug_ = std::make_unique<DebugState>(std::move(cb));
        if (!pending_breakpoints_.empty()) {
            debug_->set_breakpoints(std::move(pending_breakpoints_));
            pending_breakpoints_.clear();
        }
    }

    /**
     * Replace the current breakpoint set (thread-safe).
     * May be called before or after set_stop_callback().
     */
    void set_breakpoints(std::vector<BreakLocation> locs) {
        if (debug_) {
            debug_->set_breakpoints(std::move(locs));
        } else {
            /// Buffer until set_stop_callback() is called.
            pending_breakpoints_ = std::move(locs);
        }
    }

    void resume()        { if (debug_) debug_->resume(); }
    void step_over()     {
        if (debug_) {
            /**
             * Use the exact span saved when the VM stopped, not pc_ - 1
             * (which is wrong because the debug hook fires pre-increment).
             */
            auto sp = debug_->stopped_span();
            /**
             * Compiled artifacts without debug spans (e.g. .etac built with
             * --no-debug) report file_id/line as zero. In that mode, source-line
             * stepping cannot make progress; fall back to instruction stepping.
             */
            if (sp.file_id == 0 || sp.start.line == 0) {
                debug_->step_over_instruction(frames_.size());
            } else {
                debug_->step_over(sp, frames_.size());
            }
        }
    }
    void step_in()       {
        if (debug_) {
            auto sp = debug_->stopped_span();
            if (sp.file_id == 0 || sp.start.line == 0) {
                debug_->step_in_instruction(frames_.size());
            } else {
                debug_->step_in(sp, frames_.size());
            }
        }
    }
    void step_out()      { if (debug_) debug_->step_out(frames_.size()); }
    void step_over_instruction() {
        if (debug_) debug_->step_over_instruction(frames_.size());
    }
    void step_in_instruction() {
        if (debug_) debug_->step_in_instruction(frames_.size());
    }
    void request_pause() { if (debug_) debug_->request_pause(); }
    void request_interrupt() noexcept { interrupt_flag_.store(true, std::memory_order_release); }

    [[nodiscard]] bool is_paused() const noexcept {
        return debug_ && debug_->is_paused();
    }

    /**
     * Return the instruction index that is currently paused at, or -1 when
     * the VM is not paused.
     */
    [[nodiscard]] int64_t paused_instruction_index() const noexcept {
        if (!(debug_ && debug_->is_paused()) || !current_func_) return -1;
        if (pc_ >= current_func_->code.size()) return -1;
        return static_cast<int64_t>(pc_);
    }

    [[nodiscard]] std::vector<FrameInfo> get_frames()                        const;
    [[nodiscard]] std::vector<VarEntry>  get_locals(std::size_t frame_index) const;
    [[nodiscard]] std::vector<VarEntry>  get_upvalues(std::size_t frame_index) const;
    [[nodiscard]] std::optional<nanbox::LispVal> get_frame_closure(std::size_t frame_index) const;
    /**
     * Write one local slot in a paused frame.
     *
     * @param frame_index Frame index using the same ordering as get_locals()
     *                    (0 = innermost, 1 = caller, ...).
     * @param slot        Local slot index in that frame.
     * @param value       New value to store.
     * @return true if the slot was updated; false if frame/slot is invalid.
     */
    bool set_local(std::size_t frame_index, std::size_t slot, LispVal value);

    [[nodiscard]] std::vector<GCRootInfo> enumerate_gc_roots() const;

    void collect_garbage();

    /**
     * @brief Drain every pending finalizer immediately.
     *
     * Test-only deterministic hook used by VM/GC unit tests.
     */
    void drain_finalizers_for_test();

    /**
     * @brief Force one GC cycle and then drain pending finalizers.
     *
     * Test-only deterministic hook used when tests need predictable
     * finalizer delivery in a single call.
     */
    void collect_garbage_and_drain_finalizers_for_test();

    std::expected<LispVal, RuntimeError> execute(const BytecodeFunction& main);

    /**
     * @brief Execute or resume one VM slice with optional cooperative yielding.
     *
     * When @p options enables yielding and a reduction budget, this returns
     * `BudgetExhausted` deterministically when the budget is consumed. The
     * caller can resume by invoking the same method again with the same entry
     * function.
     */
    std::expected<ExecuteSliceResult, RuntimeError> execute_with_status(
        const BytecodeFunction& main,
        ExecuteSliceOptions options);

    std::expected<ExecuteSliceResult, RuntimeError> execute_with_status(
        const BytecodeFunction& main) {
        return execute_with_status(main, ExecuteSliceOptions{});
    }

    std::expected<LispVal, RuntimeError> call_value(LispVal proc, std::vector<LispVal> args);

    /**
     * @brief Shared actor system bound to this VM.
     */
    void set_actor_system(std::shared_ptr<actor::ActorSystem> actor_system) {
        actor_system_ = std::move(actor_system);
    }

    [[nodiscard]] const std::shared_ptr<actor::ActorSystem>& actor_system() const noexcept {
        return actor_system_;
    }

    /**
     * Where the latest error that no handler caught was raised, so an actor
     * that dies of it can say where. file_id 0 or line 0 when unknown.
     */
    [[nodiscard]] reader::lexer::Span uncaught_error_span() const noexcept {
        return uncaught_error_span_;
    }

    /**
     * Suspending receive. A receive that finds no message must not block
     * the thread of an actor run by the pool scheduler: that thread serves
     * every actor, so actors waiting for messages would starve the rest.
     * While a receive primitive called by such an actor runs,
     * receive_may_suspend() is true; finding no message, the primitive
     * calls request_receive_suspend() instead of waiting. The VM then
     * leaves the call to be run again and ends the slice BlockedOnReceive;
     * the scheduler resumes the actor when a message arrives, or at the
     * receive's deadline (kept in receive_deadline() across the retries,
     * so a timeout counts from the first attempt).
     */
    [[nodiscard]] bool receive_may_suspend() const noexcept { return receive_may_suspend_; }
    void request_receive_suspend() noexcept { receive_suspend_requested_ = true; }
    [[nodiscard]] std::optional<std::chrono::steady_clock::time_point>& receive_deadline() noexcept {
        return receive_deadline_;
    }

    /**
     * @brief Install what makes lazy builtin globals on first load.
     *
     * A VM whose globals hold nanbox::make_lazy_builtin(slot) values needs
     * one; LoadGlobal and global_value() store what it returns in the slot.
     */
    void set_lazy_global_resolver(LazyGlobalResolver resolver) {
        lazy_global_resolver_ = std::move(resolver);
    }

    /// The value of global `slot`, making a lazy builtin's value first.
    [[nodiscard]] std::expected<LispVal, RuntimeError> global_value(std::uint32_t slot);

    /**
     * @brief Install actor spawn callback used by `%actor-spawn`.
     */
    void set_actor_spawn_hook(ActorSpawnHook hook) {
        actor_spawn_hook_ = std::move(hook);
    }

    /// @p options: links and monitors made before the new actor runs.
    [[nodiscard]] std::expected<types::Pid, RuntimeError> spawn_actor(
        LispVal thunk,
        const actor::SpawnOptions& options) {
        if (!actor_spawn_hook_) {
            return std::unexpected(RuntimeError{VMError{
                RuntimeErrorCode::InternalError,
                "actor spawn hook is not installed"}});
        }
        return actor_spawn_hook_(*this, thunk, options);
    }

    [[nodiscard]] Heap& heap() noexcept { return heap_; }
    [[nodiscard]] const Heap& heap() const noexcept { return heap_; }
    [[nodiscard]] InternTable& intern_table() noexcept { return intern_table_; }
    [[nodiscard]] const InternTable& intern_table() const noexcept { return intern_table_; }

    void save_execution_state();
    void restore_execution_state();
    [[nodiscard]] bool is_executing() const noexcept { return execute_depth_ > 0; }
    [[nodiscard]] const std::vector<ExecutionSnapshot>& saved_executions() const noexcept {
        return saved_executions_;
    }

    [[nodiscard]] bool yielding_enabled() const noexcept {
        return slice_active_
            && execute_slice_options_.enable_yield
            && execute_slice_options_.reduction_budget > 0
            && execute_depth_ == 1;
    }

    /**
     * @brief Total reductions charged since the last reset.
     */
    [[nodiscard]] std::uint64_t reductions() const noexcept {
        return reductions_ + unaccounted_reductions_;
    }

    /**
     * @brief Reset the VM-local reduction counter.
     */
    void reset_reductions() noexcept { reductions_ = 0; unaccounted_reductions_ = 0; }

    /// Garbage collections this VM has run.
    [[nodiscard]] std::size_t gc_collections() const noexcept { return gc_collections_; }

    /// True when the build counts instructions (ETA_BENCH_COUNTERS).
    static constexpr bool bench_counters_enabled() noexcept {
#ifdef ETA_BENCH_COUNTERS
        return true;
#else
        return false;
#endif
    }

    /// Instructions run_loop has dispatched; always 0 unless ETA_BENCH_COUNTERS.
    [[nodiscard]] std::uint64_t instructions_executed() const noexcept {
#ifdef ETA_BENCH_COUNTERS
        return instructions_executed_;
#else
        return 0;
#endif
    }

    /// operand is a TapeRef, enabling tape-based reverse-mode AD.
    std::expected<LispVal, RuntimeError> tape_binary_op(OpCode op, LispVal a, LispVal b);

    /// Test helper to access/modify globals
    std::vector<LispVal>& globals() { return globals_; }
    const std::vector<LispVal>& globals() const { return globals_; }

    /// CLP constraint store (exposed to core_primitives builtins)
    clp::ConstraintStore& constraint_store() { return constraint_store_; }
    const clp::ConstraintStore& constraint_store() const { return constraint_store_; }

    /// CLP(R) real-constraint store.
    clp::RealStore& real_store() { return real_store_; }
    const clp::RealStore& real_store() const { return real_store_; }

    /**
     * Trailed domain write: snapshot any prior domain on `id` onto the
     * unified trail and install `dom` via the constraint store.  An
     * UnwindTrail past this entry restores (or removes) the prior domain.
     */
    void trail_set_domain(memory::heap::ObjectId id, clp::Domain dom);

    /// Trailed domain erase: snapshot the prior domain (if any) and drop it.
    void trail_erase_domain(memory::heap::ObjectId id);

    /// Trailed real-store mark: snapshot current append-log length.
    void trail_mark_real_store();

    /**
     * Trailed simplex-bound write: snapshot prior `(lo, hi)` for `id` and
     * install the new pair in `RealStore`.
     */
    void trail_assert_simplex_bound(memory::heap::ObjectId id,
                                    std::optional<clp::Bound> lo,
                                    std::optional<clp::Bound> hi);

    /**
     * Roll back every trail entry with index >= `mark`.
     * Restores Bind/Attr/Domain/RealStore/SimplexBound side effects atomically.
     */
    void rollback_trail_to(std::size_t mark);

    /// Expose trail + hook registry to builtins.
    std::vector<TrailEntry>& trail_stack() { return trail_stack_; }
    const std::vector<TrailEntry>& trail_stack() const { return trail_stack_; }

    std::unordered_map<memory::intern::InternId, LispVal>& attr_unify_hooks() { return attr_unify_hooks_; }
    const std::unordered_map<memory::intern::InternId, LispVal>& attr_unify_hooks() const { return attr_unify_hooks_; }

    /**
     * Propagation queue.  When a logic var with one of these
     * attribute keys is bound, the attribute's value is treated as a list of
     * re-propagator thunks; each thunk is enqueued for the outer-`unify` drain
     * rather than invoked synchronously.  Provides idempotent FIFO firing,
     * which generalises the synchronous hook path used by
     * `freeze` / `dif` (which remain sync via `attr_unify_hooks_`).
     */
    std::unordered_set<memory::intern::InternId>& async_thunk_attrs() { return async_thunk_attrs_; }
    const std::unordered_set<memory::intern::InternId>& async_thunk_attrs() const { return async_thunk_attrs_; }

    /**
     * Push a propagator thunk onto the back of the queue.  Idempotent on
     * GC-rooted via the queue itself.
     */
    void enqueue_propagator(LispVal thunk);

    /**
     * Trailed domain write by a propagator: as trail_set_domain, and queue the
     * propagators attached to the variable, since its domain has changed.
     * Call it only for a real change, or propagation never ends. The caller
     * finishes with settle_propagators().
     */
    void narrow_domain(memory::heap::ObjectId id, clp::Domain dom);

    /**
     * Finish a propagator that reported `ok`. Inside a unify, the outer unify
     * drains the queue. A propagator called directly (a constraint being
     * posted) has no outer unify, so drain here; returns false, with the
     * drained propagators' changes undone, if one fails.
     */
    bool settle_propagators(bool ok);

    [[nodiscard]] std::size_t prop_queue_size() const noexcept { return prop_queue_.size(); }

    /**
     * ---- Occurs-check policy ----
     * Controls VM::unify behaviour when a binding would create a cyclic term:
     *            produce cyclic terms that break subsequent traversal).
     *            user sees the offending unification instead of silent failure.
     */
    enum class OccursCheckMode : uint8_t { Always, Never, Error };

    [[nodiscard]] OccursCheckMode occurs_check_mode() const noexcept { return occurs_check_mode_; }
    void set_occurs_check_mode(OccursCheckMode m) noexcept { occurs_check_mode_ = m; }

    /**
     * True iff the most recent unify() failed specifically because of an
     * occurs-check violation while the policy was Error. Primitive code
     * reads this to turn the failure into a runtime error.
     */
    [[nodiscard]] bool last_unify_cycle_error() const noexcept { return last_unify_cycle_error_; }
    void clear_last_unify_cycle_error() noexcept { last_unify_cycle_error_ = false; }

    /**
     * AAD non-differentiability policy used by piecewise taped operations.
     * Strict mode raises a tagged runtime error at kinks; zero-subgrad emits
     * deterministic zero subgradients.
     */
    enum class AadNondiffPolicy : uint8_t { Strict, ZeroSubgrad };

    [[nodiscard]] AadNondiffPolicy aad_nondiff_policy() const noexcept { return aad_nondiff_policy_; }
    void set_aad_nondiff_policy(AadNondiffPolicy p) noexcept { aad_nondiff_policy_ = p; }

    /**
     * AD Tape state
     * Return the currently active tape (NaN-boxed HeapObject), or Nil if none.
     */
    [[nodiscard]] LispVal active_tape() const noexcept {
        return active_tapes_.empty() ? nanbox::Nil : active_tapes_.back();
    }
    /// Push a tape onto the active-tape stack (enables nesting).
    void push_active_tape(LispVal tape) { active_tapes_.push_back(tape); }
    /// Pop the most recent active tape.  No-op if the stack is empty.
    void pop_active_tape() { if (!active_tapes_.empty()) active_tapes_.pop_back(); }
    /// Current depth of the active-tape stack (used by CatchFrame for unwind).
    [[nodiscard]] std::size_t active_tape_count() const noexcept { return active_tapes_.size(); }


    /// Port accessors
    LispVal current_input_port() const { return current_input_; }
    LispVal current_output_port() const { return current_output_; }
    LispVal current_error_port() const { return current_error_; }

    void set_current_input_port(LispVal port) { current_input_ = port; }
    void set_current_output_port(LispVal port) { current_output_ = port; }
    void set_current_error_port(LispVal port) { current_error_ = port; }

    /**
     * Sandbox mode (used by the DAP-side `Sandbox` evaluator).
     *
     * When enabled, any opcode that would visibly mutate state outside the
     * caller-owned transient stack (`StoreGlobal`, `StoreUpval`,
     * `CellSet`, `PatchClosureUpval`) returns `RuntimeErrorCode::SandboxViolation`
     * instead of executing.  Other mutating effects (logic-var bindings via
     * `Unify`, attribute writes, CLP store updates) are *trail-bound* and
     * therefore safe to execute speculatively as long as the caller rolls
     * the trail back at the boundary.
     *
     * The sandbox flag is intentionally simple: it is defence-in-depth on
     * the VM execution path.  The DAP `Sandbox` itself is a tree-walking
     * evaluator that does not enter the bytecode interpreter, so it does
     * not depend on this gate to be safe  -  but anything that ever reuses
     * `vm.execute()` against a paused VM must set it.
     */
    /**
     * Set to false when this VM is destroyed.  Host objects that can outlive
     * the VM (e.g. sinks in spdlog's global registry) check it before use.
     */
    std::shared_ptr<const std::atomic<bool>> alive_token() const { return alive_; }

    void set_sandbox_mode(bool on) noexcept { sandbox_mode_ = on; }
    [[nodiscard]] bool is_sandbox_mode() const noexcept { return sandbox_mode_; }

    /**
     * RAII guard for sandbox mode: enables it on construction and restores the
     * previous setting on scope exit, including on exceptions and early returns.
     * Restoring (rather than clearing) keeps nested sandboxed evaluations correct.
     */
    class SandboxScope {
    public:
        explicit SandboxScope(VM& vm) noexcept
            : vm_(vm), previous_(vm.is_sandbox_mode()) {
            vm_.set_sandbox_mode(true);
        }
        ~SandboxScope() { vm_.set_sandbox_mode(previous_); }

        SandboxScope(const SandboxScope&) = delete;
        SandboxScope& operator=(const SandboxScope&) = delete;

    private:
        VM& vm_;
        bool previous_;
    };

private:
    struct ExecuteDepthScope {
        VM& vm;
        /// While this VM executes, shared (dynamic) builtins work on it.
        PrimitiveRuntime::CurrentVmScope current_vm;
        explicit ExecuteDepthScope(VM& in_vm) : vm(in_vm), current_vm(&in_vm) { ++vm.execute_depth_; }
        ~ExecuteDepthScope() {
            if (vm.execute_depth_ > 0) --vm.execute_depth_;
        }
    };

    Heap& heap_;
    InternTable& intern_table_;
    std::shared_ptr<actor::ActorSystem> actor_system_{};
    ActorSpawnHook actor_spawn_hook_{};
    LazyGlobalResolver lazy_global_resolver_{};
    [[nodiscard]] std::expected<LispVal, RuntimeError> resolve_lazy_global(std::uint32_t slot);
    FunctionResolver func_resolver_;
    std::vector<LispVal> stack_;
    std::vector<Frame> frames_;
    std::vector<LispVal> globals_;
    std::vector<WindFrame> winding_stack_;
    std::vector<LispVal> temp_roots_;
    std::vector<CatchFrame> catch_stack_;  ///< live exception handlers
    reader::lexer::Span uncaught_error_span_{};  ///< see uncaught_error_span()
    std::optional<PendingExceptionTransfer> pending_exception_transfer_;
    std::vector<LispVal> pending_unwind_thunks_;
    std::size_t pending_unwind_index_{0};
    std::vector<ExecutionSnapshot> saved_executions_;
    std::vector<TrailEntry> trail_stack_;  ///< logic-var / CLP attribute trail for backtracking
    clp::ConstraintStore constraint_store_; ///< CLP domain store (trailed alongside bindings)
    clp::RealStore real_store_;             ///< CLP(R) posted constraint log
    std::vector<LispVal> active_tapes_;    ///< Stack of active AD tapes (supports nesting)
    std::vector<LispVal> wam_x_regs_;      ///< WAM X argument/temp registers
    std::vector<LispVal> wam_y_regs_;      ///< WAM Y environment registers

    /**
     * Attributed-variable unify hooks, keyed by module symbol (InternId).
     * Value is a callable LispVal (closure or primitive) invoked as
     */
    std::unordered_map<memory::intern::InternId, LispVal> attr_unify_hooks_;

    /**
     * Keys whose attribute value is a list of re-propagator
     * thunks to be enqueued (rather than passed to a sync hook proc) when
     * a participating logic var becomes bound.  Populated via the new
     * `register-prop-attr!` builtin.
     */
    std::unordered_set<memory::intern::InternId> async_thunk_attrs_;

    /// Outer-unify FIFO of pending propagator thunks.
    std::deque<LispVal>                            prop_queue_;
    std::unordered_set<memory::heap::ObjectId>     prop_queued_set_;
    int                                            unify_depth_{0};

    OccursCheckMode occurs_check_mode_{OccursCheckMode::Always};
    bool            last_unify_cycle_error_{false};
    AadNondiffPolicy aad_nondiff_policy_{AadNondiffPolicy::Strict};

    /// Current I/O ports
    LispVal current_input_{nanbox::Nil};
    LispVal current_output_{nanbox::Nil};
    LispVal current_error_{nanbox::Nil};

    /// Current execution state (cached from top frame)
    const BytecodeFunction* current_func_{nullptr};
    uint32_t pc_{0};
    uint32_t fp_{0};
    LispVal current_closure_{0};
    std::size_t execute_depth_{0};

    std::unique_ptr<memory::gc::MarkSweepGC> gc_;
    std::size_t gc_collections_{0};  ///< GC runs, read by gc_collections()
#ifdef ETA_BENCH_COUNTERS
    std::uint64_t instructions_executed_{0};  ///< benchmark builds only
#endif

    /// Max pending finalizers to execute in one VM safe-point drain pass.
    static constexpr std::size_t kDefaultFinalizerBudget = 64;
    bool processing_finalizers_{false};

    /// Debug state (null when not debugging)
    std::unique_ptr<DebugState> debug_;
    std::vector<BreakLocation>  pending_breakpoints_;  ///< queued before set_stop_callback
    std::atomic<bool> interrupt_flag_{false};

    /**
     * When true, mutating opcodes (StoreGlobal/StoreUpval/CellSet/PatchClosureUpval)
     * refuse to execute and instead surface a SandboxViolation error.
     */
    bool sandbox_mode_{false};
    std::shared_ptr<std::atomic<bool>> alive_{std::make_shared<std::atomic<bool>>(true)};
    std::uint64_t reductions_{0};
    ExecuteSliceOptions execute_slice_options_{};
    const BytecodeFunction* active_slice_entry_{nullptr};
    bool slice_active_{false};
    std::uint64_t slice_reduction_budget_remaining_{0};
    std::optional<ExecuteSliceStatus> pending_run_loop_status_{};

    /// Suspending receive (see receive_may_suspend()).
    bool receive_may_suspend_{false};
    bool receive_suspend_requested_{false};
    std::optional<std::chrono::steady_clock::time_point> receive_deadline_{};

    void charge_reductions(std::uint64_t units = 1) noexcept;

    /**
     * The fast loop counts instructions here, a plain add; the totals, the
     * actor's atomic counter and the slice budget see them at safepoints.
     */
    std::uint64_t unaccounted_reductions_{0};

    /// Add to the totals (this VM's and the actor's) without touching the budget.
    void account_reductions(std::uint64_t units) noexcept;

    /// Move unaccounted reductions into the totals; for leaving the run loop.
    void flush_unaccounted_reductions() noexcept {
        account_reductions(std::exchange(unaccounted_reductions_, 0));
    }

    enum class Safepoint : std::uint8_t {
        Proceed,      ///< carry on with the instruction
        Leave,        ///< a status is pending or the debugger attached: leave the fast loop
        Interrupted,  ///< request_interrupt() was called
    };

    /**
     * The fast loop's checks, made before calls, returns and backward jumps:
     * charge the budget, sample for the profiler, honour an interrupt, and
     * hand over to the checked loop when a debugger attaches.
     */
    Safepoint fast_safepoint();

    /**
     * The interpreter loop. Checked (true) defends against any bytecode and
     * serves the debugger: it checks operands, slots, indices and jump
     * targets, and polls the debugger, interrupts and the budget at every
     * instruction. Fast (false) runs only functions the verifier passed and
     * polls at safepoints. Each runs while the current function suits it;
     * nullopt means hand over to the other.
     */
    template <bool Checked>
    std::expected<std::optional<ExecuteSliceStatus>, RuntimeError> run_loop_impl();

    /**
     * Drain pending heap finalizers at VM-safe points.
     * Finalizer failures are isolated so later entries still run.
     */
    void process_pending_finalizers(std::size_t budget = kDefaultFinalizerBudget);

    std::expected<ExecuteSliceStatus, RuntimeError> run_loop();
    std::expected<void, RuntimeError> handle_return(LispVal result);
    void push(LispVal val) { stack_.push_back(val); }
    LispVal pop() {
        if (stack_.empty()) [[unlikely]] {
            /**
             * run_loop checks each instruction's operand count before
             * dispatch, so reaching here means a VM bug or a missed opcode.
             * Latch the fault so run_loop aborts the instruction with
             * InvalidInstruction rather than computing with a made-up value.
             */
            stack_fault_ = true;
            return nanbox::Nil;
        }
        LispVal v = stack_.back(); stack_.pop_back(); return v;
    }

    /// Set by pop() on an empty stack; consumed by run_loop/take_stack_fault().
    bool stack_fault_{false};

    [[nodiscard]] bool take_stack_fault() noexcept {
        return std::exchange(stack_fault_, false);
    }

    void unpack_to_stack(LispVal value);

    /**
     * Unified call dispatch helper. `retry_on_block`: the call comes
     * straight from a Call/TailCall instruction, so it can be re-run by
     * rewinding pc_ (the callee is pushed back above its arguments). Only
     * such calls may suspend an actor in a receive.
     */
    std::expected<DispatchResult, RuntimeError> dispatch_callee(
        LispVal callee, uint32_t argc, bool is_tail, reader::lexer::Span call_span = {},
        bool retry_on_block = false);

    /// Type-checked heap object accessor
    template<ObjectKind Kind, typename T>
    T* try_get_as(LispVal val) {
        if (!ops::is_boxed(val) || ops::tag(val) != Tag::HeapObject) return nullptr;
        return heap_.try_get_as<Kind, T>(ops::payload(val));
    }

    template<ObjectKind Kind, typename T>
    const T* try_get_as(LispVal val) const {
        if (!ops::is_boxed(val) || ops::tag(val) != Tag::HeapObject) return nullptr;
        return heap_.try_get_as<Kind, T>(ops::payload(val));
    }

    template<ObjectKind Kind, typename T>
    std::expected<T*, RuntimeError> get_as_or_error(LispVal val, const char* msg) {
        if (auto* ptr = try_get_as<Kind, T>(val)) return ptr;
        return std::unexpected(make_type_error(msg));
    }

    void setup_frame(const BytecodeFunction* func, LispVal closure, uint32_t argc, FrameKind kind = FrameKind::Normal, LispVal extra = 0) {
        eta::runtime::prof::runtime_profiler().on_setup_frame(func);
        frames_.push_back({current_func_, pc_, fp_, current_closure_, kind, extra});
        current_func_ = func;
        current_closure_ = closure;
        fp_ = static_cast<uint32_t>(stack_.size() - argc);
        pc_ = 0;
        uint32_t needed_size = (std::max)(func->stack_size, argc);
        stack_.resize(fp_ + needed_size, Nil);
    }

    /**
     * The function of @p callee when it is a closure taking exactly @p argc
     * arguments and no rest list, the common call: such a call needs none of
     * dispatch_callee's other cases. nullptr otherwise.
     */
    const BytecodeFunction* exact_arity_closure(LispVal callee, uint32_t argc);

    /**
     * A tail call into @p func: the @p argc arguments on top of the stack
     * replace the current frame's, which @p func then runs in.
     */
    std::expected<void, RuntimeError> reuse_frame(const BytecodeFunction* func, LispVal closure,
                                                  uint32_t argc);

    void restore_frame(const Frame& f) {
        current_func_ = f.func;
        pc_ = f.pc;
        fp_ = f.fp;
        current_closure_ = f.closure;
    }

    /**
     * The frames a continuation returns through: the current sentinel and
     * those below it, then the captured frames above the captured sentinel.
     * CallCC captures every frame, the sentinel and those below it included;
     * appending all of them put the frames below the sentinel in twice, so
     * frames_ was longer than when a catch frame recorded its size, and a
     * raise caught after a continuation had been used in that catch lost
     * the caller's frame and ended the run.
     */
    void restore_continuation_frames(const std::vector<Frame>& captured) {
        std::size_t captured_from = 0;
        for (std::size_t i = captured.size(); i-- > 0;) {
            if (captured[i].kind == FrameKind::Sentinel) {
                captured_from = i + 1;
                break;
            }
        }
        for (std::size_t i = frames_.size(); i-- > 0;) {
            if (frames_[i].kind == FrameKind::Sentinel) {
                frames_.resize(i + 1);
                frames_.insert(frames_.end(),
                               captured.begin() + static_cast<std::ptrdiff_t>(captured_from),
                               captured.end());
                return;
            }
        }
        frames_ = captured;
    }

    const BytecodeFunction* resolve_function(uint32_t index) {
        if (func_resolver_) return func_resolver_(index);
        return nullptr;
    }

    static RuntimeError make_type_error(const char* msg) {
        return RuntimeError{VMError{RuntimeErrorCode::TypeError, msg}};
    }

    /// Build a proper list from `elements` in order.
    std::expected<LispVal, RuntimeError> make_list_payload(const std::vector<LispVal>& elements);

    /// Map RuntimeError variant/code to the reserved runtime.* catch tag symbol.
    std::expected<LispVal, RuntimeError> runtime_error_tag(const RuntimeError& err);

    /// Human-readable message extracted from any RuntimeError variant.
    [[nodiscard]] std::string runtime_error_message(const RuntimeError& err) const;

    /**
     * Build caught runtime payload:
     *   (runtime-error <tag> <message> <span> <stack-trace>)
     */
    std::expected<LispVal, RuntimeError> build_runtime_error_payload(
        const RuntimeError& err, LispVal tag, reader::lexer::Span span);

    /// True iff a catch frame tag should catch this runtime error tag.
    [[nodiscard]] bool runtime_catch_matches(LispVal catch_tag, LispVal specific_tag, LispVal super_tag) const;

    /// Snapshot stack trace frames at the runtime-error site.
    [[nodiscard]] std::vector<FrameInfo> capture_runtime_stack_trace(reader::lexer::Span span) const;

    /**
     * Attempt to route RuntimeError through catch frames.
     * Returns success if handled, or the original RuntimeError if uncaught.
     */
    std::expected<void, RuntimeError> do_runtime_error(const RuntimeError& err, reader::lexer::Span span);

    bool values_eqv(LispVal a, LispVal b) const;
    std::expected<void, RuntimeError> do_binary_arithmetic(OpCode op);
    std::expected<void, RuntimeError> do_numeric_compare(uint32_t arg); ///< NumCmp; arg = numeric_ops::CmpOp
    std::expected<void, RuntimeError> pack_rest_args(uint32_t argc, uint32_t required);

    /**
     * Execute a Throw: pop tag+value, find matching CatchFrame, unwind.
     * Returns error if unhandled.
     */
    std::expected<void, RuntimeError> do_throw(LispVal tag, LispVal value,
                                                reader::lexer::Span span);
    std::expected<void, RuntimeError> begin_exception_transfer(const CatchFrame& cf,
                                                               LispVal payload,
                                                               std::size_t matched_catch_index);
    std::expected<void, RuntimeError> resume_exception_transfer();
    void clear_exception_transfer() noexcept;

    /**
     * Unification helpers
     * Walk the logic-variable binding chain; return the first unbound var or non-var value.
     */
    LispVal deref(LispVal v);

    /// Occurs check: return true if logic-var lvar appears anywhere inside term.
    bool occurs_check(LispVal lvar, LispVal term);

    /**
     * Robinson unification with occurs check on both binding branches.
     * Binds variables and trails them; returns true on success.
     */
    bool unify(LispVal a, LispVal b);

    /**
     * Inner unification step.  Used recursively by `unify` for compound
     * recursion; does NOT drain the propagation queue.  External callers
     * should always call `unify`.
     */
    bool unify_internal(LispVal a, LispVal b);

    /**
     * Var-var unification: the surviving variable takes on the constraints of
     * the one bound to it.  Both write through the trail and return false on
     * failure, leaving the rollback to the caller.
     */
    bool carry_propagators(const types::LogicVar& from, LispVal to);
    bool merge_simplex_bounds(memory::heap::ObjectId from, memory::heap::ObjectId to);

    /**
     * Drain any pending propagator thunks (queue).  Called by the
     * outer `unify` exactly once after the inner step succeeds.  Returns
     * false on the first thunk that returns #f or errors; queue and dedup
     * set are left empty either way.
     */
    bool drain_propagators();

    /**
     * Deep-copy a term, replacing unbound logic variables with fresh copies.
     * Shared variables map to the same fresh copy (identity preserved).
     */
    std::expected<LispVal, RuntimeError> copy_term(LispVal term);
};

} ///< namespace eta::runtime::vm
