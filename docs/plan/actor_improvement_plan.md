# Plan: actor improvements

Status: agreed 2026-12-23; steps 1 and 2 written 2026-12-23, step 3 written 2026-12-24, step 4 written 2026-12-24; steps 5, 7, 8 and 9 done 2026-12-24; step 6 (but the soak) and step 10 written 2026-12-24, to be tested. Goal: actors that can run for months in one process. Parity with BEAM is not a goal.
Evidence: source review and two small scripts on 0.4.7; no load or soak run yet.

## Rules

- Each fix starts with a test that fails today, and is its own commit.
- Changes to messages or return values go in the release notes, with the old form kept where it can be.
- Step 3 of [the VM plan](vm_optimisation_plan.md) moved the reduction and interrupt checks before this plan began, so step 6's guards for it come early.

## 1. Exited actors leave nothing behind

- Remove an actor's record from `processes_` when it exits and its last slice has ended; join its thread in thread-per-actor mode.
- `process-info` of an exited actor gives `#f`. Monitoring one still gives `DOWN`, with reason `noproc` instead of `error`.
- Finished `temporary` children leave the supervisor's list.
- Test: 100,000 short-lived actors, with the process table and memory back to their starting level.
- Written: a pool actor's record goes when it exits between slices, or when the slice it was killed in ends; a thread's record goes when its thread is done, and the next spawn or shutdown joins the thread. `noproc` is a new exit kind, also across nodes. Tests: 100,000 pool actors and 5,000 threads leave the table at its start size and free every entry; DOWN `noproc` locally and from another node; a temporary child leaves the list.
- Left for step 3: a child that exits before its supervisor's monitor is set up gives `noproc`, so a `transient` child that finishes at once is restarted. A spawn that monitors as it starts would close this.

## 2. Failures say why

- An uncaught error exits with `(error "message")`, plus the location when known, in `DOWN`, `EXIT`, supervisor events and across nodes.
- Check every `eq? reason 'error` in stdlib, Maui and the workbench before changing the shape.
- Crash reports go through one replaceable handler; stderr is the default.
- Checked 2026-12-23: stdlib, Maui and the workbench only show reasons or test `'normal`, `'shutdown` and `'noconnection`; nothing tests `'error`.
- Written 2026-12-23: the reason is `(error "message" "file:line:col")`, the place from the span of the error no handler caught, bare `'error` when nothing is known. It crosses nodes in the DOWN payload (message NUL place). The handler is `ActorSystem::set_crash_reporter` (C++, for hosts and the debugger); Eta code gets crash reports in step 5. Found and fixed on the way: thread-per-actor mode reported a failure as `normal`.

## 3. Gen-servers and supervisors fit together

- `gen-server-run`: the server loop as a child's body, so `child-spec` can supervise it.
- Start waits for `init` and reports its failure; the name is registered before `init` returns. Supervisors start children in order the same way.
- `gen-server-call` tells a reply, a timeout and a dead server apart. Proposed: a new `gen-server-call/checked`, leaving the old call as it is.
- `handle-call` gets a reply handle, and `gen-server-reply` answers later. Call references become unique (today: clock plus mailbox length).
- `supervisor-start-child` accepts a normal child spec. Proposed: carry the closure the way `spawn` does, on the local node only.
- Written 2026-12-24: spawn takes 'link and 'monitor (also 'link-to and 'monitor-by another actor), set up before the actor runs; `spawn-link` and `spawn-monitor` in Eta. This closes the `noproc` gap from step 1. Supervisors and gen-server start use it. Start acknowledgements are `(actor-started pid result)`, sent to the pid in a first `(actor-starter pid)` message; a child spec opts in with `'acks-start` (supervisors by default, `gen-server-spec`). `gen-server-start` keeps its shape (pid or `#f`); `/checked` variants give the reason. A failed linked start unlinks before it exits. Call tags are `(gen-call caller monitor-ref)`. `'handle-call` gets `(gen-from pid tag)`; `gen-server-caller` gives the pid. A child added at run time is spawned by a carrier actor, which holds its start procedure and is linked to the supervisor; on this node only. A supervisor whose child does not start at first stops the children it started and exits with `(shutdown (failed-to-start id reason))`; on a restart, a failed start is an exit like any other.

