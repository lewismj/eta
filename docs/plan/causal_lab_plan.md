# Causal Lab Plan

[Back to README](../../README.md) ·
[Stdlib Reference](../stdlib.md) ·
[Architecture](../architecture.md) ·
[Network message passing](../guide/reference/network-message-passing.md) ·
[HiGHS plan](HiGHS_package_plan.md)

> **Status.** Proposed. Turns `demo/causal-factor-lab` (one causal story,
> simulated data, one machine) into a generic **Causal Lab**: any graph,
> real data, honest uncertainty, and computation spread across actors on
> this machine, other hosts and, later, the cloud.
>
> **The Causal Lab is a separate product.** It is an ordinary Eta package
> that depends on Eta only through released versions
> (`[compatibility] eta = ">=0.3, <0.4"`), and it moves to its own
> repository as soon as it stands up (section 1). Eta's repository keeps
> the runtime, the stdlib and the methods; the lab's repository keeps the
> app.
>
> The plan has two tracks. **Track A (distributed actors)** is runtime
> and stdlib work in the Eta repository and goes first: the lab's heavy
> work only scales once a pool can span processes and hosts, and several
> of the gaps below are runtime bugs or missing pieces, not app work.
> **Track B (the lab)** de-hardcodes the app and adds the data path, in
> the lab's own repository. B's early phases do not depend on A and can
> run alongside it.

---

## 0) Where we are

### The lab

`demo/causal-factor-lab` (~5.7k lines of Eta) has a generic core and a
finance story wired through it.

Generic already: the graph model and its edits (`model/graph.eta`), the
linear SCM (`model/scm.eta`), path analysis and proofs (`model/paths.eta`),
identification via `std.causal` (`model/identify.eta`), PC
(`model/discovery.eta`), the Markov equivalence class with CLP(B)
(`model/equivalence.eta`), the actor pool (`app/pool.eta`) and wire-safe,
deterministic, seeded jobs (`model/jobs.eta`).

Hardcoded:

| Where | What |
|---|---|
| `model/presets.eta` | Scenarios are Eta code: node ids, positions, weights, stories |
| `tabs/logic.eta:61-77` | Background knowledge refers to `"ret"`, `"illiq"`, `"distress"`, ... |
| `model/panel.eta` | Regime shift assumes "confounders into X"; Fama-MacBeth assumes stocks and returns |
| `model/zoo.eta`, `tabs/zoo.eta` | Specification zoo and deflated Sharpe ratio are finance panels |
| `model/scm.eta` | Every mechanism is linear-Gaussian; "truth" is the closed form A[Y][X] |
| Data | None: everything is simulated from the graph |
| `docs/*/*.md` | ⓘ texts talk about value, illiquidity, returns |
| `model/linalg.eta` | Dense linear algebra written in Eta (vectors of vectors) |

### The actor runtime

More of distribution exists than the guide says
(`docs/guide/reference/network-message-passing.md` still lists the name
registry as missing; it is in `core_primitives_actor.cpp:909-977`).

Works today:
- Local actors: `spawn`, `send`, `receive`, links, monitors, `exit`,
  `kill`, `register`/`whereis`, `gen_server`, supervisors.
- PIDs are node-qualified (`Pid.node_id`); `ActorSystem::send` routes a
  non-local PID over `NodeTransport` (`actor_system.cpp:231-270`).
- Node handshake with a cookie and feature flags; remote monitors and
  remote `down` signals; `monitor-node`, `nodes`, `disconnect-node`.

Gaps, in order of how badly they block a distributed pool:

