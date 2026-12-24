<div align="center" style="display: flex; justify-content: center; align-items: center; gap: 20px;">
  <img src="docs/img/eta.svg" alt="Eta logo" width="90">
  <div style="text-align: left;">
    <h1 style="margin: 0;">η (Eta)</h1>
    <p style="margin: 6px 0 0 0;">
      <strong>A Lisp-inspired language for symbolic, logic and constraint logic (CLP) programming, with machine learning, causal inference, and Erlang-style supervised actors.</strong>
    </p>
  </div>
</div>

---

<p align="center">
    <strong>Documentation</strong><br>
    <a href="https://lewismj.github.io/eta/">lewismj.github.io/eta</a>
</p>


---

## Why Eta

Eta combines a Scheme-like VM with first-class reasoning and systems features:

- **Symbolic, logic, and CLP programming** — unification, backtracking, and constraint solvers live in the standard runtime.
- **Differentiable and ML workflows** — reverse-mode AAD plus libtorch and Eigen integrations.
- **Causal inference** — DAG/ADMG utilities, do-calculus, identification, estimation, counterfactuals, and transportability.
- **Erlang-style actors with supervision** — the concurrency layer that holds Eta apps together: supervisors with one-for-one, one-for-all and rest-for-one restart strategies and restart limits, `gen_server`-style behaviours, links, monitors and exit signals, over PID-addressed actors with their own heaps, selective receive and process registration. Actors run on a pool of scheduler threads (on the scheduler benchmark, independent actors pass 1.6M messages a second on 16 threads, 5.3 times one thread). A failed actor exits with the error and the place it happened; exited actors leave nothing behind; mailboxes can be bounded, with a choice of what happens when one is full. Tracing records spawns, exits, links, messages and scheduling, and std.ui draws a trace as a timeline and a message graph, or writes it for Perfetto. Nodes connect over NNG with a shared cookie: sends, monitors and links work across them, each peer has its own bounded send queue so a slow node never holds up a sender, and a lost connection can redial with backoff. Between machines they use mutual TLS (`tls+tcp://`); plain tcp beyond loopback is opt-in.

For the actor APIs, see [`std.actor`](docs/stdlib/actor.md), [`std.actor.supervisor`](docs/stdlib/actor-supervisor.md), [`std.actor.gen_server`](docs/stdlib/actor-gen-server.md), [`std.actor.node`](docs/stdlib/actor-node.md), [`std.actor.agent`](docs/stdlib/actor-agent.md), [`std.actor.pool`](docs/stdlib/actor-pool.md), [`std.actor.trace`](docs/stdlib/actor-trace.md), [`std.actor.view`](docs/stdlib/actor-view.md), and the [concurrency cookbook](docs/cookbook/concurrency.md).


---

## Getting Started

The easiest way to experience Eta is through the pre-built release bundles, which include the full toolchain and standard library.

### 1. Download the Release

Grab the latest bundle for your platform from the [Releases](https://github.com/lewismj/eta/releases) page:

- **Windows x64:** `eta-v0.1.5-win-x64.zip`
- **Linux x86_64:** `eta-v0.1.5-linux-x86_64.tar.gz`

### 2. Install

Unpack the archive and run the platform-specific installer. This configures your `PATH`, sets up `ETA_MODULE_PATH`, and registers the VS Code extension.

**Windows (PowerShell)**
```powershell
cd eta-v0.1.5-win-x64
.\install.cmd
```

**Linux / macOS**
```bash
cd eta-v0.1.5-linux-x86_64
chmod +x install.sh && ./install.sh
```

> **Note:** Restart your terminal after installation to apply the environment changes.

### 3. Verify

```console
eta --help
etai --help
```

### 4. Build Your First App

Eta ships with a project model — `eta new`, `eta build`, `eta run`, `eta test`, `eta add`.

```console
eta new hello_app --bin
cd hello_app
eta build
eta run
```

See [Build Your First App](https://lewismj.github.io/eta/docs/app/first_app/) for a full walkthrough.

---

## CLI overview

`eta` is the primary entrypoint. It drives the packaging workflow and delegates to the underlying tools:

```console
eta new <name> [--bin|--lib]   # scaffold a new package
eta build                       # compile the current package
eta run                         # build and run the entry point
eta test                        # run the test suite
eta add <pkg>                   # add a dependency
eta tree                        # show the resolved dependency graph
eta prof run / report / view    # profiling sub-commands
```

Native packages such as DuckDB, LightGBM and an HTTP client live in
[eta-packages](https://github.com/lewismj/eta-packages); add them to a
project as git dependencies (see [Packages](docs/guide/packages.md)).

The full release bundle also ships the lower-level tools for direct use or editor integration:

| Tool              | Purpose                                                              |
| :---------------- | :------------------------------------------------------------------- |
| **`etai`**        | Run a single `.eta` source file or pre-compiled `.etac` bytecode.   |
| **`etac`**        | Ahead-of-time compiler — `.eta` → optimised `.etac` bytecode.       |
| **`eta_repl`**    | Interactive REPL.                                                    |
| **`eta_lsp`**     | Language server — diagnostics, completion, and navigation.           |
| **`eta_dap`**     | Debug adapter — breakpoints, stepping, and call-stack inspection.    |
| **`eta_jupyter`** | Jupyter kernel — interactive notebooks with rich output.             |
| **`eta_test`**    | Test runner — TAP / JUnit output and VS Code Test Explorer.          |

The VS Code extension adds a **Heap Inspector**, **Disassembly View**, and **GC Roots Tree** for inspecting the VM at runtime, plus editor commands for **Eta: Format Document**, **Eta: Lint File**, and **Eta: Lint Workspace**.

![development environment](docs/img/dev_env.png)

See [Quick Start](https://lewismj.github.io/eta/docs/quickstart/) and [Build Your First App](https://lewismj.github.io/eta/docs/app/first_app/) for the full tooling walkthrough.

---

## Showcase: Maui

[![Maui playing an SPRT on seven boards at once, with the log likelihood ratio and the running result](docs/featured/img/playing.png)](https://github.com/lewismj/maui)

[![Maui playing an SPRT: a live chess board with its moves and evaluations, the log likelihood ratio against its limits, and the running result](docs/featured/img/maui-board.png)](https://github.com/lewismj/maui)

[Maui](https://github.com/lewismj/maui) tests and tunes UCI chess engines, and shows the games live as they play. It runs several games at once and stops a match as soon as the evidence is enough to say whether the new engine is better (SPRT), or tunes an engine's parameters by playing it against itself (SPSA). Every finished pair of games is saved, so a run can be stopped and resumed.

The app is written in Eta: `std.ui` for the live screen and DuckDB for saved runs, with a small native library for the rules of chess.


*License: [LICENSE.txt](LICENSE.txt)*
