# Plan: a slot table for the heap, and no Boost in any header

Status: proposed 2026-12-24, revised after review the same day. Order (decided 2026-12-25): step 2 ships in 0.5.0; the rest comes after the eta-packages, Maui and workbench updates that follow 0.5.0, and before the copy-and-patch JIT (`copy_and_patch_plan.md`) and the WAM (1.0.0). It must come before the JIT, which would otherwise spend its time in the lookup, and before the WAM: the WAM allocates on the ordinary Eta heap (`wam_extensions_plan.md`), so it should be built and measured on the heap it will ship with.

Goals:

- An object lookup becomes an array index, not a search of a sharded concurrent hash map.
- No Boost header in any Eta header: heap, intern table and hashing use our own code. Boost.Math, Boost.Random and Boost.Test stay, each private to its own `.cpp` files or the tests.

## Why

- Every heap access (closure call, primitive call, vector-ref, a generator) goes through `Heap::try_get`: shard choice, hash, probe and synchronisation in a `boost::concurrent_flat_map` (`memory/heap.cpp:429`). About four per loop step; a loop step costs ~150 ns. CPython's ~34 ns is motivation only, not a measure of lookup cost: dispatch, calls and allocation differ too.
- Nothing needs the concurrency: an actor's heap is touched by one thread at a time (`actor/scheduler.h:24`), messages cross as bytes (`actor/mailbox.h`), and the GC is stop-the-world on the heap's own thread (`mark_sweep_gc.h:178`).
- `heap.h` and `intern_table.h` include `concurrent_flat_map`, so about 114 core files, every sidecar and every SDK package compile it, and the SDK's CMake config must find Boost for package authors.
- Decided: no threaded GC. Per-actor heaps collect independently (Erlang's model); long pauses on one large heap, if they appear, get an incremental or generational collector on one thread. A slot table suits parallel marking anyway (index ranges).

## 1. Audit and baseline (a hard gate: no synchronisation is removed until it is done)

- Ownership belongs to the heap, not to a thread: work stealing and stall handoff move an actor between worker threads, so a heap is single-threaded at any instant but its thread changes.
- Debug-build ownership check: `heap.acquire_ownership()` when a worker takes an actor, `release_ownership()` when it gives it back; any access without ownership, or a second simultaneous owner, asserts. Off in release.
- List every path that may touch a heap off its owner, and prove it single-threaded or make it post to the owner: main runtime and REPL, UI server and nng callbacks, sidecars and builtins shared across runtimes, finalizers and guardians (including re-entry), `with_entry` / `for_each_entry` callers, runtime destruction and shutdown. Results recorded here. TSan passing is supporting evidence, not proof: it only sees paths the tests run.
- Results of the cross-thread audit (2026-12-25, by reading the code):
  - Every actor has its own heap and intern table: scheduler actors in `SpawnedActorState` (`driver.cpp`), `spawn-thread` workers in their own `Driver` (`session_actor_runtime.cpp`). Shared builtins are dynamic: `rt.heap()` is the heap of the VM running on the calling thread; the template heap is used only to register them.
  - Moving an actor between workers is ordered by the run queue's lock and the actor's `state_mutex`, and only one worker runs it at a time, so a plain map is safe across the move.
  - Messages, spawn captures and function tables cross as bytes, rebuilt in the receiver's heap. The UI server, nng transport, profiler sampler, process I/O threads, Jupyter interrupt pump and the actor system's own threads touch no heap. The memory code starts no threads.
  - Freeing: a kill during a slice leaves retirement to the slice (decided under `state_mutex`); shutdown joins every scheduler thread, stalled ones included, before `processes_.clear()` frees the remaining heaps.
  - The debugger reads a paused VM's heap from its own thread; the VM thread waits on `debug_cv_`, so the mutex orders the accesses. Two exceptions, fixed 2026-12-25 with step 2: `is_compound_value` probes the main driver's heap for every thread's values (the wrong heap for a child, and a race if the main VM is running), and `evaluate` on a VM that is not paused calls `run_source` on the main driver while `vm_thread_` may still be running the script (a race on the whole VM, not only the map). Now `is_compound_value` takes the thread's driver, and `evaluate` while the script runs (`script_running_`) asks the main VM to pause and is answered by the VM thread itself at that pause, in the paused frame, after which the VM resumes without a "stopped" event (test `async_evaluate_while_running_pauses_unseen`).
  - The comment in `primitive_runtime.h` about a primitive the VM "runs on another thread" describes the dirty dispatch that 0.4.1 removed (`3acc7118`); nothing does that now. Comment corrected.
- Identity audit: everything that uses an ObjectId beyond lookup. Printing `#<... id>` (snapshot tests), `eq?` and `eqv?` hash tables, ordering by id, ids used as allocation order, profiler, debugger and trace output, the `.etac` writer and the message serialiser.
- Compile-time baseline: a clean `build-release`, and one primitive file compiled alone, with times recorded.
- Performance baseline, as in step 6.

## 2. Single-threaded map (a measured, reversible milestone)

Written 2026-12-25, for 0.5.0, before the rest of step 1 (the ownership check, the identity audit and the compile-time baseline wait for the slot table): `Heap` has one `objects_` map and plain counters, and the shard count is gone from its constructor; `InternTable` has one map for string to id and a vector for id to string (ids are dense from 0); `ConsPool` takes the id counter by plain reference. The pin, finalizer and guardian tables keep their mutexes: they are off the hot path. No `with_entry` or `for_each_entry` callback allocates: GC marking sets a flag, the sweep collects ids and frees them after the walk, the debugger and Jupyter only count. Every test that uses several threads gives each its own heap. Built and measured the same day: eta_vm_bench -O was 10 to 38% faster in 21 of 32 rows and slower in none (a +45% tail-calls actor row came back -18 to -20% on three reruns). The two intern table tests that interned from 8 threads into one table were deleted: they tested the thread safety removed here.

- One `boost::unordered_flat_map<ObjectId, HeapEntry>` per heap, the same for the intern table; shards, `visit` and per-shard stats go, counters become plain integers.
- Lifetimes: `try_get` copies the `HeapEntry` out and objects are allocated separately, so a rehash moves no object. `with_entry` hands out a reference inside a callback: check no callback allocates (which could rehash), or make it copy.
- Its own commit, benchmarked; kept if it pays, whatever step 4 does. It separates the cost of synchronisation from the cost of hashing.

## 3. Slot-table design (written here before any code)

- Encoding: one nanbox tag (`HeapObject`) covers every heap object and the kind lives in the slot's header, so the 47-bit payload is all index and generation. Proposed: 28 bits of index (268M slots a heap) and 19 of generation (524k incarnations a slot); fixed here after the audit.
- The cons pool today takes ranges from the same id counter. Decide: cons cells as slots of the same table (one id space, no namespace bit), or a second table with a namespace bit taken from the index. (How do we decide?)
- Slot states: live, finalizing, free, retired. A slot goes back on the free list only after its finalizer and destructor have finished; a slot whose generation wraps is retired, never reused.
- Free-list order: LIFO keeps recently used memory hot but spends one slot's generations fastest; FIFO spreads them. Measure both under a sustained allocate-and-collect load.
- Chunks: power-of-two size, so a lookup is a shift, a mask and one extra pointer load. Invariants: slots never move; the chunk directory may move and nothing keeps pointers into it; iteration and marking skip free and retired slots and never read free-slot storage as an entry.
- What a generation protects, and what it does not: it stops a stale id reaching a different object in the same heap. It does not catch an id used in the wrong heap, or a raw `HeapEntry*` kept after its slot is freed. Ids never cross a runtime: messages and `.etac` describe objects (with serialisation-local numbering for sharing and cycles), never heap ids. A debug-build heap tag can check the wrong-heap case.
- Hashing by the full id (index and generation) stays valid, never by the index alone. `eq?` semantics do not change; id order is not a public guarantee.

## 4. Slot table

- Implement step 3's design for the heap; the intern table becomes a vector indexed by symbol id, with a map only from string to id.
- The sweep walks the table; `for_each_entry` and `with_entry` become loops and direct access. `next_id` goes; step 1's identity findings are changed.
- `boost::hash_combine` and `hash_range` become our own (std::hash plus a combine) in `intern_table.h` and `bytecode_serializer.cpp`. After this no Eta header includes Boost; the SDK config stops requiring it.

## 5. Tests

- Full ctest, the stdlib suite, `ETA_GC_TORTURE=1`, the TSan CI job, the fuzzers, `eta_vm_diff_test`.
- New: a stale id after reuse is rejected, for an object of the same kind and of a different kind; generations wrap and the slot is retired; a growing table keeps old slot pointers valid; allocation inside a `with_entry` callback is safe; finalization never sees a reused slot; cyclic and shared graphs survive collection and serialisation; an id from another heap is rejected (debug); a long allocate-and-collect run keeps retired slots acceptable.
- Ownership: an actor migrating between worker threads does not assert; the same actor scheduled twice at once does (debug).

## 6. Measurement and acceptance

- Three levels: a lookup microbenchmark (hot object, large working set, missing id, allocate and free, lookup with kind check); VM benchmarks (`eta_vm_bench`: primitive and closure calls, vector access, a generator loop, cons-heavy, allocation- and GC-heavy); real programs (`random-normals.eta`, the stdlib suite, a workbench run).
- Record ns per operation or wall time, instructions and cycles and cache misses where available, peak memory, GC time and frequency, table capacity, live and retired slots. Repeat runs enough to separate change from noise.
- A heap that grows to millions of objects and shrinks to thousands: the sweep cost of a sparse table. Chunk occupancy bitmaps or releasing empty chunks are left for later, if this shows a need.
- Kept when the VM benchmarks improve beyond noise, the stdlib suite does not regress, and GC behaviour does not get worse. Memory is judged by workload: a small increase that buys a large speedup is acceptable.
- Compile time recorded again against step 1's baseline.

## Out of scope

- Pointers in the nanbox payload (faster still, but loses stale-id detection and touches the GC, serialisation and every caller); reconsider after step 6's numbers.
- A threaded, incremental or generational GC.
- Removing Boost.Math, Boost.Random or Boost.Test (each compiled once or in tests only).
