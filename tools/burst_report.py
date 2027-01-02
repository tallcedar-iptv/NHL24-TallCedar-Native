#!/usr/bin/env python3
"""Sums up the texture burst lines of nhl24_diag.log (NHLPORT_TC_BURST_LOG, smooth pack job 2).

    python tools/burst_report.py <folder with nhl24_diag.log>

Answers job 2's question for one game: were the 250 MB of a puck drop the same textures again
(and who threw them away), or new ones? Prints the bursts, the MB by reason, and the share with
content that was uploaded before in the last 300 s. A/B sides come from nhl24_frames.csv when it
has ab_side (the burst's GPU frame is not the frame row number, so sides are matched by time)."""
import os
import re
import sys

LINE = re.compile(r'\[ *([\d.]+)\] burst: gpu frame (\d+): (\d+) images (\d+) MB; MB by reason:([^;]*); '
                  r'same content uploaded in the last \d+ s: (\d+) MB in (\d+) images')


def read(folder):
    out = []
    with open(os.path.join(folder, 'nhl24_diag.log'), encoding='utf-8', errors='replace') as f:
        for line in f:
            m = LINE.search(line)
            if not m:
                continue
            why = {}
            parts = m[5].split()
            for name, mb in zip(parts[::2], parts[1::2]):
                why[name] = why.get(name, 0) + int(mb)
            out.append({'t': float(m[1]), 'images': int(m[3]), 'mb': int(m[4]), 'why': why,
                        'same_mb': int(m[6]), 'same_images': int(m[7])})
    return out


def main(folder):
    bursts = read(folder)
    if not bursts:
        print('no burst lines: the log was written without the burst probe, or no frame uploaded 64 MB')
        return
    total = sum(b['mb'] for b in bursts)
    same = sum(b['same_mb'] for b in bursts)
    why = {}
    for b in bursts:
        for k, v in b['why'].items():
            why[k] = why.get(k, 0) + v
    print(f'bursts of 64 MB or more: {len(bursts)}, {total} MB in all')
    print(f'same content as an upload of the last 300 s: {same} MB ({100 * same / total:.0f}%)')
    print('MB by reason: ' + ', '.join(f'{k} {v} ({100 * v / total:.0f}%)' for k, v in sorted(why.items(), key=lambda x: -x[1])))
    big = [b for b in bursts if b['mb'] >= 200]
    if big:
        s = sum(b['same_mb'] for b in big)
        t = sum(b['mb'] for b in big)
        print(f'bursts of 200 MB or more (the face-off kind): {len(big)}, same content {100 * s / t:.0f}%')
    if same >= total / 2 and why.get('new-after-gc', 0) >= total / 3:
        print('reading: mostly the same textures, thrown away by the collector -> NHLPORT_TC_KEEP_RETURN is the road')
    elif why.get('new-after-unmap', 0) >= total / 3:
        print('reading: the game unmapped them; keeping cannot help -> NHLPORT_TC_PARALLEL_COPY, or keeping freed images by content')
    else:
        print('reading: mostly new content -> NHLPORT_TC_PARALLEL_COPY (spread the work)')


if __name__ == '__main__':
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    main(sys.argv[1])
