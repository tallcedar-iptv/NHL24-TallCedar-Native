#!/usr/bin/env python3
"""Compares the two sides of an NHLPORT_AB test in one game (nhl24_frames.csv + nhl24_diag.log).

    python tools/ab.py <folder with nhl24_frames.csv and nhl24_diag.log> [--second]

--second reads the second test group (NHLPORT_AB="A:play;B:60", column ab_side2).

Columns are read by name. Frames are compared only against frames of the other side with a similar
number of draws (bins of 400 draws), separately for play (the game asks for 60 Hz) and for cutscenes
and replays (30 Hz). Frames within 1 s of a 4 MB file read are left out, as in the pack's tools.

Frames next to each other are not independent, so the unit of the comparison is a stretch of one
side (a clock period, or one return to play), not a frame. The range is a 95% bootstrap range over
those stretches. With fewer than 4 stretches or 300 frames on a side it prints "cannot tell".
A range that holds 0 prints "no difference" (with the range: a wide one means "not enough data").

For a test that switches after every return to play (5 s later, so a replay and its face-off have one side), it also compares the worst frame in the first
3 s after each return that lasts more than 8 s (the puck-drop freeze).
"""
import bisect
import csv
import os
import random
import re
import sys

MIN_STRETCHES = 4
MIN_FRAMES = 300
BIN = 400
BOOT = 2000


def flip_rates(diag):
    out = []
    if not os.path.exists(diag):
        return out
    with open(diag, encoding='utf-8', errors='replace') as f:
        for line in f:
            m = re.search(r'\[ *([\d.]+)\] videoout: sceVideoOutSetFlipRate (\d)', line)
            if m:
                out.append((float(m[1]), int(m[2])))
    return out


SIDE = 'ab_side'


def read_frames(path):
    with open(path, encoding='utf-8', errors='replace', newline='') as f:
        r = csv.reader(f)
        head = next(r)
        if SIDE not in head:
            raise SystemExit(f'this frame log has no {SIDE} column: it was not written by a build with NHLPORT_AB')
        ix = {k: head.index(k) for k in ('t_s', 'dt_ms', 'draws', 'gpu_thr_ms', 'file_kb')}
        ix['ab_side'] = head.index(SIDE)
        rows = []
        for x in r:
            if len(x) != len(head):
                continue
            try:
                rows.append({k: float(x[i]) for k, i in ix.items()})
            except ValueError:
                continue
    return rows


def stretches(rows):
    """Consecutive runs of one side: list of (side, [rows])."""
    out = []
    for v in rows:
        s = int(v['ab_side'])
        if s < 0:
            continue
        if not out or out[-1][0] != s:
            out.append((s, []))
        out[-1][1].append(v)
    return out


def boot_range(a, b, stat):
    """95% range of stat(b) - stat(a) relative to stat(a), resampling whole stretches."""
    rnd = random.Random(1)
    vals = []
    for _ in range(BOOT):
        aa = [rnd.choice(a) for _ in a]
        bb = [rnd.choice(b) for _ in b]
        base = stat(aa)
        if base:
            vals.append((stat(bb) - base) / base)
    vals.sort()
    return vals[int(len(vals) * .025)], vals[int(len(vals) * .975)]


def compare(label, groups, metric, lower_is_better=True):
    """groups: list of (side, [rows]) already limited to one kind of frames. Each row has 'bin'.
    Residual of each frame = metric - mean of its draw bin over both sides; a stretch's value is its
    mean residual; the difference is expressed relative to the overall mean."""
    frames = [v for _, g in groups for v in g]
    n_side = [sum(len(g) for s, g in groups if s == k) for k in (0, 1)]
    st = [[g for s, g in groups if s == k and g] for k in (0, 1)]
    if min(n_side) < MIN_FRAMES or min(len(x) for x in st) < MIN_STRETCHES:
        print(f'  {label}: cannot tell (frames off {n_side[0]}, on {n_side[1]}; stretches off {len(st[0])}, on {len(st[1])})')
        return None
    sums, counts = {}, {}
    for v in frames:
        sums[v['bin']] = sums.get(v['bin'], 0) + metric(v)
        counts[v['bin']] = counts.get(v['bin'], 0) + 1
    # bins that one side never reached say nothing about the difference
    both = {b for b in counts if any(v['bin'] == b for v in frames if v['side'] == 0) and
            any(v['bin'] == b for v in frames if v['side'] == 1)}
    mean = {b: sums[b] / counts[b] for b in counts}
    overall = sum(metric(v) for v in frames if v['bin'] in both) / max(1, sum(1 for v in frames if v['bin'] in both))

    def unit(g):
        r = [(metric(v) - mean[v['bin']], 1) for v in g if v['bin'] in both]
        return (sum(x for x, _ in r), len(r))
    units = [[unit(g) for g in st[k]] for k in (0, 1)]
    units = [[u for u in side if u[1]] for side in units]
    if min(len(x) for x in units) < MIN_STRETCHES:
        print(f'  {label}: cannot tell (too few stretches in draw ranges that both sides reached)')
        return None

    def stat(us):
        n = sum(c for _, c in us)
        return overall + (sum(s for s, _ in us) / n if n else 0)
    off, on = stat(units[0]), stat(units[1])
    lo, hi = boot_range(units[0], units[1], stat)
    rel = (on - off) / off if off else 0
    word = 'no difference' if lo <= 0 <= hi else (
        ('better' if (rel < 0) == lower_is_better else 'worse') + ' with the switch on')
    print(f'  {label}: off {off:.3f}, on {on:.3f}, difference {100 * rel:+.1f}% (range {100 * lo:+.1f}% to {100 * hi:+.1f}%): {word}'
          f'  [frames off {n_side[0]} on {n_side[1]}, stretches off {len(units[0])} on {len(units[1])}]')
    return rel, lo, hi, word


