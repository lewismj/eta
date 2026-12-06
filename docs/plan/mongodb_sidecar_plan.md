# MongoDB Native Sidecar Plan

[Back to README](../../README.md) ·
[Stdlib Reference](../stdlib.md) ·
[Architecture](../architecture.md) ·
[Packaging](../packaging.md)

> **Status.** Proposed implementation plan for a MongoDB client for
> Eta, shipped as the native sidecar package `eta-mongodb`. It exposes
> the module `db.mongodb`. An implementer should be able to carry out
> this plan end to end without any other planning document.

---

## 1) Goals and non-goals

### Goals

1. Give Eta programs a MongoDB client as `(import db.mongodb)`. It
   covers connecting, CRUD, queries with cursors, aggregation, indexes,
   bulk writes, raw commands and (M3) multi-document transactions.
2. Ship it as a **sidecar native package**, like `eta-duckdb` and
   `eta-http`. The core interpreter must build and run without the
   MongoDB driver.
3. Load lazily. The manifest declares its primitives, so a program
   that never calls MongoDB never loads the sidecar or its driver DLLs.
4. Represent documents the way `std.json` already does: objects as
   hash maps, arrays as vectors and strings as strings. A program that
   reads JSON over `net.http` and a program that reads MongoDB see the
   same shapes.
5. Keep BSON types that JSON cannot express (ObjectId, Date, Int64,
   Decimal128, Binary, Timestamp, Regex) **lossless** across a round
   trip, as small tagged Eta values.
6. Make handles safe to use from actors. A client handle can be passed
   to any actor VM in the process and used there concurrently.
7. Provide a column-shaped read, `mongo:find-columns`, for analysis
   work. It returns the same shape as `duckdb:query-columns`, so the
   results feed `std.stats`, `std.linalg` and `std.chart` directly.

### Non-goals (v1)

1. **No** client-side field-level encryption or Queryable Encryption.
   Both need `libmongocrypt` and a key-management setup.
2. **No** GridFS. Large binary blobs belong in object storage; see
   `s3_sidecar_plan.md`.
3. **No** change streams in v1. They are listed in M5.
4. **No** ODM or schema layer. Documents are plain data.
5. **No** Kerberos/GSSAPI or LDAP (PLAIN) authentication in v1.
   SCRAM-SHA-256, SCRAM-SHA-1 and X.509 cover Atlas and self-hosted
   deployments. AWS IAM authentication (`MONGODB-AWS`) is in M5.
6. **No** auto-import from the prelude.

---

## 2) Where this slots in the codebase

The package follows the `eta-duckdb` layout exactly, as a sibling under
`packages/db/native/`.

| Concern | Path | Action |
| --- | --- | --- |
| Package root | `packages/db/native/mongodb/` | NEW |
| Package manifest | `packages/db/native/mongodb/eta.toml` | NEW |
| Package CMake driver | `packages/db/native/mongodb/CMakeLists.txt` | NEW |
| Upstream fetch helper | `packages/db/native/mongodb/cmake/FetchMongoC.cmake` | NEW |
| Sidecar staging helper | `packages/db/native/mongodb/cmake/StageMongoSidecar.cmake` | NEW |
| Extension entry | `src/eta/mongodb/mongodb_extension.cpp` | NEW |
| Metadata (ids, versions) | `src/eta/mongodb/mongodb_metadata.h` | NEW |
| Primitive bindings | `src/eta/mongodb/mongodb_primitives.{h,cpp}` | NEW |
| Client/cursor/session registry | `src/eta/mongodb/mongodb_registry.{h,cpp}` | NEW |
| BSON ⇄ extended JSON helpers | `src/eta/mongodb/mongodb_bson.{h,cpp}` | NEW |
| Eta module | `src/db/mongodb.eta` | NEW |
| Pre-built artefacts | `libs/{amd64,arm64}/` | NEW |
| Eta tests | `tests/eta/mongodb_*.test.eta` + `run_mongodb_eta_smoke.cmake` | NEW |
| C++ unit tests | `tests/unit/mongodb_bson_tests.cpp`, `mongodb_registry_tests.cpp` | NEW |
| Package README | `packages/db/native/mongodb/README.md` | NEW |
| Stdlib reference | `docs/stdlib/db-mongodb.md` | NEW |
| Stdlib index | `docs/stdlib.md` | EDIT |
| Cookbook example | `cookbook/db/mongodb-trades.eta` | NEW |
| Build doc | `docs/build.md` | EDIT (one bullet) |
| Release notes | `docs/release-notes.md` | EDIT (one bullet) |

