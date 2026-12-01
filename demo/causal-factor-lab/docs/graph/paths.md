## Paths from X to Y

Every simple path between $X$ and $Y$ in the graph, ignoring arrow
directions, found by a logic program (std.logic) over the facts
`step(A, B, ->)` and `step(B, A, <-)`, one pair per edge.

A path is **blocked** by the conditioning set $Z$ (d-separation, Pearl) if
some interior node $N$ on it satisfies one of

$$\textit{blocks}(N) \leftarrow \textit{non\_collider}(N) \wedge N \in Z$$
$$\textit{blocks}(N) \leftarrow \textit{collider}(N) \wedge (\{N\} \cup \mathrm{de}(N)) \cap Z = \varnothing$$

where a collider has both arrows pointing in ($\to N \leftarrow$).

| Type | Open means |
|---|---|
| causal | part of the effect: it should stay open |
| back-door ($X \leftarrow \cdots$) | confounding: it must be blocked |
| non-causal out of $X$ | e.g. through a collider: it must stay blocked |

Select a row to highlight that path in the graph and to see its proof.
