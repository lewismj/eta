# Eta — Building from Source

[← Back to README](../README.md) · [Quick Start](quickstart.md) ·
[Compiler (`etac`)](guide/reference/compiler.md) · [Architecture](architecture.md)

---

## Prerequisites

| Tool            | Version                                    |
|-----------------|--------------------------------------------|
| CMake           | ≥ 3.28                                     |
| C++ compiler    | C++23 (Clang 17+, GCC 13+, or MSVC 17.8+) |
| Boost           | ≥ 1.88 (`unit_test_framework`, `concurrent_flat_map`, Boost.Math, Boost.Random) |
| Node.js / npm   | ≥ 20.18.1 *(required: std.ui front end, VS Code extension)* |
| vsce (optional) | `npm install -g @vscode/vsce`              |

---

## One-Script Build

Both scripts configure, build, install, package the VS Code extension,
and create a distributable archive. They take an optional install
directory argument.

### Linux / macOS / WSL

```bash
chmod +x scripts/build-release.sh
./scripts/build-release.sh ./dist/eta-v0.0.2-linux-x86_64
```

Produces `dist/eta-v0.0.2-linux-x86_64/` and `dist/eta-v0.0.2-linux-x86_64.tar.gz`.

Additional flags:

```bash
# Explicit version tag
./scripts/build-release.sh -v v0.0.2

# CUDA libtorch instead of the CPU one (libtorch is always built in and
# auto-downloaded)
./scripts/build-release.sh --torch-backend cu126   # CUDA 12.6
```

### Windows (PowerShell)

```powershell
.\scripts\build-release.ps1 .\dist\eta-v0.0.2-win-x64
```

Produces `dist\eta-v0.0.2-win-x64\` and `dist\eta-v0.0.2-win-x64.zip`.

Additional flags:

```powershell
# Explicit version + vcpkg for Boost
.\scripts\build-release.ps1 -Version v0.0.2 -VcpkgRoot C:\src\vcpkg

# CUDA libtorch instead of the CPU one
.\scripts\build-release.ps1 -TorchBackend cu126
```

---

## Manual Build Steps

If you prefer not to use the scripts:

### Linux / WSL

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
cmake --install build --prefix dist/eta-v0.0.2-linux-x86_64
```

### Windows (MSVC)

```powershell
cmake -B build
cmake --build build --config Release
cmake --install build --prefix dist\eta-v0.0.2-win-x64 --config Release
```

### With CUDA

By default the build downloads the CPU-only libtorch archive automatically.
To select a CUDA variant:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DETA_TORCH_BACKEND=cu126
cmake --build build -j$(nproc)
```

The `FetchLibtorch.cmake` module downloads the correct libtorch archive for
your platform and caches it in the build directory.  Supported backends:
`cpu` (default), `cu126`, `cu128`, `cu130`.

---

## Bundle Layout

After build or extraction:

```
eta-v0.0.2-<platform>/
  bin/
    etac(.exe)              # Ahead-of-time bytecode compiler
    etai(.exe)              # File interpreter (also runs .etac files)
    eta_repl(.exe)          # Interactive REPL
    eta_lsp(.exe)           # Language Server (JSON-RPC over stdio)
    eta_dap(.exe)           # Debug Adapter (DAP over stdio, used by VS Code)
    eta_jupyter(.exe)       # Jupyter kernel executable (`--install` writes kernelspec)
    resources/
      logo-32x32.png        # Kernel logo copied by `eta_jupyter --install`
      logo-64x64.png
  stdlib/
    std/
      prelude.eta           # Auto-loaded standard library module (std.prelude)
      core.eta  math.eta  io.eta  collections.eta  test.eta
      logic.eta  clp.eta  clpb.eta  clpr.eta  causal.eta
      db.eta  fact_table.eta  freeze.eta  net.eta  stats.eta
      supervisor.eta  torch.eta
    native/                 # stdlib sidecars: log, stats, torch, nng, ui
  cookbook/
    hello.eta  basics.eta  functions.eta  higher-order.eta  ...
  editors/
    eta-lang-<version>.vsix # VS Code extension
  install.sh / install.cmd  # Post-extract installer
```

The binaries automatically locate `stdlib/` relative to themselves
(`<exe>/../stdlib/`), so no environment variables are needed when
using the installed layout.

To register the bundled Jupyter kernel in your current user environment:

```bash
eta_jupyter --install --user
```

---

## Development: Manual stdlib Path

When running from a build directory (not the install tree):

```bash
# Via CLI flag
./build/eta/tools/interpreter/etai --path ./stdlib cookbook/basics/hello.eta

# Or via environment variable
export ETA_MODULE_PATH=./stdlib
./build/eta/tools/interpreter/etai cookbook/basics/hello.eta
```

## Building Native Packages

Eta's own build includes only the stdlib sidecars (`stdlib/native`: log,
stats, torch, nng, ui). The other native packages (DuckDB, LightGBM, HTTP)
live in [eta-packages](https://github.com/lewismj/eta-packages) and build
against an installed Eta release plus the **Eta SDK** (`eta_core`, its
headers and `EtaConfig.cmake`):

```powershell
cmake --install build-release --prefix C:\eta-dev
cmake --install build-release --prefix C:\eta-dev --component eta_sdk
```

A package then finds it with `find_package(Eta 0.4 REQUIRED)` and links
`Eta::core`; see [Packages](guide/packages.md#building-a-native-package-the-eta-sdk).

If your shell has an inherited `ETA_MODULE_PATH` from another install, clear it
before building to avoid stale-module resolution:

```powershell
Remove-Item Env:ETA_MODULE_PATH -ErrorAction SilentlyContinue
```

```bash
unset ETA_MODULE_PATH
```

---

## Running Tests

### C++ Unit Tests

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
```

