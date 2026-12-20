#!/usr/bin/env python3
"""gen_rdtsc_sites v2 (w60_191, v0.6.0 P5 / audit X1): every RDTSC in the eboot's functions gets a trap-free detour.

Step 1 (same rules as v1, capstone instead of objdump): 5-byte 'jmp rel32' detours with the following whole instructions
displaced into the stub. Step 2 (new): a site v1 had to trap (UD2) gets a 2-byte 'jmp rel8' over its 0F 31 to a CAVE
within reach: 5 bytes that are never executed, holding 'jmp rel32' to the site's stub; the stub returns to site + 2.
Only the RDTSC's own two bytes change at the site, so a branch landing right after it, a RIP-relative or short-branch
neighbour, or the function's end do not matter. Caves:
  - G: alignment padding between two functions (bytes outside every function, all 0xCC / 0x90 / 0x00 or a multi-byte
    NOP pattern) - never executed;
  - F: the 0xCC filler that a step-1 detour leaves after its 5-byte jmp (cover - 5 bytes; no branch targets it: step 1
    refuses covers with inner branch targets) - never executed once the detour is in place.
Each cave is used by one site only (5 bytes each; a longer run holds several). Input is the player's own decrypted eboot
(read only); output is a native site table (addresses and byte counts, no game code).
w42_p5 (v0.6.0 P5, X1): each detour row also carries the FNV-1a of its whole cover, so the loader compares every byte it
replaces (before: the 0F 31 opcode only at plain sites).
Usage: python gen_rdtsc_sites.py <eboot.elf> <functions.csv> <out.h> <prefix> [--v1-header old.h]"""
import sys, os, re, csv, bisect
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
if os.environ.get('PS4_TOOLS'): sys.path.insert(0, os.environ['PS4_TOOLS'])   # the folder holding ps4_xref.py
from ps4_xref import Image
import capstone
elf, fcsv, outp, pfx = sys.argv[1:5]
v1h = sys.argv[sys.argv.index('--v1-header') + 1] if '--v1-header' in sys.argv else None
img = Image(elf, None)
F = sorted((int(r['start_va'], 16), int(r['end_va'], 16)) for r in csv.DictReader(open(fcsv)))
t = img.text; d = img.d
base_off = t['p_offset'] - t['p_vaddr']
def byte(va): return d[va + base_off]
def fnv(va, n):   # FNV-1a 32 of the original bytes: the loader checks the player's eboot matches before patching
    h = 0x811c9dc5
    for x in d[va + base_off:va + base_off + n]: h = ((h ^ x) * 0x01000193) & 0xffffffff
    return h
code_end = max(e for s, e in F)
code = d[t['p_offset']:t['p_offset'] + code_end]
S = [f[0] for f in F]
cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64); cs.skipdata = True
def disasm(lo, hi):
    out = []
    for i in cs.disasm(code[lo:hi], lo):
        txt = (i.mnemonic + ' ' + i.op_str).strip()
        if i.mnemonic == '.byte': txt = '(bad)'
        out.append((i.address, i.size, txt))
    return out
cands = {}
for m in re.finditer(rb'\x0f\x31', code):
    i = bisect.bisect_right(S, m.start()) - 1
    if i >= 0 and F[i][0] <= m.start() < F[i][1]: cands.setdefault(F[i], []).append(m.start())
JCC = {'jo': 0, 'jno': 1, 'jb': 2, 'jae': 3, 'je': 4, 'jne': 5, 'jbe': 6, 'ja': 7, 'js': 8, 'jns': 9,
       'jp': 10, 'jnp': 11, 'jl': 12, 'jge': 13, 'jle': 14, 'jg': 15}
