# Plan: VM optimisation

(Note: Core of this up to 5 is done 2026-12-23)

Status: agreed, 2026-12-22, after review. Step 5 is step 3 of
[the let plan](let_optimisation_plan.md), whose steps 1 and 2 shipped in 0.4.2.

- Step 1 done 2026-12-22: `eta_vm_bench` and `qa/bench/eta/vmbench/`, the
  `ETA_BENCH_COUNTERS` build option, `eta_test --optimize` and
  `--compare-optimize` with the CTest entry `eta_stdlib_tests_opt`,
  `eta_vm_difftest` (source, -O and .etac compared), and the format 9 fixture in
  `eta/qa/test/fixtures/etac/v9/`. Baseline: geometric mean 198 ms, actor
  overhead +7.3%, noise 2-7% (one benchmark 16%).
- Step 2 done 2026-12-22: `runtime/vm/verifier.h`. The
  deserializer runs its structural part; the stack-depth analysis runs wherever
  code enters a VM (CompilationSession, EtacLoader, actor spawn), and marks
  functions `verified`. It found that `(begin)` emitted no value (an empty
  `when`/`unless` arm took a stray value from the frame); the emitter now
  pushes Nil. The run loop keeps its global bound check: an actor's globals
  grow while it runs.
- Step 3 done 2026-12-23 (geometric mean -45%, actor rows level with direct):
  `run_loop_impl<Checked>`. The
  checked loop is the old loop (unverified code, and everything while a
  debugger is attached). The fast loop runs verified code: no operand, slot,
  constant or jump-target checks, no `pc_` bound, the source span looked up
  only for calls and errors, and reductions counted in a plain counter. Budget,
  actor accounting, profiler, interrupt and debugger checks happen at
  safepoints (calls, returns, backward jumps). Finalizers: the heap keeps a
  lock-free pending count, read before every instruction in both loops, so
  finalizers still run at the first instruction after a collection. Reductions
  are still one per instruction, so counts match the checked loop exactly;
  charging per call and backward jump instead is not tried yet. Primitives do
  not yet charge in proportion to their work (as before).
