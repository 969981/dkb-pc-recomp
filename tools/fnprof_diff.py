#!/usr/bin/env python3
"""Which guest functions run only in some windows of a DKB_FNPROF run (docs/dkb-testing.md "Function profiler").

Reads the tsv the game writes (`<label>\t<module+offset>\t<cumulative count>`, one dump per window, each dump the counts
at the end of the window it is labelled with), subtracts consecutive dumps into per-window counts, and lists the
functions with hits in every --in window and none in any --out window (--reverse: the other way round).

    python tools/fnprof_diff.py logs/fnprof.tsv --in map --out before,after
"""
import argparse
import collections
import sys


def windows(lines):
    """[(label, {function: count in that window})] in file order; a repeated label stays a separate window."""
    out, prev, cur, label = [], {}, {}, None
    for ln in lines:
        p = ln.rstrip('\n').split('\t')
        if len(p) != 3 or p[1].startswith('#'):
            continue
        if label is not None and p[0] != label:
            out.append((label, cur)); cur = {}
        label = p[0]
        cur[p[1]] = int(p[2])
    if label is not None:
        out.append((label, cur))
    res = []
    for lab, cum in out:
        res.append((lab, {f: n - prev.get(f, 0) for f, n in cum.items() if n > prev.get(f, 0)}))
        prev = cum
    return res


def select(wins, ins, outs, reverse=False):
    """Functions hit in all `ins` windows and in none of `outs`, [(function, summed in-count)] by count, highest first."""
    if reverse:
        ins, outs = outs, ins
    by = collections.defaultdict(list)
    for lab, c in wins:
        by[lab].append(c)
    for lab in ins + outs:
        if lab not in by:
            sys.exit('fnprof_diff: no window named %s (have: %s)' % (lab, ', '.join(by)))
    def total(lab, f):
        return sum(c.get(f, 0) for c in by[lab])
    cand = set().union(*(c.keys() for lab in ins for c in by[lab]))
    hits = [(f, sum(total(lab, f) for lab in ins)) for f in cand
            if all(total(lab, f) for lab in ins) and not any(total(lab, f) for lab in outs)]
    return sorted(hits, key=lambda h: (-h[1], h[0]))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('tsv')
    ap.add_argument('--in', dest='ins', required=True, help='window labels where the function must run')
    ap.add_argument('--out', dest='outs', required=True, help='window labels where it must not')
    ap.add_argument('--reverse', action='store_true', help='swap --in and --out')
    a = ap.parse_args()
    with open(a.tsv, encoding='utf-8') as f:
        wins = windows(f)
    for fn, n in select(wins, a.ins.split(','), a.outs.split(','), a.reverse):
        print('%10d  %s' % (n, fn))


if __name__ == '__main__':
    main()
