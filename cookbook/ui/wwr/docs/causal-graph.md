# Causal mechanism

The structure the pricer actually uses, with live values for the selected counterparty. Read it left to right: causes on the left, CVA on the right.

- **Drivers** (oil, USD 10y, EUR/USD) move the **hazard** through the counterparty's betas: $\lambda = \lambda_0 \, e^{\beta \cdot \text{shock}}$.
- The hazard sets the **probability of default** within 5 years: $1 - e^{-5\lambda}$.
- The **systemic factor** $Y$ (dashed: latent, never observed) decides *when* default happens and, with strength $\rho$, how large exposure is at that moment.
- **EE | default** is the expected exposure given default, averaged over the horizon.
- **CVA** combines the two.

Edge colour shows the sign (red raises risk, blue lowers it) and thickness the strength. Dotted edges are structural, with no weight.

## Interacting

- **Click a driver** to intervene on it: $do(\text{driver} = \text{shock})$. A pulse runs downstream through every node that moved, and each shows its percentage change. Click it again to remove the intervention.
- **Hover a node** to trace every path through it; the tooltip lists its inputs.

> **Try this:** with CP-17 selected, click Oil. Its oil beta of 2.91 makes the hazard, the default probability and CVA all jump; USD 10y and EUR/USD stay dark.
