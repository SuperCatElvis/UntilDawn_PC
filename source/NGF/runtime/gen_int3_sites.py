#!/usr/bin/env python3
"""gen_int3_sites (w42_p5, v0.6.0 P5 / audit X5): every int3 (0xCC decoded as an instruction) inside a function of the eboot,
classified, and for each one that game code can reach, a trap-free detour that RECORDS the hit (a logging stub: per-site
counter + log line, then execution continues exactly as the old exception handler did, at the byte after the int3). User
requirement (30 Nov 2026): a genuine assertion is never silently hidden - so no plain CC -> 90; sites that cannot be detoured
safely stay int3 and, with --int3-static, are a crash report.

Classes (linear sweep of each eh_frame function, capstone):
  DATA    the int3 sits next to bytes that are not code ((bad) / in / out / hlt / cld / std ... decode, or a run of 0xCC inside
          the function = alignment filler): never patched.
  DEAD    not a branch target and the previous instruction never falls through (jmp / ret / ud2 / int / a CALL - the int3
          after a call to a no-return function; its following bytes may be an exception landing pad): never patched; reaching
          it means a no-return function returned = a crash report with --int3-static.
  JCC     the previous instruction is a conditional branch that falls through into the int3 (assert: 'jcc ok; int3; ok:'), and
          the int3 is not a branch target: region [jcc, int3 + 1) -> the stub re-runs the jcc (rel32, same target), records
          the hit, continues at int3 + 1. 2-byte jcc: region 3 bytes -> 'jmp rel8' to a CAVE holding 'jmp rel32 stub'.
  BREAK   reached by fall-through and / or as a branch target: forward cover [int3, int3 + c) of the int3 plus whole following
          position-independent instructions (no branch / RIP-relative / stack-pointer-free requirement not needed: the stub
          replays them after the record), no branch target inside (int3, int3 + c), every inner instruction reached by
          fall-through only. c >= 5: 'jmp rel32 stub'; 2 <= c < 5: 'jmp rel8' to a CAVE.
          Else a pre-cover [s, int3 + 1) of preceding position-independent instructions (no target in (s, int3]).
Caves (5 bytes, never executed, within rel8 reach): G = padding between two functions, N = NOP runs after jmp / ret inside a
function that no branch targets. Caves and covers never overlap the RDTSC / EXTRQ / ISA tables' covers and caves (read from
their headers) nor each other. Functions with an indirect jmp whose jump table cannot be resolved: no multi-byte cover.
Output: va / kind / cover / position of the int3 in the cover / FNV-1a of the cover; caves: site va / cave va / FNV of the
cave's 5 bytes. No game bytes. Input: the player's own decrypted eboot (read only).
Usage: python gen_int3_sites.py <eboot.elf> <functions.csv> <out.h> <prefix> <runtime dir (other tables)> [--list]"""
import sys, os, re, csv, bisect, struct
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
if os.environ.get('PS4_TOOLS'): sys.path.insert(0, os.environ['PS4_TOOLS'])
from ps4_xref import Image
import capstone
from collections import Counter
elf, fcsv, outp, pfx, rtdir = sys.argv[1:6]
img = Image(elf, None); t = img.text; d = img.d
base_off = t['p_offset'] - t['p_vaddr']
F = sorted((int(r['start_va'], 16), int(r['end_va'], 16)) for r in csv.DictReader(open(fcsv))); S = [f[0] for f in F]
code_end = max(e for s, e in F); code = d[t['p_offset']:t['p_offset'] + code_end]
def byte(va): return d[va + base_off]
def fnv(va, n):
    h = 0x811c9dc5
    for x in d[va + base_off:va + base_off + n]: h = ((h ^ x) * 0x01000193) & 0xffffffff
    return h
cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64); cs.skipdata = True
def disasm(lo, hi):
    return [(i.address, i.size, '(bad)' if i.mnemonic == '.byte' else (i.mnemonic + ' ' + i.op_str).strip()) for i in cs.disasm(code[lo:hi], lo)]
