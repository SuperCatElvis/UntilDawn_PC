/* ngf_vmap.c - n356 (experiment, 24 Dec 2026): THE RESOURCE-VERSION MAP, stage 1 = SHADOW MODE.
   One table over the game's GPU-visible memory that is meant to become the only authority for "which bytes does the GPU see at
   this address at this point of the command stream" (assessment of the external reviews, 24 Dec). Unit: 64 KB blocks (the
   Windows allocation granularity, so one block never spans two allocations) with one version per 4 KB page.
   Stage 1 decides nothing. It has two feeds and one comparison:
     feed A (record time, any thread): every by-pointer buffer binding that asks w50_rm_want() - range, stage, and the decision
            the existing mechanisms took (1 = read at submission through the mirror, 0 = copy taken at the draw call);
     feed B (the game's submit call): CPU writes, through the write-tracking service as its own client (3), one query per run
            of adjacent blocks bound since the previous submit; a written page takes the sequence number of that interval;
     comparison: the map's single rule for by-pointer data is "read at submission". Every binding for which the existing
            mechanisms chose the draw-call copy is a disagreement; those whose pages were written since the previous submit
            are the ones where the two capture times can differ. They are counted by class and by size.
   Also counted: ranges that overlap a different range bound in the same block (aliasing / reuse candidates), blocks tracked,
   queries, pages written. Not yet in the map: textures, vertex / index data, our own write-back as a writer, generations. */
enum { VM_CL = 3, VM_HN = 1 << 18, VM_PEND = 16384, VM_ACT = 8192, VM_PGN = 4096, VM_TOP = 12 };
typedef struct { u64 key; u32 ver[16]; u32 lo, hi; u64 b0; u32 n0, act, nbind, nwr; u32 wn[16]; u16 own[16]; } VmBlk;
typedef struct { u64 base; u32 bytes; u8 cs, dec; } VmPend;
static VmBlk *g_vm_h; static VmPend *g_vm_p; static volatile u32 g_vm_lk; static u32 g_vm_seq = 1, g_vm_sub, g_vm_nblk, g_vm_off, g_vm_np, g_vm_nact;
static u64 g_vm_act[VM_ACT]; static void *g_vm_pg[VM_PGN]; static u64 g_vm_c[20];
static u32 g_vm_tb[VM_TOP], g_vm_tn[VM_TOP]; static u8 g_vm_tc[VM_TOP];
static void vm_lock(void) { while (__atomic_exchange_n(&g_vm_lk, 1, __ATOMIC_ACQUIRE)) { while (__atomic_load_n(&g_vm_lk, __ATOMIC_RELAXED)) __builtin_ia32_pause(); } }
static void vm_unlock(void) { __atomic_store_n(&g_vm_lk, 0, __ATOMIC_RELEASE); }
static VmBlk *vm_blk(u64 k, int make) {
    u32 h = (u32)(((k + 1) * 0x9E3779B97F4A7C15ull) >> 46) & (VM_HN - 1);
    for (u32 q = 0; q < 96; q++, h = (h + 1) & (VM_HN - 1)) { VmBlk *b = &g_vm_h[h];
        if (b->key == k + 1) return b;
        if (!b->key) { if (!make || g_vm_nblk >= VM_HN / 2) return 0; b->key = k + 1; g_vm_nblk++; return b; } }
    return 0;
}
/* n676: the two shadow feeds of the map (bindings at record time, textures at lookup) "decide nothing" and ran in every player start. They run only with the map's own
   experiment switches now. The map itself stays (allocated at the first binding): the LATE TEXELS watch (vmap_sig) decides by its page versions and queries them itself. */