The top-level `CMakeLists.txt` does not change. Native packages build
from their own `CMakeLists.txt`, as `eta-duckdb` does.

---

## 3) Dependency: the MongoDB C driver

### 3.1 Choice

| Option | Verdict |
| --- | --- |
| **mongo-c-driver** (`libmongoc` + `libbson`), Apache-2.0 | **Chosen.** This is MongoDB's official driver and is maintained by MongoDB Inc. Its plain C ABI avoids C++ ABI coupling between MSVC, libstdc++ and libc++. `libbson` converts BSON to and from extended JSON, which §5.4 relies on. It uses native TLS on every platform (§3.3). |
| mongo-cxx-driver | Rejected. It is a C++ layer *on top of* the C driver, which means more ABI surface and nothing we need. |
| Speaking the wire protocol ourselves (OP_MSG over nng/sockets) | Rejected. SCRAM, TLS, server discovery and monitoring (SDAM), retryable writes and sessions are a large surface that we would then have to keep correct. |

### 3.2 Pin and release cadence (verify in M0)

Per the project's dependency-vetting rule, M0 starts by recording the
current release, its date and the recent cadence from
`https://github.com/mongodb/mongo-c-driver/releases`. Public listings
consulted while writing this plan disagree about the exact latest 2.x
patch version, so **do not copy a version number from this document**.
Read it from the releases page.

| Setting | Value |
| --- | --- |
| `ETA_MONGOC_VERSION` | Latest stable **2.x** at M0 (record the date here) |
| `ETA_MONGOC_GIT_TAG` | The matching tag |
| Source | `https://github.com/mongodb/mongo-c-driver.git` |
| License | Apache-2.0 (compatible with the MIT distribution, and needs the NOTICE carried in the bundle) |

Expectation to confirm: the driver ships frequent patch releases on
the 2.x line, including security fixes. That suits the project. A
CVE in the driver means a sidecar rebuild with a new pin, and the M4
release checklist (§9) includes that step.

### 3.3 Build configuration (`FetchMongoC.cmake`)

```cmake
include(FetchContent)

set(ENABLE_TESTS               OFF CACHE BOOL   "" FORCE)
set(ENABLE_EXAMPLES            OFF CACHE BOOL   "" FORCE)
set(ENABLE_MAN_PAGES           OFF CACHE BOOL   "" FORCE)
set(ENABLE_HTML_DOCS           OFF CACHE BOOL   "" FORCE)
set(ENABLE_UNINSTALL           OFF CACHE BOOL   "" FORCE)
set(ENABLE_STATIC              ON  CACHE STRING "" FORCE)  # link into eta_mongodb
set(ENABLE_SHARED              OFF CACHE STRING "" FORCE)
set(ENABLE_SASL                OFF CACHE STRING "" FORCE)  # no Kerberos in v1
set(ENABLE_CLIENT_SIDE_ENCRYPTION OFF CACHE STRING "" FORCE)
set(ENABLE_SNAPPY              OFF CACHE STRING "" FORCE)
set(ENABLE_ZSTD                OFF CACHE STRING "" FORCE)
set(ENABLE_SRV                 ON  CACHE STRING "" FORCE)  # mongodb+srv:// (Atlas)
if(WIN32)
  set(ENABLE_SSL WINDOWS CACHE STRING "" FORCE)            # SChannel
elseif(APPLE)
  set(ENABLE_SSL DARWIN  CACHE STRING "" FORCE)            # Secure Transport
else()
  set(ENABLE_SSL OPENSSL CACHE STRING "" FORCE)
endif()

FetchContent_Declare(mongo_c_driver
  GIT_REPOSITORY https://github.com/mongodb/mongo-c-driver.git
  GIT_TAG        ${ETA_MONGOC_GIT_TAG}
  GIT_SHALLOW    TRUE
  EXCLUDE_FROM_ALL
  SYSTEM)
FetchContent_MakeAvailable(mongo_c_driver)
```

The driver is linked **statically** into `eta_mongodb.{dll,so,dylib}`,
so the sidecar ships as one file. `eta-http` does the same with
libcurl. The package also supports a system install through
`find_package(mongoc <major> CONFIG)` when `ETA_MONGODB_FETCH_UPSTREAM`
is OFF, using the same switch pattern as the HiGHS plan.

M0 checks the following, and records the result in §11:

1. The exact option names for the pinned tag. Upstream renamed several
   options during the 1.x to 2.x transition.
