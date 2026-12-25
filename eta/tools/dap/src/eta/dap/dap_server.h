#pragma once
/**
 * DAP (Debug Adapter Protocol) server for eta scripts.
 * Runs as a separate process launched by the VS Code extension via DebugAdapterExecutable.
 * Communicates over stdin/stdout using Content-Length framed JSON-RPC (same as LSP).
 */

#include <filesystem>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "eta/util/json.h"

namespace eta::session { class Driver; }
namespace eta::runtime::vm { class VM; struct StopEvent; }

namespace eta::dap {

using eta::json::Value;
using eta::json::Object;
using eta::json::Array;

/**
 * One row in the DAP per-thread registry.  The registry tracks the main VM
 * (always dap_thread_id == 1) plus every actor thread spawned via
 * spawn-thread / spawn-thread-with.  Per-threadId DAP requests
 * (stackTrace, scopes, variables, continue, ...) look up their target
 * through the registry rather than going to driver_->vm() directly.
 */
struct DapThread {
    int                              dap_thread_id{0};
    std::string                      name;
    session::Driver*             driver{nullptr};   ///< owning Driver (parent for main, child for actors)
    runtime::vm::VM*                 vm{nullptr};       ///< &driver->vm()
    int                              pm_index{-1};      ///< process-manager index, or -1 for main
    bool                             is_main{false};
    bool                             alive{true};
};

class DapServer {
public:
    /// Production constructor: communicates over the process stdin/stdout.
    DapServer();

    /**
     * Testable constructor: communicates over the supplied streams.
     * Useful for unit tests that inject std::istringstream / std::ostringstream.
     */
    explicit DapServer(std::istream& in, std::ostream& out);

    ~DapServer();

    /**
     * Main loop: reads DAP requests from stdin, writes responses/events to stdout.
     * Blocks until the "disconnect" request is received or stdin closes.
     */
    void run();

    /**
     * Variable reference packing.
     *
     * Layout of the encoded integer (1-based; 0 means "not expandable"):
     *   bits  0-7  : scope (locals=0, upvalues=1, globals=2, module=3)
     *   bits  8-19 : frame index (up to 4096)
     *   bits 20-27 : dap thread id (up to 256; 0 maps to the main thread, id 1)
     *
     * The `+1` offset ensures the result is always >= 1: DAP treats
     * variablesReference == 0 as "not expandable", so frame 0 / scope 0 /
     * thread 1 (main) would silently suppress the variables request without
     * this offset.
     *
     * Compound variable references start at COMPOUND_REF_BASE which is well
     * above the maximum frame/scope encoding.
     */
    static int encode_var_ref(int frame, int scope) { return encode_var_ref(1, frame, scope); }
    static int encode_var_ref(int thread_id, int frame, int scope) {
        const int t = (thread_id == 1) ? 0 : thread_id;
        return ((t << 20) | ((frame & 0xFFF) << 8) | (scope & 0xFF)) + 1;
    }
    static int decode_var_ref_thread(int ref) {
        const int t = ((ref - 1) >> 20) & 0xFF;
        return t == 0 ? 1 : t;
    }
    static int decode_var_ref_frame(int ref) { return ((ref - 1) >> 8) & 0xFFF; }
    static int decode_var_ref_scope(int ref) { return (ref - 1) & 0xFF; }

    /**
     * Compound variable references start at this value.
     *
     * Sized large enough to leave room for ((thread<<20)|(frame<<8)|scope)+1
     * encodings of every frame/scope/threadId combination we can produce.
     */
    static constexpr int COMPOUND_REF_BASE = 1 << 28;

private:
    /// Injected I/O
    std::istream& in_;
    std::ostream& out_;

    /// State
    bool running_{true};
    int  next_seq_{1};

    /// Script to debug (set by "launch" request)
    std::filesystem::path script_path_;

    struct PendingBp {
        int line{0};
        int id{0};
        std::string condition;
        std::string hit_condition;
        std::string log_message;
        int hit_count{0};
    };
    std::unordered_map<std::string, std::vector<PendingBp>> pending_bps_;
    struct PendingFunctionBp {
        std::string name;
        int id{0};
        std::string condition;
        std::string hit_condition;
        int hit_count{0};
    };
    std::vector<PendingFunctionBp> pending_function_bps_;
    int next_bp_id_{1};  ///< monotonically increasing breakpoint ID assigned by adapter

