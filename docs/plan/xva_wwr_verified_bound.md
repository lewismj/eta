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
5. **Guard.** The emitter asserts `(integer? x)` on every emitted value,
   so a silent float promotion fails loudly before Lean sees anything.

If a bignum/rational package lands later, item 4's restriction can be
dropped, but nothing here depends on it.

---

## 4. Eta Side

New directory `cookbook/xva-wwr-bound/`. It imports from
`cookbook/xva-wwr/` (`market`, hazard/recovery tables) without modifying
it.

### 4.1 Path-level exposure (`exposure.eta`)

`cookbook/xva-wwr/paths.eta:simulate-paths` returns **one shocked EE
curve per counterparty**. That is not path-level exposure, so it cannot
feed the bound. Add a self-contained generator:

- One netting set: a small book (2–3 IRS + 1 FX forward) for a single
  CP, priced analytically under a 1-factor Hull–White rate and lognormal
  FX, with `std.torch` `randn` for shocks and a fixed seed.
- Output: `N × J` matrix of `Eₙ⁺(tⱼ)` (netted, uncollateralised in v1;
  collateral via MPoR lag is a stretch).
- If the v2 notebook's path simulator (`simulate-paths` macro, xva_wwr2
  §5.4) lands first, add an adapter and retire this generator.

### 4.2 Marginals (`marginals.eta`)

- `pⱼ` from the CP's hazard curve (flat hazard from `market.eta` in v1;
  bootstrapped curve when available), then integer `Pⱼ` per §3.
- Discount factors `D(tⱼ)` from `base-risk-free-rate`, and LGD from
  `recovery-rates`.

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
- **Polish: subgradient.** `∂f/∂vⱼ = pⱼ − (#{n : argmax = j}) / N`,
  starting from the Sinkhorn `v`, with a diminishing step, keeping the
  best `v` seen. This is also the zero-dependency fallback when
  `std.torch` is unavailable (warm-start from the `cₙⱼ` column means).
- **Lower bound:** the same routine on `−c`.
- **Primal witness for the gap.** From the final `v`, build a feasible
  coupling by greedy transport (paths sorted by `cₙⱼ − vⱼ`, filling
  bucket capacities `pⱼ`). `CVA(π_greedy) ≤ sup ≤ U`, so the reported
  gap `U − CVA(π_greedy)` bounds the slack.
- **Exact cross-check** on small instances (`N·(J+1) ≲ 2 000`): solve the
  primal LP with `clp:r-maximize` (`std.clpr`) and compare.
- Budget variant: outer loop over `λ ≥ 0` (1–2 dims, golden-section or
  a small grid). The inner problem is the same transport problem with
  cost `cₙⱼ − Σₖ λₖ g⁽ᵏ⁾ₙⱼ`, warm-started from the previous `λ`.
- The report records the solver path (sinkhorn / subgradient / clpr),
  `ε` schedule, iterations and gap.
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
def cHi : Array (Array ℤ) := #[ ... ]   -- cents
def P   : Array ℕ := #[ ... ]           -- sums to D
def v   : Array ℤ := #[ ... ]

-- the scaled integer bound, evaluated by the kernel
theorem bound_value : scaledUpper cHi P v = 183421700000000000 := by decide

theorem wwr_upper :
    ∀ π, IsCoupling (uniform N) (fun j => (P[j]! : ℚ) / D) π →
      cva (toQ cHi) π ≤ 183421700000000000 / (N * D) :=
  upper_of_dual cHi P v bound_value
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
| `EtaCert/Compute.lean` | computable `scaledUpper/Lower` over `Array ℤ`; lemma that it equals the `Finset` expression scaled by `N·D` | **hardest part**: Array ↔ Finset sum plumbing |
| `EtaCert/Examples.lean` | hand-checkable 2×2 and 3×3 instances | small |

Core lemma shape:

```lean
theorem cva_le_dual {N M : ℕ} [NeZero M]
    (c : Fin N → Fin M → ℚ) (a : Fin N → ℚ) (p : Fin M → ℚ) (v : Fin M → ℚ)
    (π : Fin N → Fin M → ℚ) (hπ : IsCoupling a p π) :
    cva c π ≤ ∑ n, a n * (Finset.univ.sup' Finset.univ_nonempty
                             fun j => c n j - v j) + ∑ j, p j * v j
```

Trusted path: instance theorems use `decide` (kernel evaluation). If
kernel evaluation is too slow at target sizes, the fallback order is
(a) split `scaledUpper` into per-chunk lemmas reduced with `decide`, and
then (b) `native_decide`. Option (b) trusts Lean's compiler, so any run
using it is **labelled as such** in the report. Do not use it silently.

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