2. Whether SCRAM-SHA-256 SASLprep still needs ICU. The expectation is
   that it does not, and ICU must stay out of the bundle.
3. That `mongodb+srv://` resolves through the platform DNS API on
   every target, with no extra dependency.

---

## 4) Concurrency and handle model

1. **One `mongoc_client_pool_t` per `mongo:connect`.** The pool is
   thread-safe. Each primitive call pops a `mongoc_client_t`, runs
   the operation and pushes the client back. Clients are not
   thread-safe, but because no client is held between calls this does
   not matter.
2. **Handles are numeric ids** in a process-wide registry guarded by
   a mutex, as `eta-duckdb` does. Numbers can be sent between actors,
   so a supervisor can open one pool and hand it to a worker pool
   (`std.actor`, `pool:*`). Ids are never reused within a process, so
   a stale id fails cleanly with `mongo:closed`.
3. **Cursors and sessions** have their own registries. A cursor holds
   its client (popped from the pool) until the cursor is exhausted or
   closed. Holding a client this way is required, because getMore must
   go to the same server. The pool's `maxPoolSize` bounds how many
   cursors can be open at once. A cursor belongs to the thread that
   opened it. Using it from another actor raises `mongo:wrong-thread`
   rather than corrupting state.
4. **Finalisation.** `mongo:close!` is explicit. Cursors that are
   still open when their client is closed are killed and freed. At
   process exit the registry destroys every pool (in an `atexit` in the
   sidecar) and then calls `mongoc_cleanup()`.
5. **Entrypoint is per-runtime.** The SDK calls the entrypoint once
   for each runtime (main VM and every actor VM). `mongoc_init()` runs
   once per process behind a `std::once_flag`. Registration is
   idempotent per runtime context, as described in `sdk.h`.
6. **Blocking.** Calls block the calling VM, as DuckDB calls do. For
   concurrency, use actors. Every operation honours the timeouts in the
   URI and options (`serverSelectionTimeoutMS`, `socketTimeoutMS`,
   `maxTimeMS`), so a call never blocks forever. Cancelling through
   `pool:cancel!` is an open question (§11.4).

---

## 5) Native sidecar: C++ surface

### 5.1 Manifest (`eta.toml`)

```toml
[package]
name = "eta-mongodb"
version = "0.1.0"
license = "MIT"
description = "MongoDB client for Eta (db.mongodb), backed by the MongoDB C driver."

[compatibility]
eta = ">=0.3, <0.8"

[native]
kind = "sidecar"
abi = "eta-native-v1"
id = "eta.mongodb.sidecar"
entry = "eta_register_mongodb_extension_v1"
# Declared primitives make the sidecar load on first call. Must match
# what the library registers (checked by a unit test, §7.1 U6).
primitives = [
  "%mongo-version/0",
  "%mongo-connect/2",
  "%mongo-close!/1",
  "%mongo-ping/1",
  "%mongo-list-databases/1",
  "%mongo-list-collections/2",
  "%mongo-command/4",
  "%mongo-insert/5",
  "%mongo-find/5",
  "%mongo-aggregate/5",
  "%mongo-cursor-next/2",
  "%mongo-cursor-close!/1",
  "%mongo-update/6",
  "%mongo-delete/5",
  "%mongo-count/5",
  "%mongo-distinct/6",
  "%mongo-bulk-write/5",
  "%mongo-index-create/5",
  "%mongo-index-drop/4",
  "%mongo-collection-drop/3",
  "%mongo-session-start/2",
  "%mongo-session-end!/1",
  "%mongo-txn-start!/2",
  "%mongo-txn-commit!/1",
  "%mongo-txn-abort!/1",
  "%mongo-last-error/1",
]

[[native.targets]]
triple = "x86_64-pc-windows-msvc"
artifact = "libs/amd64/eta_mongodb.dll"
sha256 = "0000000000000000000000000000000000000000000000000000000000000000"

[[native.targets]]
triple = "x86_64-unknown-linux-gnu"
artifact = "libs/amd64/libeta_mongodb.so"
sha256 = "0000000000000000000000000000000000000000000000000000000000000000"

# aarch64-linux, x86_64/aarch64-darwin: as eta-duckdb, placeholder
# SHAs until a runner builds them.
```

### 5.2 Wire format between Eta and the sidecar

Documents cross the boundary as **relaxed extended JSON (EJSON v2)
strings**:

