# Plan: std.torch extensions

Status: proposed, 2026-12-23. Not started.

## Why

`std.torch` (the `eta-torch` sidecar, `stdlib/native/torch`) covers dense nets
built from `nn/linear` and `nn/sequential`, MSE / L1 / cross-entropy and SGD /
Adam over a module. That is enough for the cookbook and the risk workbench,
but not for training a real network outside that mould.

The driving case is tiki's NNUE trainer (`tiki/training`, PyTorch). The plan
for tiki is an Eta app that first runs the existing tools and later trains in
Eta. The second stage needs everything below. Each addition is general (any
sparse-input net, any training loop with schedules and checkpoints), so it is
specified here for std.torch and not for tiki. The tiki port itself is not
part of this plan.

What the tiki trainer uses, for reference (`tiki/training/tiki_nnue`):
`EmbeddingBag` / `F.embedding_bag` over 22528 sparse inputs (at most 32
active), free parameters of any shape (`[32, 32, 32]` per-bucket layers),
`clamp`, `gather`, `bmm`, indexing by a tensor of bucket numbers, `cat`,
`sigmoid`, `pow`, `mean`, integer tensors with `>>`, `&`, `^`, `%`, `where`,
`cumsum`, `any`, boolean mask selection, in-place clamping and copying under
`no_grad`, Adam, a learning-rate schedule, checkpoints with optimiser state,
and fixed-size binary records read straight into tensors. All in float32, on
CUDA.

## Current state (checked 2026-12-23)

- About 80 primitives in `torch_primitives.h` (981 lines).
- Every tensor is float64: the constructors and `list_to_tensor` hard-code
  `kFloat64`, and `tensor_to_list` converts back through double. There is no
  integer or boolean tensor.
- Only 7 primitives catch `c10::Error`. A shape mismatch in `t+`, `matmul`,
  `cat` and the rest escapes the primitive as a C++ exception.
- Binary operators take two tensors; a number is not accepted in place of one.
- `optim/adam` and `optim/sgd` take a module and use its `parameters()`, so a
  tensor made trainable with `requires-grad!` cannot be optimised.
- `torch/save` / `torch/load` handle one tensor. No optimiser state.
- Tensors are Eta heap objects freed when the GC finalises them. The binding
  does not tell the heap how much memory a tensor holds, so a training loop
  making thousands of temporaries per step can fill GPU memory long before the
  Eta heap is under pressure.
- Releases build libtorch with `-TorchBackend cpu` (the default in
  `scripts/build-release.ps1` and `.sh`). CUDA builds exist (`cu126`, `cu128`,
  `cu130`, about 2 GB) but only from source.

## Steps

Each step ships with tests in `stdlib/tests/torch.test.eta` and
`eta/qa/test/src/torch_tests.cpp`, and with rows in `docs/stdlib/torch.md` and
`docs/guide/reference/torch.md`. Names below are the `std.torch` exports; the
primitives keep the `torch/`, `nn/`, `optim/` prefixes.

### Step 1: errors, dtypes, scalars

- One wrapper for every primitive that turns `c10::Error` (and
  `std::exception`) into a `RuntimeError` naming the primitive. Registration
  goes through it, so no primitive can be added without it.
- Dtypes as symbols: `float32`, `float64`, `int64`, `int32`, `int16`, `uint8`,
  `bool`. `(dtype t)`, `(to-dtype t dtype)`, and an optional dtype argument on
  `tensor`, `zeros`, `ones`, `randn`, `arange`, `from-list`.
- `(set-default-dtype! dtype)` for floating constructors and new modules
  (`torch::set_default_dtype`). The default stays float64, so existing code
  and the workbench do not change. Training code sets float32 once.
- `to-list` and `item` return fixnums for integer tensors and booleans for
  bool tensors.
- Every binary operator accepts a number for either argument (broadcast
  scalar).

### Step 2: tensor operations

Element-wise and comparison:

- `clamp` (min and max, either may be `#f`), `tpow`, `square`, `remainder`,
  `floor-divide`.
- `t=`, `t<`, `t<=`, `t>`, `t>=` returning bool tensors.
- `logical-and`, `logical-or`, `logical-not`.
- `bit-and`, `bit-or`, `bit-xor`, `shift-left`, `shift-right` on integer
  tensors.
- `where` (condition, a, b).

Indexing and shape:

- `index-select` (dim, index tensor), `gather` (dim, index tensor),
  `index` (a tensor of indices on dim 0, i.e. `t[i]` with `i` a tensor),
  `masked-select` (bool mask).
- `narrow` (dim, start, length), `contiguous`, `flatten`, `expand`, `stack`,
  `bmm`.
- `cumsum`, `tany` and `tall` (whole tensor or per dim), `randperm`.

### Step 3: sparse inputs, free parameters, optimisers

- `(embedding-bag weight indices offsets mode)`, functional, as
  `F::embedding_bag`: `mode` is `sum`, `mean` or `max`. A module form is not
  needed once free parameters exist.
