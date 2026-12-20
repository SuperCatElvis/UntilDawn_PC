#!/usr/bin/env python3
"""gen_isa_sites v2 (w42_p5, v0.6.0 P5 / audit X3): every BMI1 / LZCNT / MOVBE / F16C instruction of a PS4 module
(eboot.bin 01.03 / 01.00 or all_programs.prx), decoded, with a detour plan (w24_compat, older-CPU support).
v2: capstone linear sweep of the code segment instead of a GNU objdump listing (same rules: v1's 01.03 table is reproduced -
checked with --v1-header), a FNV-1a of every cover (the loader compares every byte it replaces; v1: a 16-bit byte sum), and
NO trap sites any more: a site whose detour cannot be 'jmp rel32' (v1: UD2 + exception handler) gets a 2-byte 'jmp rel8' to a
CAVE of 5 never-executed bytes within reach (G: padding between two functions; N: a NOP run after jmp / ret inside a
function that no branch targets), holding 'jmp rel32 stub'; the stub returns to va + len. Caves never overlap the covers /
caves of the other site tables (RDTSC / EXTRQ / int3 headers of the same eboot version, read when present).
A site is detoured with 'jmp rel32' (5 bytes): the instruction itself when it is 5+ bytes long, else it plus the following
whole instructions (displaced into the stub) when they are position-independent, are not sites themselves, and nothing in
the function can branch into the covered range (no direct target inside, no indirect jmp in the function).
Table: {va, kind, len, cover, w, pre, reg, vvvv, rm, mem, base, index, scale, imm, tail, disp, to, sum, h} - see
e3_isa_compat.h; caves: {va, cave, h}.
Usage: python gen_isa_sites.py ELF FUNCS.csv OUT.h PREFIX [--v1-header old.h] [--runtime DIR] [--no-typedef]"""
import sys, os, re, csv, bisect, struct, collections
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
if os.environ.get('PS4_TOOLS'): sys.path.insert(0, os.environ['PS4_TOOLS'])
from ps4_xref import Image
import capstone
elf, fcsv, outp, pfx = sys.argv[1:5]
v1h = sys.argv[sys.argv.index('--v1-header') + 1] if '--v1-header' in sys.argv else None
rtdir = sys.argv[sys.argv.index('--runtime') + 1] if '--runtime' in sys.argv else None
img = Image(elf, None); t = img.text; d = img.d
OFF = t['p_offset'] - t['p_vaddr']
F = sorted((int(r['start_va'], 16), int(r['end_va'], 16)) for r in csv.DictReader(open(fcsv))); FS = [f[0] for f in F]
def func_of(a):
    i = bisect.bisect_right(FS, a) - 1
    return F[i] if i >= 0 and F[i][0] <= a < F[i][1] else None
def fnv(va, n):
    h = 0x811c9dc5
    for x in d[OFF + va:OFF + va + n]: h = ((h ^ x) * 0x01000193) & 0xffffffff
    return h
cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64); cs.skipdata = True
lo_va, hi_va = t['p_vaddr'], t['p_vaddr'] + t['p_filesz']
ins = []   # (va, mnemonic, operands, size, lea-rip target or None)
for i in cs.disasm(d[OFF + lo_va:OFF + hi_va], lo_va):
    mn = '(bad)' if i.mnemonic == '.byte' else i.mnemonic
    o = i.op_str; lt = None
    m = re.match(r'(\w+), \[rip ([+-]) 0x([0-9a-f]+)\]$', o)
    if mn == 'lea' and m: lt = i.address + i.size + int(m.group(3), 16) * (1 if m.group(2) == '+' else -1)
    ins.append((i.address, mn, o, i.size, lt))
