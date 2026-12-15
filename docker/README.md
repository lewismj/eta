# Eta actor nodes in Docker

One image, two roles:

- **worker**: `etai` running an agent (`std.actor.agent`). It dials the
  coordinator, registers `eta_node_agent` and waits. The coordinator spawns
  pool workers on it. Workers open no ports.
- **coordinator**: listens on 9100, adds every worker node that joins to a
  `std.actor.pool`, runs the jobs and prints the result. Nodes that join
  mid-run are added; jobs from nodes that are lost are re-run elsewhere.

```
docker/
  actor.dockerfile       the image
  entrypoint.sh          eta-node worker|coordinator, settings from env
  docker-compose.yml     1 coordinator + N workers on one machine
  cluster/               Eta workspace with the actor code
    packages/cluster/    worker and coordinator code, the job handler,
                         sidecar selftest (all compiled)
    packages/launcher/   entry shim that eta run loads
```

## Compiled code

The image runs `eta build --workspace`, which compiles every member with
`-O --no-debug` into `.eta/target/release/<member>/`. `eta run` puts that
directory ahead of `src/`, so `cluster` loads as optimised `.etac`. The
stdlib in the bundle is precompiled too. `eta run` always loads the entry
file itself from source, so `launcher.eta` is just a one-line shim.

In the image the workspace lives at `/opt/eta/docker/cluster`.

The image also hashes its code into `/opt/eta/docker/cluster/FINGERPRINT`
and passes it in the node handshake, so nodes from different builds refuse
each other.

## Run locally

1. **Linux runtime bundle.** No Linux binary is published yet. Build
   `eta-<version>-linux-x86_64.tar.gz` in one of two ways:
   - GitHub: Actions → *Release Bundle* → Run workflow, then download the
     `build-linux` artifact.
   - WSL / Linux: `./scripts/build-release.sh`.

   Copy it to `docker/dist/eta-linux-x86_64.tar.gz`, or pass
   `--build-arg ETA_BUNDLE=dist/<name>.tar.gz`. It must be built on or for
   Ubuntu 24.04 (glibc), the image's base.

2. **Cookie** (shared secret; kept out of the image and the repo):

   ```sh
   mkdir -p docker/secrets
   openssl rand -hex 32 > docker/secrets/eta-cookie
   ```

3. **Start:**

   ```sh
   docker compose -f docker/docker-compose.yml up --build \
     --abort-on-container-exit --exit-code-from coordinator
   ```

   For more workers add `--scale worker=6`. The coordinator waits for
   `ETA_MIN_NODES` (3) workers, starts `ETA_WORKERS_PER_NODE` (2) pool
   workers on each, runs `ETA_JOBS` jobs and exits. Workers started with
   `ETA_PARENT` exit with it.

   To watch fault tolerance, stop a worker mid-run
   (`docker kill <worker container>`): its jobs are retried on the others,
   and the coordinator prints `node left:` and the retry count.

## Your own work

Change `cluster:handle` in `packages/cluster/src/cluster.eta`. A job and
its result must be plain data (numbers, strings, symbols, lists, vectors,
hash maps). To start other kinds of actor on workers, add
`(name . procedure)` entries to `%entries` and call
`(spawn-on node 'name args)` from the coordinator. Rebuild the image after
any change: every node must run the same code.

## Native sidecars

The stdlib sidecars come with the bundle. DuckDB, LightGBM and HTTP come
from [eta-packages](https://github.com/lewismj/eta-packages): the cluster
package lists them as git dependencies, pinned to their release tags, and
`eta build` in the image clones each one and downloads its prebuilt Linux
sidecar (so the image installs `git` and `curl`). Each actor VM, so each
pool worker, binds every sidecar again.

| Sidecar | Module | Comes from |
|---|---|---|
| torch (libtorch CPU in `/opt/eta/lib`) | `std.torch` | the bundle |
| stats, log, nng, ui | `std.stats`, `std.log`, `std.net`, `std.ui` | the bundle |
| LightGBM | `ml.lightgbm` | eta-packages `lightgbm-v0.2.0` |
| DuckDB | `db.duckdb` | eta-packages `duckdb-v0.2.0` |
| HTTP (libcurl) | `net.http` | eta-packages `http-v0.2.0` |

```toml
[dependencies]
eta-duckdb = { git = "https://github.com/lewismj/eta-packages", tag = "duckdb-v0.2.0", subdir = "db/duckdb" }
eta-lightgbm = { git = "https://github.com/lewismj/eta-packages", tag = "lightgbm-v0.2.0", subdir = "ml/lightgbm" }
eta-http = { git = "https://github.com/lewismj/eta-packages", tag = "http-v0.2.0", subdir = "net/http" }
```

The build fails if any stdlib sidecar is missing from the bundle, or if any
binary or `.so` in it has an unresolved shared library. It then runs
`eta-node selftest`, which calls each sidecar on the main thread and in a
spawned actor. Skip that step with `--build-arg ETA_SELFTEST=0`, and run it
by hand with `docker run --rm eta-actor:dev selftest`.

To run the workspace outside Docker, run `eta build --workspace` in
`docker/cluster` first; it fetches the same dependencies.

## Other machines

Workers need only `ETA_COORDINATOR` pointing at an address they can reach
and the same cookie:

```sh
docker run -d --init --restart unless-stopped \
  -v /etc/eta/cookie:/run/secrets/eta-cookie:ro \
  -e ETA_COORDINATOR=tcp://10.0.0.2:9100 \
  eta-actor:dev worker
```

The node protocol has no encryption yet: the cookie travels in clear text
(`ETA_INSECURE=1` is the default because container addresses are not
loopback). Keep node traffic on a private network (for example a Hetzner
Cloud Network) or a WireGuard/Tailscale tunnel, and never expose 9100 to
the internet.
