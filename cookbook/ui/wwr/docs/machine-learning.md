# Machine learning

Two studies that run a few steps on every UI tick, so they animate. Both can be paused and resumed.

- **Calibrate betas (torch)** learns the 90 macro betas from synthetic market data; see *Beta calibration* and *Training loss*. When it finishes, *Price the book with learned betas* re-prices everything from the learned values.
- **Run causal study** estimates the effect of an oil shock per counterparty from confounded history, with a DR-learner from `std.causal`; see *Causal ML*.

| Figure | Meaning |
|---|---|
| **Max beta error** | Largest absolute gap between a learned and a true beta |
| **Naive RMSE** | Error of the naive per-counterparty difference in means |
| **DR-learner RMSE** | Error of the causal estimate; it falls as days accumulate |