VA = [x[0] for x in ins]
def nxt(i): return VA[i + 1] if i + 1 < len(VA) else None
K = {'andn': 1, 'bextr': 2, 'blsi': 3, 'blsr': 4, 'blsmsk': 5, 'tzcnt': 6, 'lzcnt': 7, 'movbe': 8, 'vcvtph2ps': 9, 'vcvtps2ph': 10}
def modrm(p, rexx, rexb):
    """decode the ModRM (+SIB, disp) at d[p]: returns (mod, reg3, rm, mem dict or None, length)"""
    mr = d[p]; mod = mr >> 6; reg = (mr >> 3) & 7; rm = mr & 7; n = 1
    if mod == 3: return mod, reg, rm | (8 if rexb else 0), None, n
    mem = {'base': 0xff, 'index': 0xff, 'scale': 0, 'disp': 0, 'rip': 0}
    if rm == 4:
        sib = d[p + 1]; n += 1; ss = sib >> 6; ix = ((sib >> 3) & 7) | (8 if rexx else 0); bs = sib & 7
        if ix != 4: mem['index'] = ix; mem['scale'] = ss
        if bs == 5 and mod == 0: mem['disp'] = struct.unpack_from('<i', d, p + n)[0]; n += 4
        else: mem['base'] = bs | (8 if rexb else 0)
    elif rm == 5 and mod == 0:
        mem['rip'] = 1; mem['disp'] = struct.unpack_from('<i', d, p + n)[0]; n += 4
    else: mem['base'] = rm | (8 if rexb else 0)
    if mod == 1: mem['disp'] = struct.unpack_from('<b', d, p + n)[0]; n += 1
    elif mod == 2: mem['disp'] = struct.unpack_from('<i', d, p + n)[0]; n += 4
    return mod, reg, rm, mem, n
def decode(va):
    p = OFF + va; q = p; pre66 = preF3 = 0; rex = 0
    while d[q] in (0x66, 0xF3, 0xF2):
        if d[q] == 0x66: pre66 = 1
        if d[q] == 0xF3: preF3 = 1
        q += 1
    if 0x40 <= d[q] <= 0x4F: rex = d[q]; q += 1
    if d[q] == 0xC4:
        b1, b2, op = d[q + 1], d[q + 2], d[q + 3]
        R = not (b1 & 0x80); X = not (b1 & 0x40); B = not (b1 & 0x20); mm = b1 & 31
        W = b2 >> 7; vvvv = (~b2 >> 3) & 15; L = (b2 >> 2) & 1; pp = b2 & 3
        mod, reg, rm, mem, n = modrm(q + 4, X, B); reg |= 8 if R else 0
        ln = q + 4 + n - p; imm = 0
        if mm == 2 and pp == 0 and op == 0xF2: k = 'andn'
        elif mm == 2 and pp == 0 and op == 0xF7: k = 'bextr'
        elif mm == 2 and pp == 0 and op == 0xF3: k = {1: 'blsr', 2: 'blsmsk', 3: 'blsi'}[reg & 7]
        elif mm == 2 and pp == 1 and op == 0x13 and W == 0: k = 'vcvtph2ps'
        elif mm == 3 and pp == 1 and op == 0x1D and W == 0: k = 'vcvtps2ph'; imm = d[p + ln]; ln += 1
        else: raise ValueError('unknown VEX at %#x' % va)
        w = 64 if W else 32
        if k.startswith('vcvt'): w = 256 if L else 128
        return dict(k=k, len=ln, w=w, reg=reg, vvvv=vvvv, rm=rm, mem=mem, imm=imm, pre=q - p)
    assert d[q] == 0x0F, hex(va)
    W = (rex >> 3) & 1; R = (rex >> 2) & 1; X = (rex >> 1) & 1; B = rex & 1
    if d[q + 1] in (0xBC, 0xBD) and preF3:
        k = 'tzcnt' if d[q + 1] == 0xBC else 'lzcnt'; mp = q + 2
    elif d[q + 1] == 0x38 and d[q + 2] in (0xF0, 0xF1) and not preF3:
        k = 'movbe'; mp = q + 3; store = d[q + 2] == 0xF1
    else: raise ValueError('unknown at %#x' % va)
    mod, reg, rm, mem, n = modrm(mp, X, B); reg |= 8 if R else 0
    w = 64 if W else 16 if pre66 else 32
    r = dict(k=k, len=mp + n - p, w=w, reg=reg, vvvv=0, rm=rm, mem=mem, imm=0, pre=q - p)
    if k == 'movbe': r['imm'] = 1 if store else 0   # imm = direction: 1 = store [m] <- reg
    return r
