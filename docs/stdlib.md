# Eta Standard Library Reference

Reference documentation for the modules under `stdlib/std/`. Each page lists
the module's exported symbols with short descriptions and call shapes. For
tutorials and longer examples see the [Language Guide](language_guide.md).

> **Quick-reference tables** — per-module API tables with navigation breadcrumbs
> are also available in the [Guide stdlib index](guide/stdlib/README.md).

## Conventions

- Most non-pure modules expose a colon-prefixed namespace
  (`csv:read-row`, `log:info`, `clp:domain`, ...). The colon is part of the
  symbol name; it is not a Scheme operator.
- A few modules also export bare aliases (for example `std.atom` exports both
  `atom:deref` and `deref`).
- Names ending in `!` mutate state. Names ending in `?` return a boolean.
- Functions documented with `. opts` accept a trailing key/value list.
- Modules wrap runtime built-ins prefixed `%` (for example `%csv-*`,
  `%regex-*`). Those built-ins are implementation detail and are not
  documented here.
- Every module is part of every Eta build: there are no optional build flags.

## Modules

### Core / language

- [std.core](stdlib/core.md) - Combinators, accessors, platform predicate.
- [std.collections](stdlib/collections.md) - Higher-order list and vector ops.
- [std.math](stdlib/math.md) - Constants, special functions (differentiable under `grad`), and solvers: roots, minima and integrals.
- [std.io](stdlib/io.md) - I/O conveniences and port redirection.

### Data structures

- [std.atom](stdlib/atom.md) - Atomic mutable references with CAS.
- [std.hashmap](stdlib/hashmap.md) - Hash-map helpers.
- [std.hashset](stdlib/hashset.md) - Hash-set helpers.
- [std.fact_table](stdlib/fact_table.md) - Columnar fact tables.

### Logic and constraints

- [std.logic](stdlib/logic.md) - miniKanren-style goal combinators.
- [std.prolog](stdlib/prolog.md) - Prolog text, run on the VM's unification, with proofs.
- [std.freeze](stdlib/freeze.md) - Attributed-variable combinators.
- [std.clp](stdlib/clp.md) - CLP(Z) and CLP(FD) over integers.
- [std.clpb](stdlib/clpb.md) - CLP(B) Boolean propagation.
- [std.clpr](stdlib/clpr.md) - CLP(R) over real intervals with LP/QP.
- [std.db](stdlib/db.md) - Datalog-style relations on fact tables.

### Causal inference

- [std.causal](stdlib/causal.md) - DAG operations and back-door identification.
- [std.causal.adjustment](stdlib/causal/adjustment.md) - GAC, front-door, IV.
- [std.causal.admg](stdlib/causal/admg.md) - ADMG helpers and latent projection.
- [std.causal.identify](stdlib/causal/identify.md) - ID/IDC algorithms.
- [std.causal.counterfactual](stdlib/causal/counterfactual.md) - Twin networks, ETT.
- [std.causal.mediation](stdlib/causal/mediation.md) - NDE, NIE, CDE.
- [std.causal.estimate](stdlib/causal/estimate.md) - ATE, IPW, AIPW, TMLE.
- [std.causal.cate](stdlib/causal/cate.md) - Meta-learners (S/T/X/R/DR).
- [std.causal.crossfit](stdlib/causal/crossfit.md) - Cross-fitting and DML.
- [std.causal.forest](stdlib/causal/forest.md) - Causal forests via DR scores.
- [std.causal.learn](stdlib/causal/learn.md) - Structure learning (PC, NOTEARS).
- [std.causal.policy](stdlib/causal/policy.md) - Uplift and policy values.
- [std.causal.render](stdlib/causal/render.md) - DOT, Mermaid, LaTeX rendering.
- [std.causal.transport](stdlib/causal/transport.md) - Transportability.

### Statistics and machine learning

Which module a numeric name is in:

- `std.math` takes numbers or functions and gives numbers: elementary and special functions, root finding, integration, 1-D minimisation.
- `std.random` makes random and quasi-random numbers: generators, streams, uniform, normal and integer draws, Sobol points, Brownian bridges.
- `std.stats` is about data and probability: samples, regression, tests, distributions. `stats:sample` draws from a distribution with a `std.random` generator.
- `std.aad` holds the differentiation drivers (`grad`, `check-grad`, ...); the derivatives of `std.math` functions are on the tape, so differentiating needs no other import.
- `std.torch` is tensors: anything over a whole array, on the CPU or the GPU. Its random draws can take a `std.random` generator.

