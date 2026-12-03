"""Reference FCI in Python, mirroring learn:fci in stdlib/std/causal/learn.eta.

Rules R1-R4 and R8-R10 (Zhang 2008); with selection=True also R5-R7, for
data that may have been selected on an unobserved variable (survivorship).
"""
import itertools, random, sys

NONE, CIRCLE, ARROW, TAIL = 0, 1, 2, 3


class G:
    def __init__(self, nodes):
        self.nodes = list(nodes)
        self.m = {}  # (a,b) -> mark at b on edge a-b

    def adj(self, a, b): return (a, b) in self.m
    def add(self, a, b, ma=CIRCLE, mb=CIRCLE): self.m[(b, a)] = ma; self.m[(a, b)] = mb
    def remove(self, a, b): self.m.pop((a, b), None); self.m.pop((b, a), None)
    def mark(self, a, b): return self.m.get((a, b), NONE)     # mark at b
    def setm(self, a, b, k): self.m[(a, b)] = k
    def nbrs(self, a): return [b for b in self.nodes if b != a and self.adj(a, b)]


def subsets(xs, k): return [list(c) for c in itertools.combinations(xs, k)]


def skeleton(nodes, indep):
    g = G(nodes)
    for a, b in itertools.combinations(nodes, 2): g.add(a, b)
    seps = {}
    depth = 0
    while True:
        any_candidate = False
        for x, y in itertools.combinations(nodes, 2):
            if not g.adj(x, y): continue
            found = None
            for side in ((x, y), (y, x)):
                nb = [v for v in g.nbrs(side[0]) if v != side[1]]
                if len(nb) >= depth:
                    any_candidate = True
                    for s in subsets(nb, depth):
                        if indep(x, y, s): found = s; break
                if found is not None: break
            if found is not None:
                g.remove(x, y); seps[frozenset((x, y))] = found
        if not any_candidate: break
        depth += 1
    return g, seps


def orient_colliders(g, seps):
    for c in g.nodes:
        for a, b in itertools.combinations(g.nbrs(c), 2):
            if not g.adj(a, b) and c not in seps.get(frozenset((a, b)), []):
                g.setm(a, c, ARROW); g.setm(b, c, ARROW)


def pds(g, x):
    """Possible-D-SEP(x): reachable along paths where each middle node is a collider or in a triangle."""
    out = set()
    stack = [(x, v) for v in g.nbrs(x)]
    seen = set(stack)
    while stack:
        prev, cur = stack.pop()
        out.add(cur)
        for nxt in g.nbrs(cur):
            if nxt == prev or nxt == x and False: continue
            if nxt == prev: continue
            collider = g.mark(prev, cur) == ARROW and g.mark(nxt, cur) == ARROW
            triangle = g.adj(prev, nxt)
            if (collider or triangle) and (cur, nxt) not in seen:
                seen.add((cur, nxt)); stack.append((cur, nxt))
    out.discard(x)
    return out


def pds_phase(g, seps, indep, max_size):
    sets = {x: pds(g, x) for x in g.nodes}
    for x, y in itertools.combinations(g.nodes, 2):
        if not g.adj(x, y): continue
        done = False
        for side in ((x, y), (y, x)):
            cand = sorted(sets[side[0]] - {side[1]})
            for k in range(1, min(len(cand), max_size) + 1):
                for s in subsets(cand, k):
                    if indep(x, y, s):
                        g.remove(x, y); seps[frozenset((x, y))] = s; done = True; break
                if done: break
            if done: break


def uncovered_pd_paths_exist(g, a, end, first_ok, avoid_second=None):
    """Is there an uncovered potentially directed path a=u0,u1,...,uk=end (k>=2)
       whose second node satisfies first_ok(u1)? Returns set of possible second nodes."""
    seconds = set()
    for u1 in g.nbrs(a):
        if u1 == end: continue
        if not (g.mark(u1, a) != ARROW and g.mark(a, u1) != TAIL): continue
        if not first_ok(u1): continue
        # DFS from (a,u1)
        stack = [(a, u1, frozenset([a, u1]))]
        ok = False
        while stack and not ok:
            p, c, vis = stack.pop()
            for n in g.nbrs(c):
                if n in vis or g.adj(p, n): continue
                if not (g.mark(n, c) != ARROW and g.mark(c, n) != TAIL): continue
                if n == end: ok = True; break
                stack.append((c, n, vis | {n}))
        if ok: seconds.add(u1)
    return seconds


