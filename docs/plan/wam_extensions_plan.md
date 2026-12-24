# Plan: WAM extensions for native Prolog

Status: proposed, 2026-12-24. Revised the same day: after review, to make it
one implementation, to bring `std.db` onto the WAM, and to add a gated
heap-arena step. Nothing built yet.

**Goal: one Prolog implementation.** `std.prolog` compiles clauses to the WAM
opcodes and runs them on the VM.

- The Eta CPS solver in `stdlib/std/prolog.eta` is frozen now, apart from bug
  fixes, and deleted at cutover (step 12).
- Proofs, the step limit, `define!`, cut and every control construct run on
  the WAM. Nothing falls back to the old solver.
- The reader, the writer and the public `prolog:` API stay as they are.
- `std.db` runs on the same engine (decided 2026-12-24).
  - Its relations become WAM predicates in one shared program, so Prolog text
    and `call-rel` see the same relations.
  - FactTable stays as the storage and index behind fact rows.
  - The thunk-based query engine in `stdlib/std/db.eta` is deleted at cutover.
- `std.logic` is unchanged. It is miniKanren-style combinators, a different
  language, and it shares the unify and trail. Goalsets are the boundary
  between it and the WAM.

Earlier drafts had a step 4 that chose between optimising the interpreter, a
C++ clause interpreter and a WAM. That choice is made: the WAM. The
measurements remain, to find where WAM time goes, not to pick an engine. The
interpreter speed-ups in `std.prolog` (old step 3) are dropped, because the
code they would speed up is to be deleted. Their indexing and clause-template
rules move into the compiler.

## What exists today

Checked against the code on 2026-12-24.

- **WAM opcodes are reserved but unused.**
  - `vm/bytecode.h` defines 25 opcodes at 0x80-0x98: WamGetVar/Val/Const/Struct/List,
    WamPutVar/Val/Const/Struct/List, WamUnifyVar/Val/Const/Void,
    WamAllocate/Deallocate, WamCall/Execute/Proceed,
    WamTryMeElse/RetryMeElse/TrustMe and WamSwitchOnTerm/Const/Struct.
  - The serializer round-trips them and the disassembler names them.
  - The emitter never produces them. `vm.cpp` returns NotImplemented, and
    `verifier.cpp` treats them as Flow::Stop.
  - 0x99-0xBF are free. The names say nothing about operand kinds, so they
    carry no semantics worth keeping.
- **The logic core is six opcodes:** MakeLogicVar, Unify, DerefLogicVar,
  TrailMark, UnwindTrail and CopyTerm (`vm/vm_unify.cpp`). The builtins are in
  `core_primitives_logic.cpp`.
- **Unification:**
  - `unify_internal` recurses on the C++ stack, car before cdr and arguments
    left to right.
  - There is no structural case for strings or heap numbers. Two equal strings
    that are distinct objects appear not to unify. Verify this in step 0.
  - Attribute hooks and CLP propagators run inside unify.
  - The propagator queue is drained on success and cleared on failure at the
    outermost `unify`, so it is empty between top-level unifications.
- **The occurs check is a VM-wide mode,** `Always` by default. The writer and
  `copy_term` have no cycle handling.
- **Variables and the trail:**
  - A `LogicVar` holds an `optional<LispVal>` binding, a `std::string` name and
    an `unordered_map` of attributes, all on every variable.
  - Every `TrailEntry`, Bind included, carries an `optional<clp::Domain>` and
    two `optional<clp::Bound>`.
- **`copy_term`:**
  - It uses a recursive `std::function` walker with an `unordered_map` memo.
  - It copies ground subterms too.
  - Fresh variables do not carry attributes.
  - It loops on cyclic terms.
- **CompoundTerm** is a functor plus `std::vector<LispVal>`, so each structure
  makes two allocations.
- **The heap:**
  - The collector is mark-sweep and objects do not move.
  - ObjectIds come from a monotonic counter.
  - Each object is a separate allocation recorded in a sharded id-to-entry
    map (`HeapEntry`: header, pointer, size, destructor). Cons cells come from
    a separate `ConsPool`.
  - Nothing is reclaimed on backtracking: a term abandoned by a failed branch
    lives until the next collection.
- **VM frames** are a `std::vector<Frame>` that is popped on return. A frame
  cannot outlive its call.
- **Builtins in .etac** are linked by name since format 11. A new builtin goes
  beside its family. Any opcode that names a global slot must be listed in
  `carries_global_slot`.