## 4. Overload and scaling

- Optional mailbox limit per actor, with a chosen response: refuse the send or stop the actor. Unlimited stays the default.
- Index monitors by target, so an exit no longer scans them all.
- Measure contention on the system-wide lock at 1, 4 and 16 threads; split it only if the numbers call for it.
- Written 2026-12-24: a mailbox limit counts payload messages only (queued, and reserved under the system lock before they are pushed, so concurrent senders cannot overshoot); EXIT and DOWN always get in. `'refuse` drops the message and `send/checked` gives `mailbox-full`; `'stop` drops it and ends the actor with the new exit kind `mailbox-full` (also on the wire, after `noproc`). A remote sender is not told. Set by `set-mailbox-limit!`, spawn options `'mailbox-limit`/`'on-full`, and gen-server options. Monitors are indexed by target (`local_monitors_by_target_`), kept by `add_monitor_unsafe`/`drop_monitor_unsafe`; DOWNs go out in the order monitoring began. Lock contention: `pool_lock_contention_profile_opt_in` in the scale tests (`ETA_ACTOR_CONTENTION_PROFILE=1`) reports messages per second for independent ping-pong pairs at 1, 4 and 16 scheduler threads; the numbers decide whether to split the lock. Measured 2026-12-24 (64 pairs x 2000 round trips, 16 hardware threads, two runs): 1 scheduler about 270k messages/s, 4 schedulers 0.84-0.88x, 16 schedulers 0.62-0.63x. Throughput falls as threads are added, so something shared is the limit. This run cannot say whether it is the system lock or the cost of waking actors on other workers. The next step is to time the waits on the system lock, then decide on the split. Done in step 9: the lock was the limit, sends and slices no longer take it, and 16 schedulers now pass 5.31x the messages of one.

## 5. See what actors are doing

- Today: `process-info` for one pid, and `std.actor.view` for snapshots of a supervision tree. Only the debugger can list every actor.
- First, `actor-list` and `scheduler-stats` in Eta: every actor with state, mailbox length, reductions and name, supervised or not.
- Then tracing: `trace-start` with chosen pids or names and event kinds (spawn, exit, link, send, receive, scheduled in and out), and `trace-stop`.
- Events carry time, pid and message size. Message contents only when asked for: they may be private or large.
- Each scheduler thread writes to its own fixed-size buffer. When full it drops the oldest and counts the drops; tracing never blocks an actor.
- Off by default, costing one flag check per event; that cost is measured against the spawn and round-trip baselines.
- Crash reports are one more event kind, so Eta code can receive them. An actor asks for them (proposed: `(crash-reports-to pid)`) and gets `(crash-report pid reason)` messages, for example to show failures of unsupervised actors in an app's own log, which today only reach stderr. They come as messages, not a callback: the dying actor's thread cannot safely call a closure that lives in another actor's heap. Not a second mechanism beside tracing: it uses the same event path.
- Shown in `std.actor.view` as a live timeline and a who-messages-whom graph, and exported as Chrome trace JSON for Perfetto.
- Local node first; following a message across nodes comes after step 7.
- Under way 2026-12-24. Stage 1: `actor-list` and `scheduler-stats` (std.actor). Stage 2: `std.actor.trace` (`trace-start`, `trace-stop`, `trace-events`, `trace-dropped`); the Tracer in actor/trace.h keeps one ring per recording thread and records with try-locks only, dropping and counting what would wait. Events: spawn, exit, link, unlink, send, receive, in, out. Cost: `trace_cost_profile_opt_in` (`ETA_ACTOR_TRACE_PROFILE=1`) reports spawn and round trip with tracing off, on keeping none, and on keeping all. Stage 3: `(crash-reports-to pid [enabled?])` in std.actor; a failure sends each watcher a mailbox message of the new kind CrashReport, decoded as `(crash-report pid reason)`, and is a `crash` trace event (recorded in report_crash, the one place failures are reported). Stage 4: `trace-timeline` and `trace-message-graph` (plain data, std.actor.trace), `chart:timeline` (new SVG chart in std.ui: lanes, spans, marks, arrows, a scrolling window), `actor:timeline` and `actor:message-graph` (std.actor.view), and `trace->chrome` / `trace-write-chrome` (Trace Event Format, for Perfetto). The message graph uses chart:dag: a two-way pair is one bidirected edge and a one-way edge closing a cycle is drawn undirected, so no layout change was needed. Done apart from following messages across nodes, which waits for step 7.

