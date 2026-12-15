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
- **Erlang-style actors with supervision** — the concurrency layer that holds Eta apps together: supervisors with one-for-one, one-for-all and rest-for-one restart strategies and restart limits, `gen_server`-style behaviours, links, monitors and exit signals, over PID-addressed actors with VM-owned mailboxes, selective receive, process registration, and distributed node links over NNG.

For the actor APIs, see [`std.actor`](docs/stdlib/actor.md), [`std.actor.supervisor`](docs/stdlib/actor-supervisor.md), [`std.actor.gen_server`](docs/stdlib/actor-gen-server.md), [`std.actor.node`](docs/stdlib/actor-node.md), [`std.actor.agent`](docs/stdlib/actor-agent.md), [`std.actor.pool`](docs/stdlib/actor-pool.md), and the [concurrency cookbook](docs/cookbook/concurrency.md).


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

## Showcase: Risk Workbench

[![The risk workbench: book CVA under macro scenarios, attribution by driver, every counterparty under every scenario, and a solved reverse stress test](docs/featured/img/workbench-wwr.png)](docs/featured/risk-workbench.md)

A live risk app written entirely in Eta with `std.ui`. It prices a book's counterparty credit risk (CVA) under macro scenarios and **solves for the scenario** that takes CVA to a target (a reverse stress test, re-priced exactly). A second tab digs into wrong-way risk: the causal mechanism behind each number, torch calibrating the model, a DR-learner estimating a causal effect, and bounds on CVA under *every* possible dependence, re-checked in exact arithmetic. Load your own portfolio or scenarios from CSV; every panel explains itself and shows the Eta code behind it.

```console
cd demo/risk-workbench
eta run
```

Read the [full walkthrough](docs/featured/risk-workbench.md).


*License: [LICENSE.txt](LICENSE.txt)*
