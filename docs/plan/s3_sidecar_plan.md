# S3 Native Sidecar Plan

[Back to README](../../README.md) ·
[Stdlib Reference](../stdlib.md) ·
[Architecture](../architecture.md) ·
[Packaging](../packaging.md)

> **Status.** Proposed implementation plan for an Amazon S3 (and
> S3-compatible) object-storage client for Eta. It ships as the native
> sidecar package `eta-s3` and exposes the module `net.s3`. An
> implementer should be able to carry out this plan end to end without
> any other planning document.

---

## 1) Goals and non-goals

### Goals

1. Give Eta programs an object-storage client as `(import net.s3)`.
   It covers listing, getting, putting, copying and deleting objects,
   streaming large files to and from disk with multipart upload and
   ranged download, and presigned URLs.
2. Work with **AWS S3 and the S3-compatible stores** quant and data
   teams use: MinIO, Cloudflare R2, Backblaze B2, Ceph RGW, Wasabi and
   LocalStack. The way to address each store (endpoint, path-style
   addressing, region) is configuration, not code.
3. Resolve credentials the way the AWS CLI and SDKs do (§5), so a
   program that works with `aws s3 ls` works unchanged, including on
   EC2, ECS, EKS (web identity) and developer machines with profiles.
4. Ship it as a **sidecar native package** that loads lazily, like
   `eta-duckdb` and `eta-http`. The core interpreter must not change.
5. Add **as few new dependencies as possible**:
   - HTTP and TLS come from libcurl at the same pin `eta-http` already
     vets.
   - SHA-256 comes from the core's header-only `eta/util/sha256.h`.
   - HMAC, SigV4, CRC32 and the S3 XML parsing are small and written
     in the package.
   - The **AWS SDK for C++ is not used** (§3.1).
6. Let a client handle be shared across actors, so a worker pool can
   upload or download in parallel.

### Non-goals (v1)

1. **No** bucket administration beyond create and delete. That means
   no policies, lifecycle, CORS, replication, versioning configuration,
   object lock or tagging. Use Terraform or the console for those.
2. **No** SSE-KMS key management. Server-side encryption *headers*
   (`SSE-S3`, `SSE-KMS` with a key id) are passed through on put. SSE-C
   is in M5.
3. **No** S3 Select, Glacier restore, S3 Express One Zone session
   auth or access points in v1.
4. **No** AWS SSO (IAM Identity Center) token flows and **no**
   `credential_process` in v1 (§5.3). Both are in M5.
5. **No** filesystem abstraction (`s3fs`-style). This is an object
   API.
6. **Not** a replacement for DuckDB's `httpfs` for analytic queries on
   Parquet in S3. `net.s3` moves objects; `db.duckdb` queries them. The
   cookbook shows the two working together (§8).

---

## 2) Where this slots in the codebase

The package is a sibling of `eta-http` under `packages/net/native/`.

