# Causal reference scripts

Python scripts that produce and check the expected values in
`stdlib/tests/causal-fci-oracle.test.eta` and
`stdlib/tests/causal-fci-selection-oracle.test.eta`. They need only the
Python standard library.

| Script | What it does |
| --- | --- |
| `fci_reference.py` | FCI in Python with the same structure as `learn:fci`: skeleton, Possible-D-SEP, colliders, Zhang's rules R1-R4 and R8-R10, and R5-R7 with `selection=True`. |
| `true_pag.py` | Computes the true PAG of a DAG with hidden nodes, and selection nodes in mode `selection`, by brute force (every maximal ancestral graph with the DAG's independences, undirected edges included when selection is allowed; a mark is decided iff it is the same in all of them) and compares it with `fci_reference.py`. |
| `emit_fci_oracle_tests.py` | Writes the Eta oracle test file from `true_pag.py` cases. |
| `emit_fci_selection_tests.py` | Writes the Eta selection-bias oracle test file from `true_pag.py ... selection` cases. |

## Results (B6)

With a d-separation oracle in place of a CI test:

- **Complete.** `fci_reference.py` returns exactly the true PAG on 700
  random graphs (400 with seed 3; 300 with hidden common causes, seed 7):
  1,470 decided marks, no differences.
- **Sound.** On a further 1,000 random graphs, every decided mark agreed
  with the true DAG's ancestry (a tail only at an ancestor, an arrowhead
  only at a non-ancestor): 4,589 marks, none wrong.
- **Against causal-learn 0.1.4.8.** causal-learn always applies the
  selection-bias rules R5-R7 (they turn `o-o` into `--`). With those
  switched off, its output differs from ours on 7 of 300 graphs, each
  time an `o->` that we orient as `->` by R9/R10. The true PAG decides
  those marks, so the difference is incompleteness in causal-learn's path
  search (its source marks it `TODO`).

## Results: selection bias (R5-R7)

Mode `selection` draws a DAG plus 1-4 selection nodes `s0`, ..., each a
common effect of 2-3 observed nodes (survival that depends on them),
and sometimes a hidden common cause. Every test conditions on the
selection nodes. With a d-separation oracle:

- **Complete.** `fci_reference.py` with `selection=True` returns exactly
  the true PAG on 1,600 random graphs (1,000 with seed 11, 600 with seed
  23): 963 decided marks and 306 undirected edges, no differences.
- **No selection, selection allowed.** On graphs without selection
  (700: seed 13, and seed 17 with hidden causes), FCI with R5-R7 against
  the true PAG of the larger class that allows selection: no differences.
- **Sound.** On 1,000 graphs of 7-9 nodes with selection, every decided
  mark agreed with the DAG (a tail only at an ancestor of the other end
  or of the selection): 4,886 marks, none wrong.
- **Against causal-learn.** Not yet run with R5-R7 on (causal-learn is
  not installed here).

40 of the selection cases, those where R5-R7 decide the most marks
(190 `--` and 56 `-o` edges), are the oracle tests in
`stdlib/tests/causal-fci-selection-oracle.test.eta`, with one more test
that the default (no `'selection-bias`) returns no `--` edge.

## Regenerate

```
python scripts/causal_reference/true_pag.py 3 400 cases.txt
python scripts/causal_reference/true_pag.py 7 300 latent.txt latent
cat cases.txt latent.txt > all.txt
python scripts/causal_reference/emit_fci_oracle_tests.py all.txt stdlib/tests/causal-fci-oracle.test.eta 45

python scripts/causal_reference/true_pag.py 11 1000 sel.txt selection
python scripts/causal_reference/emit_fci_selection_tests.py sel.txt stdlib/tests/causal-fci-selection-oracle.test.eta 40
python scripts/causal_reference/true_pag.py 13 400 allow.txt allow-selection
```

`true_pag.py` skips graphs with more than 6 observed nodes or 8 edges,
since it enumerates up to 3^8 graphs per case.
