/* ngf_s4.c - w46 milestone 3, M11 = P2 S4 WRITE MODE (--ngf-s4, development, default OFF; NOT run in the game until P1c-R T2-T6 pass,
   ROADMAP 0.18). CLASS A (the native label / flip completion path of v0.6.0). Included at the end of ngf_c5.c (needs C5, udr, ngf_mem).
   NGF writes every label / writeData / timestamp the game observes and the flip state, at NGF's own GPU completion, in the order of
   P2_DESIGN 2.4 (ordering core: ngf_sync_core.h). Only under --ngf-only (ROADMAP 0.18: S3 + S4 directly in NGF-only mode; there is no
   E6 label path to suppress, no coexistence variant, no C2 join) and only with --ngf-s3 (continuous execution: every submit executes, so
   every recorded label gets an NGF timeline value).
   Sources (API arguments only, ngf.c hooks): writeAtEndOfPipe (addr rcx & ~7, sel r8 & 7, value r9), writeAtEndOfShader (addr, 32-bit
   value), writeData (destination, source dwords copied at the call), waitOnAddress (addr, mask, compare, reference), full barrier;
   the flip call (display index + argument, e5_gpu.c). No command word of any queue is read.
   Options: --ngf-s4 (needs --ngf-only --ngf-s3), --ngf-s4-wait-ms N (host wait for CPU-written waitOnAddress targets and full rings,
   default 2000; a timeout is a VALIDATION FAILURE), --ngf-s4-frames N (flips in flight, default 1 = ruling s10.4).

   P1 INTERFACE (w46 M11 request, implemented by P1 as R31 in w60_256 ngf_mem.c; ported here by w46 M7 item 5, 5 Dec 2026):
     nm_wb_drain_upto(v): 1 once every write-back entry with tag <= v is applied / accounted, 0 = pending or another drainer
       (never waits). With --ngf-mem-wbupto (needs --ngf-p1cr) it drains the FIFO prefix <= min(v, completed serial) on this
       thread, applies unmaps first (unmap cancel) and counts deferred / retry pieces as pending; without it the submit thread
       drains and the answer is read-only (the old stub also drained here: no longer, by the P1 contract).
     nm_own_write(a, src, n): NGF's own label / data store; with --ngf-mem-wbupto the write-tracking baselines and pending
       snapshots are renewed (our store is not read as a CPU write); without it a plain copy (= the old s4_cb_write).
     Counters of both live in ngf_mem.c (NM_WBUP* / NM_OWNW, its report); g_s4_wb_na / g_s4_wb_busy keep the S4 view. */
#include "ngf_sync_core.h"   /* (flags g_ngf_s4 / g_ngf_s4_wait_ms / g_ngf_s4_frames and the forward declarations: ngf_s0.c) */
static ScCore g_s4; static volatile u32 g_s4_on, g_s4_thr_run; static u64 g_s4_wb_na, g_s4_wb_busy, g_s4_pre_flips, g_s4_gate_fail;
static u64 g_s4_why[5];   /* w46_m9_2: drain_upto answers 0 split by P1 nm_wb_drain_upto_why: [1] busy (another drainer), [2] pending FIFO, [3] pending deferred, [4] F2 batch emitted */
static void s4_say_why(void) { say("busy "); say_dec((i64)g_s4_why[1]); say(" / pending FIFO "); say_dec((i64)g_s4_why[2]); say(" / pending deferred "); say_dec((i64)g_s4_why[3]); say(" / F2 batch emitted "); say_dec((i64)g_s4_why[4]); }
static int s4_cb_early_wb(void *u, u32 et) { (void)u; return (g_w50_el != 3 || nm_wb_early_done(et)) && (!g_ngf_el_rtrb || !g_ngf_rtrb || w46_rtrb_early(et)); }   /* w50 EARLYLBL level 3; n234 ELRTRB (audit w5 F1, --ngf-early-label-rtrb): + the split's colour-target read-backs stored first (any level) */
static u32 s4_cb_early(void *u) { (void)u; return g_nr_vk ? udr_early_done(g_nr_vk) : 0; }   /* w50 EARLYLBL */
static u32 s4_cb_done(void *u) { (void)u; u32 d = g_nr_vk ? udr_marker_done(g_nr_vk) : 0; if (g_w50_tl_b) { static u32 s_d; if (d != s_d) { s_d = d; w50_ev(8, d, 0); } } return d; }
/* w46_m9: --ngf-s4-nopace is now only an ALIAS of P1's F1 --ngf-mem-wbnopace (e3_loader.c sets both; F1 = the one pacing switch, ngf_mem.c).
   History, g_ngf_s4_nopace (ngf_s0.c): w46 M8 Q24 (--ngf-s4-nopace, dev, off): with S4 + --ngf-mem-wbupto, P1's write-back pacing (wbage: 1/3 of the ring per
                                 pass while pieces are deferred) is switched off, so a full ring takes R31's back-pressure instead of deferring at once.
                                 Why: a deferred piece is emitted again only at the game's NEXT submit, and nm_wb_def_upto_l holds the labels of every
                                 value at or after its origin - the game waits for those labels before it submits (q24a0 flip 196: 82 s). */
