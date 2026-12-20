#!/usr/bin/env python3
"""shots.py (w50 SHOT, dev): shots and camera cuts from captures/camtrack.csv (--cam-track), and alignment of runs.

  shots.py RUN_CAPTURES                     list the shots of one run (start flip, C5 flip, length, start / end position)
  shots.py RUN_A RUN_B                      align two runs shot by shot (camera positions), print the flip mapping
  shots.py RUN_A RUN_B --at S:K             flips of frame K of shot S in both runs (S as numbered in RUN_A)
  shots.py RUN --near X,Y,Z                 shots whose camera passes near this position (mm)

RUN may be a sandbox name (resolved under the harness sb folder), its Logs/captures folder, or a camtrack.csv path."""
import csv, math, os, sys

SB = os.path.expanduser('~/mnt/UntilDawn_PC/bench/agents/w36_feas/harness/sb')


def path_of(r):
    for p in (r, os.path.join(r, 'camtrack.csv'), os.path.join(r, 'Logs', 'captures', 'camtrack.csv'),
              os.path.join(SB, r, 'Logs', 'captures', 'camtrack.csv')):
        if os.path.isfile(p):
            return p
    sys.exit('no camtrack.csv for ' + r)


def load(r):
    rows = []
    with open(path_of(r)) as f:
        for d in csv.DictReader(f):
            rows.append({k: int(v) for k, v in d.items()})
    shots = []
    for d in rows:
        if not shots or d['shot'] != shots[-1]['shot']:
            shots.append({'shot': d['shot'], 'flip': d['flip'], 'c5': d['c5flip'], 'n': 0, 'p0': (d['x_mm'], d['y_mm'], d['z_mm']), 'rows': []})
        s = shots[-1]; s['n'] += 1; s['p1'] = (d['x_mm'], d['y_mm'], d['z_mm']); s['rows'].append(d)
    return shots


def dist(a, b):
    return math.sqrt(sum((x - y) ** 2 for x, y in zip(a, b)))


def align(A, B):
    """dynamic programming over shot sequences: cost = start + end position distance; skipping a shot costs a penalty"""
    n, m, SK = len(A), len(B), 5000.0
    D = [[0.0] * (m + 1) for _ in range(n + 1)]; P = [[None] * (m + 1) for _ in range(n + 1)]
    for i in range(1, n + 1): D[i][0] = i * SK; P[i][0] = 'a'
    for j in range(1, m + 1): D[0][j] = j * SK; P[0][j] = 'b'
    for i in range(1, n + 1):
        for j in range(1, m + 1):
            c = min(dist(A[i - 1]['p0'], B[j - 1]['p0']) + dist(A[i - 1]['p1'], B[j - 1]['p1']), 4 * SK)
            D[i][j], P[i][j] = min((D[i - 1][j - 1] + c, 'm'), (D[i - 1][j] + SK, 'a'), (D[i][j - 1] + SK, 'b'))
    i, j, out = n, m, []
    while i or j:
        p = P[i][j]
        if p == 'm': out.append((i - 1, j - 1)); i -= 1; j -= 1
        elif p == 'a': out.append((i - 1, None)); i -= 1
        else: out.append((None, j - 1)); j -= 1
    return out[::-1]


def fmtp(p):
    return '(%d, %d, %d)' % p


def main():
    a = sys.argv[1:]
    if not a: sys.exit(__doc__)
    if '--near' in a:
        i = a.index('--near'); q = tuple(int(v) for v in a[i + 1].split(',')); S = load(a[0])
        for s in S:
            best = min(s['rows'], key=lambda d: dist((d['x_mm'], d['y_mm'], d['z_mm']), q))
            dd = dist((best['x_mm'], best['y_mm'], best['z_mm']), q)
            if dd < 3000: print('shot %d flip %d (frame %d of the shot) distance %d mm' % (s['shot'], best['flip'], best['flip'] - s['flip'], dd))
        return
    at = None
    if '--at' in a:
        i = a.index('--at'); at = tuple(int(v) for v in a[i + 1].split(':')); del a[i:i + 2]
    if len(a) == 1:
        for s in load(a[0]):
            print('shot %3d  flip %6d  c5 %6d  frames %5d  start %s  end %s' % (s['shot'], s['flip'], s['c5'], s['n'], fmtp(s['p0']), fmtp(s['p1'])))
        return
    A, B = load(a[0]), load(a[1])
    m = align(A, B)
    for i, j in m:
        sa = A[i] if i is not None else None; sb = B[j] if j is not None else None
        if sa and sb:
            print('A shot %3d flip %6d (%5d frames)  <->  B shot %3d flip %6d (%5d frames)  offset %+d  start distance %d mm'
                  % (sa['shot'], sa['flip'], sa['n'], sb['shot'], sb['flip'], sb['n'], sb['flip'] - sa['flip'], dist(sa['p0'], sb['p0'])))
        elif sa: print('A shot %3d flip %6d: no match in B' % (sa['shot'], sa['flip']))
        else: print('                                    B shot %3d flip %6d: no match in A' % (sb['shot'], sb['flip']))
    if at:
        for i, j in m:
            if i is not None and A[i]['shot'] == at[0]:
                print('shot %d frame %d: A flip %d (C5 %d)' % (at[0], at[1], A[i]['flip'] + at[1], A[i]['c5'] + at[1]), end='')
                if j is not None: print(', B flip %d (C5 %d), B shot %d' % (B[j]['flip'] + at[1], B[j]['c5'] + at[1], B[j]['shot']))
                else: print(', not in B')


if __name__ == '__main__':
    main()
