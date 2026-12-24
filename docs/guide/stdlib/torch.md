# std.torch

[← Stdlib Reference](./README.md) · [Language Guide](../../language_guide.md) · [Detailed reference](../reference/torch.md)

libtorch bindings: tensors, neural-network modules, optimizers, and
device management.

> libtorch is part of every Eta build (CPU by default; `-TorchBackend` / `--torch-backend` picks a CUDA build).

```scheme
(import std.torch)
```

## Tensor construction

`dtype` is one of `float32`, `float64`, `float16`, `bfloat16`, `int64`,
`int32`, `int16`, `int8`, `uint8`, `bool`. Without one, a tensor gets the
default dtype, `float64` unless `set-default-dtype!` changed it.

| Symbol | Description |
| --- | --- |
| `(tensor x option ...)` | Tensor from a number (0-d) or a flat list. Each option is a dtype or `#t` (requires grad). |
| `(ones shape [dtype])` | Tensor of ones. |
| `(zeros shape [dtype])` | Tensor of zeros. |
| `(randn shape [dtype])` | Standard-normal samples; `dtype` floating. |
| `(randperm n [dtype])` | The integers 0 .. n-1 in a random order; `int64` unless `dtype` says otherwise. Seeded by `manual-seed`. |
| `(arange start end step [dtype])` | 1-D range tensor. |
| `(linspace start end n)` | Linearly spaced 1-D tensor. |
| `(from-list xs [dtype])` | 1-D tensor from a flat list of numbers or booleans (`#t` is 1). |
| `(manual-seed n)` | Set the global RNG seed. |
| `(fill-uniform! t g [antithetic])` | Fill a floating tensor with the uniforms `random:uniform-vector!` would draw from the std.random generator `g`. |
| `(fill-normal! t g [antithetic] [inverse \| ziggurat])` | The same with `random:normal-vector!`'s normals, so a GPU Monte Carlo uses the same streams as one on vectors. |
| `(tensor? x)` | True when `x` is a tensor. |

## Dtypes

| Symbol | Description |
| --- | --- |
| `(dtype t)` | The dtype of `t`, as a symbol. |
| `(to-dtype t dtype)` | `t` converted to `dtype`. |
| `(default-dtype)` | The dtype of new floating tensors and modules. |
| `(set-default-dtype! dtype)` | Set it to `float32` or `float64`. It applies to the whole process, every actor included. |

Errors from libtorch, such as a shape mismatch, are runtime errors whose
message starts with the primitive's name, e.g. `torch/add: The size of
tensor a (2) must match ...`.
## Element-wise arithmetic

Either argument of `t+`, `t-`, `t*` and `t/` may be a number, as in
`(t* x 2.0)` or `(t- 1 x)`. A number does not change the tensor's dtype,
except that a flonum with an integer tensor gives the default dtype.

| Symbol | Description |
| --- | --- |
| `(t+ a b)` | Addition. |
| `(t- a b)` | Subtraction. |
| `(t* a b)` | Hadamard product. |
| `(t/ a b)` | Element-wise division. |
| `(neg a)` | Negation. |
| `(tabs a)` | Absolute value. |
| `(texp a)` | Exponential. |
| `(tlog a)` | Natural log. |
| `(tsqrt a)` | Square root. |
| `(tsquare a)` | Square. |
| `(tpow a b)` | Power. |
| `(tremainder a b)` | Remainder with the sign of `b`, as Python's `%`. |
| `(floor-divide a b)` | Quotient rounded toward negative infinity, as Python's `//`. |

The `t` prefix on `tabs`, `tsquare`, `tremainder` and the rest keeps them
from shadowing the number functions of the same name in core, `std.math`
and `std.collections`.

## Comparison, logical and bitwise

Element-wise, and either argument may be a number. Comparisons and logical
operators give `bool` tensors; logical operators treat any nonzero value as
true. Bitwise operators and shifts take integer or `bool` tensors.

| Symbol | Description |
| --- | --- |
| `(t= a b)`, `(t< a b)`, `(t<= a b)`, `(t> a b)`, `(t>= a b)` | Comparisons. |
| `(logical-and a b)`, `(logical-or a b)`, `(logical-not a)` | Logical operators. |
| `(bit-and a b)`, `(bit-or a b)`, `(bit-xor a b)` | Bitwise operators. |
| `(shift-left a n)`, `(shift-right a n)` | Shifts; `shift-right` keeps the sign. |
| `(where condition a b)` | `a` where the `bool` tensor `condition` is true, else `b`; `a` and `b` tensors or numbers. |
| `(tclamp t min max)` | `t` limited to [`min`, `max`]; each bound a number, a tensor or `#f` for none, at least one given. |

## Linear algebra

| Symbol | Description |
| --- | --- |
| `(matmul a b)` | Matrix multiplication. |
| `(dot a b)` | Dot product. |
| `(bmm a b)` | Batched matrix product: `(b n m)` by `(b m p)` gives `(b n p)`. |
| `(cholesky a)` | Cholesky factor. |
| `(matrix-exp a)` | Matrix exponential. |
| `(mvnormal mean cov n)` | Sample multivariate normals. |
| `(column-l2-norm m)` | L2 norm per column. |

## Activations

