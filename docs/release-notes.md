# Release Notes

[<- Back to README](../README.md)

---

## 0.5.1 (2026-12-25)

### Fixed

- In 0.5.0, a UI page could not show a package's own elements: Maui's buttons,
  for example, said "could not be shown: Failed to fetch dynamically imported
  module". A file the page did not have (the browser's own request for
  `/favicon.ico`) got a "not found" page from nng 2.1.0, which then sent the
  same kind of page in place of every later file over that connection
  ([nng#2463](https://github.com/nanomsg/nng/issues/2463)). Eta now answers a
  missing file itself, and the files after it arrive.

## 0.5.0 (2026-12-25)

### Added

- In the debugger, an expression evaluated while the script runs is answered
  in the running code, its locals included: the debugger pauses the script at
  its next safe point, evaluates there, and lets it go on, without a "stopped"
  event. The result cannot be expanded. A script blocked in a native call or a
  `receive` for 2 seconds gives "not available"; pause it first.

- **Sumi**, a new theme and now the default, in dark and light: quiet surfaces
  without outlines, one orange for what a page is for, and its own chart colours.
  The look until now is kept as **Classic**. A menu in the header chooses
  between them, beside the dark and light button; each browser remembers both.
- `'theme` on `ui:window` also takes a theme's name: `"classic"`, or
  `"classic-light"` for both. `"dark"` and `"light"` work as before. An app that
  should keep its old look by default needs `'theme "classic"`.
- `spawn-link` and `spawn-monitor`: the link or monitor is in place before the
  new actor runs, so even one that ends at once is seen to end with its real
  reason, never `'noproc`. `spawn-monitor` returns `(pid . monitor-ref)`.
- Gen-servers under supervisors: `gen-server-run` is a server as an actor's
  body, and `gen-server-spec` makes the child spec for it.
- `gen-server-start/checked` and `gen-server-start-link/checked` give
  `(ok pid)` or `(error reason)`; `gen-server-call/checked` gives `(ok value)`,
  `(error noproc)`, `(error (down reason))` or `(error timeout)`.
- `gen-server-reply` answers a call later, from the server or any other actor;
  `gen-server-caller` gives the caller's pid.
- `supervisor-start/checked` and `supervisor-start-link/checked`; child spec
  options `'acks-start` and `'start-timeout`.
- Mailbox limits: `(set-mailbox-limit! n ['refuse|'stop])` for the calling
  actor, `(spawn thunk 'mailbox-limit n 'on-full 'stop)` before an actor runs,
  and gen-server options `'mailbox-limit` and `'on-full`. A message to a full
  mailbox is dropped; with `'refuse` the sender's `send/checked` gives
  `'mailbox-full`, with `'stop` the actor exits with reason `'mailbox-full`
  (also across nodes). EXIT and DOWN always get in. No limit is the default.
- `actor-list` gives the `process-info` of every live actor on the node,
  supervised or not, and `scheduler-stats` the scheduler's mode, threads,
  live actors, queue depths and counters.
- `std.actor.trace`: `trace-start` records what actors do (spawn, exit, link,
  unlink, send, receive, and being scheduled in and out), for chosen actors and
  kinds; `trace-stop` and `trace-events` give the events, oldest first, with
  time, pid, peer and message size, and the messages too with `'contents #t`.
  Each scheduler thread keeps its own buffer, dropping (and counting) the
  oldest when full. Off by default, at one check per event; tracing never
  makes an actor wait.
- `(crash-reports-to pid)`: `pid` gets a message `(crash-report failed-pid
  reason)` for each actor that fails with an error, as DOWN does for one it
  monitors; `(crash-reports-to pid #f)` stops. Failures are also a `crash`
  event in a trace.
- Seeing a trace: `actor:timeline` (a lane per actor: its time on a scheduler
  thread, spawns, exits, crashes and links, and messages as arrows between
  lanes) and `actor:message-graph` (who messages whom, with counts) in
  `std.actor.view`, for any std.ui app. They are built on new plain-data
  functions, `trace-timeline` and `trace-message-graph`, and a new general
  chart, `chart:timeline`, with a `'window` that scrolls as a live trace grows.
- `trace->chrome` and `trace-write-chrome` write a trace as Chrome trace JSON,
  for Perfetto (ui.perfetto.dev, in any browser) or the Firefox Profiler.
- A slow node no longer holds up the actors sending to it. Each peer has a
  queue and a writer thread; a send to another node queues the message and
  returns. When the queue holds more than `'send-queue-bytes` (default
  64 MiB), `send/checked` gives the new status `'peer-busy` and the message
  is dropped; monitors, DOWN and whereis always get through. Before, a send
  wrote to the socket itself and could wait seconds on a peer that stopped
  reading. `disconnect-node` and shutdown send what is queued first (up to
  3 s).
- Links work between nodes. `link` to an actor on another node used to
  return `#f`; now an exit other than `'normal` reaches the other side as a
  local one would (an `EXIT` message if it traps exits, otherwise it exits
  too), `unlink` removes the link on both sides, a link to an actor that is
  not running breaks with `'noproc`, and losing the node breaks every link
  to it with `'noconnection`. Nodes of this release need the same from their
  peers: they refuse a peer without it, as they do one of another release.
- `node-connect` takes `'reconnect #t`: a connection lost later is dialled
  again, after 100 ms and doubling to 30 s with jitter, until it is back;
  `disconnect-node` stops it. Each loss still gives `nodedown`, and each
  return `nodeup`.
- Nodes talk over mutual TLS: `tls+tcp://` endpoints, with node options
  `'tls-cert`, `'tls-key` and `'tls-ca` (PEM files). Each node presents its
  certificate and checks the peer's against the CA, and a connecting node
  checks that the listener's certificate names the host it dialled. TLS is
  allowed beyond loopback without `'insecure`.
- `std.torch` dtypes: `ones`, `zeros`, `randn`, `arange`, `from-list` and
  `tensor` take a dtype (`'float32`, `'int64`, `'bool` and others);
  `dtype`, `to-dtype`, `default-dtype` and `set-default-dtype!` (process-wide;
  the default is now `float32`, see Changed). `to-list` and `item` give fixnums for
  integer tensors (so `(item (argmax t))` is now `1`, not `1.0`) and booleans
  for `bool` tensors.
- `t+`, `t-`, `t*` and `t/` take a number for either argument: `(t* x 2.0)`.
- `std.torch` tensor operations: `tpow`, `tsquare`, `tremainder`,
  `floor-divide`; comparisons `t=`, `t<`, `t<=`, `t>`, `t>=` and
  `logical-and`, `logical-or`, `logical-not`, giving bool tensors; `bit-and`,
  `bit-or`, `bit-xor`, `shift-left`, `shift-right` on integer tensors;
  `where` and `tclamp` (either bound may be `#f`); indexing with
  `index-select`, `gather`, `index` and `masked-select`; `stack`, `narrow`,
  `tflatten`, `expand`, `contiguous`, `bmm`, `cumsum`, `tany`, `tall` and
  `randperm`. Element-wise operators take a number for either argument.
- Special functions. New builtins, which `grad` differentiates: `erf`,
  `erfc`, `norm-cdf`, `log1p`, `expm1`, `tanh` and `lgamma`. New in
  `std.math`: `norm-pdf`, `norm-inv`, `erf-inv`, `sinh`, `cosh`, `gamma-fn`,
  `digamma`, `beta-fn`, and the regularised incomplete gamma and beta
  functions `gamma-p`, `gamma-q` and `beta-inc`; `grad` differentiates
  `norm-inv`, `erf-inv`, `gamma-fn` and `digamma` as well. They use Boost.Math, so
  building Eta from source now needs Boost.Math (the vcpkg port
  `boost-math`) as well.
- `std.random` is native, with three generators: `'philox` (Philox4x32-10,
  the new default), `'xoshiro` (xoshiro256**) and `'minstd` (the old one).
  `(random:new seed 'stream k)` gives stream `k` of a seed, so each job or
  actor has its own numbers whichever worker runs it; `random:split` and
  `random:skip!` give non-overlapping generators and skip ahead. Bulk fills,
  `random:uniform-vector!`, `random:normal-vector!` and
  `random:integer-vector!`, take one native call, with `'antithetic`.
  Normals are by inverse CDF (`norm-inv`), or `'ziggurat`. Integers are
  exactly unbiased. Also Sobol sequences (`random:sobol`, Joe-Kuo direction
  numbers, up to 3667 dimensions, with digital shift or Owen scrambling),
  `random:brownian-bridge`, and `random:secure-bytes` from the operating
  system. `fill-uniform!` and `fill-normal!` in `std.torch` write the same
  draws into a tensor. Building from source needs Boost.Random
  (`boost-random`), which `boost-math` already brings.
- `std.stats` takes a fact table and column names: `(stats:mean trades 'pnl)`,
  `(stats:covariance trades 'pnl 'size)`, `(stats:ols-multi factors 'ret
  '(mkt smb hml))`, with columns by name (symbol or string) or index, for
  every function that takes data. Named columns key the result:
  `stats:mean-vec`, `stats:var-vec` and `stats:quantile-vec` give an alist,
  the matrices an alist of alists, and `stats:ols-multi` its coefficients,
  standard errors, t statistics and p-values keyed `intercept` and the
  predictor names. An unknown column is an error listing the table's
  columns.
- `std.stats` option `'missing`: `'error` (the default), `'skip`, or for
  covariance and correlation `'pairwise`. A missing value is `#f`, NaN or
  anything not a number.
- `stats:count`, `stats:aggregate` (grouped statistics, one row per group)
  and `stats:with-columns` (a table with columns added).
- `std.stats` distributions: `(stats:dist 'gamma 2.0 1.5)` and `stats:pdf`,
  `stats:cdf`, `stats:quantile`, `stats:dist-mean`, `stats:dist-variance`,
  `stats:sample` and `stats:sample-vector!` (with a `std.random`
  generator), for normal, lognormal, t, chi-squared, F, gamma, beta,
  exponential, Poisson, binomial, non-central t and chi-squared, skew-normal
  and multivariate normal. `stats:fit` fits one to data. Normal and lognormal
  differentiate inside `grad`, in their parameters too.
- `std.stats`: `stats:skewness`, `stats:kurtosis`, `stats:jarque-bera`,
  `stats:ks-test` (one and two samples), `stats:chi-squared-test`, and
  rolling and exponentially weighted mean, variance, standard deviation,
  covariance and correlation (`stats:rolling-*`, `stats:ewm-*`), one value
  per row.
- `std.math` solvers: `find-root` (Brent, or Newton with a derivative),
  `minimize-1d` (Brent) and `integrate` (adaptive Gauss–Kronrod, or
  tanh-sinh for end-point singularities; infinite bounds allowed). Inside
  `grad` their iterations are not recorded, and a root or minimum has the
  implicit-function derivative, so an implied volatility differentiates with
  respect to the price.
- `std.torch` training: `embedding-bag` (sum, mean or max of each bag's
  rows); `parameter` for free parameters of any shape; optimizers over a
  module or a list of tensors, with options as an association list
  (`momentum`, `betas`, `eps`, `weight-decay`) and `adamw`; `optim-lr` and
  `set-optim-lr!` for schedules; `with-no-grad`, which affects only the
  calling actor; in-place `clamp!`, `copy!`, `add!`, `mul!`, `fill!`,
  `zero!`, `normal!` and `uniform!`, which may change a parameter.
- `std.torch` data and checkpoints: `tensor-from-file` (one read, pinned
  memory when CUDA is present), `tensor-from-bytevector`, `view-dtype`,
  `to-device` with `'non-blocking`; `save-tensors` and `load-tensors` in
  PyTorch's `torch.save` format, so a `state_dict` saved by Python loads;
  `named-parameters`, `load-parameters!`, `optim-save` and `optim-load!` for
  resumable checkpoints.
- `std.torch` on the GPU. When the installer finds an NVIDIA driver it offers
  the newest CUDA build of the bundle's libtorch version that the driver
  supports (cu126, cu128 or cu130, from `nvidia-smi`'s CUDA version) from
  download.pytorch.org, 2 to 3 GB, into `~/.eta/torch`. `-Cuda` / `--cuda`
  fetch it without asking; `-CudaOnly` / `--cuda-only` run only this step,
  later or after a driver update;
  `-CudaBuild` / `--cuda-build=` choose the build; `-NoCuda` / `--no-cuda`
  skip the question; delete `~/.eta/torch` to remove it. No CUDA toolkit is
  needed. From then on,
  new tensors and modules are made on the GPU. The release bundle is
  unchanged and keeps the CPU libtorch, and the one torch sidecar runs on
  either. Without the download, or when CUDA does not start, std.torch runs
  on the CPU and prints one line saying why (nothing on a machine without an
  NVIDIA driver). `ETA_TORCH_DEVICE=cpu` keeps to the CPU; `cuda` makes every
  torch primitive an error when CUDA did not start.
- `std.torch`: `default-device` and `set-default-device!`, `cuda-synchronize`
  (for timings) and `cuda-memory` (allocated, peak, reserved, free and total
  bytes). `manual-seed` seeds every CUDA device as well.
- `std.torch`: `randn`, `randperm`, `normal!` and `uniform!` take a
  `std.random` generator as an optional last argument. The draws are made on
  the CPU and copied to the device once, so a seed gives the same numbers on
  the CPU and the GPU.
- Cookbook: `cookbook/ml/sparse-net.eta`, a sparse-input net (embedding bag,
  per-bucket layers, CReLU) trained, checkpointed and resumed, and
  `cookbook/numerics/mc-pricer.eta`, a Monte Carlo pricer on tensors with
  pseudo-random and Sobol paths and pathwise greeks checked against
  `std.aad`. `stdlib/tests/torch.test.eta` matches a sparse net's output and
  gradients to PyTorch's to 1e-6.
- Cookbook: `cookbook/numerics/mc-pool.eta`, Monte Carlo on an actor pool
  with a stream per job, comparing pseudo-random with randomised Sobol and a
  Brownian bridge; `cookbook/numerics/implied-vol.eta`, Black-Scholes greeks
  by AAD, implied volatility by `find-root` and its sensitivities through the
  solve; `cookbook/numerics/factor-desks.eta`, per-desk statistics and factor
  regressions on a fact table loaded from CSV.

### Changed

- **Packages with native code built for Eta 0.4 do not run on 0.5.0**: the
  heap they share with Eta has changed. Their `[compatibility]` range
  (`<0.5`) refuses them; use the releases built for 0.5. Do not get past that
  with `ETA_IGNORE_COMPATIBILITY=1` for such a package, which would corrupt
  memory.
- The heap and the symbol table are faster: each is used by one thread at a
  time (every actor and every `spawn-thread` worker has its own), so they
  are plain hash maps, no longer concurrent ones. Most VM benchmarks run 10
  to 38% faster, and none slower. For C++ code that embeds Eta: a `Heap` or
  `InternTable` must not be used from two threads at once, and the `Heap`
  constructor no longer takes a shard count.
- `std.stats`: NaN is a missing value, so it is an error unless
  `'missing 'skip` is given; before, it went into the sum and the result was
  NaN. `stats:ranks` and `stats:spearman`, which refused NaN with their own
  message, now do the same.
- `std.stats` functions over a fact table read only its live rows; before,
  the column functions (`stats:mean-vec`, `stats:cov-matrix`,
  `stats:ols-multi` and the rest) also read deleted ones.
- `stats:median` and `stats:summary` take a table and column as well as a
  sequence, so they take more than one argument.
- `stats:t-cdf`, `stats:t-quantile` and the t-test, regression and
  confidence-interval p-values use Boost.Math; `stats:t-quantile` was a
  bisection limited to ±1000. `stats:normal-quantile` is AS241 and gives
  `-inf.0` and `+inf.0` at 0 and 1 (was ±1e30).

- `random:new` makes a Philox generator, so a seed gives other numbers than
  in 0.4.7. `(random:new seed 'minstd)` gives the old stream exactly, normals
  and integers included. `random:state` now gives a list such as
  `(philox 1834 ...)`; `random:from-state` still takes a 0.4.7 state (an
  integer).
- `std.torch`: an error inside libtorch, such as a shape mismatch in `t+` or
  `matmul`, is now a runtime error naming the primitive
  (`torch/add: The size of tensor a ...`); before, most primitives let the
  C++ exception escape. `from-list` and `tensor` reject a list holding
  anything but numbers and booleans, which they used to skip.
- `std.torch`: `sgd` and `adam` take an optional association list of
  options, and a list of tensors as well as a module; a tensor that does not
  require grad is an error, where libtorch skipped it.
- `std.torch`: **the default dtype is `float32`** (was `float64`), as in
  PyTorch, everywhere and not only on the GPU: consumer GPUs run float64 at a
  small fraction of float32's rate, PyTorch's checkpoints are float32, and a
  default that changed with the device would make CPU and GPU runs differ.
  `(set-default-dtype! 'float64)` restores the old default for the process;
  a constructor given `'float64` is unaffected. Code that compared exact
  float64 results of default tensors needs `'float64` or a tolerance.

- nng is 2.1 (was 1.11), built with Mbed TLS 4.1 (an LTS release, supported
  to March 2029). For `std.net` users:
  - "All interfaces" is an empty host, `tcp://:5555`; `tcp://*:5555` is no
    longer accepted.
  - On Windows, `ipc://` is now a Unix domain socket at that file path; use
    `winpipe://name` for a named pipe, which is what `ipc://name` was.
    `spawn` uses `winpipe://` on Windows, so it behaves as before.
  - A received message larger than 1 GiB is refused (nng's default).
- In a `ui:tile`, a heatmap is as high as its tile, however many rows it has.
- A long path in `ui:text` goes on to a second line, a slider at the edge of a
  column keeps its whole knob, and controls in a full panel keep their height.
- An actor that has exited is gone: `process-info` gives `#f` for it, and
  monitoring it gives `DOWN` at once with reason `'noproc` (was `'error`), on
  this node or another. A `'temporary` child leaves its supervisor's list when
  it exits.
- An actor that dies of an error says why: its reason in `DOWN`, `EXIT` and
  supervisor events is `(error "message" "file:line:col")`, not `'error`, on
  this node or another. Code that tests `(eq? reason 'error)` should test
  `(and (pair? reason) (eq? (car reason) 'error))` as well.
- Crash reports go through one handler, `ActorSystem::set_crash_reporter`,
  with stderr as the default, and read
  `actor #<pid …> failed: message at file:line:col`. A killed actor is not
  reported.
- A gen-server start waits for `'init`, and the `'name` is registered before
  `'init` runs. `gen-server-start` returns `#f` when the start fails (`'init`
  returns `(stop reason)` or raises an error, the name is taken, or `'init`
  takes longer than `'timeout` ms, default 5000); before, it returned a pid
  that was about to exit. A failed linked start unlinks first, so the caller
  lives.
- The second argument of `'handle-call` is a reply handle, not the caller's
  pid: use `(gen-server-caller from)` for the pid.
- A supervisor starts its children in order, each once the one before has
  started (for children with `'acks-start`: nested supervisors and
  `gen-server-spec` servers), and `supervisor-start` returns once the tree is
  up. A child that does not start stops the start: `supervisor-start` returns
  `#f`, and the reason is `(shutdown (failed-to-start id reason))`.
- `supervisor-start-child` returns `(ok pid)` or `(error reason)`.
- An actor's exit finds its monitors by target instead of looking through
  every monitor in the process, so exits stay quick with many monitors.
- Messaging scales with cores on the pool scheduler. A send to a local actor,
  and running an actor's slice, no longer take the process-wide actor lock;
  an actor woken by a message runs on the sender's scheduler thread. On 64
  independent ping-pong pairs, 16 scheduler threads now pass 5x the messages
  of one (before: 0.6x, slower than one).
- `.etac` format 11: a module names every primitive it uses, core builtins as
  well as package primitives, and the loader links each by name, kind and
  arity. A runtime that has gained builtins, anywhere in its list, still runs
  a `.etac` compiled before them; one whose primitive is missing or has
  another arity is stale. The header no longer holds a builtin count or an
  extension hash.
  Formats 3 to 10 are not read: an `.etac` written by etac 0.4.7 or earlier
  runs the `.eta` beside it instead, so recompile them (an `.etac` with no
  source beside it fails to load).

### Fixed

- The debugger read a running script's heap from its own thread in two
  places: evaluating an expression while the script ran (which ran it on the
  script's VM at the same time), and telling whether an actor thread's value
  could be expanded (which looked in the main heap). Both now read only a
  stopped VM, or the VM's own thread.
- Every exited actor kept a small record until the program ended, and in
  thread-per-actor mode its thread as well, so a program that kept starting
  actors kept growing.
- In thread-per-actor mode (`ETA_ACTOR_SCHEDULER=thread-per-actor`) an actor
  that died of an error exited as `'normal`: monitors saw `normal`, linked
  actors were not told, and supervisors did not restart a `'transient` child.
- A supervisor child that ended before the supervisor's monitor was set up
  was reported as `'noproc`, so a `'transient` child that finished at once was
  restarted. Children are now linked and monitored before they run.
- `supervisor-start-child` could not start anything: the spec's start
  procedure cannot travel in a message. The caller now spawns a carrier actor
  that holds it and spawns the child for the supervisor, also on restarts.
- A gen-server call reference was the clock and the caller's mailbox length,
  so a late reply could answer a later call; references are now unique.

- A `ui:tile` that starts with buttons, not a panel, had its grip over them, so a
  click on the one in the middle missed it. The grip is now in the corner.

---

## 0.4.7 (2026-12-22)

### Added

- `ui:grid` and `ui:tile`: pages whose panels the user moves and resizes.
  A tile is dragged by its panel's title bar or its grip, see-through as it
  moves, while the others slide aside; its corner resizes it in whole columns
  and rows. All of it also works from the keyboard, announced to screen
  readers. Eta hears once per finished move or resize, through 'on-layout,
  with the layout as a list of (key w h). The app keeps it and passes it back
  as 'layout. A saved layout is merged with the tiles, so one saved before a
  panel was added or removed still gives a whole page. Moved tiles keep their
  elements: a zoomed chart stays zoomed. `ui:grid-layout` gives the layout a
  grid shows.

---

## 0.4.6 (2026-12-21)

### Added

- Icons `log-in`, `user` and `key` for panels and cards.
- `ui:end-page` lets a `ui:serve` app close a page with its own message and free
  its place. Before, the only way was to end the page's actor, and the visitor
  then read "The app had an error, so this page has stopped."
- `std.random`: repeatable random numbers (uniform, normal, integers, signs)
  from a seed, with states to save and carry on from.
- `ui:dial`: a number to turn or to type, a knob beside a box. Its lit ticks
  shade from the accent to the highlight as the value rises; `'live #t` sends
  values while turning. It replaces the dials Maui and eta-workbench each
  carried.
- `ui:file-picker` (with `ui:file-picker-open!`, `ui:file-picker-open?` and
  `ui:file-picker-close!`) chooses a file, several files or a folder on the
  machine running the app, by path. It shows the drives as a tree (network
  drives under Network), folders in colour with icons, and takes the arrow
  keys, Enter, Backspace and type-ahead. For apps run by the person whose
  files they are: it shows whatever the app can read.
- `fs:drives` lists the machine's drives with their kind (fixed, removable,
  cdrom, network) and label; a network drive's label is what it is connected
  to. Listing never touches a network drive, so a disconnected one cannot hang.

### Changed

- std.ui's code is in modules under `std/ui/` (base, elements, inputs, tables,
  state, render, source, run, files); `std.ui` re-exports them, so `(import std.ui)`
  is unchanged. `ui:run`'s documentation had been attached to an internal
  function and now shows for `ui:run`.

### Fixed

- A worker started with `spawn` or `spawn-thread` can reach hash maps and hash
  sets, in its captured variables or in module-level definitions. Before, the
  spawn failed with "unsupported heap object kind".
- The `std.stats` guide gave `stats:percentile`'s `p` as 0 to 100; it is 0 to 1.

---

## 0.4.5 (2026-12-20)

### Added

- `ui:serve` serves one `std.ui` app to many people, each with their own state
  and page in an actor of their own. `ui:stop` stops an app from its own code.
  See "Many users" in the `std.ui` guide.

### Fixed

- A page that closed just after sending an event could go unnoticed, so that a
  `std.ui` app did not exit when its last page closed.
- The language server knows the native functions that packages declare in their
  `eta.toml`, so it no longer reports them as undefined.
- The language server shows an error in an imported file on the `import`, with
  the file and line, rather than on an unrelated line of the open file.

---

## 0.4.4 (2026-12-17)

### Added

- `linalg:qp` solves a quadratic problem with bounds and a fixed total, such as
  a long-only portfolio with a cap, exactly and natively.
- `linalg:dot`, `linalg:axpy`, `linalg:times`, `linalg:gram` and
  `linalg:cumsum`: native vector operations.
- `stats:ranks` and `stats:spearman`, with ties sharing their mean rank.

---

## 0.4.3 (2026-12-16)

### Added

- `process:read-line` reads a line from a spawned process with an optional
  timeout, so a process that hangs no longer blocks its actor for ever.
- `ui:register-widget!` lets a package draw its own `std.ui` elements with a
  JavaScript module. See "Elements of your own" in the `std.ui` guide.

### Security

- On Windows, the `std.ui` server could be asked for any file the user can
  read, without the app's token, by anyone able to reach its port. That is
  this computer only, unless the app ran with `--ui-host`. It now serves only
  its own files.

### Changed

- Output from spawned processes is read in blocks instead of one byte at a
  time.
- `join-with` no longer copies, and keeps, every partial result, so joining
  thousands of strings is much faster and uses far less memory.
- A network socket that an actor leaves open closes when the actor exits. It
  used to stay open until the program ended.

### Fixed

- **A finished actor kept its memory until the program exited.** Its heap,
  VM and unread messages are now freed when it exits.
- A spawned process could hold another one's pipes open, so the end of a
  crashed process's output, or of its input, was not seen until the other
  process exited too. Each process now gets only its own pipes.
- On Linux and macOS, writing to a process that had exited ended Eta. It is
  now an error that can be caught.

---

## 0.4.2 (2026-12-16)

### Fixed

- **`set!` on a captured variable changed only the closure's own copy.** The
  enclosing code and other closures over the variable kept the old value, so
  `(let ((sum 0)) (for-each (lambda (x) (set! sum (+ sum x))) '(1 2 3)) sum)`
  returned 0, not 6. They now share the variable, as the guide says. Code
  that relied on the old result will behave differently. A closure passed to
  `spawn` still takes its own copy to the new actor.
- **A continuation called in tail position did too much.** After
  `(call/cc (lambda (k) (k 1)))` resumed, it also returned from the function
  it resumed in, so the rest of that function, or of the module, was
  skipped without an error.
- **A module-level call such as `((make-handler) x)` never ran.** Any form
  directly in a `module` that did not start with a symbol was dropped.
- On Linux, a spawned actor that called a builtin crashed. Native sidecars
  there ran on the host's copy of the runtime; they now have their own, as on
  Windows and macOS.
- `clp:<=` and `clp:>=` were checked only when posted, so a solution could
  break them. They now hold for as long as the variables live.
- Unifying two unbound variables lost the first one's CLP and `dif`
  constraints, and a constraint posted on a variable already unified with
  another never ran.
- `sort` in `std.collections` is stable, as documented: elements that
  compare equal keep their order.
- `eta test` reported a test file that printed no results as a pass. Such a
  file now fails, as does one that reports fewer or more results than its
  TAP plan says.
- `(define name value extra ...)` is an error. The extra forms were dropped
  silently.
- **CLP(FD) could return wrong solutions.** A constraint was not re-checked
  when another constraint narrowed one of its variables, and `clp:+`,
  `clp:plus-offset`, `clp:abs`, `clp:*`, `clp:sum` and `clp:scalar-product`
  ignored a variable with no domain. N-queens, for one, accepted every
  permutation.
- `clp:all-different` keeps a variable's domain in `fd` form instead of
  turning it into `z` when the values left are contiguous.
- With `(set-occurs-check! 'error)`, `catch` can catch the error a cyclic
  `unify` raises.
- `quotient` of two integers is an integer. It was a float when the division
  was not exact, which also lost precision above 2^53.
- Ten stdlib test files never ran their tests, because of the two faults
  above, and fifteen others did not report their results. They do now.

### Added

- `std.test`: `check-equal` and `print-checks`, for a test file that checks
  as it goes instead of building a suite.

### Changed

- `.etac` format 9, which adds the `MakeCell`, `CellRef` and `CellSet`
  instructions. Files compiled by 0.4.0 and 0.4.1 still load, but keep the
  old `set!` behaviour until they are recompiled.

---

## 0.4.1 (2026-12-15)

### Fixed

- Actors in a pool that called LightGBM (`lgbm/train!` and then
  `lgbm/eval`) failed at random, with "Callee is not a function" or
  "invalid booster or dataset", and the worker was unusable afterwards. In
  0.4.0, calls named "blocking" ran on a separate dirty thread while their
  actor was parked, and that handoff corrupted the actor. Every call now
  runs on the calling actor's own thread.
- An installed `eta` runs the `etai`, `etac`, `eta_test` and `eta_prof`
  beside it. In 0.4.0, on the machine that built the release, it ran the
  ones in the build folder instead.
- The Windows bundle includes `vcomp140.dll`, which the LightGBM package
  needs, so the Visual C++ runtime need not be installed separately.

### Changed

- No call needs to be marked as long-running. When one call holds a
  scheduler thread for longer than `ETA_ACTOR_STALL_THRESHOLD_MS` (default
  10) while other actors wait, the scheduler hands its place to a new
  thread; the long call finishes where it started. This covers every native
  call, marked or not, and replaces the dirty schedulers:
  `ETA_ACTOR_DIRTY_SCHEDULERS` and `ETA_ACTOR_DIRTY_QUEUE_LIMIT` are gone,
  and `ETA_ACTOR_MAX_STALLED_THREADS` (default 256) caps the threads handed
  off at once.
- `[native].blocking` in a package's `eta.toml` has no effect. Manifests
  that have it still load.

---

## 0.4.0 (2026-12-15)

### Breaking

- DuckDB, LightGBM and HTTP are no longer part of Eta. They moved, with
  their history, to [eta-packages](https://github.com/lewismj/eta-packages),
  where each is released on its own tag with prebuilt sidecars. The release
  bundle has no `packages/` folder, `db.duckdb`, `ml.lightgbm` and
  `net.http` no longer import without a dependency, and their cookbook
  examples (`cookbook/ml/lightgbm.eta`, `cookbook/net/`) and docs moved with
  them. Add the packages a project uses to its `eta.toml`:

  ```toml
  [dependencies]
  eta-duckdb   = { git = "https://github.com/lewismj/eta-packages", tag = "duckdb-v0.2.0",   subdir = "db/duckdb" }
  eta-lightgbm = { git = "https://github.com/lewismj/eta-packages", tag = "lightgbm-v0.2.0", subdir = "ml/lightgbm" }
  eta-http     = { git = "https://github.com/lewismj/eta-packages", tag = "http-v0.2.0",     subdir = "net/http" }
  ```

  `eta build` fetches them and their sidecars (it needs `git` and `curl`).
  Installing over an older Eta leaves its `packages/` folder, with builds for
  that older version, behind; the installers warn about it, and it should be
  deleted. The Docker actor cluster example now takes the three packages
  this way. `scripts/build_packages.*` and the bundle checkers'
  `--source-packages-dir` option are gone.
- Package primitives are no longer builtins. `eta-duckdb` and
  `eta-lightgbm` declare theirs in `[native].primitives`, and Eta's build
  used to reserve builtin slots for them. Every package's primitives are
  now extensions, so the builtin table shrank: `.etac` files compiled by an
  earlier Eta are stale and recompiled from source.
- `.etac` format 8. Each module names the extension (package) primitives
  it uses, and the loader links them by name. A `.etac` therefore no longer
  depends on which other packages the running program has, or their order.
  The extension-environment hash is not checked for format 8; format 3 to 7
  files are still read and checked as before.

### Changed

- The stdlib's native sidecars (`log`, `stats`, `torch`, `nng`, `ui`) moved
  from `packages/stdlib/native` to `stdlib/native`, in the source tree and in
  the release bundle, so the stdlib's Eta and C++ sit together. The runtime
  still looks in `packages/stdlib/native`, so an older install keeps working.
  The std.ui front end now builds into `stdlib/native/ui/web`.

### Added

- The Eta SDK, for building native sidecar packages against an installed
  release: `eta_core`, its headers and `EtaConfig.cmake` (`find_package(Eta)`,
  target `Eta::core`). It is a separate install component
  (`cmake --install <build> --component eta_sdk`) and a separate release
  asset, `eta-sdk-<version>-<platform>`, which unpacks into the Eta bundle.
- Git dependencies take `tag` or `branch` as well as `rev`, and `subdir` to
  take a package from a folder of a repository. Tags and branches are
  resolved with `git ls-remote` and pinned in `eta.lock`; `eta update`
  resolves them again. Packages from one repository share one clone.
  `eta add` takes `--tag`, `--branch` and `--subdir`.
- `url` on `[[native.targets]]`: a missing sidecar is downloaded (https
  only), checked against its `sha256` and cached. A package with no build
  for the host says so: *"eta-duckdb has no prebuilt sidecar for …"*.
- `eta.lock` version 2 (adds `native_url` and the new git source form);
  version 1 is still read.
- `ETA_CACHE_DIR` moves the package cache. `eta vendor` copies packages,
  sidecars included, instead of linking to the cache.
- `[native].blocking` in a package's `eta.toml` names its primitives that
  may hold a thread for a long time; called from an actor, they run on a
  dirty scheduler thread. `eta-lightgbm` uses it for `lgbm/train!`,
  `lgbm/predict-batch` and `lgbm/predict-contrib`, which Eta's core used to
  name.

### Fixed

- `equal?` compares pids by value. Each pid the runtime returns is a new
  object, so two copies of the same actor's pid used to compare unequal; a
  nested supervisor therefore never recognised its parent's exit and kept
  its children running when the tree was killed.
- `std.test`: a failing test (an assertion or any runtime error) is
  reported as `not ok` with its message, and the tests after it still run.
  It used to abort the file, which `eta-test` showed as a LOAD ERROR.
- Selective receive (`receive-match`) on a thread of its own (the main
  program, a test, a thread-per-actor actor) missed a message that arrived
  while it was checking the queue, and slept until its timeout with the
  message unread. The more unmatched messages were queued, the more often
  this happened.

---

## 0.3.2 (2026-12-05)

### Fixed

- `ml.lightgbm` with several actors training at once: LightGBM's thread
  count is one setting for the whole process, and building a dataset or
  predicting reset it to OpenMP's default, so other actors' boosters
  warned "num_threads changed during training" every round, resized
  their buffers and could run a round with more threads than they were
  sized for. Every call now passes one thread count: the last
  `'num-threads` a booster was created with.
- `ml.lightgbm` keeps a booster's `'verbosity` (quiet by default) when an
  actor moves to another scheduler thread; LightGBM keeps its log level
  per thread, so warnings such as "No further splits with positive gain"
  were printed.

---

## 0.3.1 (2026-12-05)

### Added

- `ml.lightgbm`: LightGBM parameters on `booster-create` as `'name value`
  pairs (`'learning-rate`, `'num-leaves`, `'min-data-in-leaf`,
  `'feature-fraction`, `'bagging-fraction`, `'lambda-l2`, `'objective
  'lambdarank`, ...; unknown names are an error); `dataset-set-group!` for
  ranking; `predict-batch`; `shap-values` (TreeSHAP); `current-iteration`;
  `'num-iteration` on `predict`, `predict-batch`, `shap-values` and `eval`;
  `eval` metrics `rmse`, `l1`, `spearman` and `ndcg@k`.

### Changed

- `ml.lightgbm`: `dataset-from-list` accepts vectors as well as lists and
  passes rows to the sidecar in one call; datasets are built with
  `feature_pre_filter=false` and LightGBM's logging off.
- `ml.lightgbm` declares its primitives, so it loads on first call from
  any program that imports it, as `db.duckdb` does (0.3.0's could not be
  imported by `eta run`).

### Fixed

- `ml.lightgbm` in spawned actors: the sidecar kept one runtime (heap)
  for every VM, so actors training at once, and the main VM after them,
  read their arguments from another VM's heap ("rows must be a proper
  list or a vector", "expected lgbm booster"). Each VM now gets its own
  binding.
- Sidecar primitives are available in spawned actors (the actor's
  builtin table counts sidecar primitives).
- `ml.lightgbm` prediction and evaluation use the configured thread
  count instead of LightGBM's default, which was up to 8x slower.
- Staging the LightGBM and HTTP sidecars no longer flattens a multi-line
  `primitives = [...]` array in their `eta.toml`.
- `eta_cli_test` clears `ETA_MODULE_PATH`, so an installed Eta on the
  machine cannot shadow the tree under test.

---

## 0.3.0 (2026-12-04)

Stdlib API changes are listed so that packages can move their
`[compatibility].eta` range on purpose.

### Breaking

- The Causal Factor Lab demo (`demo/causal-factor-lab`) is no longer
  shipped with Eta: it is now the Causal Lab, in its own repository
  ([eta-workbench](https://github.com/lewismj/eta-workbench)) with the
  Finance Workbench.
- `learn:ges` takes `'penalty-discount` (Gaussian BIC), not an alpha and a
  CI test.
- The node protocol is version 2 (length-prefixed frames, one stream per
  peer); `inproc://` endpoints are no longer accepted between nodes. Plain
  `tcp://` is loopback-only unless `'insecure` or `ETA_NODE_INSECURE=1`.
- Packages installed with Eta that declare `[native].primitives` (today
  `eta-duckdb`) reserve builtin slots, so the builtin table grew: `.etac`
  files compiled by an earlier Eta are stale and recompiled from source.
- A package whose `[compatibility].eta` range excludes the running Eta is
  refused by `eta run`, `eta test`, `eta build` and dependency resolution
  (`ETA_IGNORE_COMPATIBILITY=1` overrides).

### Added

- Distributed actors: process-unique node ids, many peers per node,
  `whereis-on` and `(send (cons name node) msg)`, liveness ticks, hash
  maps on the wire, runtime version and fingerprint checks, `'cookie-file`.
- `std.actor.agent` (`spawn-on`, node agents) and `std.actor.pool`
  (`pool:start`, including `'processes n`, `pool:submit`, `pool:poll!`,
  `pool:cancel!`, `pool:forget!`, `pool:stats`).
- `std.causal.learn`: real FCI (PAGs), GES, `learn:pcmci` and linear
  NOTEARS; PC searches both ends' neighbours for separating sets.
- `std.prolog`: Prolog text read into Eta terms and run on the VM's
  unification (cut, negation, if-then-else, findall, arithmetic),
  with proofs and Eta-defined predicates.
- `eta run` reports what it is doing before the program's first output:
  resolving the packages, then each module as it loads, with the time
  since loading began (stderr; `--quiet` hides it). `etai --progress`
  gives the same per-module report.
- `ui:source` reads each file once and finds every definition in one
  pass, keeping the result until the file changes: apps whose panels show
  many excerpts start much faster.
- `eta test` (`eta-test`) reports each test file on stderr as it starts
  and finishes, with its passed and failed counts and times, instead of
  staying silent until the whole suite is done (`--quiet` hides it).
- `string->datum` and `string->datums`: text to data through Eta's
  reader (nothing evaluated; errors give line and column).
- `learn:fci` option `'selection-bias #t`: Zhang's rules R5-R7 for
  samples selected on unobserved variables (survivorship), with `--`
  edges for dependences the selection created; checked against true
  PAGs by brute force. `'max-pds-size n` as a keyword too.
- `std.linalg` on Eigen-backed `%linalg-*` primitives (mul, solve, inverse,
  Cholesky, least squares, det, expm).
- `std.digest` (`digest:sha256`, `digest:sha256-file`) and `os:eta-version`.
- `fs:module-source-path`, `ui:input`, `ui:download`.
- `eta-duckdb`: `duckdb:query-columns`, results by column for large
  tables. Each runtime (each actor) has its own binding; connections are no
  longer closed when another runtime loads the sidecar.
- Lazy native sidecars: a package's `[native].primitives` makes its sidecar
  load on the first call, with a catchable `runtime.native-unavailable`
  error naming the package when it cannot. `eta.toml` arrays may span
  lines and end with a comma.

### Fixed

- `forest:fit-parallel` now fits its trees at once on a pool of local
  actors (`'workers n`, default 8); it was `forest:fit` under another
  name. The forest is the same as `forest:fit` gives.
- `learn:notears` does about a fifth of the work for the same graph: each
  inner solve reuses the objective at the accepted point and stops once
  the objective stops improving.
- A `catch` whose body was a call in tail position left its handler
  installed; a later uncaught error then ended the program with exit 0.
- `duckdb-upstream-version` reported v1.5.1; the package is built from
  v1.5.6.

## 2026-05-22

### Actor M8 Polish (Docs, Examples, Tooling)

Implemented the M8 cleanup pass for actor adoption:

- replaced legacy socket-mailbox cookbook actor examples with actor-native
  `std.actor` examples (message passing, worker-pool, parallel map/fib,
  Monte Carlo, scatter-gather, pub-sub, and local in-process workers);
- removed obsolete worker-only cookbook files that depended on
  `current-mailbox` workflows;
- updated `docs/cookbook/concurrency.md` and the language guide concurrency
  section to present PID/mailbox actors as the primary model, with `std.net`
  scoped to explicit transport workflows;
- refreshed the actor improvement plan wording to remove deprecation-warning
  guidance for old socket-mailbox examples and require direct replacement;
- updated editor/tooling surfaces to prioritize actor APIs in snippets and
  syntax highlighting, and expanded builtin metadata descriptions for actor
  primitives.

### Actor Scheduler M7.6 (Scale Validation + Default Cutover)

Implemented the M7.6 scheduler checkpoint:

- default actor scheduler mode is now `pool` (Driver/runtime startup);
- `thread-per-actor` remains available as an explicit fallback via
  `ETA_ACTOR_SCHEDULER=thread-per-actor`;
- added `eta/qa/test/src/actor_scheduler_scale_tests.cpp` with:
  - idle-scale validation (thread and resident-memory ceilings),
  - active ping/pong throughput with mixed monitor/link traffic,
  - opt-in soak coverage for non-PR perf lanes;
- added scheduler scale/profile environment controls:
  `ETA_ACTOR_SCALE_FULL_PROFILE`, `ETA_ACTOR_SCALE_SOAK_SECONDS`,
  `ETA_ACTOR_ACTIVE_SCALE_ACK_SLACK`, and related actor-count/timeout knobs;
- updated scheduler plan and actor/build docs with the new defaults and
  scale-gate execution notes.

## 2026-05-17

### eta-http Sidecar M4 (libcurl)

Implemented M4 for `packages/net/native/http` as package-local sidecar
integration (no core Eta runtime or bundle dependency changes required):

- added JSON convenience wrappers in `net.http`: `body-json` and `get-json`,
  and tightened `post-json` error normalization for JSON encode failures;
- expanded eta-http loopback fixture and package-local Eta smoke coverage for
  JSON GET decode and cookbook example execution;
- added cookbook networking examples:
  `cookbook/net/http-quickstart.eta`,
  `cookbook/net/rest-client.eta`,
  `cookbook/net/download-large-file.eta`,
  and `cookbook/net/README.md`;
- wired package-local smoke tests to execute these cookbook examples against
  the offline loopback fixture;
- documented the package in `docs/stdlib/net-http.md` and updated
  `docs/stdlib.md`, `docs/architecture.md`, and `docs/build.md`;
- updated cookbook integration test filtering so examples requiring package
  sidecars (`ml.lightgbm`, `net.http`) are validated in package-local suites.

## 2026-05-16

### eta-http Sidecar M2 (libcurl)

Implemented M2 for `packages/net/native/http` as a package-local sidecar
slice (no core Eta build/bundle flow changes required):

- added session/request option plumbing via
  `http/session-set-option!`, `http/session-get-option`, and
  `http/request-set-option!` for redirect, timeout, TLS, auth, proxy,
  cookie, and protocol controls;
- added request mutators for headers and bodies:
  `http/request-set-header!`,
  `http/request-set-body-bytes!`,
  `http/request-set-body-string!`,
  `http/request-set-body-file!`,
  `http/request-set-body-form!`,
  `http/request-set-body-multipart!`;
- added handle lifecycle/predicate primitives:
  `http/session-close!`, `http/session?`, `http/request?`, `http/response?`;
- added URL helper primitives:
  `http/url-encode`, `http/url-decode`, `http/url-parse`, `http/url-build`;
- expanded `net.http` Eta wrappers for M2, including session lifecycle,
  option setters/getters, body/header helpers, one-shot `post` / `post-json`,
  and URL helpers;
- expanded the loopback fixture and package-local tests for M2 coverage:
  C++ unit cases for bytes body, multipart, headers, redirects, and cookies,
  plus Eta smoke coverage for session lifecycle, `post-json`, and
  URL encode/decode;
- updated fetched-libcurl configuration to fall back to `CURL_ZLIB=OFF`
  when zlib dev headers/libs are unavailable locally, so package build
  remains deterministic on this workstation.

### eta-http Sidecar M1 (libcurl)

Implemented M1 for `packages/net/native/http` as an out-of-tree sidecar (no
core Eta rebuild path changes):

- added fetch wiring for pinned upstream libcurl (`ETA_HTTP_FETCH_UPSTREAM`)
  while keeping system-libcurl fallback;
- added native session/request/response runtime with `curl_global_init`
  lifecycle and M1 primitive surface:
  `http/version`, `http/session-new`, `http/request-new`,
  `http/request-set-url!`, `http/perform`, `http/response-status`,
  `http/response-body-bytes`, `http/response-headers`,
  `http/response-effective-url`;
- added `net.http` Eta wrappers for M1 (`make-session`, `make-request`,
  `request-set-url!`, `perform`, `status`, `body-bytes`, `body-string`,
  `headers`, `header`, `get`);
- added loopback-fixture-backed package tests for M1 (`version`, `get 200`,
  `get 404`) via `tests/fixtures/loopback_server.py`;
- aligned sidecar runtime linkage to depend on `eta_core` (in-tree target or
  prebuilt `ETA_CORE_LIBRARY`) rather than local runtime stubs;
- updated the fetched libcurl build to static-link into `eta_http` so the
  package does not depend on an external `libcurl.dll` at load time;
- updated package build scripts so `http` follows the same fetch toggle flow
  as other native sidecars.

---

## 2026-05-14

### Runtime Cleanup: Unused Prelude Compatibility Code

Removed unused runtime scaffolding that referenced the old prelude bootstrap
flow:

- removed unused `Driver::compile_prelude()` alias;
- removed unused `CompilationSession` prelude-origin storage/accessors;
- removed unused embedded-prelude loader stubs from `EtacLoader` and the
  corresponding marker-path unit test.

No behavior changes for module loading or execution paths.

---

## 2026-05-09

### Native Sidecar Runtime Rollout (NS0-NS9)

Native sidecar rollout is now implemented through NS9.

Highlights:

- Runtime sidecar loading is active in `Driver` and compiler startup:
  - package contexts load lockfile-selected sidecars for the active dependency
    closure in lockfile order,
  - non-package startup paths attempt bundled stdlib sidecar discovery under
    `packages/stdlib/native/*`.
- `.etac` freshness now includes extension-environment hash validation
  (format v6).
- Sidecar-only runtime behavior is enforced: legacy hard-linked first-party
  native builtin fallback mode is removed.
- Release/install bundle flow now preserves and validates stdlib native package
  manifest layout under `packages/stdlib/native/{log,stats,torch,nng}/eta.toml`.

Documentation updates:

- Updated [Native Sidecars](../native-sidecars/) implementation status and
  current-state/runtime notes.
- Updated [docs/guide/packages.md](guide/packages.md) with concrete sidecar
  loading behavior for `etai`, `eta_repl`, and `etac`.

---

## 2026-05-05

### Breaking: Prelude Entrypoint Removed

The standard library no longer uses a single `std.prelude` entrypoint.
`stdlib/std/prelude.eta` is removed from the shipped stdlib.

Tooling now runs source and bytecode directly without requiring prelude
auto-load behavior.

### `.etac` Module Relocation Metadata (v5)

`.etac` format is now version 5. Module metadata now records:

- function ownership ranges (`first_func_index`, `func_count`)
- owned global slots
- import bindings (`local_slot` -> provider module/export)
- export bindings (symbol -> slot)

Runtime `.etac` loading now relocates module globals by module/export
identity at load time, so independently compiled artifacts do not collide
on absolute global slot numbers.

---

## 2026-05-03 (later)

### Breaking: `std.prelude` On-Disk Layout

The standard library prelude source/bytecode artifacts now live under
`stdlib/std/`:

- `stdlib/std/prelude.eta`
- `stdlib/std/prelude.etac`

The legacy root-level layout (`stdlib/prelude.eta`,
`stdlib/prelude.etac`) is no longer resolved for `std.prelude`.

### Atom Support (`std.atom`)

Hosted-platform Phase H2 now includes Atom support: a mutable single-cell
reference with compare-and-set semantics.

Highlights:

- New runtime object kind and payload:
  - `ObjectKind::Atom`
  - `types::Atom` with atomic `LispVal` cell storage
- GC and runtime plumbing:
  - Atom cell is traced as a strong reference during mark
  - value formatter now prints atoms as `#<atom>`
  - factory helper added: `make_atom(...)`
- New core primitives:
  - `%atom-new`
  - `%atom?`
  - `%atom-deref`
  - `%atom-reset!`
  - `%atom-compare-and-set!`
  - `%atom-swap!`
- `%atom-swap!` semantics:
  - implemented as a CAS retry loop
  - supports VM callback path (`vm->call_value`) and primitive-only
    fallback when no VM context is available
  - uses external GC root frames for transient callback values during retries
- New stdlib module:
  - `std.atom` (`stdlib/std/atom.eta`)
  - collision-safe names: `atom:new`, `atom:atom?`, `atom:deref`,
    `atom:reset!`, `atom:swap!`, `atom:compare-and-set!`
  - opt-in aliases: `atom`, `atom?`, `deref`, `reset!`, `swap!`,
    `compare-and-set!`
  - note: `std.atom` is intentionally not re-exported by `std.prelude`
    due `std.core:atom?` compatibility
- New tests:
  - C++ runtime tests: `eta/qa/test/src/atom_tests.cpp`
  - stdlib tests: `stdlib/tests/atom.test.eta`

Documentation updates:

- Added [docs/guide/reference/atom.md](guide/reference/atom.md).
- Updated [docs/guide/reference/modules.md](guide/reference/modules.md)
  with `std.atom` and prelude opt-in notes.
- Updated [docs/guide/reference/README.md](guide/reference/README.md)
  reference index.
- Updated [docs/next-steps.md](next-steps.md) to mark Atom as delivered.

---

## 2026-05-03

### Packaging Plan Implementation (S0-S7)

The packaging plan in `docs/plan/eta_packaging_plan.md` is now
implemented through S7, including runtime, CLI, build, and tooling
integration.

Highlights:

- Added the package manifest/lockfile core:
  - `eta.toml` parsing/validation (`eta::package::Manifest`)
  - deterministic `eta.lock` parsing/serialization (`eta::package::Lockfile`)
  - resolver graph validation for path/git/tarball dependency specs
- Added and expanded the umbrella CLI:
  - S2 commands: `new`, `init`, `tree`, `run`
  - S6 commands: `add`, `remove`, `update`, `build`, `test`, `bench`,
    `vendor`, `install`, `clean`
- Runtime resolver integration (S3):
  - project-root `eta.toml` discovery
  - lockfile-ordered `.eta/modules/<name>-<version>/{target/release,src}`
    roots
  - per-root `.etac` before `.eta` resolution
  - strict duplicate detection via `--strict-shadows`
- `.etac` format v4 metadata + stale-artifact policy (S4; later extended to v5 relocation metadata):
  - compiler/package/dependency hash metadata in bytecode
  - deterministic freshness checks with source fallback when possible
- Precompiled prelude/stdlib delivery (S5):
  - embedded `prelude.etac` blob in runtime binaries
  - bundled stdlib `.etac` artifacts installed beside stdlib sources
  - `Driver::load_prelude()` preference order: embedded -> `.etac` -> source
- Tooling integration (S7):
  - package-aware REPL/LSP/DAP/Jupyter resolution
  - LSP `eta-manifest` / `eta-lockfile` diagnostics
  - `eta/lockfile/explain` custom LSP request
  - DAP `profile` launch support (default `debug`) and workspace-rooted resolution
- Added packaging fixtures and smoke targets:
  - `packages/example/hello-world/`
  - `cookbook/packaging/end-to-end/`
  - expanded `eta_pkg_test`, `eta_cli_test`, and integration coverage in
    `eta_core_test`

Documentation updates:

- Added stage landing notes under:
  - `docs/plan/eta_packaging_s0_baseline.md`
  - `docs/plan/eta_packaging_s1_manifest_lockfile.md`
  - `docs/plan/eta_packaging_s2_minimal_cli.md`
  - `docs/plan/eta_packaging_s3_runtime_resolver_integration.md`
  - `docs/plan/eta_packaging_s4_etac_v4_stale_policy.md`
  - `docs/plan/eta_packaging_s5_precompiled_prelude_stdlib_etac.md`
  - `docs/plan/eta_packaging_s6_dependency_workflows.md`
  - `docs/plan/eta_packaging_s7_tooling_integration.md`
- Added user packaging docs:
  - [docs/packaging.md](packaging.md)
  - [docs/guide/packages.md](guide/packages.md)
  - [docs/app/first_app.md](app/first_app.md)
  - [cookbook/packaging/end-to-end/README.md](../cookbook/packaging/end-to-end/README.md)

---

## 2026-05-02 (later)

### Causal Stack Completion (tag `v0.5.6`)

The causal roadmap landed additional implementation slices across model
backbones, heterogeneous-effect estimation, and policy evaluation.

Highlights:

- Added native regression-tree and random-forest modules:
  - `std.ml.tree`
  - `std.ml.forest`
- Added causal-forest API:
  - `std.causal.forest` (`forest:fit-causal-forest`,
    `forest:predict-cate`, `forest:local-aipw`,
    `forest:variable-importance`)
- Added cross-fitting/DML API:
  - `std.causal.crossfit` (`crossfit:dml-plr`, `crossfit:dml-irm`,
    fold/nuisance helpers, CI helpers)
- Added uplift/policy-evaluation API:
  - `std.causal.policy` (Qini/AUUC, IPW/AIPW policy value,
    ranking/diagnostic helpers)
- Added and expanded stdlib tests:
  - `stdlib/tests/ml-tree.test.eta`
  - `stdlib/tests/causal-forest.test.eta`
  - `stdlib/tests/causal-crossfit.test.eta`
  - `stdlib/tests/causal-policy.test.eta`

Documentation updates:

- Expanded [docs/guide/reference/causal.md](guide/reference/causal.md)
  with the new modules and APIs.
- Updated the portfolio/featured documentation to reflect the completed
  causal stack and workflows.

---

## 2026-05-02

### Subprocess Support (`std.process`)

Hosted-platform Phase H1 is now complete with subprocess execution and
process lifecycle control.

Highlights:

- New native builtins:
  - `%process-run`
  - `%process-spawn`
  - `%process-wait`
  - `%process-kill`
  - `%process-terminate`
  - `%process-pid`
  - `%process-alive?`
  - `%process-exit-code`
  - `%process-handle?`
  - `%process-stdin-port`
  - `%process-stdout-port`
  - `%process-stderr-port`
- `%process-run` now supports:
  - captured/inherited/null stdio modes
  - string or bytevector stdin input
  - merged stderr-to-stdout mode
  - timeout handling via `process-timeout:` errors
  - binary capture mode (`binary? #t`) returning bytevectors
- New stdlib module: `std.process`:
  - `process:run`, `process:run-string`
  - `process:spawn`, `process:wait`
  - `process:kill`, `process:terminate`
  - `process:pid`, `process:alive?`, `process:exit-code`
  - `process:handle?`
  - `process:stdin-port`, `process:stdout-port`, `process:stderr-port`
- New C++ runtime tests:
  - `eta/qa/test/src/process_primitives_tests.cpp`
- New stdlib tests:
  - `stdlib/tests/process.test.eta`
- New examples:
  - `cookbook/process/process-shellout.eta`
  - `cookbook/process/process-pipeline.eta`

Documentation updates:

- Added [docs/guide/reference/process.md](guide/reference/process.md).
- Updated [docs/guide/reference/modules.md](guide/reference/modules.md)
  with `std.process`.
- Added process cross-links in:
  - [docs/guide/reference/os.md](guide/reference/os.md)
  - [docs/guide/reference/fs.md](guide/reference/fs.md)
- Updated [docs/next-steps.md](next-steps.md) to mark subprocess as
  shipped.
- Added VS Code snippets for process import/run/spawn in
  [editors/vscode/snippets/eta.json](../editors/vscode/snippets/eta.json).

---

## 2026-04-29 (later)

### JSON (`std.json`)

The first slice of hosted-platform Phase H3 ships: a native JSON
codec implemented in-tree (`eta/core/src/eta/util/json.h`), with no
third-party dependency.

Highlights:

- New native builtins: `%json-read`, `%json-read-string`,
  `%json-write`, `%json-write-string`.
- New stdlib module `std.json` with the user-facing API:
  - `json:read` — read one JSON document from any input port.
  - `json:read-string` — parse a JSON string.
  - `json:write` — write a value as JSON to a port (defaults to
    `(current-output-port)`).
  - `json:write-string` — serialise to a string.
- Reader option `'keep-integers-exact?` (default `#f`) preserves
  integer-typed JSON numbers as fixnums; otherwise all numbers
  decode to flonums for predictable arithmetic.
- Type mapping: object → hash map, array → vector, `true`/`false` →
  `#t`/`#f`, `null` → `'()`. Decoded objects use the same `HashMap`
  runtime kind as `std.hashmap`, so all `hash-map-*` builtins apply
  without conversion.
- `std.json` is auto-imported by `std.prelude`.
- New stdlib tests in `stdlib/tests/json.test.eta` covering
  default and integer-exact decoding, port-based reads, and a
  hash-map round trip.

Documentation updates:

- New reference page [docs/guide/reference/json.md](guide/reference/json.md).
- [docs/language_guide.md](language_guide.md) — section 13
  ("I/O, Filesystem & OS") gains a JSON subsection alongside the
  filesystem / OS coverage.
- [docs/guide/reference/modules.md](guide/reference/modules.md) — new
  `std.json` module entry; prelude re-export list updated.
- [docs/next-steps.md](next-steps.md) — Phase H3 capability matrix
  flipped to "Closed" for JSON; `std.format` and `std.log` remain
  as the unfinished H3 slices.

---

## 2026-04-29

### Filesystem & OS Primitives (`std.fs`, `std.os`)

The first half of hosted-platform Phase H1 ships: native filesystem
and operating-system builtins, with thin Eta stdlib wrappers and
reference documentation. Subprocess support (`std.process`) remains
outstanding.

Highlights:

- New native builtins (registered from
  `eta/core/src/eta/runtime/os_primitives.h`):
  - **Filesystem:** `file-exists?`, `directory?`, `delete-file`,
    `make-directory`, `list-directory`, `path-join`, `path-split`,
    `path-normalize`, `temp-file`, `temp-directory`,
    `file-modification-time`, `file-size`.
  - **OS / process:** `getenv`, `setenv!`, `unsetenv!`,
    `environment-variables`, `command-line-arguments`, `exit`,
    `current-directory`, `change-directory!`.
- New stdlib modules:
  - `std.fs` — re-exports the filesystem builtins under the `fs:`
    prefix.
  - `std.os` — re-exports the process / environment builtins under
    the `os:` prefix.
- Both modules are auto-imported by `std.prelude`, so the `fs:` and
  `os:` names are available with the standard `(import std.prelude)`
  pull-in. Direct import still works for users who prefer a smaller
  surface:

  ```scheme
  (import std.fs std.os)
  ```

- `command-line-arguments` is wired through `etai` and `etac` so
  scripts can read flags passed after the source file path.
- Path values round-trip through `std::filesystem` and use the
  platform-preferred separator on output (`\` on Windows, `/`
  elsewhere).
- `temp-file` / `temp-directory` allocate unique paths under the
  system temp root and create the file/directory before returning;
  cleanup is the caller's responsibility.

Documentation updates:

- New reference pages: [docs/guide/reference/fs.md](guide/reference/fs.md)
  and [docs/guide/reference/os.md](guide/reference/os.md).
- [docs/language_guide.md](language_guide.md) — section 13
  renamed to "I/O, Filesystem & OS" with subsections covering
  `std.fs` and `std.os`.
- [docs/guide/reference/modules.md](guide/reference/modules.md) — new
  module entries for `std.fs` and `std.os`; opt-in module list
  updated.
- [docs/next-steps.md](next-steps.md) — Phase H1 capability matrix
  updated, FS + OS marked closed, subprocess called out as the
  remaining slice.

---

## 2026-04-28

### Hash Maps and Hash Sets

Eta now ships native hash-map/hash-set runtime values and builtins in the core runtime.

Highlights:

- New runtime object kinds: `HashMap` and `HashSet`, including GC traversal and sandbox equality support.
- New core builtins:
  - Hash maps: `hash-map`, `make-hash-map`, `hash-map?`, `hash-map-ref`,
    `hash-map-assoc`, `hash-map-dissoc`, `hash-map-keys`, `hash-map-values`,
    `hash-map-size`, `hash-map->list`, `list->hash-map`, `hash-map-fold`, `hash`.
  - Hash sets: `make-hash-set`, `hash-set`, `hash-set?`, `hash-set-add`,
    `hash-set-remove`, `hash-set-contains?`, `hash-set-union`,
    `hash-set-intersect`, `hash-set-diff`, `hash-set->list`, `list->hash-set`.
- Value formatting now prints `#hashmap{...}` and `#hashset{...}`.
- Jupyter rich display now includes `HashMap` HTML/JSON previews
  (`application/vnd.eta.hashmap+json`) with capped first-N rendering.
- New stdlib modules:
  - `std.hashmap`
  - `std.hashset`
- `std.db` tabled relation caches now use hash maps for status/answer lookup.
- `std.regex` adds `regex:match-groups-hash` for named-group map access.
- New stdlib tests:
  - `stdlib/tests/hashmap.test.eta`
  - `stdlib/tests/hashset.test.eta`
  - `stdlib/tests/regex.test.eta` coverage for `regex:match-groups-hash`
- New C++ runtime tests:
  - `eta/qa/test/src/hash_map_tests.cpp`

Documentation updates:

- Added [docs/guide/reference/hashmap.md](guide/reference/hashmap.md).
- Added module reference entries in
  [docs/guide/reference/modules.md](guide/reference/modules.md).

---

## 2026-04-26

### Jupyter Kernel (`eta_jupyter`)

A native xeus-based Jupyter kernel now ships alongside the existing
executables. The kernel embeds the same `Driver` used by `etai` and
`eta_repl`, so notebook cells share the language semantics — modules,
macros, AAD, libtorch, CLP, causal, actors — with no FFI hop.

**Highlights:**

- New executable `eta_jupyter` built from `eta/tools/jupyter/` against
  `xeus` + `xeus-zmq` (vendored via `cmake/FetchXeus.cmake`); listed in
  the standard `eta_all` target.
- Runtime kernelspec installation:

  ```powershell
  eta_jupyter --install --user
  eta_jupyter --install --sys-prefix
  eta_jupyter --install --prefix <path>
  ```

- Rich display MIME bundles (with `text/plain` fallback) for tensors,
  fact tables, and heap snapshots:
  `application/vnd.eta.tensor+json`,
  `application/vnd.eta.facttable+json`,
  `application/vnd.eta.heap+json`.
- `(import std.jupyter)` exposes `jupyter:table`, `jupyter:plot`, and
  `jupyter:dag` rich-display helpers used by the showcase notebooks.
- Three showcase notebooks under `cookbook/notebooks/`:
  `LanguageBasics.ipynb`, `AAD.ipynb`, `Portfolio.ipynb`.
- Docs: [docs/guide/reference/jupyter.md](guide/reference/jupyter.md).

### Documentation

- Top-level `README.md` re-pitched: notebook links surfaced under
  Featured Examples, install / REPL / VS Code / build sections folded
  into `<details>` blocks, duplicated directory trees moved to
  `docs/quickstart.md` and `docs/build.md`, doc table trimmed to top
  hits with the full index living in `docs/index.md`.
- `docs/aad.md` and `docs/examples.md` link directly to their
  notebook equivalents.

---

## 2026-04-20

### CLP(R) Convex QP Stage 6 Rollout Gate

- Added a baseline benchmark executable: `eta_qp_bench`.
- Added benchmark runner scripts:
  - `scripts/qp-benchmark.ps1`
  - `scripts/qp-benchmark.sh`
- Benchmark output now compares LP-proxy and QP solve paths for representative
  sizes (`8,16,24,32`) with:
  - objective quality (`true_qp - true_lp`)
  - runtime (`lp_ms`, `qp_ms`, `qp/lp`)
  - numerical stability (`qp_obj_drift`, `qp_weight_drift`)
- Added optional rollout gating with `--gate` to enforce parity/stability
  thresholds before enabling or promoting changes.
- Documented convex QP optimization and backend flag behavior in:
  - `docs/clp.md`
  - `docs/portfolio.md`

### Commands

Windows PowerShell:

```powershell
.\scripts\qp-benchmark.ps1 -BuildDir C:\Users\lewis\develop\eta\out\msvc-release -Gate
```

Linux/macOS:

```bash
BUILD_DIR=./out/wsl-clang-release GATE=1 ./scripts/qp-benchmark.sh
```

### Backend Default

- `ETA_CLP_QP_BACKEND` is now compiled in unconditionally in
  `eta/core/CMakeLists.txt`.

