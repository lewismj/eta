"""Completeness check of the FCI prototype: compare with the true PAG.

True PAG by brute force. From a DAG with latents and selection variables S
(always conditioned on, never observed):
  1. the true MAG over the observed nodes: a, b adjacent iff no set Z of
     observed nodes d-separates them given Z and S; mark at b is a tail
     iff b is an ancestor of a or of S, else an arrowhead (a tail at both
     ends is an undirected edge, which only selection produces);
  2. enumerate every MAG with that skeleton (each edge ->, <- or <->, and
     -- when selection is allowed), keep the ancestral ones with the same
     m-separations;
  3. a mark is decided iff it is the same in all of them, else a circle.
FCI is complete iff its output equals this PAG.

Usage: true_pag.py seed count [emit-file] [latent | selection | allow-selection]
  latent           hidden common causes, no selection (FCI without R5-R7)
  selection        a selection node (a common effect of observed nodes),
                   sometimes a hidden cause too; FCI with R5-R7
  allow-selection  the default graphs, but FCI with R5-R7 and the PAG of
                   the larger class that allows selection
"""
import itertools, random, sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fci_reference as F

TAIL, ARROW, CIRCLE = F.TAIL, F.ARROW, F.CIRCLE


def dag_anc(pa, x):
    seen, stack = set(), [x]
    while stack:
        for p in pa[stack.pop()]:
            if p not in seen:
                seen.add(p); stack.append(p)
    return seen


def mag_parents(nodes, mk, v):
    return [a for a in nodes if (a, v) in mk and mk[(a, v)] == ARROW and mk[(v, a)] == TAIL]


def mag_anc(nodes, mk, x):
    seen, stack = set(), [x]
    while stack:
        for p in mag_parents(nodes, mk, stack.pop()):
            if p not in seen:
                seen.add(p); stack.append(p)
    return seen


def ancestral(nodes, mk):
    anc = {v: mag_anc(nodes, mk, v) for v in nodes}
    if any(v in anc[v] for v in nodes):
        return None
    for (a, b), m in mk.items():
        if m == ARROW and b in anc[a]:     # arrowhead at an ancestor
            return None
    # an undirected edge's ends have no parents and no spouses
    for (a, b), m in mk.items():
        if m == TAIL and mk[(b, a)] == TAIL:
            if any(mk[(x, a)] == ARROW for x in nodes if (x, a) in mk):
                return None
            if any(mk[(x, b)] == ARROW for x in nodes if (x, b) in mk):
                return None
    return anc


def m_connected(nodes, mk, anc, x, y, z):
    zset = set(z)
    an_z = set(zset)
    for v in zset:
        an_z |= anc[v]
    nb = {v: [w for w in nodes if (v, w) in mk] for v in nodes}
    start = [(w, mk[(x, w)] == ARROW) for w in nb[x]]
    seen = set()
    stack = list(start)
    while stack:
        v, into = stack.pop()
        if v == y:
            return True
        if (v, into) in seen:
            continue
        seen.add((v, into))
        for w in nb[v]:
            if w == x:
                continue
            collider = into and mk[(w, v)] == ARROW
            if collider and v not in an_z:
                continue
            if not collider and v in zset:
                continue
            stack.append((w, mk[(v, w)] == ARROW))
    return False


