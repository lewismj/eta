# std.causal.learn

[← std.causal](../causal.md) · [← Stdlib Reference](../README.md) · [Language Guide](../../../language_guide.md)

Structure-learning helpers for causal graphs.

```scheme
(import std.causal.learn)
```

## Conditional-independence tests

Each test returns `(independent? . p-value)`.

| Symbol | Description |
| --- | --- |
| `(learn:ci-test:fisher-z data x y z alpha)` | Fisher-Z partial-correlation test. |
| `(learn:ci-test:chi2 data x y z alpha)` | Discrete chi-square test. |

## Search

| Symbol | Description |
| --- | --- |
| `(learn:pc data alpha ci-test)` | PC algorithm: skeleton (separating sets drawn from either end's neighbours), unshielded colliders, Meek propagation. Assumes no hidden common causes. Returns a CPDAG with `(u -> v)` and `(u -- v)` edges. |
| `(learn:fci data alpha ci-test [max-pds-size] ['selection-bias #t])` | FCI (Spirtes et al.; rules of Zhang 2008): PC skeleton refined by Possible-D-SEP tests (sets of at most `max-pds-size` nodes, default 3, `#f` for any; also `'max-pds-size n`), colliders, rules R1–R4 and R8–R10. Allows hidden common causes. By default no selection bias; with `'selection-bias #t` the sample may be selected on unobserved variables (survivorship) and rules R5–R7 apply too: a tail then means an ancestor of the other end or of the selection, and `(u -- v)` a dependence the selection may have created. Returns a PAG: `(u o-o v)`, `(u o-> v)`, `(u -> v)`, `(u <-> v)` (hidden common cause), `(u -- v)`, `(u -o v)`; a circle is a mark the data cannot decide. |
| `(learn:ges data ['penalty-discount c])` | GES (Chickering 2002): greedy Insert then Delete over equivalence classes, Gaussian BIC score `-n/2 log σ² - c·k/2 log n` (default `c` 1). Score based: no alpha or CI test. Returns a CPDAG. |
| `(learn:pcmci data tau-max alpha ['ci-test f] ['pc-alpha a] ['max-conds k])` | PCMCI (Runge et al. 2019) for time series, rows in time order: PC1 selects lagged parents (lags 1..`tau-max`, level `pc-alpha`, default 0.2), then the MCI test of each link given the parents of both ends. `ci-test` defaults to Fisher-z. Returns `(x lag -> y p-value)` (x at t − lag drives y at t) and contemporaneous `(x 0 -- y p-value)`. |
| `(learn:notears data lambda1 max-iter [w-threshold])` | Linear NOTEARS (Zheng et al. 2018): least squares + `lambda1`·L1, acyclicity `tr(exp(W∘W)) = d` by augmented Lagrangian (at most `max-iter` rounds), proximal-gradient inner solver; keeps weights ≥ `w-threshold` (default 0.3) in size. Returns `(u -> v)` edges. Scale dependent, like the original: standardising the data can change the answer. |

---

**Source:** [`stdlib/std/causal/`](../../../../stdlib/std/causal/)

