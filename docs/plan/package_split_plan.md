# Plan: split Eta into core, packages and workbench

Status: proposed, 2026-12-14. Nothing in this plan has been started.

## 1. Goal

Three repositories, each depending only on *released* versions of the ones before it:

| Repo | Location | Contains | Depends on |
|---|---|---|---|
| **eta** (core) | `C:\Users\lewis\develop\eta` | Language, VM, compiler, tools (LSP/DAP/Jupyter/VS Code), stdlib (Eta + its native sidecars: log, stats, torch, nng, ui), cookbook, small demos | nothing |
| **eta-packages** | `C:\Users\lewis\develop\eta-packages` (`github.com/lewismj/eta-packages`, empty, branch `main`) | `eta-duckdb`, `eta-lightgbm`, `eta-http`, the example package, and future packages (HiGHS, MongoDB, S3: see `docs/plan/*_sidecar_plan.md`) | a released Eta tag |
| **eta-workbench** | `C:\Users\lewis\develop\eta-workbench` | Finance Workbench (Causal Research, Portfolio Analytics) | a released Eta + package tags |

**The user experience we're aiming for.** An app lists its packages in `eta.toml`, and `eta build` does the rest. Nobody needs a compiler, CMake or a copy of the packages repo.

```toml
[compatibility]
eta = ">=0.4.0, <0.5"

[dependencies]
eta-duckdb   = { git = "https://github.com/lewismj/eta-packages", tag = "duckdb-v0.2.0",   subdir = "db/duckdb" }
eta-lightgbm = { git = "https://github.com/lewismj/eta-packages", tag = "lightgbm-v0.2.0", subdir = "ml/lightgbm" }
```

`eta build` then does five things:

1. Resolves each tag to a commit SHA and pins it in `eta.lock`.
2. Clones the repo into the cache and uses the `subdir`.
3. Downloads the prebuilt sidecar for the host platform from the `url` in the package's `eta.toml`.
4. Checks the download against the `sha256` in the same file.
5. Builds the app.

## 2. Where we start (facts checked on 2026-12-14)

**Git dependencies already exist.** In `manifest.cpp` and `cli_packages.cpp`:
- `git` + `rev` (a full 40-character SHA) clones into the cache and pins `git+url#rev` in `eta.lock`.
- `tarball` + `sha256` downloads with `curl`.
- `path` also works.

**Four things are missing:**
- **Tag or branch.** Only a full SHA is accepted.
- **Subdirectory.** `eta.toml` must sit at the repository root.
- **Native binaries for git dependencies.** `*.dll`, `*.so` and `*.dylib` are gitignored, so a cloned package has no sidecar binary.
- **Non-bundled primitives in the slot table.** Core builds its primitive slot table from the bundled package manifests: `eta/CMakeLists.txt:47-110` globs `packages/**/eta.toml` into `bundled_lazy_primitives.inc`. Primitives from a package that isn't bundled never get there.

**The packages compile against core internals.** Besides `eta/native/sdk.h`, they include `nanbox.h`, `factory.h`, `cons.h`, `numeric_value.h` and `error.h`, and they link `eta_core` statically. A package binary therefore only works with the core version it was built for. The current `eta = ">=0.0, <0.8"` promises more than it delivers.

**Core currently bundles the three packages:**
- The top-level `CMakeLists.txt` builds, stages and installs them (`add_subdirectory`, `eta_stage_native_packages`, install rules).
- `scripts/build-release.{ps1,sh}` copy `packages/`.
- Several QA tests use DuckDB: `native_sidecar_{loader,manager}_tests.cpp`, `module_path_tests.cpp`, and the cookbook runner and compiled tests.

**The stdlib sidecars live under `packages/` too.** `packages/stdlib/native/{log,stats,torch,nng,ui}` are part of the stdlib and are found at run time through `util::bundled_stdlib_native_root()`, which points at `<root>/packages/stdlib/native`.

**eta-workbench declares no `[dependencies]`.** It relies on the bundled packages, uses `db.duckdb`, `ml.lightgbm` or `net.http` in 9 files, and sets compat `">=0.3.5, <0.4"`.

