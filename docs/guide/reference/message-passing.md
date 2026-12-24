# Message Passing & Actors

[← Back to README](../../../README.md) · [Actor stdlib](../stdlib/actor.md) ·
[Actor supervision](../stdlib/actor-supervisor.md) · [Gen server](../stdlib/actor-gen-server.md) ·
[Actor nodes](../stdlib/actor-node.md) · [Networking Primitives](networking.md) ·
[Examples](../examples-tour.md)

---

Eta's primary concurrency model is now a **BEAM-like actor runtime**:
actors are addressed by PIDs, each actor owns a VM-level mailbox, and
failures are represented as ordinary data through exits, links, monitors,
and supervisor restart policies.

NNG is still part of the stack, but it is no longer the local actor mailbox
abstraction. Use:

| Layer | Use it for |
| --- | --- |
| `std.actor` | Local PID/mailbox actors, selective receive, links, monitors, exits, registry, introspection. |
| `std.actor.supervisor` | OTP-style child specs, `one-for-one`, `one-for-all`, `rest-for-one`, restart intensity. |
| `std.actor.gen_server` | OTP-style server behaviour with `call`, `cast`, callback state, and termination hooks. |
| `std.actor.node` | Distributed node handshakes, remote actor routing, node monitors, and remote process monitor notifications over NNG. |
| `std.net` | Explicit NNG socket workflows: REQ/REP, PUB/SUB, survey, raw endpoints, and legacy socket-mailbox compatibility. |

## Actor model overview

A local actor is a lightweight runtime process with:

- an opaque PID returned by `(spawn thunk)`;
- a mailbox owned by the runtime, not an NNG socket;
- selective receive that scans for the first matching message and leaves
  unmatched messages queued in order;
- BEAM-style failure signals: `link`, `unlink`, `monitor`, `demonitor`,
  `exit`, `kill`, and `trap-exit!`;
- local name registration through `register`, `whereis`, and `registered`;
- process introspection through `process-info` and `mailbox-length`.

```scheme
(import std.actor std.io)

(define worker
  (spawn
    (lambda ()
      (let loop ()
        (receive
          (list
            (match-case (match-list 'ping 1)
                        (lambda (msg)
                          (send (car (cdr msg)) 'pong)
                          (loop)))
            (match-case (match-list 'double 2)
                        (lambda (msg)
                          (let ((reply-to (car (cdr msg)))
                                (n (car (cdr (cdr msg)))))
                            (send reply-to (list 'result (* n 2)))
                            (loop))))
            (match-case (match-symbol 'stop)
                        (lambda (msg) 'ok)))
          'wait)))))

(send worker (list 'ping (self)))
(println (receive-after 1000))        ; => pong

(send worker (list 'double (self) 21))
(println (receive-after 1000))        ; => (result 42)

(send worker 'stop)
```

## Selective receive

`receive` takes a list of `(match-case matcher handler)` clauses. The runtime
returns the first queued message matching any clause. Messages that do not
match stay in the mailbox for later receives.

```scheme
(receive
  (list
    (match-case (match-list 'ready 1)
                (lambda (msg) (car (cdr msg))))
    (match-case (match-predicate number?)
                (lambda (n) (* n 2))))
  1000
  (lambda () 'timeout))
```

Helpers in `std.actor`:

| Helper | Purpose |
| --- | --- |
| `match-case` | Pair one matcher with one handler. |
| `match-list` | Match list messages by head value and optional tail arity. |
| `match-symbol` | Match one symbol by `eq?`. |
| `match-predicate` | Lift any predicate into a receive matcher. |
| `receive-match` | Receive by one predicate or a clause list. |
| `receive-after` | Receive one message with a timeout; returns `#f` on timeout. |

## Failure semantics

Actor failures follow BEAM-style conventions, expressed in Eta data:

```scheme
(import std.actor)

(trap-exit! #t)

(define child
  (spawn
    (lambda ()
      (receive-after 'wait))))

(link child)
(exit child '(error boom))

(receive
  (list
    (match-case (match-list 'EXIT 2)
                (lambda (msg) msg)))
  1000
  (lambda () 'timeout))
;; => (EXIT #<pid ...> (error boom))
```

An actor that dies of an error it did not catch exits with reason
`(error "message" "file:line:col")`; the place is left out when it is not
known. Linked and monitoring actors get that reason in `EXIT` and `DOWN`,
on this node or another, and a crash report goes to stderr:

```text
actor #<pid 41977854729204.3.1> failed: car: not a pair at app.eta:12:7
```

A host can send crash reports elsewhere with
`ActorSystem::set_crash_reporter`. An actor that was killed is not reported.

Monitors are one-way and deliver exactly one `DOWN`-shaped notification for
that monitor reference:

```scheme
(define doomed (spawn (lambda () 'done)))
(define ref (monitor doomed))

(receive
  (list
    (match-case (match-list 'DOWN 4)
                (lambda (msg) msg)))
  1000
  (lambda () 'timeout))
;; => (DOWN ref process #<pid ...> normal)
```

Monitoring a process that has already gone still gives one `DOWN`, at
once, with reason `'noproc`. Here that happens if `doomed` finishes before
`monitor` runs. An exited process leaves nothing behind: `process-info`
gives `#f` for it.

`spawn-monitor` closes that gap: the monitor is in place before the new
actor runs, so its `DOWN` always carries the real reason. It returns
`(pid . monitor-ref)`. `spawn-link` does the same for a link.

```scheme
(define started (spawn-monitor (lambda () 'done)))
;; a DOWN for (cdr started) arrives with reason normal, never noproc
```