static u32 g_s4_wbd_v, g_s4_wbd_n; static u64 g_s4_wbd_t0;   /* --ngf-s4 diagnostic: one pending episode (value, reports, start) */
static void s4_wb_why(u32 v) {   /* S4 thread: why the write-back of completed value v is still pending (read-only; P1 state under c5_lock) */
    c5_lock();
    u32 fifo = g_nm_wbt != g_nm_wbh && (int)(g_nm_wb[g_nm_wbt % NM_WB_N].tag - v) <= 0, tail = g_nm_wbt != g_nm_wbh ? g_nm_wb[g_nm_wbt % NM_WB_N].tag : 0;
    u32 nd = g_nm_nwbd, nrt = g_nm_nrt, ndv = 0, omin = 0;
    for (u32 i = 0; i < nd; i++) { u32 hi = (u32)(g_nm_wbdt_[i] >> 32), lo = (u32)g_nm_wbdt_[i], o = (int)(hi - lo) < 0 ? hi : lo;
        if ((int)(o - v) <= 0) { ndv++; if (!omin || (int)(o - omin) < 0) omin = o; } }
    u64 q = g_nm_wbh - g_nm_wbt;
    c5_unlock();
    say("  NGF S4 diagnostic: value "); say_dec((i64)v); say(" (completed "); say_dec((i64)nr_serial_done()); say(") write-back pending: FIFO entries "); say_dec((i64)q);
    say(fifo ? " (oldest tag " : " (none <= value; oldest tag "); say_dec((i64)tail); say("), deferred pieces "); say_dec((i64)nd); say(" ("); say_dec((i64)ndv);
    say(" from passes <= value, oldest "); say_dec((i64)omin); say("), retries "); say_dec((i64)nrt); say("; so far deferred by pacing "); say_dec((i64)g_nm_n[NM_WBPACE]);
    say(", deferrals "); say_dec((i64)g_nm_n[NM_WBDEF]); say(", back-pressure failed "); say_dec((i64)g_nm_n[NM_WBBPF]); say(", drain_upto pending "); say_dec((i64)g_s4_wb_busy); say(" ("); s4_say_why(); say(")");
    say(g_ngf_mem_wbnopace ? ", pacing OFF (P1 F1 --ngf-mem-wbnopace)\n" : "\n");   /* w46_m9: F1 owns pacing */
}
/* w47 gd2s (with --ngf-mem-gdiff, dev, OFF; light): one line per completed value whose write-back held its labels over 100 ms: snapshot taken
   100 ms into the wait (what was pending, whether the GPU had the work submitted / done, the open compare batch, the screenshot frame). At most 300 lines. */
