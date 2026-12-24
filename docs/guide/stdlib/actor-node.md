# std.actor.node

[<- Stdlib Reference](./README.md) | [Language Guide](../../language_guide.md) | [Detailed reference](../../stdlib/actor-node.md)

Distributed actor nodes: connect Eta processes so actors can message,
look up and monitor each other across them.

```scheme
(import std.actor.node)
```

A node is one Eta process with a name and a cookie. It may listen on any
number of endpoints and connect to any number of peers; every connection is
a byte stream (`tcp://`, `tls+tcp://` or `ipc://`) carrying the [node protocol](../reference/node-protocol.md).
PIDs carry their node, so `send`, `monitor` and `link` work on remote PIDs
unchanged. Related modules:

- [`std.actor`](./actor.md) for PIDs, mailboxes, monitors and the registry
- [`std.actor.agent`](./actor-agent.md) to spawn actors on another node
- [`std.actor.pool`](./actor-pool.md) to spread jobs over local and remote workers
- [`std.net`](./net.md) for raw sockets

| Symbol | Description |
| --- | --- |
| `(node-name)` | This node's name. |
| `(node-listen endpoint . opts)` | Accept peers on `endpoint`; returns the endpoint peers should dial (with the real port for port `0`), or `#f`. |
| `(node-connect endpoint . opts)` | Connect to the node listening on `endpoint`; `#t` once the handshake succeeded, else `#f`. |
| `(node-endpoints)` | Endpoints this node listens on, as peers should dial them. |
| `(nodes)` | Connected peers: `((node-name node-id endpoint) ...)`. |
| `(disconnect-node node-name)` | Close the connection to one peer, after sending what is queued for it, and stop reconnecting to it. |
| `(monitor-node node-name)` | Receive `nodeup` / `nodedown` for that node; returns a monitor ref. |
| `(whereis-on node name [timeout-ms])` | The PID registered as `name` on `node`, `#f` if none, or `(error "why")` when the node cannot be asked (default timeout 5000 ms). |
| `(read-cookie-file path)` | The first line of `path`, trimmed. |

Sending to a name on another node uses a `(name . node)` pair as the target:

```scheme
(send (cons 'logger "eta@worker-1") '(log "hello"))
(send/checked (cons 'logger "eta@worker-1") 'ping)   ; => ok | no-route | no-process | transport-error
```

As for any message, a name that is not registered on the receiving node
drops the message; use `whereis-on` first when that matters.

## Options

`node-listen` and `node-connect` take key/value options:

| Option | Meaning |
| --- | --- |
| `'name n` / `'node-name n` | Node name (string or symbol). Give it with `'cookie`. |
| `'cookie c` | Shared secret; peers with a different cookie are refused. |
| `'cookie-file path` | Read the cookie from a file instead (keeps it off command lines). |
| `'fingerprint s` | Peers must present the same string, e.g. a hash of the package lock, so nodes running different code refuse each other. Default `""`. |
| `'tick-ms n` | Liveness tick, default 1000 ms (min 10). A peer silent for four ticks (its own or ours, whichever is slower) is declared down. |
| `'insecure #t` | Allow plain tcp to or from non-loopback hosts (see Security). |
| `'allow-version-mismatch #t` | Accept peers of another runtime release. |
| `'max-frame-bytes n` | Largest frame accepted from a peer, default 256 MiB. |
| `'send-queue-bytes n` | Bytes of messages queued for one peer before sends to it give `'peer-busy`, default 64 MiB (`ETA_NODE_SEND_QUEUE_BYTES`). Each peer has its own writer thread, so a slow peer never holds up the sender; one that takes longer than four ticks to accept a frame is disconnected. |
| `'tls-cert path`, `'tls-key path` | This node's certificate (with any intermediates) and private key, PEM files, for `tls+tcp://` (see Security). |
| `'tls-ca path` | The CA that peers' certificates must chain to, a PEM file. |
| `'reconnect #t` | `node-connect` only. When the connection is lost later (not by `disconnect-node`), dial the endpoint again: after 100 ms, doubling to 30 s, with jitter, until connected. Each loss gives `nodedown` and each return `nodeup`; monitors and links broken by the loss are not restored, so set them up again on `nodeup`. `disconnect-node` stops it. |