| Symbol | Description |
| --- | --- |
| `(relu x)` | ReLU. |
| `(sigmoid x)` | Sigmoid. |
| `(ttanh x)` | Hyperbolic tangent. |
| `(softmax x dim)` | Softmax along dimension `dim`. |

## Shape

| Symbol | Description |
| --- | --- |
| `(shape t)` | Shape as a list. |
| `(reshape t shape)` | Reshape (no copy when possible). |
| `(transpose t dim0 dim1)` | Swap two dimensions. |
| `(squeeze t [dim])` | Drop unit dimensions. |
| `(unsqueeze t dim)` | Insert a unit dimension. |
| `(cat tensors dim)` | Concatenate along `dim`. |
| `(stack tensors dim)` | Join equal-shaped tensors along a new dimension `dim`. |
| `(narrow t dim start length)` | A view of `length` entries of `dim` from `start`. |
| `(tflatten t [start-dim [end-dim]])` | Merge dimensions `start-dim` .. `end-dim` (all by default) into one. |
| `(expand t shape)` | A view repeating size-1 dimensions to `shape`; `-1` keeps a dimension. |
| `(contiguous t)` | `t`, or a contiguous copy if `t` is a strided view. |
| `(fact-table->tensor table cols)` | Build a tensor from selected columns. |

## Indexing

Index tensors are `int64` (or `int32`); a mask is a `bool` tensor.

| Symbol | Description |
| --- | --- |
| `(index-select t dim index)` | The entries of `dim` at the 1-D `index`. |
| `(gather t dim index)` | Picks along `dim` by `index`, which has the shape of the result: for a matrix and dim 1, `out[i][j] = t[i][index[i][j]]`. |
| `(index t i)` | `t[i]` on dimension 0, with `i` an index or `bool` tensor. |
| `(masked-select t mask)` | The elements where `mask` is true, as a 1-D tensor. |

## Reductions

| Symbol | Description |
| --- | --- |
| `(tsum t)` | Sum of all elements. |
| `(mean t)` | Mean of all elements. |
| `(tmax t)` | Maximum. |
| `(tmin t)` | Minimum. |
| `(argmax t)` | Index of the maximum (flattened). |
| `(argmin t)` | Index of the minimum (flattened). |
| `(cumsum t dim)` | Running sums along `dim`; integer and `bool` tensors sum in `int64`. |
| `(tany t [dim])`, `(tall t [dim])` | Whether any or all elements are nonzero, over the whole tensor or along `dim`; a `bool` tensor. |
| `(item t)` | The value of a one-element tensor: a fixnum for integer dtypes, a boolean for `bool`, otherwise a flonum. |
| `(to-list t)` | All elements as a flat list, converted as by `item`. |
| `(numel t)` | Number of elements. |

## Autograd

| Symbol | Description |
| --- | --- |
| `(requires-grad! t flag)` | Toggle gradient tracking. |
| `(requires-grad? t)` | Read the flag. |
| `(detach t)` | Detach from the autograd graph. |
| `(backward loss)` | Backpropagate from a scalar loss. |
| `(grad t)` | Gradient tensor accumulated on `t`. |
| `(zero-grad! t)` | Clear gradient. |

## Modules

| Symbol | Description |
| --- | --- |
| `(linear in-features out-features)` | Linear layer. |
| `(sequential layers)` | Chain modules. |
| `(relu-layer)` | ReLU as a module. |
| `(sigmoid-layer)` | Sigmoid as a module. |
| `(dropout p)` | Dropout layer. |
| `(forward module input)` | Run the forward pass. |
| `(parameters module)` | List of trainable parameters. |
| `(train! module)` | Set training mode. |
| `(eval! module)` | Set eval mode. |
| `(module? x)` | True when `x` is a module. |

## Losses

| Symbol | Description |
| --- | --- |
| `(mse-loss pred target)` | Mean-squared error. |
| `(l1-loss pred target)` | Mean absolute error. |
| `(cross-entropy-loss logits targets)` | Cross-entropy. |

## Optimizers

| Symbol | Description |
| --- | --- |
| `(sgd params lr . opts)` | Build an SGD optimizer. |
| `(adam params lr . opts)` | Build an Adam optimizer. |
| `(step! optimizer)` | Apply one optimizer step. |
| `(optim-zero-grad! optimizer)` | Zero parameter gradients. |
| `(optimizer? x)` | True when `x` is an optimizer. |
| `(train-step! optimizer loss-thunk)` | Convenience: zero, forward+backward, step. |

## Persistence

| Symbol | Description |
| --- | --- |
| `(tensor-save t path)` | Save a tensor to a file. |
| `(tensor-load path)` | Load a tensor from a file. |
| `(tensor-print t)` | Print a tensor. |

## Devices

| Symbol | Description |
| --- | --- |
| `(gpu-available?)` | True when CUDA is available. |
| `(gpu-count)` | Number of CUDA devices. |
| `(device t)` | Device that holds `t`. |
| `(to-device t device)` | Move tensor to a named device. |
| `(to-gpu t)` | Move tensor to GPU 0. |
| `(to-cpu t)` | Move tensor to CPU. |
| `(nn-to-device m device)` | Move a module to a device. |
| `(nn-to-gpu m)` | Move a module to GPU 0. |
| `(nn-to-cpu m)` | Move a module to CPU. |


---

**Source:** [`stdlib/std/torch.eta`](../../../stdlib/std/torch.eta)