- [std.stats](stdlib/stats.md) - Descriptive statistics, t-tests and OLS on sequences or fact tables; distributions, fitting, goodness-of-fit tests, rolling and exponentially weighted windows.
- [std.aad](stdlib/aad.md) - Reverse-mode AD helpers.
- [std.torch](stdlib/torch.md) - libtorch tensors, NN, optimizers over modules or free parameters, no-grad, binary data in, checkpoints PyTorch can read; on the GPU when the installer has added the CUDA libtorch.
- [std.ml.tree](stdlib/ml/tree.md) - Regression CART.
- [std.ml.forest](stdlib/ml/forest.md) - Bagged regression forests.
- [std.random](stdlib/random.md) - Random numbers that replay from a seed (Philox, xoshiro), streams for actors, bulk fills, Sobol points, Brownian bridges, secure bytes.
- [std.linalg](stdlib/linalg.md) - Dense linear algebra.

### Systems and I/O

- [std.fs](stdlib/fs.md) - Filesystem and path helpers.
- [std.os](stdlib/os.md) - Environment, argv, working directory.
- [std.process](stdlib/process.md) - Subprocess management.
- [std.time](stdlib/time.md) - Clocks, sleep, ISO-8601 formatting.
- [std.regex](stdlib/regex.md) - Regular expressions.
- [std.csv](stdlib/csv.md) - CSV reader/writer.
- [std.json](stdlib/json.md) - JSON read/write.
- [std.log](stdlib/log.md) - Structured logging.
- [std.args](stdlib/args.md) - Command-line argument parsing.
- [std.digest](stdlib/digest.md) - SHA-256 of strings and files.

### Interactive apps and charts

- [std.ui](guide/stdlib/ui.md) - Apps served from the Eta process to a browser, window or VS Code panel: layout (including grids of tiles the user moves and resizes), inputs (sliders, dials, file pickers), tables, state and events; `ui:serve` gives each visitor their own state in an actor of their own.
- [std.chart](guide/stdlib/chart.md) - GPU-rendered charts for std.ui: points, lines, areas, bands, bars, heatmaps, 3D surfaces, causal graphs.

### Concurrency and networking

- [std.actor](stdlib/actor.md) - PID/mailbox actors on a multi-core scheduler: spawn, send, selective receive, links, monitors, bounded mailboxes, process info, scheduler stats and crash reports.
- [std.actor.node](stdlib/actor-node.md) - Distributed actor nodes: multi-peer connections, named send, remote whereis, node monitors, links across nodes, per-peer send queues, reconnect and mutual TLS.
- [std.actor.agent](stdlib/actor-agent.md) - Spawn actors on other nodes through named entry points.
- [std.actor.pool](stdlib/actor-pool.md) - Worker pools over local actors, connected nodes and launched agent processes.
- [std.actor.gen_server](stdlib/actor-gen-server.md) - OTP-style server behaviour on top of `std.actor`.
- [std.actor.supervisor](stdlib/actor-supervisor.md) - Erlang-style supervisors and supervision trees (strategies, graceful shutdown, restart intensity).
- [std.actor.view](stdlib/actor-view.md) - Live std.ui views of actors: supervision tree graph, process table, event log, and trace timeline and message graph.
- [std.actor.trace](stdlib/actor-trace.md) - Trace actor events on this node: spawns, exits, links, messages, scheduling; as data for charts, or Chrome trace JSON for Perfetto.
- [std.net](stdlib/net.md) - Networking patterns over NNG.
- net.http - HTTP/HTTPS client helpers, now the eta-http package in [eta-packages](https://github.com/lewismj/eta-packages) (see its `docs/net-http.md`).
- [std.supervisor](stdlib/supervisor.md) - Compatibility shim that re-exports `std.actor.supervisor`.

### Tooling

- [std.test](stdlib/test.md) - Unit tests with TAP/JUnit reporters.
- [std.jupyter](stdlib/jupyter.md) - Notebook MIME display markers.
- [std.prof](stdlib/prof.md) - Runtime profiling sessions and reports.
