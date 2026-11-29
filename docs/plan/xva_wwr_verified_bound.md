# Verified Wrong-Way-Risk Bounds — Eta Computes, Lean Checks

[Back to plans index](./) · related: [XVA WWR v2](xva_wwr2.md) ·
[HiGHS package](HiGHS_package_plan.md) ·
[Causal xVA demo](../featured/xva-wwr.md)

---

## 1. Scope and Goals

The existing WWR work quantifies wrong-way risk **under an assumed
dependence model**: a Gaussian copula with correlation ρ (v2 plan) or an
asserted SCM (causal demo, see its CAUTION block). This plan delivers the
assumption-free complement:

> For this netting set, **no joint law of exposure and default** that is
> consistent with the simulated exposure marginals and the CDS-implied
> default probabilities can produce a CVA above **U** or below **L** —
> and that statement is a **machine-checked Lean theorem**.

Eta does the numerical work (exposure paths, hazard curve, dual
optimisation, certificate). Lean checks the certificate. Eta is **not**
in the trusted base for the inequality; Lean's kernel is.

### Goals

1. A path-level exposure generator for one netting set producing an
   `N × J` matrix of positive discounted exposures.
2. Default-bucket probabilities from the per-CP hazard curve.
3. An Eta dual solver producing an **upper** and **lower** worst-case
   CVA certificate (no external LP solver required).
4. A small Lean 4 + Mathlib library with the **general** bound lemmas
   (proved once, by hand).
5. An Eta emitter that writes a per-run Lean file (data + instance
   theorem), invokes `lake build` via `std.process`, and reports
   pass/fail.
6. A **dependence-budget** variant: worst case given a cap on the
   (discrete) Spearman correlation between exposure and default time,
   yielding a verified *envelope* to plot against the Gaussian-copula
   CVA curve.
7. A report (console + optional `std.ui` chart) showing
   `L ≤ CVA_indep, CVA_copula(ρ) ≤ U` with the Lean check status.

### Non-Goals

- Verifying the exposure simulation, pricing, netting or collateral
  logic. Lean certifies the bound **given the emitted matrix and
  marginals**; see §7 (trust boundary).
- Continuous (non-discretised) marginals.
- Entropy/KL-penalised bounds (convex, not linear — phase 2 idea, §10).
- Embedding Lean as a native sidecar package. A subprocess is sufficient
  for an offline certificate check; revisit only if a search loop needs
  many round trips.
- Proving strong duality (that `U` is attained) in Lean — tightness is
  reported numerically via the primal/dual gap.
- Regulatory capital (SA-CVA / BA-CVA).

---

## 2. Mathematics

### 2.1 Discretisation

| Symbol | Meaning |
|---|---|
| `n = 1..N` | exposure paths, weight `aₙ = 1/N` |
| `j = 1..J` | default buckets `(t_{j-1}, t_j]` |
| `j = J+1` | "survives past horizon" bucket |
| `pⱼ` | `S(t_{j-1}) − S(t_j)` for `j ≤ J`; `p_{J+1} = S(t_J)` |
| `cₙⱼ` | `LGD · D(tⱼ) · Eₙ⁺(tⱼ)` for `j ≤ J`; `c_{n,J+1} = 0` |
| `π` | coupling: `πₙⱼ ≥ 0`, `Σⱼ πₙⱼ = aₙ`, `Σₙ πₙⱼ = pⱼ` |
| `CVA(π)` | `Σₙⱼ πₙⱼ cₙⱼ` |
| `CVA_indep` | `Σₙⱼ aₙ pⱼ cₙⱼ` (the no-WWR number) |

Exposure is sampled at the bucket end `tⱼ` (same convention as
`cva-curve` in `cookbook/xva-wwr/xva.eta`; document it if that changes).

### 2.2 Upper bound (weak duality)