- `(parameter tensor)`: a leaf tensor with `requires_grad`, for parameters of
  any shape. Initialisers in place: `normal!`, `uniform!`, `fill!`, `zero!`.
- `optim/adam`, `optim/adamw`, `optim/sgd` also accept a list of tensors
  (a module still works). Options as keyword arguments: `betas`, `eps`,
  `weight-decay`, `momentum`.
- `(optim-lr opt)` and `(set-optim-lr! opt lr)`. Schedules (step drops,
  cosine) are then plain Eta in `std.torch` or the app, not native code.

### Step 4: no-grad and in-place updates

- In-place operations that run under `torch::NoGradGuard` inside the
  primitive: `clamp!`, `copy!`, `add!`, `mul!`, plus the initialisers of step
  3. These cover weight clipping after each step.
- `(with-no-grad thunk)` for validation and export. libtorch's grad mode is
  thread-local and an actor may run on more than one scheduler thread, so the
  primitive guard is not enough here: the binding keeps a per-VM flag that
  every primitive reads, constructing the guard for that call. `with-no-grad`
  sets and restores the flag with `dynamic-wind`.

### Step 5: memory pressure

- Each tensor reports its storage size to the heap when it is boxed, and the
  finaliser subtracts it, so the GC runs on tensor memory as well as Eta
  objects. Device memory counts separately from host memory, with its own
  threshold.
- `(tensor-free! t)` releases a tensor's storage at once (later use is an
  error), for loops that want to be explicit.
- Measure first: a loop of 10,000 steps of a 3-layer net on CUDA, peak device
  memory before and after. The step is done when peak memory is flat.

### Step 6: binary data in, checkpoints out

- `(tensor-from-file path byte-offset rows row-bytes)` returns a `uint8`
  tensor `[rows, row-bytes]`, read with one `pread`/`ReadFile` into pinned
  host memory when CUDA is present. `(view-dtype t dtype)` reinterprets the
  bytes of a contiguous tensor (as `Tensor::view(dtype)`), so a record's
  fields come out as `narrow` + `contiguous` + `view-dtype`.
  `(to-device t device #:non-blocking #t)` for the copy.
- `(tensor-from-bytevector bv dtype shape)` for data already in Eta.
- `(save-tensors alist path)` and `(load-tensors path)`: named tensors in one
  file (`torch::serialize::OutputArchive`). `(optim-save opt path)` and
  `(optim-load! opt path)` for optimiser state. Together these make a resumable
  checkpoint.
- Importing PyTorch checkpoints: try `torch::pickle_load` on a `state_dict`
  saved by Python. If that does not read the zip format reliably, document a
  one-off Python script that writes `save-tensors`' format. Optimiser state is
  not imported; a port starts from imported weights with a new optimiser.

### Step 7: CUDA builds

- Decide how a CUDA libtorch reaches users without the 2 GB in every release.
  Proposal: the release keeps the CPU sidecar; a second artifact per platform
  (`eta-torch-cu128`) is published beside it, and `eta.toml` gets a way to
  name the variant (for example `[native] variant = "cu128"`, picked by an
  environment variable or `eta.toml` of the app). Needs a change in the
  package loader, so it is its own decision.
- `(cuda-synchronize)` for timing, `(cuda-memory)` (allocated and reserved
  bytes) for the app's display, and `manual-seed` seeding CUDA too.
- Built and tested on Windows (MSVC) and Linux (Clang).

### Step 8: proof

- A cookbook example, `cookbook/ml/sparse-net.eta`: a small sparse-input net
  (embedding-bag, a per-bucket layer picked by `index`, CReLU by `clamp`)
  trained on generated data on CPU and, when present, CUDA, with a checkpoint
  and resume. It uses every step above.
- A fixture test: a fixed small net's forward value and gradients, computed by
  PyTorch once and stored in `stdlib/tests/fixtures/`, matched to 1e-6 in
  float32.
- Speed check: steps per second of the example against the same net in
  PyTorch, same device and batch size. The aim is within 10%; at batch sizes
  of 16k the per-primitive call cost should not matter, so a larger gap is a
  bug to find (copies, sync points, dtype conversions).

## Order and size

1 and 2 are mechanical and unblock everything. 3, 4 and 5 are what a training
loop needs. 6 is I/O. 7 needs a packaging decision and can run in parallel
with 3-6 on a local CUDA build. 8 closes it. Roughly 60-80 new primitives,
most a few lines each over libtorch.

## Out of scope

Mixed precision and autocast, multi-GPU, `torch.compile`, custom CUDA kernels,
new module types beyond what free parameters make unnecessary, and the tiki
trainer port itself.

## Open questions

- Should the default dtype become float32 in a later minor release, with
  float64 opt-in?
- Can tensors be sent between actors (a reader actor filling the next buffer
  while another trains)? If not, the reader sends file ranges or bytevectors
  and the trainer makes the tensors; `tensor-from-file` is a single read, so
  this may not matter.
- CUDA variant selection (step 7): environment variable, app `eta.toml`, or
  both.
