# std.actor.pool

[<- Stdlib Reference](./README.md) | [Language Guide](../../language_guide.md) | [Detailed reference](../../stdlib/actor-pool.md)

A pool of worker actors, local or on other nodes, that runs jobs and returns
results to the actor that owns it.

```scheme
(import std.actor.pool)
```

```scheme
(define p (pool:start 'handler (lambda (x) (* x x)) 'local 4))
(pool:map p (iota 10))        ; => (0 1 4 9 ... 81)
(pool:stop p)
```

Every worker runs the same handler, `(handler job) -> result`. Workers can be

- **local actors** (`'local n`, with `'handler`);
- **actors on connected nodes**, spawned through their agent
  (`'nodes (name ...)`, see [`std.actor.agent`](./actor-agent.md));
- **agent processes the pool launches** (`'processes n` with `'script`):
  each runs `etai script -- --name ... --connect <this node> ...`, connects
  back and is stopped by `pool:stop` (or exits when this node goes down).

| Symbol | Description |
| --- | --- |
| `(pool:start . opts)` | Start a pool owned by the calling actor (options below). |
| `(pool:map pool jobs [timeout-ms])` | Run the jobs; results in order. Raises naming the first failed job. |
| `(pool:submit pool job)` | Queue a job; returns its id. |
| `(pool:await pool ids [timeout-ms])` | Wait for the jobs; outcomes in order, each `(#t . value)` or `(#f . error-text)`. |
| `(pool:poll! pool)` | Collect arrived results and dispatch queued jobs without waiting (for UI loops). Returns how many messages it handled. |
| `(pool:result pool id)` | The outcome of one job, or `#f` while pending. |
| `(pool:failed? outcome)` | `#t` for a failed outcome. |
| `(pool:cancel! pool ids)` | Drop those jobs still queued (outcome `(#f . "cancelled")`); jobs already on a worker finish. Returns how many were dropped. |
| `(pool:forget! pool ids)` | Drop the stored outcomes of finished jobs among `ids` (pending ones stay). Returns how many were dropped. |
| `(pool:stats pool)` | Hash map: `'workers` `((node outstanding completed) ...)`, `'queued`, `'in-flight`, `'sent`, `'completed`, `'failed`, `'retried`, `'workers-lost`, `'cancelled`. |
| `(pool:size pool)` | Live workers. |
| `(pool:add-node! pool node [count])` | Add workers on a connected node. |
| `(pool:stop pool)` | Stop workers and launched processes; remove temp files. |
| `(pool:worker-entry handler)` | Agent entry point running a worker (register it as `'pool-worker`). |
| `(pool:worker-loop handler)` | The worker loop itself. |

## Options

| Option | Meaning |
| --- | --- |
| `'handler proc` | Handler for local workers. |
| `'local n` | Local workers (default 4 when no nodes or processes are given). |
| `'nodes (name ...)` | Connected nodes whose agent serves `'entry`. |
| `'processes n` | Launch n agent processes running `'script`. This node must listen first (`node-listen`). |
| `'script path` | Worker script; it calls `agent:main` with a `'pool-worker` entry. |
| `'per-node n` | Workers per node or process (default 1). |
| `'entry sym` | Agent entry point (default `'pool-worker`). |
| `'cookie c` / `'cookie-file f` | The cookie, for launched processes (a cookie is written to a temp file, not the command line). |
| `'etai path` | Interpreter (default `$ETA_ETAI`, else `etai`). |
| `'module-path dirs` | `--path` for launched processes. |
| `'fingerprint s`, `'tick-ms n`, `'insecure #t` | Passed to launched processes. |
| `'stdout mode` | Launched processes' stdout: `'inherit` (default) or `'null`. |
| `'max-outstanding n` | Jobs in flight per worker (default 2). |
| `'max-retries n` | Re-runs of a job whose worker died (default 2). |
| `'ready-timeout-ms n` | Wait for each launched process (default 30000). |

## Behaviour

- **Pull-based dispatch.** A worker holds at most `'max-outstanding` jobs,
  so a slow worker or node does not collect a queue.
- **Failure.** Every worker is monitored. When one dies, or its node is
  lost, its jobs are queued again, at most `'max-retries` times each; after
  that the job fails. Jobs should be deterministic and safe to run twice.
- **Errors.** A handler that raises fails only that job. A job or result
  that cannot be sent (it holds a procedure, say) fails only that job.
- **Selective receive.** The pool takes only its own messages from the
  owner's mailbox; other messages stay queued.
- **Data.** Jobs and results cross actor and node boundaries: plain data
  only, hash maps included.

## Processes

```scheme
;; worker.eta
(module worker
  (import std.actor.agent std.actor.pool)
  (begin
    (defun square (x) (* x x))
    (defun main (args)
      (agent:main (list (cons 'pool-worker (pool:worker-entry square))) args))))

;; main program
(node-listen "tcp://127.0.0.1:0" 'name "eta@main" 'cookie-file "cookie")
(define p (pool:start 'processes 4 'script "worker.eta" 'cookie-file "cookie" 'per-node 2))
(pool:map p (iota 1000))
(pool:stop p)
```

See `cookbook/concurrency/distributed-pool.eta` for a complete example.

---

**Source:** [`stdlib/std/actor/pool.eta`](../../../stdlib/std/actor/pool.eta)