| # | Slice | Deliverable |
|---|---|---|
| A1 | Eta exposure + marginals | `exposure.eta`, `marginals.eta`, integer encoding (§3), Spearman constants fixed |
| A2 | Eta dual + witness | `dual.eta`: Sinkhorn (torch) + subgradient polish/fallback, greedy primal, CLP(R) cross-check on small sizes; upper and lower |
| A3 | Budget sweep | λ-loop and `ρ̄` sweep producing the `[L(ρ̄), U(ρ̄)]` envelope; copula CVA on the same paths (§8.3) |
| A4 | Report + UI | console report; a new panel in the WWR explorer (`cookbook/ui/wwr`, see [featured](../featured/wwr-explorer.md)): copula CVA(ρ) curve inside the `[L, U]` envelope, dual prices `vⱼ` (the super-hedge, §2.5), gap per point, status badge (*unchecked* until B lands), and an ⓘ help file in `cookbook/ui/wwr/docs/` |
| B1 | Lean library core | Lake project, `Coupling`, `Bound` (upper + lower), `Examples`; builds in CI job (optional, §8) |
| B2 | Emitter + `Compute.lean` + runner | end-to-end at `N=200, J=20`; negative test (§8.4); UI badge goes live (✓ / ✗) |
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
| `Pⱼ` rounding | **outside Lean** | theorem is about the rounded marginals; the deviation is reported |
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
| Kernel `decide` too slow at 5 000 × 61 | Measure in PR 5; chunked lemmas; ship the 1 000-path size as the default; `native_decide` only as a labelled fallback |
| `Compute.lean` Array↔Finset proof plumbing takes longer than estimated | Start with `List` + `List.sum` and `Fin` lookup; keep data small until the lemma is done; this is the critical path, so start it in PR 1 alongside `Bound.lean` |
| Large literal arrays make Lean elaboration slow or memory-hungry | Base64/packed `String` literal decoded by a verified-by-`decide` parser, or split across files; measure first |
| Dual not tight, so the gap is large | Gap is reported, not hidden; Sinkhorn with ε-scaling, then subgradient polish; CLP(R) exact check on small sizes; HiGHS only as a deferred option (§4.3) |
| Sinkhorn underflow / slow at small ε | Log-domain updates; stop ε-scaling once the gap stops improving; any `v` is still valid |
| Mathlib API churn (monthly releases) breaks `EtaCert` | Pin the toolchain and Mathlib; bump deliberately with a single PR; library is small (< 300 lines) |
| Silent int→float promotion in Eta corrupts data | `integer?` guard on every emitted value (§3.5); keep products out of Eta |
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
| Lean project, `Coupling`, `Bound` (upper/lower), examples | 1.5 d |
| `Compute.lean` (Array↔Finset, scaled integer bound) | 2.0 d |
| `Budget.lean` | 1.0 d |
| Path-level exposure generator + marginals + integer encoding | 1.5 d |
| Dual optimiser (Sinkhorn + subgradient) + greedy witness + CLP(R) cross-check | 1.5 d |
| Emitter + runner + negative tests | 1.0 d |
| Scale measurements, chunking/fallbacks | 1.0 d |
| Report + optional UI envelope chart | 1.0 d |
| Optional CI job for Lean | 0.5 d |
| **Total** | **≈ 11 engineering days** |

---

## 12. Open Questions

1. Which counterparty/netting set is the reference case? The plan
   assumes a synthetic single-CP book in v1.
2. Should Lean live in this repo (`cookbook/xva-wwr-bound/lean/`) or a
   separate repo to keep Mathlib's size out of clones? Lake fetches
   Mathlib on demand, so in-repo costs only the small `EtaCert` sources.
3. Is the optional CI job acceptable (Mathlib cache download ~ a few
   GB on first run), or should the Lean check be local-only?
4. ~~Bring HiGHS forward?~~ **Decided: no, deferred.** The dual has
   only `J+1` variables and any `v` is valid (§2.2), so an LP solver only
   tightens the gap. Sinkhorn (`std.torch`) + subgradient + CLP(R) cover
   it with no new native dependency. Revisit only if the measured gap
   at target sizes is unacceptable, or for the portfolio-level problem.
5. ~~Lean before UI?~~ **Decided: UI first** (Track A then Track B, §6).
   The UI shows *unchecked* until the Lean check lands.
