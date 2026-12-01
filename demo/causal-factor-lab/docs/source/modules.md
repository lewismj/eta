## Modules

Every source file behind the lab: its own modules (tabs, models, the actor
pool) and the library modules it stands on: `std.causal` (graphs,
d-separation, back-door and front-door criteria, the ID algorithm, PC),
`std.logic` (unification, `findall`, negation as failure), `std.clp` and
`std.clpb` (constraint solving), `std.actor`, `std.chart`, `std.stats`.

Each file is indexed by one **worker actor**: an `index` job reads it and
returns its top-level definitions, their text and the identifiers they use
(`model/srcindex.eta`). The jobs run in parallel, so the progress bar fills
as the actors finish.

Pick a module to list its definitions, then a definition to read it.