| # | Gap | Evidence | Effect |
|---|---|---|---|
| G1 | **Node ids are per-process counters** | `allocate_local_node_id` (`actor_system.cpp:1611`) starts at 1 in every process | Two real processes are both node 1: a remote PID looks local and is delivered to the wrong mailbox. In-process tests (`actor_runtime_tests.cpp`, two `ActorSystem`s in one process: ids 1 and 2) hide it. |
| G2 | **One peer per node** | `NodeTransport::Impl` holds a single `connection_` (`node_transport.cpp:995`) | A coordinator cannot hold N workers; a worker cannot talk to two peers. |
| G3 | **No remote name lookup** | `whereis` is local only | A node that has just connected has no PID to send to. There is no bootstrap. |
| G4 | **No remote spawn** | `%actor-spawn` takes a local closure | Workers must be started by hand and find each other somehow. |
| G5 | **No version check beyond feature flags** | Hello carries name, id, cookie, flags | Two nodes on different code can exchange jobs and quietly disagree. |
| G6 | **Cookie is the only auth; plaintext TCP** | Hello frame | Fine on localhost, not acceptable across a network. |
| G7 | **Hash maps do not cross the wire** | Wire format: booleans, numbers, chars, strings, symbols, pairs, vectors, bytevectors | Every app hand-writes `graph->wire` / `wire->graph`. |
| G8 | Liveness of an idle peer | Not verified | A half-open TCP connection may never raise `nodedown`; to be confirmed and, if so, fixed with heartbeats. |
| G9 | Pool is app code | `demo/causal-factor-lab/src/app/pool.eta` | Every app re-implements dispatch, retries, progress and stats. |

---

## 1) Separation: the lab in its own repository

### The boundary

| Lives in the Eta repository | Lives in the Causal Lab repository |
|---|---|
| Runtime, actors, node transport (Track A) | The app: tabs, state, project editor |
| `std.actor.pool` (A5), node agent (A3) | Job tables (what the lab farms out) |
| `std.causal` methods: identification, estimation, FCI, GES, time-series discovery (B6) | Glue that applies them to a project |
| Native linear algebra (B8), `std.ui`, `std.chart`, `std.json`, `std.csv` | Simulation of projects (SCM, panel) built on them |
| HiGHS package, when it comes | Finance plugin, other plugins |
| Packaging, `[compatibility]` enforcement (E1) | Project library (`projects/*.json`), ⓘ documents |

The rule for deciding: **a method or a mechanism belongs in Eta; a
screen, a story or a workflow belongs in the lab.** If a second app would
want it, it goes in Eta. Anything that crosses the line is added to Eta
first, released, and only then used by the lab.

### What the lab may depend on

- Only modules an installed Eta provides (`std.*`, bundled packages) and
  its own sources. No relative path that leaves the package root, no
  `--path stdlib`, no reading Eta's `docs/`.
- Only behaviour documented for the Eta versions in its range. Things
  the lab needs that Eta lacks are listed in E below and gate the lab's
  minimum version.
- Optional features degrade, never fail: if the running Eta has no node
  agent, the pool is local only; if a method is missing, its panel says
  which Eta version adds it. The factor lab's pool already falls back
  like this when actors cannot be spawned.

### Coupling the factor lab has today

| Where | Coupling | Fix |
|---|---|---|
| `src/app/resources.eta:27` | Looks for itself under `demo/causal-factor-lab`, `..`, `../..` | Package root from the package system, nothing else |
| `src/app/resources.eta:36-52` | Finds Eta's stdlib sources at `<lab>/../../stdlib`, `ETA_MODULE_PATH`, `./stdlib` | `module-source-path` (E2) |
| `src/causal_factor_lab.eta:31` | Run instructions use `etai --path stdlib` from the repo root | `eta run` only |
| `eta.toml` | `eta = ">=0.6, <0.8"`: no released Eta (v0.2.1) satisfies it, unnoticed because the range is not checked (E1) | Real range, enforced |
| *Under the hood* tab | Browses `std/*.eta` from the repo checkout | Browses whatever `module-source-path` returns for the installed Eta |

### E. Eta-side prerequisites for separation

Small items, in the Eta repository, that the lab's first standalone
release needs:

