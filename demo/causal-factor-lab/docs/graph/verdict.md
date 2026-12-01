## Verdict

Two exact numbers from the model, no sampling:

- **True effect**: the causal effect of $X$ on $Y$. With $B$ the matrix of
  structural coefficients, $V = (I - B)^{-1} S \varepsilon$, and the effect is
  the $(Y, X)$ entry of $A = (I-B)^{-1}$: the sum, over directed paths, of
  the products of their coefficients (Wright's path rule).
- **Your estimate**: the population coefficient of your regression,
  $\beta = [\Sigma_{WW}^{-1} \Sigma_{WY}]_X$ with $W = (X, Z)$ and
  $\Sigma = A S^2 A^\top$.

They agree exactly when $Z$ satisfies the back-door criterion. Otherwise
the panel lists the open non-causal paths and any control that descends
from $X$ (a mediator or a collider), the two ways a regression goes wrong.
**Wrong sign** means a strategy built on the estimate trades against the
true premium.
