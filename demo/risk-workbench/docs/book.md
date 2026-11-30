## How CVA is computed

For each counterparty, over 60 monthly steps to five years:

$$\mathrm{CVA} = (1 - R) \sum_k \mathrm{DF}(t_k)\, \mathrm{EE}^*(t_k)\, \mathrm{PD}(t_{k-1}, t_k)$$

- **Default probability** $\mathrm{PD}$ comes from a flat hazard, moved by macro shocks through the counterparty's betas: $\lambda = \lambda_0 e^{\beta \cdot \text{shock}}$.
- **Exposure** is the positive part of a netting-set value that drifts and diffuses; under a CSA, only the move over the margin period above the threshold.
- **Wrong-way risk** replaces the exposure by its expectation *given default at that time*, $\mathrm{EE}^*$, from a one-factor Gaussian copula with correlation $\rho$. At $\rho = 0$ it equals the independent $\mathrm{EE}$.

The **Code** tab shows these functions as they run: `shocked-hazard`, `expected-positive`, `exposure-moments`, `conditional-ee`, `cva`, and `cva-breakdown`, which produced the table above.

## Loading a portfolio

Pick a shipped book from **Portfolio**, or **Load CSV** to price your own. The file stays in the browser and this process; nothing is uploaded elsewhere. One row per counterparty, at most 100:

| Column | Required | Meaning |
|---|---|---|
| `name` | yes | Unique counterparty name |
| `sector` | | Label (default Other) |
| `exposure_vol` | yes | Netting-set volatility $\sigma$, \$ per $\sqrt{\text{year}}$ |
| `exposure_drift` | | Drift $\mu$, \$ per year (default 0) |
| `hazard` | yes | Hazard rate $\lambda_0$ per year, between 0 and 1 |
| `recovery` | | Recovery $R$ in $[0, 1)$ (default 0.4) |
| `beta_oil`, `beta_usd10y`, `beta_eurusd` | | Hazard sensitivity to each macro shock (default 0) |

A new book reprices everything, and restarts the beta calibration and the causal study on its counterparties. A file with an error leaves the current book in place and says which row is wrong.