- **Eta → sidecar.** The `db.mongodb` wrapper encodes filters,
  updates, documents, pipelines and options as JSON text (§6.3). The
  sidecar parses that text with `bson_init_from_json`, which accepts
  extended JSON, so `{"$oid": "…"}`, `{"$date": …}` and
  `{"$numberLong": "…"}` become real BSON types.
- **Sidecar → Eta.** The sidecar writes each result document with
  `bson_as_relaxed_extended_json`. The wrapper then decodes it with
  `json:read-string` (`'keep-integers-exact? #t`) and replaces the
  remaining `$`-wrappers with tagged values.

Why JSON text rather than building Eta values in C++:

1. libbson already provides both directions, and both are lossless in
   EJSON. We write no BSON walker in v1.
2. The sidecar needs only the existing `make_eta_string` and
   `make_eta_fixnum` helpers (`duckdb_value_helpers.h`). It needs no
   new value-construction API for hash maps or vectors.
3. It reuses `std.json`'s tested decoder and its object/array
   conventions.

To keep FFI crossings low, `%mongo-cursor-next` returns a **whole
batch** as one JSON array string (`[doc, doc, …]`), up to `n`
documents, or `#f` when the cursor is exhausted. M4 measures the cost
(§7.3 P1). If decoding dominates, M5 adds a direct BSON → Eta builder
for the hot path and leaves the public API unchanged.

### 5.3 Primitive surface

`client`, `cursor` and `session` are fixnum ids. `db` and `coll` are
strings. `*-json` arguments are EJSON text, with `""` meaning "none".
All results are strings, fixnums, booleans or `#f`.

| Primitive | Description |
| --- | --- |
| `%mongo-version` | Driver version string (`mongoc_get_version()`). |
| `%mongo-connect uri opts-json` | Parse `uri` (`mongodb://` or `mongodb+srv://`), apply pool options (TLS CA file, app name, `maxPoolSize`) and create the pool. Returns a client id. **Does not** contact the server. |
| `%mongo-close! client` | Kill that client's cursors, end its sessions and destroy the pool. |
| `%mongo-ping client` | `{ping: 1}` on `admin`. Returns `#t` or raises. Use it to fail fast. |
| `%mongo-list-databases client` | JSON array of database descriptors. |
| `%mongo-list-collections client db` | JSON array of collection descriptors. |
| `%mongo-command client db cmd-json opts-json` | `runCommand`; returns the reply document. |
| `%mongo-insert client db coll docs-json opts-json` | `docs-json` is an array. Uses `insert_one` when the array has one element and `insert_many` otherwise. Returns `{"insertedIds": […]}`, with server-generated `_id`s filled in. |
| `%mongo-find client db coll filter-json opts-json` | Opts carry projection, sort, skip, limit, batchSize, maxTimeMS, hint, collation and session. Returns a cursor id. |
| `%mongo-aggregate client db coll pipeline-json opts-json` | Returns a cursor id. |
| `%mongo-cursor-next cursor n` | Next ≤ `n` documents as a JSON array, or `#f` when exhausted. At exhaustion the cursor closes itself. |
| `%mongo-cursor-close! cursor` | Kill a cursor early. A no-op if it is already closed. |
| `%mongo-update client db coll filter-json update-json opts-json` | Opts carry `many`, `upsert`, `arrayFilters`, `replace` and session. An update document or a pipeline is accepted. When `replace` is set, the call uses `replace_one`. Returns `{matched, modified, upsertedId}`. |
| `%mongo-delete client db coll filter-json opts-json` | Opts carry `many` and session. Returns `{deleted}`. |
| `%mongo-count client db coll filter-json opts-json` | `count_documents`, or `estimated_document_count` when `filter-json` is `""` and opts has `estimated`. |
| `%mongo-distinct client db coll field filter-json opts-json` | JSON array of values. |
| `%mongo-bulk-write client db coll ops-json opts-json` | Ordered or unordered bulk of `insertOne`, `updateOne`, `updateMany`, `replaceOne`, `deleteOne` and `deleteMany` ops. Returns per-kind counts and `upsertedIds`. Uses the 2.x bulk-write API. |
| `%mongo-index-create client db coll keys-json opts-json` | `keys-json` must keep key order (§6.4). Returns the index name. |
| `%mongo-index-drop client db coll name` | Drop one index. |
| `%mongo-collection-drop client db coll` | Drop a collection. Missing collections are not an error. |
| `%mongo-session-start client opts-json` | Start a session (causal consistency on by default). Returns a session id. |
| `%mongo-session-end! session` | End the session. Aborts any open transaction. |
| `%mongo-txn-start! session opts-json` | Start a transaction (read/write concern, read preference). |
| `%mongo-txn-commit! session` | Commit. Retries `UnknownTransactionCommitResult` once, as the drivers spec requires. |
| `%mongo-txn-abort! session` | Abort. |
| `%mongo-last-error client-or-#f` | Last error text, or `#f`. |