JCC = {'jo': 0, 'jno': 1, 'jb': 2, 'jae': 3, 'je': 4, 'jne': 5, 'jbe': 6, 'ja': 7, 'js': 8, 'jns': 9,
       'jp': 10, 'jnp': 11, 'jl': 12, 'jge': 13, 'jle': 14, 'jg': 15}
NOFALL = re.compile(r'(jmp|ret|ud2|int|int1|hlt|call)\b')
NONCODE = re.compile(r'(?:\(bad\)|(?:in |out|insb|insd|outsb|outsd|hlt|cld|std|cli|sti|iret|lock|wait|fwait|sahf|lahf|into|int1|enter|retf|ljmp|lcall|xlat|aaa|daa|das|aas)\b)')
NOTPI = re.compile(r'(?:\(bad\)|(?:j\w+|call|ret|loop|jrcxz|jecxz|int|int1|ud2|syscall|rdtsc|rdtscp|enter|hlt|cpuid)\b)')   # (push / pop / leave replay exactly: the stub restores rsp before them)

# ---- taken bytes: covers and caves of the other site tables (they are patched before int3)
taken = []
def tbl(path, name):
    if not os.path.exists(path): return []
    m = re.search(r'%s\[\]\s*=\s*\{(.*?)\};' % re.escape(name), open(path).read(), re.S)
    if not m: return []
    out = []
    for r in re.finditer(r'\{([^{}]*)\}', m.group(1)):
        v = [int(x, 0) for x in r.group(1).split(',') if x.strip()]
        if v and v[0]: out.append(v)
    if not out: out = [[int(x, 0)] for x in m.group(1).split(',') if x.strip() and int(x, 0)]
    return out
ver = pfx[1:]
for r in tbl(os.path.join(rtdir, 'e3_rdtsc_%s.h' % pfx), '%s_rdtsc_sites' % pfx): taken.append((r[0], r[0] + r[1]))
for r in tbl(os.path.join(rtdir, 'e3_rdtsc_%s.h' % pfx), '%s_rdtsc_caves' % pfx): taken += [(r[0], r[0] + 2), (r[1], r[1] + 5)]
for r in tbl(os.path.join(rtdir, 'e3_rdtsc_%s.h' % pfx), '%s_rdtsc_pre' % pfx): taken.append((r[0], r[0] + r[1]))
for r in tbl(os.path.join(rtdir, 'e3_rdtsc_%s.h' % pfx), '%s_rdtsc_dead' % pfx): taken.append((r[0], r[0] + 2))
for r in tbl(os.path.join(rtdir, 'e3_extrq_%s.h' % pfx), '%s_extrq_sites' % pfx): taken.append((r[0], r[0] + r[2]))
for r in tbl(os.path.join(rtdir, 'e3_isa_%s.h' % pfx), '%s_isa_sites' % pfx): taken.append((r[0], r[0] + max(r[3], 1)))
for r in tbl(os.path.join(rtdir, 'e3_isa_%s.h' % pfx), '%s_isa_caves' % pfx): taken += [(r[0], r[0] + 2), (r[1], r[1] + 5)]
# fixed-address patches of the loader (patch_* with literal eboot offsets, 01.03): a 64-byte window around each, both versions
fixed = set()
for fn in ('e3_loader.c', 'feas.c', 'ngf.c', 'ngf_res.c', 'ngf_shlife.c'):
    p = os.path.join(rtdir, fn)
    if os.path.exists(p):
        for m in re.finditer(r'(?:m->base|base)\s*\+\s*(0x[0-9a-fA-F]{4,8})\b', open(p, errors='replace').read()): fixed.add(int(m.group(1), 16))