sites = []; bad = []; traps = []; nfun = 0; FUNL = {}
for f in sorted(cands):
    nfun += 1
    L = disasm(f[0], f[1])
    targets = set(); FUNL[f] = (L, targets)
    for a, n, ins in L:
        mm = re.match(r'(j\w+|call|loop\w*)\s+0x([0-9a-f]+)$', ins)
        if mm: targets.add(int(mm.group(2), 16))
    covered_until = 0
    for k, (a, n, ins) in enumerate(L):
        if not ins.startswith('rdtsc'): continue
        if a < covered_until: continue
        cover = n; j = k + 1; br = None; ok = True; mask = 0
        while cover < 5:
            if j >= len(L): ok = False; bad.append((a, 'function ends')); traps.append(a); break
            a2, n2, ins2 = L[j]
            mm = re.match(r'(j\w+|call)\s+0x([0-9a-f]+)$', ins2)
            if mm and (mm.group(1) in JCC or mm.group(1) in ('jmp', 'call')):
                br = (mm.group(1), int(mm.group(2), 16)); cover += n2; j += 1; break
            if 'rip' in ins2 or re.match(r'(j\w+|call|ret|loop|jrcxz|jecxz|\(bad\)|int|ud2|syscall)', ins2) or 'fs:' in ins2 or 'gs:' in ins2:
                ok = False; bad.append((a, 'displaced instruction not relocatable: ' + ins2)); traps.append(a); break
            if ins2.startswith('rdtsc'): mask |= 1 << cover
            cover += n2; j += 1
        if ok and cover < 5: ok = False; bad.append((a, 'only %d bytes before a branch' % cover)); traps.append(a)
        if not ok: continue
        inner = [x for x in targets if a < x < a + cover]
        if inner: bad.append((a, 'branch target inside patch range %s' % [hex(x) for x in inner])); traps.append(a); continue
        blen = L[j - 1][1] if br else 0
        kind = 0; cc = 0; tgt = 0
        if br:
            kind = 1 if br[0] == 'jmp' else 2 if br[0] == 'call' else 3
            cc = JCC.get(br[0], 0); tgt = br[1]
        sites.append((a, cover, cover - blen, kind, cc, tgt, mask)); covered_until = a + cover
print('step 1: functions', nfun, 'detours', len(sites), 'v1-style traps', len(traps))
from collections import Counter
print(Counter(b[1].split(':')[0].split(' [')[0] for b in bad))
for b in bad: print('   %#x %s' % b)

# ---- compare with the shipped v1 table (bit-identical step 1 expected)
if v1h:
    h = open(v1h).read()
    old = [tuple(int(x, 0) for x in m.groups()) for m in re.finditer(r'\{(0x[0-9a-f]+), (\d+), (\d+), (\d+), (\d+), (0x[0-9a-f]+|0), (0x[0-9a-f]+|0)\}', h)]
    oldt = [int(x, 16) for x in re.findall(r'0x[0-9a-f]+', h[h.index('_rdtsc_traps[]'):])]
    print('v1 table: detours', len(old), 'traps', len(oldt), '| identical detours:', old == sites, '| identical traps:', sorted(oldt) == sorted(traps))
    if old != sites:
        so, sn = set(old), set(sites); print('  only in v1:', [hex(x[0]) for x in sorted(so - sn)][:10], ' only in v2:', [hex(x[0]) for x in sorted(sn - so)][:10])

# ---- step 2: caves
PAD = (0xCC, 0x90, 0x00)
NOPS = [bytes.fromhex(x) for x in ('90', '6690', '0f1f00', '0f1f4000', '0f1f440000', '660f1f440000', '0f1f8000000000',
                                     '0f1f840000000000', '660f1f840000000000', '662e0f1f840000000000')]