- **E1. Enforce `[compatibility].eta`.** Today `manifest.cpp` parses and
  validates the range but nothing compares it with the running version
  (no use of `compatibility_eta` outside `manifest.cpp`). `eta run`,
  `eta test`, `eta build` and dependency resolution must refuse a
  package whose range excludes the running Eta, with a message naming
  both. Make the version the CLI reports (git describe, falling back to
  `CMAKE_PROJECT_VERSION`, currently `0.1.0` and out of step with tags)
  agree with the release tag, since that is what ranges are compared to.
  Fix the ranges in `demo/*/eta.toml` and the cookbook at the same time.
- **E2. `(module-source-path 'std.causal)`.** Returns the source file the
  module loader would use, or `#f` (for example, bytecode-only installs).
  Removes every guess about where stdlib lives.
- **E3. `ui:download`** (text, filename, MIME type) in `std.ui`, for saving
  projects and reports from the browser. `ui:file-button` covers loading
  (1 MB cap).
- **E4. An installable Eta for CI.** Release archives (Windows, Linux,
  macOS) with the CLI and stdlib, at a stable URL per tag, so the lab's
  CI can install a pinned Eta without building it. Confirm what
  `dist/` and the release workflow already produce.
- **E5. Release notes list stdlib API changes**, so the lab can raise
  its range on purpose.

### How the move happens

1. **Incubate in this repository**, at `demo/causal-lab`, but follow the
   separation rules from the first commit. It is a plain package, like
   every demo: not in CMake, `ALL` or `install`.
2. **Separability check**, a script (`scripts/check-separable.*`) that
   copies the package to an empty temporary directory and runs
   `eta test` and a headless start against an installed Eta, with no
   Eta checkout in reach. It fails on any reference outside the package.
   Run it before every lab change in this repository.
3. **Split** once B1 (projects) works and the check passes:
   `git filter-repo --subdirectory-filter demo/causal-lab` (or
   `git subtree split`) into the new repository, preserving history.
   Remove `demo/causal-lab` here and link to the new repository from
   `demo/README.md`.
4. **The lab repository** is an Eta workspace:
   ```
   causal-lab/
     eta.toml              # workspace
     packages/
       causal-lab/         # the app
       causal-lab-finance/ # finance plugin: backtest, zoo, deflated Sharpe
     projects/             # project library (JSON)
     docs/                 # ⓘ documents, guide
     .github/workflows/ci.yml   # install pinned Eta (E4), eta test, separable start
   ```
   Its README says which Eta versions it supports and how to install one.
5. **After the split**, the lab's CI runs against the oldest and the
   newest Eta in its range. Eta's CI may run the lab's tests as a
   downstream check (non-blocking) to catch stdlib breakage early.

### Versioning

The lab's minimum Eta version moves only when the lab starts using a
feature, and each move is tied to an Eta release:

| Lab release | Needs | Eta range (indicative) |
|---|---|---|
| 0.1: generic, local | E1-E3, hash-map wire (A2) | `>=0.3, <0.4` |
| 0.2: distributed pool | A1, A3, A5, A6.1 | `>=0.4, <0.5` |
| 0.3: real data, FCI/GES | B6 in `std.causal`, native linear algebra (B8) | `>=0.5, <0.6` |
| 0.4: across hosts | A4 (TLS, version handshake), A6.2 | `>=0.6, <0.7` |

Upper bounds exclude the next minor version until Eta reaches 1.0, since
stdlib APIs can still change between minors.

---

## Track A: distributed actors

Design rule: **code moves as package versions, work moves as data.**
Nothing ever ships a closure between hosts. A job is `(kind args)` in
wire-safe terms, run by a named handler that both sides have because
they run the same package at the same lock hash. The lab's jobs already
satisfy this (`model/jobs.eta`); the plan makes it the platform contract.

