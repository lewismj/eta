# Neural Networks with libtorch

[← Back to README](../../../README.md) · [AAD](aad.md) ·
[European Greeks](european.md) · [SABR](sabr.md) ·
[Modules & Stdlib](modules.md) · [Project Status](../../next-steps.md)

---

## Overview

Eta integrates with **libtorch** — the C++ backend of PyTorch — to
provide GPU-accelerated tensor operations, automatic differentiation, and
a neural-network API directly from Eta code.  The integration is
implemented as native C++ bindings exposed through the `std.torch` module,
so there is no FFI overhead or marshalling boundary beyond a thin wrapper.

```bash
etai cookbook/ml/torch.eta
```

> [!NOTE]
> libtorch is a required dependency.  If not found by `find_package(Torch)`
> the build system downloads the official pre-built CPU archive automatically
> (~200 MB). The release bundle carries that CPU libtorch; on a machine with an
> NVIDIA driver, the installer adds the CUDA build of the same version when
> asked, and std.torch uses the GPU (see Device Management below).

---

## What is a Neural Network?

A neural network is a function approximator composed of **layers** of
simple operations.  Each layer applies a linear transformation followed by
a non-linear **activation function**.  By adjusting the parameters
(weights and biases) through **gradient descent**, the network learns to
map inputs to desired outputs.

```mermaid
flowchart LR
    X["Input\nx"] --> L1["Linear Layer\nw·x + b"]
    L1 --> A1["Activation\n(ReLU / σ)"]
    A1 --> L2["Linear Layer\nw·x + b"]
    L2 --> Y["Output\nŷ"]
```

| Concept | Explanation |
|---------|-------------|
| **Tensor** | An n-dimensional array of numbers — the fundamental data structure for inputs, weights, and outputs. |
| **Linear Layer** | Computes `y = W·x + b` where **W** (weights) and **b** (bias) are learnable parameters. |
| **Activation** | A non-linear function (e.g. ReLU, sigmoid) applied element-wise, giving the network the power to learn non-linear mappings. |
| **Loss Function** | Measures how far the network's prediction is from the target (e.g. MSE, cross-entropy). |
| **Backpropagation** | Computes ∂loss/∂parameter for every parameter in one backward pass through the computation graph. |
| **Optimizer** | Updates parameters using the computed gradients (e.g. SGD, Adam). |

---

## Training Loop

Training a neural network repeats a fixed cycle until the loss converges:

```mermaid
flowchart TD
    ZG["1. Zero Gradients\n(optim-zero-grad!)"]
    FW["2. Forward Pass\n(forward model input)"]
    LS["3. Compute Loss\n(mse-loss pred target)"]
    BW["4. Backward Pass\n(backward loss)"]
    UP["5. Update Weights\n(step! optimizer)"]

    ZG --> FW --> LS --> BW --> UP
    UP -->|"next epoch"| ZG
```

Eta's `train-step!` helper wraps all five steps into a single call:

```scheme
(define loss (train-step! model optimizer loss-fn input target))
```

---

## Architecture — How Eta Talks to libtorch

```mermaid
flowchart TD
    ETA["Eta Program\n(import std.torch)"]
    STD["std.torch Module\n(Eta wrappers)"]
    PRIM["C++ Primitives\n(torch_primitives.h)"]
    LT["libtorch\n(ATen / Autograd / NN)"]
    CPU["CPU"]
    GPU["CUDA / ROCm\n(optional)"]

    ETA --> STD --> PRIM --> LT
    LT --> CPU
    LT --> GPU
```

Three new heap object kinds manage native libtorch resources through the
garbage collector:

| Heap Kind | Wraps | GC Behaviour |
|-----------|-------|--------------|
| **`TensorPtr`** | `torch::Tensor` | Reference-counted via libtorch's `intrusive_ptr`; destructor releases storage. |
| **`NNModulePtr`** | `torch::nn::Module` | Shared pointer to the module; destructor releases parameters. |
| **`OptimizerPtr`** | `torch::optim::Optimizer` | Shared pointer to the optimizer state. |

