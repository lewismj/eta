# Risk Workbench — a live `std.ui` demo

[← Back to README](../../README.md) · [Causal xVA engine](xva-wwr.md) ·
[std.ui](../guide/stdlib/ui.md) · [std.chart](../guide/stdlib/chart.md)

One book, several views of it. The workbench prices a book of counterparties
(a generated book of 30, a shipped CSV, or your own) for counterparty credit
risk (CVA) and shows it two ways:

- **Scenario analysis**: the book under macro scenarios, where each change
  comes from, and a **reverse stress test** that solves for the scenario that
  takes CVA to a target.
- **Wrong-way risk**: the causal mechanism behind each CVA, the exposure
  given default in 3D, torch calibrating the macro betas, a DR-learner from
  `std.causal` estimating an effect from confounded history, and model-free
  bounds on CVA under every possible dependence, re-checked in exact integer
  arithmetic.

![The Scenario analysis tab after a reverse stress test: book CVA under each scenario, the attribution of the solved scenario by driver, every counterparty under every scenario, and the biggest movers](img/workbench-scenarios.png)

![The Wrong-way risk tab after a full run: causal graph, 3D exposure given default, beta calibration, causal ML, training loss, model-free bounds, and CVA with its macro elasticities for every counterparty](img/workbench-wwr.png)

It is plain Eta, an Eta package in [`demo/risk-workbench/`](../../demo/risk-workbench/),
over `std.ui`, `std.chart`, `std.torch` and `std.causal`, with no JavaScript
written for the app: the front end is the generic `std.ui` renderer.

```console
cd demo/risk-workbench
eta run                       # opens in the browser; ETA_UI=window for a standalone window
eta test                      # the model, ML, bounds and scenario suites
```

From the repository root, `etai --path stdlib demo/risk-workbench/src/risk_workbench.eta`
does the same.

Every panel has an ⓘ button that explains it, and a **Code** tab with the
Eta behind the panel, cut from the running source: the model, ML or solver
code first, then the code that draws it. The tab stays chosen as you move
between panels, so the whole app can be walked through in code. The page
moves aside, so the drawer never covers a panel.

| Inspect a calculation | Read the code behind a panel |
|---|---|
| ![The Book panel info drawer: the CVA of CP-17 year by year, adding up to the CVA on the causal graph](img/workbench-breakdown.png) | ![The Code tab for the reverse stress test: the response tables, the interpolation and the solver, cut from the running source](img/workbench-code.png) |
| The Book panel's ⓘ: the selected counterparty's CVA year by year (default probability, discount, exposure, exposure on default), adding up to the CVA on the causal graph. | The **Code** tab beside every explanation: here the reverse stress test's tables and solver. |

## Shared by every tab

| Panel | What it explains |
|---|---|
| [Book](../../demo/risk-workbench/docs/book.md) | The portfolio (sample, shipped CSV or your own), book totals, and the selected counterparty's CVA step by step |

The book, its assumptions ($\rho$, CSA, macro shock, learned betas) and the
selected counterparty are shared: change them on one tab and the other
follows.

## Scenario analysis

| Panel | What it explains |
|---|---|
| [Scenarios](../../demo/risk-workbench/docs/scenarios/scenario-set.md) | Scenario sets: standard, shipped CSV or your own |
| [Book CVA under each scenario](../../demo/risk-workbench/docs/scenarios/impact.md) | The full re-priced change in book CVA |
| [Attribution](../../demo/risk-workbench/docs/scenarios/attribution.md) | Each driver alone, and their interaction |
| [Counterparties under each scenario](../../demo/risk-workbench/docs/scenarios/heatmap.md) | Who each scenario hurts |
| [Scenario table](../../demo/risk-workbench/docs/scenarios/scenario-table.md) | The moves, and plausible ranges |
| [Biggest movers](../../demo/risk-workbench/docs/scenarios/movers.md) | The names that matter under the selected scenario |
| [Reverse stress test](../../demo/risk-workbench/docs/scenarios/reverse-stress.md) | Solving for the scenario, then re-pricing it exactly |

