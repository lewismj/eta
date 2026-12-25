# std.math

[← Stdlib Reference](./README.md) · [Language Guide](../../language_guide.md)

Mathematical constants, numeric helpers, special functions and solvers (roots, minima, integrals).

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

From `std.math`. `norm-inv`, `erf-inv`, `gamma-fn` and `digamma` have tape
rules as well, and `norm-pdf`, `sinh` and `cosh` are built from the builtins,
so all of these differentiate; `beta-fn`, `gamma-p`, `gamma-q` and
`beta-inc` have no derivative rule and raise an error when given a value
being differentiated.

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

## Solvers

Each takes an Eta function and, last, an optional alist of options, such as
`'((tolerance . 1e-8) (max-iterations . 50))`. A solver that does not
converge raises an error saying so.

| Symbol | Description |
| --- | --- |
| `(find-root f lo hi [options])` | A root of `f` in `[lo, hi]`, where `f(lo)` and `f(hi)` differ in sign, by Brent's method. With the option `derivative`, a function giving `f'`, by Newton's method kept inside the bracket. Options: `tolerance` (in `x`, default 1e-12), `max-iterations` (200), `derivative`. |
| `(minimize-1d f lo hi [options])` | The `x` in `[lo, hi]` where `f` is least, by Brent's method; `f` should have one minimum there. Options: `tolerance` (default 1e-10; a minimum can be located to about 1e-8 relative), `max-iterations` (500). |
| `(integrate f a b [options])` | The integral of `f` from `a` to `b`; either may be `+inf.0` or `-inf.0`. Options: `method`, `'gauss-kronrod` (the default: adaptive 15-point Gauss–Kronrod) or `'tanh-sinh` (for a singularity at an end, such as `1/sqrt(x)` at 0); `tolerance` (absolute or relative, default 1e-10); `max-intervals` (Gauss–Kronrod, default 200). |

```scheme
(find-root (lambda (x) (- (* x x) 2.0)) 0.0 2.0)            ; => 1.4142135623730951
(minimize-1d (lambda (x) (square (- x 1.5))) 0.0 4.0)       ; => 1.5
(integrate (lambda (x) (exp (- 0.0 (* x x)))) 0.0 +inf.0)   ; => 0.886226925452758
(integrate (lambda (x) (/ 1.0 (sqrt x))) 0.0 1.0 '((method . tanh-sinh)))  ; => 2.0
```

**Inside `grad`.** The solvers do not record their iterations on the tape.
`find-root` records one evaluation at the root, arranged so the root's
derivative is the implicit-function one, `-(∂f/∂θ)/(∂f/∂x)`, with `∂f/∂x`
from the tape (or the `derivative` option). `minimize-1d` does the same for an
interior minimum, `-(∂²f/∂x∂θ)/(∂²f/∂x²)`, with the second derivatives by
central differences (accurate to about 1e-7); at an end of the interval the
derivative is 0. `integrate` records the evaluations it keeps, so the integral
differentiates in what `f` depends on. Implied volatility, for example:

```scheme
(grad (lambda (price) (find-root (lambda (v) (- (black-scholes v) price)) 0.01 2.0))
      (list market-price))
;; => (sigma #(1/vega))
```


---

**Source:** [`stdlib/std/math.eta`](../../../stdlib/std/math.eta)

