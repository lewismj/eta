## Data and theory

**Data** supply the skeleton and the v-structures: from the true graph
(what infinite data would give), or from PC's result in *Discovery*.

**Theory** supplies constraints. Each statement forbids some arrows:

| Statement | Forbids |
|---|---|
| Returns are realised after characteristics | Return → Illiquidity, Profitability, Value, Distress |
| Valuation does not cause fundamentals | Value → Illiquidity, Value → Profitability |
| Coverage reacts to prices | Media attention → anything |
| Rate shocks are exogenous | anything → Rate shock |
| Cheapness signals distress | Distress → Value |

The class is the set of DAGs that satisfy both. It is enumerated with
**CLP(B)** (std.clpb): one Boolean per skeleton edge (1 = $u \to v$,
0 = $v \to u$), with constraints

- each v-structure $a \to c \leftarrow b$: $\ell_{ac} = 1,\ \ell_{bc} = 1$;
- each other unshielded $a - c - b$: $\neg(\ell_{ac} \wedge \ell_{bc})$;
- each forbidden $a \to b$: $\ell_{ab} = 0$;

labelled for all solutions, then filtered for acyclicity. If the theory
contradicts the data, nothing is left.

Try *Over-control* or *Confounding* in the *Causal graph* tab: there the
direction between value and its neighbour cannot be read from data, and
the theory toggles decide it.