## Wrong-way risk

| Panel | What it explains |
|---|---|
| [Assumptions](../../demo/risk-workbench/docs/wwr/assumptions.md) | The controls |
| [Causal mechanism](../../demo/risk-workbench/docs/wwr/causal-graph.md) | The model as a causal graph; interventions with `do(...)` |
| [Exposure given default (3D)](../../demo/risk-workbench/docs/wwr/exposure-surface.md) | The conditional exposure distribution |
| [Exposure profile](../../demo/risk-workbench/docs/wwr/exposure-profile.md) | Expected and conditional exposure over time |
| [Machine learning](../../demo/risk-workbench/docs/wwr/machine-learning.md) | The two live studies |
| [Beta calibration (torch)](../../demo/risk-workbench/docs/wwr/beta-calibration.md) | Learning the macro betas |
| [Training loss](../../demo/risk-workbench/docs/wwr/training-loss.md) | Training and validation error |
| [Causal ML](../../demo/risk-workbench/docs/wwr/causal-study.md) | Confounding, and the DR-learner that removes it |
| [CVA by counterparty](../../demo/risk-workbench/docs/wwr/cva-bars.md) | What drives the size of CVA |
| [CVA elasticity](../../demo/risk-workbench/docs/wwr/elasticity.md) | Sensitivity to macro shocks |
| [Hedge alternatives](../../demo/risk-workbench/docs/wwr/hedges.md) | Macro and CDS hedges for the selected name |
| [Counterparties](../../demo/risk-workbench/docs/wwr/counterparties.md) | The book table |
| [Model-free bounds](../../demo/risk-workbench/docs/wwr/model-free-bounds.md) | CVA under every dependence, against the copula |

## A five-minute walkthrough

1. **Scenarios.** The workbench opens on *Scenario analysis*. An oil spike
   costs the book about $47,000 of CVA; click its bar and the attribution
   shows oil doing nearly all of it.
2. **Reverse stress.** Press *Solve*: the smallest move that takes book CVA
   up 50% is oil +88% with small rate and dollar moves, 1.8 plausible
   ranges, re-priced exactly at +50.0%. *Add as a scenario* puts it in every
   chart.
3. **Wrong-way risk.** Switch tab and drag $\rho$ from 0.35 to −0.4 and back.
   The bold conditional-exposure line crosses expected exposure; the 3D
   surface lifts and falls; the book's wrong-way add-on changes sign.
4. **Intervene.** Click *Oil* in the causal graph (a 10% shock). A pulse
   runs from oil through the hazard to CVA; CP-17's CVA rises from $5,926 to
   $7,482.
5. **Hedge.** Click CP-09's row in the elasticity heatmap. The hedge table
   sizes the Brent futures that neutralise its oil sensitivity, and the CDS
   alternative.
6. **Learn.** Press *Calibrate betas (torch)*. The betas fly onto the
   diagonal while the loss curves fall to the noise floor. Then price the
   book with the learned betas: the scenarios follow.
7. **Drop the model.** Press *Compute model-free bounds*. The range fills
   in: the highest and lowest CVA consistent with the exposure paths and
   default probabilities under **any** dependence, with the copula's CVA
   inside it.
8. **Your book.** *Load CSV* in the Book panel: everything re-prices, and the
   ML restarts on your counterparties.

## Source

- [`src/risk_workbench.eta`](../../demo/risk-workbench/src/risk_workbench.eta): the window, tabs and timer
- [`src/book/`](../../demo/risk-workbench/src/book/): the shared book, assumptions, Book panel and resources
- [`src/scenarios/`](../../demo/risk-workbench/src/scenarios/): scenario library, engine, reverse stress test and tab
- [`src/wwr/`](../../demo/risk-workbench/src/wwr/): the analytic WWR pricer, the two ML studies, the model-free bounds
  ([plan](../plan/xva_wwr_verified_bound.md)) and the tab
- [`docs/`](../../demo/risk-workbench/docs/): the panel help