def is_padding(lo, hi):
    """lo..hi all padding bytes, or a sequence of standard multi-byte NOPs (with 0x66 prefixes)"""
    if all(byte(x) in PAD for x in range(lo, hi)): return True
    x = lo
    while x < hi:
        b = d[x + base_off:hi + base_off]; q = 0
        while q < len(b) and b[q] == 0x66: q += 1
        for nop in sorted(NOPS, key=len, reverse=True):
            if b[q:q + len(nop)] == nop or (q and b[q - 1:q - 1 + len(nop)] == nop): break
        else: return False
        x += q + len(nop) if b[q:q + len(nop)] == nop else q - 1 + len(nop)
    return x == hi
caves = []   # (lo, hi, kind)
for (s0, e0), (s1, e1) in zip(F, F[1:]):
    if s1 - e0 >= 5 and is_padding(e0, s1): caves.append((e0, s1, 'G'))
for a, c, p, k, cc, tg, mk in sites:
    if c - 5 >= 5: caves.append((a + 5, a + c, 'F'))
# N: NOP padding inside a function right after an unconditional jmp / ret, up to the next instruction; no branch lands in it
for f_, (L_, tg_) in FUNL.items():
    for q in range(1, len(L_)):
        if not re.match(r'(jmp|ret)', L_[q - 1][2]) or not L_[q][2].startswith('nop'): continue
        r = q
        while r < len(L_) and L_[r][2].startswith('nop') and (r == q or L_[r][0] not in tg_): r += 1
        lo, hi = L_[q][0], (L_[r][0] if r < len(L_) else f_[1])
        if hi - lo >= 5 and not any(lo <= x < hi for x in tg_): caves.append((lo, hi, 'N'))
caves.sort(); used = {}   # cave lo -> bytes used
CS = [c[0] for c in caves]
plan = []; unplaced = []
for a in sorted(traps):
    src = a + 2; best = None
    i = bisect.bisect_left(CS, src - 128 - 64)
    while i < len(caves) and caves[i][0] <= src + 127:
        lo, hi, kd = caves[i]; u = used.get(lo, 0); c0 = lo + u
        if c0 + 5 <= hi and -128 <= c0 - src <= 127:
            if best is None or abs(c0 - src) < abs(best[0] - src): best = (c0, lo, kd)
        i += 1
    if best: used[best[1]] = used.get(best[1], 0) + 5; plan.append((a, best[0], best[2]))
    else: unplaced.append(a)
# ---- step 2b: a cover that STARTS BEFORE the RDTSC (the preceding instructions are replayed in the stub, then the scaled
#      clock, then back to va + 2): for sites with no cave in reach. The cover ends at va + 2, so a branch to va + 2 or a short
#      branch right after the RDTSC is untouched; no direct branch may land in (start, va + 2); start may be a branch target.
BADI = re.compile(r'(j\w+|call|ret|loop|jrcxz|jecxz|\(bad\)|int|ud2|syscall|rdtsc|push|pop|enter|leave)')
taken = sorted([(x[0], x[0] + x[1]) for x in sites] + [(c, c + 5) for a_, c, kd in plan])
def free(lo, hi):
    i = bisect.bisect_right([q[0] for q in taken], hi) - 1
    while i >= 0 and taken[i][1] > lo:
        if taken[i][0] < hi: return False
        i -= 1
    return True
pre = []; still = []
for a in unplaced:
    fi = bisect.bisect_right(S, a) - 1; L, targets = FUNL[F[fi]]
    k = next(i for i, x in enumerate(L) if x[0] == a)
    start = a; j = k; ok = False
    while j > 0:
        pa, pn, pins = L[j - 1]
        if 'rip' in pins or 'rsp' in pins or 'fs:' in pins or 'gs:' in pins or BADI.match(pins): break
        if start in targets and start != a: break   # (a branch target can only be the cover's first byte)
        start = pa; j -= 1
        if a + 2 - start >= 5:
            ok = not any(start < x <= a + 1 for x in targets) and free(start, a + 2); break
    if ok: pre.append((start, a + 2 - start, a - start)); taken.append((start, a + 2)); taken.sort()
    else: still.append(a)
