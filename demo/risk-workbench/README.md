# Risk Workbench

A live risk app in Eta: one book of counterparties, priced for counterparty
credit risk (CVA), seen two ways.

- **Scenario analysis**: the book under macro scenarios, the attribution of
  each change to its drivers, every counterparty under every scenario, and a
  **reverse stress test** that solves for the scenario taking CVA to a target,
  then re-prices it exactly.
- **Wrong-way risk**: the causal mechanism behind each CVA, exposure given
  default in 3D, torch calibrating the macro betas, a DR-learner estimating
  an oil-shock effect from confounded history, and model-free bounds on CVA
  under every possible dependence.

![The Scenario analysis tab](../../docs/featured/img/workbench-scenarios.png)

## Run

```console
eta run                      # in this folder; opens in the browser
eta test                     # all suites
```

`ETA_UI=window` opens a standalone window instead of the browser. From the
repository root, `etai --path stdlib demo/risk-workbench/src/risk_workbench.eta`
does the same.

The full walkthrough, with every panel's explanation, is
[docs/featured/risk-workbench.md](../../docs/featured/risk-workbench.md).

## Your own data

- **Portfolio**: *Load CSV* in the Book panel, or drop a file in
  [`portfolios/`](portfolios/). Columns: `name`, `exposure_vol`, `hazard`
  (required), `sector`, `exposure_drift`, `recovery`, `beta_oil`,
  `beta_usd10y`, `beta_eurusd`. See [docs/book.md](docs/book.md).
- **Scenarios**: *Load CSV* in the Scenarios panel, or drop a file in
  [`scenarios/`](scenarios/). Columns: `name` (required), `oil`, `usd10y`,
  `eurusd`, `note`. See [docs/scenarios/scenario-set.md](docs/scenarios/scenario-set.md).

Files stay in the browser and this process; nothing is uploaded elsewhere.

## Layout

```
src/risk_workbench.eta   the window, the tab bar, the timer
src/book/                shared: assumptions, the priced book, Book panel,
                         help and code excerpts, number formats
src/scenarios/           scenario library, engine, reverse stress test, tab
src/wwr/                 WWR pricer, ML studies, model-free bounds, tab
docs/                    one help page per panel (the ⓘ drawers)
portfolios/ scenarios/   shipped CSV files
tests/                   eta test suites
```

Each tab is a module exporting its state, view, timer work and a reset for
a new portfolio; `src/risk_workbench.eta` merges them. Adding a tab means
adding one such module and one line in the tab list.