def returns(rows, rates):
    ev = [t for i, (t, r) in enumerate(rates) if r == 0 and i and rates[i - 1][1] == 1 and
          (i + 1 == len(rates) or rates[i + 1][0] - t > 8)]
    ts = [v['t_s'] for v in rows]
    out = []
    for t in ev:
        i = bisect.bisect_left(ts, t - 0.5)
        w, side = None, None
        while i < len(rows) and rows[i]['t_s'] < t + 3:
            v = rows[i]
            if v['t_s'] >= t and side is None and v['ab_side'] >= 0:
                side = int(v['ab_side'])
            if w is None or v['dt_ms'] > w:
                w = v['dt_ms']
            i += 1
        if w is not None and side is not None:
            out.append((side, w))
    return out


def median(a):
    a = sorted(a)
    return a[len(a) // 2] if a else 0


def main(folder):
    rows = read_frames(os.path.join(folder, 'nhl24_frames.csv'))
    rates = flip_rates(os.path.join(folder, 'nhl24_diag.log'))
    rt = [r[0] for r in rates]
    loads = [v['t_s'] for v in rows if v['file_kb'] >= 4096]
    tested = [v for v in rows if v['ab_side'] >= 0]
    print(f'frames {len(rows)}, in the test {len(tested)}, flip rate changes {len(rates)}')
    if not tested:
        print('cannot tell: no frame has a side (NHLPORT_AB was not set)')
        return

    def near_load(t):
        i = bisect.bisect_left(loads, t - 1)
        return i < len(loads) and loads[i] <= t + 1

    def rate(t):
        i = bisect.bisect_right(rt, t) - 1
        return rates[i][1] if i >= 0 else 0
    for v in tested:
        v['side'] = int(v['ab_side'])
        v['bin'] = min(int(v['draws'] // BIN) * BIN, 3200)
    for kind, want in (('play (60 Hz, 500+ draws)', 0), ('cutscenes and replays (30 Hz)', 1)):
        sel = [v for v in tested if not near_load(v['t_s']) and
               (rate(v['t_s']) == want) and (want == 1 or v['draws'] >= 500)]
        groups = [(s, g) for s, g in stretches(sel)]
        print(kind)
        compare('frame time ms', groups, lambda v: v['dt_ms'])
        compare('frames over 25 ms (share)', groups, lambda v: 1.0 if v['dt_ms'] > 25 else 0.0)
        compare('drawing thread ms', groups, lambda v: v['gpu_thr_ms'])
    back = returns(rows, rates)
    if back:
        off = [w for s, w in back if s == 0]
        on = [w for s, w in back if s == 1]
        print('returns to play (worst frame in the first 3 s)')
        if min(len(off), len(on)) < MIN_STRETCHES:
            print(f'  cannot tell (returns off {len(off)}, on {len(on)})')
        else:
            lo, hi = boot_range([[x] for x in off], [[x] for x in on], lambda us: median([u[0] for u in us]))
            m0, m1 = median(off), median(on)
            rel = (m1 - m0) / m0 if m0 else 0
            word = 'no difference' if lo <= 0 <= hi else ('better' if rel < 0 else 'worse') + ' with the switch on'
            print(f'  median off {m0:.0f} ms ({len(off)} returns), on {m1:.0f} ms ({len(on)} returns), '
                  f'difference {100 * rel:+.0f}% (range {100 * lo:+.0f}% to {100 * hi:+.0f}%): {word}')


if __name__ == '__main__':
    args = sys.argv[1:]
    if '--second' in args:
        args.remove('--second')
        SIDE = 'ab_side2'
    if len(args) != 1:
        raise SystemExit(__doc__)
    main(args[0])
