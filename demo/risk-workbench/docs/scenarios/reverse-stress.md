# Reverse stress test

A stress test asks *what does this scenario do?* A reverse stress test asks *which scenario does this?* It solves for the scenario instead of scanning a list.

- **Smallest move to a CVA target**: the smallest combined move of the three drivers, measured in plausible ranges, that takes book CVA up by the target. It is the most plausible way to lose that much.
- **Worst plausible scenario**: the worst combination of moves within the plausible ranges.

**How it solves.** A move changes a counterparty's CVA only through its hazard, $\lambda = \lambda_0 e^{x}$ with $x = \beta \cdot s$, so each CVA is a smooth function of one number. The solver first tabulates that function for every counterparty (41 points; one counterparty per step, so the app stays live), then searches on the tables, where a whole-book price takes microseconds:

$$\min_u \lVert u \rVert \quad \text{subject to} \quad \mathrm{CVA}(u) = \text{target}$$

with $u$ the move in plausible ranges. At the optimum $u$ points along the gradient of CVA (the Lagrange condition), so the search alternates a line search to the target with re-aiming at the gradient there, until the direction stops turning. Gradients are central differences on the tables.

**Exact at the end.** The answer is then re-priced with the full model; *Book CVA (exact)* is that price, not the table's. The tables match the model to about 0.01%.

> **Try this:** solve for +50%, then **Add as a scenario**: the answer appears in every chart, with its attribution and movers.
