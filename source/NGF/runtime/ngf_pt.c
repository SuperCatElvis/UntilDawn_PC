/* ngf_pt.c - w60_248 P1c-R (dev, off by default): (c) --ngf-mem-spantab per-record span tables, (d) --ngf-mem-wext GPU-measured
   written extent, NGF GPU time per executed frame, write-back CPU-skip check (wbself; w60_250 per-page check generations). Included by ngf_mem.c (before
   nm_wb_emit). Design and rules: bench\agents\w36_feas\P1CR_SPANLOOKUP.md. Approval: ROADMAP_v060 s0.16 (user, 3 Dec 2026).
   Fence rule unchanged: a table block, a wext slot or a span is reused only after the frame that last uses it completed on
   the GPU (udr_marker_done). Native allocation descriptors only: inputs are the game's buffer descriptors (base, size) and our
   own kept-region slots. No PS4 memory / page-table / register / PM4 model; nothing from E6. */
#include "ngf_pt_core.h"
enum { PT_MAXS = 16384, PT_WQ_N = 65536, PT_WXMAGIC = 0x57584554u, PT_FL_N = 4096 };
static PtDd *g_pt_dd; static u64 g_pt_tabb, g_pt_tabbf; static PtWxPool *g_pt_wxp; static PtHist *g_pt_hist;
static u32 *g_pt_bwx;   /* per binding of g_c5_b: bit 31 = a written binding served by a span table (or the legacy path under spantab), low = wext slot + 1 */
static u32 g_pt_tab[PT_TAB_MAXW]; static u64 g_pt_so[PT_MAXS]; static u32 g_pt_s1[PT_MAXS];   /* submit thread only */
static u64 g_pt_hw_tabw, g_pt_hw_spans; static u32 g_pt_hw_wq, g_pt_hw_wxs, g_pt_wsct;   /* w60_254 R29: extent queue / extent slots in use high-water; pt_wt_seen 4 came from the page table */
typedef struct { u64 a, nd; u32 nmap, slot, clo, chi; } PtWq;   /* one written range of an executed frame (slot ~0: not measured) */
static PtWq *g_pt_wq; static u32 g_pt_wqh, g_pt_wqt;
static u64 g_pt_fkl[PT_FL_N], g_pt_fkh[PT_FL_N], g_pt_fal[PT_FL_N], g_pt_fah[PT_FL_N]; static u32 g_pt_fnk, g_pt_fna, g_pt_ftag; static int g_pt_fon;   /* drain filter of one frame */
static u32 g_pt_wxclo[PT_WX_N], g_pt_wxchi[PT_WX_N];   /* the copy window of each slot at its last emit (relative) */
/* w60_253 R27 instrument (printed always, no behaviour change): NM_PTTBF split by site (NM_PTTBFR / W / P; NM_PTTBF stays the sum), table
   sizes, the circular part at the first failure (bytes per live epoch, span-table bytes among them, executed / completed frames).
   Buckets: <= 1, 2, 4, 8, 16, > 16 KB. */
static u64 g_pt_szm[6], g_pt_szf[6], g_pt_circhw, g_pt_tabep[64], g_pt_tabepk[64];
static u64 g_pt_f1ep, g_pt_flep, g_pt_fnep, g_pt_f1x, g_pt_f1d, g_pt_f1fep, g_pt_f1used, g_pt_f1ask, g_pt_f1tab, g_pt_f1slab, g_pt_f1eb[8]; static u32 g_pt_f1neb;
static u32 pt_szb(u64 b) { return b <= 1024 ? 0 : b <= 2048 ? 1 : b <= 4096 ? 2 : b <= 8192 ? 3 : b <= 16384 ? 4 : 5; }
/* w60_253 R27 --ngf-mem-ptfix: a fence-backed table slab in the fixed region. Under an active span table the R3 bias-table slab (slots 0-4
   above the zero region) is idle: every record's table is a span table (nm_pt_rec), never nm_tb_get. A span table that finds the circular
   part full takes a run of 256-byte blocks here. Each block carries the frame marker of the LAST frame whose draws read it (g_nm_xser + 1 at
   submission, renewed on a dedupe hit); a block is reused only after udr_marker_done reached that marker (fence-backed, never by epoch
   count alone). [0, 1024) is never written: the zero region (bias binding offset 0, range 768) stays zero. The ring is not enlarged.
   Lock / submit order relied on: the table is placed on the submit thread (nm_submit, outside c5_lock); the slab is changed only under
   c5_lock; the bounded wait sleeps with NO lock held and waits only while a block's marker is already EMITTED (tag <= g_nm_xser: its
   frame was flushed by c5_execute -> nm_frame_done) - the backend retires an emitted marker without the submit thread (as the R8
   pressure wait relies on). Never waits for the current frame's own blocks (tag g_nm_xser + 1: emitted only after this submit returns).
   Every wait is bounded (PT_FX_WAIT_MS per table, PT_FX_EP_MS per epoch) and counted. */
enum { PT_TS_LO = 1024, PT_TS_HI = PT_WX_SLOT << PT_SPAN_SH, PT_TS_B = 256, PT_TS_N = (PT_TS_HI - PT_TS_LO) / PT_TS_B, PT_FX_WAIT_MS = 50, PT_FX_EP_MS = 200 };
static u32 g_pt_tst[PT_TS_N], g_pt_tso[PT_TS_N], g_pt_tsc;   /* per block: marker of its last frame (0 = unused); first block + 1 of its table; next-fit cursor */
static u64 g_pt_fxw_us, g_pt_fxw_max, g_pt_fxw_ep, g_pt_fxw_epus, g_pt_tshw, g_pt_tsuse;
static int pt_ts_free(u32 b, u32 d) { return !g_pt_tst[b] || (int)(g_pt_tst[b] - d) <= 0; }
static u64 pt_ts_take(u32 nb, u32 tg, u32 d) {   /* under c5_lock: a run of nb free blocks (next fit, no wrap inside a run), ~0 none */
    if (!nb || nb > PT_TS_N) return ~0ull;
    for (u32 n = 0, b = g_pt_tsc % PT_TS_N; n < PT_TS_N; ) {
        if (b + nb > PT_TS_N) { n += PT_TS_N - b; b = 0; continue; }
        u32 k = 0; while (k < nb && pt_ts_free(b + k, d)) k++;
        if (k == nb) { int re = 0; for (k = 0; k < nb; k++) { if (g_pt_tst[b + k]) re = 1; g_pt_tst[b + k] = tg; g_pt_tso[b + k] = b + 1; }
            if (re) nm_cnt(NM_PTFXREC, 1); g_pt_tsc = (b + nb) % PT_TS_N;
            { u64 u = 0; for (u32 q = 0; q < PT_TS_N; q++) if (!pt_ts_free(q, d)) u++; if (u > g_pt_tshw) g_pt_tshw = u; }
            return (u64)PT_TS_LO + (u64)b * PT_TS_B; }
        n += k + 1; b += k + 1; }
    return ~0ull;
}
static int pt_ts_waitable(u32 d) {   /* under c5_lock: a block whose marker is emitted (its frame flushed) but not complete */
    for (u32 b = 0; b < PT_TS_N; b++) { u32 t = g_pt_tst[b]; if (t && (int)(t - d) > 0 && (int)(t - g_nm_xser) <= 0) return 1; }
    return 0;
}
static u64 pt_ts_pending(u32 d) { u64 u = 0; for (u32 q = 0; q < PT_TS_N; q++) if (!pt_ts_free(q, d)) u++; return u * PT_TS_B; }   /* under c5_lock */
static u64 pt_ts_place(u64 b4) {   /* outside c5_lock (submit thread): slab placement, bounded wait for emitted markers; ~0 = not placed */
    u32 nb = (u32)((b4 + PT_TS_B - 1) / PT_TS_B);
    c5_lock(); u64 off = pt_ts_take(nb, g_nm_xser + 1, udr_marker_done(g_nr_vk)); int can = off == ~0ull && pt_ts_waitable(udr_marker_done(g_nr_vk)); c5_unlock();
    if (off == ~0ull && can) {
        if (g_pt_fxw_ep != g_c5_ep) { g_pt_fxw_ep = g_c5_ep; g_pt_fxw_epus = 0; }
        u64 t0 = plat_ticks(), tps = plat_ticks_per_sec(), lim = tps * PT_FX_WAIT_MS / 1000, elim = tps * PT_FX_EP_MS / 1000;
        if (g_pt_fxw_epus < elim) { nm_cnt(NM_PTFXW, 1);
            for (;;) { plat_sleep_ms(1);
                c5_lock(); u32 d = udr_marker_done(g_nr_vk); off = pt_ts_take(nb, g_nm_xser + 1, d); can = off == ~0ull && pt_ts_waitable(d); c5_unlock();
                u64 dt = plat_ticks() - t0;
                if (off != ~0ull || !can) break;
                if (dt >= lim || g_pt_fxw_epus + dt >= elim) { nm_cnt(NM_PTFXWTO, 1); break; } }
            u64 dt = plat_ticks() - t0, us = tps ? dt * 1000000 / tps : 0; g_pt_fxw_epus += dt; g_pt_fxw_us += us; if (us > g_pt_fxw_max) g_pt_fxw_max = us; } }
    if (off != ~0ull) { nm_cnt(NM_PTFXS, 1); nm_cnt(NM_PTFXSB, (u64)nb * PT_TS_B); }
    return off;
}

static void pt_ws_clear(u32 floor); static u32 g_pt_wsovf;   /* w60_250 (wbself, below) */
static void pt_reset(void) {   /* nm_reset (window start, under c5_lock): decide whether the options run in this window */
    g_pt_on = 0; g_pt_wx = 0; g_pt_fon = 0;
    h_memset(g_pt_tst, 0, sizeof g_pt_tst); h_memset(g_pt_tso, 0, sizeof g_pt_tso); g_pt_tsc = 0; h_memset(g_pt_tabepk, 0, sizeof g_pt_tabepk);   /* w60_253 R27: the slab restarts with the window */
    pt_ws_clear(g_pt_wsg + 1); g_pt_wsovf = 0;   /* w60_250: write-tracking harvests from this window only */
    if (g_ngf_mem_spantab) { const char *why = 0;
        if (!g_ngf_p1cr || g_ngf_mem != 1) why = "needs --ngf-p1cr with --ngf-mem --ngf-mem-wb";
        else if (!g2s_native_bias || !g2s_native_spantab) why = "the translator lookup is not enabled";
        else if (!g_nr_vk || udr_max_storage_range(g_nr_vk) < C5_PERMR) why = "maxStorageBufferRange of this device is below 128 MB (or unknown)";
        if (!why && !g_pt_dd) { g_pt_dd = (PtDd *)calloc(PT_DD_N, sizeof(PtDd)); if (!g_pt_dd) why = "no memory for the table cache"; }
        if (why) { say("    w60_248 SPANTAB DISABLED: --ngf-mem-spantab "); say(why); say(" (this window runs WITHOUT span tables)\n"); }
        else { g_pt_on = 1; h_memset(g_pt_dd, 0, (u64)PT_DD_N * sizeof(PtDd)); if (g_c5_perm < ((u64)PT_SPAN0 << NM_SH)) g_c5_perm = (u64)PT_SPAN0 << NM_SH; } }
    if (g_ngf_mem_ptfix && !g_pt_on) say("    w60_253 PTFIX DISABLED: --ngf-mem-ptfix needs an active --ngf-mem-spantab (this window runs WITHOUT it)\n");
    if (g_ngf_mem_wext) { const char *why = 0;
        if (!g_pt_on) why = "needs an active --ngf-mem-spantab";
        if (!why && !g_pt_wxp) { g_pt_wxp = (PtWxPool *)calloc(1, sizeof(PtWxPool)); g_pt_hist = (PtHist *)calloc(1, sizeof(PtHist)); g_pt_bwx = (u32 *)calloc(C5_B_N, 4); g_pt_wq = (PtWq *)calloc(PT_WQ_N, sizeof(PtWq));
            if (!g_pt_wxp || !g_pt_hist || !g_pt_bwx || !g_pt_wq) { free(g_pt_wxp); free(g_pt_hist); free(g_pt_bwx); free(g_pt_wq); g_pt_wxp = 0; g_pt_hist = 0; g_pt_bwx = 0; g_pt_wq = 0; why = "no memory for the extent tables"; } }
        if (why) { say("    w60_248 WEXT DISABLED: --ngf-mem-wext "); say(why); say("\n"); }
        else { g_pt_wx = 1; pt_wx_init(g_pt_wxp); g_pt_wqh = g_pt_wqt = 0; } }   /* (the history survives windows: same game ranges) */
    if (!g_pt_wx && g_pt_on && !g_pt_bwx) g_pt_bwx = (u32 *)calloc(C5_B_N, 4);
}