Sessions are passed into operations through a reserved option key,
`{"$etaSession": <id>}`. The sidecar removes that key and calls
`mongoc_client_session_append` on the real opts. The key never
reaches the server.

### 5.4 Errors

Every failure raises a runtime error whose message starts with a
stable prefix, `mongo:<operation>:` (as `duckdb:` errors do), followed
by the driver's `bson_error_t` message. The wrapper adds a symbol
category taken from `domain`/`code`, which callers can match on:

| Category | Source |
| --- | --- |
| `mongo:connection` | Server selection timeout, DNS/SRV failure, TLS handshake |
| `mongo:auth` | Authentication failed |
| `mongo:duplicate-key` | Server code 11000/11001 |
| `mongo:write-conflict` | Code 112, or the `TransientTransactionError` label |
| `mongo:timeout` | `MaxTimeMSExpired` (50) or a socket timeout |
| `mongo:invalid-json` | `bson_init_from_json` failed. The message names the argument. |
| `mongo:closed` | Use of a closed or unknown client, cursor or session id |
| `mongo:wrong-thread` | A cursor or session used from a thread other than its owner |
| `mongo:server` | Any other server error. `code` and `codeName` are kept in the message. |

Write errors on bulk and many-inserts report the index of the failing
operation. Retryable reads and writes are on by default (the driver's
default). The sidecar does not add its own retries.

### 5.5 Logging and secrets

1. Driver logging goes through `mongoc_log_set_handler` to the same
   channel `eta-lightgbm` uses. The default is `warning`. The
   `ETA_MONGODB_LOG` variable or a connect option sets the level.
2. Passwords in URIs are **never** logged or put into error messages.
   `%mongo-connect` errors print the URI with the userinfo removed
   (`mongodb://***@host/…`). The registry keeps only the pool. It does
   not keep the URI string.
3. Credentials can also come from the environment
   (`ETA_MONGODB_URI`). The wrapper reads it, so URIs don't need to be
   written into source files.

---

## 6) Eta side: `db.mongodb`

### 6.1 Public API

```scheme
(module db.mongodb
  (export
    ;; connection
    mongo:connect mongo:close! mongo:ping mongo:with-client
    mongo:list-databases mongo:list-collections mongo:command
    ;; collections (a plain record: client + db + name)
    mongo:collection mongo:collection?
    ;; CRUD
    mongo:insert-one! mongo:insert-many!
    mongo:find mongo:find-one mongo:find-columns
    mongo:update-one! mongo:update-many! mongo:replace-one!
    mongo:delete-one! mongo:delete-many!
    mongo:count mongo:estimated-count mongo:distinct
    mongo:aggregate mongo:bulk-write!
    ;; cursors
    mongo:cursor mongo:cursor-next mongo:cursor-close!
    mongo:cursor-for-each mongo:cursor->list
    ;; indexes, collections
    mongo:create-index! mongo:drop-index! mongo:drop-collection!
    ;; transactions (M3)
    mongo:with-session mongo:with-transaction
    ;; BSON types
    mongo:oid mongo:oid? mongo:oid->string mongo:oid-timestamp
    mongo:date mongo:date? mongo:date->epoch-ms
    mongo:int64 mongo:int64? mongo:decimal mongo:decimal?
    mongo:binary mongo:binary? mongo:timestamp mongo:regex
    mongo:last-error))
```

### 6.2 Quick start

```scheme
(import db.mongodb)

(define client (mongo:connect (or (getenv "ETA_MONGODB_URI")
                                  "mongodb://localhost:27017")))
(define trades (mongo:collection client "desk" "trades"))

(mongo:insert-many! trades
  (list (hash-map "sym" "ES" "qty" 2  "px" 5021.25)
        (hash-map "sym" "NQ" "qty" -1 "px" 17880.5)))

(mongo:find trades (hash-map "qty" (hash-map "$gt" 0))
            '((sort . (("px" . -1))) (limit . 10)))
;; => (#<hash-map {"_id" #<oid 6650…> "sym" "ES" "qty" 2 "px" 5021.25}>)

(mongo:aggregate trades
  (vector (hash-map "$group" (hash-map "_id" "$sym"
                                       "n" (hash-map "$sum" 1)))))

(mongo:close! client)
```