**Other content that mentions the packages:**
- Cookbook: `cookbook/ml/lightgbm.eta`, `cookbook/net/*`.
- Docs: `docs/guide/packages.md`, `docs/stdlib/net-http.md`, `docs/cookbook/ml.md`, `docs/quickstart.md`, `docs/architecture.md`, `docs/stdlib.md`.
- `demo/risk-workbench` uses none of the three packages.

## 3. The steps

Each step ends with something we can check. The user builds, tests, commits and tags at every step.

### Step 1: Primitives from non-bundled packages (core)

**Problem.** The fixed-slot table is generated from package manifests inside core's own tree. A package fetched as a dependency has no entry there.

**Approach:**
1. **Spike (½ day).** Find out what happens today when a *non-bundled* sidecar's primitive is called. That means two paths:
   - in source, through `register_extension_primitive`;
   - in compiled `.etac`.

   Check whether lazy load on first call still holds.
2. **Generate the table from stdlib native only.** Limit `bundled_lazy_primitives.inc` to the stdlib native manifests, so the glob no longer reaches into `packages/`.
3. **Handle dependency packages by name.** The CLI already knows the dependency graph. When building, it reads each dependency's `[native].primitives` and passes them to the compiler as *lazy extension primitives*: names that are bound when the program loads, with the sidecar loaded on first call. In bytecode they are referenced by name through a per-module import table, never by a fixed slot. A compiled app then doesn't depend on which packages happened to be installed when core was built.
4. **Tests.** Use a fixture sidecar (step 4) that declares primitives. Cover:
   - loaded from a dependency;
   - lazy load (it isn't loaded if never called);
   - `.etac` produced by `etac` runs under `etai`;
   - two packages declaring the same primitive name give an error at build time.

**Done when** a test app calls a fixture sidecar's primitive in both source and compiled form, and the sidecar loads only on the first call.

**Effort:** 4–6 days. This is the riskiest step, so it goes first.

**Status (2026-12-14): done. Built and tested: all 19 CTest suites pass (Release).**

The investigation showed that dependency packages already got lazy extension slots (`NativeSidecarManager::register_lazy_primitives`). The bundled table only gave the in-tree packages fixed builtin slots. The real gap was that a `.etac` pinned the whole extension set by hash, so a project with a native dependency would have made every stdlib `.etac` stale.

What was done:
- **`.etac` format 8.** `ModuleEntry::extension_bindings` records each extension primitive a module loads, as slot + name + arity. `EtacLoader` remaps them by name, like imports. The extension-hash check applies only to format 3–7. A primitive the program lacks makes the `.etac` stale: it falls back to source if the source sits next to it, otherwise the error names the primitive.
- **The bundled table is gone:** the CMake manifest scan, `bundled_lazy_primitives.inc`, `builtin_lazy_sidecar_package`, the reserved-builtin path in the sidecar manager and the lazy placeholders in `all_primitives.h`. Package primitives are always extensions, and a package declaring a builtin's name is refused. Packages installed with Eta are still found (`<install>/packages/**`), now as extensions.
- **`[native].blocking` in `eta.toml`.** It flows to `ExtensionSpec::blocking` and on into spawned actors. The `lgbm/*` names were removed from `is_blocking_builtin`, and `eta-lightgbm`'s manifest now lists them.
- **Tests:**
  - serializer: v8 round-trip, binding in the builtin range rejected, hash ignored for v8 and still checked for v7;
  - loader: slots shifted and reordered, a `.etac` without extensions run by a program with them, missing primitive, different arity;
  - manifest: `blocking` parse, write and errors;
  - sidecar manager: blocking flag, builtin-name clash;
  - updated `builtin_sync_tests`.
- **Docs:** `docs/guide/packages.md` and `docs/release-notes.md` (Unreleased 0.4.0).

`eta-http` declares no `[native].primitives`, so it still loads eagerly. As a dependency that works without changes.

### Step 2: Package manager features (core CLI)

**Status (2026-12-15): done. Built and tested: all CTest suites pass (Release).** Differences from the text below:

- The lockfile source is `git+<url>[?tag=X|branch=X][&subdir=a/b]#<sha>`, so the query comes before the fragment and records the tag or branch. A `rev` at the repository root keeps the v1 form `git+url#sha`.
- Downloaded sidecars are cached by sha256 in `<cache>/sidecars/<sha256>/`.
- `file://` git urls need `ETA_ALLOW_FILE_GIT=1`, and `ETA_CACHE_DIR` moves the cache; the tests use both.
- The end-to-end tests are in `eta/qa/cli_test`, the parsing tests in `eta/qa/pkg_test`. The end-to-end repository has one native package and one plain one.
- A build on a fresh machine still needs the remote for git dependencies. `eta vendor` copies modules and sidecars, but not the git cache.

1. **`tag` / `branch` on git dependencies.** Exactly one of `rev`, `tag` or `branch`. Resolve with `git ls-remote` to a SHA and store the SHA in `eta.lock`. `eta update` re-resolves; `eta build` with a lockfile never touches the network for that dependency.
2. **`subdir` on git dependencies.**
   - It must be a relative path with no `..` component, and `eta.toml` must exist at `<checkout>/<subdir>`.
   - Cache key and lockfile source become `git+url#sha?subdir=db/duckdb`.
   - Several packages from one repo share one clone, keyed by URL and SHA.
3. **`url` on `[[native.targets]]`.**
   - When the artifact file is missing, `eta build`/`install` downloads it with `curl -L --fail` (the existing tarball code), https only, into `<package>/<artifact>`, and checks its `sha256`.
   - A mismatch deletes the file and fails.
   - An all-zero `sha256`, or no target for the host platform, fails with: *"eta-duckdb has no prebuilt sidecar for aarch64-apple-darwin"*.
4. **Lockfile format version.**
   - Write `version = 2`.
   - Still read v1, and rewrite as v2 on `eta update`.
5. **`eta vendor` (exists) copies downloaded sidecars too.** This gives an offline or air-gapped setup for demos at client sites.
6. **Tests** (`eta/qa/pkg_test`). Use a local bare git repo with two packages in subdirectories and a tag, plus `file://` artifact URLs, so the tests never touch the network. Cover:
   - tag → SHA;
   - subdir;
   - a shared clone;
   - SHA mismatch;
   - missing platform;
   - lockfile v1 → v2;
   - vendor.

**Done when** `eta build` on a fresh cache directory gets two packages from one local repo by tag, downloads and checks both sidecars, and runs the app. A second `eta build` uses no network.

**Effort:** 3–4 days.

### Step 3: Move the stdlib native sidecars out of `packages/` (core)

**Status (2026-12-15): implemented, not yet built or tested** (the user will rebuild and test once all steps are in). Beyond the text below:

- `util::legacy_bundled_stdlib_native_root()` and `util::is_eta_runtime_root()` were added for the old location.
- The module-path sidecar scan skips `stdlib/native`, which is now inside a module-path folder. The stdlib sidecars now load as bundled sidecars even when module-path sidecars loaded too; before, they were skipped in that case, which only worked because the scan used to find them under `packages/`.
- The ui sidecar's `find_web_root` looks in both places.
- `ModulePathResolver` also skips `stdlib/native` when it checks a module-path folder for packages. Otherwise `--path stdlib` turned into the five native packages and dropped `stdlib` itself (`unknown module in import: std.core` when building the stdlib .etac). This was found in the first build after the move.
- The bundle checks, `build-release.ps1`, `docker/actor.dockerfile` and the `build_packages` scripts were updated.
- The site's packages pages (`site/src/pages/packages`) still list stdlib packages by the `packages/stdlib` prefix. They are left for step 5, when `packages/` goes.

1. **Move the source.** `git mv packages/stdlib/native/* stdlib/native/`, so the stdlib's Eta and C++ sit together.
2. **Update the CMake.** In `eta/CMakeLists.txt`, change `ETA_STDLIB_NATIVE_DIR` and the install destination to `stdlib/native`. The ui frontend output goes to `stdlib/native/ui/web`.
3. **Update the runtime lookup.**
   - `util::bundled_stdlib_native_root()` returns `<root>/stdlib/native`.
   - For one release, also look in `<root>/packages/stdlib/native` so old installs still work.
4. **Update the rest.** The fuzz CMake include path (`eta/qa/fuzz/CMakeLists.txt:113`), the build-release scripts' list of sidecars to check, and the docs.

**Done when** the release bundle has no `packages/stdlib`, and the std.log/stats/torch/nng/ui tests pass from the installed layout.

**Effort:** 1 day.

### Step 4: Create eta-packages (new repo)

**Status (2026-12-15): written, not yet built or tested.** Changed from the text below:

- **The packages build against an installed Eta release and its SDK, not core's source.** Core can't be built slim: `etai`/`etac` link libtorch, and configuring core fetches libtorch and Xeus and needs npm. So core gains an **Eta SDK**, a separate install component (`cmake/EtaSdk.cmake`, `cmake/EtaConfig.cmake.in`; `cmake --install <build> --component eta_sdk`):
  - it holds `eta_core` (static), csv-parser, every core header, and `EtaConfig.cmake` (`Eta::core`, `ETA_EXECUTABLE`, `ETAI_EXECUTABLE`, `ETA_STDLIB_DIR`, `ETA_HOST_TRIPLE`);
  - `EtaConfigVersion.cmake` accepts the same major.minor only;
  - `build-release.ps1`/`.sh` package it as `eta-sdk-<version>-<platform>`, with the bundle's top folder name, so it unpacks into the bundle; `install.ps1`/`.sh` copy `include/`; `upload-release.cmd` uploads it.
- eta-packages uses `find_package(Eta ${ETA_REQUIRED_VERSION})`, with the version only in `cmake/EtaVersion.cmake`. There is no FetchContent of core and no `-DETA_SOURCE_DIR`; to develop against an unreleased core, install it (SDK included) and point `CMAKE_PREFIX_PATH` at that.
- History came across with `git filter-branch` (filter-repo isn't installed): 50 commits. Built `.etac` files and `eta.lock` files in old commits were dropped. `docs/cookbook/ml.md` mixes Torch and LightGBM, so its LightGBM part was copied (`docs/lightgbm.md`) rather than carried with history. The package parts of `docs/guide/packages.md` stay in core: they describe core features (`eta.toml`, sidecars).
- Packages are versioned 0.2.0, with `[compatibility] eta = ">=0.4.0, <0.5"` and a `url` on every target.
- `scripts/release-package.cmake` (with `.ps1`/`.sh` wrappers) does the release steps on one platform; build folders are per triple (`build-release-<triple>`), so Windows and WSL can share a checkout.
- CI (`.github/workflows/ci.yml`) downloads the Eta bundle and SDK for `ETA_RELEASE` (v0.4.0), so it can't pass until 0.4.0 is published.
- **Done when** now needs core 0.4.0 (with its SDK) to be published first; until then, eta-packages is tested against a local SDK install.

1. **Bring the history across.** Use `git filter-repo` on a *copy* of the eta repo, never in place. Keep `packages/db`, `packages/ml`, `packages/net` and `packages/example` (59 commits), then rename to:

   ```
   db/duckdb/  ml/lightgbm/  net/http/  example/hello-world/
   db/duckdb/examples/, ml/lightgbm/examples/, net/http/examples/
               (examples go with their package, from eta: cookbook/ml/lightgbm.eta → ml/lightgbm/examples,
                cookbook/net/* → net/http/examples; run by each package's ctest)
   docs/       (from eta: docs/stdlib/net-http.md, docs/cookbook/ml.md, the package parts of docs/guide/packages.md)
   docs/plan/  (HiGHS, MongoDB, S3 sidecar plans)
   ```

   Pull this into `C:\Users\lewis\develop\eta-packages`, which is currently empty.
2. **Top-level `CMakeLists.txt`.**
   - Get Eta at a pinned tag with `FetchContent` (`ETA_VERSION` in one place), build only `eta_core`, then `add_subdirectory` each package.
   - `-DETA_SOURCE_DIR=../eta` overrides the fetch, so core and a package can be developed together.
   - Each package keeps its own `CMakeLists.txt`, which already accepts an external `eta_core`.
3. **Tests stay with their packages.** Each package's unit tests (C++) and Eta smoke tests run under `ctest` there. Core keeps only the fixture sidecar.
4. **Each package's `eta.toml`:**
   - `[compatibility] eta` covers exactly the minor version it was built against, e.g. `">=0.4.0, <0.5"`. Patch releases of core must keep the internal headers the packages use binary-compatible; if one can't, it bumps the minor.
   - Every `[[native.targets]]` gets a `url` pointing at that package's GitHub release asset, e.g. `.../releases/download/duckdb-v0.2.0/eta_duckdb-x86_64-pc-windows-msvc.dll`.
5. **Release script (`scripts/release-package.ps1 <pkg> <version>`):**
   1. Build the sidecar.
   2. Refresh `sha256` and `url` in the package's `eta.toml` (the staging CMake already writes `sha256`).
   3. Commit (user).
   4. Tag `<pkg>-v<version>` (user).
   5. Upload the asset to that tag's release (user).

   The binary doesn't depend on the `eta.toml` edit, so tagging the commit that records its SHA-256 is safe.
6. **CI.** Linux x64 build and tests on push, adapted from core's `ci.yml`. Release assets are built locally, as core's are.
7. **Top-level README.** What a package is, how an app depends on one (the snippet in §1), how to build a package locally, and a list of packages.

**Done when** in eta-packages, `cmake` + build + `ctest` passes against the pinned Eta tag, and a test app outside both repos gets `eta-duckdb` from GitHub by tag.

**Effort:** 3–4 days.

### Step 5: Remove the packages from core (core)

**Status (2026-12-15): done. Built and tested: all CTest suites pass (Release), and the site builds with no broken links (`npm run verify`).** Beyond, or differing from, the text below:

- Version: core is 0.4.0 (`project(eta VERSION 0.4.0)`). `eta --version` and the runtime use `git describe` only when its tag is this version, so an untagged 0.4.0 build reports 0.4.0, not `v0.3.5-…`.
- Item 4 (a test sidecar): one already existed (`ETA_TEST_NATIVE_SIDECAR_PATH`), so no new fixture was needed. The test fixtures that were named after DuckDB now use neutral names (`acme.widgets`).
- The `<install>/packages` lazy-package scan stays. It's generic, and ten lazy-loading tests use it. Eta now ships nothing there. `install.ps1`/`install.sh` warn about a `packages/` folder left by a pre-0.4 install, whose builds are for the old Eta.
- `scripts/build_packages.*` are deleted. `check-{unix,windows}-bundle` lost `--source-packages-dir`/`--require-package-builds`. `build-release.*` lost the package copy, the package verification and the hash sync. `install.*` no longer copy `packages/` or put it on `ETA_MODULE_PATH`.
- `release.yml` lost its package steps. `ci.yml` had none. Releases are built locally, and `build-release.{ps1,sh}` make the SDK.
- The Docker actor cluster (`docker/cluster`) now takes eta-duckdb, eta-lightgbm and eta-http as git dependencies on their release tags. Its image installs `git` and `curl`, so it builds only once those tags exist (step 6), including Linux sidecars.
- Docs and site:
  - the packages guide has a "Where the packages live" section (three repos, a dependency snippet);
  - the native-sidecars site page describes eta-packages and the SDK, and its truncated ending, there since 1731332b, is fixed;
  - the site's packages pages read `stdlib/native` and list the eta-packages packages statically;
  - `docs/stdlib/net-http.md` is removed (eta-packages has `docs/net-http.md`), and the LightGBM section of `docs/cookbook/ml.md` is removed;
  - the release notes have a Breaking entry.
- Follow-up: the core test `http_sidecar_keeps_each_runtime_on_its_own_heap` was removed, because it needs the built HTTP sidecar. Port it to eta-packages `net/http` as a test that loads the built `eta_http` library through `SidecarLoader`.
- `docs/benchmarks/tooling_manifest.json` still lists the removed cookbook files. It is a frozen baseline record; regenerate it with the next baseline.

1. **Delete** `packages/db`, `packages/ml`, `packages/net` and `packages/example`, then the empty `packages/`.
2. **Top-level `CMakeLists.txt`.** Remove the `ETA_*_PACKAGE_DIR` variables, the `add_subdirectory` block, `eta_stage_native_packages` and the three groups of package install rules.
3. **Release scripts.** In `scripts/build-release.{ps1,sh}`, stop copying `packages/` and drop `Sync-BundledNativePackageMetadata` for these packages. Delete `scripts/build_packages.{ps1,sh}`, or move them to eta-packages.
4. **QA.** Add `eta/qa/fixtures/test_sidecar/`: a tiny sidecar, a test target only and never installed, declaring two or three primitives. Point `native_sidecar_{loader,manager}_tests`, `module_path_tests` and the cookbook runners at it and at stdlib sidecars rather than DuckDB.
5. **Cookbook and docs.**
   - Remove `cookbook/ml` and `cookbook/net` (they move to eta-packages in step 4). The rest of the cookbook stays in core.
   - Rewrite `docs/guide/packages.md` around git dependencies (tag, subdir, url, vendor).
   - Update `quickstart.md`, `architecture.md`, `stdlib.md` and `TLDR.md`/`README.md` to link to eta-packages.
6. **Release notes.** Add a **Breaking** entry: DuckDB, LightGBM and HTTP are no longer bundled; add them as dependencies (snippet).
7. **CI.** `ci.yml` and `release.yml` lose their package steps, and the core build no longer fetches DuckDB or LightGBM.

**Done when:**
- Running `grep -riE "duckdb|lightgbm|eta-http"` over `eta/`, `stdlib/`, `scripts/`, `CMakeLists.txt` and `.github/` finds only generic comments.
- A clean configure downloads neither DuckDB nor LightGBM.
- The release bundle has no `packages/` folder.

**Effort:** 2–3 days.

### Step 6: Release, in order

The order matters because each release pins the one before it.

1. **Core `v0.4.0`** (a minor bump, because it's breaking): bump version → push → tag → build → upload, using the usual release commands.
2. **eta-packages.** Set `ETA_VERSION=v0.4.0`, build each package, run `release-package` for each: `duckdb-v0.2.0`, `lightgbm-v0.2.0`, `http-v0.2.0`.
3. **Smoke test from scratch.**
   - On a machine or VM with only the Eta 0.4.0 bundle, git and curl: create a new app, add the three dependencies by tag, then `eta build`, `eta run`, `eta test`.
   - Repeat after `eta vendor` with the network off.

**Done when** the smoke test passes on Windows x64 and Linux x64.

**Status (2026-12-15):**
- Core `v0.4.0` for Windows is released: `eta-v0.4.0-win-x64.zip` and `eta-sdk-v0.4.0-win-x64.zip`.
- `duckdb-v0.2.0`, `lightgbm-v0.2.0` and `http-v0.2.0` are released for Windows.
  - Each sidecar is a single file. DuckDB is linked statically with its built-in extensions, and curl is built without zlib on Windows.
  - A new project that depends on the three tags builds and runs a DuckDB query.
- LightGBM still needs `vcomp140.dll`, which comes with the Visual C++ runtime. The Eta bundle should ship it: a core fix for 0.4.1.
- LightGBM in pool workers (the workbench's walk-forward folds) fails at random on 0.4.0: the dirty-thread handoff of `[native].blocking` calls corrupts the worker. Fixed for 0.4.1 by removing the handoff: every call runs on its actor's thread, and the scheduler hands a stalled thread's place to a new one (no marking needed). The workbench waits for 0.4.1 before step 7 is committed.
- Linux comes later, because Linux CI has failed since 2026-12-04:
  - `eta_core_test` and `eta_stdlib_tests` crash (SEGFAULT);
  - `eta_formatter_cli` fails;
  - `eta_ui_visual_tests` has no Linux screenshot baselines.
- Then, in this order:
  - core `v0.4.1` with the Linux bundle and SDK;
  - packages `0.2.1` with the Linux sidecars, and without `[native].blocking` in eta-lightgbm (0.4.1 ignores it).
- Until then, eta-packages' CI fails, because it runs on Ubuntu and downloads the Linux release.

**Effort:** 1 day, plus build time.

### Step 7: eta-workbench uses released core and packages

1. **Update `eta.toml`:**
   - add `[dependencies]` for `eta-duckdb`, `eta-lightgbm` and `eta-http` by tag + `subdir`;
   - set compat `">=0.4.0, <0.5"`.
2. **Remove `eta.lock`** (it holds absolute `path` sources), run `eta build` to make a fresh v2 lockfile, and commit that.
3. **Run the workbench tests** and both labs from a fresh clone of eta-workbench.
4. **README.** "Install Eta 0.4, clone, `eta run`". No packages repo, no CMake.

**Done when** a fresh clone + `eta run` starts the workbench with DuckDB and LightGBM working.

**Effort:** ½ day.

### Step 8: Final separation check

**Core:**
- builds and tests with no reference to the three packages;
- its bundle holds `bin/`, `stdlib/` (including `stdlib/native`), `cookbook/`, `demo/` and the editors only.

**eta-packages:**
- builds and tests against a pinned Eta tag only;
- every package has a `url` + `sha256` for each platform it supports;
- each package has a README with its dependency snippet.

**eta-workbench:**
- depends on tags only, with no `path` dependency outside the repo;
- works from a fresh clone.

**Documentation:**
- each repo's README links to the other two;
- `docs/guide/packages.md` in core is the single reference for the dependency syntax.

**Housekeeping:** update the memory and notes that describe the old layout.

## 4. Review of this plan

I reviewed the plan for ordering, risk and anything missing. Changes already made as a result:

- **The primitive slot table is step 1, not part of "remove packages".** It's the only real design change, and it can be built and tested while the packages are still in the tree. If the spike shows non-bundled primitives already work by name, step 1 shrinks to limiting the glob to stdlib native.
- **The stdlib sidecars move (step 3) before the split.** Otherwise "remove `packages/`" would also remove the stdlib's native half.
- **`-DETA_SOURCE_DIR` override in eta-packages.** Without it, every change that spans core and a package (like the per-runtime LightGBM fix) would need a core release before it could be tested.
- **Offline / client-site use is covered with `eta vendor`.** The workbench is demoed in client settings where `git`/`curl` access at build time can't be assumed.

Risks that remain, and how they are handled:

| Risk | Impact | Mitigation |
|---|---|---|
| **Lockstep versions.** Packages use core internals, so every core minor needs a package release | Two releases per core minor | `release-package` script makes it a short routine. Rule: core patch releases must not change the internal headers the packages use. Long term: a stable C ABI in `sdk.h`. Out of scope here; consider it once there are third-party packages. |
| **Platforms with no prebuilt binary** (arm64 Linux, macOS currently have zero SHA-256s) | `eta build` fails there | Clear error naming the platform. The README lists supported platforms. Building from source stays possible through the eta-packages CMake. |
| **Git tags can be moved** | A tag could change under a user | `eta.lock` pins the SHA, and the SHA-256 in the pinned `eta.toml` covers the binary. Moving a tag affects only `eta update`. |
| **Supply chain.** Binaries downloaded at build time | Tampered asset | https only. The SHA-256 comes from the pinned git commit, not from the download source. A mismatch deletes the file and fails. |
| **`git` / `curl` missing** | `eta build` fails | Windows 10+ ships `curl.exe`. Check for `git` and say clearly when it's missing. `eta vendor` for offline use. |
| **Users on 0.3.x upgrading** | Imports of `db.duckdb` fail | Breaking note in the release notes with the snippet. The core module loader's "module not found" error for `db.*`, `ml.*`, `net.*` suggests adding the package. |
| **History move** | Mistake rewriting the eta repo | `filter-repo` runs on a throwaway copy only. The eta repo just gets ordinary `git rm` commits. |

Decided:

- **`demo/risk-workbench` stays in core** (2026-12-14). It uses no packages.
- **The breaking core release is `0.4.0`** (2026-12-14).
- **The cookbook stays in core, except the package examples** (2026-12-14). The remaining ~75 examples use only the language and stdlib, and core's cookbook runner tests double as its end-to-end tests. The DuckDB, LightGBM and HTTP examples move to an `examples/` folder inside each package, are tested there, and are versioned with the package.
- **No separate eta-cookbook repo for now** (2026-12-14). Revisit if the cookbook grows into tutorials that combine several packages. It has no build wiring apart from the test runner and install rule, so splitting it off later with `filter-repo` takes under a day.

- **One packages repo** (2026-12-14), with packages in subdirectories (`subdir`): one CI and one place to pin core. It is `github.com/lewismj/eta-packages`, checked out at `C:\Users\lewis\develop\eta-packages` and currently empty.

## 5. Estimate

| Step | Effort |
|---|---|
| 1. Non-bundled primitives | 4–6 d |
| 2. Package manager (tag, subdir, url, lockfile v2) | 3–4 d |
| 3. Move stdlib native | 1 d |
| 4. Create eta-packages | 3–4 d |
| 5. Remove packages from core | 2–3 d |
| 6. Release in order | 1 d |
| 7. Workbench on tags | ½ d |
| 8. Final check | ½ d |
| **Total** | **~3 weeks** |

Steps 1–3 can be built and released independently. Each is useful on its own, even if the split stops there.
