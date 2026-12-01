## PC algorithm

The PC algorithm (Spirtes, Glymour and Scheines) learns a causal graph from
conditional independences:

1. **Skeleton.** Start with every pair connected. For conditioning sets of
   size $\ell = 0, 1, 2, \dots$: for each adjacent pair $a - b$ and each set
   $S$ of $\ell$ of $a$'s other neighbours, test $a \perp b \mid S$. If
   independent, delete the edge and record $S$ as their separating set.
2. **Colliders.** For each $a - c - b$ with $a, b$ not adjacent, orient
   $a \to c \leftarrow b$ when $c \notin \mathrm{sep}(a, b)$.
3. **Meek's rules** orient whatever else is forced (no new colliders, no
   cycles).

**Independence tests.** Fisher's z on partial correlations of $n$ simulated
observations (latent variables are not observed), at significance level
$\alpha$; or an **oracle** that answers by d-separation in the true graph,
which is what infinite data would give.

Small $n$ or a tiny effect means missed edges; a large $\alpha$, spurious
ones. A missed or spurious edge changes the colliders, and with them the
orientations downstream.

With data, the observations are drawn on the worker actors, 500 per job.
Each job returns raw moments (count, sums, cross-products), which add up
exactly, so the merged correlation matrix is the same as one drawn in a
single pass.
