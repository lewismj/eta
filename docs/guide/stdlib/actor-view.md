# std.actor.view

[<- Stdlib Reference](./README.md) | [Language Guide](../../language_guide.md) | [Detailed reference](../../stdlib/actor-view.md)

Live views of a supervision tree for [`std.ui`](ui.md) apps: the tree as a
graph, a process table and an event log.

```scheme
(import std.actor.view)
```

| Symbol | Description |
| --- | --- |
| `(actor:tree-snapshot supervisor [name])` | Snapshot a running tree: `'root` (from `supervisor-tree`), `'nodes` (one row per actor), `'events` (all supervisors' events, newest first) and `'time-ms`. |
| `(actor:snapshot-nodes snapshot)` | The actor rows: `'path 'parent 'id 'label 'kind 'kind-text 'pid 'pid-text 'alive 'depth 'doc 'restart 'restarts 'strategy 'recently-restarted 'state 'state-text 'mailbox 'reductions 'last-yield`. |
| `(actor:snapshot-events snapshot)` | The event rows: `'time-ms 'ago 'supervisor 'event 'child 'detail`. |
| `(actor:find snapshot path)` | The row for the actor at `path` (`"app/pricing/cva"`), or `#f`. |
| `(actor:tree-graph snapshot . props)` | The tree as a `chart:dag`, root on the left. Supervisors show their strategy, workers their restart count; stopped actors are greyed, recently restarted ones marked; hovering shows an actor's `'doc` and state. Props go to `chart:dag` (`'title`, `'selected`, `'on-select` with a path, `'height`, `'info` ...). |
| `(actor:process-table snapshot . props)` | One row per actor: path, kind, run state, mailbox, reductions, restarts, what it does. Props go to `ui:table`. |
| `(actor:event-table snapshot . props)` | Recent supervisor events: starts, exits with reasons, restarts with the strategy, give-ups. Props go to `ui:table`. |
| `(actor:node-details snapshot path)` | Key/value details of one actor for a side panel; `#f` when `path` is unknown. |
| `(actor:timeline events . props)` | Trace events (from [`std.actor.trace`](actor-trace.md)) as a `chart:timeline`: a lane per actor, labelled with its registered name when it has one; time on a scheduler thread as spans (busy when it ran out of budget, red when it failed), spawns, exits, crashes and links as marks, messages as arrows between lanes. Props go to `chart:timeline`; keep the events from `trace-events` across UI ticks and pass `'window` to watch live. |
| `(actor:message-graph events . props)` | Who sent messages to whom, as a `chart:dag`: a node per actor (hover: messages sent and received), an edge per pair with messages and bytes; two actors that message each other share one two-way edge. Props go to `chart:dag`. |

Take a new snapshot on each UI tick to watch the tree live:

```scheme
(define state (ui:state 'snap (actor:tree-snapshot sup 'app)))
(defun refresh! (s) (ui:set! s 'snap (actor:tree-snapshot sup 'app)))
(defun view (s)
  (ui:window "Actors"
    (ui:row
      (actor:tree-graph (ui:get s 'snap) 'title "Supervision tree")
      (actor:event-table (ui:get s 'snap) 'title "Events"))))
(ui:run view state 'on-tick refresh! 'tick-ms 500)
```

A snapshot asks each supervisor to describe itself (one message round trip
per supervisor, waiting at most a second for each) and reads each actor's
`process-info`. Describe each child with the `'doc` option of `child-spec`
so the views can say what it does.

See [`cookbook/concurrency/supervision-tree.eta`](../../../cookbook/concurrency/supervision-tree.eta)
for a complete app.