int udr_recording_state(const UdrCtx *c); static u32 g_w47_sv, g_w47_sn, g_w47_snap; static u64 g_w47_st0; static u64 g_w47_ss[16];
static void w47_st_snap(u32 v, u32 why) {
    u64 *x = g_w47_ss; c5_lock();
    x[0] = v; x[1] = nr_serial_done(); x[2] = nr_serial_emitted(); x[3] = g_nm_wbh - g_nm_wbt;
    x[4] = g_nm_wbt != g_nm_wbh ? g_nm_wb[g_nm_wbt % NM_WB_N].tag : 0; x[5] = g_nm_wbt != g_nm_wbh ? g_nm_wb[g_nm_wbt % NM_WB_N].org : 0;
    x[6] = g_nm_nwbd; x[7] = g_nm_f2ser; x[8] = why; c5_unlock();
    x[9] = udr_timeline_done(g_nr_vk); x[10] = udr_timeline_last(g_nr_vk); x[11] = udr_gdiff_pending(g_nr_vk); x[12] = g_c5_fl;
    x[13] = g_ngf_pwin_shots && !(g_c5_fl % g_ngf_pwin_shots);
    x[14] = g_nr_w.n; x[15] = (u64)(i64)udr_recording_state(g_nr_vk);   /* n280 diag: IR bytes not yet taken by the backend; backend 1 recording / 2 in pass / 4 marker pending */
}
static void w47_st_track(u32 v, int ok, u32 why) {
    if (!g_w47_gd) return;
    u64 now = plat_ticks(), tps = plat_ticks_per_sec();
    if (!ok) { if (g_w47_sv != v || !g_w47_st0) { g_w47_sv = v; g_w47_st0 = now; g_w47_snap = 0; }
               else if (!g_w47_snap && now - g_w47_st0 > tps / 10) { g_w47_snap = 1; w47_st_snap(v, why); } return; }
    if (g_w47_sv != v || !g_w47_st0) return;
    u64 ms = (now - g_w47_st0) * 1000 / tps; g_w47_st0 = 0;
    if (ms <= 100 || !g_w47_snap || g_w47_sn >= 300) return;
    g_w47_sn++; const u64 *x = g_w47_ss;
    say("  w47 STALL (gd2s): value "); say_dec((i64)x[0]); say(" labels held "); say_dec((i64)ms); say(" ms | at 100 ms: completed "); say_dec((i64)x[1]);
    say(", emitted "); say_dec((i64)x[2]); say(", why "); say_dec((i64)x[8]); say(" (1 busy, 2 FIFO, 3 deferred, 4 F2 emitted), FIFO entries "); say_dec((i64)x[3]);
    say(" oldest tag "); say_dec((i64)x[4]); say(" origin "); say_dec((i64)x[5]); say(", deferred pieces "); say_dec((i64)x[6]); say(", F2 serial "); say_dec((i64)x[7]);
    say(" | GPU submissions done "); say_dec((i64)x[9]); say(" of "); say_dec((i64)x[10]); say(", compare batch open "); say_dec((i64)x[11]); say(" pages | flip "); say_dec((i64)x[12]);
    say(x[13] ? " (screenshot frame)" : ""); say(" | n280: IR pending "); say_dec((i64)x[14]); say(" B, backend state "); say_dec((i64)x[15]); say("\n");
}
static int s4_wb_upto(void *u, u32 v) {   /* w46 M7 item 5: the P1 R31 function (was the stub) */
    (void)u;
    if (g_ngf_mem != 1 || !g_ngf_mem_wb) g_s4_wb_na++;
    u32 why = 0; int ok = nm_wb_drain_upto_why(v, &why);   /* w46_m9_2: P1 w60_260 split (same answer as nm_wb_drain_upto) */
    if (!ok) { g_s4_wb_busy++; g_s4_why[why < 5 ? why : 0]++; }
    if (ok && g_ngf_rtrb && !w46_rtrb_upto(v)) ok = 0;   /* w46_m9_6 --ngf-rt-readback: this value's colour-target copy-backs stored first (ngf_rtrb.c) */
    if (ok && g_w47_rl && g_w47_rlv) w47_rl_upto(v);   /* w47 R2 HOOK (one line, --ngf-mem-reloc, dev, OFF; reads game memory only): the moment the completion values of serial v may be written */
    w47_st_track(v, ok, why);   /* w47 gd2s (light; with --ngf-mem-gdiff only) */
    if (g_w50_tl_b) { static u32 s_v, s_ok; if (v != s_v) { s_v = v; s_ok = 2; } if ((u32)ok != s_ok) { s_ok = (u32)ok; w50_ev(ok ? 25 : 24, v, why | (g_ngf_rtrb && !ok && !why ? 0x100u : 0)); } }   /* w50 TIMELINE: write-back gate per value (24 pending + why, 25 ok) */
    if (ok) g_s4_wbd_v = 0;   /* w46 M8 Q24: one report per pending episode, after 2 s (the core's own 2 s line names no reason), at most 16 */
    else if (g_s4_wbd_v != v) { g_s4_wbd_v = v; g_s4_wbd_t0 = plat_ticks(); }
    else if (g_s4_wbd_t0 && g_s4_wbd_n < 16 && plat_ticks() - g_s4_wbd_t0 > 2 * plat_ticks_per_sec()) { g_s4_wbd_t0 = 0; g_s4_wbd_n++; s4_wb_why(v); }
    return ok;
}
static int s4_cb_mem_ok(void *u, u64 a, u32 n) { (void)u; return mem_ok(a, n); }
static void s4_cb_write(void *u, u64 a, const void *p, u32 n) { (void)u; nm_own_write(a, p, n);
    if (g_w50_tl_b) { u64 fa = w50_fence_arr(); if (fa && a >= fa && a < fa + 0x10000) w50_ev(7, (a - fa) / 8, n >= 4 ? *(const u32 *)p : 0); else w50_ev(10, a, n >= 4 ? *(const u32 *)p : 0); } if (g_ngf_cbdump) w46_cbd_g2r(2, a, n, p); }   /* w46_m9_5c: cbdump g2r (dev, OFF) */   /* w46 M7 item 5: P1 R31 own-write note (plain copy when off) */
