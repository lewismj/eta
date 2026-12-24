# Plan: numerics update (std.math, std.random, std.stats, std.aad)

Status: proposed 2026-12-24. Goal: the special functions, random numbers, distributions and solvers quant work needs, with derivatives for all of them from `std.aad`.
Evidence: source review of 0.4.7. The core already links Eigen (`runtime/stats_math.h`) and Boost 1.88, so Boost.Math, which is header-only, adds no dependency. `std.random` today is pure Eta: Park–Miller "minimal standard" (period 2^31 - 2) with Box–Muller normals, used only by its own tests.

## Rules

- No `std.numerics`. The rule for where a name goes:
  - `std.math` takes numbers or functions and gives numbers: elementary and special functions, root finding, integration, 1-D minimisation.
  - `std.random` makes random and quasi-random numbers: generators, streams, uniform, normal and integer draws, Sobol sequences.
  - `std.stats` is about data and probability: samples, regression, tests, distributions. `stats:sample` draws from a distribution using a `std.random` generator.
  - `std.aad` keeps only the differentiation drivers and helpers; the new derivatives live in the tape, so callers never import anything extra to differentiate.
- Existing exports keep their names and signatures; anything re-implemented on Boost must give the same results to within 1e-12 relative, or the release notes say why not.
- One deliberate break: `random:new` gets a new default generator, so a seed gives a different stream than in 0.4.7. `(random:new seed 'minstd)` replays the old streams exactly, and the release notes say so.
- Each step starts with tests (reference values, and a finite-difference `check-grad` for every new tape op) and is its own commit.

## 1. Special functions in std.math, with tape ops

- Add `erf`, `erfc`, `erf-inv`, `norm-cdf`, `norm-pdf`, `norm-inv`, `log1p`, `expm1`, `tanh`, `sinh`, `cosh`, `lgamma`, `gamma-fn`, `digamma`, `beta-fn`, and the regularised incomplete gamma and beta functions.
- `gamma-fn` and `beta-fn` rather than `gamma` and `beta`, so the distribution names stay free and common user names are not taken.
- New `TapeOp`s in `types/tape.h`: `Erf`, `Erfc`, `NormCdf`, `Log1p`, `Expm1`, `Tanh`, `Lgamma`, each with its backward rule. These functions are tape-aware the same way `exp` and `atan` already are.
- Test: `grad` of a Black–Scholes price gives delta and vega that match the closed forms.

## 2. A proper std.random

- **Native generators** in the core (C++ primitives), held as opaque generator objects:
  - `'philox`, the default: Philox4x32-10, counter-based. A generator is a key (from the seed) plus a counter, so it can skip ahead to any position in O(1) and give any number of independent streams.
  - `'xoshiro`: xoshiro256**, the fastest sequential choice, with `jump` for 2^128 non-overlapping sub-streams. Use Boost.Random's if 1.88 provides it, otherwise our own (about 40 lines).
  - `'minstd`: the 0.4.7 generator, kept so old seeds replay.
