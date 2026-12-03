"""Write stdlib/tests/causal-fci-oracle.test.eta from pag_cases.txt.

Keeps the cases with the most decided marks (arrowheads and tails) and at
least one hidden variable or one decided mark, up to `limit`.
"""
import sys, re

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

(module causal.fci-oracle.tests
  (import std.test std.causal std.causal.learn std.core std.collections)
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

    ;;@doc (case-test i c)
    ;;@category Tests
    ;;@module causal.fci-oracle.tests
    ;; The test for case i: FCI with unbounded Possible-D-SEP.
    ;;@example
    ;; (case-test 0 (car cases))
    (defun case-test (i c)
      (make-test
        (string-append "FCI matches the true PAG, case " (number->string i))
        (lambda ()
          (let ((obs (car c)) (dag (cadr c)) (expected (pag-edges (caddr c))))
            (assert-equal
              expected
              (learn:fci (list (map* (lambda (v) (cons v 0.0)) obs)) 0.05 (oracle dag) #f))))))

    (define suite
      (make-group "std.causal.learn FCI oracle" (map-indexed case-test cases)))

    (print-tap (run suite))))
'''
open(dst, 'w', encoding='utf-8', newline='\n').write(head + '\n'.join(picked) + tail)
print('cases written:', len(picked))
