# std.torch

[← Stdlib Reference](./README.md) · [Language Guide](../../language_guide.md) · [Detailed reference](../reference/torch.md)

libtorch bindings: tensors, neural-network modules, optimizers, and
device management.

> libtorch is part of every Eta build, the CPU build in the release bundle.

New tensors and modules are made on the default device: the GPU when CUDA
started, else the CPU. The bundle carries the CPU libtorch; on a machine
with an NVIDIA driver, the installer offers the CUDA build of the same
version that the driver supports (2 to 3 GB; `install.cmd -CudaOnly` or
`install.sh --cuda-only` fetches it later), and from the next
run std.torch uses the GPU. Without it, or when CUDA does not start,
everything runs on the CPU and one line says why. `ETA_TORCH_DEVICE=cpu` keeps to the CPU without that
line; `ETA_TORCH_DEVICE=cuda` makes every torch primitive an error when CUDA
did not start, for runs that must not train on the CPU by mistake.

```scheme
(import std.torch)
```

## Tensor construction

`dtype` is one of `float32`, `float64`, `float16`, `bfloat16`, `int64`,
`int32`, `int16`, `int8`, `uint8`, `bool`. Without one, a tensor gets the
default dtype, `float32` (as in PyTorch) unless `set-default-dtype!`
changed it. Give `'float64` for Eta's own precision.

| Symbol | Description |
| --- | --- |
| `(tensor x option ...)` | Tensor from a number (0-d) or a flat list. Each option is a dtype or `#t` (requires grad). |
| `(ones shape [dtype])` | Tensor of ones. |
| `(zeros shape [dtype])` | Tensor of zeros. |
| `(randn shape [dtype] [g])` | Standard-normal samples; `dtype` floating. With `g`, a std.random generator, the normals `random:normal-vector!` would draw from it, made on the CPU and copied over once, so a seed gives the same numbers on any device; without it, libtorch's generator on the device, seeded by `manual-seed`. |
| `(randperm n [dtype] [g])` | The integers 0 .. n-1 in a random order; `int64` unless `dtype` says otherwise. With `g`, a Fisher-Yates shuffle drawing from it; without it, seeded by `manual-seed`. |
| `(arange start end step [dtype])` | 1-D range tensor. |
| `(linspace start end n)` | Linearly spaced 1-D tensor. |
| `(from-list xs [dtype])` | 1-D tensor from a flat list of numbers or booleans (`#t` is 1). |
| `(manual-seed n)` | Seed libtorch's generators, the CPU's and every CUDA device's. |
| `(fill-uniform! t g [antithetic])` | Fill a floating tensor with the uniforms `random:uniform-vector!` would draw from the std.random generator `g`. |
| `(fill-normal! t g [antithetic] [inverse \| ziggurat])` | The same with `random:normal-vector!`'s normals, so a GPU Monte Carlo uses the same streams as one on vectors. |
| `(tensor? x)` | True when `x` is a tensor. |

## Dtypes

| Symbol | Description |
| --- | --- |
| `(dtype t)` | The dtype of `t`, as a symbol. |
| `(to-dtype t dtype)` | `t` converted to `dtype`. |
| `(view-dtype t dtype)` | The bytes of `t` read as `dtype`, without a copy; the last dimension scales by the ratio of the element sizes. |
| `(default-dtype)` | The dtype of new floating tensors and modules. |
| `(set-default-dtype! dtype)` | Set it to `float32` or `float64`. It applies to the whole process, every actor included. Before 0.5.0 the default was `float64`; `(set-default-dtype! 'float64)` restores it. |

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

`torch:column-l2-norm` is exported as a long-name alias.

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
| `(parameter t)` | A leaf tensor that requires grad and shares `t`'s storage: a free parameter of any shape, for an optimizer to update. |
| `(grad-enabled?)` | Whether operations record a graph, in this actor. |
| `(with-no-grad thunk)` | Call `thunk` without recording a graph (validation, export) and return its value. Only this actor is affected, whichever thread runs it. |

## In-place updates

Each changes its tensor and returns it, without recording a graph, so it
may change a parameter: clipping weights after a step, initialising them,
loading saved values.

| Symbol | Description |
| --- | --- |
| `(clamp! t min max)` | As `tclamp`, in place; each bound a number, a tensor or `#f`. |
| `(copy! t source)` | The values of `source`, a tensor of `t`'s shape. |
| `(add! t x [alpha])` | `t + alpha * x`; `x` a tensor or a number, `alpha` 1 by default. |
| `(mul! t x)` | `t * x`; `x` a tensor or a number. |
| `(fill! t x)`, `(zero! t)` | Every element `x`, or 0. |
| `(normal! t [mean [std]] [g])`, `(uniform! t [low [high]] [g])` | N(0, 1) and U(0, 1) by default. The draws come from the generator `manual-seed` seeds, or with `g`, a std.random generator, from `g` (as `fill-normal!` and `fill-uniform!`, which also take `'antithetic`). |

## Modules