- **`std.prolog`** today:
  - the reader;
  - the writer;
  - a CPS solver written in Eta, which copy-terms each clause tried, has no
    indexing and builds clause lists by O(n²) append;
  - cut by stop tokens;
  - a step limit;
  - proof trees labelled "fact", "rule n", "built-in", "Eta" and
    "not provable".
- **`std.logic`** is thunk-based. A goalset is a list of zero-argument branch
  thunks. Each thunk returns `#t` with its bindings live, or `#f`.
- **`std.db`** (`stdlib/std/db.eta`, tests in `stdlib/tests/db.test.eta`):
  - a global registry from `(name . arity)` to a FactTable;
  - ground facts as rows, non-ground facts as clause rows with variable
    markers;
  - rules as Eta procedures (`(defrel head proc)`) that receive the call
    arguments and return a boolean or a goalset;
  - `call-rel` returns one branch thunk per candidate row, the candidates
    taken from the FactTable's indexes (`index-rel!`);
  - a rule's goalset runs to its first solution only (`run-goalset-first!`);
  - `assert-fact!`, `retract-fact!` and `retract-all` update the relation from
    Eta;
  - `tabled` keeps a variant cache filled by an SLG-lite local fixpoint, which
    is invalidated on every update.

## Steps

### Step 0: Baseline, instrumentation and golden answers

- **Benchmarks** under `eta/qa/bench/eta/vmbench/`: nrev, queens 8, zebra,
  deriv and crypt, plus one CLP(FD) workload and one that uses freeze or dif.
- **Counters** behind `ETA_BENCH_COUNTERS`:
  - wall-clock time;
  - allocated bytes and object count;
  - GC time;
  - peak trail size;
  - unifications;
  - clause attempts;
  - copy-term calls;
  - allocated bytes per solution and per failed branch;
  - peak live heap.
- **An allocation-heavy backtracking benchmark:** each alternative builds a
  large intermediate list and then fails. This is the case a heap arena would
  serve (step 7).
- **Golden answers.** Record the current solver's output on a broad query set
  in `stdlib/tests/`: solution count, order and bindings, proofs, step-limit
  errors, and `define!` results. Do the same for `std.db`: `call-rel`
  answers and order, rules, updates and tabled relations. Check them by hand.
  - These files are the oracle for the WAM, so no second implementation has to
    be kept for testing.
  - Where the current solver is wrong, record the correct answer and note the
    difference.
- **Confirm or rule out** the string and heap-number unify gap. If it is real,
  fix it first, as a bug.

### Step 1: Iterative unification and compact trail

- **Unify with an explicit work stack,** in the current order (push in
  reverse).
  - The stack is rooted for the GC.
  - A budget check runs inside the loop.
- **A compact trail.** A binding entry holds the object id, the kind and a
  32-bit payload. CLP and attribute state moves to side storage.
  - Report `sizeof(TrailEntry)` before and after.
  - Benchmark pure Prolog and CLP separately.
- **Exit:** every logic, CLP, CLP(B), CLP(R), freeze and dif test passes, and
  the golden answers are unchanged.

### Step 2: Lean variables, inline compounds and copy_term

- **Lean `LogicVar`:** the binding plus one pointer to optional metadata
  (name and attributes).
- **CompoundTerm with inline arguments:** one allocation, traced by the GC.
  Every consumer changes, and this step benchmarks the change on its own.
- **`copy_term`:**
  - no `std::function`;
  - an explicit stack;
  - a memo threshold chosen from step-0 data;
  - tests for sharing, attributed variables and large terms;
  - a decision, recorded, on whether copies keep attributes.
- **Rational trees stay out.** The occurs check remains `Always`. Rational
  trees are a later, gated deliverable:
  - the writer, `copy_term`, `ground?`, equality, hashing and the serializer
    made cycle-safe first;
  - `unify_with_occurs_check/2` kept;
  - the mode moved from VM-wide to per query.

### Step 3: Specification

Specification only, in this file, complete enough that the later steps need
no architectural decisions. Write it in this order, because the instructions
follow from the query state.