#define VM_SHADOW() (g_ngf_c5_probeps == 0x7e1 || g_ngf_c5_probeps == 0x7e2)
static void vmap_note(u64 base, u64 bytes, int cs, int dec) {
    if (!bytes || bytes > (64ull << 20) || g_vm_off) return;
    if (!VM_SHADOW() && __atomic_load_n(&g_vm_h, __ATOMIC_ACQUIRE) && __atomic_load_n(&g_vm_p, __ATOMIC_ACQUIRE)) return;
    vm_lock();
    if (!g_vm_h) { g_vm_h = (VmBlk *)calloc(VM_HN, sizeof(VmBlk)); g_vm_p = (VmPend *)calloc(VM_PEND, sizeof(VmPend));
        if (!g_vm_h || !g_vm_p) { g_vm_off = 1; vm_unlock(); say("  n356 VMAP: no memory - off\n"); return; }
        wts_clear(VM_CL); say(VM_SHADOW() ? "  n356 VMAP (shadow mode): resource-version map active - 64 KB blocks, 4 KB page versions, write-tracking client 3; it decides nothing\n" : "  n676 VMAP: page versions for the LATE TEXELS watch only; shadow feeds off\n"); }
    if (!VM_SHADOW()) { vm_unlock(); return; }
    g_vm_c[0]++; g_vm_c[dec ? 1 : 2]++;
    { u64 e = base + bytes, kf = base >> 16;
      for (u64 k = kf; k <= (e - 1) >> 16 && k - kf < 64; k++) { VmBlk *b = vm_blk(k, 1); if (!b) { g_vm_c[17]++; break; }
          u64 bs = k << 16, lo = base > bs ? base - bs : 0, hi = e < bs + 65536 ? e - bs : 65536; lo &= ~4095ull; hi = (hi + 4095) & ~4095ull;
          if (!b->nbind || lo < b->lo) b->lo = (u32)lo;
          if (hi > b->hi) b->hi = (u32)hi;
          if (b->nbind && (base != b->b0 || (u32)bytes != b->n0) && base < b->b0 + b->n0 && b->b0 < e) g_vm_c[6]++;
          b->b0 = base; b->n0 = (u32)bytes; b->nbind++;
          if (b->act != g_vm_seq) { b->act = g_vm_seq; if (g_vm_nact < VM_ACT) g_vm_act[g_vm_nact++] = k; else g_vm_c[18]++; } } }
    if (g_vm_np < VM_PEND) { VmPend *p = &g_vm_p[g_vm_np++]; p->base = base; p->bytes = (u32)bytes; p->cs = (u8)(cs != 0); p->dec = (u8)(dec != 0); } else g_vm_c[7]++;
    vm_unlock();
}
static void vm_query(u64 lo, u64 hi, u32 seq, int *fail) {
    i64 r; *fail = 0;
    do { r = wts_dirty(VM_CL, (void *)lo, hi - lo, g_vm_pg, VM_PGN); g_vm_c[3]++; if (r < 0) { *fail = 1; return; }
         for (i64 q = 0; q < r; q++) { u64 pa = (u64)g_vm_pg[q]; VmBlk *b = vm_blk(pa >> 16, 0); if (b) { b->ver[(pa >> 12) & 15] = seq; b->wn[(pa >> 12) & 15]++; b->nwr++; g_vm_c[5]++; } } } while (r == VM_PGN);
}
/* n361 (experiment, 24 Dec 2026): stage 2 = TEXTURES IN THE MAP, SHADOW MODE. Feed T: every lookup of a content-keyed ("fresh")
   texture, at the point where the existing mechanism (FRESHSKIP on the WWSKIP write tracking) decides whether the bytes must be
   hashed again. The map keeps, per texture (address, bytes, descriptor key), the hash last seen and the WRITE COUNT of its pages
   (every page counts the write-watch reports it has had: wn[]); the pages are brought up to date BEFORE the existing mechanism
   runs, so a write during the hash is seen by the next lookup. The map's verdict "no write since the hash I hold" is compared
   with what the existing mechanism did and with the hash itself. Counted: agreement; an existing skip where the map sees a write
   (then the bytes are hashed here to see who is right - a different hash means the existing mechanism handed out a STALE hash);
   hashes the map would have saved; and the one result that must stay 0: the map sees no write but the hash changed (re-checked
   at once to tell a write during the lookup from a missed one). Also: the same memory under another descriptor, and a texture
   overlapping a registered one at another address (reuse). It decides nothing. */