## 6. Quality gates

- A ThreadSanitizer build of the actor tests in CI on Linux, clean or with each suppression explained. Written 2026-12-24: `ETA_ENABLE_TSAN` (Clang/GCC, not with ASan), job `linux-tsan-actors` (Clang 19, RelWithDebInfo) runs the scheduler, runtime and distribution suites; suppressions go in `.github/tsan-suppressions.txt`, empty so far.
- (Skip for now) A nightly soak: spawn, crash, restart, kill and timeouts for an hour, with flat memory and thread counts.
- Guards for the VM plan: kill and fair sharing during a tight loop, long straight-line code and a slow native call. Written 2026-12-24 in `actor_runtime_tests.cpp`, one scheduler each: a looping actor is killed promptly; two looping actors leave a third a turn; a 2000-statement loop body is charged at least one reduction per statement and still yields; an actor in a 3 s native call gets DOWN at once when killed.
- Update the stale pages: `reference/supervisor.md` (old socket design) and the shared-heap note in `next-steps.md`. Done 2026-12-24: the supervisor page describes the actor supervisor, and next-steps says each actor has its own heap.

## 7. Nodes (before use beyond one machine)

- TLS, once mbedTLS is vetted; until then remote tcp stays opt-in. Vetted 2026-12-24, not adopted: NNG (1.11, and its current docs) supports mbedTLS 2.28 and 3.6 only, not 4.x, and 3.6 LTS gets fixes only until March 2027. NNG 2.1 supports Mbed TLS 4.0: TLS moves to step 10, after the NNG upgrade. Done in step 10 (2026-12-24): `tls+tcp://` with mutual TLS.
- A bounded send queue per peer, so a slow node cannot hold a scheduler thread. Done 2026-12-24: a writer thread and queue per connection, `'send-queue-bytes` (default 64 MiB), `'peer-busy` for messages over it, control frames always queued, flush on disconnect and shutdown.
- Reconnect with backoff, then links between nodes. Links done 2026-12-24: Link, Unlink and Exit frames (feature flag 6); exits, noproc and noconnection pass along a link as locally. Reconnect done 2026-12-24: `'reconnect #t` on node-connect, backoff 100 ms doubling to 30 s with jitter, stopped by disconnect-node; lost monitors and links are not restored.
- Closures between nodes: checked 2026-12-24, nothing to fix. No closure bytecode leaves a process: the closure serializer feeds only actor VMs and spawn-thread in the same process (same build, same builtin slots); messages refuse closures, and agents start named entry points. If remote spawn of a closure is ever added, link its builtins by name as .etac format 11 does.

## 8. README and site

- After each step's release, and in full once step 7 is done: say what actors now do in `README.md` (the actors bullet and its links), the site's home and docs pages (`site/src/pages/index.astro`, `site/src/pages/docs/index.astro`, `site/src/pages/docs/tools.astro`), `docs/stdlib.md` and `docs/cookbook/concurrency.md`.
- New pages (tracing, mailbox limits, nodes over TLS) are linked from those places; `site/scripts/check-links.mjs` passes.
- Claims stay accurate: say what is measured (spawn, round trip, soak) and what is not yet done.
- Done 2026-12-24 for steps 1 to 5 and 9: README actors bullet and links, site home card and docs index (new "Actor tracing" entry), `docs/stdlib.md`, and a tracing section in `docs/cookbook/concurrency.md`. Only the measured scheduler figure is claimed; no TLS is said plainly. To redo for step 7: the nodes sentence in each of those places. Redone 2026-12-24 after step 7: links, send queues and reconnect claimed; no TLS stated. Redone 2026-12-24 for step 10: mutual TLS claimed in the README, site home card, `docs/stdlib.md`, the node pages and the message-passing guide.