1. **WamQuery: ownership and lifecycle.** A heap object that owns:
   - the X register file;
   - its own environment stack (frames cannot hold Y variables, because
     frames are popped on return);
   - the choice-point stack;
   - the trail base;
   - the pc and continuation;
   - the occurs-check mode;
   - the proof stack (part 9);
   - the reduction budget;
   - a GC trace of all of the above.
   It must handle:
   - resume after a solution;
   - exhaustion;
   - cancellation;
   - abandonment;
   - exceptions;
   - nested queries;
   - several live queries.
   A discarded query undoes its bindings deterministically, through an
   explicit close that also runs on unwinding, never a finalizer.
2. **Registers.**
   - Arguments are a prefix of the X registers.
   - Each predicate's maximum X count goes in function metadata.
   - Values live across calls go in Y variables.
   - Foreign calls receive copies of A1..An.
3. **Choice points** hold:
   - the saved arguments;
   - the environment top and the current environment;
   - the continuation;
   - the alternative;
   - the trail mark;
   - the cut barrier;
   - the catch depth;
   - the proof-stack mark;
   - an allocation checkpoint (part 14). It does nothing until an arena
     exists, but it is in the layout from the start.
   The propagator queue is not saved, because it is empty between top-level
   unifies. That is an invariant every fast path must keep.
4. **Read and write mode.**
   - The S cursor is an object reference plus an index.
   - A compound is allocated at full arity with every slot valid before any
     safepoint.
   - There are no safepoints inside a get/put/unify run.
5. **Unification inside instructions.**
   - Fast paths only for unbound unattributed variables and atomic constants.
   - Everything else, including attributed variables, calls the general
     `unify`.
   - Widen the fast paths after profiling.
6. **Instructions.**
   - Explicit X and Y operand kinds.
   - Functor and arity as one constant entry.
   - Labels as relative offsets, as in Jump.
   - 16:16 packing, with the 65,536 limits checked by the compiler.
   - Unsafe and local-value instructions specified by the invariant they keep
     under this frame model.
   - The existing opcodes are redefined freely, since nothing emits them.
7. **Predicate addressing.**
   - A predicate is a stable global slot with replaceable code, so
     `prolog:assert!` recompiles a predicate without touching its callers.
   - WamCall and WamExecute go in `carries_global_slot`.
8. **Foreign calls** (WamCallForeign) cover built-ins written in C++ or Eta
   and `prolog:define!`.
   - Deterministic and semidet first: arguments are dereferenced, failure
     undoes the trail, exceptions propagate as Eta errors, the callee may
     trigger GC (registers are rooted first), and it may not suspend.
   - `define!` today returns a list of solutions, so it maps onto a retry
     choice point over that list. This is the one nondeterministic foreign
     form, and it is needed because nothing falls back to the old solver.
9. **Proofs on the WAM.** With `'proofs #t`, the query records events in its
   proof stack:
   - call and exit, with the clause number taken from the try/retry/trust
     that was entered;
   - built-in and foreign results;
   - `\+` successes, labelled "not provable".
   A backtrack truncates the stack to the choice point's mark, so on each
   solution it holds exactly that solution's proof tree. The compiled code is
   the same either way: recording is a query flag tested at call and exit, so
   there is no second compilation.
10. **The step limit and reductions.**
    - One reduction per predicate call and per backtrack.
    - `'steps` is a reduction budget on the query.
    - The error names the goal, as it does today.
11. **Verifier.** An abstract interpretation over:
    - the frame size;
    - read or write mode, and the remaining unify count;
    - continuations;
    - compatible states where control flow joins;
    - no fall-through into Eta bytecode.
12. **Compilation of control constructs:** `,` `;` `->` `\+` `call/N`
    `once/1` `findall/3` `forall/2`, `=` `\=` `==` `\==`, `is/2`, comparisons
    and type tests. Each is one of:
    - inline instructions;
    - an auxiliary predicate;
    - a meta-call through the predicate table, as for `call/N`;
    - a foreign call.
    `findall/3` copies each solution, using step 2's copy_term.