### Actor Scheduler Scale Gates (M7.6)

`eta_core_test` now includes `actor_scheduler_scale_tests` with two profiles:

- default reduced profile for normal CI/local runs
- full M7.6 scale profile (`100k` idle, `10k` active ping/pong) for perf lanes

PowerShell full-scale example:

```powershell
$env:ETA_ACTOR_SCALE_FULL_PROFILE = "1"
$env:ETA_ACTOR_SCALE_SOAK_SECONDS = "120"
ctest --test-dir out\msvc-release --output-on-failure -R eta_core_test
Remove-Item Env:ETA_ACTOR_SCALE_FULL_PROFILE -ErrorAction SilentlyContinue
Remove-Item Env:ETA_ACTOR_SCALE_SOAK_SECONDS -ErrorAction SilentlyContinue
```

Optional reduced-profile stability knob:

- `ETA_ACTOR_ACTIVE_SCALE_ACK_SLACK` (default `2`; full-profile default is `0`)

### Torch Test Suite


Ten standalone test files in `cookbook/tests/torch/` exercise every
`std.torch` primitive end-to-end using the `std.test` framework:

```bash
# Run all torch tests (Linux / macOS)
for f in cookbook/tests/torch/*.eta; do echo "── $f"; etai "$f"; done

# Run all torch tests (Windows PowerShell)
Get-ChildItem cookbook\tests\torch\*.eta | ForEach-Object { Write-Host "── $_"; etai $_ }

# Run a single test file
etai cookbook/tests/torch/tensor_creation.eta
```

| File | Coverage |
|------|----------|
| `tensor_creation.eta` | `tensor`, `ones`, `zeros`, `randn`, `arange`, `linspace`, `from-list`, `tensor?` |
| `arithmetic.eta` | `t+`, `t-`, `t*`, `t/`, `matmul`, `dot`, `neg`, `tabs`, `texp`, `tlog`, `tsqrt`, `relu`, `sigmoid`, `ttanh`, `softmax` |
| `shape_ops.eta` | `shape`, `reshape`, `transpose`, `squeeze`, `unsqueeze`, `cat`, `numel` |
| `reductions.eta` | `tsum`, `mean`, `tmax`, `tmin`, `argmax`, `argmin` |
| `autograd.eta` | `requires-grad!`, `requires-grad?`, `backward`, `grad`, `zero-grad!`, `detach` |
| `nn_layers.eta` | `linear`, `sequential`, `relu-layer`, `sigmoid-layer`, `dropout`, `forward`, `parameters`, `module?`, `train!`, `eval!` |
| `loss_functions.eta` | `mse-loss`, `l1-loss` |
| `optimizers.eta` | `sgd`, `adam`, `step!`, `optim-zero-grad!`, `optimizer?` |
| `device_info.eta` | `gpu-available?`, `gpu-count`, `device`, `to-device`, `to-cpu` |
| `training.eta` | `train-step!`, SGD/Adam convergence, sequential network training |

#### C++ Unit Tests (Torch)

The C++ tests in `eta/qa/test/src/torch_tests.cpp` mirror the Eta tests at
the primitive level, additionally verifying heap lifecycle, GC behaviour,
error paths, and builtin registration:

```bash
cmake -B build
cmake --build build
ctest --test-dir build -R torch
```

The `example_runner_tests` suite also automatically discovers and runs
all `.eta` files (including `tests/torch/`) when built with torch support.

---

## QP Benchmark and Rollout Gate

Stage 6 QP rollout benchmarking uses `eta_qp_bench` plus wrapper scripts.

### Windows (PowerShell)

```powershell
cmake --build out\msvc-release --target eta_qp_bench
.\scripts\qp-benchmark.ps1 -BuildDir C:\Users\lewis\develop\eta\out\msvc-release
.\scripts\qp-benchmark.ps1 -BuildDir C:\Users\lewis\develop\eta\out\msvc-release -Gate
```

### Linux / macOS

```bash
cmake --build out/wsl-clang-release --target eta_qp_bench -j"$(nproc)"
BUILD_DIR=./out/wsl-clang-release ./scripts/qp-benchmark.sh
BUILD_DIR=./out/wsl-clang-release GATE=1 ./scripts/qp-benchmark.sh
```

`-Gate` / `GATE=1` enables rollout checks for quality parity and stability.

---

## GitHub Actions CI

The repository includes `.github/workflows/release.yml` which:

1. Builds release bundles for **Linux x86_64** and **Windows x64**
2. Uploads them as workflow artifacts (downloadable from the Actions tab)
3. When run on a tag, creates a **GitHub Release** with both archives

It runs only by hand (**Actions → Release Bundle → Run workflow**); pushing a
tag does not start it, because releases are normally built locally (below).

### Releasing from a local build

Building in Actions takes a while; the bundles can be built locally and
uploaded with the `gh` CLI instead (`gh auth login` once):

```bat
scripts\build-release.cmd -Version v0.1.6
scripts\upload-release.cmd v0.1.6
```

`build-release` writes `dist\eta-<tag>-win-x64.zip` and the Eta SDK,
`dist\eta-sdk-<tag>-win-x64.zip` (and, run on Linux or WSL,
`scripts/build-release.sh` writes the `linux-x86_64.tar.gz` pair).
`upload-release` then does the rest: it tags the current HEAD if the tag does
not exist yet (the working tree must be clean, so the tag is what was built),
pushes the tag, and uploads whichever of the two bundles exist, to the
existing release (replacing assets of the same name) or by creating it with
notes generated from the commits. Add `--prerelease` for a pre-release.

Pushing the tag does not start the **Release Bundle** workflow, so nothing in
Actions builds or overwrites the bundles.