static u64 s4_cb_clock(void *u) { (void)u; return game_tsc(); }
static void s4_cb_flip(void *u, u32 idx, u64 arg) { (void)u; w50_ev(26, idx, 0); if (g_ngf_s5_pace) do_flip_nopace((int)idx, (i64)arg); else do_flip((int)idx, (i64)arg); }   /* M5 S5: with --ngf-s5-pace the game thread paced at the flip call; display count, flip status, flip equeue event (ud_videoout.c) */
static u64 s4_cb_ticks(void *u) { (void)u; return plat_ticks(); }
static void s4_cb_sleep(void *u, u32 ms) { (void)u; plat_sleep_ms(ms); }
static void s4_cb_log(void *u, const char *s) { (void)u; say(s); }
static volatile u32 g_s4_wake_fb;   /* w46 M6 item 3: 1 = --ngf-s4-wake fell back to the poll (no timeline semaphore / wait error) */
/* REGRESSION GUARD LBL: lights wrong after a camera cut. Cause: older completion label delivered after the game re-armed it. Fixed: n466/n467. Check beth_cut,lodge_cut before changing this (guards.py). */
static void s4_thread(void) {
    vofin_set_cthr();   /* w46_m9_3: a frame-limit exit reached on this thread runs on its own thread (ud_vofin.h) */
    int wake = g_ngf_s4_wake;   /* w46 M6 item 3 (--ngf-s4-wake, dev, default off): wait for the GPU's next completed submission (bounded 1 ms: CPU-written
                                   wait targets and flips are not GPU completions) instead of sleeping 1 ms - a power-throttled process's Sleep(1) can take
                                   ~15.6 ms (M5 item 3); off = exactly the old loop */
    while (__atomic_load_n(&g_s4_thr_run, __ATOMIC_ACQUIRE)) { sc_step(&g_s4); sc_step_early(&g_s4);
        if (wake && g_nr_vk) { if (udr_wait_gpu(g_nr_vk, 1000) >= 0) continue; wake = 0; __atomic_store_n(&g_s4_wake_fb, 1, __ATOMIC_RELEASE); }   /* -1: today's poll from now on (run-time detection) */
        plat_sleep_ms(1); } }