targets = collections.defaultdict(set); indirect = set(); tables = []; ind_at = []
for i, (a, mn, o, sz, lt) in enumerate(ins):
    f = func_of(a)
    if f is None: continue
    mm = re.match(r'0x([0-9a-f]+)$', o)
    if (mn.startswith('j') or mn == 'call') and mm: targets[f].add(int(mm.group(1), 16))
    if mn == 'jmp' and not mm:
        # v1 rule kept (bug-compatible): a jump table is read only when it lies INSIDE the function's range; otherwise the
        # function counts as having an indirect jmp (more cautious: no multi-instruction cover in it)
        ok = False
        for j in range(i - 1, max(i - 8, 0), -1):
            a2, mn2, o2, sz2, lt2 = ins[j]
            if mn2 == 'lea' and lt2 is not None:
                tb = lt2; n = 0
                while n < 4096 and f[0] <= tb < f[1]:
                    e = struct.unpack_from('<i', d, OFF + tb + 4 * n)[0]; tt = tb + e
                    if not (f[0] <= tt < f[1]): break
                    targets[f].add(tt); n += 1
                ok = n > 0
                if ok: tables.append((tb, tb + 4 * n))
                break
            if mn2.startswith('j') or mn2 in ('call', 'ret'): break
        if not ok: ind_at.append((a, f))
TS = sorted(tables)
for a, f in ind_at:
    if not any(t0 <= a < t1 for t0, t1 in TS): indirect.add(f)
sites = []; stat = collections.Counter(); why = collections.Counter()
siteva = set(); idx = {}
for i, (a, mn, o, sz, lt) in enumerate(ins):
    if mn in K:
        if func_of(a) is None: continue
        siteva.add(a); idx[a] = i
for a in sorted(siteva):
    i = idx[a]; f = func_of(a); s = decode(a)
    assert nxt(i) - a == s['len'], ('length', hex(a), s, nxt(i) - a)
    cover = s['len']; j = i + 1; bad = None
    tail = 0; to = 0
    while cover < 5:
        a2, mn2, o2, sz2, lt2 = ins[j]
        if a2 >= f[1]: bad = 'function end'; break
        if a2 in siteva: bad = 'another site displaced'; break
        mj = re.match(r'0x([0-9a-f]+)$', o2)
        if mn2 == 'ret' and not o2: tail = 1; cover += nxt(j) - a2; break
        if mn2 == 'jmp' and mj: tail = 2; to = int(mj.group(1), 16); cover += nxt(j) - a2; break
        if 'rip' in o2 or re.match(r'(j\w+|call|ret|loop|jrcxz|int3|ud2|syscall|\(bad\))', mn2) or mn2 in ('rdtsc', 'cpuid'):
            bad = 'displaced not relocatable: ' + mn2; break
        cover += nxt(j) - a2; j += 1
    if not bad and cover > s['len']:
        if f in indirect: bad = 'indirect jmp in function'
        elif any(a < tt < a + cover for tt in targets[f]): bad = 'branch target inside'
    s['va'] = a; s['cover'] = cover if not bad else s['len']; s['trap'] = bool(bad); s['tail'] = 0 if bad else tail; s['to'] = 0 if bad else to
    s['sum'] = sum(d[OFF + a: OFF + a + s['cover']]) & 0xFFFF
    s['h'] = fnv(a, s['cover'])
    stat[(s['k'], 'cave' if bad else 'detour')] += 1
    if bad: why[bad.split(':')[0]] += 1
    sites.append(s)
for x, y in zip(sites, sites[1:]):
    if not x['trap'] and x['va'] + x['cover'] > y['va']: raise SystemExit('overlap %#x %#x' % (x['va'], y['va']))