## 9. Messaging that scales with cores

- Found in step 4: independent actors get slower as scheduler threads are added (0.63x at 16). Does not block step 7; the fix changes no Eta API.
- First, time the waits on the system lock in the step-4 profile, to see whether the lock or waking actors on other workers is the limit.
- Then fix what the numbers show: take sends to a local actor off the system lock (per-actor locking), or keep a woken actor on the sender's worker. Done when 16 schedulers beat 1 on the profile.
- Until then, the README and site (step 8) make no claim that messaging scales with cores.
- Under way 2026-12-24. Lock timing (TimedMutex, reported by the profile): at 16 schedulers the system lock was taken 19 times per message and threads waited on it 82% of the time; the run-queue locks were not the limit. Stage 1: an actor's own receives, mailbox reads and checks use the record its thread holds, a dispatch takes the lock once to start and once to end, and the VM no longer asks for the scheduler mode (which locked) before every primitive: 19 to 3 per message, 16 schedulers 0.54x to 1.05x. Stage 2: a send to a local pool actor, and a dispatch, take no system lock: actors are found through a sharded directory and decide what sender and dispatch share under a per-actor state lock (exits decide retirement under it too); a woken actor goes on the waking worker's queue, with every 61st pick taken from the global queue so nothing there starves. An actor out of budget goes back on the global queue (on its own worker's queue, actors that never wait starved new ones: the active-scale test took 209 s). Measured 2026-12-24: system lock 0 takes per message; one scheduler 303k messages/s (as before), 4 schedulers 2.99x, 16 schedulers 5.31x (1.61M messages/s). Done.

## 10. Upgrade NNG

- Found in step 7: NNG 2.0 was released 18 October 2026 and 2.1.0 on 28 October 2026, and is under active development. We are on 1.11 (the 1.x line is at 1.12.3). NNG 2.1 supports Mbed TLS 3.6 and 4.0, which unblocks TLS.
- Move to NNG 2.1: port `node_transport.cpp` and the `std.net` socket builtins (`nng_primitives.h`) to its API, which breaks with 1.x (see its migration guide). The host and the native sidecars share one NNG library, so they move together.
- Vet Mbed TLS 4.1 LTS (release cadence, support dates) and check that NNG 2.1 builds and passes its TLS tests with it; WolfSSL is out (GPLv3).
- Then TLS between nodes (the step 7 item): `tls+tcp://` endpoints, certificates and keys as node options, and plain tcp beyond loopback stays opt-in.
- Done when every actor, node and net test passes on Windows and Linux, and two nodes on different machines talk over TLS.
- Written 2026-12-24. Mbed TLS: 4.1 is the first 4.x LTS (March 2026, supported to March 2029); 4.1.2 came out 16 November 2026 with 3.6.8 and 4.3.0, the third such release this year. Apache-2.0. Fetched from its release tarball (pinned SHA-256), static, linked into nng only. Port: `nng_init` once per module (`eta/runtime/nng_init.h`), `nng_socket_close`, `nng_recvmsg` for `NNG_FLAG_ALLOC`, `nng_sub0_socket_subscribe`, TCP options set on the dialer or listener, `NNG_OPT_BOUND_PORT`, the 2.x HTTP server and client API in the UI server and its tests, borrowed strings from `nng_stream_get_string`, `NNG_ESTOPPED` ends accept loops, `winpipe://` for spawn on Windows, `tcp://:port` for all interfaces. TLS: `tls+tcp://`, `'tls-cert`, `'tls-key`, `'tls-ca`, mutual (both sides verify against the CA, the dialler checks the host name); tests use fixtures in `eta/qa/test/fixtures/tls`. Left: the two-machine check, and a third-party notices file for the release bundle (none exists; Mbed TLS is Apache-2.0).

## Not planned

Hot code upgrade, ETS-style tables, cluster-wide names, automatic full mesh.

## Acceptance

- Steps 1 to 3, 5 and 6 done: suitable for long-running services on one machine. Steps 7 and 10 as well: across machines.
- Spawn (about 0.27 ms) and round trip (about 31 µs) do not regress beyond noise, measured with repeated runs.
