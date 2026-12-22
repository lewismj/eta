# Plan: inline `let`, on top of correct lexical scoping

Status: steps 1 and 2 shipped in 0.4.2. Step 3 has not been started; it is
now step 5 of the [VM optimisation plan](vm_optimisation_plan.md), after the
benchmarks, a bytecode verifier and the cheaper changes to the VM loop and calls.

## 1. Goal and rule

`let` compiles to `((lambda (x) body) init)`. Every time one runs, the VM
allocates a closure, copies the captured variables, makes a call, sets up a
frame and returns. The goal is to compile it to a store into a local slot.

**The rule: an optimisation never changes what a program computes.** The same
program must give the same results, output and errors with and without `-O`.

The work is in three steps, in this order. Each is shippable on its own.

| Step | What | Why it comes first |
|---|---|---|
| 1 | Make the test suite report what it really ran | 25 of 75 stdlib test files currently check nothing; we can't prove anything else until they do |
| 2 | Fix `set!` on captured variables | It is a bug. Once fixed, inlining no longer risks changing behaviour |
| 3 | Inline `let` | The optimisation |

## 2. What we found

Sources: reading the compiler and VM, the ctest log of 2026-12-15 16:31, and a
scope-aware scan of the 367 `.eta` files in eta, eta-workbench and
eta-packages. The behaviour in 2.1 has not been confirmed by running it; the
first task in step 2 does that.

### 2.1 `set!` on a captured variable changes a copy

- `MakeClosure` copies each captured value into the closure's `upvals`
  (`vm.cpp`), and `StoreUpval` writes to that copy. The enclosing variable, and
  any other closure that captured it, do not see the change.
- `let` is itself a lambda, so this does not need an explicit closure:

  ```scheme
  (let ((x 1))
    (let ((y 5)) (set! x 2))
    x)                          ; gives 1; should give 2
  ```

- Module-level variables are globals and are not affected.
- **The docs promise the opposite.** `guide/functions-and-closures.md` and
  `guide/bindings-and-scope.md` both say closures capture the *binding*, and that
  `set!` inside a closure is visible outside.
- `letrec` depends on patches for the same reason. `PatchClosureUpval` repairs
  closures only for a leading run of lambda initialisers. A lambda that refers
  to a later, non-lambda definition probably keeps the `'()` placeholder:

  ```scheme
  (defun f ()
    (define (get) b)
    (define b 5)
    (get))                      ; should give 5
  ```

### 2.2 Why the tests did not catch it

**One test does cover it, and it has never run.**
`stdlib/tests/core.test.eta`, "for-each side effect":

```scheme
(let ((sum 0))
  (for-each (lambda (x) (set! sum (+ sum x))) '(1 2 3))
  (assert-equal 6 sum))
```

It should fail. Three faults together hid it:

1. **A misplaced bracket.** The file says
   `(define suite (make-group ...) (print-tap (run suite)))`: the line that runs the
   tests is inside the `define`.
2. **The compiler accepts that.** `Expander::handle_define` checks that there are
   at least 3 elements and silently ignores anything after the value.
3. **The test runner counts silence as success.** `parse_tap` in
   `main_test_runner.cpp` turns a file with no results into
   `ok N - core.test.eta (no TAP output)`.

The other tests missed it because nearly every `set!` in them targets a
module-level variable, which works. The unit tests check only that the
`StoreUpval` opcode is emitted (`emitter_tests.cpp`, `emit_store_upval`) and that
`swap!` expands (`expander_tests.cpp`), not what either one does.

### 2.3 The silent test files

| Group | Files | Effect |
|---|---|---|
| Bracket misplaced, tests never run | `aad`, `clp`, `collections`, `core`, `db`, `fact_table`, `logic`, `math`, `regex`, `stats` | 283 `make-test` cases not run. Git history shows all ten were written this way (April 2026); only `fact_table` was right, for one day |
| Checks run, failures only printed | `attrvar_freeze_dif_trail`, `clp_ac3_labeling_minimize`, `clp_alldiff_regin`, `clp_arithmetic_global_propagators`, `clp_bounds_consistency_propagators`, `clp_labeling_options`, `clp_nqueens_regression`, `clp_varvar_domain_intersection`, `clpr_real_domain`, `logic_minikanren_combinators` | A failed check prints `FAIL` into captured output that nobody sees |
| Fails by raising an error | `clp_propagation_queue`, `clpb_propagation` | Works, but reports no counts |
| Checks nothing | `_cf_smoke`, `compound_term_primitives`, `logic_core_primitives` | Only shows the code does not raise an error |