# ---- v1 comparison (the 18 v1 columns, trap bit included)
def row(s):
    m = s['mem']; kind = K[s['k']] | (0x80 if s['trap'] else 0)
    if m: memf = 1 | (2 if m['rip'] else 0); base, ix, sc, disp = m['base'], m['index'], m['scale'], m['disp']
    else: memf = 0; base = ix = 0xff; sc = 0; disp = 0
    return (s['va'], kind, s['len'], s['cover'], s['w'], s['pre'], s['reg'], s['vvvv'], s['rm'], memf, base, ix, sc, s['imm'], s['tail'], disp, s['to'], s['sum'])
if v1h:
    old = [tuple(int(x, 0) for x in r.split(',')) for r in re.findall(r'\{(0x[0-9a-f]+(?:, -?(?:0x)?[0-9a-f]+){17})\}', open(v1h).read())]
    new = [row(s) for s in sites]
    print('v1 table: sites', len(old), 'v2', len(new), '| identical 18 columns:', old == new)
    if old != new:
        so, sn = set(old), set(new)
        print('  only in v1:', [hex(x[0]) for x in sorted(so - sn)][:12], ' only in v2:', [hex(x[0]) for x in sorted(sn - so)][:12])
# ---- caves for the sites that cannot take 'jmp rel32'
taken = [(s['va'], s['va'] + max(s['cover'], 2)) for s in sites]
def tbl(path, name):
    if not path or not os.path.exists(path): return []
    m = re.search(r'%s\[\]\s*=\s*\{(.*?)\};' % re.escape(name), open(path).read(), re.S)
    if not m: return []
    out = []
    for r in re.finditer(r'\{([^{}]*)\}', m.group(1)):
        v = [int(x, 0) for x in r.group(1).split(',') if x.strip()]
        if v and v[0]: out.append(v)
    if not out: out = [[int(x, 0)] for x in m.group(1).split(',') if x.strip() and int(x, 0)]
    return out
if rtdir:
    R = lambda n: os.path.join(rtdir, n)
    for r in tbl(R('e3_rdtsc_%s.h' % pfx), '%s_rdtsc_sites' % pfx): taken.append((r[0], r[0] + r[1]))
    for r in tbl(R('e3_rdtsc_%s.h' % pfx), '%s_rdtsc_caves' % pfx): taken += [(r[0], r[0] + 2), (r[1], r[1] + 5)]
    for r in tbl(R('e3_rdtsc_%s.h' % pfx), '%s_rdtsc_pre' % pfx): taken.append((r[0], r[0] + r[1]))
    for r in tbl(R('e3_rdtsc_%s.h' % pfx), '%s_rdtsc_dead' % pfx): taken.append((r[0], r[0] + 2))
    for r in tbl(R('e3_extrq_%s.h' % pfx), '%s_extrq_sites' % pfx): taken.append((r[0], r[0] + r[2]))
    for r in tbl(R('e3_int3_%s.h' % pfx), '%s_int3_sites' % pfx): taken.append((r[0], r[0] + r[2]))
    for r in tbl(R('e3_int3_%s.h' % pfx), '%s_int3_caves' % pfx): taken.append((r[1], r[1] + 5))
taken.sort()
def is_free(lo, hi): return not any(x0 < hi and x1 > lo for x0, x1 in taken)
PAD = (0xCC, 0x90, 0x00)
NOPS = [bytes.fromhex(x) for x in ('90', '6690', '0f1f00', '0f1f4000', '0f1f440000', '660f1f440000', '0f1f8000000000',
                                     '0f1f840000000000', '660f1f840000000000', '662e0f1f840000000000')]
def is_padding(lo, hi):   # (as gen_int3_sites: filler bytes or a run of the multi-byte NOP forms, optionally 66-prefixed)
    if all(d[OFF + x] in PAD for x in range(lo, hi)): return True
    x = lo
    while x < hi:
        b = d[OFF + x:OFF + hi]; q = 0
        while q < len(b) and b[q] == 0x66: q += 1
        for nop in sorted(NOPS, key=len, reverse=True):
            if b[q:q + len(nop)] == nop or (q and b[q - 1:q - 1 + len(nop)] == nop): break
        else: return False
        x += q + len(nop) if b[q:q + len(nop)] == nop else q - 1 + len(nop)
    return x == hi
