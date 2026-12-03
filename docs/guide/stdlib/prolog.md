# std.prolog

[← Stdlib Reference](./README.md) · [Language Guide](../../language_guide.md)

Prolog in Eta: Prolog text is read into Eta terms and run on the VM's
own unification (`unify`, the trail, `copy-term`). There is no separate
Prolog engine: a Prolog term *is* Eta data, so facts and results pass
between the two languages as they are.

```scheme
(import std.prolog)

(define p (prolog:program))
(prolog:consult! p "
  parent(tom, bob).  parent(bob, ann).
  ancestor(X, Y) :- parent(X, Y).
  ancestor(X, Y) :- parent(X, Z), ancestor(Z, Y).")

(prolog:query p "?- ancestor(tom, Who).")
;; => ((("Who" . bob)) (("Who" . ann)))
```

## Programs

| Symbol | Description |
| --- | --- |
| `(prolog:program)` | A new program holding the prelude: `member/2`, `append/3`, `length/2`, `between/3`, `select/3`, `last/2`. |
| `(prolog:consult! prog text)` | Add the clauses in Prolog text; run its directives (`:- dynamic p/2.`). Returns how many clauses were added. |
| `(prolog:assert! prog clause)` | Add one clause given as a term: a fact, or `(term ':- head body)`. |
| `(prolog:declare! prog name n)` | `name/n` exists even with no clauses: calling it fails rather than being an unknown predicate. |
| `(prolog:define! prog name n proc)` | A predicate computed in Eta: `proc` gets the `n` arguments and returns a list of solutions, each a list of `n` values unified with them (or `#t` / `#f`). |
| `(prolog:predicates prog)` | The predicates defined or declared, as `"name/n"` strings. |

## Queries

| Symbol | Description |
| --- | --- |
| `(prolog:query prog text ['limit n] ['proofs #t] ['steps n])` | Solutions of a query in Prolog text, in Prolog's order: each an alist `("X" . value)`; with `'proofs #t`, each `(alist . proof)`. |
| `(prolog:solve prog goal ...)` | The same for a goal given as a term; each solution is the goal with its bindings applied. |
| `(prolog:proof->string proof)` | A proof as an indented tree: each goal as proved and how (`fact`, `rule 2`, `built-in`, `Eta`, `not provable`). |

`'steps` bounds the work (default 1,000,000 predicate calls); an endless
recursion is reported, not run for ever.

## Reading and writing

| Symbol | Description |
| --- | --- |
| `(prolog:read-clauses text)` | Every clause: a list of `(term . vars)`, `vars` an alist `("Name" . logic-var)`. Errors give line and column. |
| `(prolog:read-query text)` | One query, `?- goal.` (the `?-` and the final `.` optional): `(goal . vars)`. |
| `(prolog:term->string t)` | A term in Prolog syntax: operators infix, variables by name. |

## Terms

| Prolog | Eta |
| --- | --- |
| atom `tom`, `'Hello world'` | symbol |
| `[]`, `[a, b|T]` | `'()`, an Eta list (with a variable tail) |
| `f(a, B)` | a native compound term, `(term 'f 'a B)` (`functor`, `arity`, `arg`) |
| variable `X` | a logic variable named `X` |
| `"text"`, `42`, `2.5` | string, number |

## Supported

Clauses and directives; `,` `;` `->` `\+` `!` (cut); `call/N`, `once/1`,
`findall/3`, `forall/2`; `=` `\=` `==` `\==`; `is/2` with `+ - * / // mod
rem min max abs ** ^ sqrt exp log float integer truncate floor`;
`< > =< >= =:= =\=`; `var nonvar atom number integer atomic compound
is_list`; `true`, `fail`, `false`. Operators and priorities as in ISO
Prolog.

Not supported: `assert`/`retract` from Prolog, I/O, `op/3`, strings as
code lists, tabling (recursion over a cycle runs until the step limit).
