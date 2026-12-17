# std.linalg

[← Stdlib Reference](./README.md) · [Language Guide](../../language_guide.md)

Dense linear algebra. A matrix is a vector of row vectors,
`#(#(1.0 2.0) #(3.0 4.0))`; lists of rows are accepted as input, results
are always vectors of row vectors. Products, solves, inverses,
factorisations and the matrix exponential are native (Eigen, in the
stats sidecar); construction and indexing are Eta.

```scheme
(import std.linalg)
```

## Construction and access

| Symbol | Description |
| --- | --- |
| `(linalg:matrix n m v)` | `n` by `m` matrix with every entry `v`. |
| `(linalg:identity n)` | `n` by `n` identity. |
| `(linalg:ref a i j)` | Entry in row `i`, column `j` (from 0). |
| `(linalg:set! a i j v)` | Set an entry in place. |
| `(linalg:rows a)`, `(linalg:cols a)` | Dimensions. |
| `(linalg:copy a)` | Fresh copy. |
| `(linalg:transpose a)` | Transpose. |
| `(linalg:sub a rows cols)` | Sub-matrix on index lists, in the order given. |

## Computation (native)

| Symbol | Description |
| --- | --- |
| `(linalg:mul a b)` | Product; a vector `b` gives the vector `a b`. |
| `(linalg:solve a b)` | `a x = b` by LU with partial pivoting (`b` a vector or matrix); `#f` when `a` is singular (a pivot below `1e-12` in size). |
| `(linalg:inverse a)` | Inverse, or `#f` when singular (same test). |
| `(linalg:cholesky a)` | Lower-triangular `L` with `a = L L'`, or `#f` when `a` is not positive definite. |
| `(linalg:lstsq a b)` | Least-squares solution by column-pivoted QR. |
| `(linalg:det a)` | Determinant (1 for the empty matrix). |
| `(linalg:expm a)` | Matrix exponential. |
| `(linalg:qp q c lo hi total)` | The `x` that minimises `x'Qx/2 + c'x` with entries adding up to `total`, each between `lo` and `hi` (numbers or vectors). `#f` when nothing fits or `q` is not positive definite. |
| `(linalg:dot a b)` | Inner product. |
| `(linalg:axpy s x y)` | `y + s x`. |
| `(linalg:times a b)` | Entry by entry product. |
| `(linalg:gram x [weights])` | `X'X`, or `X' diag(w) X`. |
| `(linalg:cumsum a)` | Running totals. |

## Example

```scheme
(import std.linalg)

(define a (vector (vector 2.0 1.0) (vector 1.0 3.0)))
(linalg:solve a (vector 3.0 5.0))     ; => #(0.8 1.4)
(linalg:inverse (vector (vector 1.0 2.0) (vector 2.0 4.0)))   ; => #f
```

---

**Source:** [`stdlib/std/linalg.eta`](../../../stdlib/std/linalg.eta)
