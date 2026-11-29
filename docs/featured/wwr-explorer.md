# Wrong-Way Risk Explorer — a live `std.ui` demo

[← Back to README](../../README.md) · [Causal xVA engine](xva-wwr.md) ·
[std.ui](../guide/stdlib/ui.md) · [std.chart](../guide/stdlib/chart.md)

One window, one model, every panel linked. The explorer prices a book of 30
counterparties with wrong-way risk, shows the causal mechanism behind each
CVA, and runs two machine-learning studies live: torch calibrating the macro
betas, and a DR-learner from `std.causal` estimating the oil-shock effect from
confounded history.

```bat
etai --path stdlib cookbook/ui/wwr/wwr.eta                # browser
etai --ui window --path stdlib cookbook/ui/wwr/wwr.eta    # standalone window
```

Every panel has an ⓘ button that explains it. The same text is below, one
file per panel, so it can be read without running the app.

## The panels

| Panel | What it explains |
|---|---|
| [Assumptions](../../cookbook/ui/wwr/docs/assumptions.md) | The controls and the book totals |
| [Causal mechanism](../../cookbook/ui/wwr/docs/causal-graph.md) | The model as a causal graph; interventions with `do(...)` |
| [Exposure given default (3D)](../../cookbook/ui/wwr/docs/exposure-surface.md) | The conditional exposure distribution |
| [Exposure profile](../../cookbook/ui/wwr/docs/exposure-profile.md) | Expected and conditional exposure over time |
| [Machine learning](../../cookbook/ui/wwr/docs/machine-learning.md) | The two live studies |
| [Beta calibration (torch)](../../cookbook/ui/wwr/docs/beta-calibration.md) | Learning the macro betas |
| [Training loss](../../cookbook/ui/wwr/docs/training-loss.md) | Training and validation error |
| [Causal ML](../../cookbook/ui/wwr/docs/causal-study.md) | Confounding, and the DR-learner that removes it |
| [CVA by counterparty](../../cookbook/ui/wwr/docs/cva-bars.md) | What drives the size of CVA |
| [CVA elasticity](../../cookbook/ui/wwr/docs/elasticity.md) | Sensitivity to macro shocks |
| [Hedge alternatives](../../cookbook/ui/wwr/docs/hedges.md) | Macro and CDS hedges for the selected name |
| [Counterparties](../../cookbook/ui/wwr/docs/counterparties.md) | The book table |

## A five-minute walkthrough

1. **Wrong-way risk.** Drag $\rho$ from 0.35 to −0.4 and back. The bold
   conditional-exposure line crosses expected exposure; the 3D surface lifts
   and falls; the book's wrong-way add-on changes sign.
2. **Intervene.** Click *Oil* in the causal graph (a 10% shock). A pulse
   runs from oil through the hazard to CVA; CP-17's CVA rises from $5,926 to
   $7,482. Raise the shock to 20% and oil-sensitive CP-09 ($11,558) overtakes
   the larger but oil-insensitive CP-07 ($10,766).
3. **Hedge.** Click CP-09's row in the elasticity heatmap. The hedge table
   sizes the Brent futures that neutralise its oil sensitivity, and the CDS
   alternative.
4. **Learn.** Press *Calibrate betas (torch)*. The 90 betas fly onto the
   diagonal while the loss curves fall to the noise floor. Then price the
   book with the learned betas.
5. **Learn causally.** Press *Run causal study*. The DR-learner's estimates
   converge on the truth; the naive ones stay biased by market stress.

## Source

- [`cookbook/ui/wwr/wwr.eta`](../../cookbook/ui/wwr/wwr.eta) — the app
- [`cookbook/ui/wwr/wwr-model.eta`](../../cookbook/ui/wwr/wwr-model.eta) — the analytic WWR pricer
- [`cookbook/ui/wwr/wwr-ml.eta`](../../cookbook/ui/wwr/wwr-ml.eta) — the two ML studies
- [`cookbook/ui/wwr/docs/`](../../cookbook/ui/wwr/docs/) — the panel help
