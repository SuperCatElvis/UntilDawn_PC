/* ngf_cbdump.c - w46_m9_5c T16 input diagnostic (--ngf-cbdump LIST, development, default OFF; class C, measurement only: nothing
   executed or written changes). Included at the end of ngf_stale.c; w46_rtdump calls w46_cbd_frame first.
   Why (T16, coordinator 6 Dec ~18:50): NGF-only runs the same post / compute passes as the shadow run (passcmp: same shaders, order,
   dispatch counts), yet the image is uniformly blurred, unlit, exposure varies -> the INPUT DATA of those passes differs. Two tables:
   1. ngf_cbdump_F.tsv - for every record executed in NGF frame F: one 'push' row (the 32 user-SGPR dwords: VS 0-15, PS 16-31, as
      recorded = CPU-side constants and descriptor pointers) and one row per buffer binding (uniform / storage): binding number, type,
      written flag, game address, bytes, FNV-1a hash of the bytes in game memory NOW (at the execution of F, not at record time) and
      the first 128 bytes in hex. Rows: rec (= rtdump row), kind, vs, ps, pass size, rt0 (diag row) - align with ngf_rtdump_F.tsv.
   2. ngf_g2r_F.tsv - GPU -> game memory deliveries while NGF frame F executes (= what the CPU can read back for the next frames:
      labels, writeData, query / readback buffers, GPU-written buffers): source e6 = E6's GPU-write log (shadow mode only; E6 coexistence
      diagnostic, removed with E6 like every E6 reference), s4 = NGF S4 label / data stores (s4_cb_write), wb = P1 write-back pieces
      applied (drain). Per distinct (source, range): count in the frame, bytes, the first 32 bytes at the event (e6: at the scan) and a
      hash at the write-out. Comparing the shadow table with the NGF-only table at the same camera cut lists the readback ranges E6
      delivered and NGF did not (or delivered with other content).
   LIMIT (said, not hidden): the CPU's READS themselves are not observed (that needs page protection / watchpoints, not used); the
   table lists what reached game memory, by whom and when. LIST = N | A,B,... | A:B:S (as --ngf-rtdump), at most 16 frames.
   Native code; the e6 source is read-only access to E6's existing log in shadow runs.
   w46_m9_10 --ngf-cbdump-full (dev, default OFF): buffer rows carry up to 4096 bytes (column first4096) instead of 128 - full
   pointer tables (4 KB windows) for the value-level comparison with --ngf-cefill-dump. */