for a in fixed: taken.append((a - 32, a + 32))
taken.sort(); TK = [x[0] for x in taken]
def is_free(lo, hi):
    i = bisect.bisect_right(TK, hi) - 1
    while i >= 0:
        if taken[i][0] < hi and taken[i][1] > lo: return False
        if taken[i][1] <= lo and i > 0 and taken[i][0] < lo - 4096: break
        i -= 1
    return True

# ---- candidate functions
cands = {}
for m in re.finditer(rb'\xcc', code):
    i = bisect.bisect_right(S, m.start()) - 1
    if i >= 0 and F[i][0] <= m.start() < F[i][1]: cands.setdefault(F[i], None)
FUNL = {}
def analyse(f):
    """direct branch targets of the function, plus every entry of its clang jump tables ('lea B,[rip+T]; movsxd R,[B+I*4];
    add R,B; jmp R' - the table may lie outside the function's eh_frame range; entries read until one points outside the
    function). Other indirect jmps: a 'jmp' decoded from data next to undecodable bytes is ignored; 'jmp [mem]' / 'jmp reg'
    without the table pattern is a tail call (target outside the function). unresolved = a table pattern whose table could
    not be read (then no instruction near the sites of this function is displaced)."""
    L = disasm(f[0], f[1]); targets = set(); unresolved = False
    for k, (a, n, ins) in enumerate(L):
        mm = re.match(r'(j\w+|call|loop\w*|jrcxz|jecxz)\s+0x([0-9a-f]+)$', ins)
        if mm: targets.add(int(mm.group(2), 16)); continue
        if not re.match(r'jmp\s+(r\w+|qword)', ins): continue
        if any(L[j][2] == '(bad)' for j in range(max(0, k - 2), min(len(L), k + 2))): continue   # data decoded as code
        sx = None
        for j in range(k - 1, max(k - 10, -1), -1):
            i2 = L[j][2]
            if re.match(r'(j\w+|call|ret)', i2): break
            if re.match(r'movsxd\s+\w+, dword ptr \[\w+ \+ \w+\*4\]', i2): sx = j
            m2 = re.match(r'lea\s+\w+, \[rip ([+-]) 0x([0-9a-f]+)\]', i2)
            if m2 and sx is not None:
                a2, n2 = L[j][0], L[j][1]
                tb = a2 + n2 + (int(m2.group(2), 16) * (1 if m2.group(1) == '+' else -1)); q = 0
                while q < 4096 and 0 <= tb + 4 * q + 4 <= len(code):
                    e = struct.unpack_from('<i', d, base_off + tb + 4 * q)[0]; x = tb + e
                    if not (f[0] <= x < f[1]): break
                    targets.add(x); TTS.add(x); q += 1
                if q == 0: unresolved = True
                break
    return L, targets, unresolved
TTS = set()   # every jump-table entry (all functions)
for f in cands: FUNL[f] = analyse(f)

# ---- caves
PAD = (0xCC, 0x90, 0x00)
NOPS = [bytes.fromhex(x) for x in ('90', '6690', '0f1f00', '0f1f4000', '0f1f440000', '660f1f440000', '0f1f8000000000',
                                     '0f1f840000000000', '660f1f840000000000', '662e0f1f840000000000')]
def is_padding(lo, hi):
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
caves = []
for (s0, e0), (s1, e1) in zip(F, F[1:]):
    if s1 - e0 >= 5 and is_padding(e0, s1): caves.append([e0, s1, 'G'])
for f_, (L_, tg_, un_) in FUNL.items():
    if un_: continue
    for q in range(1, len(L_)):
        if not re.match(r'(jmp|ret)', L_[q - 1][2]) or not L_[q][2].startswith('nop'): continue
        r = q
        while r < len(L_) and L_[r][2].startswith('nop') and (r == q or L_[r][0] not in tg_): r += 1
        lo, hi = L_[q][0], (L_[r][0] if r < len(L_) else f_[1])
        if hi - lo >= 5 and not any(lo <= x < hi for x in tg_): caves.append([lo, hi, 'N'])
