## Actors

The pool of worker actors doing the lab's computation (`app/pool.eta`).
Actors share nothing: each has its own heap and mailbox, and a message is
copied, so jobs and results are plain lists, vectors, numbers and strings.
The scheduler runs actors on several threads, so jobs from all tabs run in
parallel while the interface stays responsive.

| Job | Used by | Size |
|---|---|---|
| `months` | backtest (Causal graph) | 12 months each |
| `specs` | specification statistics (Specification zoo) | 4 specifications each |
| `trials` | null factors (Specification zoo) | 25 factors each |
| `sample` | PC's data (Discovery) | 500 observations each |
| `index` | source browser (Under the hood) | one file each |

Each job seeds its own random numbers, so results do not depend on which
actor ran it or in what order. Starting a computation again (after an edit)
drops its queued jobs and ignores late results from the old one.

`ETA_LAB_ACTORS` sets the number of workers (default 6). If actors cannot be
started, jobs run one per UI tick in the main process instead.