/* ---------------------------------------------------------------- (c) scattered span allocation */
static int nm_pt_room(u64 s0, u64 s1) {   /* under c5_lock: every missing span of s0..s1 can be placed (nothing is taken here) */
    u64 miss = 0; for (u64 si = s0; si <= s1; si++) if (nm_slot(si, 0) < 0) miss++;
    if (!miss) return 1;
    nm_map_need(miss);
    if (g_nm_nspan + miss >= NM_MAP_N / 2) return 0;
    u64 top = (g_c5_perm + NM_SPAN - 1) & ~(u64)(NM_SPAN - 1), lim = nm_toplim(), room = top >= lim ? 0 : (lim - top) >> NM_SH;
    if (miss <= room) return 1;
    if (g_ngf_mem_capfix) nr_retire_poll_l(NR_SPAN_SLOT, ~0u);   /* w60_257: completed SPAN_SLOT items count as ready here too */
    u32 d = udr_marker_done(g_nr_vk); u64 rdy = 0;
    for (u64 sl = 0; sl < NM_SLOTSR && rdy + room < miss; sl++) if (nm_fr_ok(sl, d)) rdy++;
    return rdy + room >= miss;
}
static void nm_pt_alloc(u64 s0, u64 s1, u64 *so) {   /* under c5_lock, after nm_pt_room: existing spans stay, missing ones anywhere */
    for (u64 si = s0; si <= s1; si++) { int k = nm_slot(si, 0);
        if (k >= 0) { so[si - s0] = g_nm_so[k]; g_nm_su[k] = g_c5_ep; g_nm_sx[k] = g_nm_xser + 1; continue; }
        int m = nm_slot(si, 1); u64 at = nm_fr_take1(~0ull); nm_cd_place(at == ~0ull ? (g_c5_perm + NM_SPAN - 1) & ~(u64)(NM_SPAN - 1) : at, si, at == ~0ull);   /* a ready retired slot first (fence rule), else the top */
        if (at == ~0ull) { at = (g_c5_perm + NM_SPAN - 1) & ~(u64)(NM_SPAN - 1); g_c5_perm = at + NM_SPAN; }
        g_nm_sk[m] = si + 1; g_nm_so[m] = at; g_nm_su[m] = g_c5_ep; g_nm_sx[m] = g_nm_xser + 1; g_nm_sw[m] = g_nm_swb[m] = g_nm_swf[m] = 0; g_nm_sfl[m] = 0; g_nm_spq[m] = 0; g_nm_sg[m] = ++g_nm_sgc; g_nm_nspan++; nm_cnt(NM_SPANS, 1);
        so[si - s0] = at; }
    g_c5_ring_used = g_c5_perm + g_c5_bktop + (g_c5_vh - g_c5_vt); if (g_c5_ring_used > g_c5_ring_peak) g_c5_ring_peak = g_c5_ring_used;
}
/* nm_bind_i for span tables: [a, a + n) served by spans that need not be contiguous. so[k] = ring offset of span (a >> 16) + k.
   1 = served (*nsp spans), 0 = not (the caller decides as nm_bind_i's callers do; *ovp = overlaps GPU-written memory). */
/* n195 PTCACHE (--ngf-mem-ptcache, dev, OFF): nm_pt_room + nm_pt_alloc for a span range s0..s1 whose spans all exist cost two
   hash probes per span (43 k per on_submit call in lodge_long = 79 % of the span-table time). Within one epoch and one execution
   serial an all-present range gives the same ring offsets and the same usage marks (su = epoch, sx = serial + 1), so a direct-mapped
   cache of the offsets, valid while the span map is unchanged (g_w50_ptgen), answers it with no probe and no write. Under c5_lock. */
enum { W50_PTC_N = 4096, W50_PTC_S = 64 };
typedef struct { u64 s0, s1; u32 gen, ep, xs, ok; u64 so[W50_PTC_S]; } W50Ptc;
static u32 g_w50_ptc; static W50Ptc *g_w50_ptct; static u64 g_w50_ptcn[3];   /* [0] hits [1] stored [2] misses */
static int w50_ptc_get(u64 s0, u64 s1, u64 *so) {
    if (!g_w50_ptct || s1 - s0 + 1 > W50_PTC_S) return 0;
    W50Ptc *e = &g_w50_ptct[(u32)(((s0 * 0x9E3779B97F4A7C15ull) ^ (s1 * 0xC2B2AE3D27D4EB4Full)) >> 40) & (W50_PTC_N - 1)];
    if (!e->ok || e->s0 != s0 || e->s1 != s1 || e->gen != g_w50_ptgen || e->ep != (u32)g_c5_ep || e->xs != (u32)g_nm_xser) { g_w50_ptcn[2]++; return 0; }
    __builtin_memcpy(so, e->so, (s1 - s0 + 1) * 8); g_w50_ptcn[0]++; return 1; }
static void w50_ptc_put(u64 s0, u64 s1, const u64 *so) {
    if (!g_w50_ptct || s1 - s0 + 1 > W50_PTC_S) return;
    W50Ptc *e = &g_w50_ptct[(u32)(((s0 * 0x9E3779B97F4A7C15ull) ^ (s1 * 0xC2B2AE3D27D4EB4Full)) >> 40) & (W50_PTC_N - 1)];
    e->s0 = s0; e->s1 = s1; e->gen = g_w50_ptgen; e->ep = (u32)g_c5_ep; e->xs = (u32)g_nm_xser; __builtin_memcpy(e->so, so, (s1 - s0 + 1) * 8); e->ok = 1; g_w50_ptcn[1]++; }
