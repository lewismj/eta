# Causal ML: the oil-shock effect

Can the effect of an oil shock on each counterparty's credit be **learned from history** when the history is confounded?

**The data** (simulated: 240 days, 30 counterparties):

- An oil-shock day is the *treatment*. It is more likely when markets are stressed: $P(\text{shock}) = \operatorname{logistic}(-0.8 + 1.2\,v)$ for stress $v$.
- Each counterparty's log hazard moves by $0.08\,v + 0.05 \cdot \text{leverage} + \tau_i \cdot \text{shock} + \text{noise}$.
- The true effect is $\tau_i = 0.1\,\beta_{\text{oil},i}$, observed only through the counterparty's *energy share*.

Stress raises both the chance of a shock and every hazard, so it **confounds** the comparison.

| Estimate | Method |
|---|---|
| **Naive** (orange) | Average move on shock days minus other days, per counterparty. It picks up the stress, so it sits above the diagonal. |
| **DR-learner** (blue) | `std.causal`: outcome models per arm plus a propensity model give a doubly robust pseudo-outcome, regressed on energy share, leverage and stress. It adjusts for stress and converges on the diagonal. |

Each tick reveals 8 more days and refits. The RMSE of both against the truth is in the Machine learning panel.

> **Try this:** run the study and watch the blue points slide onto the diagonal while the orange ones stay high. More data does not fix confounding; adjustment does.