> **Implementation status (2026-12-02): A1, A2, A3, A5, A6.1 and A7 docs
> implemented; A4 partly. Not yet built or run.**
>
> | Step | State | Where | Differs from the plan |
> |---|---|---|---|
> | A1.1 node ids | done | `actor_system.cpp` `allocate_local_node_id` | Random 46-bit (fits an immediate fixnum); `ActorSystem(NodeIdForTesting)` for tests. |
> | A1.2 multi-peer | done | `node_transport.cpp` (rewritten on nng streams), `node_protocol.h` | Protocol v2: length-prefixed frames on one stream per peer; `inproc://` no longer accepted (tests use `tcp://127.0.0.1:0`). |
> | A1.3 remote whereis, named send | done | `whereis-on`, `(send (cons name node) msg)` | |
> | A1.4 liveness | done | Tick frames; down after 4 silent ticks | |
> | A1.5 cross-process test | done | `actor_distribution_tests.cpp` (etai child: whereis, send, kill, DOWN + nodedown); stdlib agent/pool tests launch etai when `ETA_ETAI` is set | The full three-node mesh test is in-process. |
> | A2 hash-map wire | done | `wire_format.h` tags 15/16, `hash_table_ops.h` | Binary format only (the text format is not used between nodes). No packed f64 vectors: a flonum is 9 bytes, so the saving is ~11%. |
> | A3 agent, `spawn-on` | done | `std.actor.agent` | Agent is an Eta module (`agent:main`, run as `etai worker.eta -- --name ...`) serving an explicit entry table, not an `etai --node` flag that loads a package. |
> | A4 version, cookie | partly | Runtime release + fingerprint checked; `'cookie-file`; plain tcp loopback-only unless `'insecure`/`ETA_NODE_INSECURE` | **TLS not done**: nng is built with `NNG_ENABLE_TLS=OFF`; enabling it needs mbedTLS, a dependency to vet first. Fingerprint is caller-supplied (no automatic `eta.lock` hash yet). |
> | A5 `std.actor.pool` | done | `std.actor.pool` | Handler procedure rather than a module job table; no in-process fallback (callers fall back themselves). |
> | A6.1 local processes | done | `pool:start 'processes n 'script f` | A6.2-4 (SSH, containers, cloud) not started. |
> | A7 docs | done | `docs/guide/stdlib/actor-{node,agent,pool}.md`, `docs/guide/reference/node-protocol.md` (decision record), cookbook `distributed-pool.eta` | Lab *Under the hood* wiring is Track B. |
>
> Found on the way and fixed: a `catch` whose body was a call in tail
> position compiled to a tail call, leaving the catch frame installed;
> any later uncaught error then ended the program silently with exit 0
> (which could hide failing Eta tests). Fix in `semantics/ir_visitor.h`,
> tests in `eval_tests.cpp`.

### A1. Correct multi-node runtime (C++)

1. **Process-unique node ids (G1).** Make the node id a random 64-bit value
   from the OS entropy source at `ActorSystem` construction (never 0).
   Reject a handshake whose remote id equals the local id, or equals an
   already connected node's id (`HandshakeStatus::Incompatible`, reason
   `DuplicateNodeId`). Node names stay human labels; routing uses ids.
2. **Multiple peers (G2).** Replace `connection_` with
   `std::unordered_map<node_id, std::shared_ptr<ConnectionState>>` plus a
   name → id index. One nng socket per peer connection (`PAIR1`), one
   receive thread per connection or one poller over all of them. `listen`
   accepts any number of connections; `connect` adds one;
   `disconnect_node` and node-down remove one. `route_to_node` becomes a
   map lookup.
3. **Remote name lookup (G3).** New frames `WhereisRequest(name, ref)` /
   `WhereisReply(ref, pid | none)`. Eta surface:
   - `(whereis-on node name)` returns a PID or `#f`, with a timeout;
   - `(send (cons name node) msg)` resolves then sends (Erlang's
     `{Name, Node} ! Msg`).
4. **Liveness (G8).** First confirm with a test that kills a peer's
   network without closing the socket. If `nodedown` never arrives, add
   a tick frame every T seconds and declare the peer down after 4T of
   silence. Configured by `ETA_NODE_TICK_MS`.
5. **Tests that cross a process boundary.** A QA test that launches two
   `etai` processes (listen, connect, send both ways, monitor, kill one,
   observe `down`). This test would have caught G1. Keep the in-process
   tests for speed.

