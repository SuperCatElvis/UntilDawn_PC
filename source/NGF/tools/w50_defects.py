#!/usr/bin/env python3
"""w50_defects.py (dev): review of the automatic defect captures of one run (--ngf-shot-ring, n186+).

  w50_defects.py RUN [--out DIR]

RUN = a sandbox name under the harness sb folder, or its Logs/captures folder. Reads shot_events.csv (the in-engine detector hits:
flash, dip, focus, tile-flash / tile-dip, appear, vanish, ui-drop, skip, cut) and the ring frames written around them
(ring_<flip>_<reason>.png/.bmp), then for every hit:
  - a sheet: frame before | the frame | frame after | difference of the frame against its neighbours (red = brighter, blue = darker),
    with the detector's tile marked;
  - for 'appear' hits, the snow-streak test of tools streak.py (long thin bright segments, Hough) - 'streak' when it finds one.
GROUPING (n187): hits of the same reason in the same shot, at the same or a neighbouring tile, are ONE problem: the problems are
ranked by (number of hits x size of the departure) and each gets one representative sheet (its strongest hit), so the review starts
with distinct problems, not with 40 copies of one. Writes DIR/defects.txt (problems first, then every hit) and the sheets.
Needs opencv + numpy."""
import csv, os, re, sys
import numpy as np
import cv2

SB = os.path.expanduser('~/mnt/UntilDawn_PC/bench/agents/w36_feas/harness/sb')


def cap_dir(r):
    for p in (r, os.path.join(r, 'Logs', 'captures'), os.path.join(SB, r, 'Logs', 'captures')):
        if os.path.isfile(os.path.join(p, 'shot_events.csv')):
            return p
    sys.exit('no shot_events.csv for ' + r)


def frames(d):
    out = {}
    for f in os.listdir(d):
        m = re.match(r'ring_(\d+)_([a-z-]+)\.(png|bmp)$', f)
        if m:
            out.setdefault(int(m.group(1)), os.path.join(d, f))
    return out


def streak(a, b, c):
    ref = np.maximum(a, c).astype(np.int16)
    res = np.clip(b.astype(np.int16) - ref, 0, 255).astype(np.uint8)
    _, bw = cv2.threshold(res, 6, 255, cv2.THRESH_BINARY)
    L = cv2.HoughLinesP(bw, 1, np.pi / 360, threshold=40, minLineLength=120, maxLineGap=8)
    best = None
    if L is not None:
        for x1, y1, x2, y2 in L.reshape(-1, 4):
            ln = float(np.hypot(x2 - x1, y2 - y1)); ang = abs(np.degrees(np.arctan2(y2 - y1, x2 - x1))) % 180; ang = min(ang, 180 - ang)
            if ln >= 180 and 12 <= ang <= 78 and (best is None or ln > best[0]):
                best = (ln, ang, (int(x1), int(y1), int(x2), int(y2)))
    return best