For **any** `v ∈ ℚ^{J+1}`, define `uₙ(v) = maxⱼ (cₙⱼ − vⱼ)`. Then for
every coupling `π`:

```
CVA(π) ≤ U(v) := Σₙ aₙ uₙ(v) + Σⱼ pⱼ vⱼ
```

Proof: `cₙⱼ ≤ uₙ + vⱼ` by definition of the max; multiply by `πₙⱼ ≥ 0`,
sum, and use the two marginal constraints.

Key design point: because `u` is *defined* as a max, dual feasibility
holds **by construction for every `v`**. There is no per-entry
feasibility check and no rounding repair. Optimising `v` only affects
*tightness*, never *validity*. Any `v` gives a correct theorem.

### 2.3 Lower bound

Symmetrically, with `ℓₙ(w) = minⱼ (cₙⱼ − wⱼ)`:

```
CVA(π) ≥ L(w) := Σₙ aₙ ℓₙ(w) + Σⱼ pⱼ wⱼ
```

### 2.4 Dependence budget

Unconstrained worst cases pair default perfectly with peak exposure and
are usually too extreme to act on. Add `K` linear constraints
`Σₙⱼ πₙⱼ g⁽ᵏ⁾ₙⱼ ≤ κₖ`. With multipliers `λₖ ≥ 0`:

```
CVA(π) ≤ Σₙ aₙ maxⱼ (cₙⱼ − Σₖ λₖ g⁽ᵏ⁾ₙⱼ − vⱼ) + Σⱼ pⱼ vⱼ + Σₖ λₖ κₖ
```

The concrete budget is a **discrete Spearman correlation** between an
exposure score and default time, which is linear in `π`:

- `Rₙ` = mid-rank of path `n` by its exposure score (e.g. time-averaged
  `Eₙ⁺`), scaled to `[0,1]`.
- `Qⱼ` = mid-rank of bucket `j` under `p` (survival bucket is latest).
- `ρ_S(π) = 12 · Σₙⱼ πₙⱼ (Rₙ − ½)(Qⱼ − ½)` (up to the usual discrete
  normalisation; fix the exact constant in PR 2 and test it against a
  brute-force rank correlation on small couplings).
- Wrong-way = high exposure with early default = **negative** `ρ_S`.
  Constrain `−ρ̄ ≤ ρ_S(π) ≤ ρ̄` (two constraints, two multipliers).

Sweeping `ρ̄ ∈ {0.1, …, 1.0}` produces the verified envelope
`[L(ρ̄), U(ρ̄)]`, which is plotted against the Gaussian-copula CVA at
the matching rank correlation.

**Computing the envelope as lines (A3, `wwr-envelope.eta`).** For any
multiplier `μ`, `U(ρ̄) ≤ T(c − μg) + |μ|ρ̄` holds for **every** `ρ̄`, with
`T` the transport bound of §2.2 (any prices). So each `μ` is one Sinkhorn
solve that yields a whole line, valid everywhere, and the envelope is the
lower edge of a handful of lines: valid at every `ρ̄`, not only on a grid,
with no per-`ρ̄` optimisation. Lines are placed at multiples (0.25 … 3) of
the average slope from independence to the unconstrained witness, smallest
first; a side stops at its first overshoot (the witness's `ρ_S` changes
sign). Each solve's witness is an attainable point under the curve.
Measured (CP-17, 150 paths): 6 solves, 3.3 s; `U` runs from $11,337 at
`ρ̄ = 0` to the unconstrained $16,860 by `ρ̄ ≈ 0.37`, while the copula
gives $3,006 (ρ = 0) to $9,776 (ρ = 0.9), all inside. The lower envelope
is flat near $0: with zero drift, default can always avoid exposure.

**Matching rank correlation: measure it, do not convert it.** Place each
copula point at `ρ_S(π_copula)`: the same linear functional evaluated on
the copula's own coupling of the same paths and buckets. The textbook
`ρ_S = (6/π) arcsin(ρ/2)` relates the latent normals, not "exposure score
against default time", so it would not match the constraint.