`mongo:find` returns every matching document as a list. For a large
result set, use `mongo:cursor` or `mongo:cursor-for-each`, which pull
batches of `batch-size` documents (default 1000).

### 6.3 Value mapping (normative)

| BSON | Eta (read) | Eta (write) accepts |
| --- | --- | --- |
| document | hash map (string keys) | hash map, or **alist** (keeps order, §6.4) |
| array | vector | vector or proper list |
| string | string | string, symbol (written as string) |
| int32 / int64 | exact integer | exact integer: int32 if it fits, int64 otherwise |
| double | flonum | flonum |
| bool | `#t` / `#f` | `#t` / `#f` |
| null | `'()` | `'()` (same as `std.json`) |
| ObjectId | `(mongo:oid "hex")` tagged value | same |
| Date | `(mongo:date epoch-ms)` tagged value | same, or a `std.time` instant (M2) |
| Int64 (explicit) | plain exact integer | `(mongo:int64 n)` to force int64 when it fits int32 |
| Decimal128 | `(mongo:decimal "1.10")` (string-backed, exact) | same |
| Binary | `(mongo:binary subtype bytevector)` | same; a bare bytevector means subtype 0 |
| Timestamp | `(mongo:timestamp t i)` | same |
| Regex | `(mongo:regex pattern flags)` | same |
| MinKey / MaxKey / undefined / DBPointer / code | tagged `(mongo:other "<ejson>")` passthrough | same (round-trips unchanged) |

Tagged values are small records defined in `db.mongodb`. They print
readably and compare with `equal?`. The decoder walks the decoded JSON
once and replaces any single-key hash map whose key is a known `$`
wrapper (`$oid`, `$date`, `$numberDecimal`, `$binary`, `$timestamp`,
`$regularExpression`, `$minKey`, …) with its tagged value. A user field
whose name starts with `$` and that is not one of those wrappers is
left as it is.

### 6.4 Key order

BSON documents are ordered, and order matters for sort specs, index
keys and commands (`{a: 1, b: -1}` is not the same index as
`{b: -1, a: 1}`). Eta hash maps are unordered. Therefore:

1. Every write-side argument accepts an **alist**, which is encoded in
   its own order. The docs use alists for `sort`, index `keys` and
   commands, and the wrapper **rejects a hash map with more than one
   key** for those three arguments, raising `mongo:ambiguous-order`.
2. The read side returns hash maps by default. The option
   `'(ordered . #t)` on `find`, `aggregate` and `cursor` returns
   **alists** in server order instead. The wrapper uses a JSON
   decoder mode that keeps order (§11.2).

### 6.5 Options

Options are alists with symbol keys. The wrapper converts them from
Eta naming to the driver's camelCase (`'batch-size` ↔ `batchSize`,
`'max-time-ms` ↔ `maxTimeMS`), the same normalisation the HiGHS plan
uses. Unknown option keys raise an error rather than being passed
through silently, which catches typos such as `'limt`.

### 6.6 Column reads for analysis

```scheme
(mongo:find-columns trades (hash-map) '("sym" "px" "qty"))
;; => (("sym" string #("ES" "NQ"))
;;     ("px"  double #(5021.25 17880.5))
;;     ("qty" int    #(2 -1)))
```

This has the same shape as `duckdb:query-columns`. Missing fields
are `#f`. Dotted paths (`"fill.px"`) are allowed. A column's type is
the widest type seen in it (`int` < `double`, anything else is
`string` text). In v1 the function is implemented in Eta over the
cursor, with a projection pushed down to the server. M5 may move it
into C++ if §7.3 P2 shows that is needed.

---

## 7) Test plan

### 7.1 C++ unit tests (no server needed)

| # | Test | Pass condition |
| --- | --- | --- |
| U1 | EJSON round trip of every BSON type in §6.3 through `mongodb_bson` | byte-identical BSON after JSON → BSON → JSON → BSON |
| U2 | `$etaSession` key removal | removed from opts; other keys and their order unchanged |
| U3 | URI redaction | the password never appears in any error text produced by a failed connect |
| U4 | Registry: ids never reused; operations on closed ids → `mongo:closed` | as stated |
| U5 | Registry: close client with open cursors/sessions | all freed (checked under ASan/CRT debug heap on CI) |
| U6 | Declared vs registered primitives | the set in `eta.toml` equals the set the entrypoint registers |