enum { VT_N = 1 << 15 };
typedef struct { u64 base, dk, hv, stamp; u32 src, live; } VtE;
static VtE *g_vt; static u64 g_vt_c[28]; static u32 g_vt_n, g_vt_ln;
static u64 vm_tex_stamp_l(u64 base, u64 src, int *fail) {   /* lock held */
    u64 lo = base & ~4095ull, hi = (base + src + 4095) & ~4095ull, s = 0; *fail = 0;
    if (!src || hi - lo > (OW_GROW() ? 1ull << 30 : 16ull << 20)) { *fail = 1; return 0; }   /* n493: no 16 MB refusal with the page store switches */
    for (u64 k = lo >> 16; k <= (hi - 1) >> 16; k++) if (!vm_blk(k, 1)) { g_vm_c[17]++; *fail = 1; return 0; }
    vm_query(lo, hi, g_vm_seq, fail); g_vt_c[13]++; if (*fail) return 0;
    for (u64 k = lo >> 16; k <= (hi - 1) >> 16; k++) { VmBlk *b = vm_blk(k, 0); if (!b) continue; u64 bs = k << 16;
        u32 p0 = lo > bs ? (u32)((lo - bs) >> 12) : 0, p1 = hi < bs + 65536 ? (u32)((hi - bs) >> 12) : 16; for (u32 p = p0; p < p1; p++) s += b->wn[p]; }
    return s + 1;
}
static u64 vmap_tex_stamp(u64 base, u64 src, int *fail) { vm_lock(); u64 s = vm_tex_stamp_l(base, src, fail); vm_unlock(); return s; }
/* n493 (agent OWNER; user direction 25 Dec 16:29 "partial texture-change detection"): the LATE TEXELS watch (n339, defect D11) decides by the page versions of the level's WHOLE range instead of 16 samples
   of 4 KB (or every second word). Any write to any of its pages, by the game or by NGF's own write-back, changes the version sum; so a change the samples saw is seen too. Not watchable, no memory or the
   version table full: hash of the whole range, counted. Only with the page store switches (OW_GROW); otherwise 0 = the caller's old rule.
   g_vs_n: 0 answers by versions, 1 by whole-range hash, 2 verify: "unchanged" answers hashed, 3 of them with CHANGED bytes (must stay 0), 4 changed version but equal bytes (an upload for nothing) */
static u64 g_vs_n[5];
static u64 vmap_sig(u64 a, u64 n) {
    if (!OW_GROW()) return 0;
    if (g_vm_h && !g_vm_off) { int f = 0; u64 st = vmap_tex_stamp(a, n, &f); if (!f) { __atomic_add_fetch(&g_vs_n[0], 1, __ATOMIC_RELAXED); return st << 1 | 1; } }
    __atomic_add_fetch(&g_vs_n[1], 1, __ATOMIC_RELAXED); return (c5_hash((const u8 *)a, n) & ~1ull) | 1ull << 63; }
static u64 vmap_sig_vh(u64 a, u64 n) { return g_r3_vf ? c5_hash((const u8 *)a, n) | 1 : 0; }   /* verify only */
static void vmap_sig_cmp(int same, u64 h0, u64 h1) { if (!h0 || !h1) return; if (same) { __atomic_add_fetch(&g_vs_n[2], 1, __ATOMIC_RELAXED); if (h0 != h1) __atomic_add_fetch(&g_vs_n[3], 1, __ATOMIC_RELAXED); } else if (h0 == h1) __atomic_add_fetch(&g_vs_n[4], 1, __ATOMIC_RELAXED); }
static void vmap_sig_report(void) { if (!OW_GROW()) return; say("\n    n493 LATE TEXELS by page versions: answers by versions "); say_dec((i64)g_vs_n[0]); say(", by whole-range hash "); say_dec((i64)g_vs_n[1]);
    say(" | verify: 'unchanged' answers hashed over the whole range "); say_dec((i64)g_vs_n[2]); say(", of them CHANGED "); say_dec((i64)g_vs_n[3]); say("; version changed, bytes equal "); say_dec((i64)g_vs_n[4]); }
