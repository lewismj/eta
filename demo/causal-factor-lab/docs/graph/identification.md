## Identification

Can $P(y \mid do(x))$ be computed from observational data, and how?
(std.causal)

**Back-door criterion.** A set $Z$ is valid if no member descends from $X$
and $Z$ blocks every path into $X$. Then

$$P(y \mid do(x)) = \sum_z P(y \mid x, z)\, P(z),$$

and in a linear model the effect is the coefficient on $x$ in the regression
of $y$ on $x$ and $Z$. The panel lists the **minimal** valid sets among
observed variables (`dag:adjustment-sets-observed`).

**Front-door criterion.** If every valid set needs an unobserved variable,
a mediator $M$ can still identify the effect when all of $X$'s effect goes
through $M$, nothing confounds $X$ and $M$, and $X$ blocks the back-door
paths from $M$ to $Y$:

$$P(y \mid do(x)) = \sum_m P(m \mid x) \sum_{x'} P(y \mid x', m)\, P(x').$$

**ID algorithm.** Otherwise the graph is projected onto the observed
variables (hidden common causes become bidirected edges) and the complete
ID algorithm of Shpitser and Pearl (2006) decides; when it fails, no
formula exists, and no regression measures the effect.