/* REGRESSION GUARD LBL: lights wrong after a camera cut. Cause: older completion label delivered after the game re-armed it. Fixed: n466/n467. Check beth_cut,lodge_cut before changing this (guards.py). */
static void s4_install(void) {   /* ngf_c5_install */
    if (!g_ngf_s4) return;
    const char *why = !g_ngf_only ? "--ngf-only (S4 is tested only in NGF-only mode, ROADMAP 0.18)" : !g_ngf_s3 ? "--ngf-s3 (continuous execution)" : !g_ngf_c5_frame ? "the C5 configuration" :
        (g_ngf_mem == 1 && g_ngf_mem_wb && !g_ngf_mem_wbupto) ? "--ngf-mem-wbupto with --ngf-mem-wb (w46 M8 Q21: without it the write-back of a completed value is drained only by the game's next submit, which waits for these labels - a stall)" : 0;
    if (why) { say("  NGF S4 (--ngf-s4): needs "); say(why); say(" - off\n"); g_ngf_s4 = 0; return; }
    ScRec *r = (ScRec *)calloc(SC_REC_N, sizeof(ScRec)); u8 *pay = (u8 *)calloc(SC_PAY_N, 1); u64 *pta = (u64 *)calloc(SC_PT_N, 8); u32 *scr = (u32 *)calloc(3 * SC_SORT_N, 4);
    if (!r || !pay || !pta || !scr) { say("  NGF S4: no memory - off\n"); g_ngf_s4 = 0; return; }
    ScCb cb = {s4_cb_done, s4_wb_upto, s4_cb_mem_ok, s4_cb_write, s4_cb_clock, s4_cb_flip, s4_cb_ticks, plat_ticks_per_sec(), s4_cb_sleep, s4_cb_log, 0};
    if (g_w50_el) cb.early_done = s4_cb_early;   /* w50 EARLYLBL (dev, OFF) */
    if (g_w50_el == 3 || (g_ngf_el_rtrb && g_ngf_rtrb)) cb.early_wb = s4_cb_early_wb;   /* n234 ELRTRB (audit w5 F1): with --ngf-rt-readback at every level */
    sc_init(&g_s4, &cb, r, pay, pta, scr, g_ngf_s4_frames, g_ngf_s4_wait_ms, g_ngf_s4_wait_ms);
    g_s4.prodchk = g_ngf_w9pc;   /* audit w9 PRODCHK (dev, OFF) */
    g_s4.supersede = g_ngf_c5_probeps == 0x860 || g_ngf_c5_probeps == 0x861 || N468_ON();   /* n466 SUPERSEDE (agent GROUND, dev, OFF): 0x860 = rule + in-memory light record, 0x861 (n467) = the rule alone, nothing else changed */
    if (g_s4.supersede) say("  n466 SUPERSEDE (switch 0x860 / 0x861, dev): an older label write is skipped when the game re-armed the label and signalled the same value again\n");
    __atomic_store_n(&g_s4_thr_run, 1, __ATOMIC_RELEASE);
    if (!(g_fs_host_h[1] = CreateThread(0, 1u << 20, (void *)s4_thread, 0, 0, 0))) { say("  NGF S4: completion thread could not start - off\n"); __atomic_store_n(&g_s4_thr_run, 0, __ATOMIC_RELEASE); g_ngf_s4 = 0; return; }
    __atomic_store_n(&g_s4_on, 1, __ATOMIC_RELEASE);
    say("  NGF S4 (--ngf-s4, development, NOT validated): NGF writes labels / writeData / timestamps / flip state at its own GPU completion (frames in flight ");
    say_dec((i64)g_s4.nmax); say(", host wait "); say_dec((i64)g_ngf_s4_wait_ms); say(" ms)\n");
    if (g_ngf_s4_wake) say("  NGF S4 --ngf-s4-wake (dev): the completion thread wakes on GPU completion (udr timeline semaphore; needs --ngf-async, else the 1 ms poll)\n");
    if (g_ngf_s5_pace) say("  NGF S5 (--ngf-s5-pace, dev): display-rate pacing at the game's flip call; the completion thread completes flips without pacing\n");
    if (g_ngf_s4_nopace) { say("  NGF S4 --ngf-s4-nopace (dev): alias of P1 F1 --ngf-mem-wbnopace (P1 owns write-back pacing; w46_m9) -> F1 ");
        say(g_ngf_mem_wbnopace ? "ON\n" : "off (F1 needs --ngf-p1cr --ngf-mem-wbage)\n"); }
}
/* ngf.c hooks (game threads): one record per sync call, from its arguments */
/* REGRESSION GUARD LBL: lights wrong after a camera cut. Cause: older completion label delivered after the game re-armed it. Fixed: n466/n467. Check beth_cut,lodge_cut before changing this (guards.py). */
static void s4_ngf(u32 kind, u64 cb, u64 addr, u64 val, u32 sel, u32 mask, u32 ref, u32 n, const void *src) {
    if (!__atomic_load_n(&g_s4_on, __ATOMIC_ACQUIRE)) return;
    u64 chunk = w50_cbr_ok(cb) ? w50_cbr(cb, 0) : 0;   /* the cb object's +0 = the chunk being written (ngf_on_submit matches it) */
    if (kind == SC_DATA && (!src || !mem_ok((u64)src, (u64)n * 4))) src = 0;
    sc_rec(&g_s4, kind, chunk, addr, val, sel, mask, ref, n, src);
}
/* REGRESSION GUARD LBL: lights wrong after a camera cut. Cause: older completion label delivered after the game re-armed it. Fixed: n466/n467. Check beth_cut,lodge_cut before changing this (guards.py). */
static void s4_submit(u64 dcb) { if (__atomic_load_n(&g_s4_on, __ATOMIC_ACQUIRE)) sc_submit(&g_s4, dcb); }   /* ngf_submit.c */
static void s4_el_counts(u64 *o) { o[0] = g_s4.n_emk; o[1] = g_s4.n_ewr; o[2] = g_s4.n_eheld; o[3] = g_s4.n_ewbw; }
static void s4_mark_early(u32 et, u32 ser) { if (__atomic_load_n(&g_s4_on, __ATOMIC_ACQUIRE)) sc_mark_early(&g_s4, et, ser); }   /* w50 EARLYLBL */
static u32 s4_chunk_ser(u64 dcb) {   /* w50 EARLYLBL: the serial of chunk dcb if it holds a label / data record, else 0 (just after s4_submit) */
    if (!__atomic_load_n(&g_s4_on, __ATOMIC_ACQUIRE)) return 0; u32 r = 0; sc_lock(&g_s4);
    for (u32 i = g_s4.lo; i != g_s4.h; i++) { const ScRec *q = &g_s4.r[i % SC_REC_N]; if (q->st == SCS_SUB && q->chunk == dcb && (q->kind == SC_LABEL_EOP || q->kind == SC_LABEL_EOS || q->kind == SC_DATA)) { r = q->ser; break; } }
    sc_unlock(&g_s4); return r; }
