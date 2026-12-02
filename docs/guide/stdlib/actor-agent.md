# std.actor.agent

[<- Stdlib Reference](./README.md) | [Language Guide](../../language_guide.md) | [Detailed reference](../../stdlib/actor-agent.md)

Spawn actors on other nodes.

```scheme
(import std.actor.agent)
```

Closures do not travel between processes: a node cannot run code it has not
loaded. A node that accepts remote spawns therefore runs an **agent** with
an explicit table of entry points, and a remote spawn names one of them. The
entry procedure runs in a new actor on the agent's node, applied to the
arguments sent with the request, which must be plain data (numbers, strings,
symbols, lists, vectors, hash maps, PIDs).

| Symbol | Description |
| --- | --- |
| `(spawn-on node entry args [timeout-ms])` | Spawn entry point `entry` on `node` with `args`; returns the new PID. Raises when the node is not connected, has no agent or no such entry, or does not answer in time (default 5000 ms). |
| `(agent:serve entries . opts)` | Serve spawn requests in the calling actor, registered as `eta_node_agent`, until `(stop)`. `entries` is an alist `((name . procedure) ...)`. Option `'parent node` ends it when that node goes down. |
| `(agent:main entries args)` | Entry point of an agent process: configure the node from command-line `args`, listen and/or connect, write the ready file, serve. |
| `(agent:ping node [timeout-ms])` | The entry names the agent on `node` serves, or `#f`. |
| `(agent:handle entries message)` | Act on one agent message (for custom loops). |
| `(agent:parse-arguments args)` | Parse agent flags into an alist. |
| `agent:name` | `'eta_node_agent`. |

## Agent processes

```scheme
;; worker.eta
(module worker
  (import std.actor std.actor.agent)
  (begin
    (defun score (reply-to job) (send reply-to (list 'scored job (* job job))))
    (defun main (args) (agent:main (list (cons 'score score)) args))))
```

```sh
etai worker.eta -- --name eta@w1 --listen tcp://127.0.0.1:9100 --cookie-file cookie
```

| Flag | Meaning |
| --- | --- |
| `--name N` | Node name (required). |
| `--cookie C` / `--cookie-file F` | Cookie (one is required; prefer the file). |
| `--listen EP` | Accept peers on `EP`. |
| `--connect EP` | Connect to the node at `EP` (e.g. the coordinator). |
| `--parent NODE` | Exit when node `NODE` goes down. |
| `--ready-file F` | Write the bound endpoint (or `connected`) and a newline to `F` once serving. |
| `--fingerprint S`, `--tick-ms N`, `--insecure` | As the `std.actor.node` options. |

Then, from a connected node:

```scheme
(node-connect "tcp://127.0.0.1:9100" 'name "eta@main" 'cookie-file "cookie")
(spawn-on "eta@w1" 'score (list (self) 7))
(receive-after 1000)          ; => (scored 7 49)
(agent:ping "eta@w1")         ; => (score)
```

## Protocol

Messages to `(eta_node_agent . node)`:

```scheme
(spawn-request reply-to ref entry args)  ; -> (spawned ref pid) | (spawn-error ref message)
(ping reply-to ref)                      ; -> (pong ref node-name entry-names)
(stop)                                   ; the agent returns 'stopped
```

---

**Source:** [`stdlib/std/actor/agent.eta`](../../../stdlib/std/actor/agent.eta)