    /// Whether to stop on first instruction (stopOnEntry)
    bool stop_on_entry_{false};

    /// Whether exception breakpoints are enabled (set via setExceptionBreakpoints)
    bool exception_breakpoints_enabled_{false};

    /// Whether "launch" has been requested (i.e., VM thread is running/should start)
    bool launched_{false};
    std::string launch_profile_{"debug"};
    Value last_launch_args_{};

    /// Command name of the request currently being dispatched (used by send_response).
    std::string current_command_;

    /// Request-cancellation bookkeeping for long-running custom requests.
    std::mutex cancel_mutex_;
    std::unordered_set<int64_t> cancelled_request_ids_;
    std::atomic<int64_t> active_heap_snapshot_request_{-1};
    std::atomic<bool> cancel_active_heap_snapshot_{false};

    /// The driver and its execution thread
    std::unique_ptr<session::Driver> driver_;
    std::thread vm_thread_;
    /// True while vm_thread_ runs the script. It does not hold vm_mutex_
    /// then, so the DAP thread may use the main VM only when it is paused.
    std::atomic<bool> script_running_{false};

    /**
     * An evaluate request that arrived while the script runs. The DAP thread
     * asks the main VM to pause; at that pause on_thread_stopped, on the VM
     * thread, evaluates it in the paused frame and resumes without telling
     * the IDE. Guarded by auto_eval_mutex_.
     */
    struct AutoEval {
        std::string expr;
        bool taken{false};   ///< the VM thread has started on it
        bool done{false};
        std::string result;
    };
    std::mutex auto_eval_mutex_;
    std::condition_variable auto_eval_cv_;
    std::shared_ptr<AutoEval> auto_eval_;
    /// The main VM has a pause requested for an AutoEval, not yet reached.
    std::atomic<bool> auto_pause_outstanding_{false};
    /// The user asked to pause the main thread: the pause is reported even if
    /// it also serves an AutoEval.
    std::atomic<bool> user_pause_requested_{false};

    /// Evaluate `expr` at the main VM's next pause; false if the script
    /// finished first. Called without vm_mutex_.
    bool evaluate_while_running(const std::string& expr, std::string& out);
    /// Run in on_thread_stopped: evaluate a waiting AutoEval on the paused main VM.
    void serve_auto_eval();
    std::mutex  vm_mutex_;    ///< guards driver_ / VM state access from DAP thread
    std::mutex  output_mutex_; ///< serialises send() calls from DAP + VM threads

    /**
     * Per-thread registry.  Always contains the main thread (id == 1) once
     * the VM has been launched; gains entries for actor threads as they
     * publish themselves through the actor runtime debug listener.
     *
     * Guarded by vm_mutex_ (already serialises driver_ access).
     */
    std::unordered_map<int, DapThread> threads_by_id_;
    std::unordered_map<runtime::vm::VM*, int> id_by_vm_;
    int next_dap_thread_id_{2};   ///< id 1 is reserved for the main VM
    static constexpr int MAIN_THREAD_ID = 1;

    /// Transport
    void send(const Value& msg);
    void send_response(const Value& id, const Value& body);
    void send_error_response(const Value& id, int code, const std::string& msg);
    void send_event(const std::string& event_name, const Value& body);

    /// Dispatch
    void dispatch(const Value& msg);

    /// DAP request handlers
    void handle_initialize(const Value& id, const Value& args);
    void handle_launch(const Value& id, const Value& args);
    void handle_set_breakpoints(const Value& id, const Value& args);
    void handle_set_function_breakpoints(const Value& id, const Value& args);
    void handle_breakpoint_locations(const Value& id, const Value& args);
    void handle_set_exception_breakpoints(const Value& id, const Value& args);
    void handle_configuration_done(const Value& id, const Value& args);
    void handle_threads(const Value& id, const Value& args);
    void handle_stack_trace(const Value& id, const Value& args);
    void handle_scopes(const Value& id, const Value& args);
    void handle_variables(const Value& id, const Value& args);
    void handle_continue(const Value& id, const Value& args);
    void handle_next(const Value& id, const Value& args);
    void handle_step_in(const Value& id, const Value& args);
    void handle_step_out(const Value& id, const Value& args);
    void handle_pause(const Value& id, const Value& args);
    void handle_evaluate(const Value& id, const Value& args);
    void handle_set_variable(const Value& id, const Value& args);
    void handle_restart(const Value& id, const Value& args);
    void handle_terminate(const Value& id, const Value& args);
    void handle_terminate_threads(const Value& id, const Value& args);
    void handle_cancel(const Value& id, const Value& args);
    void handle_completions(const Value& id, const Value& args);
    void handle_disconnect(const Value& id, const Value& args);

