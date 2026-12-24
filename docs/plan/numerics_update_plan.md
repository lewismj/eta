# Plan: numerics update (std.math, std.stats, std.aad)

Status: proposed 2026-12-24. Goal: the special functions, distributions and solvers quant work needs, with derivatives for all of them from `std.aad`.
Evidence: source review of 0.4.7. The core already links Eigen (`runtime/stats_math.h`) and Boost 1.88, so Boost.Math, which is header-only, adds no dependency.

## Rules
- Two modules, not three: there is no `std.numerics`. The rule for where a name goes:
  - `std.math` takes numbers or functions and gives numbers: elementary and special functions, root finding, integration, 1-D minimisation.
  - `std.stats` is about data and probability: samples, regression, tests, distributions.
  - `std.aad` keeps only the differentiation drivers and helpers; the new derivatives live in the tape, so callers never import anything extra to differentiate.
- Existing exports keep their names and signatures; anything re-implemented on Boost must give the same results to within 1e-12 relative, or the release notes say why not.
- Each step starts with tests (Boost reference values, and a finite-difference `check-grad` for every new tape op) and is its own commit.

## 1. Special functions in std.math, with tape ops
- Add `erf`, `erfc`, `erf-inv`, `norm-cdf`, `norm-pdf`, `norm-inv`, `log1p`, `expm1`, `tanh`, `sinh`, `cosh`, `lgamma`, `gamma-fn`, `digamma`, `beta-fn`, and the regularised incomplete gamma and beta functions.
- `gamma-fn` and `beta-fn` rather than `gamma` and `beta`, so the distribution names stay free and common user names are not taken.
- New `TapeOp`s in `types/tape.h`: `Erf`, `Erfc`, `NormCdf`, `Log1p`, `Expm1`, `Tanh`, `Lgamma`, each with its backward rule. These functions are tape-aware the same way `exp` and `atan` already are.
- Test: `grad` of a Black–Scholes price gives delta and vega that match the closed forms.

## 2. Distributions in std.stats
- One generic API: `(stats:dist 'normal mu sigma)`, then `stats:pdf`, `stats:cdf`, `stats:quantile`, `stats:dist-mean`, `stats:dist-variance`, and `stats:sample` with a `std.random` generator.
- Families: normal, lognormal, Student-t, chi-squared, F, gamma, beta, exponential, Poisson, binomial, non-central t and chi-squared, skew-normal.
- `stats:t-cdf`, `stats:t-quantile` and `stats:normal-quantile` stay, re-implemented on Boost.
- `stats:cdf` of normal and lognormal is tape-aware (it goes through `NormCdf`), so prices built on it differentiate.

## 3. Solvers in std.math
- `find-root` (Brent, TOMS748; Newton when a derivative is given), `integrate` (Gauss–Kronrod, tanh-sinh for end-point singularities), `minimize-1d` (Brent). Each takes an Eta closure and an options alist (tolerance, maximum iterations) and raises a clear error when it does not converge.
- Implicit-function adjoint for `find-root`: on a tape, the root's derivative is `-(∂f/∂θ)/(∂f/∂x)` at the solution, so the iterations are not taped. Same for `minimize-1d` at an interior minimum.
- Test: implied volatility from `find-root`, and its derivative with respect to the price, against the closed form 1/vega.

## 4. Data statistics in std.stats
- Skewness, kurtosis, Jarque–Bera, Kolmogorov–Smirnov (one and two sample), chi-squared goodness of fit.
- Rolling and exponentially weighted mean, variance, covariance and correlation for time series, returning vectors.

## 5. Docs and example
- Update `docs/stdlib` for `std.math`, `std.stats` and `std.aad`, with a short "which module" note giving the rule above.
- Cookbook example: Black–Scholes price, AAD greeks, and an implied-volatility solve.
- Release notes: the new exports, and the Boost-backed versions of the existing `stats:t-*` functions.

## Open questions
- Should `std.random` get a better generator in the same release? `stats:sample` depends on it, and the current Park–Miller generator is weak for Monte Carlo.
- Should the AD-aware special functions also be builtins, like `exp`, so code that does not import `std.math` can still differentiate through them?
