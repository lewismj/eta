# Supervision Trees

[<- Back to README](../../../README.md) · [Message Passing](message-passing.md) ·
[std.actor.supervisor](../stdlib/actor-supervisor.md) · [Gen server](../stdlib/actor-gen-server.md)

---

## Overview

A supervisor is an actor that starts other actors (its children), restarts
them when they exit, and gives up when they keep failing. Supervisors can be
children of supervisors, which makes a supervision tree: each part of an
application restarts on its own, and a fault that keeps coming back is
passed up the tree until something can deal with it.

Supervisors live in [`std.actor.supervisor`](../stdlib/actor-supervisor.md),
which lists every function and option. `std.supervisor` re-exports its
`one-for-one`, `one-for-all` and `rest-for-one` for older code.

```scheme
(import std.actor std.actor.supervisor)

(define sup
  (supervisor-start-link
    'strategy 'one-for-one
    'children
      (list (child-spec 'feed (lambda () (run-feed)) 'doc "Market data feed")
            (supervisor-spec 'pricing
              'strategy 'one-for-all
              'doc "Pricing engines, restarted together"
              'children (list (child-spec 'cva (lambda () (run-cva)))
                              (child-spec 'pfe (lambda () (run-pfe))))))))
```

A child spec gives the child's id and its body, a procedure of no arguments
run in a new actor. `supervisor-start` returns once every child has started,
in order.

---

## Strategies

| Strategy | When a child fails |
|----------|--------------------|
| `one-for-one` | Only that child is restarted. |
| `one-for-all` | Every child is stopped and all are restarted. |
| `rest-for-one` | That child and the children started after it are restarted. |

Each child's `'restart` option decides whether it is restarted at all:
`'permanent` (always, the default), `'transient` (only after an abnormal
exit) or `'temporary` (never; it leaves the supervisor's list when it exits).

**Restart intensity.** When children restart more than `'max-restarts`
times (default 3) within `'max-seconds` (default 5), the supervisor stops
its children and exits. Its own supervisor then sees it fail and applies
its strategy, so a fault that restarts cannot cure moves up the tree.

---

## Lifetimes

Lifetimes follow Erlang:

- A supervisor links to and monitors each child before the child runs, and
  traps exits. When a supervisor dies, however it dies, its children die
  with it, and no child exit is missed.
- Children start in order. A child with `'acks-start` (supervisors, and
  servers from `gen-server-spec`) has finished starting before the next
  one starts; one that takes longer than `'start-timeout` is killed.
- A supervisor stops a child by sending exit reason `'shutdown` and waiting
  up to the child's `'shutdown` time (ms) for it to finish, then killing
  it. `'brutal-kill` kills at once; `'infinity` waits, the default for
  supervisors, which stop their own children first.
- Children stop in reverse start order.
- A supervisor started with a parent (`supervisor-start-link`, or as a
  child) stops its children and exits when the parent exits.

A child that fails exits with a reason that says why, such as
`(error "message" "file:line:col")`; the supervisor's events record it, and
crash reports go to the crash handler (see
[std.actor](../stdlib/actor.md)).

---

## Looking inside

- `supervisor-which-children`, `supervisor-count-children`: the children
  now.
- `supervisor-describe`: one supervisor as data, with restart counts and
  recent events.
- `supervisor-tree`: the same for a whole tree, for tools.
  [`std.actor.view`](../stdlib/actor-view.md) draws it.
- `supervisor-start-child`, `supervisor-terminate-child`,
  `supervisor-restart-child`, `supervisor-delete-child`: change a running
  supervisor.

---

## Source Locations

| Component | File |
|-----------|------|
| Supervisors | [`stdlib/std/actor/supervisor.eta`](../../../stdlib/std/actor/supervisor.eta) |
| Compatibility module | [`stdlib/std/supervisor.eta`](../../../stdlib/std/supervisor.eta) |
| Actors | [`stdlib/std/actor.eta`](../../../stdlib/std/actor.eta), [Message Passing](message-passing.md) |