- Step 4 done 2026-12-23 (geometric mean -56% against 0.4.7, -19% against
  step 3; `-O` baseline `vm-baseline-step4-O.csv`, 74.9 ms). A Call or TailCall to a closure
  taking exactly its arguments skips `dispatch_callee` (same frame setup;
  the call's reduction still counted). Opcodes IsNull, IsPair, IsEq, Not,
  VectorRef and VectorLength, emitted by `PrimitiveSpecialisation` for direct
  calls to the immutable built-ins; vector access shares `vector_ops.h` with the
  primitives. Add/Sub/Mul/Div try `numeric_ops::try_fixnum_arith` in place
  first, the integer branch `try_arith_immediate` already used. `.etac`
  format 10; formats 3 to 9 still load. Parity test:
  `stdlib/tests/vm_fast_paths.test.eta`. While testing it, a spawn-thread
  worker that outlived its Driver was found writing to the freed process
  manager (intermittent heap corruption in `eta_core_test`); fixed in
  `process_mgr.h`, whose workers now share the listener state.
- Step 5 written 2026-12-23, not yet built. `passes/let_inlining.h`, added to
  `-O` by `passes::add_optimising_passes`, now the one list of `-O` passes.
  A Call whose callee is a literal lambda with no rest parameter and exactly
  its arguments becomes a `core::Let`: the lambda's slots move up by the
  enclosing frame's slot count, its captures become their sources there, and
  nested lambdas' capture sources move with them. Inner lets first; slots are
  not shared between lets (frame size to be measured). The pipeline now
  recomputes tail marks after every pass (`tail_marks.h`, with
  `tail_marks_consistent` for tests): PrimitiveSpecialisation had left its new
  nodes in tail position marked non-tail, harmless only because no call node
  is ever made by a pass. The emitter evaluates every init, then stores them all, wrapping a
  cell variable in a new cell each run. Tests: `optimization_tests` (the
  checker: tail marks and the bytecode verifier on every run) and
  `stdlib/tests/let_inlining.test.eta`. The one-argument limit on the
  emitter's self tail-call jump is unchanged; lifting it would help loops
  like let-loop's.
  The differential tester then found a VM bug as old as continuations
  (0.4.7 has it): invoking a continuation put the frames below the sentinel
  in twice, so a later raise caught by a catch around the call/cc cut off
  the caller and the run ended silently. Plain and -O hid it by failing the
  same way; inlining changed the frame count. Fixed in
  `VM::restore_continuation_frames`; test in `vm_tests`.

## Rules

- Correctness is absolute: results, output, errors and error messages are the same with and without each change.
- Performance is judged statistically: medians of repeated runs with a noise estimate, never one run.
- Each change is its own commit and can be reverted alone. Keep the interpreter loop boring: complexity goes into the verifier, the compiler and helpers.

## 1. Measurement and differential testing

- Benchmarks in `eta/qa/bench/eta/`: fib, loop_int, loop_flo, mixed fixnum/flonum loop, let_loop, let_star_chain, closure, counter, list, vector.
- Added after review: deep non-tail calls, tail-recursive loops, recursion that allocates closures, map/filter/fold, captured versus uncaptured variables.
- Record wall time, instructions executed, allocations and collections. The instruction counter is compiled in only for benchmark builds.
- Run each inside and outside the actor system. Report each benchmark, their geometric mean, the stdlib suite, actor scheduling overhead and memory.
- `eta_test --optimize` and ctest `eta_stdlib_tests_opt`: same names, verdicts and counts in both modes.
- A grammar-aware random-program generator in `eta/qa/fuzz/`: bindings and shadowing, nested closures, `set!`, tail and non-tail calls, rest arguments, `call/cc`, `catch` and raised errors. Compare result, output and error.
- An old-format `.etac` fixture committed now, loaded and run by every later VM.

## 2. Bytecode verifier

- Today `verify_function` (bytecode_serializer.cpp) checks opcodes, constant, slot, upvalue and global indices and jump targets, and only for loaded `.etac`.
- Make it a subsystem of its own, run on all code, including code compiled in memory.
- Add stack-depth analysis: every path has enough operands, and paths that meet agree on depth.
- Only verified functions reach the fast loop; the debugger keeps a defensive loop.
- Every path must end in Return, a tail call, Throw or an unimplemented opcode, so the fast loop can drop its `pc_ < code.size()` test.

## 3. Per-instruction cost in run_loop

- Finalizers: stop locking `finalizer_mutex_` on every instruction; check after a collection and at safepoints.
- Reductions: a plain local counter per instruction; the budget check and the atomic actor accounting happen only at safepoints. Benchmark against charging per call and backward jump.
- Long straight-line code still yields; primitives that do a lot of work charge in proportion.
- The span lookup moves to the error path. The operand-count switch, the `pc_` bound and slot and index checks go, covered by step 2.
- The profiler, debugger, interrupt and pending-status checks move to safepoints.
- Safepoints: calls, returns, backward jumps, allocations that may collect, blocking operations, and primitives that call user code. The VM's state is consistent at each.

## 4. Calls

- A closure called with exactly its arity skips `dispatch_callee`, then shares the frame setup with the general path.
- Primitive opcodes in this order: `null?`, `pair?`, `eq?`, `vector-ref`, `vector-length`, `not`. Only when the global is still the built-in.
- Fixnum fast path for + - * /: check types, check overflow, operate, otherwise the general routine. Division keeps today's results for zero, negatives and remainders.

## 5. Inline let (step 3 of let_optimisation_plan.md, behind -O)

- Inline a literal lambda with no rest parameter and matching argument count, within the 16-bit slot limit.
- Evaluate every argument left to right in the outer scope, then store them all.
- Rewrite addresses by lexical scope, not by shifting slots. Test captures of outer and new locals, nested closures, `set!` on captures, shadowing, and nested candidates.
- Tail position is derived data: recompute it after every transformation; a test-build checker compares it with a fresh computation.
- Measure frame size: skip inlining where a larger frame makes a function slower.

## 6. Fused compare and branch

- One conditional-branch opcode with a comparison mode, not an opcode per combination. Kept only if it pays on its own benchmark.

## 7. Fewer instructions

- Constant `if` removal, comparison folding, `begin` flattening, dead-code removal, repeated until nothing changes.
- Remove LoadLocal/StoreLocal pairs and redundant stack operations; keep temporaries on the stack.
- Folding only removes what is known safe to remove: a constant expression is not the same as one with no effects or errors.

## Acceptance

- A step is kept when its target benchmarks improve, the geometric mean and the stdlib suite do not regress beyond noise, and memory does not grow.
- New opcodes (steps 4 and 6) mean a new `.etac` format version; the fixture of every format the loader still reads must load and run. (2026-12-24: format 11 links core builtins by name, as format 8 did for extension primitives, and drops formats 3 to 10, so the step 1 format 9 fixture was replaced by a format 11 one in `eta/qa/test/fixtures/etac/v11/`. Builtins may now be added anywhere in the list.)
