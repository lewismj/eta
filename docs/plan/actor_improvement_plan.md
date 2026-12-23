# Plan: actor improvements

Status: agreed 2026-12-23; step 1 written 2026-12-23. Goal: actors that can run for months in one process. Parity with BEAM is not a goal.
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

## 3. Gen-servers and supervisors fit together
- `gen-server-run`: the server loop as a child's body, so `child-spec` can supervise it.
- Start waits for `init` and reports its failure; the name is registered before `init` returns. Supervisors start children in order the same way.
- `gen-server-call` tells a reply, a timeout and a dead server apart. Proposed: a new `gen-server-call/checked`, leaving the old call as it is.
- `handle-call` gets a reply handle, and `gen-server-reply` answers later. Call references become unique (today: clock plus mailbox length).
- `supervisor-start-child` accepts a normal child spec. Proposed: carry the closure the way `spawn` does, on the local node only.

## 4. Overload and scaling
- Optional mailbox limit per actor, with a chosen response: refuse the send or stop the actor. Unlimited stays the default.
- Index monitors by target, so an exit no longer scans them all.
- Measure contention on the system-wide lock at 1, 4 and 16 threads; split it only if the numbers call for it.

## 5. See what actors are doing
- Today: `process-info` for one pid, and `std.actor.view` for snapshots of a supervision tree. Only the debugger can list every actor.
- First, `actor-list` and `scheduler-stats` in Eta: every actor with state, mailbox length, reductions and name, supervised or not.
- Then tracing: `trace-start` with chosen pids or names and event kinds (spawn, exit, link, send, receive, scheduled in and out), and `trace-stop`.
- Events carry time, pid and message size. Message contents only when asked for: they may be private or large.
- Each scheduler thread writes to its own fixed-size buffer. When full it drops the oldest and counts the drops; tracing never blocks an actor.
- Off by default, costing one flag check per event; that cost is measured against the spawn and round-trip baselines.
- Shown in `std.actor.view` as a live timeline and a who-messages-whom graph, and exported as Chrome trace JSON for Perfetto.
- Local node first; following a message across nodes comes after step 7.

## 6. Quality gates
- A ThreadSanitizer build of the actor tests in CI on Linux, clean or with each suppression explained.
- A nightly soak: spawn, crash, restart, kill and timeouts for an hour, with flat memory and thread counts.
- Guards for the VM plan: kill and fair sharing during a tight loop, long straight-line code and a slow native call.
- Update the stale pages: `reference/supervisor.md` (old socket design) and the shared-heap note in `next-steps.md`.

## 7. Nodes (before use beyond one machine)
- TLS, once mbedTLS is vetted; until then remote tcp stays opt-in.
- A bounded send queue per peer, so a slow node cannot hold a scheduler thread.
- Reconnect with backoff, then links between nodes.

## Not planned
Hot code upgrade, ETS-style tables, cluster-wide names, automatic full mesh.

## Acceptance
- Steps 1 to 3, 5 and 6 done: suitable for long-running services on one machine. Step 7 as well: across machines.
- Spawn (about 0.27 ms) and round trip (about 31 µs) do not regress beyond noise, measured with repeated runs.