caves.sort(); CV = [c[0] for c in caves]; cave_used = {}
def take_cave(src):   # src = address after the 2-byte jmp rel8
    best = None; i = bisect.bisect_left(CV, src - 128 - 64)
    while i < len(caves) and caves[i][0] <= src + 127:
        lo, hi, kd = caves[i]; c0 = lo + cave_used.get(lo, 0)
        while c0 + 5 <= hi and not is_free(c0, c0 + 5): c0 += 1
        if c0 + 5 <= hi and -128 <= c0 - src <= 127 and (best is None or abs(c0 - src) < abs(best[0] - src)): best = (c0, lo, kd)
        i += 1
    if best: cave_used[best[1]] = best[0] + 5 - best[1]; taken.append((best[0], best[0] + 5)); taken.sort(); TK[:] = [x[0] for x in taken]
    return best

# ---- sites (w42_p5 v2 placement; spliced into gen_int3_sites.py)
# Every placed site is one record {va, kind, cover, at, pj, tail, br, cc, to, h}: the cover [va, va + cover) holds the int3 at
# va + at. The stub: replays the bytes [va, va + pj) (position-independent instructions before the int3), for kind 1 then
# 'jcc rel32 to' (the conditional branch that fell into the int3), RECORDS the hit (probe stub: every register saved, logger
# called), then the continuation: the 'tail' bytes after the int3 (position-independent), then the final branch of a forward
# cover (br 1: jmp to; br 3: jcc to, else on) or simply on, to va + cover.
def pi_ok(ins, allow_rsp=True):
    if NOTPI.match(ins) or 'rip' in ins or 'fs:' in ins or 'gs:' in ins: return False
    if not allow_rsp and 'rsp' in ins: return False
    return True
def place(f, L, targets, unres, k):
    a = L[k][0]; prev = L[k - 1] if k else None; tgt = a in targets
    jprev = None
    if prev and not tgt:
        mm = re.match(r'(j\w+)\s+0x([0-9a-f]+)$', prev[2])
        if mm and mm.group(1) in JCC: jprev = (prev[0], prev[1], JCC[mm.group(1)], int(mm.group(2), 16))
    out = []
    if jprev:   # kind 1: [s .. jcc][int3]
        j0, jn, cc, T = jprev
        if a + 1 - j0 >= 5 and is_free(j0, a + 1): return dict(kind=1, va=j0, cover=a + 1 - j0, at=a - j0, pj=0, tail=0, br=0, cc=cc, to=T), None
        if not unres:
            s_ = j0; q = k - 1
            while q > 0 and a + 1 - s_ < 5:
                pa, pn, pins = L[q - 1]
                if not pi_ok(pins): break
                if s_ in targets: break   # (s_ itself may be a target only as the first byte: stop extending past it)
                s_ = pa; q -= 1
            if a + 1 - s_ >= 5 and not any(s_ < x <= a for x in targets) and is_free(s_, a + 1):
                return dict(kind=1, va=s_, cover=a + 1 - s_, at=a - s_, pj=j0 - s_, tail=0, br=0, cc=cc, to=T), None
            if is_free(j0, a + 1):
                cv = take_cave(j0 + 2)
                if cv: return dict(kind=1, va=j0, cover=a + 1 - j0, at=a - j0, pj=0, tail=0, br=0, cc=cc, to=T), cv
        out.append('jcc: no pre-cover / cave')
    # kind 2: forward cover from the int3 (+ PI instructions, optionally ending in a direct jmp / jcc re-emitted as rel32)
    if not unres or True:
        cover = 1; q = k + 1; br = 0; cc = 0; T = 0; ok = True
        while cover < 5 and q < len(L):
            a2, n2, i2 = L[q]
            if a2 in targets: break
            mm = re.match(r'(j\w+)\s+0x([0-9a-f]+)$', i2)
            if mm and (mm.group(1) == 'jmp' or mm.group(1) in JCC):
                br = 1 if mm.group(1) == 'jmp' else 3; cc = JCC.get(mm.group(1), 0); T = int(mm.group(2), 16); cover += n2; q += 1; break
            if not pi_ok(i2): break
            cover += n2; q += 1
        if unres and cover > 1: cover = 1   # (unresolved jump table: no instruction may be displaced)
        tail = cover - 1 - (L[q - 1][1] if br else 0)
        if cover >= 5 and is_free(a, a + cover): return dict(kind=2, va=a, cover=cover, at=0, pj=0, tail=tail, br=br, cc=cc, to=T), None
        if cover >= 2 and is_free(a, a + cover):
            cv = take_cave(a + 2)
            if cv: return dict(kind=2, va=a, cover=cover, at=0, pj=0, tail=tail, br=br, cc=cc, to=T), cv
        out.append('forward cover %d' % cover)
    if not unres and not jprev:   # kind 3: pre-cover ending after the int3
        s_ = a; q = k
        while q > 0 and a + 1 - s_ < 5:
            pa, pn, pins = L[q - 1]
            if not pi_ok(pins): break
            if s_ in targets and s_ != a: break
            if s_ == a and tgt: break
            s_ = pa; q -= 1
        if a + 1 - s_ >= 5 and not any(s_ < x <= a for x in targets) and is_free(s_, a + 1):
            return dict(kind=3, va=s_, cover=a + 1 - s_, at=a - s_, pj=a - s_, tail=0, br=0, cc=0, to=0), None
        out.append('pre-cover')
    return None, '; '.join(out) + (' (unresolved indirect jmp)' if unres else '')
