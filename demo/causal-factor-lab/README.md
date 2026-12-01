# Causal factor lab

Causal factor investing, hands on, in Eta. A factor premium is a causal
claim: tilting towards value earns a return *because* value causes it. A
regression measures an association, and which one depends on what it
controls for. Marcos López de Prado (*Causal Factor Investing*, Cambridge
Elements, 2023) argues that factor research mostly skips the causal graph,
so confounders and colliders go unchecked and premia can be biased or even
of the wrong sign, and that searching many specifications makes any
backtest look good. The lab turns each of those points into something to
click.

| Tab | What it shows |
|---|---|
| **Causal graph** | Draw the mechanism (drag to add a cause, click an arrow to edit it), click variables to put them in the regression. Every path between factor and return lights up open or blocked, with a logic proof; the verdict compares your coefficient with the true effect; identification (back-door, front-door, ID); twenty years of Fama-MacBeth backtest through a regime change that breaks confounded premia and leaves causal ones alone. |
| **Specification zoo** | Every control set at once: a specification curve where only back-door-valid regressions sit on the truth, and a factor zoo of K null strategies showing what the deflated Sharpe ratio (Bailey and López de Prado) does to the best of them. |
| **Discovery** | The PC algorithm learning the graph from simulated data, one independence test at a time: edges vanish, colliders orient, Meek's rules follow. Against an oracle or finite data. |
| **Logic** | The graphs the data cannot tell apart (the Markov equivalence class, enumerated with CLP(B)), economic theory as constraints that shrink it, the premium each graph implies (IDA), and logic queries over the class. |
| **Under the hood** | Browse the code behind every panel, down to `std.causal`, `std.logic` and `std.clpb`: modules, definitions, highlighted source and a clickable call graph; and the actors doing the work. |

The graph is the data-generating model throughout: edit it in the first
tab and every other tab follows. Every panel has an ⓘ with the method,
its maths, and the Eta code behind it, including the library functions it
calls.

The heavy computation runs on a pool of worker **actors** in parallel:
twenty years of simulated months, every specification's statistics, the
zoo's null factors, PC's data sample and the source index. Each panel that
waits on them shows a progress bar; *Under the hood* shows the actors and
the jobs each has done. `ETA_LAB_ACTORS` sets their number (default 6).

## Run

```console
eta run                      # in this folder; opens in the browser
eta test                     # all suites
```

`ETA_UI=window` opens a standalone window instead of the browser. From the
repository root, `etai --path stdlib demo/causal-factor-lab/src/causal_factor_lab.eta`
does the same.

## A ten-minute walkthrough

1. **The full picture.** The true value premium is +0.06 (a 1 sd cheaper
   stock earns 0.06% a month more, all of it through distress risk). With no
   controls the regression says +0.18: two red back-door paths, through
   illiquidity and profitability, are open.
2. **Partial fixes are dangerous.** Click *Illiquidity*: the estimate drops
   to -0.02, the wrong sign, because profitability still confounds in the
   other direction. Click *Profitability* too: +0.06, the verdict turns
   green, only the causal path is lit.
3. **Collider.** Click *Media attention*: -0.56. The path Value → Media ←
   Return opens; the proof panel says why (conditioning on a common effect).
   Click it again to remove it.
4. **Over-control.** Click *Distress risk*: the premium is controlled away.
5. **Out of sample.** Watch the backtest: at year 10 the mechanism that
   makes stocks cheap reverses. The naive premium bends down to -0.06; the
   valid one keeps its slope. *Regime change* shows the Sharpe ratios before
   and after.
6. **Edit the world.** Drag *Rate shock* onto *Value*: rates now confound
   too, the adjustment set changes, the backtest re-simulates. Try to draw
   *Return* → *Illiquidity*: refused, it would make a cycle.
7. **Hidden confounder.** Story *Hidden confounder*: illiquidity is
   unobserved, no regression works, and Identification finds the
   front-door formula through distress (the ID algorithm agrees).
8. **Specification zoo.** Of 32 regressions, few are valid; many biased ones
   are "significant", some with the wrong sign. Backtest 1000 null factors:
   the best has a Sharpe ratio to be proud of, and a deflated Sharpe ratio
   that says it is luck.
9. **Discovery.** Run PC with the oracle: the graph assembles itself,
   exactly. Switch to data with 300 observations: weak edges go missing,
   and orientations downstream go wrong.
10. **Logic.** Pick *Over-control* in the first tab, then open Logic: two
    graphs fit the data, one with a premium of +0.06, one with none. Toggle
    *Cheapness signals distress*: one graph, one premium. Theory, stated as
    a constraint, is what identified the factor.
11. **Under the hood.** Open `std/causal.eta`, pick `dag:satisfies-backdoor?`
    (the function that decided the verdict in step 2), and follow its
    calls; the Actors table shows the work the pool has done meanwhile.

## Layout

```
src/causal_factor_lab.eta   the window, the tab bar, the timer
src/app/                    shared state and actions, the actor pool,
                            help and code excerpts
src/model/                  graph and edits, linear SCM, paths (std.logic),
                            identification (std.causal), Fama-MacBeth panel,
                            specification zoo and deflated Sharpe, PC,
                            equivalence class (std.clpb) and IDA, the jobs
                            run on worker actors, the source index
src/tabs/                   one module per tab
docs/                       one help page per panel (the ⓘ drawers)
tests/                      eta test suites
```

The model is deliberately linear-Gaussian: every population quantity (the
true effect, any regression's coefficient) is exact, from
$\Sigma = (I-B)^{-1} S^2 (I-B)^{-\top}$, so the lab can show bias without
sampling noise, and add the noise back where it matters (the backtest,
the zoo, PC on data).

## References

- M. López de Prado, *Causal Factor Investing: Can Factor Investing Become
  Scientific?*, Cambridge Elements in Quantitative Finance, 2023.
- D. Bailey and M. López de Prado, "The Deflated Sharpe Ratio", *Journal of
  Portfolio Management*, 2014.
- J. Pearl, *Causality*, 2nd ed., 2009 (back-door and front-door criteria,
  d-separation).
- I. Shpitser and J. Pearl, "Identification of Joint Interventional
  Distributions in Recursive Semi-Markovian Causal Models", AAAI 2006 (ID).
- P. Spirtes, C. Glymour and R. Scheines, *Causation, Prediction, and
  Search*, 2000 (PC); C. Meek, "Causal Inference and Causal Explanation
  with Background Knowledge", UAI 1995.
- M. Maathuis, M. Kalisch and P. Bühlmann, "Estimating High-Dimensional
  Intervention Effects from Observational Data", *Annals of Statistics*,
  2009 (IDA).
- E. Fama and J. MacBeth, "Risk, Return, and Equilibrium: Empirical Tests",
  *Journal of Political Economy*, 1973.
