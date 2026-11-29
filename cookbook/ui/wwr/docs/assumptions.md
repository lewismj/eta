# What the controls change

Every panel is a view of one model. Moving a control re-prices the whole book of 30 counterparties, and every chart animates to the new numbers.

| Control | Effect |
|---|---|
| **Wrong-way correlation** $\rho$ | How strongly exposure rises when the counterparty defaults. $\rho > 0$ is wrong-way risk, $\rho < 0$ right-way, $\rho = 0$ the standard (independent) CVA. |
| **Macro shock** | Which driver to shock: oil, USD 10y rates or EUR/USD. |
| **Shock size** | The move applied to that driver. Choosing a driver while the shock is 0% applies 10%. |
| **Collateralised (CSA)** | Exposure becomes the move over the margin period of risk, above a threshold. |

## Book totals

- **Book CVA with wrong-way risk**: the sum over counterparties at the current $\rho$.
- **Independent CVA**: the same book at $\rho = 0$.
- **Wrong-way add-on**: the difference, the cost of the dependence between exposure and default.

> **Try this:** drag $\rho$ from 0.35 to -0.4. The add-on turns negative (right-way risk) and the conditional exposure line in the profile drops below expected exposure.
