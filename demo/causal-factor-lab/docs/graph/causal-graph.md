## Causal graph

A directed acyclic graph (DAG): an arrow $a \to b$ says $a$ is a direct
cause of $b$. Its numbers are the structural coefficients.

**Colours show paths between $X$ and $Y$** given your controls:

- **green**: an open causal path, $X \to \cdots \to Y$; the effect flows here;
- **red**: an open non-causal path; it adds association that is not effect,
  i.e. bias;
- **grey dashes**: a blocked path (select a row in *Paths* to see one).

Badges: **X** factor, **Y** outcome, **Z** control (also shaded),
**U** unobserved. Hover a variable to trace every directed path through it.

Drag between variables to add arrows, click an arrow to edit it, click a
variable to use it in the regression.
