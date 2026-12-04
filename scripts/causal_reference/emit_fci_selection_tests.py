"""Write stdlib/tests/causal-fci-selection-oracle.test.eta from the cases of
`true_pag.py seed count file selection`.

Each case has a fourth list, the selection nodes: conditioned on in every
test, never observed. FCI runs with 'selection-bias #t (rules R5-R7). The
cases where those rules decide marks (`--` and `-o` edges) come first, then
hidden common causes, then the rest.

Usage: emit_fci_selection_tests.py cases.txt out.test.eta limit
"""
import sys


def format_file(path):
    """Run eta_fmt on the written file ($ETA_FMT, or the repository's build),
    so it passes CI's `eta_fmt --check` as written."""
    import os, pathlib, subprocess
    root = pathlib.Path(__file__).resolve().parents[2]
    exe = os.environ.get('ETA_FMT')
    if not exe:
        builds = [root / 'build-release', root / 'build'] + sorted((root / 'out').glob('*'))
        exe = next((str(p) for b in builds for p in (b / 'eta/tools/formatter/eta_fmt.exe', b / 'eta/tools/formatter/eta_fmt') if p.is_file()), None)
    if not exe:
        print('warning: eta_fmt not found (set ETA_FMT); format', path, 'before committing')
        return
    subprocess.run([exe, str(path)], check=True)


src, dst, limit = sys.argv[1], sys.argv[2], int(sys.argv[3])
rows = [l.rstrip('\n') for l in open(src, encoding='utf-8') if l.strip()]


def score(row):
    edges = row.split("'(")[3]
    return (30 * edges.count('"--"') + 30 * edges.count('"-o"') + 10 * edges.count('"<->"')
            + 2 * edges.count('"->"') + edges.count('"o->"'))


seen, picked = set(), []
for r in sorted(rows, key=score, reverse=True):
    if r in seen or score(r) == 0:
        continue
    seen.add(r)
    picked.append(r)
    if len(picked) == limit:
        break

HEAD = ''';;; stdlib/tests/causal-fci-selection-oracle.test.eta -- FCI with selection bias
;;;
;;; Each case: observed nodes, the true DAG (nodes not observed are
;;; hidden), the true PAG, and the selection nodes: the sample is selected
;;; on them (survivorship), so every test conditions on them, and they are
;;; never observed. The PAG was computed by brute force: every maximal
;;; ancestral graph over the observed nodes, undirected edges allowed, with
;;; the DAG's independences given the selection, a mark decided iff it is
;;; the same in all of them (scripts/causal_reference/true_pag.py, mode
;;; selection). With a d-separation oracle in place of a CI test, FCI with
;;; 'selection-bias #t (rules R5-R7) must return exactly that PAG. `--`
;;; edges are dependences the selection created.

;; eta-lint:disable-file=ETA501
(module causal.fci-selection-oracle.tests
  (import std.test std.causal std.causal.learn std.core std.collections std.actor std.actor.pool)
  (begin

    ;;@doc (oracle dag sel)
    ;;@category Tests
    ;;@module causal.fci-selection-oracle.tests
    ;; A CI test answering by d-separation in dag given the selection nodes
    ;; sel as well. A node in no edge is independent of everything.
    ;;@example
    ;; (oracle '((a -> s0) (b -> s0)) '(s0))
    (defun oracle (dag sel)
      (let ((nodes (dag:nodes dag)))
        (lambda (data x y z alpha)
          (let ((s (or (not (member x nodes))
                       (not (member y nodes))
                       (dag:d-separated? dag x y (append (filter (lambda (v) (member v nodes)) z) sel)))))
            (cons s (if s 1.0 0.0))))))

    ;;@doc (pag-edges spec)
    ;;@category Tests
    ;;@module causal.fci-selection-oracle.tests
    ;; Edges (a "kind" b) with the kind as a symbol.
    ;;@example
    ;; (pag-edges '((a "--" b)))
    (defun pag-edges (spec)
      (map* (lambda (e) (list (car e) (string->symbol (cadr e)) (caddr e))) spec))

    (define cases
      (list
'''

TAIL = '''))

    ;;@doc (on-actors f xs)
    ;;@category Tests
    ;;@module causal.fci-selection-oracle.tests
    ;; (map f xs) with f run on a pool of local actors, results in order:
    ;; 8 workers, or ETA_TEST_ACTORS (1 runs in turn, as when the pool
    ;; cannot start). f must be pure; xs and its results plain data.
    ;;@example
    ;; (on-actors fci-of '(0 1 2))
    (defun on-actors (f xs)
      (let* ((v (getenv "ETA_TEST_ACTORS"))
             (k (and v (string->number v)))
             (n (max 1 (min (length xs) (if (and k (integer? k) (> k 0)) k 8))))
             (p (and (> n 1) (catch (cons 'ok (pool:start 'handler f 'local n))))))
        (if (and (pair? p) (eq? (car p) 'ok))
          (let ((rs (pool:map (cdr p) xs))) (pool:stop (cdr p)) rs)
          (map f xs))))

    ;;@doc (fci-of i)
    ;;@category Tests
    ;;@module causal.fci-selection-oracle.tests
    ;; FCI on case i, selection bias allowed.
    ;;@example
    ;; (fci-of 0)
    (defun fci-of (i)
      (let* ((c (list-ref cases i)) (sel (list-ref c 3)))
        (learn:fci (list (map* (lambda (v) (cons v 0.0)) (car c))) 0.05 (oracle (cadr c) sel) #f 'selection-bias #t)))

    (define %results (vector #f))

    ;;@doc (results)
    ;;@category Tests
    ;;@module causal.fci-selection-oracle.tests
    ;; FCI on every case, computed once, when the first case test runs: the
    ;; cases are independent, so they run at once on actors (on-actors).
    ;;@example
    ;; (list-ref (results) 0)
    (defun results ()
      (or
        (vector-ref %results 0)
        (let ((rs (on-actors fci-of (iota (length cases)))))
          (vector-set! %results 0 rs)
          rs)))

    ;;@doc (case-test i c)
    ;;@category Tests
    ;;@module causal.fci-selection-oracle.tests
    ;; The test for case i: its FCI result (from results) is the true PAG.
    ;; The first case test computes them all, so it takes the time.
    ;;@example
    ;; (case-test 0 (car cases))
    (defun case-test (i c)
      (make-test
        (string-append "FCI with selection bias matches the true PAG, case " (number->string i))
        (lambda () (assert-equal (pag-edges (caddr c)) (list-ref (results) i)))))

    ;; Without the option, the same data give no undirected edge: the
    ;; default assumes no selection.
    (define default-test
      (make-test
        "FCI without 'selection-bias returns no -- edge"
        (lambda ()
          (let* ((c (car cases)) (obs (car c)) (sel (list-ref c 3))
                 (pag (learn:fci (list (map* (lambda (v) (cons v 0.0)) obs)) 0.05 (oracle (cadr c) sel) #f)))
            (assert-true (not (any? (lambda (e) (eq? (cadr e) '--)) pag)))))))

    (define suite
      (make-group "std.causal.learn FCI selection oracle"
        (append (map-indexed case-test cases) (list default-test))))

    (print-tap (run suite))))
'''

open(dst, 'w', encoding='utf-8', newline='\n').write(HEAD + '\n'.join(picked) + TAIL)
format_file(dst)
print('cases written:', len(picked))
