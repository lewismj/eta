# Next Steps


- (Minor) We have a mechanism for incorporating external libraries into Eta at runtime.
   To support this, there is a generic `NativeObject` heap kind type. Some `stdlib` packages still define their own
   native object kinds; those should be replaced with `NativeObject`.

- Use of HiGHS - keep the built-in solvers and add a package for the HiGHS linear programming solver.

- Concurrency, GC & Performance Trade-offs
  Garbage collection: as in Erlang, each actor has its own heap (with its own intern table and VM), and messages are copied between heaps. A collection is mark-sweep and pauses only the actor whose heap it is, never the others; a large heap still gives that actor a long pause, since there is no incremental or generational collector yet.
  Interpreter Loop Overhead: Uses traditional switch-case bytecode dispatch without computed gotos (direct threading) or JIT compilation for CPU-bound numerical loops.

Is this a problem, given they are part of the standard library? (As opposed to side-car libs like duckdb etc.)
- Heavy Build Dependencies: Strong link-time coupling to heavy C++ dependencies (Libtorch, Boost, Eigen, NNG) increases build times and distribution footprint.
