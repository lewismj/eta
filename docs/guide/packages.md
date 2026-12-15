# Packages

Eta package workflows are driven by `eta.toml` and `eta.lock`.

## Core commands

```console
eta add <pkg> --path <dir>
eta remove <pkg>
eta update
eta build
eta test
eta vendor
eta clean --all
```

## Where the packages live

From 0.4.0, Eta is split across three repositories:

| Repository | What it holds |
|---|---|
| [eta](https://github.com/lewismj/eta) | The language, its tools, the stdlib (with its own sidecars: log, stats, torch, nng, ui), the cookbook, and the Eta SDK for building native packages. |
| [eta-packages](https://github.com/lewismj/eta-packages) | Native packages, each released on its own tag with prebuilt sidecars: `eta-duckdb` (`db.duckdb`), `eta-lightgbm` (`ml.lightgbm`), `eta-http` (`net.http`). |
| eta-workbench | Showcase applications (Causal Lab, Portfolio Lab), built on released Eta and released packages. |

The Eta release bundle no longer contains DuckDB, LightGBM or HTTP. A
project that uses them adds them as git dependencies, pinned to a release
tag:

```toml
[dependencies]
eta-duckdb   = { git = "https://github.com/lewismj/eta-packages", tag = "duckdb-v0.2.0",   subdir = "db/duckdb" }
eta-lightgbm = { git = "https://github.com/lewismj/eta-packages", tag = "lightgbm-v0.2.0", subdir = "ml/lightgbm" }
eta-http     = { git = "https://github.com/lewismj/eta-packages", tag = "http-v0.2.0",     subdir = "net/http" }
```

or, from the project folder:

```console
eta add eta-duckdb --git https://github.com/lewismj/eta-packages --tag duckdb-v0.2.0 --subdir db/duckdb
```

`eta build` clones the repository at that tag (once, into the cache), pins
the commit in `eta.lock`, and downloads the package's prebuilt sidecar for
this machine (see [Prebuilt sidecars](#prebuilt-sidecars)). It needs `git`
and `curl` on the `PATH`. `eta vendor` then copies everything into the
project, so later builds work offline.

## Workspace selection flags

These flags are supported by workspace-aware commands (`tree`, `build`, `test`,
`bench`, `run`, `vendor`, `clean`, `update`, `add`, `remove`, `install`):

```console
--workspace
-p, --package <name>
--exclude <name>
--manifest-path <path>
```

Rules:

- `--workspace` selects all workspace members.
- `-p/--package` selects one or more named workspace members.
- `--exclude` is valid only with `--workspace`.
- `--manifest-path` points to an explicit package or workspace `eta.toml`.
- Single-target commands (`run`, `add`, `remove`, `install`) require exactly
  one selected package.

Default selection behavior:

- from a workspace member directory: default target is the current member;
  `--workspace` expands to all members.
- from a workspace root:
  - `default-members` (if configured) are used for aggregate commands,
  - otherwise rooted workspaces default to the root package,
  - otherwise virtual workspaces default to all members for aggregate commands.
- from a workspace non-member directory:
  - aggregate commands follow workspace-root defaults,
  - single-target commands require `-p/--package`.

## Eta version range

Every package states which Eta releases it works with:

```toml
[compatibility]
eta = ">=0.4, <0.5"
```

`eta run`, `test`, `build`, `bench` and the dependency commands refuse a
project when it, or any package it depends on, excludes the running Eta
(`eta --version`), naming the package, its range and the running version.
Set `ETA_IGNORE_COMPATIBILITY=1` to run it anyway, e.g. to try a package on a
newer Eta.

A range is comparators separated by commas, all of which must hold:
`>=V`, `>V`, `<=V`, `<V`, `=V` or a bare `V` (exact), `^V` (same major; for
0.x, same minor), `~V` (same minor), and `*`. Missing minor or patch
numbers are 0. A development build reports its `git describe` version
(`v0.2.1-14-gabc1234`), which counts as the release it follows (0.2.1);
pre-releases (`0.3.0-rc1`) sort before their release.

`eta new` and `eta init` write a range from the running Eta to its next
breaking release (`>=0.2.1, <0.3` on Eta 0.2.1). Before 1.0, each minor
release may break packages, so state an upper bound.

## Dependency source forms

```toml
[dependencies]
local_dep = { path = "../local_dep" }
git_dep = { git = "https://example.com/repo.git", rev = "0123456789abcdef0123456789abcdef01234567" }
tar_dep = { tarball = "../dep.tar.gz", sha256 = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef" }
```

`rev` must be a full 40-character git commit id. `sha256` must be a 64-character hex digest.

### Git tags, branches and subdirectories

A git dependency names exactly one of `rev`, `tag` or `branch`. `subdir`
takes a package from a folder of the repository, so one repository can hold
several packages:

```toml
[dependencies]
eta-duckdb = { git = "https://github.com/lewismj/eta-packages", tag = "duckdb-v0.2.0", subdir = "db/duckdb" }
eta-http   = { git = "https://github.com/lewismj/eta-packages", branch = "main", subdir = "net/http" }
```

- A tag or branch is resolved to a commit with `git ls-remote` the first
  time, and `eta.lock` pins that commit. Later builds use the pinned commit
  and do not go to the network; `eta update` asks the remote again and
  rewrites `eta.lock`.
- `subdir` is a relative path of `/`-separated names (no `.`, `..` or empty
  parts), and must hold the package's `eta.toml`.
- Packages taken from one repository at one commit share a single clone in
  the cache.
- `eta add <pkg> --git URL (--rev SHA | --tag NAME | --branch NAME) [--subdir PATH]`
  writes the same entry.

In `eta.lock`, a git source is `git+<url>#<commit>`, with `?tag=…` or
`?branch=…` and `&subdir=…` before the `#` when the manifest has them.

### Lockfile version

`eta` writes `eta.lock` as `version = 2`, which adds `native_url` and the
git source form above. It still reads version 1; the next `eta build` or
`eta update` that writes the lockfile writes version 2.

### Cache location

Git clones, tarballs and downloaded sidecars are cached in
`~/.eta/cache/modules`. Set `ETA_CACHE_DIR` to use `<ETA_CACHE_DIR>/modules`
instead, for example a fresh cache on a build machine.

`file://` git urls are refused unless `ETA_ALLOW_FILE_GIT=1` is set; they
are meant for tests and local mirrors.

## Native sidecar metadata

Package manifests can declare native sidecar artifacts:

```toml
[native]
kind = "sidecar"
abi = "eta-native-v1"
id = "example_native"
entry = "eta_register_extension_v1"

[[native.targets]]
triple = "x86_64-pc-windows-msvc"
artifact = "native/amd64/libs/eta_example_native.dll"
sha256 = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
```

Rules:

- `[native]` is valid only for manifests that also declare `[package]`.
- `kind`, `abi`, `id`, and `entry` are required.
- Each `[[native.targets]]` row requires `triple`, relative `artifact`, and `sha256`.
- Duplicate target triples in one package are rejected.
- `url` is optional: where to download the artifact when it is not in the
  package (see below). It must be `https://` (or `file://`, for tests and
  local mirrors).
- `primitives` is optional; see below.
- `blocking` is optional, and names only declared primitives; see below.

### Declared primitives: load on first call

A sidecar package can list the primitives its library registers:

```toml
[native]
kind = "sidecar"
abi = "eta-native-v1"
id = "eta.duckdb.sidecar"
entry = "eta_register_duckdb_extension_v1"
primitives = [
  "%duckdb-open/1",        # name/arity
  "%duckdb-query/2+",      # name/arity+ : also takes rest arguments
]
```

Such a package loads lazily. At startup the runtime reads its manifest,
reserves each declared name (so modules that use them compile) and loads
nothing. The first call to one of them loads the library: it picks the
build for this host, checks its `sha256`, runs its entrypoint, and checks
that the library registers exactly the declared primitives. Each later call
goes straight to the library. A program that never calls the package never
loads it.

If the library cannot be loaded, the call raises `runtime.native-unavailable`
(caught by `runtime.error` too), with the package name in its `package`
field and the reason in its message, for example:

    native package 'eta-duckdb' could not be loaded for %duckdb-open:
    no build for aarch64-apple-darwin (builds: x86_64-pc-windows-msvc, ...)

Other reasons: a missing library file, a `sha256` mismatch, an entrypoint
that fails, or a library whose primitives differ from the list. Every later
call to that package gives the same error; it is not retried.

The runtime looks for lazily loaded packages in three places, and the first
copy of a package found wins:

1. the project's locked dependencies (`eta.lock`);
2. packages on the module path;
3. packages placed in the Eta install's `packages/` folder
   (`<install>/packages/**`). These are available to every program, project
   or not, with no dependency declared; `eta run` and `eta test` also put
   their `src/` folders on a project's module path, after the project's own
   packages. Eta itself ships nothing there from 0.4.0 (before 0.4.0 it
   shipped DuckDB, LightGBM and HTTP there); a site install may add its own.
   A `packages/` folder left by an older install holds builds for that older
   Eta: delete it (the installers warn about it).

A package's primitives are never builtins: wherever the package is found,
they get extension slots, after the builtins, in the order the program finds
its packages. Compiled `.etac` bytecode (format 8 and later) names each
extension primitive a module uses, and the loader links it by name to this
program's slot. So a `.etac` runs whatever other packages the program has,
and in whatever order; the stdlib's `.etac` files use no package. If the
program has no package that provides a primitive the `.etac` uses (or one
with a different arity), the `.etac` is stale: it is recompiled from its
source when that is next to it, and otherwise the error names the missing
primitives.

Two packages that declare the same primitive stop the program at startup,
naming both. So does a declared name that is already a builtin or an
eagerly loaded sidecar's.

### Long-running primitives

A primitive may hold its thread for a long time (training a model, a large
batch prediction) without being marked. Every call runs on the calling
actor's own scheduler thread. If one call holds that thread past the stall
threshold while other actors are waiting, the scheduler gives the thread's
place to a new thread, so the waiting actors keep running (see the
`ETA_ACTOR_STALL_THRESHOLD_MS` setting in
[message passing](reference/message-passing.md)). A sidecar can rely on a
call starting and finishing on the same thread.

Eta 0.4.0 instead had a `blocking` list in `[native]`, naming the primitives
to run on separate "dirty" threads. Manifests that still have it load as
before (each name must be one of `primitives`, written without its arity,
and appear once), but the list has no effect.

Each runtime binds the library on its own first call: a spawned actor that
calls DuckDB loads (or, if another runtime already loaded it, binds) it for
its own VM. A sidecar that declares its primitives must therefore keep its
state per runtime, not in one global binding.

Packages that do not declare their primitives load eagerly, as below.

When present, lockfile package rows may also include:
`native_id`, `native_abi`, `native_entry`, `native_target_triple`,
`native_artifact_relpath`, and `native_sha256`.
The resolver selects the `[[native.targets]]` row matching the current target
triple when writing these lockfile fields.

### Prebuilt sidecars

A package taken from git or a tarball usually does not contain its built
sidecar. When the artifact file is missing, `eta build` (and `eta run`,
`eta install`, `eta vendor`) downloads it from the host target's `url`,
checks it against `sha256`, and puts it at `artifact` in the package:

```toml
[[native.targets]]
triple = "x86_64-pc-windows-msvc"
artifact = "native/eta_duckdb.dll"
sha256 = "…"
url = "https://github.com/lewismj/eta-packages/releases/download/duckdb-v0.2.0/eta_duckdb.dll"
```

- Downloads use `curl -L --fail` with https only, redirects included.
- A download that does not match `sha256` is deleted, and the build fails.
- Downloads are cached by sha256 in `<cache>/sidecars/<sha256>/`, so a
  second build does not download again.
- A package with no `[[native.targets]]` row for the host, or whose row has
  an all-zero `sha256`, fails with
  *"eta-duckdb has no prebuilt sidecar for aarch64-apple-darwin"*.
- `eta vendor` copies packages, sidecars included, so the vendored folder
  works without the cache.

### Building a native package: the Eta SDK

A sidecar links Eta's runtime (`eta_core`) and includes its headers. Each
release ships them as the Eta SDK, `eta-sdk-<version>-<platform>`: unpack it
into the Eta install (it adds `include/` and `lib/`), then, in the package's
CMake:

```cmake
find_package(Eta 0.4 REQUIRED)          # -DCMAKE_PREFIX_PATH=<eta install>
add_library(my_sidecar MODULE src/my_extension.cpp)
target_link_libraries(my_sidecar PRIVATE Eta::core)
```

`EtaConfig.cmake` also sets `ETA_EXECUTABLE`, `ETAI_EXECUTABLE`,
`ETA_STDLIB_DIR` and `ETA_HOST_TRIPLE`, for a package's tests. The SDK only
matches its own minor release (0.4.x), as a sidecar does at run time, and it
is a Release build. To build the SDK from a source tree:
`cmake --install build-release --component eta_sdk --prefix <eta install>`.
[eta-packages](https://github.com/lewismj/eta-packages) builds this way.

## Runtime sidecar loading

`etai`, `eta_repl`, and `etac` load sidecars before compile/run, except
those that declare their primitives (see above), which load on first call.

Package context behavior:

- Discover package/workspace context from the active start directory.
- Read `eta.lock`, build dependency closure from the active package, and select
  closure-reachable packages with complete `native_*` lockfile fields.
- Resolve `native_artifact_relpath` against each package root, enforce
  containment, verify `native_sha256`, then load in lockfile order.

Non-package behavior:

- The stdlib's own sidecars (`log`, `stats`, `torch`, `nng`, `ui`) live in
  `stdlib/native/*`, beside the stdlib's Eta modules, in the source tree and
  in an install. They are found from the module path (its `stdlib` folder or
  that folder's parent) and always load, with or without a package context.
- Installs from before 0.4.0 kept them in `packages/stdlib/native/*`; that
  folder is still searched.

Notes:

- Sidecars are loaded by manifest/lockfile metadata and artifact presence.
- Imports resolve normally; when an imported module depends on sidecar-backed
  primitives, those primitives must already be loadable through the current
  package or bundled context.
- Spawned actors (`std.actor` `spawn`, `std.actor.pool` workers) run in their
  own VM with their own heap, and get their own sidecar primitives: when an
  actor starts, each sidecar loaded so far binds again to the actor's VM. So
  `std.stats`, `std.torch` and other sidecar-backed modules work inside
  actors exactly as on the main thread. A sidecar's entrypoint is therefore
  called once per runtime, possibly from an actor's thread (see
  `eta/core/src/eta/native/sdk.h`).

## Layout

`eta build` writes artifacts to `.eta/target/<profile>/` for standalone packages.
In workspace mode, member artifacts use a shared layout:
`.eta/target/<profile>/<member-name>/...` under the workspace root.
`eta vendor` materializes dependencies under `.eta/modules/` in lockfile order
(workspace commands use the workspace root by default).
For non-workspace dependencies that carry native metadata, materialization
verifies `native_sha256` before commands proceed.

## Tooling integration

- `eta_repl`, `eta_lsp`, `eta_dap`, and `eta_jupyter` are workspace-aware:
  - from a workspace member, tooling resolves modules using the workspace root
    lockfile/modules roots plus workspace member source roots,
  - from a workspace root, tooling loads member roots from
    `[workspace].members` even when `eta.lock` is absent.
- LSP publishes package metadata diagnostics:
  - `eta-manifest` for `eta.toml` parse/validation/resolution issues.
  - `eta-lockfile` for `eta.lock` parse/validation issues.
- `eta/lockfile/explain` now includes workspace context fields
  (`context`, `workspaceManifestPath`, `packageManifestPath`, `lockfilePath`)
  when running in workspace mode.
- DAP launch defaults to `profile = "debug"` so source-level debugging keeps
  debug spans, while `eta build`/`eta run` continue to default to release.