static u32 g_w50_ptf; static u64 g_w50_ptfn[3];   /* w50 PTFAST: [0] answered without the lock, [1] overlap (locked path), [2] lock busy / changed (locked path) */
static volatile u64 g_w50_bpt[10];   /* n223 BPPROF (with --ngf-diag-subprof): nm_bind_pt parts in cycles: 0 c5_lock wait, 1 iv lookup + checks, 2 room / alloc, 3 RMIR pages, 4 RMIR emit, 5 copy path (pieces + emits), 6 calls past PTFAST, 7 RMIR calls, 8 copy-path calls */
#define W50_BP(k) if (g_w50_sp) { u64 t1b_ = __builtin_ia32_rdtsc(); g_w50_bpt[k] += t1b_ - tb_; tb_ = t1b_; }
static int nm_bind_pt(u64 a, u64 n, int wr, u64 *so, u32 *nsp, int *ovp) {
    *ovp = 0; *nsp = 0;
    if (g_ngf_mem != 1 || !n || (a & 3) || !nsh_rd_ok(a, n)) return 0;
    u64 b4 = (n + 3) & ~3ull, e = a + b4, s0 = a >> NM_SH, s1 = (e - 1) >> NM_SH;
    if (s1 - s0 + 1 > PT_MAXS) { nm_cnt(NM_PTFAIL, 1); return 0; }
    u64 pls[NM_PC_N], phs[NM_PC_N], *pl = pls, *ph = phs; u32 np = 0, pcap = NM_PC_N;
    if (g_w50_ptf && !wr && !g_w50_rmq && !g_ow_r3q) {   /* w50 PTFAST (--ngf-mem-ptfast, dev, OFF): the read-only "touches no GPU-written range" answer read without c5_lock
                                 (c5_lock sequence even and unchanged across the binary search = the same answer the locked read gives) */
        u32 q1 = __atomic_load_n(&g_c5_sq, __ATOMIC_ACQUIRE);
        if (!(q1 & 1)) { u32 niv = __atomic_load_n(&g_nm_niv, __ATOMIC_RELAXED); { u32 c_ = __atomic_load_n(&g_nm_ivc, __ATOMIC_RELAXED); if (niv > c_) niv = c_; }
            u32 lo = 0, hi = niv; while (lo < hi) { u32 m = (lo + hi) / 2; if (__atomic_load_n(&g_nm_ivh[m], __ATOMIC_RELAXED) > a) hi = m; else lo = m + 1; }
            int ov0 = lo < niv && __atomic_load_n(&g_nm_ivl[lo], __ATOMIC_RELAXED) < e;
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (__atomic_load_n(&g_c5_sq, __ATOMIC_RELAXED) == q1) { if (!ov0) { g_w50_ptfn[0]++; return 0; } g_w50_ptfn[1]++; } else g_w50_ptfn[2]++; } else g_w50_ptfn[2]++; }
    u64 tb_ = g_w50_sp ? __builtin_ia32_rdtsc() : 0; if (g_w50_sp) g_w50_bpt[6]++;
    c5_lock(); W50_BP(0)
    u32 f = nm_iv_first(a); int ov = f < g_nm_niv && g_nm_ivl[f] < e;
    if (!wr && !ov && !g_w50_rmq && !g_ow_r3q) { c5_unlock(); return 0; }
    if (g_ngf_mem_capdiag) { u64 ms = 0; for (u64 si = s0; si <= s1; si++) if (nm_slot(si, 0) < 0) ms++; g_nm_cdba = a; g_nm_cdmiss = ms;   /* w60_255 capdiag: the ask */
        if (ms) { g_nm_cdask[ms == 1 ? 0 : ms <= 4 ? 1 : ms <= 16 ? 2 : ms <= 64 ? 3 : ms <= 256 ? 4 : 5]++; nm_cd_ev(6, ms, a, b4 | ((u64)(wr != 0) << 63)); } }
    W50_BP(1)
    int phit = g_w50_ptc && !g_ngf_mem_capdiag && w50_ptc_get(s0, s1, so);   /* n195 PTCACHE */
    int ok = phit ? 1 : nm_pt_room(s0, s1);
    if (!ok && g_ngf_p1cr) {   /* n640 GROW FIRST (see nm_pressure) */
        c5_unlock(); while (!ok && nm_grow()) { c5_lock(); ok = nm_pt_room(s0, s1); c5_unlock(); }
        c5_lock(); ok = ok || nm_pt_room(s0, s1);
        f = nm_iv_first(a); ov = f < g_nm_niv && g_nm_ivl[f] < e; }
    if (!ok && g_ngf_p1cr) {   /* the w60_242 R8 pressure release, then the same room check */
        u64 cdt0 = plat_ticks();   /* w60_255 capdiag */
        nm_cnt(NM_PRESS, 1); c5_unlock();
        { u64 t0 = plat_ticks(), lim = plat_ticks_per_sec() / 5; while ((int)(udr_marker_done(g_nr_vk) - __atomic_load_n(&g_nm_xser, __ATOMIC_ACQUIRE)) < 0 && plat_ticks() - t0 < lim) plat_sleep_ms(1); }
        nm_wb_drain();
        c5_lock(); { u64 g0 = g_nm_n[NM_GCSP]; nm_span_gc_m(1); nm_cnt(NM_PRESSEV, g_nm_n[NM_GCSP] - g0); }
        ok = nm_pt_room(s0, s1);
        if (!ok && nm_fr_pending()) { c5_unlock(); int okw = 0; for (int w = 0; w < 200 && !okw; w++) { plat_sleep_ms(1); c5_lock(); okw = !nm_fr_pending(); c5_unlock(); }
            if (!okw) nm_cnt(NM_RWTO, 1); c5_lock(); ok = nm_pt_room(s0, s1); }
        while (!ok) { c5_unlock(); int g = nm_grow_need(); c5_lock(); if (!g) break; ok = nm_pt_room(s0, s1); }   /* n642 (see nm_pressure) */
        if (ok) nm_cnt(NM_PRESSOK, 1);
        g_w47_prt += plat_ticks() - cdt0;   /* w47 F1c (count) */
        if (g_ngf_mem_capdiag) { u64 dt = plat_ticks() - cdt0; g_nm_cdpr_n++; g_nm_cdpr_tk += dt; if (dt > g_nm_cdpr_mx) g_nm_cdpr_mx = dt; }
        f = nm_iv_first(a); ov = f < g_nm_niv && g_nm_ivl[f] < e; }
    if (!ok) { nm_fl_note(b4, wr); c5_unlock(); nm_cnt(NM_CONF, 1); nm_cnt(NM_PTFAIL, 1); if (ov) nm_cnt(NM_OVLF, 1); *ovp = ov; return 0; }
    if (!phit) { nm_pt_alloc(s0, s1, so); if (g_w50_ptc) w50_ptc_put(s0, s1, so); }   /* n195 PTCACHE: stored after the allocation (all spans now exist, marks set) */
    W50_BP(2)
    if (g_ow_r3q && !wr && !ov) {   /* n486 R3: the independent page store (no RMIR function) */
        if (!r3_pages(a, e, s0, so)) { c5_unlock(); return 0; }
        c5_unlock(); r3_emit(); nm_cnt(NM_BR, 1); nm_cnt(NM_PTSP, s1 - s0 + 1); if (s1 - s0 + 1 > g_pt_hw_spans) g_pt_hw_spans = s1 - s0 + 1;
        *nsp = (u32)(s1 - s0 + 1); return 1; }
    if (g_w50_rmq && !wr && !ov) {   /* w50 RMIR: VALID pages are not uploaded again */
        if (g_w50_sp) g_w50_bpt[7]++;
        if (!w50_rm_pages(a, e, s0, so)) { c5_unlock(); g_w50_rmun = 0; return 0; }
        c5_unlock(); W50_BP(3) w50_rm_emit(); W50_BP(4) nm_cnt(NM_BR, 1); nm_cnt(NM_PTSP, s1 - s0 + 1); if (s1 - s0 + 1 > g_pt_hw_spans) g_pt_hw_spans = s1 - s0 + 1;
        *nsp = (u32)(s1 - s0 + 1); return 1; }
    u32 hd = (u32)(((a ^ b4 * 0x9E3779B97F4A7C15ull) * 0xC2B2AE3D27D4EB4Full) >> 40) & (NM_DD_N - 1);
    int dup = g_nm_dd[hd].base == a && g_nm_dd[hd].bytes == b4 && g_nm_dd[hd].ep == NM_DDKEY();
    u64 uph = 0; int upc = g_w50_upv != 0;   /* n245 UPVER (dev, OFF): pieces computed for hits too, hashed = the bytes the game holds at THIS submission */
    if (!dup || upc) { u64 cur; int over;
    pt_pc_again:
        cur = a; over = 0; np = 0;
        for (u32 i = f; i < g_nm_niv && g_nm_ivl[i] < e && cur < e; i++) {
            if (g_nm_ivl[i] > cur) { if (np >= pcap) { over = 1; break; } pl[np] = cur; ph[np] = g_nm_ivl[i]; np++; }
            if (g_nm_ivh[i] > cur) cur = g_nm_ivh[i]; }
        if (!over && cur < e) { if (np >= pcap) over = 1; else { pl[np] = cur; ph[np] = e; np++; } }
        if (over && pl == pls) { u64 *hb = (u64 *)malloc((u64)2 * NM_PC_BIG * 8); if (hb) { pl = hb; ph = hb + NM_PC_BIG; pcap = NM_PC_BIG; nm_cnt(NM_PCBIG, 1); goto pt_pc_again; } }
        if (over) { c5_unlock(); if (pl != pls) free(pl); nm_cnt(NM_PCF, 1); if (ov) nm_cnt(NM_OVLF, 1); *ovp = ov; return 0; }
        if (upc) { u64 hb = 0; uph = 0x9E3779B97F4A7C15ull; for (u32 i = 0; i < np; i++) { u64 lo = pl[i], hi = ph[i] < a + n ? ph[i] : a + n; if (hi > lo) { uph = (uph ^ c5_hash((const u8 *)lo, hi - lo)) * 0xC2B2AE3D27D4EB4Full; hb += hi - lo; } }
            __atomic_add_fetch(&g_w50_upvn[4], hb, __ATOMIC_RELAXED);
            if (dup) { __atomic_add_fetch(&g_w50_upvn[0], 1, __ATOMIC_RELAXED);
                if (g_nm_dd[hd].h != uph) { __atomic_add_fetch(&g_w50_upvn[1], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w50_upvn[2], hb, __ATOMIC_RELAXED);
                    if (g_w50_upvl < 64) { g_w50_upvl++; char t_[20]; say("  n245 UPVER MISMATCH (pt) flip "); say_dec((i64)g_c5_fl); say(" ep "); say_dec((i64)g_c5_ep); nsh_hex16(t_, a); say(" a 0x"); say(t_ + 6); say(" bytes "); say_dec((i64)b4); say(" ram "); say_dec((i64)hb); say(wr ? " W" : " R"); say(" first-upload submission "); say_dec((i64)g_nm_dd[hd].xs); say(" now "); say_dec((i64)g_nm_xser); say("\n"); }
                    if (g_w50_upv >= 2) { dup = 0; __atomic_add_fetch(&g_w50_upvn[3], 1, __ATOMIC_RELAXED); } } } }
        if (dup) np = 0; }
    if (wr && !nm_iv_add(a, e)) { c5_unlock(); if (pl != pls) free(pl); nm_cnt(NM_IVF, 1); if (ov) nm_cnt(NM_OVLF, 1); *ovp = ov; return 0; }
    if (wr) ow_claim(a, e);   /* n480 */
    if (wr) nm_w50_shseed(a, e);   /* w50 CPUWORDS (dev): seed the shadows (under c5_lock; the pages are read only) */
    if (wr && g_ngf_mem_evict) { u32 tg = g_nm_xser + 1; for (u64 si = s0; si <= s1; si++) { int k = nm_slot(si, 0); if (k >= 0) g_nm_sw[k] = tg; } }
    if (wr && (g_ngf_mem_ramchk || g_ngf_mem_wt)) { if (nm_wf_room()) { g_nm_wfl[g_nm_nwf] = a; g_nm_wfh[g_nm_nwf] = e; g_nm_nwf++; } else g_nm_wfovf = 1; }
    if (!dup) { g_nm_dd[hd].base = a; g_nm_dd[hd].bytes = b4; g_nm_dd[hd].ep = NM_DDKEY(); g_nm_dd[hd].h = uph; g_nm_dd[hd].xs = g_nm_xser; }
    if (!dup && g_ngf_mem_capdiag) nm_cd_ev(10, s1 - s0 + 1, a, b4 | ((u64)(wr != 0) << 63) | ((u64)(ov != 0) << 62));   /* w60_258 capdiag: a span-served binding (spans, address, bytes | wr << 63 | overlaps GPU-written << 62); once per (address, bytes, epoch) */
    c5_unlock();
    if (dup) nm_cnt(NM_DDUP, 1);
    for (u32 i = 0; i < np; i++)   /* RAM -> span copies, split at span boundaries (each span is its own slot) and at 4 MB */
        for (u64 lo = pl[i]; lo < ph[i]; ) {
            u64 se = ((lo >> NM_SH) + 1) << NM_SH, hi = ph[i] < se ? ph[i] : se;
            u64 src = (hi < a + n ? hi : a + n) - lo;   /* the last piece: the binding's bytes, zero-padded to 4 (nr_emit) */
            nr_room_wait(hi - lo + 64);
            UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = so[(lo >> NM_SH) - s0] + (lo & (NM_SPAN - 1)); bw.bytes = hi - lo;
            bw.pad = nm_gsh_up(bw.offset, (const u8 *)lo, src, hi - lo);   /* w50 GDSHADOW (0 when off) */
            __atomic_add_fetch(&g_w50_bws[5], (u64)(src), __ATOMIC_RELAXED); nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, (const void *)lo, src);
            nm_cnt(NM_UPB, src); nm_cnt(NM_UPN, 1); lo = hi; }
    if (pl != pls) free(pl);
    if (g_w50_sp) g_w50_bpt[8]++; W50_BP(5)
    nm_cnt(wr ? NM_BW : NM_BR, 1); if (ov) nm_cnt(NM_OVLS, 1); nm_cnt(NM_PTSP, s1 - s0 + 1);
    if (s1 - s0 + 1 > g_pt_hw_spans) g_pt_hw_spans = s1 - s0 + 1;
    *nsp = (u32)(s1 - s0 + 1); return 1;
}
/* a GPU -> GPU copy of [a, a + b4) from its scattered spans into a contiguous ring range (R6 uniform / index reads), one copy per
   span piece, all in the record's R6 batch (in order before it). Under c5_lock. 0 = no room. */
static int nm_pt_xcp(NgfX *X, u64 a, u64 b4, const u64 *so, u64 dst) {
    u64 s0 = a >> NM_SH;
    for (u64 lo = a; lo < a + b4; ) { u64 se = ((lo >> NM_SH) + 1) << NM_SH, hi = a + b4 < se ? a + b4 : se;
        if (!nm_xcp_l(&X->ncpb, X->cpb0, X->cpbn, so[(lo >> NM_SH) - s0] + (lo & (NM_SPAN - 1)), dst + (lo - a), hi - lo)) return 0;
        nm_cnt(NM_PTCP, 1); lo = hi; }
    return 1;
}
static u64 nm_pt_tab_get(const u32 *t, u32 nw) {   /* the ring offset of a span table with these words, ~0 none. The table is placed in the
    circular part of the ring (per-frame data, reclaimed by epoch like every record-time copy; never in the 128 MB kept region) and
    shared by every record of this epoch with the same words (64-bit content hash + size). */
    u64 h = pt_hash(t, nw), ep = g_c5_ep, off = pt_dd_find(g_pt_dd, h, nw, ep);
    if (off != ~0ull && off >= PT_TS_LO && off < PT_TS_HI) {   /* w60_253 R27: a slab table shared again - its blocks now serve this frame too */
        u32 b0 = (u32)((off - PT_TS_LO) / PT_TS_B), nb = (u32)(((u64)nw * 4 + PT_TS_B - 1) / PT_TS_B), tg; int own = 1;
        c5_lock(); tg = g_nm_xser + 1; for (u32 k = 0; k < nb && own; k++) own = b0 + k < PT_TS_N && g_pt_tso[b0 + k] == b0 + 1;
        if (own) for (u32 k = 0; k < nb; k++) if ((int)(tg - g_pt_tst[b0 + k]) > 0) g_pt_tst[b0 + k] = tg;
        c5_unlock();
        if (!own) { nm_cnt(NM_PTFXDDX, 1); off = ~0ull; } }
    if (off != ~0ull) { nm_cnt(NM_PTDUP, 1); return off; }
    u64 b4 = ((u64)nw * 4 + 255) & ~255ull; off = c5_circ_take(b4);
    if (off != ~0ull) { u64 cu = g_c5_vh - g_c5_vt; if (cu > g_pt_circhw) g_pt_circhw = cu;
        if (g_pt_tabepk[ep & 63] != ep + 1) { g_pt_tabepk[ep & 63] = ep + 1; g_pt_tabep[ep & 63] = 0; } g_pt_tabep[ep & 63] += b4; }
    else {   /* the circular part is full: every record-time copy fails then too */
        if (!g_nm_n[NM_PTTBFR]) {   /* w60_253 R27 instrument: the first failure */
            c5_lock(); u32 d = udr_marker_done(g_nr_vk);
            g_pt_f1ep = ep; g_pt_f1x = g_nm_xser; g_pt_f1d = d; g_pt_f1fep = g_c5_fep; g_pt_f1used = g_c5_vh - g_c5_vt; g_pt_f1ask = b4; g_pt_f1slab = pt_ts_pending(d); g_pt_f1tab = 0; g_pt_f1neb = 0;
            for (u64 e = ep - g_c5_fep > 7 ? ep - 7 : g_c5_fep; e <= ep; e++) { u64 by = (e < ep ? g_c5_eps[(e + 1) & 63] : g_c5_vh) - g_c5_eps[e & 63];
                if (g_pt_f1neb < 8) g_pt_f1eb[g_pt_f1neb++] = by; if (g_pt_tabepk[e & 63] == e + 1) g_pt_f1tab += g_pt_tabep[e & 63]; }
            c5_unlock(); }
        if (g_pt_flep != ep + 1) { g_pt_flep = ep + 1; g_pt_fnep++; }
        if (g_ngf_mem_ptfix) off = pt_ts_place(b4);   /* w60_253 R27 --ngf-mem-ptfix */
        if (off == ~0ull) { nm_cnt(NM_PTTBFR, 1); nm_cnt(NM_PTTBF, 1); g_pt_szf[pt_szb(b4)]++; if (g_ngf_mem_ptfix) nm_cnt(NM_PTFXNP, 1); return off; } }
    g_pt_szm[pt_szb(b4)]++;
    nr_room_wait(b4 + 64);
    UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = off; bw.bytes = (u64)nw * 4;
    __atomic_add_fetch(&g_w50_bws[6], (u64)((u64)nw * 4), __ATOMIC_RELAXED); nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, t, (u64)nw * 4);
    pt_dd_put(g_pt_dd, h, nw, ep, off); nm_cnt(NM_PTTAB, 1); g_pt_tabb += b4;
    if (nw > g_pt_hw_tabw) g_pt_hw_tabw = nw;
    return off;
}
static u32 nm_pt_wx_slot(u64 a, u64 nd, u32 nmap) {   /* (d): the extent slot of (a, nd) in this frame; dword index in the kept region, 0 = none */
    int fresh = 0; c5_lock(); u32 s = pt_wx_take(g_pt_wxp, a, nd, nmap, g_nm_xser + 1, udr_marker_done(g_nr_vk), &fresh); c5_unlock();
    if (s == ~0u) { nm_cnt(NM_WXSLF, 1); return 0; }
    if (fresh) { static const u32 init[4] = {0xFFFFFFFFu, 0, 0, 0}; nr_room_wait(16 + 64);
        UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = PT_WX_BYTE0 + (u64)s * 16; bw.bytes = 16;
        nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, init, 16); nm_cnt(NM_WXSL, 1); }
    return s + 1;
}
/* nm_submit with span tables: one record (its bindings, R6 reads, the table) */
/* w46_m9_28 R29 (--ngf-c5-buf-fwd): a dispatch writes [a, a + n) as a buffer; so[k] = ring offset of span (a >> 16) + k. When a registered
   image of that size lies at a, its forward is noted for emission after the dispatch. The first 4 cases are named with the constants bound. */
