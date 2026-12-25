"""Training steps per second of the sparse-input net of torch-sparse-net.eta,
in PyTorch, for the comparison step 14 of docs/plan/numerics_torch_plan.md asks for.

    python eta/qa/bench/eta/torch_sparse_net.py

The same net, sizes, optimiser and loop as torch-sparse-net.eta: float32, on
CUDA when PyTorch has it, else the CPU. Compare on the same device.
"""

import time

import torch
import torch.nn.functional as F

FEATURES, ACTIVE, HIDDEN, BUCKETS, OUTPUTS = 4096, 32, 64, 8, 32
BATCH, WARM_UP, MEASURED = 16384, 5, 50

device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
torch.manual_seed(1)


def parameter(t):
    return t.to(device).requires_grad_()


embedding = parameter(torch.randn(FEATURES, HIDDEN) * 0.01 + 0.8 / ACTIVE)
bucket_weight = parameter(torch.randn(BUCKETS, HIDDEN, OUTPUTS) / HIDDEN)
bucket_bias = parameter(torch.full((BUCKETS, OUTPUTS), 0.25))
out = parameter(torch.randn(OUTPUTS))

indices = torch.randint(0, FEATURES, (BATCH * ACTIVE,), device=device)
offsets = torch.arange(0, BATCH * ACTIVE, ACTIVE, device=device)
bucket = torch.randint(0, BUCKETS, (BATCH,), device=device)
target = torch.rand(BATCH, device=device)


def net_forward():
    h = F.embedding_bag(indices, embedding, offsets, mode="sum").clamp(0.0, 1.0)
    w = bucket_weight[bucket]
    b = bucket_bias[bucket]
    z = (torch.bmm(h.unsqueeze(1), w).reshape(b.shape) + b).clamp(0.0, 1.0)
    return torch.sigmoid(z @ out)


opt = torch.optim.Adam([embedding, bucket_weight, bucket_bias, out], lr=0.001)


def train_steps(n):
    for _ in range(n):
        opt.zero_grad()
        F.mse_loss(net_forward(), target).backward()
        opt.step()


def synchronize():
    if device.type == "cuda":
        torch.cuda.synchronize()


train_steps(WARM_UP)
synchronize()
start = time.perf_counter()
train_steps(MEASURED)
synchronize()
seconds = time.perf_counter() - start
print(f"PyTorch {torch.__version__}, {device}, batch {BATCH}: {MEASURED / seconds:.1f} steps per second")