### 2.5 Financial reading of the certificate

`vⱼ` is the price of default protection for bucket `j`. `uₙ` is a
payment contingent on the exposure path. `(u, v)` is a semi-static
super-hedge of the CVA loss. The optimiser in §4.3 is a
price-adjustment ("auction") iteration: raise `vⱼ` where too many paths
want to default in bucket `j`. Report `v` alongside the bound — it is
the hedge that backs the worst-case charge.

---

## 3. Numeric Representation (the exact-arithmetic question)

Eta has no bignum/rational type (`numeric_value.h`: int64 fixnums +
doubles; overflow promotes silently to float). The design avoids needing
one:

1. **Costs as integers.** Emit `cₙⱼ` in integer minor units (cents):
   `c_hi = ceil(x · (1 + 1e-12)) + 1` for the upper theorem and
   `c_lo = floor(x · (1 − 1e-12)) − 1` for the lower theorem, so float
   noise in computing `x` cannot make the integer matrix optimistic.
   Magnitudes stay well inside int64 (1e10 notional in cents is ~1e12).
2. **Probabilities as integers over a fixed denominator** `D = 10⁹`:
   `Pⱼ ∈ ℕ` with `Σ Pⱼ = D` **exactly** (largest-remainder rounding).
   The theorem is about couplings with marginals `Pⱼ / D`; the gap to the
   float hazard curve is ≤ `(J+1)/D` per bucket and is reported.
3. **Dual prices as integers** `vⱼ` in cents.
4. **No products in Eta.** Eta only computes `uₙ = maxⱼ (cₙⱼ − vⱼ)`
   (subtraction/compare). The bound itself, scaled to an integer
   `B = D·Σₙ uₙ + N·Σⱼ Pⱼ vⱼ` (i.e. `U = B / (N·D)`), is **computed by
   Lean**. Eta also computes it in float for display, never for the proof.
5. **Exactness, by construction.** `integer?` is **not** a guard: it
   returns `#t` for integral floats (`13.0`, even an overflowed `1e+20`).
   The core now has R7RS `exact`, `inexact`, `exact?`, `inexact?` and
   `exact-integer?` (2026-11-29; before that, `number->string` also
   printed floats to 6 significant digits, so a float reaching the emitter
   would have corrupted the certificate silently). The encoder converts
   with `exact` and checks every emitted value with `exact-integer?`.
6. **Magnitudes stay in int64 in Eta.** `Σₙ uₙ ≤ N·max c ≈ 10¹¹` and
   `Σⱼ Pⱼ vⱼ ≤ D·max|v| ≈ 10¹⁷` (since `Σ Pⱼ = D`). Only the scaled
   `B = D·Σuₙ + N·ΣPⱼvⱼ` (up to ~10²⁰) needs big integers, and only Lean
   forms it.

If a bignum/rational package lands later, item 4's restriction can be
dropped, but nothing here depends on it.

---

## 4. Eta Side

