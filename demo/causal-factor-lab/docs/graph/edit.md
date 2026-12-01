## Edit the mechanism

The graph is also the model that generates the data: each arrow
$a \to b$ carries a structural coefficient $w_{ab}$, and

$$V_b = \sum_{a \to b} w_{ab} V_a + s_b\, \varepsilon_b,\qquad \varepsilon_b \sim N(0,1).$$

- **Drag** from one variable onto another to add a cause (strength 0.3).
  Dragging against an existing arrow reverses it.
- **Click an arrow** to select it, then change its strength, reverse it or
  delete it.
- An edit that would make a cycle is refused: in a DAG nothing causes
  itself, even indirectly.

Every other panel and tab recomputes from the edited model: the paths, the
verdict, the identification, a fresh backtest, the specification zoo, the
data PC learns from and the equivalence class.
