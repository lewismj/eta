## Your regression

The cross-sectional regression

$$r_i = \alpha + \beta\, x_i + \gamma^\top z_i + \varepsilon_i$$

of returns $r$ on the factor $x$ and the controls $z$. The question is
whether $\beta$ is the **causal effect** of $x$ on $r$, i.e.
$\partial\, \mathrm{E}[r \mid do(x)] / \partial x$.

- **Clicking a variable** in the graph adds it to the controls (it is
  shaded, badge *Z*) or removes it. The click mode can instead hide a
  variable (unobserved, badge *U*: it can no longer be a control) or make it
  $X$ or $Y$.
- **Adjust correctly** picks the smallest valid adjustment set found by the
  back-door criterion (see *Identification*).
- **No controls** is the naive regression.

The outcome node shows your estimate, so each change of controls pulses
into it.
