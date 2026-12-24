# std.actor.trace

[<- Stdlib Reference](./README.md) | [Language Guide](../../language_guide.md) | [Detailed reference](../../stdlib/actor-trace.md)

Trace what actors on this node do: spawns, exits, links, messages, and
their time on a scheduler thread.

```scheme
(import std.actor.trace)
```

| Symbol | Description |
| --- | --- |
| `(trace-start . options)` | Start tracing, replacing a trace already running. `'actors`: a list of pids and registered names (looked up now), or `#t` for every actor (the default); an event is kept when its pid or its peer is one of them. `'kinds`: a list of `spawn exit link unlink send receive in out crash`, or `#t` (the default). `'contents #t` keeps the messages (default `#f`). `'buffer-size`: events kept per scheduler thread (default 16384). |
| `(trace-stop)` | Stop tracing; return the events not yet collected, oldest first. |
| `(trace-events)` | The events since the last call, oldest first; the trace goes on. |
| `(trace-dropped)` | Events the running (or last) trace dropped. |
| `(trace-timeline events [names])` | The events as a timeline, plain data for `chart:timeline`: `'lanes` (one per actor), `'spans` (time on a scheduler thread, from `in` to `out`), `'marks` (spawn, exit, crash, link) and `'arrows` (messages). `names`: `(pid . name)` pairs for lane labels. |
| `(trace-message-graph events [names])` | Who sent messages to whom, plain data for `chart:dag`: `'nodes` and `'edges`, with message and byte counts. Two actors that message each other share one bidirected edge; a one-way edge that closes a cycle is drawn undirected (its label gives the direction), so the graph stays acyclic. |
| `(trace->chrome events [names])` | The events as Chrome trace JSON (the Trace Event Format), a string: one track per actor, slices for its time on a scheduler thread, instant events for the rest. Opens in Perfetto (ui.perfetto.dev, any browser), the Firefox Profiler and `chrome://tracing`. |
| `(trace-write-chrome path events [names])` | Write `trace->chrome` to a file. |

Each event is an alist: `'kind`, `'time` (microseconds since the trace
started), `'pid`, `'peer` (`#f` when there is none) and `'size` (message
bytes). An `exit` or `crash` has `'reason`, the exit reason; an `out` has `'reason`,
why the actor stopped running (`budget-exhausted`, `blocked-on-receive`,
`finished`, `error`). With `'contents #t`, `send` and `receive` have
`'message`.

| Kind | Meaning |
| --- | --- |
| `spawn` | `pid` spawned `peer` (`pid` is `#f` when no actor spawned it). |
| `exit` | `pid` exited. |
| `link`, `unlink` | `pid` linked to (unlinked from) `peer`; `spawn-link` gives a `link` too. |
| `send` | `pid` sent `size` bytes to `peer`. |
| `receive` | `pid` took a message of `size` bytes from its mailbox. |
| `in`, `out` | `pid` started and stopped running on a scheduler thread. |
| `crash` | `pid` failed with an error (also sent as a message to actors that asked with `crash-reports-to`). |

```scheme
(trace-start 'actors (list server) 'kinds '(send receive) 'contents #t)
(gen-server-call server 'status 1000)
(for-each (lambda (e) (display (cdr (assq 'kind e))) (newline)) (trace-stop))
```

To see it, `std.actor.view` draws the events: `actor:timeline` and
`actor:message-graph`. Collect with `trace-events` on each UI tick and keep
the recent ones:

```scheme
(trace-start 'kinds '(spawn exit crash send in out))
(define state (ui:state 'events '()))
(defun refresh! (s)
  (let ((events (append (ui:get s 'events) (trace-events))))
    ;; The last 20,000 events at most.
    (ui:set! s 'events (drop (max 0 (- (length events) 20000)) events))))
(defun view (s)
  (ui:row
    (actor:timeline (ui:get s 'events) 'title "Actors" 'window 2000000)
    (actor:message-graph (ui:get s 'events) 'title "Who messages whom")))
```

For a large trace, `(trace-write-chrome "actors.json" (trace-stop))` and open
the file in Perfetto.

Tracing is off until started, and then costs one check per event. Each
scheduler thread writes to its own buffer; when it is full the oldest event
goes, and `trace-dropped` counts it. Tracing never makes an actor wait: an
event that would have to (its buffer is being read, or a trace is starting
or stopping) is dropped and counted instead. Messages are kept only when
asked for, as they may be large or private.

Only this node's actors are traced; following a message to another node is
not done yet.