def place_src(f, L, targets, k):
    """kind 4 (an out-of-line int3 only reached by direct branches): every direct branch to the int3 is rewritten instead -
    its cover [va, va + cover) (the branch, plus preceding position-independent instructions when it is a 2-byte branch) goes
    to a stub: replay [va, va + pj), 'jcc / jmp rel32 R', on to va + cover; R: record the hit of the int3 at 'to', on to
    to + 1 (exactly where the old handler continued). Needs: no fall-through into the int3 (the previous instruction, or the
    NOP run before it, never falls through), the int3 not a jump-table entry, every source rewritable."""
    a = L[k][0]; q = k - 1
    while q >= 0 and L[q][2].startswith('nop'): q -= 1
    if q >= 0 and not NOFALL.match(L[q][2]) and not re.match(r'jmp\s', L[q][2]): return None
    if q >= 0 and re.match(r'call', L[q][2]): return None   # (after a call: return addresses / landing pads - never)
    if a in TTS: return None
    out = []; idx = {x[0]: i for i, x in enumerate(L)}
    for i, (s, n, ins) in enumerate(L):
        mm = re.match(r'(j\w+|call|loop\w*|jrcxz|jecxz)\s+0x([0-9a-f]+)$', ins)
        if not mm or int(mm.group(2), 16) != a: continue
        if mm.group(1) != 'jmp' and mm.group(1) not in JCC: return None
        cc = 16 if mm.group(1) == 'jmp' else JCC[mm.group(1)]
        if n >= 5 and is_free(s, s + n): out.append(dict(kind=4, va=s, cover=n, at=0, pj=0, tail=0, br=0, cc=cc, to=a)); continue
        s_ = s; j = i
        while j > 0 and s + n - s_ < 5:
            pa, pn, pins = L[j - 1]
            if not pi_ok(pins): break
            if s_ in targets: break
            s_ = pa; j -= 1
        if s + n - s_ >= 5 and not any(s_ < x <= s for x in targets) and is_free(s_, s + n):
            out.append(dict(kind=4, va=s_, cover=s + n - s_, at=0, pj=s - s_, tail=0, br=0, cc=cc, to=a)); continue
        return None
    return out or None
