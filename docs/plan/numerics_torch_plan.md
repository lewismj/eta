# Plan: numerics and std.torch

Status: merged 2026-12-24 from the numerics update plan (proposed 2026-12-24) and the std.torch extensions plan (proposed 2026-12-23), because each needs parts of the other. Steps 1 to 10 and 12 to 15 done, 13 to 15 built and tested 2026-12-25 on Windows and Linux, torch.test.eta passing on the GPU; released in 0.5.0. Step 11 and the actor step remain, after 0.5.0. Target: 0.5.0, with the actor work, CUDA included (step 13): users with an NVIDIA GPU expect std.torch to use it.

Goals:

- **Numerics:** the special functions, random numbers, distributions and solvers quant work needs, with derivatives for all of them from `std.aad`.
- **Torch:** enough of `std.torch` to train a real network outside the dense-net mould: sparse inputs, free parameters, integer and boolean tensors, schedules and checkpoints.

## Why and current state

### Numerics (checked on 0.4.7)

The core already links Eigen (`runtime/stats_math.h`) and Boost 1.88, so Boost.Math, which is header-only, adds no dependency. `std.random` today is pure Eta: Park–Miller "minimal standard" (period 2^31 - 2) with Box–Muller normals, used only by its own tests.

### Torch (checked 2026-12-23)

`std.torch` (the `eta-torch` sidecar, `stdlib/native/torch`) covers dense nets built from `nn/linear` and `nn/sequential`, MSE / L1 / cross-entropy and SGD / Adam over a module. That is enough for the cookbook and the risk workbench, but not for training a real network outside that mould.

The driving case is tiki's NNUE trainer (`tiki/training`, PyTorch). The plan for tiki is an Eta app that first runs the existing tools and later trains in Eta. The second stage needs everything below. Each addition is general (any sparse-input net, any training loop with schedules and checkpoints), so it is specified here for std.torch and not for tiki. The tiki port itself is not part of this plan.

What the tiki trainer uses, for reference (`tiki/training/tiki_nnue`): `EmbeddingBag` / `F.embedding_bag` over 22528 sparse inputs (at most 32 active), free parameters of any shape (`[32, 32, 32]` per-bucket layers), `clamp`, `gather`, `bmm`, indexing by a tensor of bucket numbers, `cat`, `sigmoid`, `pow`, `mean`, integer tensors with `>>`, `&`, `^`, `%`, `where`, `cumsum`, `any`, boolean mask selection, in-place clamping and copying under `no_grad`, Adam, a learning-rate schedule, checkpoints with optimiser state, and fixed-size binary records read straight into tensors. All in float32, on CUDA.

- About 80 primitives in `torch_primitives.h` (981 lines).
- Every tensor is float64: the constructors and `list_to_tensor` hard-code `kFloat64`, and `tensor_to_list` converts back through double. There is no integer or boolean tensor.
- Only 7 primitives catch `c10::Error`. A shape mismatch in `t+`, `matmul`, `cat` and the rest escapes the primitive as a C++ exception.
- Binary operators take two tensors; a number is not accepted in place of one.
- `optim/adam` and `optim/sgd` take a module and use its `parameters()`, so a tensor made trainable with `requires-grad!` cannot be optimised.
- `torch/save` / `torch/load` handle one tensor. No optimiser state.
- Tensors are Eta heap objects freed when the GC finalises them. The binding does not tell the heap how much memory a tensor holds, so a training loop making thousands of temporaries per step can fill GPU memory long before the Eta heap is under pressure.
- Releases build libtorch with `-TorchBackend cpu` (the default in `scripts/build-release.ps1` and `.sh`). CUDA builds exist (`cu126`, `cu128`, `cu130`, about 2 GB) but only from source.

## Rules

- No `std.numerics`. The rule for where a name goes:
  - `std.math` takes numbers or functions and gives numbers: elementary and special functions, root finding, integration, 1-D minimisation.
  - `std.random` makes random and quasi-random numbers: generators, streams, uniform, normal and integer draws, Sobol sequences.
  - `std.stats` is about data and probability: samples, regression, tests, distributions. `stats:sample` draws from a distribution using a `std.random` generator.
  - `std.aad` keeps only the differentiation drivers and helpers; the new derivatives live in the tape, so callers never import anything extra to differentiate.
  - `std.torch` names are the exports listed below; the primitives keep the `torch/`, `nn/`, `optim/` prefixes.
- Existing exports keep their names and signatures; anything re-implemented on Boost must give the same results to within 1e-12 relative, or the release notes say why not.
- One deliberate break: `random:new` gets a new default generator, so a seed gives a different stream than in 0.4.7. `(random:new seed 'minstd)` replays the old streams exactly, and the release notes say so. Torch has one too (decided 2026-12-25, see Open questions): the default dtype becomes float32.
- Each step starts with tests and is its own commit. Numerics steps: reference values, and a finite-difference `check-grad` for every new tape op. Torch steps: tests in `stdlib/tests/torch.test.eta` and `eta/qa/test/src/torch_tests.cpp`, and rows in `docs/stdlib/torch.md` and `docs/guide/reference/torch.md`.

## Order

Steps are ordered so that each comes after what it needs:

- 1 (torch dtypes) before 3, whose bulk fills write float32 tensors.
- 2 (special functions) before 3 (inverse-CDF normals) and 6 (distributions).
- 5 (fact tables as data) before 6 and 8.
- 9 to 12 are what a training loop needs; 13 (CUDA) can run beside them on a local CUDA build, and 11 is measured on it.
- 14 proves both halves together; 15 documents them.

## 1. Torch: errors, dtypes, scalars