---

## Quick Start — Tensor Basics

```scheme
(module tensor-demo
  (import std.core)
  (import std.io)
  (import std.torch)
  (begin
    ;; Create tensors
    (define a (ones '(3)))           ;; [1, 1, 1]
    (define b (from-list '(2.0 3.0 4.0)))

    ;; Arithmetic
    (tensor-print (t+ a b))         ;; [3, 4, 5]
    (tensor-print (t* a b))         ;; [2, 3, 4]

    ;; Reductions
    (println (item (tsum b)))       ;; 9.0
    (println (item (mean b)))       ;; 3.0

    ;; Matrix multiply
    (define m1 (ones '(2 3)))
    (define m2 (ones '(3 4)))
    (println (shape (matmul m1 m2)))  ;; (2 4)
  ))
```

---

## Autograd — Automatic Differentiation

libtorch's autograd engine records operations on tensors that have
`requires-grad` enabled, building a computation graph that is traversed
in reverse by `backward` to compute gradients.

```scheme
;; y = x² at x = 3  →  dy/dx = 2x = 6
(define x (from-list '(3.0)))
(requires-grad! x #t)
(define y (t* x x))
(backward y)
(println (item (grad x)))          ;; 6.0
```

```scheme
;; Multivariate: f(x,y) = x·y at (2, 3)
;;   → ∂f/∂x = 3,  ∂f/∂y = 2
(define xa (from-list '(2.0)))
(define ya (from-list '(3.0)))
(requires-grad! xa #t)
(requires-grad! ya #t)
(backward (t* xa ya))
(println (item (grad xa)))         ;; 3.0
(println (item (grad ya)))         ;; 2.0
```

---

## Building a Neural Network

### Single Linear Layer

```scheme
(define layer (linear 4 2))       ;; 4 inputs → 2 outputs
(println (module? layer))          ;; #t
(println (length (parameters layer)))  ;; 2  (weight + bias)

(define out (forward layer (randn '(1 4))))
(println (shape out))              ;; (1 2)
```

### Multi-Layer Network

Stack layers with `sequential`:

```scheme
(define net (sequential
              (linear 4 8)
              (relu-layer)
              (linear 8 2)))

(define out (forward net (randn '(1 4))))
(println (shape out))              ;; (1 2)
```

This builds the following network:

```mermaid
flowchart LR
    IN["Input\n(1 × 4)"] --> L1["Linear\n4 → 8"]
    L1 --> R["ReLU"]
    R --> L2["Linear\n8 → 2"]
    L2 --> OUT["Output\n(1 × 2)"]
```

---

## Complete Training Example — Learning y = 2x + 1

This example trains a single linear layer to approximate the function
**y = 2x + 1** using gradient descent with MSE loss.

```scheme
(module train-demo
  (import std.core)
  (import std.io)
  (import std.torch)
  (begin
    ;; ── Training data ────────────────────────────────────────────
    (define train-x (reshape (from-list '(1.0 2.0 3.0 4.0 5.0)) '(5 1)))
    (define train-y (reshape (from-list '(3.0 5.0 7.0 9.0 11.0)) '(5 1)))

    ;; ── Model: y ≈ w·x + b ──────────────────────────────────────
    (define model (linear 1 1))
    (define opt   (sgd model 0.01))

    ;; ── Training loop ────────────────────────────────────────────
    (display "epoch |   loss\n")
    (display "------+-----------\n")
    (letrec ((loop (lambda (epoch)
               (if (> epoch 200) 'done
                   (let ((loss (train-step! model opt mse-loss
                                            train-x train-y)))
                     (if (= (modulo epoch 50) 0)
                         (begin (display epoch)
                                (display "   |  ")
                                (println loss)))
                     (loop (+ epoch 1)))))))
      (loop 1))

    ;; ── Test predictions ─────────────────────────────────────────
    (define test-x (reshape (from-list '(6.0 7.0 10.0)) '(3 1)))
    (println (to-list (reshape (forward model test-x) '(3))))
    ;; Expected: values close to (13.0 15.0 21.0)
  ))
```