13. **Mapping `std.db` onto the WAM.**
    - **One shared program.** The `std.db` registry becomes a program object
      that `prolog:` can also consult and query. `(name . arity)` is the
      predicate key in both.
    - **Fact rows.** A relation's FactTable rows keep insertion order.
      - Ground rows are tried by a table-scan choice point (a foreign retry,
        part 8) over the FactTable's candidate row ids, so `index-rel!` still
        works.
      - Non-ground fact rows are compiled clauses.
      - Ground and non-ground rows are tried together in row-id order, the
        same source-order rule as step 4's first-argument indexing.
    - **Rule rows.**
      - An Eta procedure rule is a foreign predicate (part 8).
      - A rule that returns a goalset is run by the WAM as a nondeterministic
        foreign call over that goalset. Today only the goalset's first
        solution is used. The specification decides whether to keep that or
        take every solution, and the change of behaviour is recorded.
    - **`call-rel` still returns a goalset,** so `findall`, `run1` and `run*`
      keep working. The specification decides between two forms:
      - one thunk per solution, computed eagerly, as tabled answers are today;
      - one thunk driving a WamQuery lazily, in which case the goalset type
        needs a lazy form.
      Either way, the bindings each thunk leaves must match today's.
    - **Updates from Eta.** `assert-fact!`, `retract-fact!` and `retract-all`
      change a predicate's code, which part 7 already allows. A running query
      keeps the code object it started with, because choice points reference
      it and the GC keeps it alive, so updates follow the logical update view.
      That is now in scope for the Eta API.
    - **Tabling.** A `tabled` predicate's call goes to a table manager that
      runs the same variant-cache local fixpoint as today, through nested
      WamQueries. It is still not full SLG. The cache is invalidated on
      update, as now.
14. **Allocation ownership,** so that an arena (step 7) can be added without
    redesigning the machine. The first WAM allocates on the ordinary Eta heap,
    but this part fixes the interfaces now:
    - **Query-local objects.** Terms built by WamPut*/WamUnify* in write mode,
      and the environments and choice points the query owns.
    - **Where references escape:**
      - into Eta data and globals;
      - into attributed-variable metadata and CLP state;
      - through foreign predicate arguments and results;
      - through solutions handed back to the caller;
      - through proof trees;
      - through `findall/3` results;
      - through `call-rel` goalsets.
    - **Allocation goes through a query allocator interface,** never straight
      to `Heap`. The first implementation forwards to the heap. Choice points
      store the allocator's checkpoint (part 3).
    - **Yielded solutions stay valid** after the caller asks for the next one.
      If an arena is added, a solution is copied out of it (or its segment
      pinned) before it is yielded.
    - **Foreign calls** receive values the callee may keep. If an arena is
      added, values passed to foreign code count as escaped.
    - **Rollback is never allowed while an arena object is still reachable
      from outside the query.** The specification states how that is known:
      escape points copy or promote values, a write barrier, or a GC check.
      This is the rule the arena design in step 7 must satisfy.
    - **Tracing.** Whatever the arena becomes, the collector must be able to
      trace through objects in it, because they hold ordinary LispVals.

### Step 4: Compiler front end (C++, `runtime/wam/`)

- **Clause store:** a vector of clauses per predicate, kept in source order.
- **First-argument indexing for WamSwitchOnTerm,** with candidate chains in
  source order and variable-first-argument clauses merged in. For example,
  given `p(a). p(X). p(b). p(a).`, the query `p(a)` tries clauses 1, 2 and 4.
  - An unbound argument tries every clause.
  - Keys come in separate categories: atom, `[]`, list cell, number and
    functor/arity. Number keys agree exactly with unify's equality.
  - A zero-arity predicate has a single chain.
- **Variable classification** (temporary or permanent) and register
  allocation, with source spans for each clause.
- Exposed as builtins beside the logic family in `core_primitives_logic.cpp`
  and `builtin_specs_seed.h`.

### Step 5: Minimal resumable WAM

- WamQuery, facts, deterministic rules and conjunction, with their verifier
  rules.
- Tests for exceptions, abandoning a query and GC during a query.

### Step 6: Backtracking, indexing and recursion

- Try/retry/trust, switch_on_term, last calls as WamExecute, and deep
  recursion.
- Each feature is checked against the golden answers.
- Randomised tests: generated clause sets, with properties that need no
  oracle. Examples: a solution count equals the `findall` length, a cut-free
  program gives the same answers when its clauses are reordered, and indexing
  on and off give identical results.

### Step 7: Backtracking allocation: measure, then decide on a heap arena

This step is a gated optimisation, not a commitment to build an arena.

- **Measure** on the WAM from step 6:
  - nrev, queens, deriv and the allocation-heavy backtracking benchmark;
  - bytes allocated per solution and per failed branch;
  - peak live heap and GC time;
  - how much memory is unreachable after backtracking;
  - all against the step-0 baseline.