static VtE *vt_find(u64 base, u64 src, u64 dk, int make) {   /* lock held */
    if (!g_vt) { if (!make) return 0; g_vt = (VtE *)calloc(VT_N, sizeof(VtE)); if (!g_vt) return 0; }
    u32 h = (u32)(((base ^ (src * 0x9E3779B97F4A7C15ull) ^ dk) * 0xC2B2AE3D27D4EB4Full) >> 40) & (VT_N - 1);
    for (u32 q = 0; q < 64; q++, h = (h + 1) & (VT_N - 1)) { VtE *e = &g_vt[h];
        if (e->live && e->base == base && e->src == (u32)src && e->dk == dk) return e;
        if (!e->live) { if (!make || g_vt_n >= VT_N * 3 / 4) return 0; e->live = 1; e->base = base; e->src = (u32)src; e->dk = dk; e->hv = 0; e->stamp = 0; g_vt_n++; return e; } }
    return 0;
}
static int vmap_tex_clean(u64 base, u64 src, u64 dk, u64 st) {   /* 1 = no write since the hash held, 0 = written, -1 = not known */
    int r = -1; vm_lock(); { VtE *e = vt_find(base, src, dk, 0); if (e && e->stamp) r = e->stamp == st; } vm_unlock(); return r;
}
static void vt_line(const char *what, u64 base, u64 src, u64 flip, u64 h0, u64 h1) {
    if (g_vt_ln >= 60) return;
    g_vt_ln++;
    say("  n361 VMAP TEX "); say(what); say(": flip "); say_dec((i64)flip); say(" base "); say_hex(base); say(" bytes "); say_dec((i64)src); say(" hash held "); say_hex(h0); say(" hash now "); say_hex(h1); say("\n");
}
static void vmap_tex(u64 base, u64 src, u64 dk, u64 hv, u64 tv, int sk, int ver, u64 st, int fail, u64 flip) {
    vm_lock();
    g_vt_c[0]++; g_vt_c[1] += src;
    if (fail || !st) { g_vt_c[12]++; vm_unlock(); return; }
    { VtE *e = vt_find(base, src, dk, 0);
      if (!e || !e->stamp) {
          int fresh = !e; if (!e) e = vt_find(base, src, dk, 1);
          if (!e) { g_vt_c[18]++; vm_unlock(); return; }
          g_vt_c[2]++; if (sk) g_vt_c[19]++;
          e->hv = tv; e->stamp = st;
          if (fresh) { u32 me = (u32)(e - g_vt) + 1; int sb = 0, ob = 0; u64 lo = base & ~4095ull, hi = (base + src + 4095) & ~4095ull;
              for (u64 a = lo; a < hi; a += 4096) { VmBlk *b = vm_blk(a >> 16, 0); if (!b) continue; u32 o = b->own[(a >> 12) & 15];
                  if (o && o != me) { const VtE *x = &g_vt[o - 1]; if (x->live && x->base < base + src && base < x->base + x->src) { if (x->base == base) sb = 1; else ob = 1; } }
                  b->own[(a >> 12) & 15] = (u16)me; }
              g_vt_c[16] += (u64)sb; g_vt_c[17] += (u64)ob; }
          vm_unlock(); return; }
      { int clean = e->stamp == st, sm = src < 16384;
        if (sk) {
            if (clean) { g_vt_c[3]++; if (hv != e->hv) { g_vt_c[22]++; vt_line("existing skip value differs from the map's hash although no write was seen", base, src, flip, e->hv, hv); } vm_unlock(); return; }
            if (!ver) g_vt_c[21]++;
            else if (tv == hv) g_vt_c[4]++;
            else { g_vt_c[5]++; vt_line("EXISTING SKIP HANDED OUT A STALE HASH (the map saw the write)", base, src, flip, hv, tv); } }
        else {
            int same = tv == e->hv;
            if (clean && same) { g_vt_c[6]++; g_vt_c[7] += src; if (sm) { g_vt_c[14]++; g_vt_c[15] += src; } }
            else if (clean) { int f2 = 0; u64 st2 = vm_tex_stamp_l(base, src, &f2);
                if (!f2 && st2 != st) { g_vt_c[23]++; st = ~0ull; }
                else { g_vt_c[8]++; vt_line("MAP MISSED A WRITE (no write seen, hash changed)", base, src, flip, e->hv, tv); } }
            else if (same) { g_vt_c[9]++; g_vt_c[10] += src; }
            else g_vt_c[11]++; }
        e->hv = tv; e->stamp = st; } }
    vm_unlock();
}
/* n362 (experiment, 24 Dec): THE MAP DECIDES for textures (switch in the caller). 1 = the pages of this texture have had no write
   since the hash the map holds: *hv is that hash and nothing needs to be read. */