Test files in eta-workbench and eta-packages all call `print-tap` correctly.

### 2.4 Does anything rely on the wrong behaviour?

**No Eta code or test was found that needs it.** The scan found three places
where a captured local is assigned:

| Place | Today | Once fixed |
|---|---|---|
| `stdlib/tests/core.test.eta:74` | would fail if it ran | passes |
| `stdlib/std/args.eta:336-340` | `default` and `has-default?` are set inside a nested scope, so a positional default in an argument spec is probably **ignored** | works as written |
| `cookbook/xva-wwr/report.eta:508` | a counter used only inside one closure, so it works | same |

One C++ test is tied to the mechanism: `emit_store_upval` expects the opcode, so
it changes with step 2. Elsewhere people worked around the bug, using module-level
counters (see the comment in `attrvar_freeze_dif_trail.test.eta`, test 9) or a
one-element vector.

The scan does not cover Eta code built by macros, notebooks, or users' own code.

## 3. Step 1: tests that report what they ran

1. **`eta_test`: no results is a failure.** A file that loads but prints no TAP
   plan, or a plan whose count differs from the results, is
   `not ok ... (no test results)`. Same in JUnit output. Exit code non-zero.
   Also fail when no test files are found.
2. **`define` with extra forms is an error.** `(define x a b)` reports
   "define expects one value, got 2". Same for `def`. The function form keeps
   its multi-form body. This may reveal the same mistake in other code, so
   compile the stdlib, cookbook, workbench and packages with it.
3. **Fix the ten files:** move `print-tap` out of `define`.
4. **Convert the other fifteen** to `std.test`, so each check is a counted result.
5. **Fix what these tests then report.** Expect real failures: 283 cases have never
   run. Triage each as a wrong test or a real bug. The `for-each` one waits for
   step 2; mark it as a known failure with a link to this plan, not deleted.

**Tests for step 1** (new `eta_test` cases driven from `eta_cli_test`):

| Input file | Expected |
|---|---|
| no `print-tap` | `not ok`, exit 1 |
| `print-tap` inside `define` | compile error, exit 1 |
| plan says 3, 2 results | `not ok`, exit 1 |
| empty suite, `1..0` | `not ok`, exit 1 |
| one pass, one failure | 1 and 1, exit 1 |
| all pass | exit 0 |
| each of the above with `--format junit` | same verdicts |

**Done when** no file reports "no TAP output", and the total number of test cases
is recorded in the plan so a later drop is noticed.

## 4. Step 2: `set!` on captured variables

### 4.1 Design

Put a variable in a heap **cell** when it is both captured by a lambda and
assigned after it is initialised. Closures then copy the cell's reference, so
everyone shares one variable. All other variables stay as they are, at no cost.

- **Analysis** (after semantic analysis, always on): for each local binding,
  record whether it is captured and whether it is assigned. `cell = captured && assigned`.
- **`letrec` keeps its fast path.** Its initialising `set!` does not count as an
  assignment when every initialiser is a lambda, so named `let` and `do` loops
  don't gain a cell. If any initialiser is not a lambda, variables captured
  before they are initialised get cells.
- **VM:** new opcodes `MakeCell`, `CellRef`, `CellSet` and a new
  `ObjectKind::Cell`, appended at the **end** of the enum so released sidecars stay
  compatible. `StoreUpval` is no longer emitted but still runs, for old `.etac`
  files.
- **Parameters:** a parameter that needs a cell is wrapped on entry. The
  self-tail-call jump must target the wrapping code, so each iteration of a loop
  gets a fresh cell.
- **Decided here: this is not behind `-O`.** It is a bug fix and applies to every
  way of running code (`etai`, REPL, Jupyter, debugger, `etac`).

### 4.2 What must know about cells

| Area | Change |
|---|---|
| GC (`mark_sweep_gc.h`) | trace the cell's value |
| `.etac` files | new format version; older files still load; stale stdlib `.etac` is rebuilt |
| Sending closures to actors (`driver.cpp`, `spawn`, `spawn-thread`) | copy the cell's value into a new cell in the child; two closures sharing a cell still share one after the copy; parent and child do **not** share |
| Debugger and REPL (`vm_debug.cpp`, DAP) | show the value, not the cell; setting a variable writes into the cell |
| `eval` with quoted names (`capture_eval_quoted_lexicals`) | captured names resolve through the cell |
| Sandbox | `CellSet` is blocked as `StoreUpval` is today |
| Heap inspector, disassembler | name the new kind and opcodes |