sites = []; cvs = []; cls = Counter(); why = Counter(); listing = []
# ---- classification (user rule 2 Dec 2026: a genuine game assertion is never suppressed; per-site class + evidence, a site that
# cannot be classified is flagged and NOT patched). Classes: ASSERT = the failure branch of a check (reached by falling through a
# jcc or as a jcc's target); BREAK = an unconditional debug break on a path (straight-line code / jmp target / after a call that
# returns); BREAK_AFTER_CALL = right after a call, no branch to it (reached only if the call - typically the assertion report -
# returns; not patched: a hit is a crash report); UNREACHABLE = after jmp / ret, not a target;
# NOT_CODE = data / padding bytes decoded as int3; UNCLASSIFIED = reached only through a jump table (cannot tell a fault path
# from a normal case statically) -> NOT patched (a hit is a crash report). Every class is a FAULT: the game installs no SIGTRAP /
# exception handler (eboot imports), so on the PS4 an executed int3 ends the process. --class-csv FILE writes the table.
klass = []
def classify(f, L, k, a):
    prev = L[k - 1] if k else None
    src = [(x, ins.split()[0]) for (x, n, ins) in L if re.match(r'(j\w+)\s+0x%x$' % a, ins)]
    jcc = [s for s in src if s[1] != 'jmp']
    ev = []
    if prev and re.match(r'j(?!mp)\w+\s', prev[2]): ev.append('falls through %s at %#x' % (prev[2], prev[0]))
    if jcc: ev.append('target of ' + ', '.join('%s at %#x' % (m, x) for x, m in jcc))
    if ev: return 'ASSERT', '; '.join(ev)
    if a in TTS and not src and (prev is None or NOFALL.match(prev[2])): return 'UNCLASSIFIED', 'jump-table entry only'
    if src: ev.append('target of ' + ', '.join('%s at %#x' % (m, x) for x, m in src))
    if prev and not NOFALL.match(prev[2]): ev.append('straight line after %s at %#x' % (prev[2], prev[0]))
    if prev and prev[2].startswith('call'): ev.append('after %s at %#x' % (prev[2], prev[0]))
    if a in TTS: ev.append('also a jump-table entry')
    return 'BREAK', '; '.join(ev) or 'function start'
for f in sorted(FUNL):
    L, targets, unres = FUNL[f]
    for k, (a, n, ins) in enumerate(L):
        if ins != 'int3': continue
        prev = L[k - 1] if k else None; nxt = L[k + 1] if k + 1 < len(L) else None
        if (prev and NONCODE.match(prev[2])) or (nxt and NONCODE.match(nxt[2])) or (prev and prev[2] == 'int3') or (nxt and nxt[2] == 'int3'):
            cls['DATA'] += 1; listing.append((a, 'DATA', '')); klass.append((a, 'NOT_CODE', 'not patched', 'next to undecodable bytes / int3 run')); continue
        tgt = a in targets
        if not tgt and (prev is None or NOFALL.match(prev[2])):
            cls['DEAD'] += 1; listing.append((a, 'DEAD', prev[2].split()[0] if prev else 'function start'))
            klass.append((a, 'BREAK_AFTER_CALL' if prev and prev[2].startswith('call') else 'UNREACHABLE', 'not patched (a hit is a crash report)',
                          ('after %s at %#x (reached only if that call returns), no branch to it' if prev and prev[2].startswith('call') else 'after %s at %#x, no branch to it') % (prev[2], prev[0]) if prev else 'function start')); continue
        c, e = classify(f, L, k, a)
        if c == 'UNCLASSIFIED':
            cls['UNCLASSIFIED'] += 1; listing.append((a, 'UNCLASSIFIED', e)); klass.append((a, c, 'not patched (flagged)', e)); continue
        klass.append([a, c, None, e])
        r, cv = place(f, L, targets, unres, k)
        if r:
            r['h'] = fnv(r['va'], r['cover']); r['a'] = a; sites.append(r)
            taken.append((r['va'], r['va'] + r['cover'])); taken.sort(); TK[:] = [x[0] for x in taken]
            if cv: cvs.append((r['va'], cv[0], fnv(cv[0], 5)))
            nm = {1: 'JCC', 2: 'FWD', 3: 'PRE'}[r['kind']] + (' cave ' + cv[2] if cv else '')
            cls[nm] += 1; listing.append((a, nm, 'cover %#x+%d' % (r['va'], r['cover']))); klass[-1][2] = 'detoured (%s)' % nm
        else:
            rs = place_src(f, L, targets, k) if not unres else None
            if rs:
                for r in rs:
                    r['h'] = fnv(r['va'], r['cover']); r['a'] = a; sites.append(r)
                    taken.append((r['va'], r['va'] + r['cover'])); taken.sort(); TK[:] = [x[0] for x in taken]
                cls['SRC'] += 1; listing.append((a, 'SRC', ', '.join('cover %#x+%d' % (r['va'], r['cover']) for r in rs))); klass[-1][2] = 'detoured (branch source)'
            else:
                cls['UNPLACED'] += 1; why[cv] += 1; listing.append((a, 'UNPLACED', cv)); klass[-1][2] = 'not patched (no detour: %s)' % cv
