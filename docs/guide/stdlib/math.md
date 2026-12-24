# std.math

[← Stdlib Reference](./README.md) · [Language Guide](../../language_guide.md)

Mathematical constants and common numeric helpers.

```scheme
(import std.math)
```

## Constants

| Symbol | Description |
| --- | --- |
| `pi` | The constant pi. |
| `e` | Euler's number. |

## Predicates

| Symbol | Description |
| --- | --- |
| `(even? n)` | True when `n` is even. |
| `(odd? n)` | True when `n` is odd. |

## Numeric helpers

| Symbol | Description |
| --- | --- |
| `(square x)` | `(* x x)`. |
| `(cube x)` | `(* x x x)`. |
| `(sign x)` | -1, 0, or 1. |
| `(clamp x lo hi)` | Clamp `x` into `[lo, hi]`. |
| `(quotient a b)` | Truncated integer division. |
| `(gcd a b ...)` | Greatest common divisor. |
| `(lcm a b ...)` | Least common multiple. |
| `(floor x)` | Round toward negative infinity. |
| `(ceiling x)` | Round toward positive infinity. |
| `(truncate x)` | Round toward zero. |
| `(round x)` | Round to nearest, ties to even. |
| `(expt base exp)` | Exponentiation. |
| `(sum xs)` | Sum of a list of numbers. |
| `(product xs)` | Product of a list of numbers. |

## Special functions

Builtins, available without importing `std.math`, which `grad` and the
tape differentiate:

| Symbol | Description |
| --- | --- |
| `(erf x)`, `(erfc x)` | Error function and its complement, `1 - erf(x)`, accurate where `erf` is near 1. |
| `(norm-cdf x)` | Standard normal CDF, accurate far into the lower tail. |
| `(log1p x)`, `(expm1 x)` | `log(1 + x)` and `exp(x) - 1`, accurate for small `x`. |
| `(tanh x)` | Hyperbolic tangent. |
| `(lgamma x)` | Log of the absolute value of `gamma(x)`; `+inf` at 0 and the negative integers. |

From `std.math`. `norm-pdf`, `sinh` and `cosh` are built from the builtins,
so they differentiate too; the others have no derivative rule and raise an
error when given a value being differentiated.

| Symbol | Description |
| --- | --- |
| `(norm-pdf x)` | Standard normal density. |
| `(norm-inv p)` | Inverse standard normal CDF, by Wichura's AS241 (about 1e-16 relative): `-inf` at 0, `+inf` at 1. |
| `(erf-inv x)` | Inverse error function, for `x` in (-1, 1). |
| `(sinh x)`, `(cosh x)` | Hyperbolic sine and cosine. |
| `(gamma-fn x)` | The gamma function: `(n-1)!` at a positive integer `n`, infinite at 0, NaN at the negative integers. |
| `(digamma x)` | Derivative of `lgamma`. |
| `(beta-fn a b)` | `gamma(a) gamma(b) / gamma(a + b)`. |
| `(gamma-p a x)`, `(gamma-q a x)` | Regularised lower and upper incomplete gamma; `gamma-q` is `1 - gamma-p`, accurate where that is near 0. |
| `(beta-inc a b x)` | Regularised incomplete beta `I_x(a, b)`, for `x` in [0, 1]. |

They are computed with Boost.Math, the same on every platform. Out of their
domain they give NaN, and on overflow an infinity, rather than raising an
error.

---

**Source:** [`stdlib/std/math.eta`](../../../stdlib/std/math.eta)