def true_pag(pa, obs, max_edges=8, sel=(), allow_sel=False):
    sel = list(sel)
    dsep = lambda a, b, s: F.dsep(pa, a, b, list(s) + sel)
    adj = []
    for a, b in itertools.combinations(obs, 2):
        rest = [v for v in obs if v not in (a, b)]
        if not any(dsep(a, b, s) for k in range(len(rest) + 1) for s in itertools.combinations(rest, k)):
            adj.append((a, b))
    if len(adj) > max_edges:
        return None, 0
    A = {v: dag_anc(pa, v) for v in obs}
    AS = set()
    for v in sel:
        AS |= dag_anc(pa, v)
    true_mk = {}
    for a, b in adj:
        true_mk[(a, b)] = TAIL if (b in A[a] or b in AS) else ARROW
        true_mk[(b, a)] = TAIL if (a in A[b] or a in AS) else ARROW
    # independence model to match: nonadjacent pairs, every conditioning set
    stmts = []
    for a, b in itertools.combinations(obs, 2):
        if (a, b) in adj:
            continue
        rest = [v for v in obs if v not in (a, b)]
        for k in range(len(rest) + 1):
            for s in itertools.combinations(rest, k):
                stmts.append((a, b, s, dsep(a, b, s)))
    # sanity: the true MAG reproduces the DAG's d-separations
    anc0 = ancestral(obs, true_mk)
    assert anc0 is not None, 'true MAG not ancestral'
    for a, b, s, ind in stmts:
        assert m_connected(obs, true_mk, anc0, a, b, s) != ind, 'true MAG m-sep mismatch'
    # unshielded triples a - c - b: equivalent MAGs agree on colliders there
    # (a necessary condition, used only to prune before the full check)
    adjset = set(adj) | {(b, a) for a, b in adj}
    triples = [(a, c, b) for c in obs for a, b in itertools.combinations(obs, 2)
               if (a, c) in adjset and (b, c) in adjset and (a, b) not in adjset]
    is_col = lambda mk, a, c, b: mk[(a, c)] == ARROW and mk[(b, c)] == ARROW
    true_cols = [is_col(true_mk, *t) for t in triples]
    seen_marks = {k: set() for k in true_mk}
    count = 0
    choices = [(TAIL, ARROW), (ARROW, TAIL), (ARROW, ARROW)]  # (mark at a, mark at b)
    if allow_sel or sel:
        choices.append((TAIL, TAIL))
    for combo in itertools.product(choices, repeat=len(adj)):
        mk = {}
        for (a, b), (ma, mb) in zip(adj, combo):
            mk[(b, a)] = ma; mk[(a, b)] = mb
        if any(is_col(mk, *t) != c for t, c in zip(triples, true_cols)):
            continue
        anc = ancestral(obs, mk)
        if anc is None:
            continue
        if all(m_connected(obs, mk, anc, a, b, s) != ind for a, b, s, ind in stmts):
            count += 1
            for k in mk:
                seen_marks[k].add(mk[k])
    pag = {k: (next(iter(v)) if len(v) == 1 else CIRCLE) for k, v in seen_marks.items()}
    return pag, count


def random_latent_case(rnd):
    # sparse observed DAG plus 1-2 hidden common causes of random pairs
    n = rnd.randint(4, 6)
    names = ['v%d' % i for i in range(n)]
    p = rnd.uniform(0.15, 0.4)
    pa = {v: [names[j] for j in range(i) if rnd.random() < p] for i, v in enumerate(names)}
    lat = []
    for k in range(rnd.randint(1, 2)):
        a, b = rnd.sample(names, 2)
        h = 'h%d' % k
        pa[h] = []
        pa[a] = pa[a] + [h]
        pa[b] = pa[b] + [h]
        lat.append(h)
    return pa, lat, names


def random_selection_case(rnd):
    # observed DAG; 1-4 selection nodes s0.., each a common effect of 2-3
    # observed nodes (survival depending on them; several, so that chains
    # and cycles of undirected edges occur); sometimes a hidden common cause
    n = rnd.randint(4, 6)
    names = ['v%d' % i for i in range(n)]
    p = rnd.uniform(0.0, 0.3)
    pa = {v: [names[j] for j in range(i) if rnd.random() < p] for i, v in enumerate(names)}
    for k in range(rnd.randint(1, 4)):
        pa['s%d' % k] = rnd.sample(names, 2 if rnd.random() < 0.8 else 3)
    lat = []
    if rnd.random() < 0.4:
        a, b = rnd.sample(names, 2)
        pa['h0'] = []
        pa[a] = pa[a] + ['h0']
        pa[b] = pa[b] + ['h0']
        lat.append('h0')
    return pa, lat + ['s0'], names


def random_case(rnd):
    if MODE == 'selection':
        return random_selection_case(rnd)
    if MODE == 'latent':
        return random_latent_case(rnd)
    n = rnd.randint(4, 8)
    names = ['v%d' % i for i in range(n)]
    p = rnd.uniform(0.25, 0.6)
    pa = {v: [names[j] for j in range(i) if rnd.random() < p] for i, v in enumerate(names)}
    # latents: up to two nodes with at least two children
    kids = {v: [w for w in names if v in pa[w]] for v in names}
    lat = [v for v in names if len(kids[v]) >= 2 and rnd.random() < 0.5][:2]
    obs = [v for v in names if v not in lat]
    return pa, lat, obs