Identity can be set again with the same name and cookie (for a second
`node-listen`); changing it is refused while peers are connected.

Environment overrides: `ETA_NODE_TICK_MS`, `ETA_NODE_MAX_FRAME_BYTES`,
`ETA_NODE_INSECURE=1`, `ETA_NODE_ALLOW_VERSION_MISMATCH=1`.

## Handshake

A connection is refused, with a reason, when:

- the cookies differ (`nodedown` reason `'bad-cookie` on the listener);
- the protocol version or required features differ;
- the runtime release differs (`v0.2.0` and `v0.2.0-14-gabc` are the same
  release; `v0.3.0` is not), unless a side allows version mismatch;
- the fingerprints differ;
- the peer has this node's id or name, or a node with its id or name is
  already connected.

Node ids are random per process, so PIDs from different processes never
collide.

## Monitors and failure

```scheme
'(nodeup ref node-name node-id)
'(nodedown ref node-name reason)
```

- Remote process monitors deliver one `'(DOWN ref process pid reason)`.
- When a node is lost (closed, crashed, or silent for four ticks), monitors
  of its processes get `DOWN` with reason `'noconnection`, and node monitors
  get `nodedown` with reason `'noconnection`.
- A rejected cookie gives `nodedown` with reason `'bad-cookie`.
- `demonitor` with flush `#t` removes queued events for that ref.
- Links work across nodes as they do on one: when either actor exits with
  a reason other than `'normal`, the other gets `'(EXIT pid reason)` if it
  traps exits and exits with the same reason if not. `unlink` on either side
  removes the link on both.
- A link to a remote actor that is not running breaks at once with reason
  `'noproc`. When a node is lost, every link to its actors breaks with
  reason `'noconnection`, on both sides.

## Security

Between machines, use `tls+tcp://`. It is mutual TLS: each node presents its
certificate and checks the peer's against the CA given by `'tls-ca`, so a
node needs `'tls-cert`, `'tls-key` and `'tls-ca` on both sides. A
connecting node also checks that the listener's certificate names the host
it dialled: a DNS name, or an IP address in the certificate's subject
alternative names. The cookie is still checked once the TLS session is up.
TLS comes from nng with Mbed TLS 4.1; TLS 1.0 and 1.1 are not offered.

```scheme
(node-listen "tls+tcp://10.0.0.5:7010" 'name "alpha" 'cookie-file "cookie"
             'tls-cert "alpha.pem" 'tls-key "alpha.key" 'tls-ca "ca.pem")
(node-connect "tls+tcp://10.0.0.5:7010" 'name "beta" 'cookie-file "cookie"
              'tls-cert "beta.pem" 'tls-key "beta.key" 'tls-ca "ca.pem")
```

The cookie travels in clear over plain tcp, so plain tcp is accepted only on
loopback addresses (`127.*`, `localhost`, `::1`) and `ipc://`. To use other
addresses without TLS, pass `'insecure #t` (or set `ETA_NODE_INSECURE=1`),
and only on a network you trust.

## Example

```scheme
;; shell 1
(node-listen "tcp://127.0.0.1:7010" 'name "alpha" 'cookie-file "cookie")
(register 'greeter (spawn (lambda () (let loop () (let ((m (receive-after 'wait)))
                                                    (send (car m) (list 'hello (node-name)))
                                                    (loop))))))
;; shell 2
(node-connect "tcp://127.0.0.1:7010" 'name "beta" 'cookie-file "cookie")
(send (cons 'greeter "alpha") (list (self)))
(receive-after 1000)                   ; => (hello "alpha")
(whereis-on "alpha" 'greeter)          ; => #<pid ...>
```

---

**Source:** [`stdlib/std/actor/node.eta`](../../../stdlib/std/actor/node.eta)
