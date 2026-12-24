# std.random

[← Stdlib Reference](./README.md) · [Language Guide](../../language_guide.md)

Random numbers for simulations, which must replay: the same seed gives the
same numbers on every machine. Also quasi-random (Sobol) points, Brownian
bridges, and secure bytes for secrets.

```scheme
(import std.random)

(define g (random:new 42))                 ;; Philox, the default
(random:uniform! g)                        ;; => 0.26182093928386385
(random:normal! g)                         ;; a standard normal
(random:integer! g 6)                      ;; 0 to 5
(random:normal-vector! g 10000 'antithetic) ;; 10000 normals, one native call

(define job (random:new 42 'stream 17))    ;; job 17's own numbers
(define saved (random:state g))            ;; a plain list
(random:uniform! (random:from-state saved)) ;; what g draws next

(define s (random:sobol 2))
(random:sobol-next! s)                     ;; => #(0.5 0.5)
```

## Generators

| Kind | What it is | Use it for |
| --- | --- | --- |
| `'philox` (default) | Philox4x32-10, counter-based | Everything, and many streams: any stream and position in O(1). |
| `'xoshiro` | xoshiro256** | One long stream as fast as possible. Streams are 2^128 draws apart; reaching stream `k` takes `k` jumps. |
| `'minstd` | Park and Miller's minimal standard | Replaying Eta 0.4.7 and before: its uniforms, Box-Muller normals and integers exactly. Period 2^31 - 2. |

Uniform and integer draws are integer arithmetic, so a seed gives the same
numbers on every platform. Normals go through `log` and `exp`, so they agree
across platforms to the last bit of those.

| Symbol | Description |
| --- | --- |
| `(random:new seed [kind] ['stream k])` | A generator from an integer seed (any integer, including 0 and negative ones). Streams of one seed never overlap. |
| `(random:uniform! g)` | Uniform on (0, 1), never 0 or 1: an odd multiple of 2^-53, from one draw of 64 bits. |
| `(random:normal! g [method])` | A standard normal: `norm-inv` of one uniform draw by default, so antithetic and Sobol constructions stay exact; `'ziggurat` is faster. |
| `(random:integer! g n)` | A whole number from 0 to `n` - 1, exactly equally likely (Lemire's method). |
| `(random:sign! g)` | +1 or -1, each equally likely. |
| `(random:uniform-vector! g target ['antithetic])` | Uniform draws in one native call: a new vector when `target` is a length, or `target` filled when it is a vector. `'antithetic` fills the second half with 1 - u. |
| `(random:normal-vector! g target ['antithetic] [method])` | The same for normals; `'antithetic` negates the first half. |
| `(random:integer-vector! g target n)` | The same for whole numbers from 0 to `n` - 1. |
| `(random:split g n)` | `n` new generators that overlap neither one another nor what `g` draws next. Not for `'minstd`. |
| `(random:skip! g n)` | `g`, moved `n` draws ahead: at once for `'philox` and `'minstd`, draw by draw for `'xoshiro`. |
| `(random:state g)` | Where `g` (or a Sobol sequence) is, as a plain list: the kind, then 32-bit integers. Save it, write it to a file or send it to another actor. |
| `(random:from-state s)` | A generator that carries on from a saved state. An integer is a state saved by 0.4.7. |
| `(random:kind x)` | `'philox`, `'xoshiro`, `'minstd`, `'sobol`, or `#f`. |
| `(random:generator? x)` | True for a generator or a Sobol sequence. |

A vector fill gives exactly the numbers the single draws would, in order, and
leaves the generator where they would. `fill-uniform!` and `fill-normal!` in
`std.torch` write the same numbers into a tensor.

A generator is changed by each draw (hence the `!`). Give each actor or
worker its own, made from the job, `(random:new seed 'stream job-id)`, so the
results do not depend on which worker or node ran what.

## Quasi-random points and paths

| Symbol | Description |
| --- | --- |
| `(random:sobol dims ['shift seed \| 'owen seed] ['include-zero])` | A Sobol sequence in up to 3667 dimensions, with the Joe-Kuo direction numbers. It starts at point 1 (`'include-zero`: at the origin). `'shift` applies a random digital shift and `'owen` Owen scrambling (hash-based, Burley 2020): several seeds give independent randomised sequences, for an error estimate. |
| `(random:sobol-next! s)` | The next point, a vector of `dims` numbers. |
| `(random:sobol-vector! s target)` | The next points one after another: `n` points (n x dims numbers) when `target` is `n`, or `target` filled. |
| `(random:brownian-bridge times normals)` | Brownian increments over the increasing positive `times` (from 0), from as many independent normals. The first normal sets the end point, the next the midpoint, and so on by bisection, so with Sobol normals the best dimensions drive the largest scales. |

```scheme
;; A path of four steps on [0, 1] from a scrambled Sobol point
;; (vector-map is in std.collections, norm-inv in std.math)
(define s (random:sobol 4 'owen 1))
(define z (vector-map norm-inv (random:sobol-next! s)))
(random:brownian-bridge (vector 0.25 0.5 0.75 1.0) z)
```

## Secrets

| Symbol | Description |
| --- | --- |
| `(random:secure-bytes n)` | `n` bytes (integers from 0 to 255) from the operating system's secure generator, for ids, keys and tokens. |

Never use a seeded generator for anything secret: anyone with the seed, or
enough of the numbers, can predict the rest.

---

**Source:** [`stdlib/std/random.eta`](../../../stdlib/std/random.eta)
