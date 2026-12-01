# Demos

Showcase applications written in Eta. Unlike the [cookbook](../cookbook/),
whose examples each teach one thing, a demo is a complete app. Demos are
plain Eta packages: nothing here is part of the C++ build.

| Demo | What it shows |
|---|---|
| [`causal-factor-lab/`](causal-factor-lab/) | Causal factor investing, hands on: an editable causal graph that is also the data-generating model, every regression path shown open or blocked with a logic proof, back-door/front-door/ID identification, a Fama-MacBeth backtest through a regime change, a specification zoo with deflated Sharpe ratios, PC discovery step by step, and the Markov equivalence class enumerated with CLP(B). [README](causal-factor-lab/README.md). |
| [`risk-workbench/`](risk-workbench/) | A live risk app over one book of counterparties: scenario analysis with a reverse stress test, and wrong-way risk with a causal graph, 3D exposure, torch and causal ML, and model-free bounds. [Walkthrough](../docs/featured/risk-workbench.md). |
