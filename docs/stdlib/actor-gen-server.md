# std.actor.gen_server

OTP-style server behaviour built on `std.actor`.

```scheme
(import std.actor.gen_server)
```

| Symbol | Description |
| --- | --- |
| `(gen-server-start callbacks init-arg opts)` | Start a server and wait for its `'init`; returns its pid, or `#f` when the start fails. |
| `(gen-server-start-link callbacks init-arg opts)` | As `gen-server-start`, linked to the caller. |
| `(gen-server-start/checked callbacks init-arg opts)` | Start a server: `(ok pid)` or `(error reason)`. |
| `(gen-server-start-link/checked callbacks init-arg opts)` | As `gen-server-start/checked`, linked to the caller. |
| `(gen-server-run callbacks init-arg opts)` | Run a server in the current actor; returns only when it stops. |
| `(gen-server-spec id callbacks init-arg opts . child-options)` | A child spec that runs a server under a supervisor. |
| `(gen-server-call server request timeout-ms)` | Call a server; returns the reply, or `#f` when there is none. |
| `(gen-server-call/checked server request timeout-ms)` | Call a server and say what happened. |
| `(gen-server-reply from value)` | Answer a call later. |
| `(gen-server-caller from)` | The pid of the actor that made the call. |
| `(gen-server-cast server message)` | Send one asynchronous message; returns `'ok` or `#f`. |
| `(gen-server-stop server reason timeout-ms)` | Stop a server with `reason`; waits until it has exited. |

`callbacks` is an alist containing server callbacks:

- `'init`: `(lambda (init-arg) ...)`  
  Returns `'(ok state)` or `'(stop reason)`.
- `'handle-call`: `(lambda (request from state) ...)`  
  Returns `'(reply value new-state)`, `'(noreply new-state)`, `'(stop reason value new-state)`, or `'(stop reason new-state)`.
- `'handle-cast`: `(lambda (message state) ...)`  
  Returns `'(noreply new-state)` or `'(stop reason new-state)`.
- `'handle-info` (optional): `(lambda (message state) ...)`  
  Handles unmatched mailbox messages; same return contract as `handle-cast`.
- `'terminate` (optional): `(lambda (reason state) ...)`  
  Called before server shutdown initiated by callback return or `gen-server-stop`.

Supported `opts` keys:

- `'name`: register the server under a symbol or string name. The name is
  registered before `'init` runs, so `'init` can already be called by name
  from elsewhere once it returns.
- `'trap-exit`: enable `trap-exit!` in the server process on startup.
- `'timeout`: how long start waits for `'init`, in ms (default 5000).
- `'mailbox-limit` and `'on-full`: a limit on the server's mailbox, as
  `set-mailbox-limit!` in [std.actor](actor.md) sets it.

## Starting

A start waits until `'init` has returned. `gen-server-start/checked` gives
`(ok pid)`, or `(error reason)` when:

- `'init` returns `(stop reason)`: the reason;
- `'init` returns anything else: `(bad-return init value)`;
- `'init` raises an error: the actor's exit reason, `(error "message" "place")`;
- the name is taken: `(already-registered name)`;
- `'init` takes longer than `'timeout`: `timeout` (the server is killed);
- `callbacks` lacks a required callback: `invalid-callbacks`.

`gen-server-start` returns the pid or `#f`. A server whose start fails exits
with the same reason. Linked starts unlink before that exit, so a caller of
`gen-server-start-link` gets the reason and lives; only an error raised in
`'init` takes a caller that does not trap exits down with it, as in Erlang.

## Calls

`gen-server-call/checked` gives:

- `(ok value)`: the server replied;
- `(error noproc)`: there is no such server (unknown name, or it has exited);
- `(error (down reason))`: the server exited before replying;
- `(error timeout)`: no reply within `timeout-ms`. A reply that comes later
  stays in the caller's mailbox as `(gen-reply tag value)`; it never answers
  another call.

`gen-server-call` returns the value, or `#f` in the three other cases, which
a reply of `#f` cannot be told apart from.

`from` in `'handle-call` is a reply handle, not a pid. Return
`'(reply value state)` to answer at once, or keep `from`, return
`'(noreply state)`, and answer later with `(gen-server-reply from value)`,
from the server or any other actor. `(gen-server-caller from)` is the
caller's pid.

## Under a supervisor

`gen-server-run` is the server as the body of an actor. `gen-server-spec`
makes a child spec around it with `'acks-start #t`, so the supervisor waits
for `'init` before it starts the next child, and a child that does not start
stops the supervisor's own start (see
[std.actor.supervisor](actor-supervisor.md)):

```scheme
(supervisor-start
  'strategy 'one-for-one
  'children (list (gen-server-spec 'counter callbacks 0 '(name counter))
                  (child-spec 'reporter (lambda () (run-reporter)))))
```

Message protocol:

```scheme
'(gen-call tag caller request)    ; tag: (gen-call caller monitor-ref), unique
'(gen-cast message)
'(gen-reply tag value)
'(gen-stop tag caller reason)
'(gen-stopped tag ok)
'(actor-started pid result)       ; start acknowledgement: ok or (error reason)
```

Example:

```scheme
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
(gen-server-call 'counter 'get 1000)              ; => 3
(gen-server-call/checked 'counter 'get 1000)      ; => (ok 3)
(gen-server-stop 'counter 'shutdown 1000)         ; => 'ok
(gen-server-call/checked 'counter 'get 1000)      ; => (error noproc)
```
