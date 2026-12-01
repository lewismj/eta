## Queries over the class

A small logic program over the members of the class:

```
step(G, A, C)   :- edge(G, A, C).
causes(G, A, B) :- step(G, A, B).
causes(G, A, B) :- step(G, A, C), causes(G, C, B).
```

`causes(G, value, ret)` lists the graphs in which value causes returns at
all, and `causes(G, ret, value)` those in which the arrow runs the other
way. If a factor causes returns in only some of the graphs the data allow,
any premium claimed for it rests on theory, so the theory had better be
stated and defended. That is the case López de Prado makes for causal
factor investing.