enum { CBD_MAX = 16, CBD_EN = 65536, CBD_HN = 8192 };
static u32 g_cbd_fl[CBD_MAX], g_cbd_done[CBD_MAX], g_cbd_g2r[CBD_MAX];
typedef struct { u64 a, n, h; u32 src, fl, cnt, nb; u8 b[32]; } CbdE;
static CbdE *g_cbd_e; static u32 g_cbd_ne, g_cbd_said; static u32 *g_cbd_h; static u64 g_cbd_hfl = ~0ull, g_cbd_gwpos, g_cbd_eovf; static volatile u32 g_cbd_lk;
static void cbd_parse(const char *q) {   /* e3_loader.c option parser */
    while (*q) { u64 v[3] = {0, 0, 0}; int k = 0;
        for (;;) { while (*q >= '0' && *q <= '9') v[k] = v[k] * 10 + (u64)(*q++ - '0'); if (*q == ':' && k < 2) { q++; k++; continue; } break; }
        if (k == 0) { if (v[0] && g_ngf_cbdump < CBD_MAX) g_cbd_fl[g_ngf_cbdump++] = (u32)v[0]; }
        else { u64 st = k == 2 && v[2] ? v[2] : 1; for (u64 f = v[0]; f && f <= v[1] && g_ngf_cbdump < CBD_MAX; f += st) g_cbd_fl[g_ngf_cbdump++] = (u32)f; }
        while (*q && *q != ',') q++; if (*q) q++; }
    if (!g_ngf_cbdump) return;
    g_cbd_e = (CbdE *)malloc((size_t)CBD_EN * sizeof(CbdE)); g_cbd_h = (u32 *)malloc((size_t)CBD_HN * 4);
    if (!g_cbd_e || !g_cbd_h) { g_ngf_cbdump = 0; say("  w46 CBDUMP (--ngf-cbdump): no memory - option OFF\n"); return; }
    h_memset(g_cbd_h, 0, (u64)CBD_HN * 4);
}
static int cbd_listed(u64 f) { for (u32 j = 0; j < g_ngf_cbdump; j++) if (g_cbd_fl[j] == (u32)f) return 1; return 0; }
static u64 cbd_fnv(const u8 *p, u64 n) { u64 h = 0xcbf29ce484222325ull; for (u64 i = 0; i < n; i++) { h ^= p[i]; h *= 0x100000001b3ull; } return h; }
static void cbd_lock(void) { while (__atomic_exchange_n(&g_cbd_lk, 1, __ATOMIC_ACQUIRE)) plat_sleep_ms(0); }
static void cbd_unlock(void) { __atomic_store_n(&g_cbd_lk, 0, __ATOMIC_RELEASE); }
/* one GPU -> game memory delivery (any thread, no other lock needed): src 1 e6, 2 s4, 3 wb; p = the bytes (0 = read game memory) */
static void w46_cbd_g2r(u32 src, u64 a, u64 n, const void *p) {
    if (!g_ngf_cbdump || !g_cbd_e || !n) return;
    u64 fl = g_c5_fl; if (!cbd_listed(fl)) return;
    u8 b[32]; u32 nb = (u32)(n < 32 ? n : 32); if (p) mem_copy(b, p, nb); else if (mem_ok(a, nb)) mem_copy(b, (const void *)a, nb); else nb = 0;
    cbd_lock();
    if (g_cbd_hfl != fl) { h_memset(g_cbd_h, 0, (u64)CBD_HN * 4); g_cbd_hfl = fl; }
    u32 hh = (u32)(((a ^ (n << 20) ^ ((u64)src << 60)) * 0x9E3779B97F4A7C15ull) >> 51) & (CBD_HN - 1), q = 0;
    for (; q < 32; q++) { u32 x = g_cbd_h[(hh + q) & (CBD_HN - 1)]; if (!x) break; CbdE *e = &g_cbd_e[x - 1];
        if (e->a == a && e->n == n && e->src == src && e->fl == (u32)fl) { e->cnt++; if (nb) { mem_copy(e->b, b, nb); e->nb = nb; } cbd_unlock(); return; } }
    if (g_cbd_ne < CBD_EN && q < 32) { CbdE *e = &g_cbd_e[g_cbd_ne++]; h_memset(e, 0, sizeof *e); e->a = a; e->n = n; e->src = src; e->fl = (u32)fl; e->cnt = 1; e->nb = nb; mem_copy(e->b, b, nb);
        g_cbd_h[(hh + q) & (CBD_HN - 1)] = g_cbd_ne; }
    else g_cbd_eovf++;
    cbd_unlock();
}
static void cbd_hexb(Sb *b, const u8 *p, u32 n) { static const char hx[] = "0123456789abcdef"; char t[3] = {0, 0, 0}; for (u32 i = 0; i < n; i++) { t[0] = hx[p[i] >> 4]; t[1] = hx[p[i] & 15]; sb_s(b, t); } }
static void cbd_e6_scan(void) {   /* E6's GPU-write log since the last frame (shadow runs; empty in NGF-only) */
#ifndef UD_NO_E6
    u64 seq = e6_gw_pos(); u64 from = g_cbd_gwpos; if (seq - from > GW_N) from = seq - GW_N;
    for (u64 k = from; k < seq; k++) { u64 lo = g_gw[k % GW_N].lo, hi = g_gw[k % GW_N].hi; if (hi > lo) w46_cbd_g2r(1, lo, hi - lo, 0); }
    g_cbd_gwpos = seq;
#endif
}
static void cbd_write_g2r(u32 f) {
    char p[300]; Sb sb = {p, 0, sizeof p}; char t[24]; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_g2r_"); fmt_dec(t, f); sb_s(&sb, t); sb_s(&sb, ".tsv"); p[sb.n] = 0;
    void *fh = plat_open_write(p); if (!fh) return;
    plat_write(fh, "src\taddr\tbytes\tcount\thash_now\tfirst32_at_event\n");
    static const char *const sn[] = {"-", "e6", "s4", "wb", "rt"}; char L[400]; u32 rows = 0, ns[5] = {0};   /* w46_m9_6: rt = --ngf-rt-readback */
    cbd_lock();
    for (u32 i = 0; i < g_cbd_ne; i++) { const CbdE *e = &g_cbd_e[i]; if (e->fl != f) continue; Sb b = {L, 0, sizeof L - 2};
        sb_s(&b, sn[e->src < 5 ? e->src : 0]); sb_s(&b, "\t"); c5_hex(&b, e->a); sb_s(&b, "\t"); c5_dec(&b, (i64)e->n); sb_s(&b, "\t"); c5_dec(&b, e->cnt);
        u64 hn = e->n <= (1u << 20) && mem_ok(e->a, e->n) ? cbd_fnv((const u8 *)e->a, e->n) : 0; sb_s(&b, "\t"); c5_hex(&b, hn); sb_s(&b, "\t"); cbd_hexb(&b, e->b, e->nb);
        sb_s(&b, "\n"); L[b.n] = 0; plat_write(fh, L); rows++; ns[e->src < 5 ? e->src : 0]++; }
    cbd_unlock(); plat_close(fh);
    say("  w46 CBDUMP g2r: NGF frame "); say_dec((i64)f); say(": "); say(p); say(", ranges "); say_dec((i64)rows); say(" (e6 "); say_dec((i64)ns[1]); say(", s4 "); say_dec((i64)ns[2]); say(", wb "); say_dec((i64)ns[3]); say(", rt "); say_dec((i64)ns[4]);
    say("; table overflow "); say_dec((i64)g_cbd_eovf); say(")\n");
}
static void cbd_write_inputs(u32 f, u32 n) {
    char p[300]; Sb sb = {p, 0, sizeof p}; char t[24]; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_cbdump_"); fmt_dec(t, f); sb_s(&sb, t); sb_s(&sb, ".tsv"); p[sb.n] = 0;
    void *fh = plat_open_write(p); if (!fh) { say("  w46 CBDUMP: cannot create "); say(p); say("\n"); return; }
    plat_write(fh, g_cbd_full ? "rec\tkind\tvs\tps\tpw\tph\trt0\twhat\tbinding\ttype\twr\taddr\tbytes\thash_now\tfirst4096\n" : "rec\tkind\tvs\tps\tpw\tph\trt0\twhat\tbinding\ttype\twr\taddr\tbytes\thash_now\tfirst128\n");
    static char L[9400]; u32 rows = 0, nbuf = 0, unread = 0;
    c5_lock();
    for (u32 k = 0; k < n && k < g_c5_nord; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1];
        const C5Dg *d = X->dg && X->dg <= C5_X_N && g_c5_dg ? &g_c5_dg[X->dg - 1] : 0; u32 slot = g_c5_ord[k] - 1;
        u64 rt0 = d && d->xi && ((d->xi - 1) & 0xFFFF) == (slot & 0xFFFF) && (!g_c5_xgen || ((d->xi - 1) >> 16) == g_c5_xgen[slot]) ? d->rt[0] : 0;
        Sb h0 = {L, 0, sizeof L - 2};
        c5_dec(&h0, k + 1); sb_s(&h0, "\t"); c5_dec(&h0, X->kind); sb_s(&h0, "\t"); c5_hex(&h0, X->vs); sb_s(&h0, "\t"); c5_hex(&h0, X->ps); sb_s(&h0, "\t"); c5_dec(&h0, X->pw); sb_s(&h0, "\t"); c5_dec(&h0, X->ph);
        sb_s(&h0, "\t"); c5_hex(&h0, rt0); int pre = h0.n;
        { Sb b = h0; sb_s(&b, "\tpush\t-\t-\t-\t-\t128\t"); c5_hex(&b, cbd_fnv((const u8 *)X->push, sizeof X->push)); sb_s(&b, "\t"); cbd_hexb(&b, (const u8 *)X->push, sizeof X->push); sb_s(&b, "\n"); L[b.n] = 0; plat_write(fh, L); rows++; }
        for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j; const UdrBinding *bd = &g_c5_b[i];
            if (bd->type != UDR_BIND_UNIFORM_BUFFER && bd->type != UDR_BIND_STORAGE_BUFFER) continue;
            u64 a = g_nm_ba && g_nm_ba[i] ? g_nm_ba[i] : g_c5_bsrc ? g_c5_bsrc[i] : 0, nb = g_nm_ba && g_nm_ba[i] ? (g_nm_bl[i] & 0x7FFFFFFFu) : g_c5_bsrn ? g_c5_bsrn[i] : 0;
            int wr = g_nm_ba && g_nm_ba[i] && (g_nm_bl[i] >> 31);
            Sb b = {L, pre, sizeof L - 2};
            sb_s(&b, "\tbuf\t"); c5_dec(&b, bd->binding); sb_s(&b, "\t"); sb_s(&b, bd->type == UDR_BIND_UNIFORM_BUFFER ? "ubo" : "ssbo"); sb_s(&b, "\t"); c5_dec(&b, wr); sb_s(&b, "\t"); c5_hex(&b, a); sb_s(&b, "\t"); c5_dec(&b, (i64)nb);
            if (a && nb && nb <= (16u << 20) && mem_ok(a, nb)) { u32 cap = g_cbd_full ? 4096u : 128u, sh = (u32)(nb < cap ? nb : cap); sb_s(&b, "\t"); c5_hex(&b, cbd_fnv((const u8 *)a, nb)); sb_s(&b, "\t"); cbd_hexb(&b, (const u8 *)a, sh); }
            else { sb_s(&b, "\t-\t-"); unread++; }
            sb_s(&b, "\n"); L[b.n] = 0; plat_write(fh, L); rows++; nbuf++; } }
    c5_unlock(); plat_close(fh);
    say("  w46 CBDUMP (--ngf-cbdump, dev): NGF frame "); say_dec((i64)f); say(" (process flip "); say_dec((i64)g_flips); say("): "); say(p); say(", records "); say_dec((i64)n);
    say(", buffer bindings "); say_dec((i64)nbuf); say(" (address unknown / unreadable "); say_dec((i64)unread); say("), rows "); say_dec((i64)rows); say("\n");
}
/* ngf_rtdump.c w46_rtdump (every executed history frame, before the records leave g_c5_ord) */
static void w46_cbd_frame(u32 n) {
    if (!g_ngf_cbdump || !g_cbd_e) return;
    if (!g_cbd_said) { g_cbd_said = 1; say("  w46 CBDUMP (--ngf-cbdump, dev, measurement only): ACTIVE - "); say_dec((i64)g_ngf_cbdump); say(" frame(s) from NGF frame ");
        say_dec((i64)g_cbd_fl[0]); say(": captures/ngf_cbdump_F.tsv (pass inputs) + ngf_g2r_F.tsv (GPU -> game memory deliveries; CPU reads themselves not observed)\n"); }
    cbd_e6_scan();
    for (u32 j = 0; j < g_ngf_cbdump; j++) {
        if (!g_cbd_done[j] && g_cbd_fl[j] == (u32)g_c5_fl) { g_cbd_done[j] = 1; cbd_write_inputs(g_cbd_fl[j], n); }
        if (g_cbd_done[j] && !g_cbd_g2r[j] && (u64)g_c5_fl >= (u64)g_cbd_fl[j] + 1) { g_cbd_g2r[j] = 1; cbd_write_g2r(g_cbd_fl[j]); } }
}
#include "ngf_rtrb.c"   /* w46_m9_6 --ngf-rt-readback (dev, OFF) */