- **Streams for actors and pools**: `(random:new seed 'stream k)` gives stream `k` of `seed`; `(random:split g n)` gives `n` independent generators; `(random:skip! g n)` moves ahead `n` draws. A Monte Carlo job that seeds from `(seed, job-id)` gives the same result whichever worker or node runs it.
- **Draws**: `random:uniform!` (53-bit doubles on (0, 1)), `random:integer!` (unbiased, Lemire's method), `random:normal!` by inverse CDF (`norm-inv` from step 1, so it pairs correctly with Sobol points and antithetics), with `'ziggurat` as a faster option. `random:sign!` stays.
- **Bulk fills**: `random:uniform-vector!`, `random:normal-vector!` and `random:integer-vector!` fill a flonum vector in one native call; optional `'antithetic #t` fills the second half with the negated first half.
- **Quasi-random**: `(random:sobol dims)` with the Joe–Kuo direction numbers (new-joe-kuo-6, up to 21 201 dimensions), skipping the first point by default, with optional random digital shift or Owen scrambling for error estimates; `random:sobol-next!` and `random:sobol-vector!`.
- **Path construction**: `(random:brownian-bridge times normals)` turns independent normals into Brownian increments ordered so Sobol's best dimensions drive the largest scales.
- **State**: `random:state` and `random:from-state` work for every kind and give a plain list, so a state can be saved, sent to another actor or written to a file.
- **Secure bytes**: `random:secure-bytes n` from the operating system (`BCryptGenRandom`, `getrandom`), for ids and keys; the module header says which functions are for simulation and which for secrets.
- Tests: Random123 known-answer vectors for Philox; reference outputs for xoshiro256**; the first Sobol points against the Joe–Kuo reference; identical streams on Windows and Linux; streams from `'stream k` and `split` do not overlap; Kolmogorov–Smirnov on a million normals; saved and restored states continue the same stream. Run PractRand (or TestU01 BigCrush) by hand once and record the result here.
- Performance, recorded: normals per second from `random:normal!` in a loop and from `random:normal-vector!`; the bulk fill should be at least 20 times faster.

## 3. Fact tables as data in std.stats

Fact tables already work as input in part: the multivariate functions take a table plus column indices, and `runtime/stats_extract.h` copies a column into an Eigen vector. This step makes that uniform, so steps 4 and 6 are built on it.

- **Columns by name.** Every function that takes data accepts `(ft 'price)` or `(ft '(price volume))`, by symbol, string or index. Names are resolved once, in `stats_extract.h`; an unknown name raises an error listing the table's columns. Index forms keep working.
- **Named results.** Regression results key coefficients, standard errors, t-statistics and p-values by column name, e.g. `(stats:ols-multi ft 'ret '(mkt smb hml))`; covariance and correlation matrices carry their row and column labels.
- **Grouped statistics.** `(stats:aggregate ft 'desk '((mean pnl) (stddev pnl) (count)))` returns a fact table with one row per group, built on `fact-table-group-by`. Several key columns are allowed.
- **Missing values.** One option on every function: `'missing` is `'error` (the default), `'skip`, or `'pairwise` for covariances and correlations. Missing means `#f`, NaN or a non-number, and the reference page says so.
- **Results as columns.** Fact tables have a fixed number of columns, so functions that give one value per row (rolling statistics, ranks) return vectors, and `stats:with-columns` builds a new table with them added.
- **Not in scope:** a formula language, joins, pivots and reshaping (they belong to `std.fact_table`, or DuckDB for large data), and changes to how fact tables store values.
- **Measure the copy.** Columns hold boxed values, so each call copies and unboxes. Record the time for the mean of a 10-million-row column against the same data in a flonum vector; if the copy dominates, propose cached unboxed numeric columns as a separate core change.
- Tests: every data-taking export called with a list, a vector, a table and index, and a table and name, giving equal results; each `'missing` mode; `stats:aggregate` against hand-computed group results.

## 4. Distributions in std.stats

- Fitting from data: `(stats:fit 'normal ft 'ret)` (maximum likelihood, or method of moments where that is the standard), taking any data form from step 3.
- One generic API: `(stats:dist 'normal mu sigma)`, then `stats:pdf`, `stats:cdf`, `stats:quantile`, `stats:dist-mean`, `stats:dist-variance`, and `stats:sample` / `stats:sample-vector!` with a `std.random` generator.
- Families: normal, lognormal, Student-t, chi-squared, F, gamma, beta, exponential, Poisson, binomial, non-central t and chi-squared, skew-normal; multivariate normal through a Cholesky factor from `std.linalg`.
- Sampling uses inverse CDF where it is cheap and accurate, and Boost.Random's or standard rejection methods (gamma, Poisson, binomial) otherwise.
- `stats:t-cdf`, `stats:t-quantile` and `stats:normal-quantile` stay, re-implemented on Boost.
- `stats:cdf` of normal and lognormal is tape-aware (it goes through `NormCdf`), so prices built on it differentiate.

## 5. Solvers in std.math

- `find-root` (Brent, TOMS748; Newton when a derivative is given), `integrate` (Gauss–Kronrod, tanh-sinh for end-point singularities), `minimize-1d` (Brent). Each takes an Eta closure and an options alist (tolerance, maximum iterations) and raises a clear error when it does not converge.
- Implicit-function adjoint for `find-root`: on a tape, the root's derivative is `-(∂f/∂θ)/(∂f/∂x)` at the solution, so the iterations are not taped. Same for `minimize-1d` at an interior minimum.
- Test: implied volatility from `find-root`, and its derivative with respect to the price, against the closed form 1/vega.

## 6. Data statistics in std.stats

- Skewness, kurtosis, Jarque–Bera, Kolmogorov–Smirnov (one and two sample), chi-squared goodness of fit.
- Rolling and exponentially weighted mean, variance, covariance and correlation for time series, returning vectors (step 3), e.g. `(stats:rolling-stddev ft 'ret 20)`.

## 7. Docs and examples

- Update `docs/stdlib` for `std.math`, `std.random`, `std.stats` and `std.aad`, with a short "which module" note giving the rule above.
- Cookbook examples: factor regression and per-desk statistics on a fact table loaded from CSV; Black–Scholes price, AAD greeks and an implied-volatility solve; a Monte Carlo pricer run on an actor pool with per-job streams, comparing pseudo-random and Sobol with a Brownian bridge.
- Release notes: the new exports, the new default generator and `'minstd`, and the Boost-backed versions of the existing `stats:t-*` functions.

## Open questions

- Should the AD-aware special functions also be builtins, like `exp`, so code that does not import `std.math` can still differentiate through them? (yes)
- Should the bulk fills also write straight into `std.torch` tensors, so GPU Monte Carlo can use the same streams? (if correct do so - though see torch_extensions_plan.md, since torch will be udpated.)