def main():
    a = sys.argv[1:]
    if not a: sys.exit(__doc__)
    d = cap_dir(a[0]); out = a[a.index('--out') + 1] if '--out' in a else os.path.join(d, 'defects')
    os.makedirs(out, exist_ok=True)
    F = frames(d); rows = []
    with open(os.path.join(d, 'shot_events.csv')) as f:
        for r in csv.reader(f):
            if not r or r[0] == 'flip': continue
            rows.append(r)
    lines = []
    for r in rows:
        fl, why = int(r[0]), r[1]
        extra = ' '.join(x for x in r[4:]) if len(r) > 4 else ''
        tile = None
        m = re.search(r'tile (\d+) (\d+)', extra)
        if m: tile = (int(m.group(1)), int(m.group(2)))
        if why == 'cut' or not all(k in F for k in (fl - 1, fl, fl + 1)):
            lines.append('%6d %-10s %s%s' % (fl, why, extra, '' if why == 'cut' else ' (neighbour frames not kept)')); continue
        A, B, C = (cv2.imread(F[k]) for k in (fl - 1, fl, fl + 1))
        g = [cv2.cvtColor(x, cv2.COLOR_BGR2GRAY) for x in (A, B, C)]
        note = ''
        if why == 'appear':
            s = streak(*g)
            if s: note = ' STREAK %d px at %d deg' % (s[0], s[1]); cv2.line(B, s[2][:2], s[2][2:], (0, 255, 255), 2)
        dif = g[1].astype(np.int16) - ((g[0].astype(np.int16) + g[2]) // 2)
        heat = np.zeros_like(A); heat[..., 2] = np.clip(dif * 4, 0, 255); heat[..., 0] = np.clip(-dif * 4, 0, 255)
        if tile:
            h, w = B.shape[:2]; x0, y0 = tile[0] * w // 16, tile[1] * h // 9
            for im in (B, heat): cv2.rectangle(im, (x0, y0), (x0 + w // 16, y0 + h // 9), (0, 255, 0), 2)
        sheet = np.concatenate([np.concatenate([A, B], 1), np.concatenate([C, heat], 1)], 0)
        sheet = cv2.resize(sheet, (sheet.shape[1] // 2, sheet.shape[0] // 2))
        cv2.putText(sheet, '%d %s%s  (before | frame / after | difference)' % (fl, why, note), (8, 22), cv2.FONT_HERSHEY_SIMPLEX, 0.6, (0, 255, 255), 1)
        cv2.imwrite(os.path.join(out, '%d_%s.jpg' % (fl, why)), sheet, [cv2.IMWRITE_JPEG_QUALITY, 85])
        lines.append('%6d %-10s %s%s' % (fl, why, extra, note))
    # ui-drop is a draw COUNT signal: the game redraws its UI layer only when it changes (frames with ~5 UI draws composite the cached
    # layer), so a drop counts only when the frame's level also departs from both neighbours (frame_stats.csv); else it is noise
    lv = {}
    fsp = os.path.join(d, 'frame_stats.csv')
    if os.path.isfile(fsp):
        with open(fsp) as f:
            for r in csv.DictReader(f):
                try: lv[int(r['flip'])] = int(r['level_x1000'])
                except (KeyError, ValueError): pass
    def ui_real(fl):
        if not all(k in lv for k in (fl - 1, fl, fl + 1)): return True
        a, b, c = lv[fl - 1], lv[fl], lv[fl + 1]; ref = max((a + c) / 2, 20)
        return abs(b - (a + c) / 2) > 0.05 * ref and abs(a - c) < 0.5 * abs(b - (a + c) / 2)
    nui = len(rows); rows = [r for r in rows if r[1] != 'ui-drop' or ui_real(int(r[0]))]; nui -= len(rows)
    # ---- problems: group by reason + shot + tile neighbourhood
    hits = []
    for r in rows:
        fl, why = int(r[0]), r[1]
        if why == 'cut': continue
        ex = ' '.join(r[4:]); m = re.search(r'tile (\d+) (\d+)', ex); sh = re.search(r'shot (\d+)', ex); rn = re.search(r'run (\d+)', ex)
        mag = abs(int(r[2]) - int(r[3])) if why not in ('appear', 'vanish', 'skip', 'ui-drop') else int(r[2])
        hits.append({'fl': fl, 'why': why, 'tile': (int(m.group(1)), int(m.group(2))) if m else None, 'shot': int(sh.group(1)) if sh else -1, 'run': int(rn.group(1)) if rn else 1, 'mag': max(mag, 1)})
    groups = []
    for h in sorted(hits, key=lambda h: h['fl']):
        for g in groups:
            if g['why'] == h['why'] and g['shot'] == h['shot'] and (h['tile'] is None or g['tile'] is None or (abs(g['tile'][0] - h['tile'][0]) <= 1 and abs(g['tile'][1] - h['tile'][1]) <= 1)):
                g['hits'].append(h); break
        else:
            groups.append({'why': h['why'], 'shot': h['shot'], 'tile': h['tile'], 'hits': [h]})
    for g in groups:
        g['score'] = sum(h['mag'] for h in g['hits']); g['best'] = max(g['hits'], key=lambda h: h['mag'])
    groups.sort(key=lambda g: -g['score'])
    plines = ['== PROBLEMS (grouped: reason + shot + tile neighbourhood; ranked by hits x departure); ui-drop hits with an unchanged picture dropped: %d' % nui]
    for n, g in enumerate(groups, 1):
        fls = [h['fl'] for h in g['hits']]; runs = sorted(set(h['run'] for h in g['hits']))
        plines.append('#%-3d %-10s shot %-3d tile %-8s hits %-3d flips %d..%d  run lengths %s  score %d  sheet %d_%s.jpg' % (n, g['why'], g['shot'], '%d,%d' % g['tile'] if g['tile'] else '-', len(g['hits']), min(fls), max(fls), runs, g['score'], g['best']['fl'], g['why']))
    by = {}
    for ln in lines:
        by.setdefault(ln.split()[1], []).append(ln)
    with open(os.path.join(out, 'defects.txt'), 'w') as f:
        f.write('\n'.join(plines) + '\n\n== EVERY HIT\n')
        for k in sorted(by):
            f.write('== %s: %d\n' % (k, len(by[k]))); f.write('\n'.join(by[k]) + '\n')
    print(open(os.path.join(out, 'defects.txt')).read())


if __name__ == '__main__':
    main()
