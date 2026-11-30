# Scenarios

A **scenario** moves the three macro drivers at once: oil, USD 10y rates and EUR/USD. Moves are relative, like the shock control: oil $+0.40$ is oil up 40%.

Every counterparty's hazard responds through its betas,

$$\lambda = \lambda_0\, e^{\beta_{\text{oil}} s_{\text{oil}} + \beta_{\text{usd}} s_{\text{usd}} + \beta_{\text{eur}} s_{\text{eur}}}$$

and the book is re-priced with the full model, on top of the current assumptions: the same $\rho$, CSA, learned betas and macro shock as the wrong-way risk tab.

**Scenario sets.** *Standard* is seven hypothetical scenarios in the spirit of familiar episodes. Pick a shipped file from **Scenario set**, or **Load CSV** for your own (at most 30 rows):

| Column | Required | Meaning |
|---|---|---|
| `name` | yes | Unique scenario name |
| `oil`, `usd10y`, `eurusd` | | Relative move of each driver (default 0) |
| `note` | | One-line description |

A file with an error leaves the current set in place and says which row is wrong.
