# CVA by counterparty

Every counterparty's CVA, with wrong-way risk at the current assumptions, largest first. The elasticity heatmap beside it lists the counterparties in the same order, so a row reads across: size on the left, sensitivity on the right.

$$\mathrm{CVA} = (1 - R) \sum_k \mathrm{DF}(t_k)\, \mathrm{EE}^*(t_k)\, \mathrm{PD}(t_{k-1}, t_k)$$

Size is driven by the **default probability** (base hazard), the **loss given default** $1 - R$ and the **exposure** (volatility and drift). A macro beta does not change CVA until that driver is shocked.

> **Try this:** click a bar to select that counterparty everywhere. Then apply an Oil +20% shock: oil-sensitive names such as CP-09 climb past larger but oil-insensitive ones such as CP-07.
