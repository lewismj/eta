# Node protocol (version 2)

[<- Message Passing & Actors](message-passing.md) · [`std.actor.node`](../stdlib/actor-node.md)

How two Eta nodes talk. The implementation is
`eta/core/src/eta/runtime/actor/node_protocol.h` (codecs) and
`node_transport.cpp` (connections); tests are in
`eta/qa/test/src/actor_distribution_tests.cpp`.

## Decisions

| Decision | Why |
| --- | --- |
| One byte stream per peer (nng stream API over `tcp://`, `tls+tcp://` or `ipc://`), frames prefixed by a u32 length. | Version 1 used one nng `pair0` socket, which holds one peer. Streams give any number of peers, each with its own handshake, liveness and close. |
| Random 46-bit node id per process. | Ids travel in every PID. A per-process counter gave every process id 1, so a PID from another process looked local. 46 bits keep ids immediate fixnums in Eta. |
| Explicit handshake checks: cookie, protocol version, features, runtime release, application fingerprint, duplicate id/name. | Fail at connect time with a reason rather than later with undecodable messages. |
| Tick frames and a silence timeout of four ticks. | TCP keepalive takes minutes to notice a dead peer; a cluster needs seconds. |
| Named send and remote whereis in the protocol. | Agents and services are found by name on a node; PIDs are not known in advance. |
| No closure shipping; remote spawn is a named entry point served by an agent (`std.actor.agent`). | Another process has not loaded the code a closure refers to. Entry points are explicit and auditable. |
| `tls+tcp://` is mutual TLS (nng with Mbed TLS 4.1); plain tcp only on loopback unless allowed. | Plain tcp carries the cookie in clear. Each side checks the other's certificate against one CA, so only nodes given a certificate by it can connect; the cookie is still checked inside. |

## Framing

```
u32 length (little endian)  |  frame (length bytes)
frame = u8 protocol version (2) | u8 type | u32 feature flags | body
```

Integers are little endian. `string` and `bytes` are a u32 length then the
bytes. A `pid` is u64 node id, u64 actor id, u32 incarnation. Decoders are
strict: a short body, trailing bytes, another version or another type are
rejected. Frames over the receiver's limit (default 256 MiB) close the
connection.

## Frames

| Type | Name | Body |
| --- | --- | --- |
| 1 | Hello | u64 node id, u32 tick ms, string name, string cookie, string runtime version, string fingerprint |
| 2 | HelloAck | u8 status, u64 node id, u32 tick ms, string name, string runtime version, string fingerprint, string detail |
| 3 | ActorMessage | pid from, pid to, bytes payload |
| 4 | MonitorRequest | u64 ref, pid watcher, pid target |
| 5 | DemonitorRequest | u64 ref, pid watcher, pid target |
| 6 | DownSignal | u64 ref, pid watcher, pid target, u8 reason kind, bytes reason payload |
| 7 | NamedMessage | pid from, string name, bytes payload |
| 8 | WhereisRequest | u64 request id, string name |
| 9 | WhereisReply | u64 request id, u8 found, pid |
| 10 | Tick | (empty) |
| 11 | LinkRequest | pid from, pid to |
| 12 | UnlinkRequest | pid from, pid to |
| 13 | ExitSignal | pid from, pid to, u8 reason kind, bytes reason payload |

Payloads are values in the binary wire format (`wire_format.h`, magic
`0xEA`): numbers, strings, symbols (by name), lists, vectors, bytevectors,
PIDs, and hash maps and sets (tag 15 and 16: u32 count, then keys and
values). A receiver rebuilds hash tables with its own hashing, since symbol
hashes depend on the interning process.

Feature flags: RemoteSend 1, RemoteMonitor 2, NamedSend 4, Whereis 8,
Tick 16, HashMapWire 32, RemoteLink 64. Version 2 requires all of them.

## Handshake

1. The connecting node sends **Hello**.
2. The listening node checks, in order: readable Hello of this version;
   all required features; cookie (constant-time compare); runtime release
   (`v0.2.0-14-gabc` counts as `0.2.0`) unless version mismatch is allowed;
   fingerprint; the peer's id and name differ from its own and from every
   connected node's.
3. It answers **HelloAck** with status `Ok` (0), `BadCookie` (1),
   `Incompatible` (2), `DuplicateNode` (3) or `VersionMismatch` (4) and a
   detail string. The cookie is never echoed.
4. On `Ok` the listener has already registered the peer, so the connector
   may send at once. The connector checks release and fingerprint too.

A refused cookie or version is reported to node monitors as `nodedown`
(`'bad-cookie`, or an error reason). A duplicate is not: the node already
connected is still up.

## Liveness and loss

Each node sends Tick to every peer once per tick interval (default 1 s),
and both handshake frames carry the sender's interval. A connection that
receives nothing for four of the slower of the two intervals is closed (so
nodes with different `tick-ms` settings do not drop each other) and its node
reported down with reason `'noconnection`, as is a closed or failed stream.
On loss, pending remote whereis calls to that node fail at once, monitors of
its processes get `DOWN` with `'noconnection`, links to them break with
`'noconnection`, and node monitors get `nodedown`.

## Not in version 2

- Relaying: nodes talk only to peers they are connected to; there is no
  automatic full mesh.
- Global names (a cluster-wide registry).
