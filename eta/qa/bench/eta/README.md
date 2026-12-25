# VM benchmarks

Each `vmbench/<name>.eta` is a module `vmbench.<name>` that exports `(run)`:
a fixed amount of work, about half a second on the 0.4.7 VM, returning a
checksum. `eta_vm_bench` (built from `qa/bench/src/vm_benchmark.cpp`) runs
them all.

| Benchmark | Measures |
| --------- | -------- |
| fib | non-tail calls and returns |
| loop-int | a named-let loop over fixnums |
| loop-flo | the same over flonums |
| mixed | arithmetic mixing fixnums and flonums |
| let-loop | let inside a loop (step 5 of the VM plan inlines it) |
| let-star-chain | let* chains |
| closure | closure calls with an upvalue |
| counter | set! on a captured variable |
| list | cons, car/cdr, reverse and the collection they cause |
| vector | vector-ref and vector-set! |
| deep-recursion | non-tail recursion 10000 deep |
| tail-calls | mutual tail calls |
| closure-recursion | a closure allocated at every level of a recursion |
| higher-order | map*, filter and foldl from std.collections |
| captured / uncaptured | the same loop with and without a captured, set! variable |

## Running

```
eta_vm_bench                       # every benchmark, 10 runs after 2 warm-ups
eta_vm_bench --filter loop         # only names containing "loop"
eta_vm_bench --csv before.csv      # keep the results
eta_vm_bench --baseline before.csv # compare with them
eta_vm_bench -O                    # compiled with the optimisation passes
```

For each benchmark it reports the median time, the noise (1.4826 x the median
absolute deviation, as a percentage of the median), the collections, the heap
left afterwards, and the same benchmark run inside an actor with the
difference as actor overhead. At the end: the geometric mean and the
process's peak memory.

Instructions executed and objects allocated per run are counted only in a
build configured with `-DETA_BENCH_COUNTERS=ON` (shipped builds leave it off,
so the counters cost nothing there).

With `--baseline`, a change counts only when it is larger than twice the two
runs' combined noise; anything smaller is reported as noise. A checksum that
changes is a failure. Compare builds on the same machine, idle, on mains
power.

The stdlib suite's time is reported by `eta_test` itself.

`random-normals.eta` is not a VM benchmark: it reports the normals per second
std.random gives one at a time and in bulk
(`etai --path stdlib eta/qa/bench/eta/random-normals.eta`).

`stats-column.eta` times `stats:mean` of a 10-million-row fact-table column
against the same numbers in a flonum vector, the cost of reading a column
(`etai --path stdlib eta/qa/bench/eta/stats-column.eta`).

`torch-sparse-net.eta` and `torch_sparse_net.py` time the same sparse-input
net (the one of `cookbook/ml/sparse-net.eta`, at batch 16384) in std.torch
and in PyTorch, training steps per second on the same device
(`etai --path stdlib eta/qa/bench/eta/torch-sparse-net.eta`, then
`python eta/qa/bench/eta/torch_sparse_net.py`). The aim is within 10%.