Acceptance: three `etai` processes on one machine form a full mesh; each
can `whereis-on` a registered process on the others, send to it, monitor
it, and see `down` within 2T when its process is killed.

### A2. Wire format: hash maps (G7)

Add a hash-map tag to the binary wire format (key/value pairs, keys
restricted to serialisable values) and to the text format. Bump the
handshake feature flags (`kFeatureHashMapWire`) so an old node refuses
rather than misreads. This removes `graph->wire` from apps and lets jobs
carry the lab's natural data.

Floating-point vectors: confirm the binary format sends f64 vectors as
raw 8-byte values, not per-element tagged values. If it does not, add a
packed `f64vector` encoding: covariance matrices and data columns
dominate the lab's traffic.

### A3. Node agent and remote spawn (G4)

`etai --node NAME --listen ENDPOINT --cookie-file PATH [--package DIR]`
starts a **node agent**: it loads the package, registers a
`node_agent` gen_server, and waits.

Remote spawn takes an entry point, not a closure:

```scheme
(spawn-on node 'model.jobs 'worker-loop (list worker-id))
;; => remote PID, linked or monitored as the caller asks
```

The agent checks that the module is loaded (or loadable from the
package), calls the function in a fresh actor, and replies with the PID.
Unknown module or function: an error reply, never an evaluation of
received code. `spawn-on` with a local node falls through to `spawn`, so
callers do not branch.

### A4. Version and security (G5, G6)

- **Version.** The hello frame carries the Eta runtime version and,
  when a package is loaded, the `eta.lock` content hash. A mismatch is
  `Incompatible` with a reason that names both values. Override flag for
  development only.
- **Cookie.** From `ETA_COOKIE` or `--cookie-file` (permission-checked),
  never from source. The cookbook example that hardcodes
  `"eta-dev-cookie"` is fine as an example but the guide must say so.
- **Transport security.** Enable nng's `tls+tcp://` transport with
  mutual TLS (each node has a certificate, both sides verify against a
  configured CA). Plain `tcp://` stays allowed for `127.0.0.1`/`::1`
  only, unless `ETA_NODE_INSECURE=1`. The cookie stays as a second
  factor for which cluster a node belongs to.

### A5. `std.actor.pool`: the pool as a library (G9)

Promote `app/pool.eta` into stdlib, generalised:

```scheme
(define p (pool:start 'handlers 'model.jobs        ; module exporting the job table
                      'local 6                     ; local actors
                      'nodes '("eta@w1" "eta@w2")   ; agents to spawn workers on
                      'per-node 8))
(pool:submit p 'months (list graph seed from to) 'on-done f 'on-progress g)
(pool:map p 'specs batches)                         ; ordered results
(pool:stats p)                                      ; per worker and node: jobs, time, failures
(pool:stop p)
```

Behaviour:
- Workers are spawned with `spawn-on`; the pool monitors each. On
  `down` (worker or node) its in-flight jobs go back on the queue,
  bounded by a retry count per job.
- Jobs are pure and seeded by the submitter, so a retried or duplicated
  job gives the same answer. The pool may run a straggler twice and keep
  the first result.
- Dispatch is pull-based (a worker asks for the next job), which gives
  backpressure and load balancing for free across fast and slow hosts.
- Polling API (`pool:poll!`) for UI loops, plus blocking `pool:await`.
- Falls back to in-process execution when actors are unavailable, as the
  lab's pool does today.
- Nodes can join a running pool (`pool:add-node!`); a joining node's
  version is checked by A4.

### A6. Provisioning

In order, each a thin layer on A3:
1. **Local processes.** `pool:start ... 'processes 4` launches node agents
   as child processes on this host. This removes the GIL-like single-VM
   limits and is the default when more than one VM is wanted.
2. **SSH.** A launcher that starts an agent on a named host over SSH,
   with the package copied or already present at the same lock hash.
3. **Containers.** An image whose entrypoint is the node agent; the
   coordinator gets endpoints from configuration.