caves = []
for (s0, e0), (s1, e1) in zip(F, F[1:]):
    if s1 - e0 >= 5 and is_padding(e0, s1): caves.append([e0, s1, 'G'])
# N: a NOP run right after 'jmp' / 'ret' inside a function, no branch target inside it. In a function with an indirect jmp
# (v1 rule above), every 'lea reg, [rip + T]' of the function is read as a possible relative jump table (entries read while
# the target stays inside the function: an over-read only adds targets, i.e. only removes caves) - clang's switch tables.
xt = collections.defaultdict(set)
for i, (a, mn, o, sz, lt) in enumerate(ins):
    f = func_of(a) if lt is not None else None
    if f is None or f not in indirect: continue
    n = 0
    while n < 4096 and OFF + lt + 4 * n + 4 <= len(d):
        tt = lt + struct.unpack_from('<i', d, OFF + lt + 4 * n)[0]
        if not (f[0] <= tt < f[1]): break
        xt[f].add(tt); n += 1
for i in range(1, len(ins)):
    a, mn, o, sz, lt = ins[i]
    if not mn.startswith('nop') or not re.match(r'(jmp|ret)', ins[i - 1][1]): continue
    f = func_of(a)
    if f is None: continue
    if f in indirect and not xt[f]: continue
    targets[f] |= xt[f]
    r = i
    while r < len(ins) and ins[r][1].startswith('nop') and ins[r][0] < f[1] and (r == i or ins[r][0] not in targets[f]): r += 1
    lo, hi = a, min(ins[r][0] if r < len(ins) else f[1], f[1])
    if hi - lo >= 5 and not any(lo <= x < hi for x in targets[f]): caves.append([lo, hi, 'N'])
caves.sort(); cvs = []; unplaced = []; used = {}; kinds = []
for s in sites:
    if not s['trap']: continue
    src = s['va'] + 2; best = None
    for lo, hi, kd in caves:
        if lo > src + 127 or hi < src - 128: continue
        c0 = lo + used.get(lo, 0)
        while c0 + 5 <= hi and not is_free(c0, c0 + 5): c0 += 1
        if c0 + 5 <= hi and -128 <= c0 - src <= 127 and (best is None or abs(c0 - src) < abs(best[0] - src)): best = (c0, lo, kd)
    if best and s['len'] >= 2 and not any(x0 < s['va'] + s['len'] and x1 > s['va'] and x0 != s['va'] for x0, x1 in taken):
        used[best[1]] = best[0] + 5 - best[1]; taken.append((best[0], best[0] + 5)); cvs.append((s['va'], best[0], fnv(best[0], 5))); kinds.append(best[2])
    else: unplaced.append(s['va'])
print(len(sites), 'sites'); [print('  ', k, v) for k, v in sorted(stat.items())]; print('cave reasons', dict(why))
print('caves placed', len(cvs), [('%#x -> %#x %s' % (a, c, k)) for (a, c, h), k in zip(cvs, kinds)], 'unplaced', [hex(x) for x in unplaced])
with open(outp, 'w', newline='\n') as fo:
    fo.write('/* generated by gen_isa_sites v2 (w42_p5) from %s: %d sites, %d by a short jump to a cave, %d unplaced */\n' % (os.path.basename(elf), len(sites), len(cvs), len(unplaced)))
    fo.write('static const IsaSite %s_isa_sites[] = {\n' % pfx)
    for s in sites:
        r = row(s)
        kind = r[1] & 0x7F   # (v2: no trap kind; a cave site is listed in %s_isa_caves)
        fo.write('  {%#x, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %#x, %#x, %#x},\n' % ((r[0], kind) + r[2:16] + (r[16], r[17], s['h'])))
    fo.write('  {0}};\n')
    fo.write('/* sites whose detour is a 2-byte jmp rel8 to a 5-byte cave (va, cave, FNV of the cave) - formerly UD2 trap sites */\n')
    fo.write('static const IsaCave %s_isa_caves[] = {' % pfx + ''.join('{%#x, %#x, %#x}, ' % c for c in cvs) + '{0, 0, 0}};\n')
