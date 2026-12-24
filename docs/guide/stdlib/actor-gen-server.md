# std.actor.gen_server

[<- Stdlib Reference](./README.md) | [Language Guide](../../language_guide.md) | [Detailed reference](../../stdlib/actor-gen-server.md)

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
| `(gen-server-run callbacks init-arg opts)` | Run a server in the current actor: the body of a supervised server. |
| `(gen-server-spec id callbacks init-arg opts . child-options)` | A child spec for a supervisor, which waits for the server's `'init`. |
| `(gen-server-call server request timeout-ms)` | Call a server; returns the reply, or `#f` when there is none. |
| `(gen-server-call/checked server request timeout-ms)` | Call a server: `(ok value)`, `(error noproc)`, `(error (down reason))` or `(error timeout)`. |
| `(gen-server-reply from value)` | Answer a call later, through the handle `'handle-call` received. |
| `(gen-server-caller from)` | The pid of the actor that made the call. |
| `(gen-server-cast server message)` | Send one asynchronous message; returns `'ok` or `#f`. |
| `(gen-server-stop server reason timeout-ms)` | Stop a server with `reason`; waits until it has exited. |

Callback contract and message protocol:

```scheme
;; callbacks alist keys:
'init
'handle-call   ; (request from state): from is a reply handle
'handle-cast
'handle-info   ; optional
'terminate     ; optional

'(gen-call tag caller request)
'(gen-cast message)
'(gen-reply tag value)
```

Supported options:

- `'name` registers the server, before `'init` runs, for name-based
  call/cast/stop.
- `'trap-exit` enables `trap-exit!` when the server starts.
- `'timeout` is how long start waits for `'init` (ms, default 5000).
- `'mailbox-limit` and `'on-full` limit the server's mailbox (see `set-mailbox-limit!`).

A start that fails says why: `'init` returned `(stop reason)` or something
else (`(bad-return init value)`), raised an error (`(error "message"
"place")`), the name was taken (`(already-registered name)`), or `'init`
took too long (`timeout`).

See the runnable cookbook example:
[`cookbook/concurrency/gen-server-counter.eta`](../../../cookbook/concurrency/gen-server-counter.eta)

---

**Source:** [`stdlib/std/actor/gen_server.eta`](../../../stdlib/std/actor/gen_server.eta)
