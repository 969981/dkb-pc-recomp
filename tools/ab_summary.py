"""In-launch A/B summary of a DKB_AB run (runtime/prof_win.c rt_ab): per perf window of 60 presents wholly in an A or a
B block, the frame interval and the replay time; their means per frame on each side, and B - A. A run without
DKB_TRACE=perf has no perf lines: then the fps lines of 120 presents (frame_rate.c speed_report, which DKB_AB prints on
its own) give the frame interval alone.

usage: ab_summary.py <log> [--skip <seconds>]
"""
import argparse
import re
import sys

LINE = re.compile(r'perf: frame (\d+): interval avg ([0-9.]+) ms .*replay avg ([0-9.]+) ms[^;]*; '
                  r'ab (\d+)/(\d+); world (-?[0-9.]+) s')
FPS = re.compile(r'fps: (\d+) frames in ([0-9.]+) s .*; ab (\d+)/(\d+); world (-?[0-9.]+) s')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('log')
    ap.add_argument('--skip', type=float, default=10, help='seconds of world clock left out after the load')
    a = ap.parse_args()
    side = {0: [], 1: []}
    fps = {0: [], 1: []}   # (frames, interval ms) of the fps lines, for runs without the perf lines
    for line in open(a.log, encoding='utf-8', errors='replace'):
        m = LINE.search(line)
        if m:
            if float(m.group(6)) < a.skip:
                continue
            b, n = int(m.group(4)), int(m.group(5))
            if b and b != n:
                continue   # a window across a block edge
            side[1 if b else 0].append((n, float(m.group(2)), float(m.group(3))))
            continue
        m = FPS.search(line)
        if m and float(m.group(5)) >= a.skip:
            n, b, total = int(m.group(1)), int(m.group(3)), int(m.group(4))
            if n and (not b or b == total):
                fps[1 if b else 0].append((n, float(m.group(2)) * 1000 / n, float('nan')))
    if not (side[0] and side[1]) and fps[0] and fps[1]:
        side = fps
        print('no perf lines: frame interval from the fps lines (120 presents each), no replay time')
    if not side[0] or not side[1]:
        print('no whole A and B windows (DKB_AB unset, or the run too short)')
        return 1
    def means(w):   # per frame over the side's frames: each window weighs its frames
        frames = sum(x[0] for x in w)
        return sum(x[0] * x[1] for x in w) / frames, sum(x[0] * x[2] for x in w) / frames, sum(x[0] * x[1] for x in w) / 1000
    for k, name in ((0, 'A'), (1, 'B')):
        iv, rp, secs = means(side[k])
        rep = '' if rp != rp else f', replay {rp:5.2f} ms'   # nan: fps lines
        print(f'{name}: {len(side[k]):3d} windows ({secs:5.1f} s), interval {iv:6.2f} ms ({1000 / iv:5.1f} fps){rep}')
    (ia, ra, _), (ib, rb, _) = means(side[0]), means(side[1])
    rep = '' if ra != ra else f', replay {rb - ra:+.2f} ms ({100 * (rb - ra) / ra:+.1f}%)'
    print(f'B - A: interval {ib - ia:+.2f} ms ({100 * (ib - ia) / ia:+.1f}%){rep}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