| Symbol | Description |
| --- | --- |
| `(linear in-features out-features)` | Linear layer. |
| `(sequential layers)` | Chain modules. |
| `(relu-layer)` | ReLU as a module. |
| `(sigmoid-layer)` | Sigmoid as a module. |
| `(dropout p)` | Dropout layer. |
| `(embedding-bag weight indices offsets mode)` | For each bag, the `'sum`, `'mean` or `'max` of the rows of `weight` its `indices` pick (a sparse input layer); `offsets` gives where each bag starts in the 1-D `int64` `indices`. |
| `(forward module input)` | Run the forward pass. |
| `(parameters module)` | List of trainable parameters. |
| `(named-parameters module)` | The parameters as an association list keyed by their names, as symbols. |
| `(load-parameters! module saved)` | Copy each parameter from the tensor of the same name in `saved` (from `load-tensors`); a missing name or another shape is an error. |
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
| `(sgd params lr [options])` | SGD over `params`: a module, or a list of tensors that require grad. `options` is an association list of `momentum` and `weight-decay`, e.g. `'((momentum . 0.9))`. |
| `(adam params lr [options])` | Adam; `options`: `betas` (a list of two numbers), `eps`, `weight-decay`. |
| `(adamw params lr [options])` | Adam with decoupled weight decay (0.01 by default); Adam's options. |
| `(step! optimizer)` | Apply one optimizer step. |
| `(optim-zero-grad! optimizer)` | Zero parameter gradients. |
| `(optimizer? x)` | True when `x` is an optimizer. |
| `(optim-lr optimizer)` | The learning rate. |
| `(set-optim-lr! optimizer lr)` | Set it for every parameter group, so a schedule is plain Eta between steps. |
| `(optim-save optimizer path)` | Write the optimizer's state (Adam's moments, SGD's momentum). |
| `(optim-load! optimizer path)` | Read it into an optimizer of the same kind over the same parameters, in the same order. |
| `(train-step! model optimizer loss-fn input target)` | One step: zero the gradients, forward, `(loss-fn prediction target)`, backward, step. Returns the loss as a number. |

## Persistence

| Symbol | Description |
| --- | --- |
| `(tensor-save t path)` | Save a tensor to a file. |
| `(tensor-load path)` | Load a tensor from a file. |
| `(tensor-from-file path byte-offset rows row-bytes)` | A `uint8` tensor `(rows row-bytes)` of the file's bytes from `byte-offset`, read with one call (into pinned memory when CUDA is present). Take a record's fields out with `narrow`, `contiguous` and `view-dtype`. |
| `(tensor-from-bytevector bv dtype shape)` | The bytes of `bv` as a tensor of `dtype` and `shape` (a copy). |
| `(save-tensors alist path)` | Named tensors in one file, keyed by symbols or strings, in PyTorch's `torch.save` format for a dict, so Python's `torch.load` reads it. Tensors are written detached, from the CPU. |
| `(load-tensors path)` | What `save-tensors` wrote, or a `state_dict` saved by PyTorch, as an association list keyed by symbols. |
| `(tensor-print t)` | Print a tensor. |

A resumable checkpoint is the model's parameters and the optimizer's state:

```scheme
(save-tensors (named-parameters model) "model.pt")
(optim-save opt "opt.pt")
;; later, with the same model and optimizer built again
(load-parameters! model (load-tensors "model.pt"))
(optim-load! opt "opt.pt")
```

## Devices

| Symbol | Description |
| --- | --- |
| `(gpu-available?)` | True when CUDA is available. |
| `(gpu-count)` | Number of CUDA devices. |
| `(default-device)` | Where new tensors and modules are made: `"cuda:0"` when CUDA started, else `"cpu"`. Tensors read from files (`load-tensors`, `tensor-from-file`) start on the CPU. |
| `(set-default-device! device)` | Make new tensors and modules on `device` (`"cpu"`, `"cuda"`, `"cuda:1"`), for the whole process. A CUDA device is an error without CUDA. |
| `(cuda-synchronize [index])` | Wait until the work queued on the CUDA device is done, so a timing measures the work and not the queueing. Does nothing without CUDA. |
| `(cuda-memory [index])` | The device's memory in bytes, as an association list: `allocated` and `peak-allocated` (by tensors), `reserved` (held by libtorch's caching allocator), `free` and `total`. An error without CUDA. |
| `(device t)` | Device that holds `t`. |
| `(to-device t device ['non-blocking])` | Move tensor to a named device (`"cpu"`, `"cuda"`, `"cuda:1"`). `'non-blocking` lets a copy from pinned memory overlap with queued GPU work. |
| `(to-gpu t)` | Move tensor to GPU 0. |
| `(to-cpu t)` | Move tensor to CPU. |
| `(nn-to-device m device)` | Move a module to a device. |
| `(nn-to-gpu m)` | Move a module to GPU 0. |
| `(nn-to-cpu m)` | Move a module to CPU. |


---

**Source:** [`stdlib/std/torch.eta`](../../../stdlib/std/torch.eta)
