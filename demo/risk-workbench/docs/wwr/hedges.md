# Hedge alternatives

How to neutralise the selected counterparty's CVA sensitivities.

**Macro hedges.** Each driver is hedged with a linear instrument whose P&L is notional x shock, so

$$\text{notional} = \frac{\partial\, \mathrm{CVA}}{\partial\, \text{shock}} = \mathrm{CVA} \times e$$

and its sign picks the side: buy Brent futures if CVA rises with oil, pay fixed on a USD 10y swap if it rises with rates, and so on. *CVA move* is the change for a 1% move.

**CDS hedge.** Buying protection on the counterparty hedges the hazard directly. A par 5y CDS changes value by about $(1 - R) \times$ risky annuity per unit of hazard, and the notional matches the CVA change for 1 bp of hazard.

> **Alternatives, not a package.** In this model the macro drivers act on CVA only through the hazard, so the three macro hedges and the CDS cover the **same** risk. Use one set or the other.
