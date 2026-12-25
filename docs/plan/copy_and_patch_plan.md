# Plan: a copy-and-patch JIT for the bytecode VM

Status: proposed 2026-12-25. Order: after the slot table (`slot_table_plan.md`), before the WAM (`wam_extensions_plan.md`, 1.0.0). Goal for the two together: the VM benchmarks at or below CPython's times on the same machine.

Goals:

- Verified functions that run often are turned into machine code by copying precompiled pieces ("stencils", one per opcode) and patching in their operands, as CPython 3.13's JIT does. No compiler, assembler or JIT library at run time.
- The machine code keeps the interpreter's stack, frames, `pc_` and reduction counts. So it can hand over to the interpreter at any instruction, and the GC, debugger, profiler, actors and `.etac` see nothing new.
- Windows x64 and Linux x64. Off with `ETA_JIT=0`; off by itself where executable memory cannot be had.

## Why

- With `-O`, `fib(25)` takes 30.8 ms (about 125 ns a call) and the 500k-step `loop-int` 90 ms (about 180 ns a step), on the 0.5.0 VM. CPython 3.12 is about 20–25 ms and 35–50 ms there (an estimate, to be measured in step 1).
- The fast loop (`run_loop_impl<false>`, `vm.cpp`) still pays, on every instruction: the `switch`, a check for a change of function, a check for a pending status, the finalizer check, `pc_` and the reduction counter in memory, and `std::vector` push and pop on `stack_`. Machine code built from stencils pays none of these: the dispatch is gone, the operands are constants in the code, and the checks move to safepoints.
- The slot table removes the other large cost, the object lookup by id. A JIT before it would spend its time waiting on the hash map, so the slot table comes first.
- Copy-and-patch, not a JIT library: the stencils are ordinary C++ compiled by Clang at build time, so the opcode semantics are written once, in C++, and nothing is shipped but bytes. asmjit (opcodes rewritten as emitted assembly), MIR, PHP's IR and LLVM ORC (a compiler at run time, LLVM's version churn and size) were considered (2026-12-25).
- Honest expectation: CPython's own copy-and-patch JIT gained little at first, because CPython's micro-ops already do little dispatch. Eta's loop does more per instruction, so more is there to remove; 1.5–2× over the fast loop is the guess, and step 1 measures it before anything else is built.

## Design (decided here before any code)

