---
title: "Cookbook — ML / Torch"
---

# ML / Torch

Machine learning examples using Eta's `std.torch` (libtorch), which is part
of every Eta build. They run on the default device: the GPU when the installer
has added the CUDA libtorch on a machine with an NVIDIA driver, else the CPU
(see [Device Management](../guide/reference/torch.md#device-management-gpu)).

> Gradient boosting with LightGBM (`ml.lightgbm`) is the `eta-lightgbm`
> package in [eta-packages](https://github.com/lewismj/eta-packages): add it
> to a project as a git dependency. Its example and guide are in that repo
> (`ml/lightgbm/examples/lightgbm.eta`, `docs/lightgbm.md`).

**Run with:**
```bash
etai cookbook/ml/torch.eta
etai cookbook/ml/sparse-net.eta
```

---

## Contents

- [Tensor Computing & Neural Networks](#tensor-computing--neural-networks)
- [A Sparse-Input Net, Checkpointed and Resumed](#a-sparse-input-net-checkpointed-and-resumed)

---

## Tensor Computing & Neural Networks

`cookbook/ml/torch.eta` · [source](https://github.com/lewismj/eta/blob/main/cookbook/ml/torch.eta)

Demonstrates Eta's libtorch integration: tensor creation, arithmetic,
autograd, neural-network layers, optimisers, and a complete training loop
that fits `y = 2x + 1` via gradient descent.

### Tensor Creation & Arithmetic

```scheme
(module torch-example
  (import std.core std.io std.torch)
  (begin

    ;; Create tensors (float32 unless a dtype is given)
    (define a (ones '(3)))
    (define b (ones '(3)))
    (tensor-print (t+ a b))          ; [2, 2, 2]
    (tensor-print (t* a 3.0))        ; [3, 3, 3]

    ;; From a list
    (define v (from-list '(1.0 2.0 3.0 4.0 5.0)))
    (tensor-print v)
    (println (item (tsum v)))        ; => 15.0

    ;; Shape operations
    (define m (reshape (arange 0 9 1) '(3 3)))
    (tensor-print (reshape m '(9)))  ; flat view
    (tensor-print (transpose m 0 1)) ; 3x3 transpose
  ))
```

### Autograd

```scheme
    ;; #t: the tensor requires grad
    (define x (tensor '(1.0 2.0 3.0) #t))
    (define y (tsum (t* x x)))       ; y = sum(x^2)
    (backward y)
    (tensor-print (grad x))          ; dy/dx = 2x => [2, 4, 6]
```

### Neural Network Layers

```scheme
    ;; linear: y = xW' + b, for a batch of rows
    (define layer (linear 3 2))
    (define x     (reshape (from-list '(1.0 0.5 -1.0)) '(1 3)))
    (tensor-print (forward layer x))

    ;; sequential: chain layers
    (define net (sequential (linear 3 8) (relu-layer) (linear 8 1)))
    (tensor-print (forward net x))
```

### Complete Training Loop — Fit y = 2x + 1

```scheme
    ;; 100 samples of y = 2x + 1
    (define X (reshape (linspace 0.0 1.0 100) '(100 1)))
    (define Y (t+ (t* X 2.0) 1.0))

    (define model (linear 1 1))
    (define opt (adam (parameters model) 0.05))

    (let loop ((epoch 0))
      (when (< epoch 300)
        (let ((loss (train-step! model opt mse-loss X Y)))
          (when (= (modulo epoch 100) 0)
            (display "epoch ") (display epoch)
            (display "  loss = ") (println loss)))
        (loop (+ epoch 1))))

    ;; Learned parameters: weight ~ 2.0, bias ~ 1.0
    (for-each (lambda (entry) (display (car entry)) (display " = ") (tensor-print (cdr entry)))
              (named-parameters model))
```

### Loss Functions & Optimisers

```scheme
    (define pred   (from-list '(0.1 0.9 0.3)))
    (define target (from-list '(0.0 1.0 0.0)))
    (println (item (mse-loss pred target)))
    (println (item (l1-loss pred target)))

    ;; Over a module, or a list of tensors that require grad;
    ;; options as an association list
    (define sgd-opt  (sgd  (parameters model) 0.01 '((momentum . 0.9))))
    (define adam-opt (adam (parameters model) 0.001))
```

### Devices

```scheme
    (println (gpu-available?))       ; => #t when CUDA started
    (println (gpu-count))            ; number of CUDA devices
    (println (default-device))       ; "cuda:0" or "cpu": where new tensors go
    (when (gpu-available?)
      (println (cuda-memory)))       ; allocated, peak-allocated, reserved, free, total
```

---

## A Sparse-Input Net, Checkpointed and Resumed

`cookbook/ml/sparse-net.eta` · [source](https://github.com/lewismj/eta/blob/main/cookbook/ml/sparse-net.eta)

The shape of an NNUE-style evaluator. Each sample is a bag of a few active
features out of many, summed by `embedding-bag`; a bucket number per sample
picks one of several small layers (`index` into a stack of weights, applied
with `bmm`); CReLU is `tclamp` to [0, 1]. The net learns to imitate a
"teacher" net of the same shape.

It uses what a real training loop needs: free parameters drawn from
`std.random` generators (the same numbers on CPU and GPU), integer tensors,
Adam over a list of tensors, a learning-rate drop, weight clipping in place,
`with-no-grad`, and a checkpoint of parameters and optimiser state from
which a second run resumes and ends at the same loss.

```scheme
(defun net-forward (net indices offsets bucket)
  (let* ((h (tclamp (embedding-bag (param net 'embedding) indices offsets 'sum) 0.0 1.0))
         (w (index (param net 'bucket-weight) bucket))
         (b (index (param net 'bucket-bias) bucket))
         (z (tclamp (t+ (reshape (bmm (unsqueeze h 1) w) (shape b)) b) 0.0 1.0)))
    (sigmoid (matmul z (param net 'out)))))

;; A checkpoint, and a run resumed from it
(save-tensors net "params.pt")
(optim-save opt "optim.pt")

(define resumed
  (map (lambda (entry) (cons (car entry) (parameter (to-device (cdr entry) (default-device)))))
       (load-tensors "params.pt")))
(define resumed-opt (adam (map cdr resumed) 0.02))
(optim-load! resumed-opt "optim.pt")
```

The same net at batch 16384 is the speed check against PyTorch,
`eta/qa/bench/eta/torch-sparse-net.eta` and `torch_sparse_net.py` beside it.
