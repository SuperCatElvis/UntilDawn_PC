/* ngf_s0.c - w46_p2p3, v0.6.0 P2 S0 (P2_DESIGN s1 / s6; dev option --ngf-s0, default OFF, measurement only, no behaviour change).
   Inventory of every game-visible sync point:
   - NGF side (native, any build): the destination addresses of the typed sync calls NGF already intercepts at the library entry
     (writeData, writeAtEndOfPipe, waitOnAddress, writeAtEndOfShader, dmaData, dumpConstRam), and for every waitOnAddress whether
     NGF saw a producer of that address (EOS / EOP / writeData) in the last S0_WIN flips (P2_DESIGN 2.5: no producer = a
     CPU-written label -> bounded host wait, ruling s10.1);
   - the game's calls of the sync / video-out imports (sceGnm*, sceVideoOut*, equeue waits), from the existing per-import counters;
   - E6 side, ONLY in the existing dev-reference build NGF_PM4_COMPARE (a P4 deletion item; no new parsing: the existing E6 handlers
     report the address they already decoded): every E6 label / data / DMA / CE-dump write is looked up in NGF's tables ->
     matched or RESIDUE (no NGF-hooked call produced it), with the top residue addresses per kind.
   Class C (temporary measurement; the E6-side half is deleted with E6 in P4, the NGF-side half becomes S2's record path).
   Included from e5_gpu.c (after its counters) so both the E6 handlers and ngf.c (included later) can call it. */