static void w46_bfw_note(NgfX *X, u64 a, u64 n, const u64 *so, u32 ns) {
    u32 id = 0, fmt = 0, w = 0, h = 0; g_bfw_n[0]++;
    if ((a & 0xFFF) || !ngf_res_rt_image_bytes(a, n, &id, &fmt, &w, &h)) return;
    g_bfw_n[1]++;
    u64 tb = udr_format_bytes(fmt), need = (u64)w * h * tb; u32 nsp = (u32)(((a + need - 1) >> NM_SH) - (a >> NM_SH) + 1);
    if (nsp > ns || nsp > BFW_SP) { g_bfw_n[3]++; return; }
    u32 q = g_bfw_i++ & (BFW_N - 1); C5Bfw *f = &g_bfw[q]; f->img = id; f->w = w; f->h = h; f->tb = (u32)tb; f->a = a; for (u32 k = 0; k < nsp; k++) f->so[k] = so[k];
    X->bf = q + 1;
    static u32 s_n; if (s_n++ < 4) { say("  w46 buf-fwd: dispatch writes "); say_hex(a); say(" + "); say_dec((i64)n); say(" bytes = image "); say_dec((i64)id); say(" fmt "); say_dec((i64)fmt); say(" "); say_dec((i64)w); say("x"); say_dec((i64)h); say("; small constant ranges bound:");
        for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j; u64 ca = g_c5_bsrc[i] ? g_c5_bsrc[i] : g_nm_ba[i]; u32 cn = g_c5_bsrc[i] ? g_c5_bsrn[i] : (g_nm_bl[i] & 0x7FFFFFFFu);
            if (!ca || ca == a || !cn || cn > 32 || (ca & 3) || !nsh_rd_ok(ca, cn)) continue;
            say(" ["); say_dec((i64)g_c5_b[i].binding); say("]"); for (u32 k = 0; k + 4 <= cn; k += 4) { say(" "); say_hex(*(const u32 *)(ca + k)); } }
        say("\n"); }
}
#define W50_PP(k) if (g_w50_sp) { u64 t1_ = __builtin_ia32_rdtsc(); g_w50_spt[k] += t1_ - tp_; tp_ = t1_; }   /* n194 PTPROF (with --ngf-diag-subprof, dev): parts of one record's span table */
/* REGRESSION GUARD D1a: square dust / wrong streamed textures. Cause: GPU-written read source above 16 MB marked and the whole pool copy refused. Fixed: n307/n309. Check lodge_cut before changing this (guards.py). */
static void nm_pt_rec(NgfX *X) {
    u64 tp_ = g_w50_sp ? __builtin_ia32_rdtsc() : 0; if (g_w50_sp) { g_w50_spt[24]++; g_w50_spt[25] += X->nb; }
    u32 *t = g_pt_tab; h_memset(t, 0, PT_HDR_W * 4); u32 nw = PT_HDR_W; int anyb = 0, drop = 0; u32 bj = ~0u; X->bf = 0;   /* w46_m9_28 */
    nm_cnt(NM_SUBR, 1);
    for (u32 j = 0; j < X->nb && !drop; j++) { u32 i = X->b0 + j; UdrBinding *b = &g_c5_b[i]; u64 a = g_nm_ba[i];
        if (g_w50_dgmrg && g_w50_dgxa && g_c5_bsrc[i] && g_c5_bsrn[i] && g_c5_bsrn[i] != 0xFFFFFFFFu) { u64 sa_ = g_c5_bsrc[i], sn_ = g_c5_bsrn[i], k_ = sa_ | ((sn_ & 0xFFFFFFull) << 40), hh_ = ((sa_ >> 4) ^ sn_ * 0x9E37u) & 65535;   /* n262 FATE (diag): where each learned draw-call copy goes at submission */
            if (__atomic_load_n(&g_w50_dgxa[hh_], __ATOMIC_RELAXED) == k_) { u32 why_ = !a ? 0 : a != sa_ ? 1 : (g_c5_bbz && g_c5_bbz[i]) ? 2 : (a & 3) ? 3 : (g_nm_bl[i] >> 31) ? 7 : b->type == UDR_BIND_STORAGE_BUFFER && b->binding < G2S_BIAS_BINDING ? 8 : b->type == UDR_BIND_STORAGE_BUFFER ? 4 : b->type == UDR_BIND_UNIFORM_BUFFER ? 5 : 6;
                __atomic_add_fetch(&g_w50_dgfx[why_], 1, __ATOMIC_RELAXED);
                if (why_ != 8 && g_w50_dgfxl < 48) { g_w50_dgfxl++; char t_[20]; say("  n262 FATE learned copy NOT on the merge path: reason "); say_dec(why_); nsh_hex16(t_, sa_); say(" src 0x"); say(t_ + 6); nsh_hex16(t_, a); say(" na 0x"); say(t_ + 6); say(" bytes "); say_dec((i64)sn_); say(" binding "); say_dec(b->binding); say(" type "); say_dec(b->type); say(" kind "); say_dec(X->kind); nsh_hex16(t_, X->ps); say(" ps 0x"); say(t_ + 7); say("\n"); } } }
        if (g_pt_bwx) g_pt_bwx[i] = 0;
        if (!a) { if (b->binding == G2S_BIAS_BINDING && b->type == UDR_BIND_STORAGE_BUFFER) bj = j; else if (g_c5_bbz && g_c5_bbz[i] && b->binding < G2S_BIAS_BINDING) { t[b->binding] = g_c5_bbz[i]; anyb = 1; } continue; }   /* w50 CONTAIN: a copy-relative byte bias (P1b header word) */
        u64 nd = g_nm_bl[i] & 0x7FFFFFFFu; int wr = (g_nm_bl[i] >> 31) != 0; int bov = 0; u32 ns = 0;
        g_ow_X = X; g_ow_nd = nd; if (!wr && ow_on() && w10_gpuw(a)) ow_path(6, nd);   /* n480 */
        if (g_w50_rok && !wr && nd <= 65536 && g_c5_bsrc && g_c5_bsrc[i]) {   /* w50 ROKEEP (dev, OFF): the record-time copy holds the bytes the game wrote around the draw call */
            W50_PP(16); u64 o_; c5_lock(); int gw = w47_wr_find(a, nd, &o_); c5_unlock(); W50_PP(17);
            if (!gw) { g_w50_rokn[0]++; if (g_c5_bbz && g_c5_bbz[i] && b->binding < G2S_BIAS_BINDING) { t[b->binding] = g_c5_bbz[i]; anyb = 1; } continue; }
            g_w50_rokn[1]++; }
        int r3w_ = 0; if (g_r3_vf) { g_r3_curk = g_w50_curk; if (wr) { c5_lock(); r3w_ = w47_wk_gpuw_l(a, nd) ? 1 : 2; c5_unlock(); } }   /* n492: GPU-owned before this write binding? */
        nm_cnt(NM_SUBB, 1);
#ifndef NMH_SRC   /* w46_m9_5b HOOK: not in the w45 host harness */
        if (g_ngf_stale) w46_stl_bind(0, X->kind, X->ps, X->ep, a, nd, wr);   /* w46_m9_5b HOOK (one line, --ngf-stale, dev, OFF; measurement only): the --ngf-mem-spantab binding path */
#endif
        if (b->type == UDR_BIND_STORAGE_BUFFER && b->binding < G2S_BIAS_BINDING) {
            PtH *hh = 0; if (g_pt_wx && nd > C5_BUF_CAP) { c5_lock(); hh = pt_h_get(g_pt_hist, a, nd, 0); c5_unlock(); }
            u64 nmap = g_pt_wx ? pt_nmap(nd, C5_BUF_CAP, hh) : nd;   /* without wext: the binding as recorded (c5_bind caps it) */
            W50_PP(16); u32 cnt = pt_span_count(a, nd); W50_PP(18);
            if (nw + 2 + cnt > PT_TAB_MAXW) { nm_cnt(NM_PTTBFW, 1); nm_cnt(NM_PTTBF, 1); g_pt_szf[pt_szb(((u64)(nw + cnt) * 4 + 255) & ~255ull)]++; drop = 1; break; }   /* w60_253 R27: site 2 */
            if (g_w50_dgmrg && !wr && g_w50_dgxa && g_c5_bsrc[i] == a && g_c5_bsrn[i] && g_c5_bsrn[i] != 0xFFFFFFFFu && !(g_c5_bbz && g_c5_bbz[i]) && !(a & 3)) {   /* n259 MERGE */
                u64 rb_ = g_c5_bsrn[i], k_ = a | ((rb_ & 0xFFFFFFull) << 40), hh_ = ((a >> 4) ^ rb_ * 0x9E37u) & 65535;
                int unch_ = 0; if (g_w50_mfast && !g_w50_ngfw && g_c5_bsn && g_c5_bsn[i]) { u64 hn_ = rb_ < (1u << 20) ? rb_ : (1u << 20); if (nsh_rd_ok(a, hn_) && ((u32)c5_hash((const u8 *)a, hn_) | 1u) == g_c5_bsn[i]) { unch_ = 1; __atomic_add_fetch(&g_w50_dgmn[5], 1, __ATOMIC_RELAXED); } }   /* n261 MFAST: same bytes as at the draw call -> the normal span path is this version */
                int last_ = 0; if (g_w50_lsub && __atomic_load_n(&g_w50_dgxa[hh_], __ATOMIC_RELAXED) == k_) { __atomic_add_fetch(&g_w50_lun[0], 1, __ATOMIC_RELAXED); if (w50_lu_last(a, rb_)) { last_ = 1; __atomic_add_fetch(&g_w50_lun[1], 1, __ATOMIC_RELAXED); } }   /* n267 LASTSUB: the last reference takes the bytes at the submission (normal path) */
                if (!unch_ && __atomic_load_n(&g_w50_dgxa[hh_], __ATOMIC_RELAXED) == k_) {   /* a learned (versioned) range with its draw-call snapshot in the ring */
                    u64 b4_ = (rb_ + 3) & ~3ull, rco_ = b->offset; u32 ns_ = 0; int ov_ = 0;
                    int sv_ = nm_bind_pt(a, b4_, 0, g_pt_so, &ns_, &ov_);   /* spans of the GPU-written parts (0: overlaps no GPU-written memory) */
                    if (!sv_ && ov_) { __atomic_add_fetch(&g_w50_dgmn[2], 1, __ATOMIC_RELAXED); if (g_ngf_p1cr) { nm_cnt(NM_OVB, 1); drop = 1; break; } continue; }
                    u64 njl_[32], njh_[32]; u32 nnj_ = 0; int nja_ = 0; u64 e_ = a + b4_;   /* n263 NGFW: NGF's own stores into the range since the draw call (sorted, merged, 4-aligned) */
                    if (!last_ && g_w50_ngfw && g_c5_bsn && g_c5_bsn[i]) { u32 r0_ = g_c5_bsn[i], r1_ = __atomic_load_n(&g_w50_njh, __ATOMIC_ACQUIRE);
                        if (r1_ - r0_ > W50_NJ_N - 4096u) { nja_ = 1; __atomic_add_fetch(&g_w50_njn[3], 1, __ATOMIC_RELAXED); }
                        else for (u32 q_ = r0_; q_ != r1_ && !nja_; q_++) { u64 hh_ = __atomic_load_n(&g_w50_njh_[q_ & (W50_NJ_N - 1)], __ATOMIC_ACQUIRE), ll_ = g_w50_njl[q_ & (W50_NJ_N - 1)];
                            if (!hh_ || ll_ >= e_ || hh_ <= a) continue;
                            ll_ = ll_ > a ? ll_ & ~3ull : a; hh_ = hh_ < e_ ? (hh_ + 3) & ~3ull : e_; if (hh_ > e_) hh_ = e_;
                            u32 p_ = 0; while (p_ < nnj_ && njl_[p_] < ll_) p_++;   /* insert sorted, then merge neighbours */
                            if (nnj_ == 32) { nja_ = 1; __atomic_add_fetch(&g_w50_njn[5], 1, __ATOMIC_RELAXED); break; }
                            for (u32 m_ = nnj_; m_ > p_; m_--) { njl_[m_] = njl_[m_ - 1]; njh_[m_] = njh_[m_ - 1]; } njl_[p_] = ll_; njh_[p_] = hh_; nnj_++;
                            u32 w_ = 0; for (u32 m_ = 0; m_ < nnj_; m_++) { if (w_ && njl_[m_] <= njh_[w_ - 1]) { if (njh_[m_] > njh_[w_ - 1]) njh_[w_ - 1] = njh_[m_]; } else { njl_[w_] = njl_[m_]; njh_[w_] = njh_[m_]; w_++; } } nnj_ = w_; } }
                    if (last_) nja_ = 1;   /* n267 LASTSUB: every CPU-owned byte from RAM at the submission, GPU-owned bytes from the spans */
                    if (nja_) { nnj_ = 1; njl_[0] = a; njh_[0] = e_; }   /* unknown which: the whole range from RAM at submission (GPU parts still from the spans) */
                    if (nnj_) __atomic_add_fetch(&g_w50_njn[1], 1, __ATOMIC_RELAXED);
                    int nsn_ = b->offset == N275_SENT;   /* n275 NOSNAP: no draw-call snapshot exists */
                    if (!sv_ && !nnj_ && !nsn_) { __atomic_add_fetch(&g_w50_dgmn[1], 1, __ATOMIC_RELAXED); continue; }   /* no GPU-written part, no NGF store since the draw call: the snapshot is the whole version */
                    if (g_n274_msk && sv_ && !nnj_) { u64 cv_ = a; c5_lock(); for (u32 v_ = nm_iv_first(a); v_ < g_nm_niv && g_nm_ivl[v_] <= cv_ && cv_ < e_; v_++) if (g_nm_ivh[v_] > cv_) cv_ = g_nm_ivh[v_]; c5_unlock();
                        if (cv_ >= e_) { if (nsn_) __atomic_add_fetch(&g_n275_nsn[2], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_n274_mskn[0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_n274_mskn[1], b4_, __ATOMIC_RELAXED); goto n274_skip; }   /* n274 MSKIP: wholly GPU-owned, no NGF store since the draw call: the merge would copy only span bytes = the span binding below (same bytes, no pass split / barriers) */
                        __atomic_add_fetch(&g_n274_mskn[2], 1, __ATOMIC_RELAXED); }
                    if (nsn_) { nnj_ = 1; njl_[0] = a; njh_[0] = e_; __atomic_add_fetch(&g_n275_nsn[sv_ ? 3 : 4], 1, __ATOMIC_RELAXED); }   /* n275: CPU-owned bytes from RAM now (GPU parts from the spans) */
                    u64 dso_ = c5_circ_take(b4_); int okm_ = dso_ != ~0ull; __atomic_add_fetch(&g_n272_mb[0], b4_, __ATOMIC_RELAXED);   /* n272 MERGESTAT */ u64 upl_[64], uph_[64]; u32 nup_ = 0;
                    if (okm_) { c5_lock(); u64 s0_ = a >> NM_SH, cur_ = a;   /* n260: DISJOINT pieces (one copy batch has no barrier inside: overlapping copies = WAW hazard, w45 CPHAZ) */
                        for (u32 v_ = sv_ ? nm_iv_first(a) : g_nm_niv; okm_ && cur_ < e_; v_++) {
                            u64 glo_ = e_, ghi_ = e_; if (v_ < g_nm_niv && g_nm_ivl[v_] < e_) { glo_ = g_nm_ivl[v_] > cur_ ? g_nm_ivl[v_] : cur_; ghi_ = g_nm_ivh[v_] < e_ ? g_nm_ivh[v_] : e_; glo_ &= ~3ull; if (glo_ < cur_) glo_ = cur_; ghi_ = (ghi_ + 3) & ~3ull; if (ghi_ > e_) ghi_ = e_; }
                            for (u64 x_ = cur_; okm_ && x_ < glo_; ) {   /* 1) CPU-owned part [cur_, glo_): the draw-call bytes, except NGF's own stores since the draw call (RAM at submission) */
                                u32 m_ = 0; while (m_ < nnj_ && njh_[m_] <= x_) m_++;
                                if (m_ == nnj_ || njl_[m_] >= glo_) { okm_ = nm_xcp_l(&X->ncpb, X->cpb0, X->cpbn, rco_ + (x_ - a), dso_ + (x_ - a), glo_ - x_); x_ = glo_; }
                                else if (njl_[m_] > x_) { okm_ = nm_xcp_l(&X->ncpb, X->cpb0, X->cpbn, rco_ + (x_ - a), dso_ + (x_ - a), njl_[m_] - x_); x_ = njl_[m_]; }
                                else { u64 y_ = njh_[m_] < glo_ ? njh_[m_] : glo_; if (nup_ < 64) { upl_[nup_] = x_; uph_[nup_] = y_; nup_++; } else okm_ = 0; x_ = y_; } }
                            for (u64 lo_ = glo_; okm_ && lo_ < ghi_; ) { u64 se_ = ((lo_ >> NM_SH) + 1) << NM_SH, ph_ = ghi_ < se_ ? ghi_ : se_;   /* 2) GPU-owned piece: from its span, in GPU order */
                                okm_ = nm_xcp_l(&X->ncpb, X->cpb0, X->cpbn, g_pt_so[(lo_ >> NM_SH) - s0_] + (lo_ & (NM_SPAN - 1)), dso_ + (lo_ - a), ph_ - lo_);
                                __atomic_add_fetch(&g_w50_dgmn[3], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_n272_mb[1], ph_ - lo_, __ATOMIC_RELAXED); lo_ = ph_; }
                            cur_ = ghi_ > cur_ ? ghi_ : e_; if (glo_ >= e_) break; }
                        c5_unlock(); }
                    if (okm_) for (u32 u_ = 0; u_ < nup_; u_++) { u64 n_ = uph_[u_] - upl_[u_]; nr_room_wait(n_ + 64);   /* NGF-stored parts: RAM now (they are GPU results that arrived after the draw call) */
                        UdrBufferWrite bw_; h_memset(&bw_, 0, sizeof bw_); bw_.buffer = g_c5_ring; bw_.offset = dso_ + (upl_[u_] - a); bw_.bytes = n_;
                        nr_emit(UDR_OP_BUFFER_WRITE, &bw_, sizeof bw_, (const void *)upl_[u_], n_); __atomic_add_fetch(&g_w50_njn[2], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w50_njn[4], n_, __ATOMIC_RELAXED); }
                    if (!okm_) { __atomic_add_fetch(&g_w50_dgmn[4], 1, __ATOMIC_RELAXED); nm_cnt(NM_RSTF, 1); drop = 1; break; }
                    b->id = g_c5_ring; b->offset = dso_; b->range = b4_; g_c5_bsrc[i] = 0; g_c5_bsrn[i] = 0;   /* contiguous binding, header word 0 (no bias) */
                    __atomic_add_fetch(&g_w50_dgmn[0], 1, __ATOMIC_RELAXED); continue; } }
            n274_skip:;
            int ow_st_ = 0; int rmb = !wr && (g_w50_rm || OW_CAP()) && g_c5_bsrn && g_c5_bsrn[i] == 0xFFFFFFFFu && !g_c5_bsrc[i];   /* w50 RMIR: not copied at the draw call */
            if (rmb && OW_CAP()) {   /* n482 OWNER CAPTURE (R1): by owner, inside the submit call */
                c5_lock(); int gw_ = w47_wk_gpuw_l(a, nd); c5_unlock(); int st_ = 0;
                if (!gw_ && (OW_R2() || OW_R3())) { ow_ring_upd(); st_ = !ow_ring(a); if (st_) g_ow_cc[8]++; }   /* n485 R2: static CPU memory -> the span page cache (below, rmq) */
                if (!gw_ && OW_ORA()) ow_ora(X, i, a, nd);   /* n488 */
                if (!gw_ && nd > C5_BUF_CAP) { g_ow_cc[10]++; nd = C5_BUF_CAP; }   /* n489: a CPU-owned read stays at the copy cap (the plain path's RAM copy is capped too) */
                if (!gw_ && !st_) { u64 n4_ = (nd + 3) & ~3ull, so_ = ow_cap_get(a, (u32)nd);
                    if (so_ != ~0ull) g_ow_cc[3]++;
                    else { so_ = nsh_rd_ok(a, nd) ? c5_circ_take(n4_) : ~0ull;
                        if (so_ != ~0ull) { nr_room_wait(nd + 64); UdrBufferWrite bw_; h_memset(&bw_, 0, sizeof bw_); bw_.buffer = g_c5_ring; bw_.offset = so_; bw_.bytes = nd;
                            nr_emit(UDR_OP_BUFFER_WRITE, &bw_, sizeof bw_, (const void *)a, nd); ow_cap_put(a, (u32)nd, so_); g_ow_cc[1]++; g_ow_cc[2] += nd; ow_ring_upd(); g_ow_cc[ow_ring(a) ? 6 : 7] += nd; } }
                    if (so_ != ~0ull) { b->id = g_c5_ring; b->offset = so_; b->range = n4_; g_c5_bsrc[i] = 0; g_c5_bsrn[i] = 0; continue; }
                    g_ow_cc[5]++; nm_cnt(NM_OVB, 1); drop = 1; break; }
                if (gw_) g_ow_cc[4]++;
                ow_st_ = st_; }
            if (rmb && !OW_CAP() && OW_DS() && nd > C5_BUF_CAP) { c5_lock(); int gw_ = w47_wk_gpuw_l(a, nd); c5_unlock(); if (!gw_) { nd = nmap = C5_BUF_CAP; lim_note(LIM_BUFMARK, a, g_nm_bl[i] & 0x7FFFFFFFu, C5_BUF_CAP); } }   /* n492 0x8e6: not GPU-owned at the submit: the old size, noted */
            g_w50_rmq = rmb && (!OW_CAP() || (ow_st_ && OW_R2())); g_ow_r3q = rmb && ow_st_ && OW_R3(); int sv = nm_bind_pt(a, nmap, wr, g_pt_so, &ns, &bov); g_w50_rmq = 0; g_ow_r3q = 0; W50_PP(19); if (g_w50_sp && sv) g_w50_spt[26]++;
            if (g_r3_vf && sv) { if (wr) r3w_write(X->kind == 4, a, nmap < nd ? nmap : nd, r3w_ == 1, g_pt_so); else if (rmb && !ow_st_) r3w_read(a, nmap < nd ? nmap : nd, g_pt_so); }   /* n492 */
            if (rmb) __atomic_add_fetch(&g_w50_rmn[sv ? 2 : 3], 1, __ATOMIC_RELAXED);
            if (rmb && !sv) {   /* n309 NEVER-DROP (dev candidate, 22 Dec): an RMIR-marked read binding that cannot be served from the mirror is read from game memory NOW (the RMIR meaning: memory as of the submission) into a fresh slice of the circular ring - the n275 NOSNAP mechanism - instead of dropping the whole record; only when even that is impossible the record is dropped (counted as before) */
                u64 n4_ = (nd + 3) & ~3ull; u64 so_ = nsh_rd_ok(a, nd) ? c5_circ_take(n4_) : ~0ull;
                if (so_ != ~0ull) { nr_room_wait(nd + 64); UdrBufferWrite bw_; h_memset(&bw_, 0, sizeof bw_); bw_.buffer = g_c5_ring; bw_.offset = so_; bw_.bytes = nd;
                    nr_emit(UDR_OP_BUFFER_WRITE, &bw_, sizeof bw_, (const void *)a, nd);
                    { static volatile u32 s_fb; u32 q_ = __atomic_add_fetch(&s_fb, 1, __ATOMIC_RELAXED); if (q_ <= 40 || !(q_ % 200)) { say("  n309 RMIR FALLBACK (RAM now, record kept): n "); say_dec(q_); say(" kind "); say_dec((i64)X->kind); say(" ps/cs "); say_hex(X->ps); say(" base "); say_hex(a); say(" bytes "); say_dec((i64)nd); say(" GPU-written overlap "); say_dec(nm_ovl(a, nd)); say(" flip "); say_dec((i64)X->ep); say("\n"); } }
                    b->id = g_c5_ring; b->offset = so_; b->range = n4_; g_c5_bsrc[i] = 0; g_c5_bsrn[i] = 0; continue; }
                nm_cnt(NM_OVB, 1); drop = 1; break; }
            if (!sv && g_pt_wx && nmap > C5_BUF_CAP) { nm_cnt(NM_WXSHR, 1); nmap = C5_BUF_CAP; sv = nm_bind_pt(a, nmap, wr, g_pt_so, &ns, &bov); }   /* does not fit: the old 16 MB */
            if (!sv && b->offset == N275_SENT) {   /* n275 NOSNAP: no snapshot and no span: the bytes from RAM now, into a fresh slice */
                u64 n4_ = (nd + 3) & ~3ull; u64 so_ = c5_circ_take(n4_); if (so_ == ~0ull || !nsh_rd_ok(a, nd)) { nm_cnt(NM_RSTF, 1); drop = 1; break; }
                nr_room_wait(nd + 64); UdrBufferWrite bw_; h_memset(&bw_, 0, sizeof bw_); bw_.buffer = g_c5_ring; bw_.offset = so_; bw_.bytes = nd;
                nr_emit(UDR_OP_BUFFER_WRITE, &bw_, sizeof bw_, (const void *)a, nd); __atomic_add_fetch(&g_n275_nsn[4], 1, __ATOMIC_RELAXED);
                b->id = g_c5_ring; b->offset = so_; b->range = n4_; g_c5_bsrc[i] = 0; g_c5_bsrn[i] = 0; continue; }
            if (sv) {
                for (u32 k = 0; k < ns; k++) g_pt_s1[k] = (u32)(g_pt_so[k] >> NM_SH) + 1;
                if (g_w50_lc_nps) { g_w50_lcnd = (u32)(nd < 0xFFFFFFFFull ? nd : 0xFFFFFFFFull); w50_lc_note(X, i, a, ns, g_pt_so); }   /* w50 LIGHTCMP (dev) */
                u32 wx = (wr && g_pt_wx) ? nm_pt_wx_slot(a, nd, (u32)nmap) : 0;
                W50_PP(16); u32 nn = pt_tab_put(t, nw, b->binding, a, nd, g_pt_s1, ns, wx ? PT_WX_DW0 + (wx - 1) * 4 : 0); W50_PP(20);
                if (!nn) { nm_cnt(NM_PTTBFP, 1); nm_cnt(NM_PTTBF, 1); g_pt_szf[pt_szb(((u64)(nw + cnt) * 4 + 255) & ~255ull)]++; drop = 1; break; }   /* w60_253 R27: site 3 */
                nw = nn; anyb = 1;
                b->id = g_c5_ring; b->offset = 0; b->range = C5_PERMR; g_c5_bsrc[i] = 0; g_c5_bsrn[i] = 0;   /* the whole kept region; the table selects the spans (w47 hi3: id named - an in-place binding moves to the ring) */
                if (wr) { g_nm_bl[i] = (u32)nmap | 0x80000000u; if (g_pt_bwx) g_pt_bwx[i] = 0x80000000u | wx; }   /* claim + write-back use the mapped size */
                if (wr && g_ngf_c5_buffwd && X->kind == 4) w46_bfw_note(X, a, nd, g_pt_so, ns);   /* w46_m9_28 R29 (--ngf-c5-buf-fwd, dev, OFF) */
                if (g_pt_wx && nmap > C5_BUF_CAP) nm_cnt(NM_WXBIG, 1);
                if (g_w47_full && nmap > C5_BUF_CAP) { g_w47_fu[6]++; if (nmap > g_w47_fu[7]) g_w47_fu[7] = nmap; }   /* w47 F1 (count) */
                nm_cnt(NM_PTB, 1); continue; }
            if (g_w47_full && nd > C5_BUF_CAP && (wr || bov)) { g_w47_fu[4]++; if (nd > g_w47_fu[5]) g_w47_fu[5] = nd; }
            if (g_w47_rl && (wr || bov)) { u32 q = 0; while (q < g_w47_ndr && !(g_w47_dr[q].vs == X->vs && g_w47_dr[q].ps == X->ps && g_w47_dr[q].kind == X->kind)) q++;   /* w47 F1c (count): which records are dropped */
                if (q == g_w47_ndr && q < 48) { g_w47_dr[q].vs = X->vs; g_w47_dr[q].ps = X->ps; g_w47_dr[q].kind = X->kind; g_w47_dr[q].col = X->ncol ? X->col[0] : 0; g_w47_ndr++; }
                if (q < g_w47_ndr) { g_w47_dr[q].n++; if (nd > g_w47_dr[q].big) g_w47_dr[q].big = nd; } else g_w47_drov++; }   /* w47 F1 (count): a binding above 16 MB the kept region could not take - reported with its size, never bound at 16 MB */
            if (g_ngf_p1cr && (wr || bov)) { nm_cnt(NM_OVB, 1); drop = 1; break; }
            if (g_w47_full && nd > C5_BUF_CAP) { g_w47_fr[1]++; if (g_c5_bsrn[i] && g_c5_bsrn[i] < nd) g_w47_fr[2]++; }   /* w47 F1 (count) */
            if (g_c5_bbz && g_c5_bbz[i]) { t[b->binding] = g_c5_bbz[i]; anyb = 1; }   /* w50 CONTAIN: the record-time copy is a containing copy - its byte bias */
            continue; }   /* a read not overlapping GPU-written memory: the record-time RAM copy (header 0 = byte bias 0) */
        if (b->type == UDR_BIND_STORAGE_BUFFER) {   /* binding number >= 47: no header word - the contiguous path */
            u64 bo = 0, br = 0; u32 bz = 0; nm_cnt(NM_PTLEG, 1);
            if (nm_bind_i(&X->ncpb, X->cpb0, X->cpbn, a, nd, wr, &bo, &br, &bz, &bov)) { b->id = g_c5_ring; b->offset = bo; b->range = br; g_c5_bsrc[i] = 0; g_c5_bsrn[i] = 0;
                if (bz) { drop = 1; break; } if (wr && g_pt_bwx) g_pt_bwx[i] = 0x80000000u; continue; }   /* (no header word for a bias) */
            if (g_ngf_p1cr && (wr || bov)) { nm_cnt(NM_OVB, 1); drop = 1; break; }
            continue; }
        if (b->type == UDR_BIND_UNIFORM_BUFFER) {   /* R6: GPU-written memory -> the record's own contiguous slice, one copy per span piece */
            if (nm_bind_pt(a, nd, 0, g_pt_so, &ns, &bov)) { u64 b4u = (nd + 3) & ~3ull, dso = c5_circ_take(b4u); int okc = 0;
                if (dso != ~0ull) { c5_lock(); okc = nm_pt_xcp(X, a, b4u, g_pt_so, dso); c5_unlock(); }
                if (!okc) { nm_cnt(NM_RSTF, 1); drop = 1; break; } b->id = g_c5_ring; b->offset = dso; g_c5_bsrc[i] = 0; g_c5_bsrn[i] = 0; nm_cnt(NM_RSTU, 1); continue; }
            if (g_ngf_p1cr && bov) { nm_cnt(NM_OVB, 1); drop = 1; break; }
            continue; }
    }
    W50_PP(16);
    if (!drop && X->ibase && X->ibytes && X->kind <= 2) {   /* R6: index data inside GPU-written memory */
        u32 ns = 0; int iov = 0;
        if (!(X->ibase & 3)) { if (nm_bind_pt(X->ibase, X->ibytes, 0, g_pt_so, &ns, &iov)) { u64 b4i = ((u64)X->ibytes + 3) & ~3ull, dsi = c5_circ_take(b4i); int okc = 0;
                    if (dsi != ~0ull) { c5_lock(); okc = nm_pt_xcp(X, X->ibase, b4i, g_pt_so, dsi); c5_unlock(); }
                    if (okc) { X->ioff = dsi; X->w47ib = 0; nm_cnt(NM_RSTU, 1); } else { nm_cnt(NM_RSTF, 1); drop = 1; } }   /* (w47 IMMUT: w47ib = 0 - the copy is in the ring) */
                else if (iov) { nm_cnt(NM_OVB, 1); drop = 1; } }
        else if (nsh_rd_ok(X->ibase, X->ibytes) && nm_ovl(X->ibase, X->ibytes)) nm_cnt(NM_RSTALE, 1); }
    W50_PP(21);
    if (!drop && anyb) { u64 off = bj == ~0u ? ~0ull : nm_pt_tab_get(t, nw);
        if (off == ~0ull) drop = 1; else { g_c5_b[X->b0 + bj].offset = off; g_c5_b[X->b0 + bj].range = (u64)nw * 4; } }
    if (drop && g_nm_canretry) g_nm_retry = 1;   /* n614: the caller executes what is resolved and tries again */
    else if (drop) { X->nmd = 1; nm_cnt(NM_DROP, 1); }
    W50_PP(22);
}

/* ---------------------------------------------------------------- (d) extent read-back at write-back emit / drain */
static void pt_wq_push(u64 a, u64 nd, u32 nmap, u32 slot, u32 clo, u32 chi) {   /* under c5_lock */
    if (g_pt_wqh - g_pt_wqt >= PT_WQ_N) { nm_cnt(NM_WXRBF, 1); return; }
    PtWq *q = &g_pt_wq[g_pt_wqh % PT_WQ_N]; q->a = a; q->nd = nd; q->nmap = nmap; q->slot = slot; q->clo = clo; q->chi = chi; g_pt_wqh++;
    if (g_pt_wqh - g_pt_wqt > g_pt_hw_wq) g_pt_hw_wq = g_pt_wqh - g_pt_wqt;   /* w60_254 R29 */
}
/* nm_wb_emit, first: the frame's written ranges (measured or not) + one copy of the slot slab to the host ring as a FIFO entry
   (drained before the frame's data entries). Returns the entry index, or -1 (no measurement this frame: copies use full ranges). */
static int pt_wx_emit(u32 nrec) {
    static u32 mark[PT_WX_N], ser; ser++; int any = 0;
    c5_lock(); u32 q0 = g_pt_wqh;
    for (u32 k = 0; k < nrec; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1]; if (X->nmd || (u64)X->ep < g_c5_fep) continue;
        for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j, v = g_pt_bwx[i]; if (!(v >> 31) || !g_nm_ba[i] || !(g_nm_bl[i] >> 31)) continue;
            u64 a = g_nm_ba[i]; u32 n = g_nm_bl[i] & 0x7FFFFFFFu, sl = (v & 0x7FFFFFFFu) ? (v & 0x7FFFFFFFu) - 1 : ~0u;
            if (sl == ~0u) { pt_wq_push(a, n, n, ~0u, 0, n); continue; }
            if (mark[sl] == ser) continue; mark[sl] = ser;
            PtWx *w = &g_pt_wxp->s[sl]; PtH *h = pt_h_get(g_pt_hist, w->a, w->nd, 0); u32 clo = 0, chi = w->nmap;
            if (h && h->seen >= 2 && h->hi > h->lo) { clo = h->lo; chi = h->hi < w->nmap ? h->hi : w->nmap; if (chi <= clo) clo = chi = 0; }
            g_pt_wxclo[sl] = clo; g_pt_wxchi[sl] = chi;
            pt_wq_push(w->a, w->nd, w->nmap, sl, clo, chi); any = 1; } }
    int r = -1;
    if (any) { u64 len = (u64)PT_WX_N * 16, ho = g_nm_wbrh % NM_HRING, skip = ho + len > NM_HRING ? NM_HRING - ho : 0;
        if (g_nm_wbrh + skip + len - g_nm_wbrt > NM_HRING || g_nm_wbh - g_nm_wbt >= NM_WB_N || g_pt_wqh - q0 > 0x7FFFFFFFu) nm_cnt(NM_WXRBF, 1);
        else { if (skip) { g_nm_wbrh += skip; ho = 0; }
            g_w47_aro = 0;   /* w47 gd3: this entry reserves ring space - an open arena closes first (ring order kept) */
            NmWb *w = &g_nm_wb[g_nm_wbh % NM_WB_N]; w->a = q0; w->n = g_pt_wqh - q0; w->hoff = ho; w->tag = g_nm_xser + 1; w->p0 = g_nm_wbph; w->np = 0; w->pad = PT_WXMAGIC;
            g_nm_wbrh += len; w->rend = g_nm_wbrh; r = (int)(g_nm_wbh % NM_WB_N); g_nm_wbh++;
            for (u32 q = q0; q != g_pt_wqh; q++) { const PtWq *e = &g_pt_wq[q % PT_WQ_N]; if (e->slot != ~0u) g_pt_wxp->s[e->slot].rbp++; }
            UdrCopyToHost ch; h_memset(&ch, 0, sizeof ch); ch.buffer = g_c5_ring; ch.offset = PT_WX_BYTE0; ch.bytes = len; ch.host_off = ho;
            c5_emit_rec(UDR_OP_COPY_TO_HOST, &ch, sizeof ch); nm_cnt(NM_WXRB, 1); } }
    if (r < 0) { for (u32 q = q0; q != g_pt_wqh; q++) { const PtWq *e = &g_pt_wq[q % PT_WQ_N]; if (e->slot != ~0u) { g_pt_wxclo[e->slot] = 0; g_pt_wxchi[e->slot] = 0xFFFFFFFFu; } } g_pt_wqh = q0; }
    c5_unlock(); return r;
}
static void pt_wb_win(u32 i, u64 *lo, u64 *hi) {   /* the copy window of written binding i at this emit (narrowed by the history) */
    u32 v = g_pt_bwx[i]; if (!(v >> 31) || !(v & 0x7FFFFFFFu)) return;
    u32 sl = (v & 0x7FFFFFFFu) - 1; u64 a = *lo, n = *hi - *lo, c0 = g_pt_wxclo[sl], c1 = g_pt_wxchi[sl];
    if (c1 == 0xFFFFFFFFu || c1 > n) c1 = n; if (c0 > c1) c0 = c1;
    *lo = a + c0; *hi = a + c1; if (n > c1 - c0) nm_cnt(NM_WXNARB, n - (c1 - c0));
}
static void pt_wx_addn(int r, const u64 *l, const u64 *h, u32 n0, u32 n1, const u64 *tl, const u64 *th, u32 nt) {   /* deferred / retry pieces of this emit: never filtered */
    c5_lock(); NmWb *w = &g_nm_wb[r];
    for (u32 i = n0; i < n1; i++) if (h[i] > l[i]) pt_wq_push(l[i], 0, (u32)(h[i] - l[i]), ~0u, 0, (u32)(h[i] - l[i]));
    for (u32 i = 0; i < nt; i++) pt_wq_push(tl[i], 0, (u32)(th[i] - tl[i]), ~0u, 0, (u32)(th[i] - tl[i]));
    w->n = g_pt_wqh - (u32)w->a; c5_unlock();
}
static void pt_defer(u64 lo, u64 hi) {   /* under c5_lock: a measured write outside the copied window -> the deferred write-back list */
    if (g_nm_nwbd && g_nm_wbdh_[g_nm_nwbd - 1] >= lo && g_nm_wbdl_[g_nm_nwbd - 1] <= hi) { if (hi > g_nm_wbdh_[g_nm_nwbd - 1]) g_nm_wbdh_[g_nm_nwbd - 1] = hi; if (lo < g_nm_wbdl_[g_nm_nwbd - 1]) g_nm_wbdl_[g_nm_nwbd - 1] = lo; }
    else if (g_nm_nwbd < NM_WBD_N) { g_nm_wbdl_[g_nm_nwbd] = lo; g_nm_wbdh_[g_nm_nwbd] = hi; g_nm_nwbd++; }
    else { nm_cnt(NM_WBDEFOVF, 1); return; }
    for (u64 si = lo >> NM_SH; si <= (hi - 1) >> NM_SH; si++) { int k = nm_slot(si, 0); if (k >= 0) g_nm_sfl[k] |= NM_SF_DEF; }
    nm_cnt(NM_WXMISS, hi - lo);
}
/* nm_wb_drain: the frame's extent entry (its frame completed on the GPU). Updates the history, defers mispredicted bytes, sets the
   RAM write filter for the frame's data entries and cuts claimed-but-unwritten bytes from the GPU-written intervals. */