### 7.2 Eta tests against a live server

The tests run when `ETA_MONGODB_TEST_URI` is set and are skipped (and
reported as skipped) otherwise, as the `eta-http` loopback tests do.
CI starts `mongo:<pinned major>` in a container as a **single-node
replica set**, which transactions need. Each run uses its own database
name (`eta_test_<pid>_<time>`) and drops it afterwards.

| # | Test | Pass condition |
| --- | --- | --- |
| E1 | connect, ping, close; using the client after close | ping `#t`; then `mongo:closed` |
| E2 | insert-one / find-one round trip of every type in §6.3 | `equal?` to the original |
| E3 | insert-many 10 000 docs; cursor with batch-size 500 | 10 000 docs in 20 batches; cursor closed at the end |
| E4 | update-one/many, upsert, replace, delete-one/many | reported counts match the documents actually changed |
| E5 | unique index + duplicate insert | `mongo:duplicate-key` raised |
| E6 | sort by an alist with two keys; hash map with two keys for sort | correct order; `mongo:ambiguous-order` |
| E7 | aggregate `$group`/`$sort` | expected groups |
| E8 | bulk-write mixed ordered, with one failing op | earlier ops applied; error names the failing index |
| E9 | transaction commit and abort | committed writes visible; aborted writes not |
| E10 | two actors share one client id, 1 000 inserts each | 2 000 documents; no crash; one pool |
| E11 | cursor used from a second actor | `mongo:wrong-thread` |
| E12 | find-columns on mixed int/double field | type `double`, values exact |
| E13 | `maxTimeMS` 1 on a slow `$where`/sleep | `mongo:timeout` |

### 7.3 Performance (recorded, not gated in v1)

| # | Measurement |
| --- | --- |
| P1 | Read 100 000 small documents: time in the driver, in EJSON text and in `json:read-string` |
| P2 | `find-columns` for 1 000 000 docs × 3 numeric fields, against `duckdb:query-columns` over the same data in Parquet |

If P1 shows that JSON decoding takes more than ~50% of the time, M5
starts the direct BSON → Eta builder.

---

## 8) Documentation deliverables

1. `packages/db/native/mongodb/README.md`, in the same shape as the
   DuckDB README: a table of opening, CRUD, cursors, types and errors.
2. `docs/stdlib/db-mongodb.md`, the reference. It covers §6.3 value
   mapping and §6.4 key order prominently, because those are the parts
   that surprise people.
3. `docs/stdlib.md`: one line under "Databases", next to `db.duckdb`.
4. `cookbook/db/mongodb-trades.eta`: insert fills, aggregate P&L by
   symbol, `find-columns` into `std.stats`, plot with `std.chart`.
5. `docs/build.md`: the optional-package bullet with
   `-DETA_MONGODB_FETCH_UPSTREAM=ON` and the build cost.

---

## 9) Build and packaging touchpoints

1. `packages/db/native/mongodb/CMakeLists.txt`: copy it from
   `eta-duckdb` (eta_core import, `MODULE` library,
   `ETA_NATIVE_EXPORT_SYMBOLS`, unit-test target), swap the upstream
   for §3.3, and stage into `libs/<arch>/`.
2. `scripts/build_packages.*`: add `db/mongodb` to the package list.
3. `scripts/build-release.*`: include the sidecar in the bundle. Like
   DuckDB, it costs nothing until first use because of lazy loading.
   The bundle must carry the Apache-2.0 `NOTICE`/`COPYING` from the
   driver.
4. `scripts/check-windows-bundle.ps1` / `check-unix-bundle.sh`: add
   the artefact to the allow-list.
5. SHA-256s in `eta.toml` are filled in by the existing lock flow once
   the release artefacts are frozen.
6. Release checklist: one line, "check mongo-c-driver advisories;
   bump pin if any".

---

## 10) Phased delivery

### M0: Vetting and scaffolding (1 day)

1. Record the pin, its date and the release cadence in §3.2. Confirm
   the M0 items in §3.3.
2. Copy the `eta-duckdb` skeleton. Add `eta.toml` with placeholder
   SHAs, an entrypoint that registers `%mongo-version` only, and the
   `(module db.mongodb …)` stub.
3. Build against the fetched driver on Windows and Linux.

Gate: `(import db.mongodb)` then `(mongo:version)` loads the sidecar
lazily and prints the driver version. U6 passes.

### M1: Connect, CRUD, cursors (3 days)