static int g_ngf_s0;   /* --ngf-s0 */
enum { S0_WDATA, S0_EOP, S0_WAIT, S0_EOS, S0_DMA, S0_CEDUMP, S0_NK };   /* first four = ngf_sync's w index */
static const char *const g_s0_kn[S0_NK] = {"writeData", "writeAtEndOfPipe", "waitOnAddress", "writeAtEndOfShader", "dmaData (memory dst)", "dumpConstRam (dst)"};
#define S0_TB (1u << 16)
#define S0_WIN 3
typedef struct { u64 addr, flip, n; } S0Ent;
typedef struct { u64 addr, n; } S0Top;
static S0Ent *g_s0_t[S0_NK];
static volatile u32 g_s0_lk;
static u64 g_s0_ngf[S0_NK], g_s0_full[S0_NK], g_s0_uniq[S0_NK];
static u64 g_s0_wait_prod[2];             /* waitOnAddress: 0 NGF producer seen within S0_WIN flips, 1 none */
static S0Top g_s0_wtop[16];               /* waitOnAddress targets without an NGF producer */
static u64 g_s0_dma_sel[4][4], g_s0_dma_gds;   /* NGF dmaData calls by (destination select, source select); GDS destinations */
static u64 g_s0_e6[S0_NK][2], g_s0_e6_gds[2], g_s0_e6_regwait;   /* E6 writes: [kind][0 matched, 1 residue]; E6 GDS DMA (fill / read-back); register waits */
static S0Top g_s0_top[S0_NK][16];         /* E6 residue addresses */
static void s0_lock(void) { while (__atomic_exchange_n(&g_s0_lk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static void s0_unlock(void) { __atomic_store_n(&g_s0_lk, 0, __ATOMIC_RELEASE); }
static u32 s0_h(u64 a) { return (u32)(((a >> 2) * 0x9E3779B97F4A7C15ull) >> 48); }
static int s0_init(void) {   /* under the lock */
    if (g_s0_t[0]) return 1;
    u8 *p = (u8 *)plat_alloc_rw((u64)S0_NK * S0_TB * sizeof(S0Ent)); if (!p) return 0;
    for (int k = 0; k < S0_NK; k++) g_s0_t[k] = (S0Ent *)(p + (u64)k * S0_TB * sizeof(S0Ent));
    return 1;
}
static S0Ent *s0_find(int k, u64 a, int add) {   /* under the lock; 0 = absent (or table full when add) */
    if (!a || !s0_init()) return 0;
    S0Ent *t = g_s0_t[k]; u32 h = s0_h(a);
    for (u32 i = 0; i < 64; i++, h = (h + 1) & (S0_TB - 1)) {
        if (t[h].addr == a) return &t[h];
        if (!t[h].addr) { if (!add) return 0; t[h].addr = a; g_s0_uniq[k]++; return &t[h]; }
    }
    if (add) g_s0_full[k]++;
    return 0;
}
static int s0_recent(int k, u64 a) { S0Ent *e = s0_find(k, a, 0); return e && e->flip + S0_WIN >= g_flips; }
static void s0_top(S0Top *t, u64 a) {
    int z = -1; for (int i = 0; i < 16; i++) { if (t[i].addr == a) { t[i].n++; return; } if (!t[i].addr && z < 0) z = i; }
    if (z >= 0) { t[z].addr = a; t[z].n = 1; return; }
    int m = 0; for (int i = 1; i < 16; i++) if (t[i].n < t[m].n) m = i;   /* replace the rarest (approximate top list) */
    if (t[m].n <= 1) { t[m].addr = a; t[m].n = 1; }
}
/* NGF side: a typed sync call at the library entry (game thread) */
static void s0_ngf(int k, u64 a) {
    if (!g_ngf_s0 || k < 0 || k >= S0_NK) return;
    s0_lock();
    g_s0_ngf[k]++;
    if (k == S0_WAIT) {
        int p = s0_recent(S0_EOS, a) || s0_recent(S0_EOP, a) || s0_recent(S0_WDATA, a);
        g_s0_wait_prod[p ? 0 : 1]++; if (!p) s0_top(g_s0_wtop, a);
    }
    S0Ent *e = s0_find(k, a, 1); if (e) { e->flip = g_flips; e->n++; }
    s0_unlock();
}
static void s0_ngf_dma(u32 dsel, u64 dst, u32 ssel) {   /* dmaData(cb, rsi = destination select, rdx = destination, ecx = source select, ...) */
    if (!g_ngf_s0) return;
    s0_lock(); g_s0_dma_sel[dsel & 3][ssel & 3]++; s0_unlock();
    if ((dsel & 3) == 0 || (dsel & 3) == 3) s0_ngf(S0_DMA, dst);   /* memory (3 = memory through L2: the same bytes) */
    else if ((dsel & 3) == 1) { s0_lock(); g_s0_dma_gds++; s0_unlock(); }
}
#if NGF_PM4_COMPARE
/* E6 side (dev-reference build only): an E6 handler is about to write game memory for a packet it already decoded */
static void s0_e6(int k, u64 a) {
    if (!g_ngf_s0 || k < 0 || k >= S0_NK) return;
    s0_lock();
    int m = s0_recent(k, a); g_s0_e6[k][m ? 0 : 1]++; if (!m) s0_top(g_s0_top[k], a);
    s0_unlock();
}
static void s0_e6_gds(int rd) { if (g_ngf_s0) { s0_lock(); g_s0_e6_gds[rd ? 1 : 0]++; s0_unlock(); } }
static void s0_e6_regwait(void) { if (g_ngf_s0) { s0_lock(); g_s0_e6_regwait++; s0_unlock(); } }
#endif
static void s0_report(void) {
    if (!g_ngf_s0) return;
    say("\nNGF P2 S0 inventory (--ngf-s0, w46_p2p3; dev measurement, no behaviour change), flips "); say_dec((i64)g_flips); say("\n");
    say("  game calls of the sync / video-out imports (whole run):\n");
    for (int i = 0; i < N_IMPORTS; i++) {
        const char *n = g_imports[i].name; if (!n) continue;
        int want = (n[0] == 's' && n[1] == 'c' && n[2] == 'e' && ((n[3] == 'G' && n[4] == 'n' && n[5] == 'm') || (n[3] == 'V' && n[4] == 'i' && n[5] == 'd')));
        if (!want) { const char *w[] = {"sceKernelWaitEqueue", "sceKernelCreateEqueue", "sceKernelAddUserEvent", "sceKernelTriggerUserEvent", "sceKernelDeleteEqueue", 0};
            for (int j = 0; w[j]; j++) { const char *x = w[j], *y = n; while (*x && *x == *y) { x++; y++; } if (!*x && !*y) want = 1; } }
        if (!want || !g_called[i]) continue;
        say("    "); say(n); say(" "); say_dec(g_called[i]); say("\n");
    }
    say("  NGF-hooked sync calls (destination addresses; unknown command-buffer calls are not counted, see 'no list'):\n");
    for (int k = 0; k < S0_NK; k++) { say("    "); say(g_s0_kn[k]); say(": calls "); say_dec((i64)g_s0_ngf[k]); say(", distinct addresses "); say_dec((i64)g_s0_uniq[k]);
        if (g_s0_full[k]) { say(", TABLE FULL (not recorded) "); say_dec((i64)g_s0_full[k]); } say("\n"); }
    say("    waitOnAddress targets: NGF producer (EOS / EOP / writeData, same address, within "); say_dec(S0_WIN); say(" flips) "); say_dec((i64)g_s0_wait_prod[0]);
    say(", NONE (CPU-written or unhooked producer) "); say_dec((i64)g_s0_wait_prod[1]); say("\n");
    for (int i = 0; i < 16; i++) if (g_s0_wtop[i].addr) { say("      no producer: "); say_hex(g_s0_wtop[i].addr); say(" x"); say_dec((i64)g_s0_wtop[i].n); say("\n"); }
    say("    dmaData by (destination select, source select):");
    for (int d = 0; d < 4; d++) for (int s = 0; s < 4; s++) if (g_s0_dma_sel[d][s]) { say(" ("); say_dec(d); say(","); say_dec(s); say(") "); say_dec((i64)g_s0_dma_sel[d][s]); }
    say("; GDS destinations "); say_dec((i64)g_s0_dma_gds); say("\n");
#if NGF_PM4_COMPARE
    say("  E6 writes of game memory vs NGF-hooked calls (NGF_PM4_COMPARE dev reference; residue = no NGF-hooked call of that kind\n");
    say("  wrote that address within "); say_dec(S0_WIN); say(" flips):\n");
    for (int k = 0; k < S0_NK; k++) { if (k == S0_WAIT) continue;
        say("    "); say(g_s0_kn[k]); say(": matched "); say_dec((i64)g_s0_e6[k][0]); say(", RESIDUE "); say_dec((i64)g_s0_e6[k][1]); say("\n");
        for (int i = 0; i < 16; i++) if (g_s0_top[k][i].addr) { say("      residue "); say_hex(g_s0_top[k][i].addr); say(" x"); say_dec((i64)g_s0_top[k][i].n); say("\n"); } }
    say("    E6 memory waits (WAIT_REG_MEM, memory space): matched "); say_dec((i64)g_s0_e6[S0_WAIT][0]); say(", RESIDUE "); say_dec((i64)g_s0_e6[S0_WAIT][1]);
    say("; register waits "); say_dec((i64)g_s0_e6_regwait); say("\n");
    for (int i = 0; i < 16; i++) if (g_s0_top[S0_WAIT][i].addr) { say("      residue "); say_hex(g_s0_top[S0_WAIT][i].addr); say(" x"); say_dec((i64)g_s0_top[S0_WAIT][i].n); say("\n"); }
    say("    E6 GDS DMA: fills / writes "); say_dec((i64)g_s0_e6_gds[0]); say(", read-backs to memory "); say_dec((i64)g_s0_e6_gds[1]); say("\n");
#else
    say("  (E6-side residue: build with NGF_PM4_COMPARE=1 to count it)\n");
#endif
    say("  E6 counters for the same run (fake-GPU report): compute doorbells, EOP interrupts, occlusion dumps - see the GPU summary\n");
}

/* w46 S2 (--ngf-sync-log, dev, default OFF): forward declarations; the module is ngf_s2.c, included at the end of ngf_c5.c */
static int g_ngf_sync_log; static u32 g_ngf_budget_log;   /* w46 M6: --ngf-budget-log N (dev, off): memory heaps every N flips */
/* audit w9 WAITBAR (--ngf-wait-barrier N, dev, default 0 = OFF): the game's GPU ordering points - waitOnAddress (the WAIT_REG_MEM after an
   EOS / EOP label: "earlier work finished before later work starts"), fullBarrier, surfaceSync, flushCachesOrDbMeta and writeEvent with a
   partial-flush / cache-flush event - become C5 records (kind 6) ordered with the draws. N = 1: counted only (where the record lands: inside
   an open render pass whose draws bound storage buffers / images = a shader-memory dependency NGF leaves unordered today). N = 2: such a pass
   is ended there + full barrier (the next draw opens a new pass with LOAD ops). Counters g_w9_wb: [0] ordering points recorded, [1] executed,
   [2] inside an open pass after a storage-binding draw of that pass (split with N = 2), [3] inside an open pass without one (nothing to order),
   [4] outside a pass (already ordered), [5] no record slot (dropped, counted), [6] by kind: waitOnAddress, [7] the other kinds. */
static u32 g_ngf_w9wb; static volatile u64 g_w9_wb[8];
/* audit w9 WDCHK (--ngf-wd-check, dev, default OFF; measurement only, nothing the game or the GPU sees changes): writeData stores in the
   GPU's command order on the PS4 (draws after the packet read the new dwords), but NGF stores them into game memory only at the frame's
   completion (S4) and its draws read record-time / submit-time copies. Counted: [0] writeData calls noted, [1] records whose read binding
   (record-time copy source or mapped span) or index data overlaps a writeData destination noted in the same or the previous epoch (= the GPU
   consumes writeData'd memory: an ordering NGF does not reproduce), [2] such bindings, [3] writeData destinations inside NGF's GPU-written
   ranges at the call (the S4 store renews the write-tracking baseline, so the GPU copy is never refreshed with the value), [4] table full. */
static u32 g_ngf_w9wd; static volatile u64 g_w9_wd[6]; static void w9_wd_note(u64 a, u32 nb);
/* audit w9 LBLALIGN (--ngf-label-align, dev, default OFF): writeAtEndOfPipe with a 32-bit source (sel 1) needs a 4-byte aligned destination
   (EVENT_WRITE_EOP ADDRESS_LO is dword-granular); NGF masked it to 8 bytes, so a 32-bit label at an address = 4 mod 8 was stored 4 bytes
   too low (the game's label stays unwritten, the neighbouring dword is overwritten). Counters: [0] 32-bit EOP labels at 4 mod 8 (always
   counted while the option is on), [1] 64-bit / clock EOP labels not 8-byte aligned (left as before: the PS4 requires 8). */
static u32 g_ngf_w9la; static volatile u64 g_w9_la[2];
static u32 g_ngf_w9pc;   /* audit w9 PRODCHK (--ngf-wait-prodchk, dev, default OFF): see ngf_sync_core.h sc_exec_gate */
static void nr_budget_log(u64 flip);   /* ngf_res.c */
static void s2_ngf(u32 kind, u64 cb, u64 addr, u64 val, u32 sel, u32 mask, u32 ref, u32 n); static void s2_e6(u32 src, u64 addr, const void *p, u64 n);
static void s2_submit(u64 dcb); static void s2_mark(u32 mk); static void s2_flip(u64 f); static void s2_install(void); static void s2_report(void);
enum { S2_LABEL_EOP = 1, S2_LABEL_EOS, S2_DATA, S2_WAIT, S2_BARRIER, S2_FLIP };
/* w46 milestone 3 (dev, default OFF; NOT run in the game until P1c-R T2-T6): M10 = S3 continuous execution (ngf_s3.c), M11 = S4 write mode
   (ngf_s4.c + ngf_sync_core.h). Both modules are included at the end of ngf_c5.c; these are the flags and the calls made before it. */
static int g_ngf_s3, g_ngf_s4; static int g_ngf_s4_wake;   /* w46 M6 item 3 (--ngf-s4-wake, dev, default off) */ static int g_ngf_s4_nopace;   /* w46 M8 Q24 (--ngf-s4-nopace, dev, default off; ngf_s4.c) */ static int g_ngf_c5_open0, g_c5_open0;   /* w46 M8 item 2 (--ngf-c5-open0, dev, default off; ngf_s3.c + one line in ngf_c5_flip) */ static u32 g_ngf_s4_wait_ms = 2000, g_ngf_s4_frames = 1; static u64 g_s3_nx;
static void s3_flip(u64 f); static void s3_submit(void); static void s3_install(void); static void s3_report(void);
static void s4_ngf(u32 kind, u64 cb, u64 addr, u64 val, u32 sel, u32 mask, u32 ref, u32 n, const void *src); static void s4_submit(u64 dcb); static void s4_mark(u32 mk);
static u32 g_w50_el; static void s4_mark_early(u32 et, u32 ser); static u32 s4_chunk_ser(u64 dcb); static void w50_el_note(u32 ser); static void s4_el_counts(u64 *o);   /* w50 EARLYLBL (dev, OFF) */
static int s4_flip_rec(int idx, i64 arg); static void s4_flip_wait(void); static void s4_on_finish(void); static void w46_ff_reports(void); static void w46_rtdump(u64 disp, u32 n); static u32 g_ngf_cefill; static void cf_parse_by(const char *q); static void w46_cf_wr(const void *ce, u64 pl, u32 off, u32 dw); static void w46_cf_ini(const void *ce); static void w46_cf_dump(const void *ce, u64 gs, u32 off, u32 dw, const u64 *r2); static void w46_cf_note(void *cw, u32 j, u64 base, u64 bytes); static void w46_cf_commit(void *cw, u32 bs, u32 nb); static void w46_cf_submit(u32 k0, u32 k1); static void w46_cf_frame(u32 n); static void cf_parse_dump(const char *q); static u64 g_ngf_phdraw; static u32 g_ngf_ddraw; static u32 g_ngf_gbuf; static void w46_gb_pass(const void *p); static u32 g_ngf_simg; static void w46_si_draw(const void *xp, u32 k, const void *cp); static void w46_dd_draw(u32 k, const void *cp); static void w46_dd_pass(const void *p); static void ph_parse_draw(const char *q); static void w46_ph_draw(const void *x, u32 k, const void *cur); static void w46_ph_frame(u32 n); static u32 g_cbd_full; static u32 g_ngf_tl; static void tl_parse(const char *q); static u32 w46_tl_pre(const void *sp, u8 kind, u32 count); static void w46_tl_why(u32 r); static void w46_tl_post(void); static void w46_tl_other(const void *sp, u8 kind, u32 count); static void w46_tl_frame(u32 n); static void w46_tl_report(void);   /* w46_m9_11 --ngf-tess-log (ngf_tesslog.c) */   /* w46_m9_10 --ngf-cefill-dump / --ngf-phash-draw / --ngf-cbdump-full */   /* w46_m9_9 --ngf-cefill (ngf_cefill.c) */ static void w46_size_decide(void); static void w46_tier_assert(void); static u32 g_ngf_stale; static void w46_stl_bind(u32 rec, u32 kind, u64 ps, u32 ep, u64 a, u64 n, int wr); static void w46_stl_wb(u64 a, u64 n, u32 tag, int bad, int cpu); static void w46_stl_tex(const void *dp, u64 ps, u32 site); static void w46_stl_res(u64 src, u64 n, u32 kind, u32 w, u32 h, u32 fmt); static u32 g_ngf_cbdump; static void w46_cbd_g2r(u32 src, u64 a, u64 n, const void *p); static u32 g_ngf_rtrb, g_ngf_phash, g_ngf_bindrb; static void rtrb_parse(const char *s); static void ph_parse(const char *s); static void brb_parse(const char *s); static void brb_parse_ps(const char *q); static void brb_parse_vb(const char *p); static void w46_brb_frame(u32 n); static void w46_rtrb_note(u32 id, u64 base, u32 w, u32 h, u32 fmt); static void w46_rtrb_pass(const void *p); static int w46_rtrb_rb(u32 tag, u32 w, u32 h, u32 fmt, const void *px, u64 bytes); static int w46_rtrb_upto(u32 v); static void w46_rtrb_split(u32 et); static int w46_rtrb_early(u32 et); static u32 g_ngf_el_rtrb; static u64 g_n234_elr_n[3];   /* n234 ELRTRB (audit w5 F1, --ngf-early-label-rtrb, dev, OFF) */ static void w46_rtrb_report(void);   /* w46_m9_6 --ngf-rt-readback (ngf_rtrb.c) */   /* w46_m9_5c --ngf-cbdump (ngf_cbdump.c) */   /* w46_m9_4d --ngf-stale (ngf_stale.c) */ static void s4_install(void); static void s4_report(void);