- **Design checkpoint.** Write the decision and its numbers here. If the
  existing GC copes, stop. Inline compounds (step 2) may already be enough,
  and so may improvements to Eta's general allocator and collector, which
  also help `std.logic`, CLP and ordinary Eta code. Evaluate those first.
- **If allocation pressure is material,** prototype behind the part 14
  allocator interface:
  - a choice point keeps an arena mark;
  - on backtracking, unwind the trail, restore registers and environments,
    then reset the arena to the mark.
- **Candidate designs,** in order of preference:
  1. **GC-managed arena segments.** Objects do not move, and the GC already
     traces by id, so segments keep the LispVal representation and can be
     discarded as a whole when nothing outside reaches them. This needs work
     on the sharded entry map and the ConsPool.
  2. **Query-local regions** with copy-on-escape at the part 14 escape points.
  3. **A separate unmanaged WAM heap** with copying on every escape. This is
     the most WAM-like and the riskiest for CLP and attributed variables.
- **Exit:** the prototype beats the plain heap on the step-0 benchmarks, with
  every golden answer, CLP and attributed-variable test passing. Otherwise it
  is dropped and the result recorded here.

### Step 8: Cut and foreign calls

- The cut barrier is the predicate invocation's entry choice point.
- Tests for cut:
  - in a deterministic predicate;
  - after several alternatives;
  - through nested calls;
  - in a disjunction;
  - next to a foreign predicate;
  - inside meta-calls (opaque).
- Semidet built-ins, and `define!` as a retry over its solution list.

### Step 9: Control constructs

- Everything in step 3 part 12, each with its own semantic test suite and the
  golden answers.

### Step 10: Proofs and the step limit

- Proof recording as specified in step 3 part 9. Proof output must match the
  golden files, including the labels.
- The step limit as a reduction budget, with the same error text.

### Step 11: `std.db` on the WAM

- The shared program, fact rows through the table-scan choice point,
  non-ground rows as clauses, rule rows as foreign predicates, `call-rel`
  goalsets, Eta-side updates with the logical update view, and tabling, all
  as specified in step 3 part 13.
- `stdlib/tests/db.test.eta` passes unchanged, apart from the recorded
  decisions.
- Golden answers for `std.db` (recorded in step 0) match.
- New tests:
  - Prolog text calling a `defrel` relation, and `call-rel` on a consulted
    predicate;
  - updates during a live query;
  - `index-rel!` returning the same answers as an unindexed relation, in the
    same order.

### Step 12: Cutover (one implementation)

- `prolog:consult!`, `assert!`, `declare!`, `define!`, `query` and `solve`
  run on the WAM, and so do `std.db`'s `defrel`, `call-rel`, `call-rel?`,
  `tabled` and the update functions.
- The CPS solver is deleted from `stdlib/std/prolog.eta`. What remains there
  is the reader, the writer and the API.
- The thunk query engine in `stdlib/std/db.eta` is deleted, including
  `call-row-goal`, `populate-table!` and `head-match?`. What remains is the
  API over the shared program.
- The deprecated `assert`/`retract` aliases in `std.db` are removed, as their
  "after one minor release" note already says.
- The golden answers and the randomised tests become the permanent suite.
- **Docs:**
  - `docs/guide/reference/logic.md` §9 (`std.db` "How it works") and §11 (no
    more "No dedicated WAM engine");
  - `docs/guide/stdlib/db.md`;
  - the opcode table in `docs/guide/reference/bytecode-vm.md`;
  - `docs/guide/stdlib/prolog.md`;
  - the release notes.
- **Tools:** DAP shows queries, choice points and registers. The disassembler
  prints the operand kinds.

## Out of scope

- assert/retract called from Prolog text. Updates from Eta (`prolog:assert!`
  and `std.db`) are in scope, with the logical update view.
- catch/throw.
- SLG tabling.
- op/3.
- Rational trees (the separate gated deliverable in step 2).

## Open questions

- Should `call-rel` return an eager goalset (one thunk per solution) or a lazy
  one that drives a WamQuery? This is decided in step 3 part 13.
- Should a `std.db` rule that returns a goalset keep its first-solution-only
  behaviour, or give every solution? This is decided in step 3 part 13.
- Should copies keep attributes? This is decided in step 2.
- Is a heap arena needed at all, and if so, which design? This is decided at
  the step 7 checkpoint.
- Do queries nest strictly on one trail, or can live queries interleave? This
  is decided in step 3.