1. Registry (§4), EJSON helpers (§5.2), errors (§5.4), redaction
   (§5.5).
2. Primitives for connect, close, ping, insert, find, cursor-next,
   cursor-close, update, delete, count and last-error.
3. Wrapper: value mapping (§6.3), options (§6.5), CRUD and cursor API.
4. Tests U1–U5 and E1–E5. Bring up the CI container job.

Gate: E1–E5 green on Windows and Linux against the container.

### M2: Aggregation, indexes, bulk, order (2 days)

1. Aggregate, distinct, bulk-write, index create/drop, collection
   drop, command, list-databases and list-collections.
2. Alist inputs and the `ordered` read mode (§6.4). Accept a
   `std.time` instant for dates.
3. Tests E6–E8 and E13.

Gate: E6–E8 and E13 green.

### M3: Sessions, transactions, actors (2 days)

1. Session and transaction primitives. `mongo:with-transaction`
   retries the whole body on `TransientTransactionError`, up to a
   bounded time (120 s by default, as the drivers spec says).
2. Thread-ownership checks for cursors and sessions.
3. Tests E9–E11.

Gate: E9–E11 green, including under the actor stress test E10 run 20
times.

### M4: Columns, docs, release (2 days)

1. `mongo:find-columns` (§6.6). Test E12.
2. Performance runs P1 and P2, with the numbers recorded in §7.3.
3. README, stdlib reference, cookbook and build-doc bullet.
4. Packaging (§9). Freeze the SHAs for Windows and Linux x64.

Gate: a fresh checkout and `scripts/build_packages.*` produce a
loadable sidecar. The cookbook example runs against the container.
The bundle check is green.

### M5 (optional, later)

1. A direct BSON → Eta value builder, if P1 calls for it.
2. Change streams (`mongo:watch`) delivered to an actor mailbox.
3. `MONGODB-AWS` authentication, which shares the credential chain
   with `net.s3`.
4. `find-columns` in C++, if P2 calls for it.

---

## 11) Open questions and risks

1. **Option names and ICU (M0).** The 2.x CMake option names and
   whether SASLprep pulls in ICU must be confirmed against the pinned
   tag. If ICU would be needed, SCRAM-SHA-256 with non-ASCII passwords
   becomes a documented limitation rather than a reason to bundle ICU.
2. **Ordered JSON decode.** §6.4's `ordered` mode needs `std.json` to
   decode objects as alists in source order. If `json:read-string`
   has no such mode, add one: a small, separately useful change to
   `std.json` landed as M2's first step.
3. **Integer width.** Values above the fixnum range must come back as
   exact integers (bignums) through `keep-integers-exact?`. Confirm in
   M1 that Eta's integer tower covers the full int64 range and that
   `std.json` writes exact integers with no `.0`. Otherwise an int
   field could silently turn into a double on a round trip.
4. **Cancellation.** A blocking call can't be interrupted by
   `pool:cancel!` today. A per-call `maxTimeMS` is the supported
   bound. Wiring cancellation to `mongoc_client_pool` shutdown is a
   later question.
5. **TLS on macOS.** The driver's `DARWIN` (Secure Transport) backend
   is deprecated by Apple. If upstream drops it, macOS builds switch
   to OpenSSL and the bundle gains that dependency on macOS only.
6. **Bundle size.** A static driver with TLS adds roughly 2–4 MB per
   platform, to be confirmed in M4. That is acceptable because of
   lazy loading.
7. **License.** Apache-2.0 requires the NOTICE file in redistributions.
   §9.3 covers it. Audit any transitive pieces (for example, a bundled
   `utf8proc` or `zlib`) in M4.

---

## 12) Acceptance checklist

- [ ] §3.2 records the pinned driver version, its release date and the
      recent cadence.
- [ ] `packages/db/native/mongodb/` matches §2.
- [ ] Every primitive in §5.3 is registered and declared (U6).
- [ ] `db.mongodb` exports every symbol in §6.1.
- [ ] U1–U6 pass with no server.
- [ ] E1–E13 pass against the CI replica-set container on Windows and
      Linux.
- [ ] No password appears in any log or error (U3, plus a manual check
      with `ETA_MONGODB_LOG=debug`).
- [ ] P1 and P2 are recorded.
- [ ] README, `docs/stdlib/db-mongodb.md`, stdlib index, cookbook
      example and build-doc bullet are written.
- [ ] Real SHA-256s exist for the Windows x64 and Linux x64 artefacts.
      The bundle check is green. The Apache-2.0 NOTICE is in the bundle.