def rule_r5(g):
    """R5: a o-o b with an uncovered circle path <a, c, ..., d, b>, a and d
    not adjacent, b and c not adjacent: a -- b and every edge on the path
    undirected. Returns whether anything changed."""
    changed = False
    N = g.nodes
    circ = lambda u, v: g.adj(u, v) and g.mark(u, v) == CIRCLE and g.mark(v, u) == CIRCLE
    for a, b in [(a, b) for a in N for b in N if a < b]:
        if not circ(a, b):
            continue
        found = None
        for c in g.nbrs(a):
            if c == b or not circ(a, c) or g.adj(c, b):
                continue
            # uncovered circle paths a, c, ..., d, b
            stack = [(a, c, [a, c])]
            while stack and found is None:
                p, cur, path = stack.pop()
                for n in g.nbrs(cur):
                    if n in path or not circ(cur, n) or g.adj(p, n):
                        continue
                    if n == b:
                        d = cur
                        if d != c and not g.adj(a, d):
                            found = path + [b]
                            break
                        continue
                    stack.append((cur, n, path + [n]))
            if found:
                break
        if found:
            g.setm(a, b, TAIL); g.setm(b, a, TAIL)
            for u, v in zip(found, found[1:]):
                g.setm(u, v, TAIL); g.setm(v, u, TAIL)
            changed = True
    return changed


def rule_r6_r7(g):
    """R6: a -- b o-* c => b -* c. R7: a -o b o-* c, a and c not adjacent
    => b -* c. Returns whether anything changed."""
    changed = False
    N = g.nodes
    for b, c in [(b, c) for b in N for c in N if g.adj(b, c)]:
        if g.mark(c, b) != CIRCLE:      # b o-* c: circle at b
            continue
        for a in g.nbrs(b):
            if a == c:
                continue
            r6 = g.mark(b, a) == TAIL and g.mark(a, b) == TAIL
            r7 = g.mark(b, a) == TAIL and g.mark(a, b) == CIRCLE and not g.adj(a, c)
            if r6 or r7:
                g.setm(c, b, TAIL); changed = True
                break
    return changed


def rules_r1_r4(g, seps):
    changed = False
    N = g.nodes
    # R1
    for a, b in [(a, b) for a in N for b in N if g.adj(a, b)]:
        if g.mark(a, b) != ARROW: continue
        for c in g.nbrs(b):
            if c != a and not g.adj(a, c) and g.mark(c, b) == CIRCLE:
                g.setm(c, b, TAIL); g.setm(b, c, ARROW); changed = True
    # R2
    for a, c in [(a, c) for a in N for c in N if g.adj(a, c)]:
        if g.mark(a, c) != CIRCLE: continue
        for b in g.nbrs(a):
            if b == c or not g.adj(b, c): continue
            c1 = g.mark(b, a) == TAIL and g.mark(a, b) == ARROW and g.mark(b, c) == ARROW
            c2 = g.mark(a, b) == ARROW and g.mark(c, b) == TAIL and g.mark(b, c) == ARROW
            if c1 or c2:
                g.setm(a, c, ARROW); changed = True; break
    # R3
    for d, b in [(d, b) for d in N for b in N if g.adj(d, b)]:
        if g.mark(d, b) != CIRCLE: continue
        for a, c in itertools.combinations(g.nbrs(b), 2):
            if a == d or c == d or g.adj(a, c): continue
            if g.mark(a, b) == ARROW and g.mark(c, b) == ARROW and g.adj(a, d) and g.adj(c, d) \
                    and g.mark(a, d) == CIRCLE and g.mark(c, d) == CIRCLE:
                g.setm(d, b, ARROW); changed = True; break
    # R4
    for b, c in [(b, c) for b in N for c in N if g.adj(b, c)]:
        if g.mark(c, b) != CIRCLE: continue  # b o-* c : mark at b on edge b-c
        for a in g.nbrs(b):
            if a == c: continue
            if not (g.mark(b, a) == ARROW and g.mark(a, c) == ARROW and g.mark(c, a) == TAIL): continue
            # BFS back from a
            frontier = [(a, b, frozenset([b, a]))]
            found = None
            while frontier and found is None:
                w, prev, vis = frontier.pop(0)
                for d in g.nbrs(w):
                    if d in vis or d == c: continue
                    if g.mark(d, w) != ARROW: continue
                    if not g.adj(d, c):
                        found = d; break
                    if g.mark(d, c) == ARROW and g.mark(c, d) == TAIL and g.mark(w, d) == ARROW:
                        frontier.append((d, w, vis | {d}))
            if found is not None:
                if b in seps.get(frozenset((found, c)), []):
                    g.setm(c, b, TAIL); g.setm(b, c, ARROW)
                else:
                    g.setm(a, b, ARROW); g.setm(c, b, ARROW); g.setm(b, c, ARROW)
                changed = True
                break
    return changed