    /// Custom requests
    void handle_symbol_doc(const Value& id, const Value& args);
    void handle_environment(const Value& id, const Value& args);
    void handle_local_memory(const Value& id, const Value& args);
    void handle_heap_inspector(const Value& id, const Value& args);
    void handle_inspect_object(const Value& id, const Value& args);
    void handle_disassemble(const Value& id, const Value& args);
    void handle_standard_disassemble(const Value& id, const Value& args);
    void handle_child_processes(const Value& id, const Value& args);
    void start_vm_from_current_launch();

    /**
     * Helpers
     * Build a JSON heap snapshot from the paused VM. Caller must hold vm_mutex_.
     */
    struct HeapSnapshotOptions {
        bool include_kinds{true};
        bool include_roots{true};
        int64_t max_objects_scanned{250000};
        int64_t max_kind_rows{256};
        int64_t max_roots_per_category{750};
    };
    Value build_heap_snapshot(
        const HeapSnapshotOptions& opts,
        bool* out_cancelled = nullptr
    );

    /**
     * Resolve a function-breakpoint name to a concrete file/line location.
     * Caller must hold vm_mutex_.
     */
    bool resolve_function_breakpoint(
        const std::string& name,
        uint32_t& out_file_id,
        uint32_t& out_line,
        std::string* out_message = nullptr);

    /// Apply pending_bps_ to the running VM. Caller must hold vm_mutex_.
    void install_pending_breakpoints();

    /**
     * Send DAP "breakpoint" changed events for every pending breakpoint whose
     * file_id can now be resolved.  Must be called WITHOUT vm_mutex_ held.
     */
    void notify_breakpoints_verified();

    /**
     * Compound variable expansion
     * References >= COMPOUND_REF_BASE are compound value expansions (cons, vector,
     * closure) stored in compound_refs_.  Cleared on each stop event.
     */
    int next_compound_ref_{COMPOUND_REF_BASE};
    struct CompoundRef {
        uint64_t value{0};
        int      dap_thread_id{MAIN_THREAD_ID}; ///< owning thread (for heap/format lookup)
    };
    std::unordered_map<int, CompoundRef> compound_refs_;

    /// Allocate a compound variablesReference for a NaN-boxed value.
    int alloc_compound_ref(uint64_t val, int dap_thread_id = MAIN_THREAD_ID);
    /// Clear compound refs (called on each stop/continue cycle).
    void clear_compound_refs();
    /// Check if a value is a compound type that can be expanded, looked up in
    /// the heap of `drv`, the driver of the thread the value belongs to.
    static bool is_compound_value(session::Driver& drv, uint64_t val);
    /// Build a variable JSON object, assigning a compound ref if expandable.
    Value make_variable_json(session::Driver& drv, int dap_thread_id,
                             const std::string& name, uint64_t val);
    /// Expand a compound value into child variables.
    /// `start`/`count` follow the DAP `variables` paging convention:
    ///   start <= 0 and count <= 0 mean "return everything".
    Array expand_compound(session::Driver& drv, int dap_thread_id,
                          uint64_t val, int start = 0, int count = 0);

    /**
     * Resolve a paused-frame identifier lookup. Returns true if the symbol is
     * found in locals/upvalues/globals and assigns out_val.
     * Caller must hold vm_mutex_ and ensure drv.vm() is paused.
     */
    bool try_lookup_paused_name(session::Driver& drv, const std::string& expr, uint64_t& out_val);