| Concern | Path | Action |
| --- | --- | --- |
| Package root | `packages/net/native/s3/` | NEW |
| Package manifest | `packages/net/native/s3/eta.toml` | NEW |
| Package CMake driver | `packages/net/native/s3/CMakeLists.txt` | NEW |
| libcurl fetch (copy of eta-http's, same pin) | `cmake/FetchLibcurl.cmake` | NEW |
| Sidecar staging helper | `cmake/StageS3Sidecar.cmake` | NEW |
| Extension entry and metadata | `src/eta/s3/s3_extension.cpp`, `s3_metadata.h` | NEW |
| Primitive bindings | `src/eta/s3/s3_primitives.{h,cpp}` | NEW |
| SigV4 signer and HMAC-SHA256 | `src/eta/s3/sigv4.{h,cpp}` | NEW |
| Credential providers and cache | `src/eta/s3/credentials.{h,cpp}` | NEW |
| Request execution, retries, multipart | `src/eta/s3/s3_client.{h,cpp}` | NEW |
| Minimal S3 XML reader | `src/eta/s3/s3_xml.{h,cpp}` | NEW |
| INI parser for `~/.aws/{config,credentials}` | `src/eta/s3/aws_ini.{h,cpp}` | NEW |
| CRC32 (checksums) | `src/eta/s3/crc32.h` | NEW |
| Eta module | `src/net/s3.eta` | NEW |
| Pre-built artefacts | `libs/{amd64,arm64}/` | NEW |
| Eta tests | `tests/eta/s3_*.test.eta` + `run_s3_eta_smoke.cmake` | NEW |
| C++ unit tests | `tests/unit/sigv4_tests.cpp`, `s3_xml_tests.cpp`, `credentials_tests.cpp` | NEW |
| Package README | `packages/net/native/s3/README.md` | NEW |
| Stdlib reference | `docs/stdlib/net-s3.md` | NEW |
| Stdlib index | `docs/stdlib.md` | EDIT |
| Cookbook example | `cookbook/data/s3-parquet-duckdb.eta` | NEW |
| Build doc, release notes | `docs/build.md`, `docs/release-notes.md` | EDIT (one bullet each) |

---

## 3) Dependencies

### 3.1 Choice

| Option | Verdict |
| --- | --- |
| **libcurl (already pinned by `eta-http`) + in-package SigV4 + core SHA-256** | **Chosen.** It adds no new third-party library. libcurl is already vetted, already builds on all targets with native TLS, and already passes the bundle checks. SigV4 is a published, test-vector-backed algorithm of about 300 lines. |
| AWS SDK for C++ (`aws-sdk-cpp`, S3 client) | Rejected. It pulls in the whole `aws-crt-cpp` / `aws-c-*` stack (about a dozen C libraries) and has a heavy build. Its very frequent releases would mean constant pin churn. Most of it would go unused: we need ~15 S3 operations and one credential chain. |
| libcurl's built-in `CURLOPT_AWS_SIGV4` | Rejected as the *only* signer. It does not cover presigned URLs, gives limited control of `x-amz-content-sha256` for streamed bodies, and its behaviour depends on the curl version. Our own signer is deterministic and unit-tested against AWS's vectors. curl's option remains a fallback if our signer ever has trouble with an S3-compatible store. |
| Pure Eta over `net.http` | Rejected for v1. Eta has no HMAC or XML today, and hashing multi-GB payloads must be native. It would also need streaming bodies `net.http` doesn't yet provide (`perform-stream` buffers). |
| pugixml for responses | Not needed. S3 XML responses are a handful of fixed, flat schemas. A ~250-line reader that handles elements, text, entities and CDATA (§4.6) is enough and adds no dependency. If S3-compatible stores turn out to send XML the reader can't handle, revisit pugixml (MIT). Check its release cadence first, per the project's dependency-vetting rule. |

### 3.2 libcurl pin

The package uses **the same `ETA_LIBCURL_VERSION` / `ETA_LIBCURL_GIT_TAG`
as `eta-http`** (currently `8.13.0` / `curl-8_13_0`) and the same TLS
choices: SChannel on Windows, Secure Transport on macOS and OpenSSL on
Linux. libcurl is linked statically into `eta_s3`, so the two sidecars
don't share a DLL and can't conflict.

`FetchLibcurl.cmake` is copied rather than referenced because packages
must stay self-contained and movable. A unit test (§7.1 U9) asserts
that the two pins are equal, so they can't drift apart.

**Risk to confirm in M0:** curl dropped its Secure Transport backend in
8.15. The next libcurl bump, for both packages, therefore has to move
macOS to another TLS backend. That is tracked once for both packages,
not separately here.

---

## 4) Native sidecar: C++ surface

### 4.1 Manifest (`eta.toml`)

```toml
[package]
name = "eta-s3"
version = "0.1.0"
license = "MIT"
description = "Amazon S3 and S3-compatible object storage for Eta (net.s3)."

[compatibility]
eta = ">=0.3, <0.8"

[native]
kind = "sidecar"
abi = "eta-native-v1"
id = "eta.s3.sidecar"
entry = "eta_register_s3_extension_v1"
primitives = [
  "%s3-version/0",
  "%s3-client-new/1",
  "%s3-client-close!/1",
  "%s3-client-info/1",
  "%s3-list-buckets/1",
  "%s3-bucket-create!/3",
  "%s3-bucket-delete!/2",
  "%s3-list-objects/3",
  "%s3-head-object/4",
  "%s3-get-object/4",
  "%s3-get-object-to-file/5",
  "%s3-put-object/5",
  "%s3-put-file/5",
  "%s3-copy-object/6",
  "%s3-delete-object/4",
  "%s3-delete-objects/3",
  "%s3-presign/6",
  "%s3-last-error/1",
]

[[native.targets]]
triple = "x86_64-pc-windows-msvc"
artifact = "libs/amd64/eta_s3.dll"
sha256 = "0000000000000000000000000000000000000000000000000000000000000000"

[[native.targets]]
triple = "x86_64-unknown-linux-gnu"
artifact = "libs/amd64/libeta_s3.so"
sha256 = "0000000000000000000000000000000000000000000000000000000000000000"

# aarch64-linux, x86_64/aarch64-darwin: placeholders, as eta-duckdb.
```

### 4.2 Client configuration

`%s3-client-new` takes an alist. The wrapper fills in defaults and
validates it first. Every key is optional:

| Key | Default | Meaning |
| --- | --- | --- |
| `region` | from chain (§5.2) | Signing region. R2 uses `auto`. |
| `endpoint` | AWS regional endpoint | e.g. `"http://localhost:9000"` for MinIO |
| `path-style` | `#f` for AWS, `#t` when `endpoint` is set | `host/bucket/key` instead of `bucket.host/key` |
| `profile` | `AWS_PROFILE` or `"default"` | Shared-config profile |
| `access-key-id`, `secret-access-key`, `session-token` | none | Static credentials. If given, they override the chain. |
| `anonymous` | `#f` | Unsigned requests (public buckets) |
| `connect-timeout-ms` / `timeout-ms` | 10 000 / 0 (none) | Per request; `0` means no total timeout for large transfers |
| `max-retries` | 3 | §4.5 |
| `multipart-threshold` / `part-size` | 64 MiB / 8 MiB | §4.4. Part size is raised automatically to stay under 10 000 parts. |
| `max-concurrency` | 4 | Parallel parts per transfer (curl multi) |
| `checksum` | `'crc32` | `'crc32`, `'sha256` or `'none` for uploads (§4.7) |
| `use-dualstack`, `use-fips` | `#f` | AWS endpoint variants |
| `ca-file` | system store | Custom CA for private S3-compatible stores |

`%s3-client-info` returns the resolved region, endpoint, addressing
style and **credential source** (`'env`, `'profile`, `'imds`, …). It
never returns the key values, so callers can check which credentials
are in use.

### 4.3 Primitive surface

`client` is a fixnum id, and `bucket` and `key` are strings. `opts` is
an alist of per-call settings such as `range`, `content-type`,
`metadata`, `if-match`, `if-none-match`, `sse`, `storage-class`,
`version-id` and `expected-bucket-owner`. Results are alists with
symbol keys, which the wrapper turns into records.

| Primitive | Description |
| --- | --- |
| `%s3-version` | Package version and libcurl version. |
| `%s3-client-new cfg` | Resolve the config (no network yet). Returns a client id. |
| `%s3-client-close! client` | Release the curl handles and credential cache. |
| `%s3-client-info client` | See §4.2. |
| `%s3-list-buckets client` | `((name . s) (created . iso8601)) …` |
| `%s3-bucket-create! client bucket opts` | `CreateBucket`, with a location constraint outside `us-east-1`. |
| `%s3-bucket-delete! client bucket` | `DeleteBucket` (the bucket must be empty). |
| `%s3-list-objects client bucket opts` | **One page** of `ListObjectsV2` (prefix, delimiter, start-after, continuation-token, max-keys). Returns contents (key, size, etag, last-modified, storage-class), common prefixes, next token and truncated flag. |
| `%s3-head-object client bucket key opts` | Size, etag, content type, last modified, metadata, version id. Raises `s3:not-found` if the object doesn't exist. |
| `%s3-get-object client bucket key opts` | Body as a **bytevector** plus head fields. `range` gives partial reads. Refuses bodies above 2 GiB, pointing to `get-object-to-file`. |
| `%s3-get-object-to-file client bucket key path opts` | Streams to `path` through a `.part` temp file and renames it at the end. Objects at or above the multipart threshold download as parallel ranged GETs. The ETag is checked to be the same on every part, so the object can't change mid-transfer. |
| `%s3-put-object client bucket key body opts` | `body` is a bytevector or string (UTF-8). It is sent in one PUT, with the checksum header. |
| `%s3-put-file client bucket key path opts` | Files below the threshold go in one PUT. Larger files use multipart (create, parallel upload-part, complete). On failure or cancellation the upload is **aborted**, so no orphaned parts accumulate cost. |
| `%s3-copy-object client src-bucket src-key dst-bucket dst-key opts` | Server-side copy. Uses multipart `UploadPartCopy` above 5 GiB. |
| `%s3-delete-object client bucket key opts` | `DeleteObject`. Deleting a missing key is not an error, matching S3. |
| `%s3-delete-objects client bucket keys` | Batched `DeleteObjects`, chunked to 1 000 keys per request. Returns per-key errors. |
| `%s3-presign client method bucket key expires-s opts` | Presigned URL using SigV4 query auth. Works **offline**. `expires-s` must be ≤ 604 800 (7 days). Allowed methods: `'get`, `'put`, `'head` and `'delete`. |
| `%s3-last-error client-or-#f` | Last error text, or `#f`. |

### 4.4 Large transfers

1. **Multipart upload.** Part `n` covers bytes `[(n-1)·size, n·size)`
   of the file. Parts are read straight from the file (with
   `CURLOPT_READFUNCTION` and an offset), so memory use is
   `max-concurrency × part-size`, not the file size. The ETag and
   checksum of each part are collected for `CompleteMultipartUpload`.
2. **Concurrency** uses one `CURLM` multi handle per transfer, holding
   up to `max-concurrency` easy handles. That is the same mechanism
   `eta-http`'s `http_multi.cpp` uses. It runs inside the call, so
   **no threads are created**.
3. **Ranged download** works the same way in reverse. Parts are
   written with positioned writes into the preallocated `.part` file.
4. **Payload hashing.** Single PUTs sign the real SHA-256 of the body.
   Multipart parts and streamed GETs use `UNSIGNED-PAYLOAD` over TLS,
   as the AWS SDKs do, with integrity coming from the checksum headers
   (§4.7). Plain-HTTP endpoints (local MinIO) always sign the real
   payload hash.

### 4.5 Retries and errors

1. **Retry policy.** Retries use exponential backoff with full jitter,
   starting at 100 ms and capped at 20 s, up to `max-retries`. They
   cover connection errors, HTTP 500/502/503/504, and the S3 codes
   `SlowDown`, `RequestTimeout`, `InternalError` and
   `RequestTimeTooSkewed` (in that last case the clock skew is
   re-derived from the `Date` header first). Every S3 operation used
   here is idempotent, so retrying is safe. A multipart transfer
   retries **parts**, not the whole transfer.
2. **Errors.** The sidecar parses the S3 error XML (`Code`, `Message`,
   `RequestId`, `HostId`) and raises with a stable prefix:
   `s3:<operation>: <Code>: <Message> (request-id …)`. The wrapper maps
   the code to a symbol category that callers can match on:

| Category | S3 codes and conditions |
| --- | --- |
| `s3:not-found` | `NoSuchKey`, `NoSuchBucket`, 404 on HEAD |
| `s3:access-denied` | `AccessDenied`, `AllAccessDisabled`, 403 |
| `s3:auth` | `InvalidAccessKeyId`, `SignatureDoesNotMatch`, `ExpiredToken`, `TokenRefreshRequired` |
| `s3:precondition` | 412 (`if-match` / `if-none-match` failed) |
| `s3:conflict` | `BucketAlreadyOwnedByYou`, `BucketNotEmpty`, `OperationAborted` |
| `s3:redirect` | `PermanentRedirect` / 301, with the correct region in the message, to help users fix region mistakes |
| `s3:throttled` | `SlowDown` after the retries are used up |
| `s3:network` | curl transport errors (DNS, TLS, connect, timeout) |
| `s3:credentials` | The credential chain found nothing, or a provider failed (§5) |
| `s3:checksum` | The response checksum doesn't match the bytes received |
| `s3:server` | Anything else, with the code kept |

### 4.6 XML reader

The XML reader is a small pull parser in `s3_xml.cpp`, written for S3
responses. It handles elements, attributes (ignored), text, the five
predefined entities, numeric character references, CDATA and the
`xmlns` default namespace. It does **not** process DTDs or external
entities, so XXE-style attacks can't work. It has typed extractors for
`ListAllMyBucketsResult`, `ListBucketResult` (V2),
`InitiateMultipartUploadResult`, `CompleteMultipartUploadResult`,
`CopyObjectResult`, `DeleteResult` and `Error`. Keys are URL-decoded
when the request asked for `encoding-type=url`, which list requests
always do, so keys with control characters survive the trip.

### 4.7 Integrity

1. **Uploads.** With `checksum` set to `'crc32` (the default),
   uploads send `x-amz-checksum-crc32`, and multipart uploads use the
   composite CRC32 form. `'sha256` uses `x-amz-checksum-sha256`
   instead. Many S3-compatible stores don't support the
   `x-amz-checksum-*` headers, so `'none` is chosen automatically when
   `endpoint` is set, unless the caller asks for a checksum explicitly.
2. **`DeleteObjects`.** S3 requires either `Content-MD5` or a checksum
   on this request, and it always gets one.
3. **Downloads.** When S3 returns a checksum header for a full-object
   GET (`x-amz-checksum-mode: ENABLED` is sent), the sidecar verifies
   the bytes and raises `s3:checksum` on a mismatch.

### 4.8 Concurrency and handle model

1. Handles are numeric ids in a process-wide registry, as in
   `eta-duckdb`, so they can be passed to actors.
2. Each call takes a curl easy handle (or a multi handle for
   transfers) from a small per-client pool guarded by a mutex. A curl
   handle is never used by two threads at once. A client is therefore
   safe to use concurrently from many actors, each running its own
   transfer.
3. The credential cache (§5.4) is per client and mutex-guarded.
   Refresh is single-flight: one thread fetches, the others wait for
   it.
4. `curl_global_init` runs once per process (`std::once_flag`).
   Calling the entrypoint again for each actor runtime only
   re-registers primitives.

---

## 5) Credentials

### 5.1 Provider chain (v1)

Providers are tried in the same order as the AWS CLI and SDKs, and the
first one that returns credentials wins:

1. **Explicit config.** `access-key-id`, `secret-access-key` and
   `session-token` from `%s3-client-new`.
2. **Environment.** `AWS_ACCESS_KEY_ID`, `AWS_SECRET_ACCESS_KEY` and
   `AWS_SESSION_TOKEN`.
3. **Web identity** (EKS IRSA / GitHub OIDC). `AWS_WEB_IDENTITY_TOKEN_FILE`
   and `AWS_ROLE_ARN` (plus optional `AWS_ROLE_SESSION_NAME`) lead to
   an STS `AssumeRoleWithWebIdentity` call. That call is unsigned, so
   it needs no circular credentials.
4. **Shared files.** `~/.aws/credentials` then `~/.aws/config`, for the
   selected profile. `AWS_SHARED_CREDENTIALS_FILE` and
   `AWS_CONFIG_FILE` override the paths. v1 supports static keys and
   `role_arn` + `source_profile` (STS `AssumeRole`, signed with the
   source profile's keys, chained up to a depth of 5). A profile that
   uses `sso_*` or `credential_process` raises `s3:credentials` with a
   message naming the unsupported key, rather than silently falling
   through to the next provider.
5. **ECS / EKS Pod Identity container credentials.**
   `AWS_CONTAINER_CREDENTIALS_RELATIVE_URI` (relative to
   `169.254.170.2`) or `AWS_CONTAINER_CREDENTIALS_FULL_URI`, with
   `AWS_CONTAINER_AUTHORIZATION_TOKEN` or `…_TOKEN_FILE`. For safety,
   the full URI must be loopback, the ECS/EKS link-local addresses, or
   HTTPS.
6. **EC2 instance metadata, IMDSv2 only.** A `PUT /latest/api/token`
   call, then the role credentials. It has a 1-second connect timeout
   and one retry, so programs off EC2 don't stall. `AWS_EC2_METADATA_DISABLED=true`
   skips it. IMDSv1 fallback is **not** implemented.

`anonymous` skips the chain entirely.

### 5.2 Region resolution

The region comes from, in order: explicit `region`, then `AWS_REGION`,
then `AWS_DEFAULT_REGION`, then the profile's `region` in
`~/.aws/config`, then IMDS (only when IMDS is also the credential
source). If none of these gives a region, the client raises an error
that says how to set one. There is no silent default to `us-east-1`,
because a wrong region gives a confusing `PermanentRedirect`. The
exception is a custom `endpoint` with no region, which defaults to
`us-east-1` (the convention MinIO and others expect).

### 5.3 Deliberately deferred

- **SSO (IAM Identity Center).** It needs the cached token in
  `~/.aws/sso/cache` and the OIDC refresh flow. Planned for M5.
- **`credential_process`.** It runs an external program named in the
  config file. Planned for M5, using `std.process`'s spawning rules
  and with a timeout. Deferring it keeps "reading a config file starts
  a process" out of v1.

### 5.4 Caching and secrecy

1. Temporary credentials are cached with their expiry and refreshed
   **5 minutes before** they expire (or at 50% of their lifetime, if
   that is shorter). A refresh failure while the old credentials are
   still valid logs a warning and keeps using them.
2. Secret values live only in the sidecar's memory. They are never
   returned to Eta, logged, or put into an error. Error messages that
   include a request show the `Authorization` header with the
   signature replaced by `***`.
3. `%s3-client-close!` clears the secret buffers (with
   `SecureZeroMemory` on Windows and `explicit_bzero` or an equivalent
   elsewhere) before freeing them.

---

## 6) Eta side: `net.s3`

### 6.1 Public API

```scheme
(module net.s3
  (export
    ;; clients
    s3:client s3:client? s3:close! s3:with-client s3:client-info
    ;; addressing
    s3:parse-uri s3:uri          ; "s3://bucket/a/b" <-> (bucket . key)
    ;; buckets
    s3:list-buckets s3:create-bucket! s3:delete-bucket!
    ;; listing
    s3:list s3:list-page s3:for-each-object s3:list-prefixes
    ;; objects
    s3:head s3:exists?
    s3:get s3:get-string s3:get-json s3:get-file
    s3:put! s3:put-string! s3:put-json! s3:put-file!
    s3:copy! s3:delete! s3:delete-many!
    ;; sync helpers (M4)
    s3:upload-dir! s3:download-prefix!
    ;; presigning
    s3:presign
    ;; object metadata records
    s3:object? s3:object-key s3:object-size s3:object-etag
    s3:object-last-modified s3:object-storage-class
    s3:last-error))
```

### 6.2 Quick start

```scheme
(import net.s3)

(define s3 (s3:client))                        ; credentials and region from the chain

(s3:put-string! s3 "research-bucket" "notes/hello.txt" "hello from Eta\n")
(s3:get-string s3 "research-bucket" "notes/hello.txt")
;; => "hello from Eta\n"

(s3:put-file! s3 "research-bucket" "data/ticks-2026-12.parquet"
              "C:/data/ticks-2026-12.parquet")  ; multipart above 64 MiB

(s3:for-each-object s3 "research-bucket"
  (lambda (o) (display (s3:object-key o)) (newline))
  '((prefix . "data/")))

(s3:presign s3 'get "research-bucket" "data/ticks-2026-12.parquet" 3600)
;; => "https://research-bucket.s3.eu-west-2.amazonaws.com/data/…&X-Amz-Signature=…"

(s3:close! s3)
```

MinIO or another S3-compatible store:

```scheme
(define s3 (s3:client '((endpoint . "http://localhost:9000")
                        (access-key-id . "minioadmin")
                        (secret-access-key . "minioadmin"))))
```

Using an `s3://` URI anywhere a bucket and key pair is expected:

```scheme
(s3:get-file s3 "s3://research-bucket/data/ticks.parquet" "ticks.parquet")
```

### 6.3 Conventions

1. `s3:list` returns **every** matching object, following continuation
   tokens. It stops with an error when the count would exceed
   `'max-objects` (default 100 000), to protect memory. `s3:list-page`
   and `s3:for-each-object` are the streaming forms.
2. Bodies are bytevectors. `-string` variants decode and encode UTF-8,
   and `-json` variants go through `std.json`, setting
   `Content-Type: application/json` on put.
3. Mutating calls end in `!`, and predicates end in `?`. Option alists
   use symbol keys in kebab-case. Unknown keys raise an error.
4. `s3:exists?` is HEAD plus a check for `s3:not-found`. Any other
   error is raised rather than returned as `#f`, so a permissions
   problem is never mistaken for a missing object.
5. Errors carry the categories in §4.5. `(catch …)` payloads expose
   the category symbol, the S3 code and the request id.

---

## 7) Test plan

### 7.1 C++ unit tests (offline, always run)

| # | Test | Pass condition |
| --- | --- | --- |
| U1 | HMAC-SHA256 vectors (RFC 4231 cases 1–7) | exact match |
| U2 | SigV4 against the AWS **Signature Version 4 test suite** (`get-vanilla`, `get-vanilla-query-order-key`, `get-utf8`, `post-x-www-form-urlencoded`, `get-header-value-trim`, …) | canonical request, string-to-sign and signature all match |
| U3 | S3's documented examples (`AKIAIOSFODNN7EXAMPLE`: GET object with range, PUT object, GET bucket lifecycle, list objects; presigned URL example) | signatures match the AWS docs exactly |
| U4 | URI encoding of keys: spaces, `+`, `~`, `/`, unicode, `%` | S3 rules (keep `/` in path, `%20` not `+`) |
| U5 | XML reader on captured responses (AWS, MinIO, R2) including entities, CDATA, URL-encoded keys, an `Error` body | typed results correct; DTD input rejected |
| U6 | INI parser: comments, `[profile x]` vs `[x]`, `source_profile` chains, a loop (A→B→A) | correct resolution; loop raises an error |
| U7 | Credential chain order with stubbed providers; expiry refresh timing; single-flight refresh under 8 threads | as §5 |
| U8 | CRC32 / composite multipart CRC32 against AWS examples | exact match |
| U9 | libcurl pin equals `eta-http`'s pin | equal |
| U10 | Declared vs registered primitives | the set in `eta.toml` equals the set the entrypoint registers |
| U11 | Redaction: errors and debug logs never contain the secret key, session token or signature | as stated |

### 7.2 Eta tests against MinIO (live)

These run when `ETA_S3_TEST_ENDPOINT` is set and are reported as
skipped otherwise. CI runs the `minio/minio` container at a pinned
tag. Developers on Windows can run the single `minio.exe`. Each run
creates its own bucket `eta-test-<pid>-<time>` and removes it at the
end.

| # | Test | Pass condition |
| --- | --- | --- |
| E1 | create bucket, list-buckets, delete bucket | bucket appears, then is gone |
| E2 | put-string / get-string / head / exists? / delete | round trip; head size correct; `exists?` `#f` after delete |
| E3 | keys with spaces, unicode, `+`, `//`, a trailing `/` | round trip exactly |
| E4 | list with prefix and delimiter across 2 500 keys (3 pages) | all keys; prefixes correct; pagination followed |
| E5 | put-file 200 MiB (multipart, concurrency 4) then get-file | SHA-256 of the downloaded file equals the original's |
| E6 | Upload killed mid-transfer (inject an error on part 3) | the error is raised; `ListMultipartUploads` shows none in progress (aborted) |
| E7 | ranged get `bytes=100-199` | 100 correct bytes |
| E8 | `if-none-match "*"` put over an existing key | `s3:precondition` |
| E9 | copy within the bucket; delete-many of 1 500 keys | copy equal; all deleted in 2 requests |
| E10 | presigned GET and PUT used through `net.http` | 200; content correct; expired URL → 403 |
| E11 | wrong secret | `s3:auth` with `SignatureDoesNotMatch` |
| E12 | 4 actors sharing one client, each uploading 50 objects | 200 objects; no crash |
| E13 | get-json / put-json round trip | `equal?` |

### 7.3 Against real AWS (manual, before each release)

This is a short script, `tests/eta/s3_aws_manual.eta`, which needs a
throwaway bucket and a profile. It checks virtual-hosted addressing,
region redirect errors (`s3:redirect` names the right region), the
CRC32 checksum headers, IMDSv2 when run on an EC2 instance, and web
identity when run in GitHub Actions with OIDC. The results go in the
release notes. It is not in CI, because CI has no AWS account.

### 7.4 Performance (recorded)

| # | Measurement |
| --- | --- |
| P1 | 1 GiB put-file / get-file to MinIO on loopback with concurrency 1, 4 and 8. Throughput compared with `aws s3 cp`. |
| P2 | Listing 100 000 keys: time and peak memory |

---

## 8) Documentation deliverables

1. `packages/net/native/s3/README.md`: in the same shape as
   `eta-http`'s README. It covers the client config table, a
   credentials section (the chain, region rules and how to check
   `s3:client-info`), an object API table, large transfers, presigning,
   errors and S3-compatible stores (with MinIO, R2 and B2 config
   snippets).
2. `docs/stdlib/net-s3.md`: the reference.
3. `docs/stdlib.md`: one line under "Networking", next to `net.http`.
4. `cookbook/data/s3-parquet-duckdb.eta`: list a day's Parquet files
   with `s3:list`, download them with `s3:get-file` (or presign URLs
   and let DuckDB `read_parquet` them over HTTPS), query with
   `db.duckdb`, then write a result CSV back with `s3:put-file!`.
5. `docs/build.md` and `docs/release-notes.md`: one bullet each.

---

## 9) Build and packaging touchpoints

1. `CMakeLists.txt`: copy it from `eta-http` (the eta_core import,
   static libcurl, `MODULE` library and unit-test target). Add
   `eta/util/sha256.h` from the core include directory, since it is
   header-only, so nothing new is linked.
2. `scripts/build_packages.*`: add `net/s3`.
3. `scripts/build-release.*`: include the sidecar in the bundle (it
   loads lazily). There are no new third-party licence files beyond
   curl's, which `eta-http` already ships.
4. Bundle checks: add the artefact to the allow-list.
5. SHA-256s in `eta.toml` come from the existing lock flow.

---

## 10) Phased delivery

### M0: Scaffolding and signer (2 days)

1. Copy the `eta-http` skeleton. Add `eta.toml` with placeholder SHAs,
   an entrypoint registering `%s3-version`, and a `(module net.s3 …)`
   stub.
2. `sigv4.{h,cpp}` with HMAC on top of `eta::util::sha256`, URI
   encoding and presigning. Tests U1–U4.
3. Record the M0 libcurl decision (§3.2).

Gate: U1–U4 green. `(s3:presign …)` produces the URL from the AWS
docs example, with no network.

### M1: Core object API (3 days)

1. Client config (§4.2), the static and environment credential
   providers, region resolution, the XML reader, and the errors and
   retries in §4.5.
2. Primitives for list-buckets, bucket create/delete, list-objects,
   head, get, put, copy (single), delete and delete-objects.
3. The wrapper (§6), apart from the file and sync helpers.
4. Tests U5, U8, U10, U11 and E1–E4, E7–E11, E13. Bring up the MinIO
   CI job.

Gate: E1–E4, E7–E11 and E13 green on Windows and Linux.

### M2: Large transfers (3 days)

1. Multipart upload with abort on failure, parallel parts over
   `CURLM`, ranged parallel download, the `.part` file with rename,
   and checksums (§4.4, §4.7). Multipart copy above 5 GiB.
2. Tests E5, E6 and E12. Measure P1.

Gate: E5, E6 and E12 green. P1 is within 1.5× of `aws s3 cp` at
concurrency 4.

### M3: Full credential chain (3 days)

1. The shared-file profiles with role chaining (STS `AssumeRole`),
   web identity, ECS/EKS container credentials and IMDSv2. Caching and
   refresh (§5.4).
2. Tests U6 and U7. Run the manual AWS script (§7.3) on an EC2
   instance and in GitHub OIDC.

Gate: U6 and U7 green. The manual script passes on EC2 (IMDSv2) and
with a profile that uses `role_arn`.

### M4: Helpers, docs, release (2 days)

1. `s3:upload-dir!` / `s3:download-prefix!`. They skip objects whose
   size and ETag (or a stored MD5/CRC) already match, with
   `'dry-run`.
2. README, reference, cookbook and build-doc bullets. P2 measured.
3. Packaging (§9). Freeze the SHAs for Windows and Linux x64.

Gate: a fresh checkout and `scripts/build_packages.*` produce a
loadable sidecar. The cookbook example runs against MinIO. The bundle
check is green.

### M5 (optional, later)

1. SSO and `credential_process` providers (§5.3).
2. SSE-C, object tagging, versioned listing (`ListObjectVersions`).
3. `MONGODB-AWS` reuse: expose the credential chain as an internal
   C++ library that the MongoDB sidecar's AWS auth can share
   (`mongodb_sidecar_plan.md` M5).
4. Async transfers that report progress to an actor mailbox
   (`'progress` option), for UI apps.

---

## 11) Open questions and risks

1. **macOS TLS after the libcurl bump.** See §3.2. This is shared with
   `eta-http` and should be decided once for both.
2. **S3-compatible quirks.** The quirks include checksum header
   support, `ListObjectsV2` support (some older Ceph versions need V1),
   virtual-hosted addressing, and the region expected for signing
   (R2 uses `auto`). Mitigations: path-style and `'none` checksums are
   the defaults when `endpoint` is set, and a `'list-version 1` option
   is added only if a real user needs it.
3. **Clock skew.** SigV4 rejects requests more than 15 minutes out.
   The client corrects for skew from the server's `Date` header after
   one `RequestTimeTooSkewed` and logs the offset.
4. **Cancellation.** Large transfers run inside one blocking call.
   Hooking `pool:cancel!` into the curl multi loop (checked between
   `curl_multi_poll` calls) would make transfers cancellable and
   would trigger the multipart abort. Whether the native ABI exposes a
   cancellation flag to sidecars is to be confirmed in M2. If it
   doesn't, the transfer timeouts are the bound.
5. **Bytevector limits.** `s3:get` buffers the whole body in memory,
   capped at 2 GiB. Above that, use `s3:get-file`. Confirm Eta's
   bytevector maximum size in M1.
6. **Security review before release.** The areas to review are the
   IMDS and container endpoint allow-list (no SSRF through
   environment variables pointing at arbitrary hosts), the XML reader
   rejecting DTDs, credential zeroing, and redaction (U11).

---

## 12) Acceptance checklist

- [ ] §3.2 records the libcurl decision. U9 enforces pin parity with
      `eta-http`.
- [ ] `packages/net/native/s3/` matches §2. There are no third-party
      dependencies beyond libcurl.
- [ ] Every primitive in §4.3 is registered and declared (U10).
- [ ] `net.s3` exports every symbol in §6.1.
- [ ] U1–U11 pass offline. The SigV4 test suite and the S3 doc
      examples match exactly.
- [ ] E1–E13 pass against MinIO on Windows and Linux.
- [ ] The manual AWS script (§7.3) passes. Its results are in the
      release notes.
- [ ] No secret appears in any log or error (U11, plus a manual check
      at debug log level).
- [ ] P1 and P2 are recorded.
- [ ] README, `docs/stdlib/net-s3.md`, the stdlib index entry, the
      cookbook example and the build-doc bullet are written.
- [ ] Real SHA-256s exist for the Windows x64 and Linux x64 artefacts.
      The bundle check is green.
