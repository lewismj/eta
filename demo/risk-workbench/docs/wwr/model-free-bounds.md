# Model-free bounds

The copula assumes **one** link between exposure and default. This chart asks how high or low the selected counterparty's CVA could be under **every** link, holding fixed only what we trust: the simulated exposure paths and the default probabilities from its hazard.

**The worst case is a transport problem.** Couple 300 exposure paths (each with weight $1/N$) with the default buckets (probabilities $p_j$) to maximise the loss. Its dual has one price $v_j$ per bucket, and **any** prices give a valid bound:

$$\mathrm{CVA}(\pi) \le \frac{1}{N} \sum_n \max_j \left(c_{nj} - v_j\right) + \sum_j p_j v_j$$

The solver (Sinkhorn, in `std.torch`) only makes the bound tighter; it can never make it wrong. Each solve also builds a scenario that actually reaches its value, so the gap to the bound is known. The prices are a hedge: a payment per default bucket plus one per exposure path covers the worst case.

**The dependence budget.** Unconstrained, the worst case pairs default perfectly with peak exposure. The x-axis caps the rank correlation between a path's exposure and its default time. For any multiplier $\mu$,

$$U(\bar\rho) \le T(c - \mu g) + |\mu|\, \bar\rho$$

so each solve draws a straight line that bounds the worst case at **every** budget. The shaded range is the lowest of these lines (and the matching lower bound).

| On the chart | Meaning |
|---|---|
| **Range** | Every CVA consistent with the paths and default probabilities at that rank correlation |
| **Independent** | Exposure and default unrelated |
| **Attained** | Worst-case scenarios the solver built: CVAs actually reached |
| **Copula** | The Gaussian copula's CVA at its measured rank correlation; the highlighted point is nearest the current $\rho$. Points below the independent line are right-way ($\rho < 0$) |

**What it holds fixed.** The bound is exact *for these 300 scenarios and these default probabilities*, with no assumption about how they depend on each other. It says nothing about scenarios that were not simulated: more paths reach further into the tail, so the worst case rises slowly with their number.

**Exact-checked.** The bounds are recomputed from whole cents and integer probabilities, independently of the solver, so no floating-point error can make them optimistic. A Lean proof of the same inequality is the next step.

> **Try this:** press *Compute model-free bounds*, then select CP-17. Whatever the dependence, its CVA cannot exceed the top of the range, about 5-6 times the independent CVA, and the copula sits well inside it. Then apply an oil shock and watch the range move.
