## Specification search

Every subset of the observed candidate controls is a regression someone
could run and publish: with 5 candidates, $2^5 = 32$ of them. Each is run on
the same simulated twenty years.

- **Valid specifications** satisfy the back-door criterion: they all
  estimate the true effect, up to sampling noise.
- **Biased specifications** estimate something else. Many are
  "significant" ($|t| > 2$) and some significantly have the **wrong sign**.

Significance is not validity: a t-statistic measures noise, not bias.

The statistics are computed on the worker actors, four specifications per
job, from the backtest's stored months; the progress bar shows how many
are done.
