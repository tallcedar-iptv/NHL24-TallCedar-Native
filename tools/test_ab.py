#!/usr/bin/env python3
"""Tests for tools/ab.py with made-up logs:  python tools/test_ab.py
A known 10% gain must be reported as such, no difference must give "no difference", and a log
without a test (ab_side -1 everywhere) must give "cannot tell"."""
import contextlib
import io
import os
import random
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ab  # noqa: E402

HEAD = ['frame', 't_s', 'dt_ms', 'draws', 'gpu_thr_ms', 'file_kb', 'flags', 'ab_side']


def make(folder, gain, period=60.0, minutes=40, per_return=False, seed=7):
    rnd = random.Random(seed)
    rates = [(5.0, 0)]
    t, n, side, rows = 10.0, 0, 0, []
    ret = 0
    while t < minutes * 60:
        # a cutscene of 20 s every 90 s, then a return to play
        phase = (t % 90.0)
        cut = phase >= 70.0
        if per_return and not cut and rows and rows[-1][1] >= 0 and (t % 90.0) < 0.02:
            pass
        if per_return:
            side = ret & 1
        else:
            side = int(t // period) & 1
        draws = rnd.choice([700, 900, 1100, 1300, 1500, 2100])
        base = 16.7 if draws < 2000 else 30.0
        dt = base * (1 + rnd.gauss(0, 0.04))
        if side == 1:
            dt *= (1 - gain)
        if not cut and phase < 0.3 and t > 20:
            dt = 100 * (1 - gain if side == 1 else 1) * (1 + rnd.gauss(0, 0.05))  # puck-drop freeze
        n += 1
        rows.append([n, round(t, 3), round(dt, 2), draws, round(dt * 0.8, 2), 0, '', side])
        t += dt / 1000
        new_cut = (t % 90.0) >= 70.0
        if new_cut != cut:
            rates.append((round(t, 3), 1 if new_cut else 0))
            if not new_cut:
                ret += 1
    with open(os.path.join(folder, 'nhl24_frames.csv'), 'w', newline='\n') as f:
        f.write(','.join(HEAD) + '\n')
        for r in rows:
            f.write(','.join(str(x) for x in r) + '\n')
    with open(os.path.join(folder, 'nhl24_diag.log'), 'w', newline='\n') as f:
        for tt, r in rates:
            f.write(f'[{tt:9.3f}] videoout: sceVideoOutSetFlipRate {r} (0 = 60 Hz, 1 = 30 Hz, 2 = 20 Hz)\n')


def run(folder):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        ab.main(folder)
    return out.getvalue()


def main():
    failures = 0
    with tempfile.TemporaryDirectory() as d:
        make(d, 0.10)
        text = run(d)
        play = text.split('play (60 Hz')[1].split('\n')[1]
        ok = 'better with the switch on' in play and ('-10.' in play or '-9.' in play)
        print('10% gain:', 'PASS' if ok else 'FAIL', '|', play.strip())
        failures += not ok
    with tempfile.TemporaryDirectory() as d:
        make(d, 0.0)
        text = run(d)
        play = text.split('play (60 Hz')[1].split('\n')[1]
        ok = 'no difference' in play
        print('no gain:', 'PASS' if ok else 'FAIL', '|', play.strip())
        failures += not ok
    with tempfile.TemporaryDirectory() as d:
        make(d, 0.10, per_return=True)
        text = run(d)
        line = text.split('returns to play')[1].split('\n')[1]
        ok = 'better with the switch on' in line
        print('per return, 10% gain:', 'PASS' if ok else 'FAIL', '|', line.strip())
        failures += not ok
    with tempfile.TemporaryDirectory() as d:
        make(d, 0.10, minutes=3)
        text = run(d)
        ok = 'cannot tell' in text.split('play (60 Hz')[1].split('\n')[1]
        print('too short:', 'PASS' if ok else 'FAIL')
        failures += not ok
    with tempfile.TemporaryDirectory() as d:
        make(d, 0.0)
        p = os.path.join(d, 'nhl24_frames.csv')
        lines = open(p).read().splitlines()
        with open(p, 'w', newline='\n') as f:
            f.write(lines[0] + '\n')
            for ln in lines[1:]:
                f.write(ln.rsplit(',', 1)[0] + ',-1\n')
        text = run(d)
        ok = 'cannot tell: no frame has a side' in text
        print('variable unset:', 'PASS' if ok else 'FAIL')
        failures += not ok
    with tempfile.TemporaryDirectory() as d:
        make(d, 0.10)
        p = os.path.join(d, 'nhl24_frames.csv')
        lines = open(p).read().splitlines()
        with open(p, 'w', newline='\n') as f:   # the second group's column beside an unused first
            f.write(lines[0].replace(',ab_side', ',ab_side,ab_side2') + '\n')
            for ln in lines[1:]:
                head, side = ln.rsplit(',', 1)
                f.write(f'{head},-1,{side}\n')
        ab.SIDE = 'ab_side2'
        try:
            text = run(d)
        finally:
            ab.SIDE = 'ab_side'
        play = text.split('play (60 Hz')[1].split('\n')[1]
        ok = 'better with the switch on' in play
        print('second group:', 'PASS' if ok else 'FAIL')
        failures += not ok
    print('failures:', failures)
    return failures


if __name__ == '__main__':
    sys.exit(1 if main() else 0)