static void pt_wx_drain(const NmWb *w, const u8 *hr) {
    if (w->n == R3_GVM) { r3_ck_got(w, hr); return; }   /* n492 */
    const u32 *sl = hr ? (const u32 *)(hr + w->hoff) : 0; u32 nk = 0, na = 0; int ok = sl != 0;
    c5_lock();
    for (u32 q = (u32)w->a; q != (u32)w->a + (u32)w->n; q++) { const PtWq *e = &g_pt_wq[q % PT_WQ_N];
        if (nk < PT_FL_N) { g_pt_fkl[nk] = e->a; g_pt_fkh[nk] = e->a + e->nmap; nk++; } else ok = 0;
        if (e->slot != ~0u && g_pt_wxp->s[e->slot].rbp) g_pt_wxp->s[e->slot].rbp--;
        if (e->slot == ~0u || !sl) { if (na < PT_FL_N) { g_pt_fal[na] = e->a; g_pt_fah[na] = e->a + e->nmap; na++; } else ok = 0; continue; }
        u32 mn = sl[e->slot * 4], mx = sl[e->slot * 4 + 1], ov = sl[e->slot * 4 + 2], lo = 0, hi = 0;
        int any = pt_ext_decode(mn, mx, &lo, &hi); if (hi > e->nmap) hi = e->nmap; if (lo > hi) lo = hi;
        PtH *h = pt_h_get(g_pt_hist, e->a, e->nd, 1); int learned = h && h->seen > 0;
        if (h) { u32 hl = mn != 0xFFFFFFFFu ? (mn & ~3u) : (mx >= 4 ? mx - 4 : 0), hh = (mx + 3) & ~3u; pt_h_merge(g_pt_hist, h, mx != 0, hl, hh); }
        if (ov) { nm_cnt(NM_WXOVF, ov); if (learned) nm_cnt(NM_WXOVFL, ov); }
        nm_cnt(NM_WXKEY, 1); nm_cnt(NM_WXDECL, e->nmap); nm_cnt(NM_WXMEAS, hi - lo);
        if (!any) continue;
        if (na < PT_FL_N) { g_pt_fal[na] = e->a + lo; g_pt_fah[na] = e->a + hi; na++; } else ok = 0;
        if (lo < e->clo) pt_defer(e->a + lo, e->a + (hi < e->clo ? hi : e->clo));
        if (hi > e->chi) pt_defer(e->a + (lo > e->chi ? lo : e->chi), e->a + hi); }
    g_pt_wqt = (u32)w->a + (u32)w->n;
    g_pt_fon = 0;
    if (ok && nk) { g_pt_fnk = pt_iv_merge(g_pt_fkl, g_pt_fkh, nk); g_pt_fna = pt_iv_merge(g_pt_fal, g_pt_fah, na); g_pt_ftag = w->tag; g_pt_fon = 1;
        /* interval narrowing: claimed bytes the GPU did not write in this frame, in spans no later frame claimed, nothing failed /
           deferred / pinned (every earlier write-back of them has drained: FIFO) - RAM holds their latest value */
        static u64 cl[PT_FL_N], ch[PT_FL_N]; u64 cut = 0;
        for (u32 i = 0; i < g_pt_fnk; i++) { u32 nc = pt_minus(g_pt_fkl[i], g_pt_fkh[i], g_pt_fal, g_pt_fah, g_pt_fna, cl, ch, PT_FL_N); if (nc == ~0u) continue;
            for (u32 c = 0; c < nc; c++) for (u64 x = cl[c]; x < ch[c]; ) { u64 se = ((x >> NM_SH) + 1) << NM_SH, e2 = ch[c] < se ? ch[c] : se; int k = nm_slot(x >> NM_SH, 0);
                if (k >= 0 && g_nm_sw[k] == w->tag && !g_nm_swf[k] && !(g_nm_sfl[k] & (NM_SF_PIN | NM_SF_DEF))) { u32 f = nm_iv_first(x); if (f < g_nm_niv && g_nm_ivl[f] < e2) { nm_iv_cut(x, e2); cut += e2 - x; } }
                x = e2; } }
        if (cut) { h_memset(g_nm_dd, 0, sizeof g_nm_dd); nm_cnt(NM_WXCUT, cut); } }
    c5_unlock();
}
/* the RAM write filter of one data piece [lo, hi) of entry w: 1 = the filter applies (parts = what may be written, maybe none) */
static int pt_flt_piece(const NmWb *w, u64 lo, u64 hi, u64 *pl, u64 *ph, u32 *np) {
    *np = 0; if (!g_pt_fon || w->tag != g_pt_ftag || w->pad) return 0;
    u32 n = pt_keep(lo, hi, g_pt_fkl, g_pt_fkh, g_pt_fnk, g_pt_fal, g_pt_fah, g_pt_fna, pl, ph, 8);
    if (n == ~0u || (n == 1 && pl[0] == lo && ph[0] == hi)) return 0;
    *np = n; return 1;
}
static int pt_parts_differ(const u8 *src, const u8 *dst, u64 lo, const u64 *pl, const u64 *ph, u32 np) {
    for (u32 i = 0; i < np; i++) for (u64 x = pl[i]; x < ph[i]; x++) if (src[x - lo] != dst[x - lo]) return 1;
    return 0;
}