def rules(g, seps, selection=False):
    if selection:
        # Zhang (2008): R1-R4 to a fixpoint (arrowheads are then final),
        # R5, then R6-R7 with the rest.
        while rules_r1_r4(g, seps):
            pass
        while rule_r5(g):
            pass
    changed = True
    while changed:
        changed = False
        N = g.nodes
        # R1
        for a, b in [(a, b) for a in N for b in N if g.adj(a, b)]:
            if g.mark(a, b) != ARROW: continue
            for c in g.nbrs(b):
                if c != a and not g.adj(a, c) and g.mark(c, b) == CIRCLE:
                    g.setm(c, b, TAIL); g.setm(b, c, ARROW); changed = True
        # R2
        for a, c in [(a, c) for a in N for c in N if g.adj(a, c)]:
            if g.mark(a, c) != CIRCLE: continue
            for b in g.nbrs(a):
                if b == c or not g.adj(b, c): continue
                c1 = g.mark(b, a) == TAIL and g.mark(a, b) == ARROW and g.mark(b, c) == ARROW
                c2 = g.mark(a, b) == ARROW and g.mark(c, b) == TAIL and g.mark(b, c) == ARROW
                if c1 or c2:
                    g.setm(a, c, ARROW); changed = True; break
        # R3
        for d, b in [(d, b) for d in N for b in N if g.adj(d, b)]:
            if g.mark(d, b) != CIRCLE: continue
            for a, c in itertools.combinations(g.nbrs(b), 2):
                if a == d or c == d or g.adj(a, c): continue
                if g.mark(a, b) == ARROW and g.mark(c, b) == ARROW and g.adj(a, d) and g.adj(c, d) \
                        and g.mark(a, d) == CIRCLE and g.mark(c, d) == CIRCLE:
                    g.setm(d, b, ARROW); changed = True; break
        # R4
        for b, c in [(b, c) for b in N for c in N if g.adj(b, c)]:
            if g.mark(c, b) != CIRCLE: continue  # b o-* c : mark at b on edge b-c
            for a in g.nbrs(b):
                if a == c: continue
                if not (g.mark(b, a) == ARROW and g.mark(a, c) == ARROW and g.mark(c, a) == TAIL): continue
                # BFS back from a
                frontier = [(a, b, frozenset([b, a]))]
                found = None
                while frontier and found is None:
                    w, prev, vis = frontier.pop(0)
                    for d in g.nbrs(w):
                        if d in vis or d == c: continue
                        if g.mark(d, w) != ARROW: continue
                        if not g.adj(d, c):
                            found = d; break
                        if g.mark(d, c) == ARROW and g.mark(c, d) == TAIL and g.mark(w, d) == ARROW:
                            frontier.append((d, w, vis | {d}))
                if found is not None:
                    if b in seps.get(frozenset((found, c)), []):
                        g.setm(c, b, TAIL); g.setm(b, c, ARROW)
                    else:
                        g.setm(a, b, ARROW); g.setm(c, b, ARROW); g.setm(b, c, ARROW)
                    changed = True
                    break
        # R8, R9, R10 on a o-> c
        for a, c in [(a, c) for a in N for c in N if g.adj(a, c)]:
            if not (g.mark(c, a) == CIRCLE and g.mark(a, c) == ARROW): continue
            fire = False
            for b in g.nbrs(a):  # R8
                if b == c or not g.adj(b, c): continue
                if g.mark(b, c) == ARROW and g.mark(c, b) == TAIL and g.mark(a, b) == ARROW and \
                        g.mark(b, a) in (TAIL, CIRCLE) and (g.mark(b, a) == TAIL or True):
                    # a -> b or a -o b : mark at a TAIL, mark at b ARROW (->) or CIRCLE (-o)
                    pass
            for b in g.nbrs(a):
                if b == c or not g.adj(b, c): continue
                if g.mark(b, a) == TAIL and g.mark(a, b) in (ARROW, CIRCLE) and \
                        g.mark(c, b) == TAIL and g.mark(b, c) == ARROW:
                    fire = True; break
            if not fire:  # R9
                if uncovered_pd_paths_exist(g, a, c, lambda u1: not g.adj(u1, c)):
                    fire = True
            if not fire:  # R10
                parents = [v for v in g.nbrs(c) if v != a and g.mark(c, v) == TAIL and g.mark(v, c) == ARROW]
                for b, d in itertools.combinations(parents, 2):
                    s1 = uncovered_pd_paths_exist(g, a, b, lambda u: True) | ({b} if g.adj(a, b) and g.mark(b, a) != ARROW and g.mark(a, b) != TAIL else set())
                    s2 = uncovered_pd_paths_exist(g, a, d, lambda u: True) | ({d} if g.adj(a, d) and g.mark(d, a) != ARROW and g.mark(a, d) != TAIL else set())
                    if any(m != w and not g.adj(m, w) for m in s1 for w in s2):
                        fire = True; break
            if fire:
                g.setm(c, a, TAIL); changed = True
        if selection and rule_r6_r7(g):
            changed = True