static void s4_mark(u32 mk) { if (__atomic_load_n(&g_s4_on, __ATOMIC_ACQUIRE)) sc_mark(&g_s4, mk); }   /* c5_execute, after the execution's marker */
static void s4_pre_exec(void) { if (__atomic_load_n(&g_s4_on, __ATOMIC_ACQUIRE)) g_s4_gate_fail += sc_exec_gate(&g_s4); }   /* before NGF executes submitted work */
/* e5_gpu.c, at the flip call before ngf_c5_flip: 1 = recorded (completed by the S4 thread), 0 = the caller flips now (NGF does not execute
   yet: flips before the C5 window are not rendered, counted) */
static int s4_flip_rec(int idx, i64 arg) {
    if (!__atomic_load_n(&g_s4_on, __ATOMIC_ACQUIRE)) return 0;
    sc_tick_flip(&g_s4);
    if (!__atomic_load_n(&g_c5_sub, __ATOMIC_ACQUIRE)) { g_s4_pre_flips++; return 0; }
    return sc_rec(&g_s4, SC_FLIP, 0, (u64)(u32)idx, (u64)arg, 0, 0, 0, 0, 0);
}
static void s4_flip_wait(void) { if (__atomic_load_n(&g_s4_on, __ATOMIC_ACQUIRE)) sc_flip_wait(&g_s4); }
static void s4_on_finish(void) { __atomic_store_n(&g_s4.exiting, 1, __ATOMIC_RELEASE); }   /* w46_m9_3: e5_finish (any thread, first line): flip waits end, counted apart */
static void s4_report(void) {   /* exit (e3_loader.c after s2_report) */
    __atomic_store_n(&g_s4.exiting, 1, __ATOMIC_RELEASE);   /* n291: every s4_report call is an exit path (also the --timeout / watchdog / frame-limit exits that do not run e5_finish first): a game flip after S4 stopped is then the counted exit artefact of w46_m9_4d, not an exit-78 prerequisite trip */
    if (!__atomic_load_n(&g_s4_on, __ATOMIC_ACQUIRE)) return;
    sc_shutdown(&g_s4, 2000); __atomic_store_n(&g_s4_thr_run, 0, __ATOMIC_RELEASE); __atomic_store_n(&g_s4_on, 0, __ATOMIC_RELEASE);
    const ScCore *c = &g_s4; u64 f = sc_failures(c) + c->n_flip_fail;
    say("NGF S4 write mode (--ngf-s4, dev): recorded EOP "); say_dec((i64)c->n_rec[SC_LABEL_EOP]); say(" / EOS "); say_dec((i64)c->n_rec[SC_LABEL_EOS]); say(" / writeData "); say_dec((i64)c->n_rec[SC_DATA]);
    say(" / waits "); say_dec((i64)c->n_rec[SC_WAIT]); say(" / barriers "); say_dec((i64)c->n_rec[SC_BARRIER]); say(" / flips "); say_dec((i64)c->n_rec[SC_FLIP]);
    say("; written EOP "); say_dec((i64)c->n_wr[SC_LABEL_EOP]); say(" / EOS "); say_dec((i64)c->n_wr[SC_LABEL_EOS]); say(" / writeData "); say_dec((i64)c->n_wr[SC_DATA]); say(" / flips "); say_dec((i64)c->n_wr[SC_FLIP]);
    say("\n    n466 SUPERSEDE (switch 0x860 / 0x861 "); say(c->supersede ? "ON" : "off"); say("): label signals recorded on a re-armed label "); say_dec((i64)c->n_rearm); say(", older same-value writes skipped "); say_dec((i64)c->n_super); say(", stores in progress at the re-arm repaired "); say_dec((i64)c->n_super_fix);
    say("\n    early writes (before GPU completion; must be 0) "); say_dec((i64)c->n_early); say(", unmapped skips "); say_dec((i64)c->n_skip_unmapped); say(", never submitted "); say_dec((i64)c->n_drop_nosub);
    say(", pending at exit "); say_dec((i64)c->n_pending_shutdown); say(", values completed "); say_dec((i64)c->n_vals); say(", marker not monotonic "); say_dec((i64)c->n_mk_nonmono);
    say("\n    write-back before labels: stalls "); say_dec((i64)c->n_wb_stall); say(" (max "); say_dec((i64)c->wb_stall_max_ms); say(" ms), drain_upto pending "); say_dec((i64)g_s4_wb_busy); say(" ("); s4_say_why(); say("), no write-back configured (visibility n/a) "); say_dec((i64)g_s4_wb_na);
    say("\n    waitOnAddress: gated "); say_dec((i64)c->n_wait_gate); say(" (NGF producer "); say_dec((i64)c->n_wait_prod); say(", CPU target already true "); say_dec((i64)c->n_wait_ok); say(", waited "); say_dec((i64)c->n_wait_waited);
    say(", TIMEOUTS "); say_dec((i64)c->n_wait_fail); say(", producer-address table full "); say_dec((i64)c->n_pt_full); say("); rings: record full "); say_dec((i64)c->n_ring_full); say(" (lost "); say_dec((i64)c->n_ring_fail); say("), payload full "); say_dec((i64)c->n_pay_full); say(" (lost "); say_dec((i64)c->n_pay_fail);
    say("), high water records "); say_dec((i64)c->hw_live); say(" / payload KB "); say_dec((i64)(c->hw_pay >> 10));
    say("\n    flips: before NGF execution (not rendered) "); say_dec((i64)g_s4_pre_flips); say(", waits (frames in flight) "); say_dec((i64)c->n_flip_wait); say(" (timeouts "); say_dec((i64)c->n_flip_fail); say(", ended by the program exit "); say_dec((i64)c->n_flip_exit); say("; frame-limit exit run off this thread "); say_dec((i64)g_vofin_handoffs); say(" (later requests "); say_dec((i64)g_vofin_repeat); say(")");
    say("); submit -> write latency max "); say_dec((i64)(c->lat_max * 1000000 / plat_ticks_per_sec())); say(" us, mean "); say_dec((i64)(c->lat_n ? c->lat_sum / c->lat_n * 1000000 / plat_ticks_per_sec() : 0)); say(" us");
    if (g_ngf_s4_wake) { say("\n    S4 wake-up (--ngf-s4-wake): "); say(__atomic_load_n(&g_s4_wake_fb, __ATOMIC_ACQUIRE) ? "FELL BACK to the 1 ms poll (no timeline semaphore or a wait error)" : "GPU-completion waits");   /* w46 M6 item 3 */
        if (g_nr_snap_ok) { const UdrStats *ws = &g_nr_stat; say(" (last udr statistics snapshot: waits "); say_dec((i64)ws->wake_waits); say(", woken by completion "); say_dec((i64)ws->wake_done); say(", timeouts "); say_dec((i64)ws->wake_timeouts); say(", not available "); say_dec((i64)ws->wake_na); say(")"); } }   /* (the snapshot, never udr_stats from this thread: the backend thread owns the context) */
    if (g_ngf_s5_pace) { say("\n    S5 pacing at the flip call (--ngf-s5-pace): calls "); say_dec((i64)g_s5_paced); say(", time paced ms "); say_dec((i64)(g_s5_pace_ticks * 1000 / plat_ticks_per_sec())); }
    if (g_ngf_w9pc) { say("\n    audit w9 PRODCHK (--ngf-wait-prodchk): waits on an NGF-produced address with no producer pending, host-checked "); say_dec((i64)c->n_wait_prodcpu); say(" (of them already true / waited / timed out: in the counts above)"); }
    if (g_ngf_w9la) { say("\n    audit w9 LBLALIGN (--ngf-label-align): 32-bit EOP labels at 4 mod 8 (stored at their own address now) "); say_dec((i64)g_w9_la[0]); say(", 64-bit / clock EOP labels not 8-byte aligned "); say_dec((i64)g_w9_la[1]); }
    say(f ? "\n    S4 VALIDATION FAILURES " : "\n    S4 validation failures 0"); if (f) say_dec((i64)f); say("\n");
    w46_rtrb_report();   /* w46_m9_6 --ngf-rt-readback (dev, OFF): its counts (prints nothing when off) */
}
#include "ngf_retire_udr.c"   /* w46 M7 item 5: udr VK_OBJECT releases (--udr-vma) through the P1 release module ngf_retire.c */