/* ---------------------------------------------------------------- wbself: CPU-skip with no CPU write seen by write tracking */
/* w60_250: the w60_248 form kept the page sets of the last 4 checks only: a piece drained more than 4 checks after its emit
   (deferred pieces, slow frames) forgot a CPU write harvested in between -> a false wbself. Now per page the generation of the
   last write-tracking check that harvested it (open addressing, 3 MB once; cleared at the window start and when half full). An
   entry records the generation at its emit (NmWb.wg): a CPU write after the emit was harvested by a LATER check, or is still
   unharvested (OS write watch / pending set, asked below). */
enum { PT_WS_N = 1 << 18 };
static u64 *g_pt_wsk; static u32 *g_pt_wsv, g_pt_wsn, g_pt_wsovf, g_pt_wsfloor;   /* g_pt_wsg (ngf_mem.c): checks so far */
static void pt_ws_clear(u32 floor) { if (g_pt_wsk) { h_memset(g_pt_wsk, 0, (u64)PT_WS_N * 8); h_memset(g_pt_wsv, 0, (u64)PT_WS_N * 4); } g_pt_wsn = 0; g_pt_wsfloor = floor; }
static u32 pt_ws_slot(u64 p, int make) {   /* ~0u: none / chain full */
    u32 h = (u32)((p * 0x9E3779B97F4A7C15ull) >> 46) & (PT_WS_N - 1);
    for (u32 k = 0; k < 64; k++) { u32 s = (h + k) & (PT_WS_N - 1);
        if (g_pt_wsk[s] == p) return s;
        if (!g_pt_wsk[s]) { if (!make) return ~0u; g_pt_wsk[s] = p; g_pt_wsv[s] = 0; g_pt_wsn++; return s; } }
    return ~0u;
}
static u32 pt_ws_get(u64 p) { if (!g_pt_wsk) return 0; u32 s = pt_ws_slot(p & ~4095ull, 0); return s == ~0u ? 0 : g_pt_wsv[s]; }
static void pt_wtc_note(int ovf) {   /* nm_wt_check, after the candidate pages are sorted: this check's harvested pages */
    if (!g_ngf_p1cr) return;
    u32 g = ++g_pt_wsg;
    if (ovf) { g_pt_wsovf = g; nm_cnt(NM_WSOVF, 1); }   /* this check could not list its pages exactly: an entry emitted before it cannot tell (w60_254 R29: counted) */
    if (!g_pt_wsk) { g_pt_wsk = (u64 *)calloc(PT_WS_N, 8); g_pt_wsv = (u32 *)calloc(PT_WS_N, 4); if (!g_pt_wsk || !g_pt_wsv) { free(g_pt_wsk); free(g_pt_wsv); g_pt_wsk = 0; g_pt_wsv = 0; g_pt_wsovf = g; nm_cnt(NM_WSOVF, 1); return; } }
    if (g_pt_wsn + g_nm_ncand > PT_WS_N / 2) { pt_ws_clear(g); nm_cnt(NM_WSCLR, 1); }   /* entries emitted before check g - 1 can no longer tell */
    for (u32 i = 0; i < g_nm_ncand; i++) { u32 s = pt_ws_slot(g_nm_cand[i], 1); if (s == ~0u) { pt_ws_clear(g); nm_cnt(NM_WSCLR, 1); s = pt_ws_slot(g_nm_cand[i], 1); if (s == ~0u) { g_pt_wsovf = g; nm_cnt(NM_WSOVF, 1); continue; } } g_pt_wsv[s] = g; }
}
/* page p written after an entry's emit (check generation wg)? 0 = no write seen; 1 = written, not yet harvested (OS / pending);
   2 = harvested by one of the last 4 checks; 3 = harvested by an older check (the w60_248 window missed it); 4 = cannot tell */
