## Scenario

Each story is the same market told with a different causal structure or a
different regression. The variables are standardised characteristics of a
stock at the start of a month and its return over the month (in %):

| Variable | Role in the default story |
|---|---|
| Value (B/M) | the factor $X$ |
| Return | the outcome $Y$ (noise sd 2.5% a month) |
| Illiquidity | confounder: makes stocks cheap **and** rewarding |
| Profitability | confounder pushing the other way |
| Distress risk | mediator: the mechanism that pays the premium |
| Media attention | collider: caused by value and by returns |
| Rate shock | affects returns only |

The true value premium in the default story is $+0.06$: a 1 sd cheaper stock
earns 0.06% more a month, all of it through distress risk
($0.5 \times 0.12$).

| Scenario | What it shows |
|---|---|
| The full picture | every error at once; try controls one by one |
| Confounding | omitted variables, and a partial fix that flips the sign |
| Collider bias | Berkson's paradox from conditioning on attention |
| Over-control | adjusting for the mechanism removes the premium |
| Hidden confounder | no regression works; the front-door formula does |

The idea follows López de Prado, *Causal Factor Investing* (Cambridge
Elements, 2023): a factor model is a causal claim, so it needs a causal
graph, and without one, specification errors bias the estimated premium,
sometimes enough to reverse its sign.
