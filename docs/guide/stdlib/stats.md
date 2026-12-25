# std.stats

[← Stdlib Reference](./README.md) · [Language Guide](../../language_guide.md) · [Detailed reference](../reference/stats.md)

Descriptive statistics, t-tests, ordinary least squares (univariate and
multivariate), grouped statistics over fact tables, and learner specs used by
`std.causal.*`.

```scheme
(import std.stats)
```

## Data arguments

Every function that takes data takes it in one of two forms:

- lists or vectors of numbers: `(stats:mean xs)`, `(stats:covariance xs ys)`;
- a fact table followed by a column for each data argument, by name (symbol
  or string) or index: `(stats:mean trades 'pnl)`,
  `(stats:covariance trades 'pnl 'notional)`.

A function over several series takes a list in their place:
`(stats:cov-matrix (list xs ys))` or `(stats:cov-matrix returns '(spx ndx))`.
Columns given by name key the result by name: `(stats:mean-vec returns '(spx
ndx))` is `((spx . m1) (ndx . m2))`; by index it is `(m1 m2)`. An unknown
name is an error that lists the table's columns. Only live rows are read.

**Missing values.** A value is missing when it is `#f`, NaN or not a number.
After the data and any parameters comes the option `'missing`:

| Mode | Meaning |
| --- | --- |
| `'error` | The default: a missing value is an error naming its position. |
| `'skip` | Leave it out. Where series are aligned row by row (covariance, correlation, regression), the whole row is left out. |
| `'pairwise` | `stats:covariance`, `stats:correlation`, `stats:cov-matrix`, `stats:cor-matrix`: each pair of series uses the rows both have. |

```scheme
(stats:mean '(1.0 #f 3.0) 'missing 'skip)              ; => 2.0
(stats:cor-matrix returns '(spx ndx) 'missing 'pairwise)
```

## Descriptive

| Symbol | Description |
| --- | --- |
| `(stats:mean data)` | Arithmetic mean. |
| `(stats:variance data)` | Sample variance. |
| `(stats:stddev data)` | Sample standard deviation. |
| `(stats:sem data)` | Standard error of the mean. |
| `(stats:count data)` | How many values are used: with `'missing 'skip`, the present ones. |
| `(stats:percentile data p)` | Percentile by linear interpolation (`p` in `[0, 1]`). |
| `(stats:median data)` | Median. |
| `(stats:covariance xs ys)` | Sample covariance. |
| `(stats:correlation xs ys)` | Pearson correlation. |
| `(stats:spearman xs ys)` | Rank correlation; ties share their mean rank. |
| `(stats:ranks data)` | Ranks from 0, as a vector; ties share their mean rank. |
| `(stats:summary data)` | List of `(n …)`, `(mean …)`, `(stddev …)`, `(sem …)`, `(median …)`, `(min …)`, `(max …)`, `(ci-95 …)`. |

With a table, `xs ys` is `table column column`: `(stats:spearman trades 'pnl 'size)`.

## Confidence intervals

| Symbol | Description |
| --- | --- |
| `(stats:ci data level)` | Two-sided t interval for the mean at `level` (0.95 for 95%), as `(lower . upper)`. |
| `(stats:ci-lower ci)` | Lower bound of an interval. |
| `(stats:ci-upper ci)` | Upper bound of an interval. |

## Distributions

| Symbol | Description |
| --- | --- |
| `(stats:t-cdf t df)` | Student-t CDF. |
| `(stats:t-quantile p df)` | Student-t quantile. |
| `(stats:normal-quantile p)` | Standard normal quantile. |

## t-test (two independent samples, Welch)

| Symbol | Description |
| --- | --- |
| `(stats:t-test xs ys)` | Result list `(t-stat p-value df mean-diff)`. |
| `(stats:t-test-stat r)` | t statistic. |
| `(stats:t-test-pvalue r)` | Two-sided p-value. |
| `(stats:t-test-df r)` | Welch–Satterthwaite degrees of freedom. |
| `(stats:t-test-mean-diff r)` | Mean of `xs` minus mean of `ys`. |

With `'missing 'skip` each sample loses its own missing values.

## Simple OLS (`y = a + b*x`)

| Symbol | Description |
| --- | --- |
| `(stats:ols xs ys)` | Fit; returns a result record. |
| `(stats:ols-slope r)` | Slope `b`. |
| `(stats:ols-intercept r)` | Intercept `a`. |
| `(stats:ols-r2 r)` | R-squared. |
| `(stats:ols-se-slope r)` | Slope standard error. |
| `(stats:ols-se-intercept r)` | Intercept standard error. |
| `(stats:ols-t-slope r)` | Slope t-statistic. |
| `(stats:ols-t-intercept r)` | Intercept t-statistic. |
| `(stats:ols-p-slope r)` | Slope p-value. |
| `(stats:ols-p-intercept r)` | Intercept p-value. |

## Several series

`data` is a list of sequences, or a table and a list of columns.

| Symbol | Description |
| --- | --- |
| `(stats:mean-vec data)` | Mean of each series. |
| `(stats:var-vec data)` | Sample variance of each series. |
| `(stats:quantile-vec data p)` | `p`-quantile of each series. |
| `(stats:cov-matrix data)` | Sample covariance matrix, as a list of rows; with named columns an alist of rows, each an alist: `(cdr (assq 'ndx (cdr (assq 'spx m))))`. |
| `(stats:cor-matrix data)` | Pearson correlation matrix, the same way. |

## Multivariate OLS

| Symbol | Description |
| --- | --- |
| `(stats:ols-multi y xs)` | Least squares of `y` on the predictors `xs` with an intercept: a sequence and a list of sequences, or `table column columns`, e.g. `(stats:ols-multi factors 'ret '(mkt smb hml))`. Returns an alist. |
| `(stats:ols-multi-coefficients fit)` | Coefficients, the intercept first. Keyed `intercept`, then the predictor names, when the predictors are named. |
| `(stats:ols-multi-std-errors fit)` | Standard errors, the same way. |
| `(stats:ols-multi-t-stats fit)` | t statistics, the same way. |
| `(stats:ols-multi-p-values fit)` | p-values, the same way. |
| `(stats:ols-multi-r-squared fit)` | R-squared. |
| `(stats:ols-multi-adj-r-squared fit)` | Adjusted R-squared. |
| `(stats:ols-multi-residual-se fit)` | Residual standard error. |

## Fact tables

| Symbol | Description |
| --- | --- |
| `(stats:aggregate table keys specs)` | A new table with one row per distinct value of the key column (or list of key columns), in the order they first appear. Its columns are the keys, then one per spec: `(count)` for the rows in the group, or `(op column)` with `op` one of `count`, `sum`, `mean`, `variance`, `stddev`, `sem`, `min`, `max`, `median`, named `op-column`. A statistic a group has too few values for is `#f`. Takes `'missing 'skip`. |
| `(stats:with-columns table columns)` | A new table: the live rows of `table` with the columns of the alist `((name . values) …)` added, each a list or vector of one value per row. |

```scheme
(stats:aggregate trades '(desk book) '((sum pnl) (stddev pnl) (count)))
;; columns: desk book sum-pnl stddev-pnl count

(stats:with-columns trades (list (cons 'pnl-rank (stats:ranks trades 'pnl))))
```

## Learner specs (used by causal modules)

| Symbol | Description |
| --- | --- |
| `(stats:make-ols-regressor)` | Learner-spec record wrapping multivariate OLS. |
| `(stats:make-logistic)` | Learner-spec record for binary logistic regression. |

---

**Source:** [`stdlib/std/stats.eta`](../../../stdlib/std/stats.eta)