### 4.3 Tests for step 2

Each behaviour test asserts the **result**, and runs in both modes (section 6).

**Scoping**
- the two examples in 2.1
- `make-counter` from the guide, called three times: 1, 2, 3
- two counters from one factory are independent
- two closures over one variable: a setter and a getter see each other's changes
- `set!` from 2 and 3 lambdas deep
- `set!` in `let`, `let*`, `letrec`, named `let`, `do`, `case`, `cond`, `when`
- `swap!` from the macro guide on **local** variables
- assigned parameter, and assigned rest parameter, captured by a closure
- an inner variable with the same name does not affect the outer one
- closures made in a loop: each iteration has its own variable, in named `let` and `do`
- variable assigned but never captured; captured but never assigned

**`letrec` and inner `define`**
- lambda that refers to a later non-lambda definition
- mutual recursion between two and three functions
- a `letrec` function reassigned later with `set!`; the other functions see it
- a non-lambda first initialiser, followed by lambdas

**Control flow**
- `set!` before and after a `raise` caught outside; the value survives
- `set!` in each part of `dynamic-wind`, on locals (today's tests use globals)
- `call/cc` re-entered after a `set!`: a captured variable keeps its new value
- a suspended and resumed actor still sees its captured variable

**Other users of closures**
- `spawn` and `spawn-thread` with an assigned capture: child starts with the
  parent's value, changes don't cross, sharing between two closures is kept
- `.etac` round trip; a 0.4.x `.etac` still loads and runs
- debugger shows and sets a celled variable; `eval` reads one
- GC torture: a cell reachable only through a closure survives
- sandbox blocks the write

**Mechanism** (emitter tests)
- a cell is created only when captured *and* assigned
- a plain named `let` loop emits no cell and still uses the jump
- `emit_store_upval` becomes `emit_cell_set`

**Library:** positional defaults in `std.args`, with the value checked.

**Done when** all of the above pass, the `for-each` test passes unmarked, the
guide's examples are tests, and the benchmarks in section 7 show loops without
assigned captures within 2% of before.

## 5. Step 3: inline `let`

### 5.1 When to inline

A `Call` whose callee is a literal `Lambda` is inlined when:
- it has no rest parameter, and
- the number of arguments matches (a mismatch stays a call, so the error is the same), and
- the enclosing frame stays within the 16-bit slot limit.

Because of step 2, a `set!` in the body needs no special case: it goes through
the cell either way.

### 5.2 How

A new pass, `LetInlining`, in `semantics/passes/`, run before constant folding:

1. Evaluate the arguments left to right, **then** store them all, so `let` stays parallel.
2. Give the lambda's parameters and locals new slots in the enclosing function,
   and update `BindingInfo` (slot, and `Param` becomes `Local`) so names and
   the self-tail-call jump stay right.
3. Rewrite the body's addresses: its locals to the new slots, and its captured
   variables to their `upval_sources` in the enclosing function. Do the same for
   the `upval_sources` of lambdas nested directly inside.
4. **Recompute tail marks.** The body was in tail position in its own lambda. If
   the `let` is not in tail position, a leftover `TailCall` would return from the
   enclosing function early. This is the likeliest serious bug in the pass.
5. Grow `stack_size`. Two `let`s that can't be live together may share slots.
6. Work from the innermost `let` outwards, at module level too.

A checker runs after the pass in test builds: every slot is below `stack_size`,
every captured index is in range, and tail marks match a fresh computation.

Under `-O` at first. It moves to the always-on passes only after one release with
no reported problems.

### 5.3 Differences we accept

Results don't change, but these do, and the docs must say so:
- an inlined `let` has no frame of its own in error traces, profiles or the debugger;
- a value in a local slot may be kept alive until the function returns, so finalizers may run later;
- an actor is charged fewer reductions for the same work, so it is switched out at different points;
- recursion can go deeper before the stack limit.

### 5.4 Tests for step 3

**The transformation** (checked on IR and opcodes)
- a simple `let` emits no `MakeClosure` and no `Call`
- nested `let`, `let*`, `let` inside a lambda, `let` at module level
- not inlined: rest parameter, wrong argument count, callee that is a variable,
  slot limit reached
- constant folding and dead-code removal still work on the inlined body

**Tail position**
- call in the tail of a non-tail `let`: the code after the `let` still runs
- call in the tail of a tail `let`: still a `TailCall`; a 1,000,000-step loop
  through it runs in constant stack space
- the same inside `if`, `begin`, `catch`, `dynamic-wind` and `call-with-values`
- one-argument loops still use the jump when their body contains a `let`

**Scoping and slots**
- parallel binding: `(let ((x y) (y x)) ...)` swaps
- shadowing: the same name inside, beside and outside
- an initialiser that itself contains a `let`
- a closure created in an inlined `let` inside a loop captures that iteration's value
- recursion: two live calls of a function don't share an inlined slot
- sibling `let`s sharing slots don't see each other's values
- a lambda three deep that captures from an inlined `let`
- every test from 4.3 again

**Control flow**
- `raise` from inside an inlined `let`, caught inside and outside it
- `call/cc` escape from, and re-entry into, an inlined `let`
- an error in an initialiser and in the body: same error, message and source position
- `receive` that suspends inside an inlined `let`, then resumes
- backtracking (`trail-mark` / `unwind-trail`) across one

**Runtime**
- GC torture over this whole list
- `.etac` round trip with `-O`
- debugger: variables of an inlined `let` are listed by name with the right values
- spawning a closure that captures from one

## 6. Proving both modes agree

The same checks apply to steps 2 and 3.

1. **The stdlib suite, twice.** Add `eta_test --optimize`, which adds the `-O`
   passes, and a second ctest entry, `eta_stdlib_tests_opt`. Compare the two lists
   of results: same names, same verdicts, same count. The stdlib itself ships built
   with `-O`, so it must be loaded from source in one run and from `.etac` in the other.
2. **The core suite's Eta programs, twice.** `OptFixture` already does this for
   some; extend it to the tests in `vm_tests`, `functional_tests`,
   `higher_order_tests` and the actor tests.
3. **The cookbook, twice.** `compiled_example_tests.cpp` already runs compiled
   examples with and without `-O`. Also compare the output text.
4. **Random programs.** A generator in `eta/qa/fuzz` writes small, always-terminating
   programs from `let`, `let*`, named `let`, `lambda`, `set!`, `if`, `begin`,
   `catch`, arithmetic and lists. Run each both ways and compare result, output and
   error. A fixed seed set of 5,000 runs in CI; a longer run is done before release. Every
   mismatch found becomes a named test.
5. **An independent answer.** Both modes could be wrong together, as `set!` was. So the
   tests in 4.3 and 5.4 state their expected value from the Scheme standard
   (R7RS), not from what Eta printed.
6. **eta-workbench and eta-packages:** `eta test` in each, against the new build.
7. **CI:** Windows and Linux, plus the GC torture job. Linux CI is red today, so
   until it is fixed Linux proves nothing about this work.

## 7. Benchmarks

There are none for the VM today. Add `eta/qa/bench/eta/`, from the list in the
conformance plan, plus two for this work. Each prints its result, so it is checked too.

| Program | Measures |
|---|---|
| `fib` | calls and arithmetic |
| `loop_int`, `loop_flo` | a plain loop; must not slow down in step 2 |
| `let_loop` | three `let`s per iteration: the case this is for |
| `let_star_chain` | an eight-binding `let*` |
| `closure` | reading captured variables |
| `counter` | an assigned capture: the cost of a cell |
| `list`, `vector` | typical library code |

Plus two real ones: the workbench's test run, and the stdlib test suite. Run each
five times on a Release build before step 2, after step 2 and after step 3, and
record the medians, machine and commit in `RESULTS.md`.

**Go or no-go for step 3:** ship it if `let_loop` is at least 1.5 times as fast, at
least one real workload improves by 5% or more, and nothing is more than 2%
slower. Otherwise stop after step 2, which is worth having on its own.

## 8. Risks

| Risk | Handling |
|---|---|
| The 283 tests reveal many failures | Expected. Triage in step 1, before any compiler change |
| User code relies on the old `set!` behaviour | Unlikely; documented behaviour was the opposite. Release note with an example. Put step 2 in a minor release (0.5) |
| A wrong tail mark | The checker in 5.2, and the tail tests in 5.4 |
| Cells slow down loops | `letrec` fast path, and the `loop_*` benchmarks |
| New opcodes break old `.etac` or released sidecars | Format version, enum appended at the end, tests for both |

## 9. Order of work

1. Step 1, as its own commit and release (0.4.2).
2. Benchmarks, for a baseline.
3. `eta_test --optimize` and the random-program comparison, run on today's `-O`.
4. Step 2, for 0.5.
5. Step 3 behind `-O`, if it meets section 7.

Docs to update: `functions-and-closures.md` and `bindings-and-scope.md` (true once
step 2 ships), `reference/optimisations.md`, `reference/bytecode-vm.md`, the
release notes.