4. **Cloud (later).** A provider module (Kubernetes Job or a batch
   service) that starts N containers and returns their endpoints. Out of
   scope until 1-3 are used in anger.

### A7. Observability and docs

- `pool:stats` and `nodes` feed the lab's *Under the hood* tab: nodes,
  their workers, jobs done, time, retries, and up/down events.
- Update `network-message-passing.md` (registry exists; distributed
  section describing ids, mesh, lookup, `spawn-on`, TLS), and ADR 0002
  for the distributed node protocol (frames, handshake, versioning).
- Cookbook: `distributed-pool.eta` (two local agents, a Monte Carlo job
  table, one agent killed mid-run, results still complete and identical).

### Track A order and size

| Step | Depends on | Rough size |
|---|---|---|
| A1.1 node ids | - | small |
| A1.5 cross-process test | - | small; do it first, it should fail today |
| A1.2 multi-peer | A1.1 | medium (transport refactor) |
| A1.3 remote whereis | A1.2 | small |
| A1.4 liveness | A1.2 | small, if needed |
| A2 hash-map wire | - | small-medium |
| A3 node agent, `spawn-on` | A1 | medium |
| A4 version, cookie, TLS | A1.2 | medium (TLS config is the bulk) |
| A5 `std.actor.pool` | A3 (local-only version can start earlier) | medium |
| A6 provisioning 1-2 | A3, A4 | medium |
| A6 3-4 | A6 1-2 | later |

---

## Track B: the generic Causal Lab

Track B is the lab's own work. It starts in `demo/causal-lab` under the
separation rules of section 1 and moves to the lab's repository after B1.
Items marked **(Eta)** are done in the Eta repository and released
before the lab uses them.

### B0. New package, shared core

- Create `demo/causal-lab` as a separable Eta package (section 1):
  own `README`, `LICENSE`, `eta.toml` with a real, enforced range, and the
  separability check passing from the first commit.
- `causal-factor-lab` stays in this repository, unchanged, as Eta's
  showcase until the lab can load the value-premium story as a project
  with the finance plugin. It then becomes that project plus plugin in
  the lab's repository, and `demo/causal-factor-lab` is removed here.
- Copy the generic model code (`graph`, `scm`, `paths`, `identify`,
  `equivalence`, `discovery`, `rng`, `jobs`) into the new package.
  Library-grade pieces (graph edits with cycle checks, linear SCM moments,
  path proofs) are proposed to `std.causal` (Eta) separately; the lab
  switches to them only once released.
- `app/pool.eta` stays in the lab until `std.actor.pool` (A5) ships, then
  is deleted in favour of it.
- `resources.eta` loses its repository guesses: package root from the
  package system, library sources from `module-source-path` (E2).
- Parity tests: the factor lab's `tests/*.test.eta` run against the new
  package with the value-premium project loaded.

### B1. Project file

A project is a JSON document (`std.json`), versioned:

```json
{
  "causal-lab": 1,
  "title": "Value premium",
  "nodes": [
    {"id": "value", "label": "Value (B/M)", "x": 0.33, "y": 0.5,
     "type": "continuous", "noise": 1.0, "note": "...", "tier": 1}
  ],
  "edges": [{"from": "illiq", "to": "value", "w": 0.7}],
  "question": {"x": "value", "y": "ret", "controls": [], "latent": []},
  "knowledge": {
    "tiers": [["illiq", "quality"], ["value"], ["distress", "media"], ["ret"]],
    "forbidden": [["ret", "illiq"]],
    "required": [],
    "statements": [{"id": "distress", "text": "Cheapness signals distress",
                    "require": [["value", "distress"]]}]
  },
  "data": {"source": "file", "path": "panel.csv", "columns": {"value": "bm_z"}},
  "plugins": ["finance"],
  "notes": "Markdown shown in the project's ⓘ"
}
```

- Load from a file path or `ui:file-button`; save to a path, or to the
  browser with `ui:download` (E3, Eta).