Done 2026-12-24, all tests pass. Beyond the plan: `default-dtype` (the getter), dtypes `float16`, `bfloat16` and `int8` as well, `fact-table->tensor` and `linspace` follow the default dtype, and `from-list` / `tensor` reject non-numbers instead of skipping them. Integers outside the fixnum range in `to-list` / `item` are an error (Eta has no bignums).

- One wrapper for every primitive that turns `c10::Error` (and `std::exception`) into a `RuntimeError` naming the primitive. Registration goes through it, so no primitive can be added without it.
- Dtypes as symbols: `float32`, `float64`, `int64`, `int32`, `int16`, `uint8`, `bool`. `(dtype t)`, `(to-dtype t dtype)`, and an optional dtype argument on `tensor`, `zeros`, `ones`, `randn`, `arange`, `from-list`.
- `(set-default-dtype! dtype)` for floating constructors and new modules (`torch::set_default_dtype`). The default stays float64, so existing code and the workbench do not change. Training code sets float32 once.
- `to-list` and `item` return fixnums for integer tensors and booleans for bool tensors.
- Every binary operator accepts a number for either argument (broadcast scalar).

## 2. Special functions in std.math, with tape ops

Done 2026-12-24, all tests pass. The seven tape-aware functions are builtins; the others are `%math-*` builtins that `std.math` exports under their names, with no derivative rule (a value on a tape is an error). `norm-pdf`, `sinh` and `cosh` are written in Eta over the builtins, so they differentiate. Boost.Math is used only in `special_functions.cpp`, so the SDK headers (which include the tape) do not need it; CI and release builds install `boost-math`. Derivative rules for `norm-inv`, `erf-inv`, `gamma-fn` and `digamma` were added 2026-12-25 (four tape ops; the builtins keep their `%math-*` names and report the public one in errors). Not done: `cookbook/numerics/european.eta` still uses its own Abramowitz–Stegun `norm-cdf`, to change with the cookbook work in step 15.

- Add `erf`, `erfc`, `erf-inv`, `norm-cdf`, `norm-pdf`, `norm-inv`, `log1p`, `expm1`, `tanh`, `sinh`, `cosh`, `lgamma`, `gamma-fn`, `digamma`, `beta-fn`, and the regularised incomplete gamma and beta functions.
- `gamma-fn` and `beta-fn` rather than `gamma` and `beta`, so the distribution names stay free and common user names are not taken.
- New `TapeOp`s in `types/tape.h`: `Erf`, `Erfc`, `NormCdf`, `Log1p`, `Expm1`, `Tanh`, `Lgamma`, each with its backward rule. These functions are tape-aware the same way `exp` and `atan` already are.
- The AD-aware special functions are also builtins, like `exp`, so code that does not import `std.math` can still differentiate through them (decided 2026-12-24).
- Test: `grad` of a Black–Scholes price gives delta and vega that match the closed forms.

## 3. A proper std.random

Done 2026-12-24, all tests pass. Still to do: PractRand by hand, and the stream check on Linux (with the Linux run). As planned, with these choices:

- A generator is a bytevector: a header (magic and kind), then the state. It is plain data, so the torch sidecar (its own copy of eta_core) fills tensors from it; `random_engines.h/.cpp` hold the generators, `core_primitives_random.cpp` the 17 `%random-*` builtins, which `std.random` exports under their names.
- xoshiro256** is our own 30 lines, because its state lives in the generator's bytes; `random_tests.cpp` checks it draw for draw against Boost's `xoshiro256mm`, jumps included. Philox is ours, checked against the Random123 vectors.
- Uniforms are odd multiples of 2^-53 (52 random bits, centred): 53 bits cannot avoid both 0 and 1 without rejection.
- Sobol uses Boost's Joe–Kuo table, which stops at 3667 dimensions (the full new-joe-kuo-6.21201 would be a 1.7 MB header). Direction numbers come from Boost's public engine; points are `x / 2^32`, scrambled ones `(x + 1/2) / 2^32`. Owen scrambling is Burley's hash-based one.
- Boolean options are bare symbols (`'antithetic`, `'ziggurat`, `'include-zero`); valued ones are pairs (`'stream k`, `'shift seed`, `'owen seed`).
- `minstd` replays 0.4.7 in every draw (Box-Muller normals, `floor(u n)` integers), cannot split and refuses `'ziggurat`. `random:from-state` still takes a 0.4.7 integer state.
- A tensor fill draws on the CPU and copies to the tensor's device. Drawing on the GPU itself (Philox is made for it) belongs with step 13.
- Rates (`eta/qa/bench/eta/random-normals.eta` compiled with `etac -O`, 2 million draws, release build, 2026-12-24, with AS241):
  - One call in a loop (philox), ns a draw: the loop alone 123; with `random:uniform!` 326.5; `random:normal!` 348.5; `random:normal!` with an option (`'inverse` or `'ziggurat`) 418.5. So a call into a random primitive costs about 200 ns, more than the loop around it; a normal adds about 20 ns to a uniform; an option adds about 70 ns (its symbol is matched by name, through the intern table's concurrent map). Both go to `slot_table_plan.md`, which makes heap and symbol lookups array indexes; not patched here.
  - In bulk (`random:normal-vector!`), normals a second: philox inverse 31.3 M, philox ziggurat 50.0 M, xoshiro inverse 54.1 M, xoshiro ziggurat 95.2 M. All above the 25 M target.
  - Before AS241 (Boost's `erfc_inv`, about 40 ns a normal) the inverse fills gave philox 19.6 M and xoshiro 30.3 M. Philox's block function is now the larger part of its inverse fill.
  - Without `-O` (`etai` on the source) the loop alone is 155 ns and a call about the same. `-O` cannot change the bulk rates (the fill is native); that run's lower bulk rates came from tests running at the same time.
  - Python 3.13 on the same machine, for comparison: `random.gauss` loop 3.5 M/s, `NormalDist.inv_cdf` loop 7.2 M/s (C), bare float loop 29 M iterations/s; NumPy `standard_normal` 115 M/s, SciPy `ndtri` of uniforms 39 M/s.
- Still to do by hand: PractRand on Philox and xoshiro.

- **Native generators** in the core (C++ primitives), held as opaque generator objects:
  - `'philox`, the default: Philox4x32-10, counter-based. A generator is a key (from the seed) plus a counter, so it can skip ahead to any position in O(1) and give any number of independent streams.
  - `'xoshiro`: xoshiro256**, the fastest sequential choice, with `jump` for 2^128 non-overlapping sub-streams. Use Boost.Random's if 1.88 provides it, otherwise our own (about 40 lines).
  - `'minstd`: the 0.4.7 generator, kept so old seeds replay.
- **Streams for actors and pools**: `(random:new seed 'stream k)` gives stream `k` of `seed`; `(random:split g n)` gives `n` independent generators; `(random:skip! g n)` moves ahead `n` draws. A Monte Carlo job that seeds from `(seed, job-id)` gives the same result whichever worker or node runs it.
- **Draws**: `random:uniform!` (53-bit doubles on (0, 1)), `random:integer!` (unbiased, Lemire's method), `random:normal!` by inverse CDF (`norm-inv` from step 2, so it pairs correctly with Sobol points and antithetics), with `'ziggurat` as a faster option. `random:sign!` stays.
- **Bulk fills**: `random:uniform-vector!`, `random:normal-vector!` and `random:integer-vector!` fill a flonum vector in one native call; optional `'antithetic #t` fills the second half with the negated first half. The same fills write into a `std.torch` tensor of a floating dtype (step 1), so a GPU Monte Carlo can use the same streams (decided 2026-12-24).
- **Quasi-random**: `(random:sobol dims)` with the Joe–Kuo direction numbers (new-joe-kuo-6; as built, Boost's table, up to 3667 dimensions), skipping the first point by default, with optional random digital shift or Owen scrambling for error estimates; `random:sobol-next!` and `random:sobol-vector!`.
- **Path construction**: `(random:brownian-bridge times normals)` turns independent normals into Brownian increments ordered so Sobol's best dimensions drive the largest scales.
- **State**: `random:state` and `random:from-state` work for every kind and give a plain list, so a state can be saved, sent to another actor or written to a file.
- **Secure bytes**: `random:secure-bytes n` from the operating system (`BCryptGenRandom`, `getrandom`), for ids and keys; the module header says which functions are for simulation and which for secrets.
- Tests: Random123 known-answer vectors for Philox; reference outputs for xoshiro256**; the first Sobol points against the Joe–Kuo reference; identical streams on Windows and Linux; streams from `'stream k` and `split` do not overlap; Kolmogorov–Smirnov on a million normals; saved and restored states continue the same stream; a tensor fill equals the vector fill from the same state. Run PractRand (or TestU01 BigCrush) by hand once and record the result here.
- Performance, recorded: normals per second from `random:normal!` in a loop and from `random:normal-vector!`; the bulk fill should give at least 25 M normals a second for every generator and method (replaced 2026-12-24 a target of 20 times the loop, which measured the VM's loop as much as the fill).

## 4. Torch: tensor operations

Done 2026-12-24, all tests pass. As planned, with these choices:

- `clamp`, `square`, `remainder` and `flatten` are already std.math, core and std.collections names, so std.torch exports `tclamp`, `tsquare`, `tremainder` and `tflatten`, like `tabs` (the primitives are `torch/clamp` and so on). `tpow`, `tany` and `tall` as planned.
- Element-wise, comparison, logical and bitwise operators all take a number for either argument, as `t+` does; `where` takes numbers for both values; `tclamp` takes a number, a tensor or `#f` for each bound.
- `flatten` takes optional start and end dimensions; `tany` and `tall` an optional dimension; `randperm` an optional dtype (int64 by default) and uses the generator `manual-seed` seeds.
- `index` takes one index or bool tensor on dimension 0; multi-dimensional indexing is not in this step.
- `def_unary` now registers the unary operators (the old ones included), and `cat` and `stack` share one list reader that rejects anything but a list of tensors.

Element-wise and comparison:

- `clamp` (min and max, either may be `#f`), `tpow`, `square`, `remainder`, `floor-divide`.
- `t=`, `t<`, `t<=`, `t>`, `t>=` returning bool tensors.
- `logical-and`, `logical-or`, `logical-not`.
- `bit-and`, `bit-or`, `bit-xor`, `shift-left`, `shift-right` on integer tensors.
- `where` (condition, a, b).

Indexing and shape:

- `index-select` (dim, index tensor), `gather` (dim, index tensor), `index` (a tensor of indices on dim 0, i.e. `t[i]` with `i` a tensor), `masked-select` (bool mask).
- `narrow` (dim, start, length), `contiguous`, `flatten`, `expand`, `stack`, `bmm`.
- `cumsum`, `tany` and `tall` (whole tensor or per dim), `randperm`.

## 5. Fact tables as data in std.stats

Done 2026-12-25, all tests pass. Still to do: record the copy cost from `eta/qa/bench/eta/stats-column.eta`. As planned, with these choices:

- **Calls.** A table comes first, then one column per data argument; a function over several series takes a list of columns (or a list of sequences). Numeric parameters follow the data, then `'missing`. `'pairwise` is accepted only by `stats:covariance`, `stats:correlation`, `stats:cov-matrix` and `stats:cor-matrix`.
- **Missing values.** One-series functions and the t-test handle each series on its own; covariance, correlation, `stats:ols`, `stats:spearman` and `stats:ols-multi` drop the whole row (listwise); the matrices with `'pairwise` use the rows each pair has. NaN is now missing, so it is an error by default (it used to give NaN).
- **Rows.** Only live rows are read; the old `column_to_eigen` read deleted rows too.
- **Keyed results** only when every column of an argument is given by name; index and sequence calls return the same lists as before. Vectors give `((name . v) ...)`, matrices `((row . ((col . v) ...)) ...)`, `stats:ols-multi` keys `intercept` and the predictor names.
- **`stats:aggregate`** groups by itself, in one pass over the live rows, rather than through `fact-table-group-by` (whose groups are row lists to read again); groups come in first-seen order. Ops: `count sum mean variance stddev sem min max median`; result columns `op-column` and `count`; a statistic a group has too few values for is `#f`.
- **`stats:with-columns`** takes an alist `((name . list-or-vector) ...)`; each must have one value per live row, and a name already in the table is an error.
- Added `stats:count` (the number of values used, after `'skip`). `stats:ranks` still returns a vector.

Fact tables already work as input in part: the multivariate functions take a table plus column indices, and `runtime/stats_extract.h` copies a column into an Eigen vector. This step makes that uniform, so steps 6 and 8 are built on it.

- **Columns by name.** Every function that takes data accepts `(ft 'price)` or `(ft '(price volume))`, by symbol, string or index. Names are resolved once, in `stats_extract.h`; an unknown name raises an error listing the table's columns. Index forms keep working.
- **Named results.** Regression results key coefficients, standard errors, t-statistics and p-values by column name, e.g. `(stats:ols-multi ft 'ret '(mkt smb hml))`; covariance and correlation matrices carry their row and column labels.
- **Grouped statistics.** `(stats:aggregate ft 'desk '((mean pnl) (stddev pnl) (count)))` returns a fact table with one row per group, built on `fact-table-group-by`. Several key columns are allowed.
- **Missing values.** One option on every function: `'missing` is `'error` (the default), `'skip`, or `'pairwise` for covariances and correlations. Missing means `#f`, NaN or a non-number, and the reference page says so.
- **Results as columns.** Fact tables have a fixed number of columns, so functions that give one value per row (rolling statistics, ranks) return vectors, and `stats:with-columns` builds a new table with them added.
- **Not in scope:** a formula language, joins, pivots and reshaping (they belong to `std.fact_table`, or DuckDB for large data), and changes to how fact tables store values.
- **Measure the copy.** Columns hold boxed values, so each call copies and unboxes. Record the time for the mean of a 10-million-row column against the same data in a flonum vector; if the copy dominates, propose cached unboxed numeric columns as a separate core change.
- Tests: every data-taking export called with a list, a vector, a table and index, and a table and name, giving equal results; each `'missing` mode; `stats:aggregate` against hand-computed group results.

## 6. Distributions in std.stats

Done 2026-12-25 with steps 7 and 8, all tests pass. As planned, with these choices:

- **Representation.** `stats:dist` gives a record of the family and its parameters, checked once by `%stats-dist-check`. Evaluation is `runtime/distributions.cpp` (Boost.Math, kept out of headers as in `special_functions.cpp`); a discrete quantile is the smallest k with cdf(k) >= p.
- **Tape.** Normal and lognormal pdf, cdf, quantile, moments and `stats:sample` are Eta over `norm-cdf`, `exp` and `log`, so they differentiate in x and in the parameters (the plan asked only for the cdf). The native families take numbers.
- **Sampling** does not use Boost.Random: it is exact and takes its uniforms and normals from `random_engines.h`, so draws repeat across platforms like the rest of std.random. Marsaglia–Tsang for gamma (and so chi-squared, t, F, beta), PTRS for Poisson with mean >= 10 (inversion below), inversion from the mode for binomial (O(sqrt(npq)) a draw), Poisson mixture for non-central chi-squared, the standard transformations elsewhere. Poisson and binomial draws and quantiles are integers.
- **Fitting:** maximum likelihood for normal (sigma divides by n), lognormal, exponential, gamma (Newton on log k - digamma(k)), Poisson; method of moments for beta. Others are an error.
- **Multivariate normal** is Eta: mean vector and the Cholesky factor from `%linalg-cholesky`; pdf, mean, covariance and sampling, no cdf.
- `stats:t-cdf`, `stats:t-quantile` and the p-values of the t-test, OLS and CI now use Boost (`stats_math.h` lost its own incomplete beta and Acklam quantile); `stats:normal-quantile` is AS241 and gives infinities at 0 and 1.

- Fitting from data: `(stats:fit 'normal ft 'ret)` (maximum likelihood, or method of moments where that is the standard), taking any data form from step 5.
- One generic API: `(stats:dist 'normal mu sigma)`, then `stats:pdf`, `stats:cdf`, `stats:quantile`, `stats:dist-mean`, `stats:dist-variance`, and `stats:sample` / `stats:sample-vector!` with a `std.random` generator.
- Families: normal, lognormal, Student-t, chi-squared, F, gamma, beta, exponential, Poisson, binomial, non-central t and chi-squared, skew-normal; multivariate normal through a Cholesky factor from `std.linalg`.
- Sampling uses inverse CDF where it is cheap and accurate, and Boost.Random's or standard rejection methods (gamma, Poisson, binomial) otherwise.
- `stats:t-cdf`, `stats:t-quantile` and `stats:normal-quantile` stay, re-implemented on Boost.
- `stats:cdf` of normal and lognormal is tape-aware (it goes through `NormCdf`), so prices built on it differentiate.

## 7. Solvers in std.math

Done 2026-12-25, all tests pass. Choices:

- **In Eta**, not over Boost.Math's tools: the solvers call Eta closures, and in Eta that needs no C++ callback into the VM. `find-root` is Brent's zeroin, or Newton kept inside the bracket when `derivative` is given (TOMS748 not done: Brent is enough); `minimize-1d` is Brent's localmin; `integrate` is adaptive Gauss–Kronrod 15 (split the worst interval) or tanh-sinh, with `+inf.0` / `-inf.0` bounds by substitution. Options are an alist.
- **Implicit adjoint.** Two builtins, `%tape-active` and `%tape-truncate!`: the iterations run on numbers and their tape entries are dropped. `find-root` then records f once at the root and returns x - (f - f0)/c, c = df/dx from one reverse sweep on a scratch variable (or the `derivative` option), so the value is the root and the derivative -(df/dtheta)/c. `minimize-1d` uses central differences for d2f/dx dtheta and d2f/dx2 (about 1e-7); at an end of the interval the derivative is 0. `integrate` keeps its evaluations on the tape, so the integral's derivative is the integral of the derivative.

- `find-root` (Brent, TOMS748; Newton when a derivative is given), `integrate` (Gauss–Kronrod, tanh-sinh for end-point singularities), `minimize-1d` (Brent). Each takes an Eta closure and an options alist (tolerance, maximum iterations) and raises a clear error when it does not converge.
- Implicit-function adjoint for `find-root`: on a tape, the root's derivative is `-(∂f/∂θ)/(∂f/∂x)` at the solution, so the iterations are not taped. Same for `minimize-1d` at an interior minimum.
- Test: implied volatility from `find-root`, and its derivative with respect to the price, against the closed form 1/vega.

## 8. Data statistics in std.stats

Done 2026-12-25, all tests pass. Choices:

- Skewness and kurtosis are the adjusted G1 and G2 (Excel, pandas); Jarque–Bera uses the unadjusted ones, p = exp(-JB/2). Tests return `((statistic . s) (p-value . p) ...)`.
- Kolmogorov–Smirnov: one sample against a continuous `stats:dist`, or two samples; p from Kolmogorov's limiting distribution with Stephens' correction (not exact for small n). Chi-squared goodness of fit scales the expected values to the observed total, so probabilities work.
- Rolling: a window of rows ending at the row, sample (n - 1) moments, running sums updated as rows join and leave. Exponentially weighted: the recursive form, from the first value (mean) or second (the rest). Both give a vector with `#f` until there is a value; with `'missing 'skip` a missing row is left out but keeps its place.

- Skewness, kurtosis, Jarque–Bera, Kolmogorov–Smirnov (one and two sample), chi-squared goodness of fit.
- Rolling and exponentially weighted mean, variance, covariance and correlation for time series, returning vectors (step 5), e.g. `(stats:rolling-stddev ft 'ret 20)`.

## 9. Torch: sparse inputs, free parameters, optimisers

Done 2026-12-25 with steps 10 and 12, all tests pass. Choices: Eta has no keyword arguments, so optimiser options are an association list, `'((momentum . 0.9))`, as the `std.math` solvers take theirs; `sgd` and `adam` keep their two-argument form. A tensor in the list that does not require grad is an error (libtorch skips it silently). `parameter` shares the tensor's storage, as `nn.Parameter` does. The in-place initialisers draw from libtorch's generator; `fill-normal!` / `fill-uniform!` remain the way to use std.random streams. `embedding-bag` is `nn/embedding-bag`, beside the other functional forms.

- `(embedding-bag weight indices offsets mode)`, functional, as `F::embedding_bag`: `mode` is `sum`, `mean` or `max`. A module form is not needed once free parameters exist.
- `(parameter tensor)`: a leaf tensor with `requires_grad`, for parameters of any shape. Initialisers in place: `normal!`, `uniform!`, `fill!`, `zero!`.
- `optim/adam`, `optim/adamw`, `optim/sgd` also accept a list of tensors (a module still works). Options as keyword arguments: `betas`, `eps`, `weight-decay`, `momentum`.
- `(optim-lr opt)` and `(set-optim-lr! opt lr)`. Schedules (step drops, cosine) are then plain Eta in `std.torch` or the app, not native code.

## 10. Torch: no-grad and in-place updates

Done 2026-12-25 with steps 9 and 12, all tests pass. The flag is a set of VMs with grad off (`GradModes` in `torch_primitives.h`), read by `def` on every call: one atomic load when no VM has grad off, a lock otherwise. `with-no-grad` is Eta over `torch/grad-enabled?` and `torch/set-grad-enabled!` with `dynamic-wind`, so nesting and errors restore the mode. Known limit: the set is keyed by the VM's address, so a VM destroyed inside `with-no-grad` (an actor killed mid-thunk) leaves its entry, and a later VM at the same address would start with grad off.

- In-place operations that run under `torch::NoGradGuard` inside the primitive: `clamp!`, `copy!`, `add!`, `mul!`, plus the initialisers of step 9. These cover weight clipping after each step.
- `(with-no-grad thunk)` for validation and export. libtorch's grad mode is thread-local and an actor may run on more than one scheduler thread, so the primitive guard is not enough here: the binding keeps a per-VM flag that every primitive reads, constructing the guard for that call. `with-no-grad` sets and restores the flag with `dynamic-wind`.

## 11. Torch: memory pressure

- Each tensor reports its storage size to the heap when it is boxed, and the finaliser subtracts it, so the GC runs on tensor memory as well as Eta objects. Device memory counts separately from host memory, with its own threshold.
- `(tensor-free! t)` releases a tensor's storage at once (later use is an error), for loops that want to be explicit.
- Measure first: a loop of 10,000 steps of a 3-layer net on CUDA, peak device memory before and after. The step is done when peak memory is flat.

## 12. Torch: binary data in, checkpoints out

Done 2026-12-25 with steps 9 and 10, all tests pass. Choices: `tensor-from-file` reads with one `std::ifstream::read` into the tensor's storage (one system call, as `pread`/`ReadFile` would be), pinned when CUDA is available. `'non-blocking` is a flag symbol, as `'antithetic` is. `save-tensors` / `load-tensors` use `torch::jit::pickle_save` / `pickle_load` (PyTorch's `torch.save` format for a dict), not `OutputArchive`, so one format serves checkpoints, Python's `torch.load` and imported `state_dict`s, and names may hold dots; keys come back as symbols. `named-parameters` and `load-parameters!` (Eta, shape-checked) complete the checkpoint. Still to check by hand: loading a `state_dict` saved by Python (an `OrderedDict`), and Python loading ours.

- `(tensor-from-file path byte-offset rows row-bytes)` returns a `uint8` tensor `[rows, row-bytes]`, read with one `pread`/`ReadFile` into pinned host memory when CUDA is present. `(view-dtype t dtype)` reinterprets the bytes of a contiguous tensor (as `Tensor::view(dtype)`), so a record's fields come out as `narrow` + `contiguous` + `view-dtype`. `(to-device t device #:non-blocking #t)` for the copy.
- `(tensor-from-bytevector bv dtype shape)` for data already in Eta.
- `(save-tensors alist path)` and `(load-tensors path)`: named tensors in one file (`torch::serialize::OutputArchive`). `(optim-save opt path)` and `(optim-load! opt path)` for optimiser state. Together these make a resumable checkpoint.
- Importing PyTorch checkpoints: try `torch::pickle_load` on a `state_dict` saved by Python. If that does not read the zip format reliably, document a one-off Python script that writes `save-tensors`' format. Optimiser state is not imported; a port starts from imported weights with a new optimiser.

## 13. Torch: CUDA

Written 2026-12-25 with step 14. **On Windows, 2026-12-25:** the one torch sidecar, built against the CPU libtorch, loads the cu126 libtorch the installer chose (RTX 3070 Laptop, driver 560.94) and `torch.test.eta` passes 45 of 48 on the GPU under `ETA_TORCH_DEVICE=cuda`; so the "first task" below holds on Windows. The three failures were one bug, a number bound of `clamp` / `clamp!` made as a CPU scalar tensor, which clamp (unlike the arithmetic operators) rejects beside a GPU tensor; fixed by moving the bound to the tensor's device, after which it passed. It passes on Linux (WSL, the same GPU) too. What was built, where it differs from the text below:

- **Loading.** Every stdlib sidecar imports libtorch (`eta_stats` uses its tensors too), so the choice is made before the first sidecar of any kind loads, in `eta/core/src/eta/native/libtorch_runtime.{h,cpp}`, called from `SidecarLoader::load_impl`. When `ETA_TORCH_DEVICE` is not `cpu`, an NVIDIA driver is present and the CUDA libtorch is installed, it loads the CUDA build's `c10` and `torch_cpu` by absolute path (Windows reuses a loaded DLL of the same name; Linux matches the soname, `RTLD_GLOBAL`). Before the torch sidecar only, it loads `torch_cuda` and `torch` too, so a program that uses std.stats alone does not load the 1 GB CUDA library. A process that already has libtorch is left alone: `eta_core_test`, and `eta_jupyter`, which links it to show tensors, so the Jupyter kernel stays on the CPU. Nothing else links libtorch; the tools reach it through the torch sidecar. (Until 2026-12-25 every tool linked it through `eta_link_sidecar_builtin_runtime`; Windows drops a DLL nothing calls into, Linux loads it anyway, so on Linux `etai` and `eta_test` could not use the GPU.) No search-path change is needed.
- **Where.** `~/.eta/torch/<version>-cuda`, the libraries in `lib/`: per user, so every process finds it without knowing where Eta is installed. The loader does not care which CUDA build is there; libtorch's `build-version` file says which. The version is the one the build used (`Torch_VERSION`, else `ETA_LIBTORCH_VER`), compiled in as `ETA_LIBTORCH_VERSION`.
- **The download is the installer's, not Eta's.** Decided 2026-12-25: no `eta` command and no C++ downloads anything; `libtorch_runtime.cpp` only finds and loads what is there. `install.ps1` (Windows' own `curl.exe`, `Get-FileHash`, `tar.exe`) and `install.sh` (`curl`, `sha256sum`, `unzip`) fetch the zip, check it, unpack it into a staging directory and move it into place; `-CudaOnly` / `--cuda-only` run only this step, to add, repair or update it later, and deleting `~/.eta/torch` removes it. The version and backend are constants at the top of each installer (`TorchVersion`, `TORCH_VERSION`); `build-release.ps1` and `build-release.sh` stop if they differ from the build's `ETA_LIBTORCH_VER`. The SHA-256 is a constant there too, set for a release; empty, the installer prints the digest and says it was not checked. The fallback line names the installer command.
- **The sidecar.** At its first registration it asks `torch::cuda::is_available()` and sets a process-wide default device (`DefaultDevice` in `torch_primitives.h`), kept as the default dtype is: `(default-device)` and `(set-default-device! "cpu")`. Constructors (`tensor`, `ones`, `zeros`, `randn`, `randperm`, `arange`, `linspace`, `from-list`, `fact-table->tensor`, `tensor-from-bytevector`) and `linear` use it; tensors read from files start on the CPU. The fallback line comes from `cpu_reason()`: CUDA libtorch not installed, not loaded, or CUDA did not start (the driver too old for CUDA 13.0). `ETA_TORCH_DEVICE=cuda` without CUDA makes every primitive an error, checked in `def`.
- `(cuda-synchronize)` does nothing without CUDA, so timing code runs anywhere; `(cuda-memory)` is an error without it. `manual-seed` needed no change: `at::manual_seed` already seeds every CUDA device.
- **The open questions decided for this step** are in: float32 is the default dtype, and `randn`, `randperm`, `normal!` and `uniform!` take a std.random generator as an optional argument (any position after the required ones for `randn` and `randperm`, last for the in-place two).
- **Driver.** The test machine's driver is 560.94 (an RTX 3070 Laptop GPU), which supports CUDA 12.6 at most, so the installer picks cu126 there (2.7 GB); the CUDA 12.6 toolkit installed there is not used.

Users with an NVIDIA GPU expect std.torch to use it, so CUDA is part of 0.5.0, not an optional extra.

- **Why not in the bundle.** A GitHub release file must be under 2 GiB. The 0.4.7 Windows bundle is 161 MB with the CPU libtorch (0.24 GB zipped); the CUDA libtorch 2.11.0 zips alone are 1.8 to 4.1 GB (below), e.g. 2.03 GB (cu130, Windows), 2.85 GB (cu128, Windows) and 3.75 GB (cu128, Linux), measured 2026-12-24. A bundle with CUDA cannot be one release file.
- **Decided 2026-12-24: reference libtorch, do not ship it.** Nothing of libtorch CUDA goes into the repo or a release file; the install command fetches it from download.pytorch.org.
  - The release bundle stays as it is, with the CPU sidecar and libtorch, so `std.torch` works everywhere out of the box.
  - **Decided 2026-12-25: one torch sidecar, not two.** Our sidecar code is the same for CPU and CUDA; libtorch registers its CUDA kernels when its CUDA library loads. So the sidecar is built once, against the CPU libtorch, and chooses at load time which libtorch to load: the CUDA one the installer fetched when it and a driver are present, else the bundled CPU one. On Windows the loader adds the chosen libtorch directory to the DLL search path before the sidecar loads; on Linux it opens the chosen libraries by absolute path first, so the sidecar's dependencies resolve to them. Then it loads libtorch's CUDA library explicitly (`torch_cuda`; the CPU-built sidecar has no link-time reference that would pull it in) and checks `torch::cuda::is_available()`. Building needs no CUDA toolkit and no extra release jobs, and the installer fetches only libtorch.
  - **First task of the step:** load the CPU-built sidecar against the CUDA libtorch of the same version and run `torch.test.eta` on the GPU, on Windows and Linux. This relies on the CPU and CUDA builds of one libtorch version exporting the same C++ interface, which holds for code that uses no CUDA headers but which PyTorch does not promise. If it fails, go back to two sidecars (one built against each libtorch) and record why here.
  - The installer downloads the matching CUDA libtorch from download.pytorch.org (version and SHA-256 pinned per release), after saying how large it is.
  - **Decided 2026-12-25: libtorch comes only from the installer.** A PyTorch install, `ETA_TORCH_HOME` or the Python on the PATH is never looked at: their versions and paths are outside our control, so the CUDA libtorch is always the one pinned to the release.
  - **Decided 2026-12-25: the installer offers it.** `scripts/install.ps1` and `scripts/install.sh` look for an NVIDIA driver (`nvcuda.dll`, `libcuda.so.1`); when there is one they ask whether to download the CUDA libtorch, giving its size, and on yes download it themselves. `-Cuda` / `--cuda` and `-NoCuda` / `--no-cuda` answer for unattended installs; with no driver nothing is asked. Saying no loses nothing: `-CudaOnly` / `--cuda-only` runs only this step later, and the CPU-fallback log line names it. The bundle keeps the CPU libtorch, so `std.torch` works offline straight after install.
  - **Decided 2026-12-25: CUDA by default, CPU as the fallback.** `std.torch` tries CUDA first: the CUDA libtorch the installer fetched and a driver (`nvcuda.dll`, `libcuda.so.1`). If either is missing, or CUDA does not come up, it loads the bundled CPU libtorch and logs one line saying which was missing and how to fix it (`install.cmd -CudaOnly` / `install.sh --cuda-only`, or a driver update); it is never an error. `ETA_TORCH_DEVICE=cpu` forces CPU without the log line; `ETA_TORCH_DEVICE=cuda` makes the fallback an error instead, for runs that must not quietly train on CPU. Apps need no `eta.toml` change.
  - The default device is CUDA when it is in use: new tensors and modules go there unless a device is given. `(default-device)` says which is in use, and the fallback line says why when it is the CPU.
- **Decided 2026-12-25: the build follows the driver.** (First decided as cu130 only; changed the same day, as a driver for CUDA 12.6 cannot run it.) The installer reads the newest CUDA version the driver supports from `nvidia-smi` and picks the newest libtorch build that runs on it: cu130 for CUDA 13.0 or later, cu128 for 12.8, cu126 for 12.6; older drivers get none and are told to update. `-CudaBuild` / `--cuda-build=` override the choice. A CUDA toolkit is never needed or used: the with-deps zips carry their own CUDA runtime. libtorch 2.11.0 zips, measured 2026-12-25: Windows cu126 2.69 GB, cu128 2.85 GB, cu130 2.03 GB; Linux cu126 3.19 GB, cu128 3.75 GB, cu130 1.80 GB. Before release, record the oldest GPU generation each build supports.
- **Builds:** none extra: the one sidecar is built against the CPU libtorch as today. Testing CUDA needs a CUDA libtorch and a GPU, locally on Windows and Linux; CI stays CPU-only.
- **Licence:** we publish only our sidecar, in the bundle as today; libtorch and the CUDA libraries come from download.pytorch.org under their own terms, which the install command links to.
- `(cuda-synchronize)` for timing, `(cuda-memory)` (allocated and reserved bytes) for the app's display, and `manual-seed` seeding CUDA too.
- Built and tested on Windows (MSVC) and Linux (Clang).

## 14. Proof

Written 2026-12-25 with step 13; built and passing on Windows and Linux:

- `cookbook/ml/sparse-net.eta`: full-batch training on generated data (1024 samples, 8 of 512 features active, 4 buckets), Adam over free parameters drawn from std.random, a learning-rate drop, weight clipping with `clamp!`, a checkpoint at step 30 and a second run resumed from it that must end at the same loss. It runs in the cookbook suite, so it is kept small.
- The fixture: `stdlib/tests/fixtures/make_sparse_net_fixture.py` writes `sparse-net.pt` (a dict of tensors, by `torch.save`), run once by hand; the test "a sparse net matches PyTorch's output and gradients to 1e-6" in `torch.test.eta` loads it with `load-tensors`, which also settles step 12's check that a file saved by Python loads.
- Speed: `eta/qa/bench/eta/torch-sparse-net.eta` and `torch_sparse_net.py` beside it, the same net at batch 16384 (32 of 4096 features active). Results to record here.
- `cookbook/numerics/mc-pricer.eta`: a European call from antithetic pseudo-random normals filled straight into a tensor and from Owen-scrambled Sobol points through `norm-inv` and the Brownian bridge, priced on the tensor with pathwise delta and vega by torch autograd, checked against the closed form and its greeks from std.aad's `grad`.

- A cookbook example, `cookbook/ml/sparse-net.eta`: a small sparse-input net (embedding-bag, a per-bucket layer picked by `index`, CReLU by `clamp`) trained on generated data on CPU and, when present, CUDA, with a checkpoint and resume. It uses every torch step.
- A fixture test: a fixed small net's forward value and gradients, computed by PyTorch once and stored in `stdlib/tests/fixtures/`, matched to 1e-6 in float32.
- Speed check: steps per second of the example against the same net in PyTorch, same device and batch size. The aim is within 10%; at batch sizes of 16k the per-primitive call cost should not matter, so a larger gap is a bug to find (copies, sync points, dtype conversions).
- A Monte Carlo pricer that joins the two halves: paths drawn from `std.random` streams (Sobol with a Brownian bridge, and pseudo-random) straight into a tensor, priced on the tensor, with AAD greeks from `std.aad` checked against the closed forms.

## 15. Docs and examples

Written 2026-12-25; the cookbook examples run on Windows and Linux:

- `docs/stdlib` and `docs/guide/stdlib`: every export of the five modules has a row (checked by script); the "which module" rule is in `docs/stdlib.md` and `docs/guide/stdlib/README.md`. The `fact-table-partition` row was wrong (it takes a column index and gives one table per value) and is fixed.
- `cookbook/numerics/factor-desks.eta`: a CSV written from generated returns, loaded as a fact table, `stats:aggregate` per desk and `stats:ols-multi` per desk by column name, checked against the loadings the data was made with.
- `cookbook/numerics/implied-vol.eta`: price and greeks by `grad` against the closed forms, implied vols by `find-root` off a smile, and d(iv)/d(price), d(iv)/d(spot) through the solve against 1/vega and -delta/vega.
- `cookbook/numerics/mc-pool.eta`: a European call by jobs on a local actor pool, a stream per job for pseudo-random and an Owen scrambling per job for Sobol with the Brownian bridge; both against the closed form, and the Sobol replicates must spread less.
- Release notes list the new exports, the generator change, the Boost-backed `stats:t-*` and the torch changes, and the cookbook examples.

The original list:

- Update `docs/stdlib` for `std.math`, `std.random`, `std.stats`, `std.aad` and `std.torch`, with a short "which module" note giving the rule above.
- Cookbook examples: factor regression and per-desk statistics on a fact table loaded from CSV; Black–Scholes price, AAD greeks and an implied-volatility solve; a Monte Carlo pricer run on an actor pool with per-job streams, comparing pseudo-random and Sobol with a Brownian bridge.
- Release notes: the new exports, the new default generator and `'minstd`, the Boost-backed versions of the existing `stats:t-*` functions, and the new torch dtypes, operations, optimiser options and checkpoints.

## Size

The numerics steps are mostly new functions over Boost.Math and Eigen; step 3 (generators, Sobol, streams) and step 5 (names in every data function) are the largest. The torch steps add roughly 60 to 80 primitives, most a few lines each over libtorch; steps 10, 11 and 13 need the most care.

## Out of scope

- Mixed precision and autocast, multi-GPU, `torch.compile`, custom CUDA kernels, new module types beyond what free parameters make unnecessary, and the tiki trainer port itself.
- A formula language, joins, pivots and reshaping in `std.stats` (step 5).

## Open questions

- **Decided 2026-12-25: torch's random draws take a `std.random` generator.** `randn`, `normal!`, `uniform!` and `randperm` accept one as an optional argument. The draws are std.random's, made on the CPU and copied once to the tensor's device, so one seed gives the same numbers on CPU and GPU (libtorch's CUDA Philox would not match our streams). In step 13, with the device work.
- **Decided 2026-12-25: float32 becomes the default dtype in 0.5.0, everywhere.** Consumer GPUs run float64 at 1/32 to 1/64 of float32's rate; PyTorch's default is float32, so `state_dict`s, checkpoints and the step 14 fixture match; and a default that changed with the device would make CPU and GPU runs differ. `(set-default-dtype! 'float64)` opts back in. A breaking change for existing torch code: a release note, and torch tests that compare exact float64 values say `'float64` or use a tolerance. In step 13.
- **Decided 2026-12-25: tensors can be sent between actors.** Within a process the message shares the tensor's storage (no copy, as `torch.multiprocessing` does), so an in-place change by either actor is seen by both: the docs say so, and a copying send is offered if needed. Between nodes the tensor goes in `save-tensors`' format and is rebuilt on the receiver's CPU. First find how actor messages copy heap objects today. A step of its own, after step 13.