static int vmap_tex_take(u64 base, u64 src, u64 dk, u64 st, u64 *hv) {
    int r = 0; vm_lock(); { VtE *e = vt_find(base, src, dk, 0); if (e && e->stamp && e->stamp == st) { *hv = e->hv; r = 1; g_vt_c[24]++; g_vt_c[25] += src; } } vm_unlock(); return r;
}
static void vmap_tex_bad(u64 base, u64 src, u64 dk, u64 held, u64 now, u64 flip) {   /* verify mode: the map's answer was wrong */
    vm_lock(); g_vt_c[26]++; vt_line("MAP DECIDED WRONGLY (verify: hash differs)", base, src, flip, held, now); { VtE *e = vt_find(base, src, dk, 0); if (e) { e->hv = now; e->stamp = ~0ull; } } vm_unlock();
}
static void vmap_tex_report(void) {   /* lock held */
    if (!g_vt_c[0] && !g_vt_c[24]) return;
    if (g_vt_c[24]) { say("  n362 VMAP textures: THE MAP DECIDED (no write since the hash held, nothing read) "); say_dec((i64)g_vt_c[24]); say(" lookups, "); say_dec((i64)(g_vt_c[25] >> 20)); say(" MB not hashed; verify mismatches "); say_dec((i64)g_vt_c[26]); say("\n"); }
    say("  n361 VMAP textures (shadow): lookups "); say_dec((i64)g_vt_c[0]); say(" ("); say_dec((i64)(g_vt_c[1] >> 20)); say(" MB), textures known "); say_dec((i64)g_vt_n); say(", first sight "); say_dec((i64)g_vt_c[2]);
    say(" | existing mechanism skipped the hash: map agrees (no write) "); say_dec((i64)g_vt_c[3]); say(", map saw a write: same content "); say_dec((i64)g_vt_c[4]); say(", STALE HASH HANDED OUT "); say_dec((i64)g_vt_c[5]); say(", not verified "); say_dec((i64)g_vt_c[21]);
    say(", skip value differs with no write "); say_dec((i64)g_vt_c[22]); say(", skipped at first sight "); say_dec((i64)g_vt_c[19]);
    say(" | existing mechanism hashed: map saw no write and content same (hash avoidable) "); say_dec((i64)g_vt_c[6]); say(" ("); say_dec((i64)(g_vt_c[7] >> 20)); say(" MB; of these below 16 KB "); say_dec((i64)g_vt_c[14]); say(", "); say_dec((i64)(g_vt_c[15] >> 20));
    say(" MB), MAP MISSED A WRITE "); say_dec((i64)g_vt_c[8]); say(" (written during the lookup "); say_dec((i64)g_vt_c[23]); say("), map saw a write: same content "); say_dec((i64)g_vt_c[9]); say(" ("); say_dec((i64)(g_vt_c[10] >> 20)); say(" MB), changed "); say_dec((i64)g_vt_c[11]);
    say(" | not watchable "); say_dec((i64)g_vt_c[12]); say(", page queries "); say_dec((i64)g_vt_c[13]); say(", same address under another descriptor "); say_dec((i64)g_vt_c[16]); say(", overlap with a texture at another address "); say_dec((i64)g_vt_c[17]); say(", table full "); say_dec((i64)g_vt_c[18]); say("\n");
}
static void vmap_submit(void) {
    if (!g_vm_h || g_vm_off) return;
    vm_lock();
    { u32 seq = g_vm_seq, n = g_vm_nact;
      for (u32 gap = n / 2; gap; gap /= 2) for (u32 i = gap; i < n; i++) { u64 t = g_vm_act[i]; u32 j = i; for (; j >= gap && g_vm_act[j - gap] > t; j -= gap) g_vm_act[j] = g_vm_act[j - gap]; g_vm_act[j] = t; }
      for (u32 i = 0; i < n; ) { u64 k0 = g_vm_act[i], k1 = k0; u32 j = i + 1; while (j < n && g_vm_act[j] == k1 + 1) { k1 = g_vm_act[j]; j++; }
          VmBlk *a = vm_blk(k0, 0), *z = vm_blk(k1, 0); int fail = 1;
          if (a && z && z->hi) { vm_query((k0 << 16) + a->lo, (k1 << 16) + z->hi, seq, &fail); g_vm_c[16]++; }
          if (fail && k1 > k0) for (u64 k = k0; k <= k1; k++) { VmBlk *b = vm_blk(k, 0); int f2 = 1; if (b && b->hi > b->lo) vm_query((k << 16) + b->lo, (k << 16) + b->hi, seq, &f2); if (f2) g_vm_c[4]++; }
          else if (fail) g_vm_c[4]++;
          i = j; }
      for (u32 i = 0; i < g_vm_np; i++) { const VmPend *p = &g_vm_p[i]; u64 e = p->base + p->bytes; int wr = 0; u32 np = 0;
          for (u64 a = p->base & ~4095ull; a < e && np < 1024 && !wr; a += 4096, np++) { VmBlk *b = vm_blk(a >> 16, 0); if (b && b->ver[(a >> 12) & 15] == seq) wr = 1; }
          if (!wr) continue;
          if (p->dec) { g_vm_c[15]++; continue; }
          g_vm_c[8]++; g_vm_c[9 + (p->cs ? 3 : 0) + (p->bytes <= 4096 ? 0 : p->bytes <= 65536 ? 1 : 2)]++;
          { u32 t = 0; for (; t < VM_TOP; t++) if (!g_vm_tn[t] || (g_vm_tb[t] == p->bytes && g_vm_tc[t] == p->cs)) break;
            if (t < VM_TOP) { g_vm_tb[t] = p->bytes; g_vm_tc[t] = p->cs; g_vm_tn[t]++; } else g_vm_c[19]++; } }
      g_vm_np = 0; g_vm_nact = 0; g_vm_seq++; g_vm_sub++;
      if ((g_vm_sub & 16383) == 0) {
          say("  n356 VMAP (shadow) after "); say_dec((i64)g_vm_sub); say(" submits: bindings "); say_dec((i64)g_vm_c[0]); say(" (existing rule: read at submit "); say_dec((i64)g_vm_c[1]); say(", draw-call copy "); say_dec((i64)g_vm_c[2]);
          say("); blocks tracked "); say_dec((i64)g_vm_nblk); say("; write-watch queries "); say_dec((i64)g_vm_c[3]); say(" in "); say_dec((i64)g_vm_c[16]); say(" runs, not watchable "); say_dec((i64)g_vm_c[4]); say(", pages written "); say_dec((i64)g_vm_c[5]);
          say(" | bindings on pages written since the previous submit: read at submit "); say_dec((i64)g_vm_c[15]); say(", DRAW-CALL COPY (disagreement with the map's rule) "); say_dec((i64)g_vm_c[8]);
          say(" [gfx <=4K "); say_dec((i64)g_vm_c[9]); say(", 4-64K "); say_dec((i64)g_vm_c[10]); say(", >64K "); say_dec((i64)g_vm_c[11]); say("; compute "); say_dec((i64)g_vm_c[12]); say(", "); say_dec((i64)g_vm_c[13]); say(", "); say_dec((i64)g_vm_c[14]);
          say("] | overlapping different ranges "); say_dec((i64)g_vm_c[6]); say("; overflows: pending "); say_dec((i64)g_vm_c[7]); say(", active "); say_dec((i64)g_vm_c[18]); say(", table "); say_dec((i64)g_vm_c[17]); say(" | sizes of those draw-call copies (bytes x count, c = compute):");
          for (u32 t = 0; t < VM_TOP && g_vm_tn[t]; t++) { say(" "); say_dec((i64)g_vm_tb[t]); say(g_vm_tc[t] ? "c x" : " x"); say_dec((i64)g_vm_tn[t]); } say("; other sizes "); say_dec((i64)g_vm_c[19]); say("\n"); vmap_tex_report(); } }
    vm_unlock();
}
