# std.actor.supervisor

[<- Stdlib Reference](./README.md) | [Language Guide](../../language_guide.md) | [Detailed reference](../../stdlib/actor-supervisor.md)

Erlang-style supervisors and supervision trees built on `std.actor`.

```scheme
(import std.actor.supervisor)
```

| Symbol | Description |
| --- | --- |
| `(make-child-spec id start . opts)` | Build one child spec. `start` is the child's body, a zero-argument procedure run in a new actor. Options: `'restart`, `'shutdown`, `'type`, `'doc`, `'modules`. |
| `(child-spec id start . opts)` | Alias for `make-child-spec`. |
| `(supervisor-spec id . opts)` | Child spec for a nested supervisor: supervisor options (`'strategy`, `'children`, `'max-restarts`, `'max-seconds`) plus `'restart`, `'shutdown`, `'doc`. |
| `(supervisor-start key value . opts)` | Start a supervisor actor (no parent). |
| `(supervisor-start-link key value . opts)` | Start a supervisor linked to the caller, which becomes its parent: when the caller exits, the tree shuts down. |
| `(supervisor-run key value . opts)` | Run a supervisor in the current actor; returns when it stops. The body of a nested supervisor. |
| `(supervisor-pid? value)` | Return `#t` when `value` is a pid. |
| `(supervisor-which-children supervisor)` | Return list of `(id pid)` pairs (`pid` is `#f` while stopped). |
| `(supervisor-count-children supervisor)` | Return count of running children. |
| `(supervisor-start-child supervisor spec)` | Start and append one child spec (limited: see the note below). |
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

`supervisor-start-child` sends the spec to the supervisor in a message, and
messages cannot carry procedures, so a spec added this way cannot start;
give every child in `'children` when the supervisor starts.

`std.supervisor` is a compatibility shim that re-exports this module.

See [`cookbook/concurrency/supervision-tree.eta`](../../../cookbook/concurrency/supervision-tree.eta)
for a live tree you can crash and kill from a UI.
