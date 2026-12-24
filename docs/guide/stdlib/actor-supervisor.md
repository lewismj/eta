# std.actor.supervisor

[<- Stdlib Reference](./README.md) | [Language Guide](../../language_guide.md) | [Detailed reference](../../stdlib/actor-supervisor.md)

Erlang-style supervisors and supervision trees built on `std.actor`.

```scheme
(import std.actor.supervisor)
```

| Symbol | Description |
| --- | --- |
| `(make-child-spec id start . opts)` | Build one child spec. `start` is the child's body, a zero-argument procedure run in a new actor. Options: `'restart`, `'shutdown`, `'type`, `'doc`, `'modules`, `'acks-start`, `'start-timeout`. |
| `(child-spec id start . opts)` | Alias for `make-child-spec`. |
| `(supervisor-spec id . opts)` | Child spec for a nested supervisor: supervisor options (`'strategy`, `'children`, `'max-restarts`, `'max-seconds`) plus `'restart`, `'shutdown`, `'doc`. |
| `(supervisor-start key value . opts)` | Start a supervisor actor (no parent) and wait until its children have started; returns its pid, or `#f` when a child does not start. |
| `(supervisor-start-link key value . opts)` | Start a supervisor linked to the caller, which becomes its parent: when the caller exits, the tree shuts down. |
| `(supervisor-start/checked key value . opts)` | As `supervisor-start`: `(ok pid)`, or `(error (shutdown (failed-to-start id reason)))`. |
| `(supervisor-start-link/checked key value . opts)` | As `supervisor-start-link`: `(ok pid)` or `(error reason)`. |
| `(supervisor-run key value . opts)` | Run a supervisor in the current actor; returns when it stops. The body of a nested supervisor. |
| `(supervisor-pid? value)` | Return `#t` when `value` is a pid. |
| `(supervisor-which-children supervisor)` | Return list of `(id pid)` pairs (`pid` is `#f` while stopped). |
| `(supervisor-count-children supervisor)` | Return count of running children. |
| `(supervisor-start-child supervisor spec)` | Add one child and start it: `(ok pid)`, or `(error reason)` when it does not start (it is then not added). On this node. |
| `(supervisor-terminate-child supervisor id)` | Stop one child by id (graceful, see below). |
| `(supervisor-restart-child supervisor id)` | Restart one child by id. |
| `(supervisor-delete-child supervisor id)` | Stop and remove one child by id. |
| `(supervisor-describe supervisor)` | One supervisor as data: `'name 'pid 'strategy 'max-restarts 'max-seconds 'recent-restarts`, `'children` (each `'id 'pid 'type 'restart 'shutdown 'doc 'restarts`) and `'events`, newest first, as `(time-ms kind child-id detail)`. `#f` if it does not answer within a second. |
| `(supervisor-tree supervisor [name])` | `supervisor-describe` for the whole tree: nested supervisors' children expanded, every node with `'id 'type 'alive 'pid`. |
| `(one-for-one specs . opts)` | Start a supervisor that restarts only the failed child. |
| `(one-for-all specs . opts)` | Start a supervisor that restarts every child when one fails. |
| `(rest-for-one specs . opts)` | Start a supervisor that restarts the failed child and those started after it. |

Child spec options:

- `'restart`: `'permanent` (always restarted, the default), `'transient`
  (restarted after an abnormal exit only), `'temporary` (never restarted, and removed from the supervisor's list when it exits).
- `'shutdown`: milliseconds to wait for the child to stop after exit reason
  `'shutdown` before killing it (default 5000 for workers), `'brutal-kill`,
  or `'infinity` (default for supervisors, which stop their own children
  first).
- `'type`: `'worker` or `'supervisor`.
- `'doc`: what the child does, shown by [`std.actor.view`](actor-view.md).
- `'acks-start`: `#t` when the body tells the supervisor it has started, as
  `gen-server-run` and `supervisor-run` do (the default for supervisors; use
  `gen-server-spec` for servers). The supervisor waits for that before it
  starts the next child.
- `'start-timeout`: how long to wait for it, in ms (default 5000; `'infinity`
  for supervisors). A child that takes longer is killed.

Supervisor options: `'strategy` (`'one-for-one`, `'one-for-all`,
`'rest-for-one`), `'children`, `'max-restarts` (default 3) in
`'max-seconds` (default 5), `'name`.

## Supervision trees

```scheme
(supervisor-start-link
  'strategy 'one-for-one
  'children
    (list (child-spec 'feed (lambda () (run-feed)) 'doc "Market data feed")
          (supervisor-spec 'pricing
            'strategy 'one-for-all
            'doc "Pricing engines, restarted together"
            'children (list (child-spec 'cva (lambda () (run-cva)))
                            (child-spec 'pfe (lambda () (run-pfe)))))))
```

Lifetimes follow Erlang/OTP:

- A supervisor traps exits, monitors each child (so it sees every exit,
  normal ones included) and links to it (so when the supervisor dies,
  however it dies, its children die too).
- Stopping a child sends it exit reason `'shutdown`. A child that does not
  trap exits stops at once; one that traps exits receives
  `(EXIT supervisor shutdown)` and can clean up. After its `'shutdown` time
  it is killed. Children stop in reverse start order.
- When children restart more than `'max-restarts` times in `'max-seconds`,
  the supervisor stops them and exits with reason
  `(shutdown restart-intensity-exceeded)`; its own supervisor then applies
  its strategy, so failures escalate up the tree.
- A supervisor with a parent (started with `supervisor-start-link`, or as a
  child) stops its children and exits when the parent exits.

Children start in order. A start returns once every child has started; a
child with `'acks-start` that does not start (its `'init` fails, it exits,
or it takes longer than `'start-timeout`) makes the supervisor stop the
children it started and exit with `(shutdown (failed-to-start id reason))`,
which `supervisor-start/checked` returns. A child that fails to start on a
restart exits, and the supervisor restarts it as for any exit.

Each child is linked to and monitored by the supervisor from before it runs,
so even a child that ends at once is seen to end with its real reason.

`supervisor-start-child` takes a normal child spec. A procedure cannot travel
in a message, so the caller spawns a small carrier actor that holds the
child's start procedure and spawns the child, now and on every restart, for
the supervisor; the carrier goes when the child is deleted or the supervisor
stops. Supervisor and caller must be on the same node.

`std.supervisor` is a compatibility shim that re-exports this module.

See [`cookbook/concurrency/supervision-tree.eta`](../../../cookbook/concurrency/supervision-tree.eta)
for a live tree you can crash and kill from a UI.