print('step 2b: pre-covers %d, still unplaced %s' % (len(pre), [hex(x) for x in still]))
for st, ln, ro in pre: print('   rdtsc %#x: cover %#x..%#x (rdtsc at +%d): %s' % (st + ro, st, st + ln, ro, ' | '.join(x[2] for x in FUNL[F[bisect.bisect_right(S, st) - 1]][0] if st <= x[0] < st + ln)))
# ---- step 2c: an RDTSC whose result can never be seen: the next instruction (at va + 2, reached by fall-through and by any
#      branch) is another RDTSC, which overwrites edx:eax; RDTSC changes no flags -> exactly equivalent to a 2-byte NOP (66 90)
dead = []
for a in still[:]:
    L, targets = FUNL[F[bisect.bisect_right(S, a) - 1]]
    k = next(i for i, x in enumerate(L) if x[0] == a)
    if k + 1 < len(L) and L[k + 1][0] == a + 2 and L[k + 1][2].startswith('rdtsc') and a + 1 not in targets: dead.append(a); still.remove(a)
print('step 2c: dead RDTSCs (result overwritten by the next RDTSC) %s; still unplaced %s' % ([hex(x) for x in dead], [hex(x) for x in still]))
unplaced = still
print('step 2: caves G %d / F %d / N %d; trap sites placed %d of %d; unplaced %s' % (sum(1 for c in caves if c[2] == 'G'), sum(1 for c in caves if c[2] == 'F'), sum(1 for c in caves if c[2] == 'N'), len(plan), len(traps), [hex(x) for x in unplaced]))
for a, c, kd in plan: print('   %#x -> cave %#x (%s, rel8 %+d)' % (a, c, kd, c - (a + 2)))
with open(outp, 'w', newline='\n') as fo:
    fo.write('/* generated by gen_rdtsc_sites v2 from %s: %d RDTSC detours in %d functions, %d short-jump-to-cave sites, %d unplaced */\n' % (os.path.basename(elf), len(sites), nfun, len(plan), len(unplaced)))
    fo.write('static const RdtscSite %s_rdtsc_sites[] = {\n' % pfx)
    for a, c, p, k, cc, tg, mk in sites: fo.write('  {%#x, %d, %d, %d, %d, %#x, %#x, %#x},\n' % (a, c, p, k, cc, tg, mk, fnv(a, c)))   # w42_p5: + FNV of the cover
    fo.write('  {0, 0, 0, 0, 0, 0, 0, 0}};\n')
    fo.write('/* short-jump sites: the RDTSC (0F 31) becomes EB rel8 to "cave", where 5 never-executed bytes (G: padding between\n'
             '   functions, F: the filler of a detour above) get jmp rel32 to the site\'s stub; the stub returns to va + 2 */\n')
    fo.write('static const RdtscCave %s_rdtsc_caves[] = {' % pfx + ''.join('{%#x, %#x, %#x}, ' % (a, c, fnv(c, 5)) for a, c, kd in plan) + '{0, 0, 0}};\n')
    fo.write('/* pre-cover sites: cover [va, va + len) ends right after the RDTSC (at va + rd); the stub replays the bytes before it,\n'
             '   reads the scaled clock and returns to va + len */\n')
    fo.write('static const RdtscPre %s_rdtsc_pre[] = {' % pfx + ''.join('{%#x, %d, %d, %#x}, ' % (x[0], x[1], x[2], fnv(x[0], x[1])) for x in pre) + '{0, 0, 0, 0}};\n')
    fo.write('/* dead RDTSCs: the next instruction is another RDTSC (edx:eax overwritten, no flags changed): made a 2-byte NOP */\n')
    fo.write('static const u32 %s_rdtsc_dead[] = {' % pfx + ''.join('%#x, ' % x for x in dead) + '0};\n')
    fo.write('/* still unplaced (no cave in reach): %s */\n' % (', '.join('%#x' % x for x in unplaced) or 'none'))