def fci(nodes, indep, max_pds=99, selection=False):
    g, seps = skeleton(nodes, indep)
    orient_colliders(g, seps)
    pds_phase(g, seps, indep, max_pds)
    for (a, b) in list(g.m): g.m[(a, b)] = CIRCLE
    orient_colliders(g, seps)
    rules(g, seps, selection)
    return g


# ---- d-separation oracle ----
def ancestors(dag, xs):
    out = set(xs); stack = list(xs)
    while stack:
        v = stack.pop()
        for p in dag.get('pa', {}).get(v, []):
            if p not in out: out.add(p); stack.append(p)
    return out


def dsep(pa, x, y, z):
    # moralised ancestral graph
    anc = set([x, y] + list(z)); stack = list(anc)
    while stack:
        v = stack.pop()
        for p in pa.get(v, []):
            if p not in anc: anc.add(p); stack.append(p)
    und = {v: set() for v in anc}
    for v in anc:
        ps = [p for p in pa.get(v, []) if p in anc]
        for p in ps: und[v].add(p); und[p].add(v)
        for p, q in itertools.combinations(ps, 2): und[p].add(q); und[q].add(p)
    seen = {x}; stack = [x]
    while stack:
        v = stack.pop()
        if v == y: return False
        for w in und[v]:
            if w not in seen and w not in z: seen.add(w); stack.append(w)
    return True


SYM = {(CIRCLE, CIRCLE): 'o-o', (CIRCLE, ARROW): 'o->', (ARROW, CIRCLE): '<-o', (TAIL, ARROW): '->',
       (ARROW, TAIL): '<-', (ARROW, ARROW): '<->', (TAIL, TAIL): '--', (TAIL, CIRCLE): '-o', (CIRCLE, TAIL): 'o-'}


def edges(g):
    out = set()
    for a, b in itertools.combinations(g.nodes, 2):
        if g.adj(a, b): out.add((a, SYM[(g.mark(b, a), g.mark(a, b))], b))
    return out