Use `demonitor` with `#t` to remove a monitor and flush any queued stale
notification for that reference.

## Supervision

`std.actor.supervisor` packages the usual "let it crash" pattern with child
specs, restart policies, and restart intensity gates.

```scheme
(import std.actor.supervisor std.actor)

(define specs
  (list
    (child-spec 'worker
                (lambda ()
                  (receive-after 'wait))
                'restart 'permanent
                'shutdown 5000
                'type 'worker)))

(define sup (one-for-one specs 'max-restarts 3 'max-seconds 5))
(supervisor-which-children sup)
(supervisor-count-children sup)
```

Supported strategies:

| Strategy | Behaviour |
| --- | --- |
| `one-for-one` | Restart only the failed child. |
| `one-for-all` | Stop and restart every child when one fails. |
| `rest-for-one` | Stop and restart the failed child and children started after it. |

`std.supervisor` remains as a compatibility shim that re-exports
`std.actor.supervisor`; new code should import `std.actor.supervisor`.

## Gen server behaviour

`std.actor.gen_server` provides an OTP-style server loop with callback state,
synchronous calls, asynchronous casts, and controlled stop/terminate handling.

```scheme
(import std.actor.gen_server)

(define callbacks
  (list
    (cons 'init (lambda (initial) (list 'ok initial)))
    (cons 'handle-call
          (lambda (request from state)
            (if (eq? request 'get)
                (list 'reply state state)
                (list 'reply 'unknown state))))
    (cons 'handle-cast
          (lambda (message state)
            (if (and (pair? message) (eq? (car message) 'inc))
                (list 'noreply (+ state (car (cdr message))))
                (list 'noreply state))))))

(define server (gen-server-start callbacks 0 '(name counter)))
(gen-server-cast 'counter '(inc 3))
(gen-server-call 'counter 'get 1000)      ; => 3
(gen-server-stop 'counter 'shutdown 1000) ; => ok
```

## Distributed actor nodes

A node is one Eta process with a name and a cookie. `std.actor.node`
connects nodes over byte streams (`tcp://`, `ipc://`): a node may listen on
several endpoints and connect to several peers. PIDs carry their node, so
`send` and `monitor` work across nodes unchanged.

```scheme
(import std.actor std.actor.node)

;; process 1
(node-listen "tcp://127.0.0.1:7010" 'name "alpha" 'cookie-file "cookie")
(register 'svc (self))

;; process 2
(node-connect "tcp://127.0.0.1:7010" 'name "beta" 'cookie-file "cookie")
(send (cons 'svc "alpha") 'hello)     ; send to a name on another node
(whereis-on "alpha" 'svc)             ; => #<pid ...>
(nodes)                               ; => (("alpha" id endpoint))
```

Node monitor messages use these shapes:

```scheme
'(nodeup ref node-name node-id)
'(nodedown ref node-name reason)
```

Remote process monitors use the same `DOWN` shape as local monitors. A node
that closes, crashes or stays silent for four liveness ticks is lost: its
processes report `DOWN` with reason `'noconnection`, and rejected cookie
handshakes report node monitor `nodedown` with reason `'bad-cookie`.

Peers must share the cookie, runtime release and (optional) fingerprint;
between machines use `tls+tcp://` (mutual TLS), since plain tcp beyond
loopback carries the cookie in clear and needs `'insecure #t`. Details: [`std.actor.node`](../stdlib/actor-node.md) and the
[node protocol](node-protocol.md).

To run code on another node, start an agent there and use `spawn-on`
([`std.actor.agent`](../stdlib/actor-agent.md)). To spread jobs over local
and remote workers, including processes it launches itself, use
[`std.actor.pool`](../stdlib/actor-pool.md).

## Runtime scheduler controls

The actor scheduler defaults to the pool scheduler. Runtime controls:

| Variable | Meaning |
| --- | --- |
| `ETA_ACTOR_SCHEDULER=thread-per-actor|pool|pool-shadow` | Select scheduler mode. |
| `ETA_ACTOR_REDUCTION_BUDGET=<int>` | Reduction budget before yielding; default `2000`. |
| `ETA_ACTOR_STALL_THRESHOLD_MS=<int>` | How long one call (a sleep, model training, any native call) may hold a scheduler thread while other actors wait, before the scheduler hands its place to a new thread; default `10`. `0` turns handoff off: waiting actors then wait for the call. |
| `ETA_ACTOR_MAX_STALLED_THREADS=<int>` | Most threads that may be handed off and still inside their call at once; default `256`. Past it, waiting actors wait for a call to return. |

## Where `std.net` fits

Use `std.net` when you explicitly want sockets and endpoint-level protocols:

- `nng-socket`, `nng-listen`, `nng-dial`, `nng-close`;
- `send!`, `recv!`, `nng-poll`, `nng-subscribe`, `nng-set-option`;
- transport patterns such as `request-reply`, `pub-sub`, `survey`;
- compatibility helpers such as socket-based child workers.

Do not use `std.net` as the primary local actor API. For actor code, prefer
`std.actor` and send to PIDs or registered names.

## See also

- [`std.actor`](../stdlib/actor.md)
- [`std.actor.supervisor`](../stdlib/actor-supervisor.md)
- [`std.actor.gen_server`](../stdlib/actor-gen-server.md)
- [`std.actor.node`](../stdlib/actor-node.md)
- [`std.actor.agent`](../stdlib/actor-agent.md)
- [`std.actor.pool`](../stdlib/actor-pool.md)
- [Node protocol](node-protocol.md)
- [`std.net`](../stdlib/net.md)
- [Concurrency cookbook](../../cookbook/concurrency.md)