**What happens during training:**

```mermaid
sequenceDiagram
    participant TL as Training Loop
    participant Optim as Optimizer (SGD)
    participant Model as Linear(1,1)
    participant AG as Autograd

    TL->>Optim: zero gradients
    TL->>Model: forward(train-x) → pred
    TL->>TL: mse-loss(pred, train-y) → loss
    TL->>AG: backward(loss)
    AG-->>Model: ∂loss/∂w, ∂loss/∂b
    TL->>Optim: step! (w -= lr·∂loss/∂w)
    Note over TL: Repeat for each epoch
```

---

## Optimizers

Eta exposes three optimizers from libtorch. Each takes a module, or a list
of tensors that require grad (see `parameter`), a learning rate, and an
optional association list of options:

| Optimizer | Constructor | Options |
|-----------|------------|---------|
| **SGD** | `(sgd params lr [options])` | `momentum`, `weight-decay` |
| **Adam** | `(adam params lr [options])` | `betas` (a list of two numbers), `eps`, `weight-decay` |
| **AdamW** | `(adamw params lr [options])` | as Adam; decoupled weight decay, 0.01 by default |

```scheme
;; SGD with learning rate 0.01 and momentum
(define opt (sgd model 0.01 '((momentum . 0.9))))

;; Adam over two free parameters
(define w (parameter (zeros '(16 4))))
(define b (parameter (zeros '(4))))
(normal! w 0.0 0.01)
(define opt (adam (list w b) 1e-3 '((betas . (0.9 0.99)))))
```

They share one interface:

```scheme
(optim-zero-grad! opt)   ;; clear accumulated gradients
(step! opt)              ;; apply one parameter update
(optimizer? opt)         ;; → #t
(optim-lr opt)           ;; the learning rate
(set-optim-lr! opt 1e-4) ;; a schedule is plain Eta between steps
(optim-save opt path)    ;; Adam's moments, SGD's momentum
(optim-load! opt path)   ;; into the same kind, over the same parameters
```

After a step, weights can be clipped in place without recording a graph:
`(clamp! w -1.0 1.0)`. Validation runs under `with-no-grad`:

```scheme
(with-no-grad (lambda () (item (mse-loss (forward model x-val) y-val))))
```

`with-no-grad` affects only the actor that calls it, whichever scheduler
thread runs it.

---

## Loss Functions

| Function | Eta Name | Formula |
|----------|----------|---------|
| **Mean Squared Error** | `mse-loss` | `(1/n) Σ (pred − target)²` |
| **L1 (Mean Absolute Error)** | `l1-loss` | `(1/n) Σ \|pred − target\|` |
| **Cross-Entropy** | `cross-entropy-loss` | `−Σ target · log(pred)` |

```scheme
(define pred   (from-list '(1.0 2.0 3.0)))
(define target (from-list '(2.0 2.0 2.0)))
(println (item (mse-loss pred target)))   ;; 0.666…
(println (item (l1-loss pred target)))    ;; 0.666…
```

---

## Device Management (GPU)

New tensors and modules are made on the default device. That is the GPU when
CUDA started, else the CPU, so the same program trains on either without a
change.

The release bundle carries the CPU libtorch, so std.torch works everywhere
out of the box. A GitHub release file must be under 2 GiB and the CUDA
libtorch alone is 2 to 4 GB zipped, so it is downloaded instead, once, from
download.pytorch.org, by the installer. When `install.cmd` (`install.ps1`)
or `install.sh` finds an NVIDIA driver, it reads the newest CUDA version the
driver supports from `nvidia-smi` and picks the newest CUDA build of the
bundle's libtorch version that runs on it:

| Driver supports | Build |
|-----------------|-------|
| CUDA 13.0 or later | cu130 |
| CUDA 12.8 to 12.9 | cu128 |
| CUDA 12.6 to 12.7 | cu126 |
| older | none: update the driver |

It asks whether to fetch that build, giving its size, and unpacks it into
`~/.eta/torch/<version>-cuda`. A CUDA toolkit is not needed and not used:
libtorch carries its own CUDA runtime. `-Cuda` / `--cuda` fetch it without
asking, `-CudaBuild cu128` / `--cuda-build=cu128` choose the build, and
`-NoCuda` / `--no-cuda` skip the question, for unattended installs.
`install.cmd -CudaOnly` or `./install.sh --cuda-only` runs only this step,
installing nothing else: to add it to an install made without it, to repair
it, or after a driver update (a newer build then replaces the old one). To remove it, delete
`~/.eta/torch`. A PyTorch install or the Python on the PATH is never used.

At the first load of a sidecar, Eta loads the CUDA libtorch in place of the
bundled one when it is installed and a driver is present. If it is missing,
or CUDA does not start, std.torch runs on the CPU and prints one line saying
why and how to fix it; on a machine without an NVIDIA driver it says nothing.

| `ETA_TORCH_DEVICE` | Effect |
|--------------------|--------|
| unset | CUDA when it starts, else the CPU with the one line |
| `cpu` | The CPU, without the line; the CUDA libtorch is not loaded |
| `cuda` | CUDA, or every torch primitive is an error saying why: for runs that must not train on the CPU by mistake |

```scheme
(println (default-device))       ;; "cuda:0" when CUDA started, else "cpu"
(set-default-device! "cpu")      ;; new tensors on the CPU from now on (every actor)
(cuda-synchronize)               ;; wait for queued GPU work, before reading a timer
(cuda-memory)                    ;; ((allocated . n) (peak-allocated . n) (reserved . n) (free . n) (total . n))
```

Tensors read from files (`load-tensors`, `tensor-from-file`,
`tensor-load`) start on the CPU; move them with `to-device`. Tensors and
modules can also be moved explicitly:

```scheme
(println (gpu-available?))       ;; #t if CUDA is present
(println (gpu-count))            ;; number of GPUs

;; Move a tensor to GPU and back
(define t (ones '(3 3)))
(define t-gpu (to-gpu t))
(println (device t-gpu))         ;; "cuda:0"
(define t-cpu (to-cpu t-gpu))

;; Move an entire model to GPU
(nn-to-gpu model)
```

`(to-device t "cuda" 'non-blocking)` lets a copy from pinned memory (such as
a tensor from `tensor-from-file`) overlap with work already queued on the GPU.

---

## `std.torch` API Reference

### Tensor Creation

| Function | Signature | Description |
|----------|-----------|-------------|
| `tensor` | `(val option ...)` | Scalar or list → tensor; each option is a dtype or `#t` (requires grad) |
| `ones` | `(shape [dtype])` | Tensor filled with 1 |
| `zeros` | `(shape [dtype])` | Tensor filled with 0 |
| `randn` | `(shape [dtype] [g])` | Tensor from normal distribution (floating dtype); with `g`, a std.random generator, `random:normal-vector!`'s draws, the same on any device |
| `randperm` | `(n [dtype] [g])` | 0 .. n-1 in a random order, `int64` by default; with `g`, a Fisher-Yates shuffle drawing from it, else seeded by `manual-seed` |
| `manual-seed` | `(seed)` | Seed libtorch's generators, the CPU's and every CUDA device's |
| `fill-uniform!` | `(t g [antithetic])` | Fill floating `t` with the uniforms `random:uniform-vector!` would draw from the std.random generator `g`; returns `t` |
| `fill-normal!` | `(t g [antithetic] [inverse \| ziggurat])` | The same with normals: the streams of a vector Monte Carlo, on the tensor's device |
| `arange` | `(start end step [dtype])` | Range tensor |
| `linspace` | `(start end n)` | Evenly spaced points |
| `fact-table->tensor` | `(ft col-idxs)` | Convert live fact-table rows and selected columns to a tensor of the default dtype |
| `from-list` | `(list [dtype])` | Flat list of numbers or booleans → 1-D tensor |