static int pt_wt_seen(u64 p, u32 wg) {
    p &= ~4095ull;
    { u32 v = pt_ws_get(p); if (v > wg) return v + 4 > g_pt_wsg ? 2 : 3; }
    if (g_pt_wsg > wg && (g_pt_wsovf > wg || wg + 1 < g_pt_wsfloor || !g_pt_wsk)) { g_pt_wsct = 1; return 4; }   /* w60_254 R29: the page table cannot tell (overflow / cleared) */
    void *pg[1]; i64 r;
#ifdef _WIN32
    r = g_wts_on ? wts_list(1, (void *)p, 4096, pg, 1) : plat_dirty_list((void *)p, 4096, pg, 1);   /* not yet harvested by client 1 (non-resetting) */
#else
    r = plat_dirty_list((void *)p, 4096, pg, 1);
#endif
    return r < 0 ? 4 : r ? 1 : 0;   /* (-1: not watchable = cannot tell) */
}

/* ---------------------------------------------------------------- NGF GPU time per executed frame (timestamps, by marker) */
enum { PT_GT_ALL = 1 << 20 };
static u32 g_gt_last, g_gt_w[100], g_gt_wn, g_gt_wi; static u64 g_gt_n, g_gt_sum, g_gt_max; static u32 *g_gt_all; static int g_gt_na;
static void pt_gt_poll(void) {
    if (!g_nr_vk || g_gt_na) return;
    u32 d = udr_marker_done(g_nr_vk); if ((int)(d - g_gt_last) <= 0) return;
    if (d - g_gt_last > 256) g_gt_last = d - 256;
    for (u32 t = g_gt_last + 1; (int)(t - d) <= 0; t++) { u64 ns = 0; int r = udr_marker_gpu_ns(g_nr_vk, t, &ns);
        if (r < 0) { g_gt_na = 1; break; } if (!r) continue;
        u32 us = ns / 1000 > 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)(ns / 1000);
        g_gt_n++; g_gt_sum += us; if (us > g_gt_max) g_gt_max = us;
        g_gt_w[g_gt_wi] = us; g_gt_wi = (g_gt_wi + 1) % 100; if (g_gt_wn < 100) g_gt_wn++;
        if (!g_gt_all) g_gt_all = (u32 *)malloc((u64)PT_GT_ALL * 4); if (g_gt_all && g_gt_n <= PT_GT_ALL) g_gt_all[g_gt_n - 1] = us; }
    g_gt_last = d;
}
static void pt_say_ms(u64 us, int dec) {   /* microseconds as milliseconds with 2 or 3 decimals */
    u64 sc = dec == 2 ? 10 : 1, v = (us + sc / 2) / sc, div = dec == 2 ? 100 : 1000;
    say_dec((i64)(v / div)); say("."); u64 fr = v % div; if (dec == 3 && fr < 100) say("0"); if (fr < 10) say("0"); say_dec((i64)fr);
}
static void pt_gt_soak(void) {   /* NMSOAK field: mean of the last 100 executed frames */
    pt_gt_poll(); say(" gpums ");
    if (g_gt_na || !g_gt_wn) { say("n/a"); return; }
    u64 s = 0; for (u32 i = 0; i < g_gt_wn; i++) s += g_gt_w[i]; pt_say_ms(s / g_gt_wn, 2);
}
static void pt_gt_report(void) {
    pt_gt_poll();
    if (g_gt_na || !g_gt_n) { say("    w60_248 NGF GPU time: not available ("); say(g_gt_na ? "no timestamp support on the queue" : "no frame read back"); say(")\n"); return; }
    u64 m = g_gt_n < PT_GT_ALL ? g_gt_n : PT_GT_ALL, p50 = 0, p95 = 0;
    if (g_gt_all) { u64 *s = (u64 *)malloc(m * 8); if (s) { for (u64 i = 0; i < m; i++) s[i] = g_gt_all[i]; nm_u64sort(s, (u32)m); p50 = s[(m - 1) / 2]; p95 = s[(m * 95 + 99) / 100 - 1]; free(s); } }
    say("    w60_248 NGF GPU time: frames "); say_dec((i64)g_gt_n); say(", mean "); pt_say_ms(g_gt_sum / g_gt_n, 3); say(" ms, p50 "); pt_say_ms(p50, 3);
    say(" ms, p95 "); pt_say_ms(p95, 3); say(" ms, max "); pt_say_ms(g_gt_max, 3); say(" ms (sum of NGF's command buffers per executed frame, core timestamps)\n");
}
static u32 pt_wx_inuse(void) {   /* w60_254 R29: extent slots not reusable now (as pt_wx_take decides; sampled at NMSOAK / exit) */
    if (!g_pt_wxp) return 0; u32 d = udr_marker_done(g_nr_vk), n = 0;
    c5_lock(); for (u32 i = 0; i < PT_WX_N; i++) { const PtWx *w = &g_pt_wxp->s[i]; if (w->used && (w->rbp || w->atag + PT_WX_AGE > d)) n++; } c5_unlock();
    if (n > g_pt_hw_wxs) g_pt_hw_wxs = n; return n;
}
static void pt_report(void) {
    if (!g_ngf_p1cr) return;
    say("    w60_248 spantab: "); say(g_pt_on ? "ON" : (g_ngf_mem_spantab ? "requested, DISABLED" : "off")); say(", bindings served by span tables "); say_dec((i64)g_nm_n[NM_PTB]);
    say(", spans referenced "); say_dec((i64)g_nm_n[NM_PTSP]); say(", widest binding "); say_dec((i64)g_pt_hw_spans); say(" spans, tables made "); say_dec((i64)g_nm_n[NM_PTTAB]);
    say(", largest table "); say_dec((i64)(g_pt_hw_tabw * 4)); say(" B, table bytes uploaded "); say_dec((i64)g_pt_tabb); say(" (circular part), tables shared in the epoch "); say_dec((i64)g_nm_n[NM_PTDUP]);
    say(", ring full / table too big (record dropped) "); say_dec((i64)g_nm_n[NM_PTTBF]);
    say(", allocation failed "); say_dec((i64)g_nm_n[NM_PTFAIL]); say(", R6 per-span copies "); say_dec((i64)g_nm_n[NM_PTCP]); say(", legacy (binding >= 47) "); say_dec((i64)g_nm_n[NM_PTLEG]);
    say(", consolidation moves "); say_dec((i64)g_nm_n[NM_MOVE]); say("\n");
    say("    w60_253 R27 span-table placement: not placed by site - circular part full "); say_dec((i64)g_nm_n[NM_PTTBFR]); say(", over PT_TAB_MAXW "); say_dec((i64)g_nm_n[NM_PTTBFW]);
    say(", pt_tab_put refused "); say_dec((i64)g_nm_n[NM_PTTBFP]); say(" (sum NM_PTTBF "); say_dec((i64)g_nm_n[NM_PTTBF]); say("); tables made by size <=1/2/4/8/16/>16 KB ");
    for (u32 i = 0; i < 6; i++) { if (i) say("/"); say_dec((i64)g_pt_szm[i]); } say(", not placed "); for (u32 i = 0; i < 6; i++) { if (i) say("/"); say_dec((i64)g_pt_szf[i]); }
    say("; circular part in use at a table placement, high-water "); say_dec((i64)(g_pt_circhw >> 10)); say(" KB, ring peak "); say_dec((i64)(g_c5_ring_peak >> 10)); say(" KB\n");
    if (g_nm_n[NM_PTTBFR]) { say("    w60_253 R27 first circular-full failure: epoch "); say_dec((i64)g_pt_f1ep); say(" (live epochs from "); say_dec((i64)g_pt_f1fep); say("), executed frames "); say_dec((i64)g_pt_f1x);
        say(", completed on the GPU "); say_dec((i64)g_pt_f1d); say(", circular bytes in use "); say_dec((i64)g_pt_f1used); say(", table asked "); say_dec((i64)g_pt_f1ask); say(" B, bytes per live epoch (oldest first)");
        for (u32 i = 0; i < g_pt_f1neb; i++) { say(" "); say_dec((i64)g_pt_f1eb[i]); } say(", of them span tables "); say_dec((i64)g_pt_f1tab); say(" B, table-slab bytes pending GPU retirement "); say_dec((i64)g_pt_f1slab);
        say("; epochs with failures "); say_dec((i64)g_pt_fnep); say(", last "); say_dec((i64)(g_pt_flep ? g_pt_flep - 1 : 0)); say("\n"); }
    say("    w60_253 R27 ptfix: "); say(g_ngf_mem_ptfix && g_pt_on ? "ON" : (g_ngf_mem_ptfix ? "requested, DISABLED" : "off")); say(", tables placed in the fence-backed slab "); say_dec((i64)g_nm_n[NM_PTFXS]);
    say(" ("); say_dec((i64)g_nm_n[NM_PTFXSB]); say(" B; slab "); say_dec((i64)PT_TS_N); say(" blocks of 256 B, high-water in use "); say_dec((i64)g_pt_tshw); say("), block runs reused after their marker "); say_dec((i64)g_nm_n[NM_PTFXREC]);
    say(", bounded waits "); say_dec((i64)g_nm_n[NM_PTFXW]); say(" (timed out "); say_dec((i64)g_nm_n[NM_PTFXWTO]); say(", total "); pt_say_ms(g_pt_fxw_us, 3); say(" ms, max "); pt_say_ms(g_pt_fxw_max, 3);
    say(" ms), NOT placed (record dropped, GATE) "); say_dec((i64)g_nm_n[NM_PTFXNP]); say(", dedupe hits refused "); say_dec((i64)g_nm_n[NM_PTFXDDX]); say("\n");
    say("    w60_248 wext: "); say(g_pt_wx ? "ON" : (g_ngf_mem_wext ? "requested, DISABLED" : "off")); say(", slots assigned "); say_dec((i64)g_nm_n[NM_WXSL]); say(", no slot "); say_dec((i64)g_nm_n[NM_WXSLF]);
    say(", read-backs "); say_dec((i64)g_nm_n[NM_WXRB]); say(" (not possible "); say_dec((i64)g_nm_n[NM_WXRBF]); say("), ranges measured "); say_dec((i64)g_nm_n[NM_WXKEY]);
    say(", bytes mapped "); say_dec((i64)g_nm_n[NM_WXDECL]); say(" vs written "); say_dec((i64)g_nm_n[NM_WXMEAS]); say(", copy bytes saved "); say_dec((i64)g_nm_n[NM_WXNARB]);
    say(", mispredicted (deferred) "); say_dec((i64)g_nm_n[NM_WXMISS]); say(", RAM bytes not written (outside the measured window) "); say_dec((i64)g_nm_n[NM_WXSKB]);
    say(", GPU-written bytes cut "); say_dec((i64)g_nm_n[NM_WXCUT]); say(", bindings mapped above 16 MB "); say_dec((i64)g_nm_n[NM_WXBIG]); say(" (fell back to 16 MB "); say_dec((i64)g_nm_n[NM_WXSHR]);
    say("), writes beyond the mapped extent: learning frames "); say_dec((i64)(g_nm_n[NM_WXOVF] - g_nm_n[NM_WXOVFL])); say(", after learning (LOSS - gate) "); say_dec((i64)g_nm_n[NM_WXOVFL]); say("\n");
    pt_gt_report();
}
