#!/usr/bin/env python3
"""How much of a real workload's executed work do the benchmark kernels exercise?

    kernel-coverage.py --kernels K1.census:K1.qjsprof [K2...] --rows R1.census:R1.qjsprof [R2...] [--top N] [--min-w W]

A QJS_AOT_CENSUS log lists, per lowered instruction, the opcode, the emitter that took it and the helpers
its lowering calls (its signature). A profile gives each (function, pc) its executed count. Weighting the
signatures by count gives each file a distribution of executed work over signatures.

A signature is covered when the kernel files together execute it at least W times (default 1000). For each
row the report prints the share of its executed work whose signature no kernel covers, and the largest
uncovered signatures: each one is a mechanism the real workload runs and no kernel measures.
"""
import argparse, collections, sys, os

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from census import load_counts, count_at


def weights(census, profile):
    runs, _ = load_counts(profile)
    inst = collections.defaultdict(list)
    for l in open(census, errors='replace'):
        p = l.split()
        if len(p) < 11 or p[0] != 'C':
            continue
        dg, pc, rop, kind, marks = p[1], int(p[2]), p[3], p[10], p[9]
        inst[(dg, pc, rop)].append((kind, marks))
    out = collections.defaultdict(float)
    for (dg, pc, rop), lst in inst.items():
        w = count_at(runs, dg, pc)
        if w == 0:
            continue
        for kind, marks in lst:
            out[(rop, kind, marks)] += w / len(lst)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--kernels', nargs='+', required=True)
    ap.add_argument('--rows', nargs='+', required=True)
    ap.add_argument('--top', type=int, default=15)
    ap.add_argument('--min-w', type=float, default=1000)
    a = ap.parse_args()
    kern = collections.defaultdict(float)
    for spec in a.kernels:
        c, p = spec.split(':')
        for k, v in weights(c, p).items():
            kern[k] += v
    for spec in a.rows:
        c, p = spec.split(':')
        w = weights(c, p)
        tot = sum(w.values())
        if tot == 0:
            print('\n== %s: no executed ops (no profile counts matched the census)' % os.path.basename(c))
            continue
        unc = {k: v for k, v in w.items() if kern.get(k, 0) < a.min_w}
        ut = sum(unc.values())
        print('\n== %s: %.3e executed ops, %.1f%% on signatures no kernel covers' % (os.path.basename(c), tot, 100 * ut / tot))
        byop = collections.defaultdict(float)
        for (rop, kind, marks), v in unc.items():
            byop[rop] += v
        print('  uncovered by op: ' + ', '.join('%s %.1f%%' % (o, 100 * v / tot) for o, v in sorted(byop.items(), key=lambda x: -x[1])[:8]))
        for k, v in sorted(unc.items(), key=lambda x: -x[1])[:a.top]:
            print('  %5.2f%%  %-14s %-6s %s' % (100 * v / tot, k[0], k[1], k[2][:90]))


if __name__ == '__main__':
    main()