MODE = 'default'   # 'latent', 'selection' or 'allow-selection'


def selection_nodes(pa):
    return [v for v in pa if v.startswith('s')]


def main(seed, count, emit=None):
    rnd = random.Random(seed)
    done = bad = skipped = circles = decided = undirected = 0
    cases = []
    while done < count:
        pa, lat, obs = random_case(rnd)
        if len(obs) < 3 or len(obs) > 6:
            skipped += 1; continue
        sel = selection_nodes(pa)
        allow = MODE in ('selection', 'allow-selection')
        truth, nmags = true_pag(pa, obs, sel=sel, allow_sel=allow)
        if truth is None:
            skipped += 1; continue
        indep = lambda x, y, s: F.dsep(pa, x, y, list(s) + sel)
        g = F.fci(obs, indep, selection=allow)
        done += 1
        mine = {k: v for k, v in g.m.items() if v != F.NONE}
        for v in truth.values():
            if v == CIRCLE: circles += 1
            else: decided += 1
        if mine != truth:
            bad += 1
            print('DIFF', pa, 'latent', lat)
            for k in sorted(set(mine) | set(truth)):
                if mine.get(k) != truth.get(k):
                    print('   mark at', k[1], 'on', k, 'mine', mine.get(k), 'truth', truth.get(k))
        cases.append((pa, lat, obs, truth))
        undirected += sum(1 for (a, b), m in truth.items() if a < b and m == TAIL and truth[(b, a)] == TAIL)
    print('mode:', MODE, 'graphs:', done, 'skipped:', skipped, 'true marks decided:', decided, 'circles:', circles,
          'undirected edges:', undirected, 'differences:', bad)
    if emit:
        write_eta(cases, emit)


SYM = {CIRCLE: 'o', ARROW: '>', TAIL: '-'}


def edge_list(truth, obs):
    out = []
    for a, b in itertools.combinations(sorted(obs), 2):
        if (a, b) not in truth:
            continue
        ma, mb = truth[(b, a)], truth[(a, b)]   # mark at a, mark at b
        # same canonical form as %pag-edges in learn.eta
        if ma == CIRCLE and mb == CIRCLE: e = (a, 'o-o', b)
        elif ma == CIRCLE and mb == ARROW: e = (a, 'o->', b)
        elif ma == ARROW and mb == CIRCLE: e = (b, 'o->', a)
        elif ma == TAIL and mb == ARROW: e = (a, '->', b)
        elif ma == ARROW and mb == TAIL: e = (b, '->', a)
        elif ma == ARROW and mb == ARROW: e = (a, '<->', b)
        elif ma == TAIL and mb == TAIL: e = (a, '--', b)
        elif ma == TAIL and mb == CIRCLE: e = (a, '-o', b)
        else: e = (b, '-o', a)
        out.append(e)
    # learn.eta sorts by from, then kind, then to (string order)
    return sorted(out, key=lambda e: (e[0], e[1], e[2]))


def write_eta(cases, path):
    lines = []
    for pa, lat, obs, truth in cases:
        dag = ' '.join('(%s -> %s)' % (p, v) for v in sorted(pa) for p in pa[v])
        edges = ' '.join('(%s "%s" %s)' % e for e in edge_list(truth, obs))
        sel = ''
        if MODE in ('selection', 'allow-selection'):
            # a fourth list: the selection nodes, always conditioned on
            sel = " '(%s)" % ' '.join(selection_nodes(pa))
        lines.append('        (list \'(%s) \'(%s) \'(%s)%s)' % (' '.join(sorted(obs)), dag, edges, sel))
    open(path, 'w', newline='\n').write('\n'.join(lines) + '\n')


if __name__ == '__main__':
    for mode in ('latent', 'selection', 'allow-selection'):
        if mode in sys.argv:
            sys.argv.remove(mode)
            MODE = mode
    main(int(sys.argv[1]), int(sys.argv[2]), sys.argv[3] if len(sys.argv) > 3 else None)
