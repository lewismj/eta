# CVA elasticity to macro shocks

**Sensitivity, not size.** Each cell is the percentage change in a counterparty's CVA for a 1% shock to a driver:

$$e = \frac{\partial \log \mathrm{CVA}}{\partial\, \text{shock}} \approx \frac{\log \mathrm{CVA}(+10\%) - \log \mathrm{CVA}(-10\%)}{0.2}$$

Red raises CVA when the driver rises; blue lowers it. Since $\lambda = \lambda_0 e^{\beta \cdot \text{shock}}$, the elasticity is roughly the beta times how strongly CVA responds to the hazard (a little under 1).

**Reading it.** A bright cell is a concentrated wrong-way exposure to that driver. CP-17 (oil beta 2.91) and CP-09 (2.07) are oil names; CP-12 has a negative rates beta, right-way risk to USD 10y.

> **Try this:** click a row to select that counterparty. Rows follow the bar chart's order, largest CVA first. The hedge table below shows how to neutralise the sensitivities in its row.
