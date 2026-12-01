## Backtest

Twenty years of months, 300 stocks a month, drawn from the model. Each
month's cross-sectional regression slope on $X$ is the return of a
long-short factor-mimicking portfolio (Fama and MacBeth, 1973); the lines
add them up:

- **Your regression**: with your controls;
- **No controls**: the naive factor;
- **Valid adjustment**: with a minimal back-door set;
- **True effect**: $12\,\tau$ per year.

**Regime change.** Half-way, the mechanism that makes stocks cheap
changes: every coefficient *into* value is multiplied by the slider value
(by default reversed). Nothing about value's own effect changes.

A causal estimate is **invariant** to that: it measures $X$'s mechanism,
which is untouched, so the valid line keeps its slope. A confounded
estimate is a mixture of effect and confounding, and the mixture changes
with the regime: the naive premium can collapse or reverse. The Sharpe
ratios before and after the change in the *Regime change* panel make it a
number. This is why a causal factor is more robust out of sample than an
associational one.

Only the model and the regime need new data; changing the controls
replays the stored months instantly.

**On actors.** The twenty years are twenty `months` jobs of twelve months
each, spread over the worker actors (*Under the hood*); the progress bar in
*Regime change* fills as they finish, and the lines draw as far as the
months are complete.