    /**
     * Evaluate a paused breakpoint condition with the lightweight debugger
     * evaluator. Currently supports identifier lookups and boolean/integer
     * literals. On malformed input, returns false and writes out_error.
     * Caller must hold vm_mutex_ and ensure drv.vm() is paused.
     */
    bool eval_breakpoint_condition(session::Driver& drv,
                                   const std::string& condition,
                                   bool& out_truthy,
                                   std::string& out_error);

    /**
     * Parse a setVariable RHS expression into a value using the paused-frame
     * debugger evaluator. Supports identifier lookups and simple literals.
     * Caller must hold vm_mutex_ and ensure drv.vm() is paused.
     */
    bool parse_set_variable_value(session::Driver& drv,
                                  const std::string& value_text,
                                  uint64_t& out_value,
                                  std::string& out_error);

    /**
     * Evaluate hitCondition text against current hit_count.
     * Supports "<n>", "== <n>", ">= <n>", "> <n>", and "% <n>".
     * On malformed input, returns false and writes out_error.
     */
    static bool matches_hit_condition(const std::string& hit_condition,
                                      int hit_count,
                                      bool& out_match,
                                      std::string& out_error);

    /**
     * Sandbox-evaluate `expr` against the paused frame's environment.
     *
     * Uses the tree-walking `eta::runtime::vm::Sandbox` evaluator so the
     * live VM stack/frames/trail are never disturbed.
     *
     * Returns true on success and writes the formatted result to `out_str`,
     * the raw NaN-boxed value to `*out_val` (when non-null) and clears
     * `*out_error`. Returns false on parse / lookup / sandbox-violation
     * failure and writes a human-readable diagnostic to `*out_error`.
     *
     * Caller must hold vm_mutex_ and ensure drv.vm() is paused.
     */
    bool eval_in_paused_frame(session::Driver& drv,
                              int frame_idx,
                              const std::string& expr,
                              std::string& out_str,
                              uint64_t* out_val = nullptr,
                              std::string* out_error = nullptr,
                              bool* out_violation = nullptr);

    /**
     * Expand {name} placeholders in a logpoint message using paused-scope
     * identifier lookups. Unknown placeholders are preserved verbatim.
     * Caller must hold vm_mutex_ and ensure drv.vm() is paused.
     */
    std::string render_logpoint_message(session::Driver& drv, const std::string& templ);

    /// Returns true if the text looks like a simple identifier.
    static bool is_identifier_expr(const std::string& expr);

    /**
     * Derive the Eta module name (e.g. "composition", "std.io") that owns
     * the function executing in the given frame index (0 = innermost).
     * Must be called with vm_mutex_ held.
     */
    std::string current_module_from_frame(session::Driver& drv, std::size_t frame_idx);

    /**
     * Per-thread registry helpers (all require vm_mutex_).
     */
    /// Look up by dap_thread_id; returns nullptr if not registered or marked dead.
    DapThread* find_thread_locked(int dap_thread_id);
    /// Resolve "threadId" arg from a request (defaults to MAIN_THREAD_ID).
    DapThread* resolve_thread_arg_locked(const Value& args);
    /// Register the main VM (id == MAIN_THREAD_ID).  Idempotent.
    void register_main_thread_locked();
    /// Register a new actor thread; allocates a fresh dap_thread_id.
    /// Returns the assigned id.  Caller must NOT hold vm_mutex_ (we lock here).
    int  register_actor_thread(session::Driver* drv, runtime::vm::VM* vm,
                               int pm_index, std::string name);
    /// Mark an actor thread exited; emits a "thread exited" event.
    void unregister_actor_thread(runtime::vm::VM* vm);
    /// Install the per-VM stop callback for `dap_thread_id` on `vm`.
    void install_stop_callback_for(runtime::vm::VM& vm, int dap_thread_id);
    /// Install all currently-pending breakpoints on a (possibly child) VM.
    /// Caller must hold vm_mutex_.
    void install_pending_breakpoints_on_locked(session::Driver& drv);
    /// Build the JSON `Source` object for a span owned by `drv`.
    Value source_json_for(session::Driver& drv, uint32_t file_id);

    /// Stop callback dispatched per VM.
    void on_thread_stopped(int dap_thread_id, const runtime::vm::StopEvent& ev);
};

} ///< namespace eta::dap