- **What is compiled.** A function the verifier passed, after it has been called `ETA_JIT_THRESHOLD` times (default 100; 0 compiles every verified function, for tests). One machine-code body per `BytecodeFunction`, with an entry at the start and at each jump target. A function using an opcode without a stencil is not compiled; it stays in the fast loop. New opcodes (the WAM's included) therefore work at once, uncompiled.
- **Stencils.** `eta/core/src/eta/runtime/jit/stencils.cpp`: one function per opcode, using the same helpers the loop uses (`numeric_ops::try_fixnum_arith`, `vector_ops.h`, and the rest), so there is one definition of each opcode's meaning. Each ends in a `[[clang::musttail]]` call to the next stencil, a `preserve_none` function (Clang 19 or later). Operands, constants, jump targets and helper addresses are references to extern symbols that the patcher fills in ("holes"). Compiled with `-O3`, no unwind tables, no stack protector, no red zone, and the code model that allows 64-bit holes.
- **Build.** A CMake custom command compiles `stencils.cpp` with Clang for the target (x86_64-pc-windows-msvc, or x86_64-linux-gnu). A Python script, `scripts/jit_stencils.py` (the build already requires Python 3.11), reads the object file's code and relocations through `llvm-readobj --elf-output-style=JSON` / `--coff` and writes `build-*/generated/jit_stencils.h`: the bytes of each stencil and the offset and kind of each hole. CMake runs it whenever `stencils.cpp` or the script changes; nobody runs it by hand. The Windows build keeps MSVC for everything else: stencils link nothing, they call only addresses patched in, and one entry trampoline crosses from MSVC's calling convention into `preserve_none`.
- **Clang on Windows.** CMake looks for `clang` 19 or later (`C:\Program Files\LLVM\bin`, Visual Studio's own Clang). Without it, `ETA_JIT` is off with a message saying what to install. A release build requires it (`build-release.ps1` and `.sh` pass `-DETA_JIT=ON`, which fails without Clang).
- **Run time.** `jit/compiler.cpp` walks the bytecode, copies each instruction's stencil into one buffer and patches its holes. Executable memory comes from `VirtualAlloc` / `mmap`, written, then made read-execute (never writable and executable at once). If that fails (a hardened system, SELinux), the JIT turns itself off for the process and says so once on stderr.
- **State.** Values stay in `stack_`, frames in `frames_`, and `pc_` and `fp_` keep their meaning. A stencil may keep the stack base and top in registers between instructions, and stores them back before any C++ call. It reloads them afterwards, because any call may allocate, collect or grow `stack_`. The GC therefore finds every root where it does today; no stack maps are needed.
- **Leaving machine code.** Every stencil has a slow exit: store `pc_` (pointing at its own instruction) and the stack top, and return to the fast loop, which runs that instruction. That exit is taken for a non-fixnum `+` the stencil does not inline, an error, a pending status, or a debugger attaching. It is the handover that `run_loop_impl` already does between the checked and fast loops, so no state is rebuilt.
- **Safepoints.** Calls, returns and backward jumps call `fast_safepoint()` out of line, as the fast loop does now: budget, profiler, interrupts and debugger. Reductions are added once per basic block, by the block's instruction count, so counts at every safepoint equal the interpreter's exactly. Finalizers run at the first safepoint after a collection, not the first instruction. That is a change of timing: step 2 checks that nothing (tests, guardians, docs) relies on the first instruction, and it goes in the release note.
- **Calls.** `Call` / `TailCall` to a closure whose function has machine code jump to it directly after the same frame setup as `vm.h:889`. Otherwise they go through the VM as now. Returning into a caller with machine code resumes its code at the return point.
- **Debugger.** With a debugger attached, nothing runs as machine code (as today's fast loop), so breakpoints and stepping are unchanged.
- **Ownership and memory.** Machine code belongs to the `BytecodeFunction` and is freed with it. Spawn captures and function tables cross to an actor as bytes, so an actor may hold its own copies of functions; step 2 checks whether actors on one runtime share `BytecodeFunction`s, which decides whether they share code and whether freeing needs a reference count. Each `spawn-thread` driver compiles its own. Code size is reported in `scheduler-stats` and the profiler.

## 1. Trial (a hard gate: nothing else is built unless it passes)

- Python versions of the 16 `vmbench` programs in `eta/qa/bench/eta/vmbench/python/`, the same work and checksums, and a note in the bench README of how to run them. CPython 3.12 or later, on the same laptop, recorded against `vm-baseline-slot-table-O.csv` (the slot table's final measurement).
- Stencils and the build step for only the opcodes `fib` and `loop-int` use, in a branch. Measure both against the fast loop.
- Gate: at least 1.4× faster on both, and a clear path to CPython's times. If not, stop and write down why; the stencils and the script are removed.

## 2. Build and run time

- The build step, the stencil header, executable memory, the compiler, the entry trampoline and the slow exit, for Windows and Linux.
- `ETA_JIT=0` and `ETA_JIT_THRESHOLD`. `eta --version` says whether the JIT is in the build.

## 3. Opcodes

- Stencils for every opcode, in the order the benchmarks need them: locals, constants, jumps and fixnum arithmetic; then calls, tail calls and returns; then pairs, vectors, closures, upvalues and cells; then the rest (`CallCC`, `DynamicWind`, `Values`, `Apply`, exceptions) as stencils that call the loop's own helper. The WAM's opcodes (`Unify`, `DerefLogicVar`, `CopyTerm`, `UnwindTrail`) start uncompiled.

## 4. Tests

- The whole suite (`ctest`) passes with `ETA_JIT_THRESHOLD=0`, so every verified function runs as machine code, and again with `ETA_JIT=0`. This is a CTest entry of its own, as GC torture is.
- `eta_vm_difftest` gains a JIT mode: each random program run from source, `-O`, `.etac` and JIT gives the same result and output.
- Reduction counts: a test that runs a program in the fast loop and as machine code, and compares `reductions` at the end and at every safepoint.
- Slow exits: tests that force each kind (a flonum in fixnum code, an error, an interrupt, a debugger attaching mid-loop, a collection inside a call) and check the result is as without the JIT.
- Actors: the scheduler tests with the JIT on, and, if actors share code, a test that a killed actor's functions are not freed while another actor runs them.

## 5. Measurement and acceptance

- `eta_vm_bench -O` against the slot table's baseline, and the Python programs on the same machine, on mains power, nothing else running.
- Accepted when the geometric mean over `vmbench` is at or below CPython's, and no benchmark is slower than the fast loop by more than noise. Results recorded here and in the release note.
- Compile cost: time to compile the stdlib's hot functions, and code size, recorded.

## Builds

- Step 1 is one build on Windows (the branch). Steps 2 to 4 are written together and built once on Windows, then once on Linux; step 5 needs no build.

## Out of scope

- ARM64 (the stencils are written to allow it: a second target triple and relocation kinds).
- An optimising tier: type speculation, inlining, register allocation across instructions.
- Compiling functions the verifier did not pass, or while a debugger is attached.
- Caching machine code on disk or in `.etac`.

## Open questions

- The threshold, and whether loops should trigger compilation by back-edge count as well as by calls.
- Whether Windows' Control Flow Guard (if enabled in a build) needs the code buffer registered.
- Whether Visual Studio's bundled Clang is new enough to be the default on Windows, so no separate LLVM install is needed.