- **Library**: `projects/*.json` ships the current presets as files,
  plus a few non-finance examples (smoking/tar/cancer front-door,
  an M-bias collider, an instrumental variable, a medical treatment with a
  mediator) to prove the app has no finance assumptions.
- **New project**: an empty canvas.
- **Graph editing**: add, delete and rename nodes (today only edges are
  edited), set types and noise, undo/redo (a stack of graph values; the
  model is already immutable).

Acceptance: every current preset round-trips (load → save → load gives
an equal graph, question and knowledge); no source file names a node id
outside `projects/`.

### B2. Knowledge as data

Replace the list in `tabs/logic.eta` with the project's `knowledge`:
tiers (temporal order: no edge from a later tier to an earlier one),
forbidden edges, required edges, and named statements (each a set of
required/forbidden edges with a sentence, toggled in the UI). The
CLP(B) enumeration and the PC orientation both consume the same
structure. Editing knowledge in the UI is part of this phase.

### B3. Generic panels and plugins

- **Core tabs** (every project): Graph (paths, proofs, identification,
  verdict), Discovery, Logic (equivalence class, knowledge, IDA),
  Estimation (B4), Robustness (B5), Under the hood.
- **Plugin interface**: a module exporting `plugin:tabs` (a list of
  `(id label render)`), `plugin:jobs` (additional job kinds and
  handlers, so they run on the pool), and `plugin:info` (ⓘ documents).
- **Finance plugin**: the Fama-MacBeth backtest with regime change
  (the shift parameterised: which mechanism, when, by how much, instead
  of "confounders into X"), the specification zoo, and the deflated
  Sharpe ratio.
- ⓘ documents split into generic method texts and project notes.

### B4. Data mode

Simulate and Data become two sources for the same graph.

- **Import**: CSV through `std.csv` typed rows; `ui:file-button` is
  capped at 1 MB, so larger files load by path. Map columns to nodes;
  types continuous, binary, categorical (one-hot for estimation); a
  missing-data policy (drop rows, report how many).
- **Discovery on data**: PC with Fisher-z or chi-square
  (`learn:ci-test:*`), knowledge applied, the learned CPDAG shown
  against the user's graph (edges agreed, missing, extra, reversed).
- **Estimation tab**: for the question (X, Y) and each valid adjustment
  set: OLS adjustment, IPW, AIPW, TMLE (`do:ate-*`), DML
  (`crossfit:dml-plr`/`dml-irm`), with CATE (`cate:*`) for binary
  treatments. One table and a forest plot, estimators side by side.
- **Uncertainty**: bootstrap and cross-fitting replicates are pool jobs
  (`do:bootstrap-ci` per resample, fanned out). This is the lab's first
  workload that wants Track A: thousands of resamples across nodes.
- In Simulate mode, the same tab runs on sampled data and shows the true
  effect, so estimator bias and coverage are visible.

### B5. Robustness

- **Sensitivity to unobserved confounding**: omitted-variable-bias
  bounds and robustness values (Cinelli and Hazlett, 2020) for the
  linear estimate, with a contour plot over the confounder's partial R²
  with X and Y; E-values (VanderWeele and Ding, 2017) for binary
  outcomes.
- **Refutations**: placebo treatment (permute X), a random common cause,
  subsample stability, and a negative-control outcome when the user
  names one.
- **Partial identification (later)**: Balke-Pearl bounds when the effect
  is not identified. This is an LP and the first real use of HiGHS (B8).

### B6. `std.causal` gaps (Eta)

`std.causal.learn` exports `learn:fci` and `learn:ges`, but both
currently delegate to PC, and `learn:notears` is correlation
thresholding. A lab that says FCI must run FCI.

1. **FCI** (PAG output, circle marks) with the ADMG machinery already in
   `std.causal.admg`.
2. **GES** (BIC score, forward and backward phases).
3. **Time-series discovery** (PCMCI-style: lagged conditional
   independence, contemporaneous links). Financial data is time series;
   this is the method that audience will ask about.
