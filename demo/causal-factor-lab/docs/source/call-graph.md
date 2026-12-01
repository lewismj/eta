## Call graph

The selected definition in the middle. **Left:** the definitions that call
it. **Right:** the definitions it calls. Amber nodes are library code;
hover for the file. Click any node to go there; *Back* returns.

Calls are found from identifiers: a definition calls `f` if its text uses
the name `f` and `f` resolves to a definition, in the same module first,
then in any other. That is a static approximation: it cannot see calls
made through variables, and a name defined in several modules resolves to
the first one.

It is drawn with the same `chart:dag` as the causal graphs, with pinned
positions.
