# Exposure given default (3D)

The whole distribution of exposure **at the moment the counterparty defaults**, not just its mean. Each point is a quantile (50% to 99%) of exposure at a time (up to 5 years).

Conditional on default at $t$, the one-factor copula shifts the exposure driver:

$$Z \mid \text{default at } t \sim N\left(-\rho\, q(t),\; 1 - \rho^2\right), \qquad q(t) = \Phi^{-1}(\mathrm{PD}(t))$$

so the exposure quantile at level $u$ is

$$E_u(t) = \max\left(0,\; \mu t + \sigma\sqrt{t}\left(-\rho\, q(t) + \sqrt{1-\rho^2}\, \Phi^{-1}(u)\right)\right)$$

Colour follows height, from indigo (low) to yellow (the tail).

> **Try this:** drag the surface to orbit it, then move $\rho$. With wrong-way risk the sheet lifts most at the early dates: default is rare then, so it says the most about the state of the world.