4. Either a real NOTEARS (needs an optimiser) or drop the name.

CI tests and score evaluations are independent; they become pool jobs
(Track A) for wide graphs.

### B7. Simulator beyond linear-Gaussian

Per-node mechanisms: linear, additive non-linear (a few named forms),
logistic for binary nodes, non-Gaussian noise. "Truth" then comes from
Monte Carlo under `do(X = x)` (pool jobs) instead of A[Y][X], and the
Graph tab's verdict compares against that.

### B8. Performance and HiGHS (Eta)

- **Linear algebra first.** `model/linalg.eta` is Eta-level dense
  algebra. Eta gains a native module (BLAS/Eigen-backed, or the existing
  torch package) with a small API (`mat-mul`, `mat-inverse`, `solve`,
  Cholesky); the lab switches its `linalg` to it once released. This
  affects every panel; HiGHS affects none today.
- **HiGHS** (`docs/plan/HiGHS_package_plan.md`) when a feature needs it:
  Balke-Pearl bounds (B5), exact DAG learning by integer programming as
  a comparison for PC/GES, and portfolio construction from causal premia
  in the finance plugin. Not before.

### B9. Reports and reproducibility

Export a report (Markdown or HTML) of a project run: graph, knowledge,
data hash, seeds, Eta version and lock hash, estimates with intervals,
sensitivity results. Running the export again with the same inputs gives
the same numbers; the deterministic, seeded jobs already make this
possible.

---

## Sequencing

```
Eta repo   E1 ─ E2 ─ E3 ─ E4                    (separation prerequisites)
           A1.5 ─ A1.1 ─ A1.2 ─ A1.3 ─ A3 ─ A5 ─ A6(1,2) ─ A4(TLS) ─ A6(3,4)
                      └─ A2 ─┘          └ A1.4
           B6, B8 (methods, native linear algebra)
Lab        B0 ─ B1 ─ [split] ─ B2 ─ B3 ─ B4 ─ B5 ─ B7 ─ B9
                                         └── uses A5 for bootstrap fan-out
```

E1-E4 and A1-A2 can proceed in parallel with B0-B1: until the split, the
lab is developed against the local Eta build, but only through what an
installed Eta would provide (the separability check enforces this).

Milestones:

1. **Mesh works** (Eta: A1, A2): three processes, lookup, send, monitor,
   failure detected; the cross-process test passes.
2. **Separable** (Eta: E1-E3; lab: B0, B1): the lab passes the
   separability check against an installed Eta, every scenario is a JSON
   project, and the lab moves to its own repository.
3. **Lab is generic** (lab: B2, B3): a non-finance project runs with no
   finance code loaded; finance is a plugin package.
4. **Distributed pool** (Eta: A3, A5, A6.1; lab 0.2): the lab's pool is
   `std.actor.pool` spanning local processes; kill one mid-backtest and
   the result is complete and identical.
5. **Real data** (lab: B4, B5): load a CSV, discover, estimate with
   bootstrap CIs fanned across nodes, sensitivity contour.
6. **Across hosts** (Eta: A4, A6.2; lab 0.4): the same run with agents on
   a second machine over mutual TLS.
7. **Methods complete** (Eta: B6, B8; lab: B7): FCI, GES, time-series
   discovery, non-linear simulation, native linear algebra.

## Open questions

1. Repository name and owner for the lab, and its licence (the factor
   lab's `eta.toml` says MIT).
2. Data size target for data mode: in-memory columns are fine to ~10⁶
   rows; beyond that needs chunked moments (already the pattern in the
   `sample` job) or a columnar store.
3. TLS certificates: who issues them (a dev CA script in `scripts/` for
   local use, bring-your-own for real deployments)?
4. Should `spawn-on` exist in `std.actor` itself, or only through the
   node agent's gen_server API (`(node:spawn node mod fn args)`)? The plan
   assumes the former, with the agent as its implementation.
5. Does Eta's CI run the lab's tests as a downstream check after the
   split, and if so, blocking or advisory?