sites.sort(key=lambda r: r['va'])
for x, y in zip(sites, sites[1:]): assert x['va'] + x['cover'] <= y['va'], 'overlap %#x %#x' % (x['va'], y['va'])
print(os.path.basename(elf), 'int3 in functions:', sum(cls.values()), dict(sorted(cls.items())))
print('  not placed:', dict(why))
with open(outp, 'w', newline='\n') as fo:
    fo.write('/* generated by gen_int3_sites (w42_p5) from %s: %d int3 in functions; %s */\n' % (os.path.basename(elf), sum(cls.values()), ', '.join('%s %d' % kv for kv in sorted(cls.items()))))
    if '--no-typedef' not in sys.argv:
        fo.write('/* cover [va, va + cover), int3 at va + at; stub: replay [va, va + pj), kind 1: jcc rel32 "to" (condition cc), record the hit,\n'
                 '   replay the "tail" bytes after the int3, then br 0: on to va + cover, 1: jmp to, 3: jcc to / else on. h = FNV-1a of the cover */\n')
        fo.write('typedef struct { u32 va; u8 kind, cover, at, pj, tail, br, cc; u32 to; u32 h; } Int3Site;\n')
        fo.write('typedef struct { u32 va, cave, h; } Int3Cave;   /* site va -> 5-byte cave (jmp rel8 at va); h = FNV-1a of the cave */\n')
    fo.write('static const Int3Site %s_int3_sites[] = {\n' % pfx)
    for r in sites: fo.write('  {%#x, %d, %d, %d, %d, %d, %d, %d, %#x, %#x},\n' % (r['va'], r['kind'], r['cover'], r['at'], r['pj'], r['tail'], r['br'], r['cc'], r['to'], r['h']))
    fo.write('  {0, 0, 0, 0, 0, 0, 0, 0, 0, 0}};\n')
    fo.write('static const Int3Cave %s_int3_caves[] = {' % pfx + ''.join('{%#x, %#x, %#x}, ' % c for c in cvs) + '{0, 0, 0}};\n')
    fo.write('/* not patched (a hit is a crash report with --int3-static): %s */\n' % ', '.join('%s %d' % (k, v) for k, v in sorted(cls.items()) if k in ('DATA', 'DEAD', 'UNPLACED')))
if '--class-csv' in sys.argv:
    with open(sys.argv[sys.argv.index('--class-csv') + 1], 'w', newline='\n') as fo:
        fo.write('int3_va,class,patch,evidence\n')
        for a, c, p, e in sorted(klass, key=lambda x: x[0]): fo.write('%#x,%s,%s,"%s"\n' % (a, c, p, e))
    print('  classes:', dict(Counter((c, p.split(' (')[0]) for a, c, p, e in klass)))
if '--list' in sys.argv:
    for a, k, x in listing: print('  %#x %s %s' % (a, k, x))