### Dtypes

A dtype is a symbol: `float32`, `float64`, `float16`, `bfloat16`, `int64`, `int32`, `int16`, `int8`, `uint8` or `bool`. Floating constructors and new modules (`linear`) use the default dtype, which is `float32`, as in PyTorch: consumer GPUs run float64 at a small fraction of float32's rate, and PyTorch's checkpoints and `state_dict`s are float32. Code that wants Eta's own precision gives `'float64` to a constructor, or sets it once with `(set-default-dtype! 'float64)` (the default before 0.5.0); the setting is process-wide, so it applies to every actor.

| Function | Signature | Description |
|----------|-----------|-------------|
| `dtype` | `(t)` | Dtype of a tensor, as a symbol |
| `to-dtype` | `(t dtype)` | Convert to another dtype |
| `default-dtype` | `()` | The current default floating dtype |
| `set-default-dtype!` | `(dtype)` | Set the default to `float32` or `float64` |

### Errors

An error raised inside libtorch (a shape mismatch, an operation a dtype does not support, a file that cannot be read) is a runtime error, caught with `(catch 'runtime.error ...)`. Its message starts with the primitive's name: `torch/matmul: mat1 and mat2 shapes cannot be multiplied (2x3 and 2x3)`.

### Arithmetic

| Function | Description |
|----------|-------------|
| `t+`, `t-`, `t*`, `t/` | Element-wise arithmetic; either argument may be a number, e.g. `(t* x 2.0)`. A number keeps the tensor's dtype, except a flonum with an integer tensor, which gives the default dtype |
| `tpow`, `tsquare` | Power, square |
| `tremainder`, `floor-divide` | Python's `%` and `//`: remainder with the sign of the divisor, quotient rounded toward negative infinity |
| `matmul` | Matrix multiplication |
| `dot` | Dot product (flattened) |
| `bmm` | Batched matrix product, `(b n m)` by `(b m p)` gives `(b n p)` |

### Comparison, Logical and Bitwise

Either argument may be a number. Comparisons and logical operators give `bool` tensors.

| Function | Signature | Description |
|----------|-----------|-------------|
| `t=`, `t<`, `t<=`, `t>`, `t>=` | `(a b)` | Element-wise comparison |
| `logical-and`, `logical-or` / `logical-not` | `(a b)` / `(a)` | Logical operators; nonzero is true |
| `bit-and`, `bit-or`, `bit-xor` | `(a b)` | Bitwise operators on integer or `bool` tensors |
| `shift-left`, `shift-right` | `(a n)` | Shifts on integer tensors; `shift-right` keeps the sign |
| `where` | `(condition a b)` | `a` where the `bool` tensor `condition` is true, else `b`; tensors or numbers |
| `tclamp` | `(t min max)` | Limit to [`min`, `max`]; each bound a number, tensor or `#f`, at least one given |

### Linear Algebra and Sampling

| Function | Signature | Description |
|----------|-----------|-------------|
| `cholesky` | `(cov)` | Cholesky factor of a square SPD covariance matrix |
| `matrix-exp` | `(t)` | Matrix exponential of a square matrix tensor |
| `mvnormal` | `(mean cov)` | Draw one sample from `N(mean, cov)` |

### Unary Operations

| Function | Description |
|----------|-------------|
| `neg`, `tabs` | Negation, absolute value |
| `texp`, `tlog`, `tsqrt` | exp, log, √ |
| `relu`, `sigmoid`, `ttanh` | Activation functions |
| `softmax` | `(t dim)` — softmax along dimension |

### Shape Operations

| Function | Signature | Description |
|----------|-----------|-------------|
| `shape` | `(t)` | Shape as a list of fixnums |
| `reshape` | `(t shape)` | Reshape tensor |
| `transpose` | `(t d0 d1)` | Swap two dimensions |
| `squeeze` / `unsqueeze` | `(t [dim])` | Remove / add size-1 dimension |
| `cat` | `(tensor-list dim)` | Concatenate along dimension |
| `stack` | `(tensor-list dim)` | Join equal-shaped tensors along a new dimension |
| `narrow` | `(t dim start length)` | View of `length` entries of `dim` from `start` |
| `tflatten` | `(t [start-dim [end-dim]])` | Merge dimensions into one (all by default) |
| `expand` | `(t shape)` | View repeating size-1 dimensions; `-1` keeps a dimension |
| `contiguous` | `(t)` | Contiguous copy of a strided view (or `t` itself) |

### Indexing

Index tensors are `int64` or `int32`; a mask is a `bool` tensor.

| Function | Signature | Description |
|----------|-----------|-------------|
| `index-select` | `(t dim index)` | Entries of `dim` at the 1-D `index` |
| `gather` | `(t dim index)` | Pick along `dim` by `index`, shaped like the result |
| `index` | `(t i)` | `t[i]` on dimension 0; `i` an index or `bool` tensor |
| `masked-select` | `(t mask)` | Elements where `mask` is true, as a 1-D tensor |

### Reductions

| Function | Description |
|----------|-------------|
| `column-l2-norm` / `torch:column-l2-norm` | `(t axis)` — L2 norm along the selected axis |
| `tsum`, `mean` | Sum, mean of all elements |
| `tmax`, `tmin` | Maximum, minimum |
| `argmax`, `argmin` | Index of max / min |
| `cumsum` | `(t dim)` — running sums along `dim` |
| `tany`, `tall` | `(t [dim])` — any / all elements nonzero, whole tensor or along `dim` |

### Conversion

| Function | Description |
|----------|-------------|
| `item` | One-element tensor → Eta value: fixnum for integer dtypes, boolean for `bool`, flonum otherwise |
| `to-list` | Tensor → flat Eta list, elements converted as by `item` |
| `numel` | Number of elements |

### Autograd

| Function | Description |
|----------|-------------|
| `requires-grad!` | `(t flag)` — enable/disable gradient tracking |
| `requires-grad?` | `(t)` — query gradient tracking |
| `detach` | `(t)` — detach from computation graph |
| `backward` | `(t)` — run backpropagation |
| `grad` | `(t)` — read accumulated gradient |
| `zero-grad!` | `(t)` — reset gradient to zero |
| `parameter` | `(t)` — a leaf that requires grad, sharing `t`'s storage |
| `grad-enabled?` | `()` — whether operations record a graph, in this actor |
| `with-no-grad` | `(thunk)` — call `thunk` without recording a graph |

### In-place Updates

Each changes its tensor and returns it, without recording a graph, so it may change a parameter.

| Function | Description |
|----------|-------------|
| `clamp!` | `(t min max)` — as `tclamp`, in place |
| `copy!` | `(t source)` — `source`'s values, same shape |
| `add!` | `(t x [alpha])` — `t + alpha * x` |
| `mul!` | `(t x)` — `t * x` |
| `fill!` / `zero!` | `(t x)` / `(t)` |
| `normal!` / `uniform!` | `(t [mean [std]] [g])` / `(t [low [high]] [g])` — draws from the `manual-seed` generator, or from the std.random generator `g` |

### Neural Network Layers

| Function | Description |
|----------|-------------|
| `linear` | `(in out)` — fully connected layer |
| `sequential` | `(layer ...)` — stack layers |
| `relu-layer` | `()` — ReLU activation module |
| `sigmoid-layer` | `()` — Sigmoid activation module |
| `dropout` | `(rate)` — dropout regularisation |
| `embedding-bag` | `(weight indices offsets mode)` — per bag, the `'sum`, `'mean` or `'max` of the rows `indices` pick |
| `forward` | `(module tensor)` — forward pass |
| `parameters` | `(module)` — list of parameter tensors |
| `named-parameters` | `(module)` — association list of name (symbol) to parameter |
| `load-parameters!` | `(module saved)` — copy each parameter from the tensor of the same name |
| `train!` / `eval!` | `(module)` — set training / evaluation mode |

### Serialization

| Function | Description |
|----------|-------------|
| `tensor-save` | `(t path)` — save tensor to file |
| `tensor-load` | `(path)` — load tensor from file |
| `tensor-from-file` | `(path byte-offset rows row-bytes)` — `uint8` tensor of the file's bytes, one read, pinned when CUDA is present |
| `tensor-from-bytevector` | `(bv dtype shape)` — a bytevector's bytes as a tensor |
| `view-dtype` | `(t dtype)` — the same bytes read as `dtype`, no copy |
| `save-tensors` | `(alist path)` — named tensors, in PyTorch's `torch.save` format for a dict |
| `load-tensors` | `(path)` — what `save-tensors` wrote, or a PyTorch `state_dict`, as an association list |
| `tensor-print` | `(t)` — display tensor to stdout |

A checkpoint is the parameters and the optimizer's state; resuming builds
the same model and optimizer, then loads both:

```scheme
(save-tensors (named-parameters model) "model.pt")
(optim-save opt "opt.pt")

(load-parameters! model (load-tensors "model.pt"))
(optim-load! opt "opt.pt")
```

Binary records come in with one read and are split into fields as views:

```scheme
;; 1024 records of 12 bytes: a float64 price, then an int32 quantity
(let* ((raw (tensor-from-file "trades.bin" 0 1024 12))
       (price (view-dtype (contiguous (narrow raw 1 0 8)) 'float64))
       (qty (view-dtype (contiguous (narrow raw 1 8 4)) 'int32)))
  (to-device price "cuda" 'non-blocking))
```

---

## Building with Torch Support

### CMake Options

```bash
cmake -B build                                       # CPU-only (auto-downloads libtorch)
cmake -B build -DETA_TORCH_BACKEND=cu126             # build against CUDA 12.6 libtorch
```

| Option | Default | Description |
|--------|---------|-------------|
| `ETA_TORCH_BACKEND` | `cpu` | libtorch variant: `cpu`, `cu126`, `cu128`, or `cu130` |
| `ETA_LIBTORCH_VER` | `2.11.0` | libtorch version to download; the installers offer a CUDA build of the same version (their `TorchVersion` / `TORCH_VERSION`, which `build-release` checks against this) |

Releases need no CUDA build: the one torch sidecar, built against the CPU
libtorch, runs on the CUDA libtorch of the same version.

libtorch is downloaded automatically if not found by `find_package(Torch)`.
The build system fetches the official pre-built archive from
`download.pytorch.org`.  The download is cached in the build directory so
re-configures do not re-download.

### Manual libtorch

If you prefer to manage libtorch yourself:

```bash
cmake -B build -DTorch_DIR=/path/to/libtorch/share/cmake/Torch
```

---

## Test Suite

The `cookbook/tests/torch/` directory contains an integration
test suite that exercises every `std.torch` primitive through the full Eta
pipeline (lex → parse → expand → link → emit → execute).  Each file is a
standalone module that uses the `std.test` framework and prints a
pass/fail summary.

| File | Coverage |
|------|----------|
| [`tensor_creation.eta`](../../../cookbook/tests/torch/tensor_creation.eta) | `tensor`, `ones`, `zeros`, `randn`, `arange`, `linspace`, `from-list`, `tensor?` |
| [`arithmetic.eta`](../../../cookbook/tests/torch/arithmetic.eta) | `t+`, `t-`, `t*`, `t/`, `matmul`, `dot`, `neg`, `tabs`, `texp`, `tlog`, `tsqrt`, `relu`, `sigmoid`, `ttanh`, `softmax` |
| [`shape_ops.eta`](../../../cookbook/tests/torch/shape_ops.eta) | `shape`, `reshape`, `transpose`, `squeeze`, `unsqueeze`, `cat`, `numel` |
| [`reductions.eta`](../../../cookbook/tests/torch/reductions.eta) | `tsum`, `mean`, `tmax`, `tmin`, `argmax`, `argmin` |
| [`autograd.eta`](../../../cookbook/tests/torch/autograd.eta) | `requires-grad!`, `requires-grad?`, `backward`, `grad`, `zero-grad!`, `detach` |
| [`nn_layers.eta`](../../../cookbook/tests/torch/nn_layers.eta) | `linear`, `sequential`, `relu-layer`, `sigmoid-layer`, `dropout`, `forward`, `parameters`, `module?`, `train!`, `eval!` |
| [`loss_functions.eta`](../../../cookbook/tests/torch/loss_functions.eta) | `mse-loss`, `l1-loss` |
| [`optimizers.eta`](../../../cookbook/tests/torch/optimizers.eta) | `sgd`, `adam`, `step!`, `optim-zero-grad!`, `optimizer?` |
| [`device_info.eta`](../../../cookbook/tests/torch/device_info.eta) | `gpu-available?`, `gpu-count`, `device`, `to-device`, `to-cpu` |
| [`training.eta`](../../../cookbook/tests/torch/training.eta) | `train-step!`, SGD/Adam convergence, sequential network training |

The stdlib test suite also includes [`stdlib/tests/torch.test.eta`](../../../stdlib/tests/torch.test.eta),
which validates `cholesky` and `mvnormal` via the Eta test runner.

### Running the tests

Run all torch tests at once:

```bash
# All tests (Linux / macOS)
for f in cookbook/tests/torch/*.eta; do echo "── $f"; etai "$f"; done

# All tests (Windows PowerShell)
Get-ChildItem cookbook\tests\torch\*.eta | ForEach-Object { Write-Host "── $_"; etai $_ }
```

Run a single test file:

```bash
etai cookbook/tests/torch/tensor_creation.eta
```

The C++ unit tests in `eta/qa/test/src/torch_tests.cpp` mirror these Eta tests
at the primitive level, verifying heap lifecycle, GC behavior, error paths,
and end-to-end training convergence directly against the C++ API.

```bash
# Run C++ torch tests
ctest --test-dir build -R torch
```

---

## Implementation Notes

The integration is structured as three layers:

1. **`stdlib/native/torch/`** — the `eta-torch` sidecar, built on a C++
   header-only library
   ([`torch_primitives.h`](../../../stdlib/native/torch/src/eta/torch/torch_primitives.h))
   that registers about 140 builtins with the VM's `BuiltinEnvironment`.
   Which libtorch it runs on is decided before it loads
   ([`libtorch_runtime.h`](../../../eta/core/src/eta/native/libtorch_runtime.h)).

2. **`stdlib/std/torch.eta`** — Eta wrapper module that re-exports the
   builtins under clean names (`t+`, `matmul`, `forward`, etc.) and
   provides the `train-step!` helper.

3. **`cookbook/ml/torch.eta`** — End-to-end example covering tensor creation,
   autograd, network construction, and training with both SGD and Adam.
   **`cookbook/ml/sparse-net.eta`** trains a sparse-input net (embedding
   bag, per-bucket layers, CReLU) with a checkpoint and resume, and
   **`cookbook/numerics/mc-pricer.eta`** prices an option on tensors with
   std.random paths and pathwise greeks checked against std.aad.

4. **`cookbook/tests/torch/`** — 10-file integration test suite covering
   every exported function in `std.torch`.

The C++ primitives handle type marshalling between NaN-boxed `LispVal`
values and libtorch's `torch::Tensor` / `torch::nn::Module` /
`torch::optim::Optimizer` types through three dedicated heap object kinds
(`TensorPtr`, `NNModulePtr`, `OptimizerPtr`), each with a destructor that
runs when the GC collects the wrapper.

