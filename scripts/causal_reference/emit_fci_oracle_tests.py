"""Write stdlib/tests/causal-fci-oracle.test.eta from pag_cases.txt.

Keeps the cases with the most decided marks (arrowheads and tails) and at
least one hidden variable or one decided mark, up to `limit`.
"""
import sys, re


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
    # hidden-confounder (<->) cases first, then the most decided marks
    return edges.count('->') + 20 * edges.count('"<->"') + 2 * edges.count('"->"')


seen, picked = set(), []
for r in sorted(rows, key=score, reverse=True):
    if r in seen or score(r) == 0:
        continue
    seen.add(r)
    picked.append(r)
    if len(picked) == limit:
        break

head = ''';;; stdlib/tests/causal-fci-oracle.test.eta -- FCI against true PAGs
;;;
;;; Each case: observed nodes, the true DAG (nodes not observed are
;;; hidden), and the true PAG. The PAG was computed by brute force: every
;;; maximal ancestral graph over the observed nodes with the DAG's
;;; independences, a mark decided iff it is the same in all of them
;;; (scripts/causal_reference/true_pag.py). With a d-separation oracle in place
;;; of a CI test, a sound and complete FCI must return exactly that PAG.

;; eta-lint:disable-file=ETA501
(module causal.fci-oracle.tests
  (import std.test std.causal std.causal.learn std.core std.collections std.actor std.actor.pool)
  (begin

    ;;@doc (oracle dag)
    ;;@category Tests
    ;;@module causal.fci-oracle.tests
    ;; A CI test answering by d-separation in dag. A node in no edge is
    ;; independent of everything (dag:d-separated? does not know it).
    ;;@example
    ;; (oracle '((a -> b)))
    (defun oracle (dag)
      (let ((nodes (dag:nodes dag)))
        (lambda (data x y z alpha)
          (let ((s (or (not (member x nodes))
                       (not (member y nodes))
                       (dag:d-separated? dag x y (filter (lambda (v) (member v nodes)) z)))))
            (cons s (if s 1.0 0.0))))))

    ;;@doc (pag-edges spec)
    ;;@category Tests
    ;;@module causal.fci-oracle.tests
    ;; Edges (a "kind" b) with the kind as a symbol.
    ;;@example
    ;; (pag-edges '((a "o->" b)))
    (defun pag-edges (spec)
      (map* (lambda (e) (list (car e) (string->symbol (cadr e)) (caddr e))) spec))

    (define cases
      (list
'''
tail = '''))

    ;;@doc (on-actors f xs)
    ;;@category Tests
    ;;@module causal.fci-oracle.tests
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
    ;;@module causal.fci-oracle.tests
    ;; FCI on case i with unbounded Possible-D-SEP.
    ;;@example
    ;; (fci-of 0)
    (defun fci-of (i)
      (let ((c (list-ref cases i)))
        (learn:fci (list (map* (lambda (v) (cons v 0.0)) (car c))) 0.05 (oracle (cadr c)) #f)))

    (define %results (vector #f))

    ;;@doc (results)
    ;;@category Tests
    ;;@module causal.fci-oracle.tests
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
    ;;@module causal.fci-oracle.tests
    ;; The test for case i: its FCI result (from results) is the true PAG.
    ;; The first case test computes them all, so it takes the time.
    ;;@example
    ;; (case-test 0 (car cases))
    (defun case-test (i c)
      (make-test
        (string-append "FCI matches the true PAG, case " (number->string i))
        (lambda () (assert-equal (pag-edges (caddr c)) (list-ref (results) i)))))

    (define suite
      (make-group "std.causal.learn FCI oracle" (map-indexed case-test cases)))

    (print-tap (run suite))))
'''
open(dst, 'w', encoding='utf-8', newline='\n').write(head + '\n'.join(picked) + tail)
format_file(dst)
print('cases written:', len(picked))
