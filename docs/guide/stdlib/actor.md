# std.actor

[<- Stdlib Reference](./README.md) | [Language Guide](../../language_guide.md) | [Detailed reference](../../stdlib/actor.md)

BEAM-like local actor runtime wrappers over `%actor-*` primitives.

```scheme
(import std.actor)
```

Use `std.actor` for local PID and VM-mailbox messaging: spawn, send,
selective receive, links, monitors, exit signals, local registration, and
process introspection. Use `std.actor.node` for distributed actor-node links
and `std.net` for transport-level NNG sockets.

| Symbol | Description |
| --- | --- |
| `(self)` | Return the current actor PID. |
| `(pid? x)` | Return `#t` when `x` is a PID value. |
| `(alive? pid)` | Return `#t` when `pid` is still alive in the local actor system. |
| `(spawn thunk)` | Spawn a new actor running zero-argument `thunk`; returns PID. |
| `(spawn-link thunk)` | As `spawn`, linked to the caller before the new actor runs. |
| `(spawn-monitor thunk)` | As `spawn`, monitored by the caller before the new actor runs; returns `(pid . monitor-ref)`. A monitor made after `spawn` can find an actor that ended at once gone (`noproc`); this one sees its real exit reason. |
| `(send pid payload)` | Send one message to `pid`; returns `payload` on success or `#f`. |
| `(send/checked pid payload)` | Send with delivery status: `'ok`, `'no-process`, `'no-route`, `'transport-error`, `'mailbox-full` (the target's mailbox is at its limit; the message was dropped), or `'peer-busy` (the queue to the target's node is at its limit; the message was dropped). To another node, `'ok` means queued for it. |
| `(! pid payload)` | Alias for `send`. |
| `(trap-exit! enabled?)` | Enable or disable trap-exit mode for the current actor. |
| `(set-mailbox-limit! limit [on-full])` | Limit the current actor's mailbox to `limit` messages (`#f` or 0: none, the default). A message to a full mailbox is dropped; `on-full` is `'refuse` (sender's `send/checked` gives `'mailbox-full`) or `'stop` (the actor exits with reason `'mailbox-full`). EXIT and DOWN always get in. `(spawn thunk 'mailbox-limit n 'on-full 'stop)` sets it before the actor runs. |
| `(link pid)` | Link the current actor with `pid`. |
| `(unlink pid)` | Remove a link to `pid`. |
| `(monitor pid)` | Monitor `pid`; returns a monitor reference. If `pid` has already exited, `DOWN` comes at once with reason `'noproc`. |
| `(demonitor ref [flush?])` | Remove monitor `ref`; optional `flush?` removes queued `DOWN` for that ref. |
| `(exit pid reason)` | Send an exit signal with `reason` to `pid`. |
| `(kill pid)` | Send an untrappable kill signal to `pid`. |
| `(register name pid)` | Register local `name` to resolve to `pid`. |
| `(unregister name)` | Remove one local registration. |
| `(whereis name)` | Resolve local registered `name` to PID or `#f`. |
| `(registered)` | Return all registered local names. |
| `(process-info pid [key])` | Return process info alist or one keyed value (`'pid`, `'state`, `'last-yield-reason`, `'message-queue-len`, `'registered-name`, `'links`, `'monitors`, `'reductions`). `state` is one of `'runnable`, `'running`, `'waiting`. `#f` once `pid` has exited. `last-yield-reason` is one of `'none`, `'budget-exhausted`, `'blocked-on-receive`, `'finished`, `'error`. |
| `(actor-list)` | The `process-info` alist of every live actor on this node, supervised or not, in pid order. |
| `(scheduler-stats)` | The scheduler as an alist: `'mode` (`'pool`, `'pool-shadow` or `'thread-per-actor`), `'schedulers` (threads), `'actors` (alive now), `'runnable` and `'global-queue` (actors waiting to run), and the counters `'enqueued`, `'dequeued`, `'steals`, `'wakeups`, `'stall-handoffs`, `'stalled-threads`. |
| `(crash-reports-to pid [enabled?])` | From now on send `pid` a message `(crash-report failed-pid reason)` for each actor on this node that fails with an error (`reason` as in DOWN: `(error "message" "file:line:col")`); `#f` stops. Killed actors are not reported. Like DOWN, it gets into a full mailbox; the stderr report goes on as well. `#f` when `pid` is not a live local actor. |
| `(match-case matcher handler)` | Build one receive clause for `receive-match`. |
| `(match-list head [arity])` | Match list messages by head value and optional tail arity. |
| `(match-symbol sym)` | Match one symbol message by `eq?`. |
| `(match-predicate pred)` | Lift predicate `pred` into a receive matcher. |
| `(receive cases [timeout-ms [timeout-thunk]])` | Selective receive with a clause list and optional timeout handler thunk. |
| `(receive-match matcher-or-cases . rest)` | Receive by predicate or clause list; optional timeout and timeout thunk. |
| `(receive-after timeout-ms)` | Receive one message with timeout; returns `#f` on timeout. |
| `(mailbox-length)` | Return queued message count for the current actor. |

Scheduler runtime controls:

- Default scheduler mode is `pool`.
- `ETA_ACTOR_SCHEDULER=thread-per-actor|pool|pool-shadow`
- `ETA_ACTOR_REDUCTION_BUDGET=<int>` (default `2000`)
- `ETA_ACTOR_STALL_THRESHOLD_MS=<int>` (default `10`; `0` turns handoff off).
  Every call runs on the actor's own scheduler thread. When one call (a
  sleep, a join, model training, any native call) holds that thread longer
  than this while other actors wait, the scheduler hands its place to a new
  thread, so the others keep running. Nothing needs to be marked as long.
- `ETA_ACTOR_MAX_STALLED_THREADS=<int>` (default `256`): the most threads
  handed off and still inside their call at once.

`case` is a language keyword in Eta, so the clause constructor is named
`match-case`.

Trap-exit and monitor message shapes:

```scheme
'(EXIT from-pid reason)
'(DOWN ref process pid reason)
```

`reason` is `'normal`, `'shutdown`, `'killed`, `'noproc` (the pid had already
exited when monitored), `'noconnection`, the value given to `exit`, or
`(error "message" "file:line:col")` for an actor that died of an error it did
not catch (the place only when known; plain `'error` when nothing is known).

```scheme
(receive
  (list
    (match-case (match-list 'ping 1)
                (lambda (msg) (send (car (cdr msg)) 'pong)))
    (match-case (match-predicate number?)
                (lambda (n) (* n 2))))
  1000
  (lambda () 'timeout))
```

---

**Source:** [`stdlib/std/actor.eta`](../../../stdlib/std/actor.eta)
