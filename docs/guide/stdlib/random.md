# std.random

[← Stdlib Reference](./README.md) · [Language Guide](../../language_guide.md)

Repeatable random numbers, for simulations that must replay: the same
seed gives the same stream on every machine. The generator is Park and
Miller's "minimal standard" (each state is 16807 times the last, modulo
2^31 - 1), so it is not for secrets.

```scheme
(import std.random)

(define g (random:new 42))
(random:uniform! g)            ;; => 0.000336540...
(random:normal! g)             ;; a standard normal
(random:integer! g 6)          ;; 0 to 5
(define saved (random:state g))
(random:uniform! (random:from-state saved))   ;; what g draws next
```

| Symbol | Description |
| --- | --- |
| `(random:new seed)` | A generator started from an integer seed (any integer, including 0 and negative ones). |
| `(random:uniform! g)` | The next number, uniform on (0, 1): never 0 or 1. |
| `(random:normal! g)` | A standard normal number, by Box-Muller from two uniform draws. |
| `(random:integer! g n)` | A whole number from 0 to `n` - 1, for `n` up to 2^31 - 1. |
| `(random:sign! g)` | +1 or -1, each equally likely. |
| `(random:state g)` | Where the stream is, as an integer, to save. |
| `(random:from-state s)` | A generator that carries on from a saved state. |

A generator is changed by each draw (hence the `!`). Give each actor or
worker its own generator, seeded from the job, so results do not depend on
which worker ran what.

---

**Source:** [`stdlib/std/random.eta`](../../../stdlib/std/random.eta)
