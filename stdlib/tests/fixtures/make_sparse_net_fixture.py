"""Writes sparse-net.pt, the PyTorch reference for torch.test.eta.

A fixed small sparse-input net (embedding bag, a per-bucket layer picked by
indexing, CReLU by clamp, a sigmoid output) in float32: its inputs and
parameters, the output and MSE loss PyTorch computes for them, and the
gradients of the loss. torch.test.eta loads the file with load-tensors and
checks that std.torch gives the same values to 1e-6.

Run once, from the repository root, with any recent PyTorch (CPU is enough):

    python stdlib/tests/fixtures/make_sparse_net_fixture.py

The file is a plain dict of tensors saved by torch.save, the format
save-tensors writes, so loading it also checks that Eta reads PyTorch's files.
"""

import os

import torch
import torch.nn.functional as F

torch.manual_seed(20261225)

FEATURES, HIDDEN, BUCKETS, OUT = 16, 4, 2, 3

# Five samples, each a bag of active features, and the bucket each one uses.
bags = [[0, 3], [5], [1, 7, 12], [9, 2], [15, 4, 8, 11]]
indices = torch.tensor([i for bag in bags for i in bag], dtype=torch.int64)
starts, at = [], 0
for bag in bags:
    starts.append(at)
    at += len(bag)
offsets = torch.tensor(starts, dtype=torch.int64)
buckets = torch.tensor([0, 1, 1, 0, 1], dtype=torch.int64)
target = torch.rand(len(bags))

# Parameters, scaled so that some activations clamp at 0 or 1 and some do not.
embedding = (torch.rand(FEATURES, HIDDEN) * 0.6).requires_grad_()
bucket_weight = (torch.randn(BUCKETS, HIDDEN, OUT) * 0.7).requires_grad_()
bucket_bias = (torch.randn(BUCKETS, OUT) * 0.2 + 0.3).requires_grad_()
out = torch.randn(OUT).requires_grad_()


def forward(embedding, bucket_weight, bucket_bias, out):
    h = F.embedding_bag(indices, embedding, offsets, mode="sum").clamp(0.0, 1.0)
    w = bucket_weight[buckets]                       # [batch, HIDDEN, OUT]
    b = bucket_bias[buckets]                         # [batch, OUT]
    z = (torch.bmm(h.unsqueeze(1), w).reshape(len(bags), OUT) + b).clamp(0.0, 1.0)
    return torch.sigmoid(z @ out)                    # [batch]


y = forward(embedding, bucket_weight, bucket_bias, out)
loss = F.mse_loss(y, target)
loss.backward()

fixture = {
    "indices": indices,
    "offsets": offsets,
    "buckets": buckets,
    "target": target,
    "embedding": embedding.detach(),
    "bucket-weight": bucket_weight.detach(),
    "bucket-bias": bucket_bias.detach(),
    "out": out.detach(),
    "y": y.detach(),
    "loss": loss.detach(),
    "grad-embedding": embedding.grad,
    "grad-bucket-weight": bucket_weight.grad,
    "grad-bucket-bias": bucket_bias.grad,
    "grad-out": out.grad,
}

path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "sparse-net.pt")
torch.save(fixture, path)
print(f"wrote {path} (torch {torch.__version__}), loss {loss.item():.8f}")