The Eta code lives beside the WWR explorer in `demo/risk-workbench/src/wwr/`
(`wwr-bound.eta`, `wwr-bound.test.eta`), and the Lean project in
`demo/risk-workbench/lean/`. It builds on the explorer's model
(`wwr-model.eta`), so bounds are per counterparty, follow macro shocks,
and compare against the CVA the explorer already prices. Keeping it in
one folder keeps the single run command (imports resolve from the
importing file's folder). Nothing is added to CMake or CI by default.

### 4.1 Path-level exposure (`exposure.eta`)

Simulate the explorer's netting set for the selected counterparty:
`V(t) = μt + σW(t)` on the model's monthly grid (J = 60 over 5 years),
with the counterparty's `μ`, `σ` and the current assumptions.

- Uncollateralised: `Eₙ(tⱼ) = Vₙ(tⱼ)⁺`. Under a CSA: the move over the
  margin period of risk above the threshold, `(ΔV_m − H)⁺`, drawn per
  bucket (windows shorter than a month are independent).
- Deterministic pure-Eta random numbers (Park–Miller + Box–Muller,
  `wwr-rng.eta`) so the same seed gives a byte-identical certificate;
  no torch needed for A1.
- Output: the `N × J` matrix of `Eₙ(tⱼ)`. Its column means must match
  the model's closed-form expected exposure (a test).
- The richer IRS/FX book on `cookbook/xva-wwr`'s market model stays a
  later adapter.

### 4.2 Marginals (`marginals.eta`)

- `pⱼ = S(tⱼ₋₁) − S(tⱼ)` with `S(t) = e^{−λt}` and `λ` the model's
  shocked hazard (`shocked-hazard`); `p_{J+1} = S(t_J)`. Integer `Pⱼ`
  per §3 (largest-remainder rounding, `Σ Pⱼ = D` exactly).
- Discount factors `e^{−r tⱼ}` with the model's rate, and LGD `1 − R`
  from the counterparty.

### 4.3 Dual optimiser (`dual.eta`)

Minimise the convex piecewise-linear
`f(v) = (1/N) Σₙ maxⱼ (cₙⱼ − vⱼ) + Σⱼ pⱼ vⱼ` over `J+1` variables:

No external LP solver is needed. The dual has only `J+1` (≈ 61)
variables whatever `N` is, and any `v` gives a valid bound (§2.2), so the
solver affects tightness only. The gap is always reported.

- **Primary: entropic OT (Sinkhorn) in `std.torch`.** The unconstrained
  problem is a transport problem from `N` paths (mass `1/N`) to `J+1`
  buckets (mass `pⱼ`) with gain `cₙⱼ`. Run log-domain Sinkhorn on
  `cₙⱼ / ε` with a decreasing `ε` schedule (ε-scaling), warm-started
  between stages. That is a few hundred `N × (J+1)` reductions, which is
  trivial at 5 000 × 61. Take the bucket potentials as `vⱼ`, round them
  to integer cents, discard the path potentials and **recompute
  `uₙ = maxⱼ(cₙⱼ − vⱼ)` exactly** in integers. Float error in Sinkhorn
  can only widen the gap, never invalidate the bound.
- **Implemented (A2, `demo/risk-workbench/src/wwr/dual.eta`).** The torch
  bindings reduce only whole tensors, but `softmax` takes a dimension, so
  the price update is `v ← v + τ(log meanₙ softmax((C − v)/τ)ₙⱼ − log pⱼ)`
  on costs scaled to [−1, 1], with τ from 1 to 10⁻⁵ (11 stages × 150
  sweeps). Prices are centred on their median afterwards (U is invariant
  to a common shift; centring minimises `Σ|vⱼ|`, the rounding term).
- **Measured** (CP-17, 61 buckets): gap 0.02% at 200 paths, 0.46% at 500
  (~1 s per bound), 1.2% at 1 000 (~4.5 s; 400 sweeps give 0.28% in
  ~12 s). Example at 200 paths: U = $16,871 against an attainable
  $16,868, independent CVA $2,916, L ≈ −$1.66 (attainable $0).
- **Subgradient polish: tried and dropped.** Polyak steps toward the
  witness value did not tighten the bound at all (the target sits below
  the optimum, so the steps overshoot) and cost 5–14 s.
- **Lower bound:** the same routine on `−c`.
- **Primal witness for the gap.** Round the final entropic plan to an
  exactly feasible coupling (rows are exact; over-full columns are scaled
  down and the shortfall restored with a rank-one fill, Altschuler, Weed
  and Rigollet 2017), all in torch. `CVA(π) ≤ sup ≤ U`, so the reported
  gap `U − CVA(π)` bounds the slack.
- **Exact cross-check** on small instances (`N·(J+1) ≲ 2 000`): solve the
  primal LP with `clp:r-maximize` (`std.clpr`) and compare.
- Budget variant: outer loop over `λ ≥ 0` (1–2 dims, golden-section or
  a small grid). The inner problem is the same transport problem with
  cost `cₙⱼ − Σₖ λₖ g⁽ᵏ⁾ₙⱼ`, warm-started from the previous `λ`.
- The report records the solver path (sinkhorn / subgradient / clpr),
  `ε` schedule, iterations and gap.
- **Exact re-check (independent of the solver).** A small checker
  recomputes `uₙ = maxⱼ(cₙⱼ − vⱼ)` from the integer certificate, the two
  int64 sums `Σuₙ` and `ΣPⱼvⱼ` (§3.6), and confirms `Σ Pⱼ = D`. The bound
  is `U = Σuₙ / N + ΣPⱼvⱼ / D`. The UI badge reads *exact-checked* from
  this, and *Lean-checked* once Track B lands.
- **HiGHS (deferred, optional).** Only worth adding if the measured gap
  at target sizes is unacceptable, or for the portfolio-level
  multi-marginal problem (§10). If added: build the transportation LP
  (`optim.highs`, [HiGHS plan §13](HiGHS_package_plan.md)), take `vⱼ`
  from the bucket-row duals and recompute `uₙ` exactly, as above.

### 4.4 Certificate emitter (`emit.eta`)

Writes `lean/EtaCert/Generated/<RunId>.lean`:

```lean
import EtaCert.Bound
namespace EtaCert.Generated.Run20261128

def N : ℕ := 1000
def M : ℕ := 61          -- J + 1
def D : ℕ := 1000000000
def cHi : List (List ℤ) := [ ... ]   -- cents; lists, not arrays (§5)
def P   : List ℕ := [ ... ]          -- sums to D
def v   : List ℤ := [ ... ]
def B   : ℤ := 183421700000000000    -- claimed scaled bound

-- the kernel runs the checker on the data
theorem checked : checkUpper N D cHi P v B = true := by decide

-- any marginals within 1/D of P/D (rounding inside the theorem, §7)
theorem wwr_upper :
    ∀ p π, (∀ j, |p j - (P.get j : ℚ) / D| ≤ 1 / D) →
      IsCoupling (uniform N) p π →
      cva (toQ cHi) π ≤ B / (N * D) + (∑ j, |(v.get j : ℚ)|) / D :=
  upper_of_check checked
```

(The numbers above are placeholders.) Also writes a JSON sidecar with
run id, seed, float CVAs, the gap, the Lean file hash and timings.

### 4.5 Runner (`main.eta`)

`(run-bound-check cp n-paths n-buckets seed)` →
simulate → marginals → dual → emit → `process:spawn "lake" "build" …` →
`process:wait` / `process:exit-code` → report. Lean is **optional at
runtime**: if `lake` is not on `PATH`, emit the files, print the
command to run, and mark the status `unchecked`.

---

## 5. Lean Side

New Lake project `cookbook/xva-wwr-bound/lean/` (package `EtaCert`),
with Lean and Mathlib pinned in `lean-toolchain` / `lake-manifest.json`.

| File | Contents | Effort |
|---|---|---|
| `EtaCert/Coupling.lean` | `IsCoupling a p π` over `Fin N → Fin M → ℚ`; `cva` | small |
| `EtaCert/Bound.lean` | `cva_le_dual` (§2.2) using `Finset.sup'`, `cva_ge_dual` (§2.3) using `Finset.inf'` | ~60 lines |
| `EtaCert/Budget.lean` | `cva_le_dual_budget` (§2.4), `K` constraints with `λ ≥ 0` | ~60 lines |
| `EtaCert/Check.lean` | computable `checkUpper/Lower` over `List`, structurally recursive (kernel-reducible); **one soundness theorem** each: `check … = true → bound`; marginal tolerance `|p − P/D| ≤ 1/D` handled inside | **hardest part**: list ↔ `Finset` sum plumbing, proved once |
| `EtaCert/Examples.lean` | hand-checkable 2×2 and 3×3 instances | small |

Core lemma shape:

```lean
theorem cva_le_dual {N M : ℕ} [NeZero M]
    (c : Fin N → Fin M → ℚ) (a : Fin N → ℚ) (p : Fin M → ℚ) (v : Fin M → ℚ)
    (π : Fin N → Fin M → ℚ) (hπ : IsCoupling a p π) :
    cva c π ≤ ∑ n, a n * (Finset.univ.sup' Finset.univ_nonempty
                             fun j => c n j - v j) + ∑ j, p j * v j
```

Trusted path: instance theorems use kernel evaluation (`decide`, kernel
only). Data is `List` with structurally recursive functions: `Array`
operations are defined by well-founded recursion, which the kernel often
cannot reduce, so `decide` can simply fail on them. If kernel evaluation
is too slow at target sizes, the fallback order is (a) per-chunk lemmas,
then (b) `native_decide`. Option (b) trusts Lean's compiler, so any run
using it is **labelled as such** in the report. Do not use it silently.

**B0 feasibility spike (first Lean step, ~1 day).** Before any library
work: emit synthetic certificates at 200×21, 1 000×61 and 5 000×61, check
them with a minimal `checkUpper`, and record elaboration time, kernel
time and memory. This decides list literals vs packed encodings, chunking,
and whether B2 targets 1 000 paths or a smaller showcase size.

---

## 6. Implementation Plan

Two tracks. **Track A (Eta + UI)** comes first: it computes the bounds
and the envelope, and produces a demo-ready `std.ui` view with every
point marked *unchecked*. **Track B (Lean)** then turns *unchecked* into
✓ / ✗ without changing the UI. Lean is optional at runtime anyway
(§4.5), so nothing in Track A waits on it.

`Compute.lean` stays the riskiest piece (§9). Track B can start in
parallel with A3–A4 if there is capacity; it just doesn't block the demo.

**Prerequisite for Track B:** a Lean toolchain (`elan`, then the pinned
Lean and Mathlib; the Mathlib cache is a multi-GB first download). It is
not installed on the development machine as of 2026-11-29.

**Order** (agreed 2026-11-29): A1 → A2 → A3 → A4, then the B0 spike as
a **decision gate**. If B0 shows small certificates check quickly, do
B1–B2 at a showcase size (e.g. 200×21) for a genuine *Lean-checked*
badge; B3 only if an audience asks for scale or the budget theorem. If
B0 shows trouble, stop: Track A with the exact re-check stands on its
own.

| # | Slice | Deliverable |
|---|---|---|
| A1 | Paths + marginals + encoding | **Done:** `wwr-bound.eta`: paths from the explorer's model (§4.1), bucket probabilities (§4.2), exact integer encoding (§3), Spearman constants fixed |
| A2 | Dual + witness + exact check | **Done:** Sinkhorn (torch), rounded-plan witness, CLP(R) cross-check on small sizes, the exact re-check (§4.3); upper and lower. Default panel size 500 paths (gap ≈ 0.5%, ~1 s per bound) |
| A3 | Budget envelope | **Done:** `wwr-envelope.eta`: the envelope as the lower edge of bound lines (§2.4), filled one solve per step for UI ticks; Gaussian-copula CVA on the same paths, rank correlation measured directly (§8.3) |
| A4 | Report + UI | **Done:** "Model-free bounds" panel (bottom row) and a *Compute model-free bounds* control; 300 paths, one unit of work per tick, restarts when the inputs settle; exact-checked in ~12-16 s for CP-17. Originally: console report; a new panel in the WWR explorer (`demo/risk-workbench`, see [featured](../featured/risk-workbench.md)): copula CVA(ρ) curve inside the `[L, U]` envelope, dual prices `vⱼ` (the super-hedge, §2.5), gap per point, status badge (*unchecked* until B lands), and an ⓘ help file in `demo/risk-workbench/docs/wwr/` |
| B0 | Feasibility spike (gate) | timings at 200×21, 1 000×61, 5 000×61 (§5) |
| B1 | Lean library core | Lake project in `demo/risk-workbench/lean/`, `Coupling`, `Bound` (upper + lower), `Examples` |
| B2 | Emitter + `Check.lean` + runner | end-to-end at the B0-chosen size; negative test (§8.4); UI badge goes live (✓ / ✗) |
| B3 | Budget theorem + scale | `Budget.lean`; measure kernel time at 1 000×61 and 5 000×61; chunking/fallbacks |
| (opt) | HiGHS dual | only if A2's measured gap is unacceptable at target sizes (§4.3) |

---

## 7. Trust Boundary

| Component | Trusted? | Why |
|---|---|---|
| Lean kernel + Mathlib lemmas used | **yes** | the proof checker |
| `EtaCert` general lemmas | checked by Lean | proved once |
| Instance theorem (data + `decide`) | checked by Lean | unless `native_decide` (labelled) |
| Eta dual optimiser | **no** | any `v` gives a valid bound |
| Integer rounding of `c` | **trusted, outside Lean** | conservative ceil/floor with margin (§3) |
| `Pⱼ` rounding | checked by Lean | the theorem holds for any marginals within `1/D` of `Pⱼ/D`, at a cost of `Σ|vⱼ|/D` |
| Exposure simulation, pricing, netting | **outside Lean** | the theorem is conditional on the emitted matrix |

The headline wording in reports must match this table: *"no dependence
assumption, given these exposure scenarios and default probabilities"*.

---

## 8. Testing

1. **Hand instances.** 2×2 and 3×3 problems where the worst coupling is
   computable by hand; Eta bound and Lean theorem must agree exactly.
2. **Tightness.** For `N·(J+1) ≤ 2 000`, `|U_dual − LP_primal| / U ≤
   1e-4` against `clp:r-maximize`.
3. **Sandwich.** `L ≤ CVA_indep ≤ U`, and `L ≤ CVA_copula(ρ) ≤ U` for
   `ρ ∈ {−0.9, …, 0.9}` using a copula sampler that **reuses the same
   exposure paths and marginals**. With budget `ρ̄`, copula points with
   `|ρ_S| ≤ ρ̄` must lie inside `[L(ρ̄), U(ρ̄)]`.
4. **Negative test (the checker really checks).** Emit an instance
   whose claimed bound is 1 cent below the true `B`; `lake build` **must
   fail**. Also flip one `cHi` entry above `u + v` in a hand-built
   certificate that bypasses the max construction; it must fail.
5. **Encoding.** `Σ Pⱼ = D` exactly; every emitted value is an
   integer; the round-trip of the float matrix is within the stated
   margin.
6. **Determinism.** Same seed ⇒ byte-identical `.lean` file (hash in
   the JSON sidecar).
7. **CI.** The Eta tests (1–3, 5, 6) run in the normal `eta test`
   suite. The Lean build plus test 4 runs in a separate **optional**
   job that needs `elan`, so the main build never depends on Lean.

---

## 9. Risks

| Risk | Mitigation |
|---|---|
| Kernel `decide` too slow at 5 000 × 61 | B0 measures it first; chunked lemmas; showcase size as the default; `native_decide` only as a labelled fallback |
| `Array` functions do not reduce in the kernel | Lists with structural recursion throughout (§5) |
| `Check.lean` list↔Finset soundness proof takes longer than estimated | Proved once, not per run; keep data small until it is done; critical path of Track B |
| Large literal arrays make Lean elaboration slow or memory-hungry | Base64/packed `String` literal decoded by a verified-by-`decide` parser, or split across files; measure first |
| Dual not tight, so the gap is large | Gap is reported, not hidden; Sinkhorn with ε-scaling, then subgradient polish; CLP(R) exact check on small sizes; HiGHS only as a deferred option (§4.3) |
| Sinkhorn underflow / slow at small ε | Log-domain updates; stop ε-scaling once the gap stops improving; any `v` is still valid |
| Mathlib API churn (monthly releases) breaks `EtaCert` | Pin the toolchain and Mathlib; bump deliberately with a single PR; library is small (< 300 lines) |
| Silent int→float promotion in Eta corrupts data | Exact conversion by construction and an `exact-integer?` check on every emitted value (§3.5; `integer?` cannot detect it); keep large products out of Eta (§3.6) |
| Spearman normalisation subtleties with ties / discrete marginals | Fix the formula against brute-force rank correlation in PR 2 before using it as a constraint |
| Readers over-read "verified CVA" | Mandatory wording from §7 in every report and chart caption |

---

## 10. Next Steps (out of scope here)

- **KL / entropy budget** (Glasserman–Yang style): convex dual; the
  certificate needs `exp`/`log` inequalities in Lean.
- **Continuous marginals:** piecewise-linear region certificates, as in
  the static super-hedge idea.
- **Prove strong duality** in Lean so `U` is the *exact* worst case.
- **Portfolio level:** many CPs with joint default dependence (multi-
  marginal transport). The LP grows quickly; needs HiGHS.
- **Native Lean package:** only if an Eta-side search loop needs fast
  repeated checks.
- **Exact arithmetic in Eta** (bignum/rational) would simplify §3 and
  unlock certificate work beyond this plan (WZ/Apéry-style identities).

---

## 11. Effort Estimate

| Slice | Effort |
|---|---|
| **Track A** | |
| Paths (explorer model) + marginals + exact encoding | 1.0 d |
| Dual (Sinkhorn + subgradient) + greedy witness + CLP(R) check + exact re-check | 1.5 d |
| Budget sweep + envelope + copula on the same paths | 1.0 d |
| Explorer panel + ⓘ help | 1.0 d |
| *Track A subtotal* | *≈ 4.5 d* |
| **Track B** (after the B0 gate) | |
| B0 feasibility spike | 1.0 d |
| Lean project, `Coupling`, `Bound` (upper/lower), examples | 1.5 d |
| `Check.lean` (soundness, marginal tolerance) | 2.0 d |
| Emitter + runner + negative tests | 1.0 d |
| *B3 (optional): `Budget.lean`, scale, chunking* | *2.0 d* |
| **Total** | **≈ 11 d with B3, ≈ 9 d without** |

---

## 12. Open Questions

1. ~~Reference case?~~ **Decided:** the explorer's selected
   counterparty (its `wwr-model` netting set and hazard).
2. ~~Where does Lean live?~~ **Decided:** in this repo,
   `demo/risk-workbench/lean/`; Lake fetches Mathlib on demand.
3. Is the optional CI job acceptable (Mathlib cache download ~ a few
   GB on first run), or should the Lean check be local-only?
4. ~~Bring HiGHS forward?~~ **Decided: no, deferred.** The dual has
   only `J+1` variables and any `v` is valid (§2.2), so an LP solver only
   tightens the gap. Sinkhorn (`std.torch`) + subgradient + CLP(R) cover
   it with no new native dependency. Revisit only if the measured gap
   at target sizes is unacceptable, or for the portfolio-level problem.
5. ~~Lean before UI?~~ **Decided: UI first** (Track A then Track B, §6).
   The UI shows *exact-checked* (§4.3) until the Lean check lands.
6. ~~Is Lean worth it?~~ **Decided (2026-11-29):** Track A is the
   substance (a model-free bound is a risk number in its own right); Lean
   is positioning for technical audiences. Proceed to Track B only through
   the B0 gate (§6).
