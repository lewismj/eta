# Exposure profile

Exposure of the selected counterparty's netting set over 5 years, in monthly steps. The netting set value is $V(t) \sim N(\mu t, \sigma^2 t)$.

| Series | Meaning |
|---|---|
| **Expected exposure** | $\mathrm{EE}(t) = E[V(t)^+]$, independent of default |
| **Conditional on default** | $\mathrm{EE}^*(t)$: expected exposure given default at $t$ (the bold line) |
| **Expected negative exposure** | $E[V(t)^-]$, shown as a negative number |
| **Band** | 5% to 95% range of the netting set value |

The gap between the bold line and expected exposure **is** wrong-way risk; with $\rho = 0$ they coincide. Both have a closed form, $E[(N(m, s^2))^+] = m\,\Phi(m/s) + s\,\varphi(m/s)$, so the book re-prices on every slider move.

> **Try this:** tick *Collateralised (CSA)*. Exposure collapses to the move over the margin period of risk and the profile flattens.
