/* ngf_s3.c - w46 milestone 3, M10 = P2 S3 CONTINUOUS NGF EXECUTION (--ngf-s3, development, default OFF; NOT run in the game until P1c-R
   T2-T6 pass, ROADMAP 0.18). CLASS A (NGF executes every frame; in P4 this is the only mode and the C5 window code goes). Included at the
   end of ngf_c5.c after ngf_s4.c.
   What it changes (C5 window assumptions REMOVED):
     - the final window frame N: never reached. Every flip from F0 on is executed like a history frame (FLUSH + NGF marker = timeline
       value, records leave the order list, ring epochs reclaimed) - there is no "last frame", so no final readback / diagnostic dump,
       no "window over" (g_c5_done stays 0, so --ngf-only no longer trips NO_NO_FRAME), no wts_unsub, no c5_p1_sweep(1);
     - the K history frames: K grows with N (F0 = N - K + 1 stays fixed), so --ngf-c5-frames is only the start position;
     - per-flip "history frame executed" lines: counted, printed every 300 flips with the memory figures below;
     - a game submit WITHOUT a flip (sceGnmSubmitCommandBuffers; 0 per frame in every measured scene, submits == flips) executes the
       records submitted so far at that call (s3_submit), so every submit gets its own execution / marker in submission order.
   What it KEEPS (and relies on; these are P1 mechanisms, gated by P1c-R T2-T6, not changed here):
     - the window reset at the window start (once: tables, ring, nm_reset) - a run has exactly one;
     - ring epochs per flip: the circular part of the 768 MB C5 ring advances its tail per epoch (w60_127), with --ngf-async only after
       udr_marker_done covers the epoch (w46_3 reclaim gate); the 128 MB kept GPU-written region (P1C-CAP), span reuse after the marker
       (nm_fr_*), write-back ring, span GC, table slot recycling (--ngf-c5-recycle, REQUIRED), P1c-R budgets. No size is increased.
     - per-window readback: replaced by the present path (P3: --ngf-present-win / game window, ngf_shot) - no window readback.
   Requirements: --ngf-c5-frame N0, --ngf-c5-recycle, start F0 = N0 - K0 + 1 >= C5_LEAD + 1, not --ngf-c5-frame-tess.
   Bounded memory evidence in a run: the "NGF S3" lines (every 300 flips) print ring in use / peak, kept region, table-full drops, stale
   records; the end line prints the high water marks and the growth between the 1000th flip and the end. Not run in the game yet. */
static u64 g_s3_F0, g_s3_flips, g_s3_subx, g_s3_ring_hw, g_s3_perm_hw, g_s3_ord_hw, g_s3_s0_ring, g_s3_s0_perm, g_s3_s0_flip;
static volatile u32 g_s3_on; static volatile u64 g_s3_lateflip; static void s3_open0(void);   /* w46 M8 item 2 (--ngf-c5-open0) */
static void s3_install(void) {   /* ngf_c5_install */
    if (!g_ngf_s3) return;
    u32 N = g_ngf_c5_frame, K = g_ngf_c5_frames ? g_ngf_c5_frames : 1;
    const char *why = !N ? "--ngf-c5-frame N0 (where continuous execution starts)" : !g_ngf_c5_recyc ? "--ngf-c5-recycle (table slots reused after execution)" :
        g_ngf_c5_ftess ? "no --ngf-c5-frame-tess" : (u64)N < (u64)K + C5_LEAD ? "--ngf-c5-frame N0 >= --ngf-c5-frames K0 + 3 (start after the recording lead)" : 0;
    if (why) { say("  NGF S3 (--ngf-s3): needs "); say(why); say(" - off\n"); g_ngf_s3 = 0; return; }
    __atomic_store_n(&g_s3_on, 1, __ATOMIC_RELEASE);   /* F0 is fixed when recording starts (--anchor-skip may still move the window before that) */
    say("  NGF S3 (--ngf-s3, development, NOT validated): continuous NGF execution of every frame from flip "); say_dec((i64)((u64)N - K + 1));
    say(" (as configured; no final window frame; non-flip submits execute at their call)\n");
    if (!g_ngf_async) say("    (synchronous udr submission: every FLUSH waits; --ngf-async for the timeline path)\n");
    if (g_ngf_c5_open0) { if (g_ngf_only && !g_ngf_c5_ftess) s3_open0(); else say("  NGF S3 --ngf-c5-open0: needs --ngf-only (and not --ngf-c5-frame-tess) - ignored\n"); }
    if (g_ngf_mem != 1 || !g_ngf_p1cr) say("    WARNING: without --ngf-mem + --ngf-p1cr the P1c-R lifetime / budget mechanisms are off: memory is NOT bounded beyond the C5 ring\n");
}
/* w46 M8 item 2 (--ngf-c5-open0, dev, default OFF; acts only with --ngf-only --ngf-s3; w36 approved 6 Dec, ngf_c5.c hunk = ONE line in
   ngf_c5_flip). The C5 window opens its recording at a flip call (f + C5_LEAD == F0: ring create, table / nm reset) and keeps F0 >= 4, so
   in NGF-only mode the first 3 flips were never executed: their labels waited ~10 s each for the first execution. open0 opens the
   recording here, at install = before the game's first submit (the same statements as ngf_c5_flip's open block), sets the submission
   flag, and sets K = N (ngf_c5_flip: 'if (g_c5_open0) K = N') so F0 = 1: every flip from the first executes on NGF. The flip open block
   can never fire again (f + C5_LEAD == 1 is impossible for f >= 1; counted in s3_flip). */
static u64 g_s3_o0_sub, g_s3_o0_reopen; static u32 g_s3_o0_ok;
/* w46_m9_4c (coordinator 6 Dec, Q30 INVALID): ONE place that sizes the C5 ring before it exists, used by both ring paths (ngf_c5_flip's
   F0 - C5_LEAD branch and s3_open0). Q30 (m9_4b, --ngf-only --ngf-c5-open0 --ngf-mem-tier full): s3_open0 created the ring itself with the
   fixed C5_RING_BYTES and never called c5_tier_decide, so no TIER line, kept region 128 MB. w46_tier_assert: with --ngf-mem-tier, a ring
   that exists without a tier decision stops the run (exit 76) with a message, so it can never pass silently again. */
static volatile u32 g_w46_tier_said;
static void w46_size_decide(void) {
    if (g_ngf_mem_tier) { c5_tier_decide(); __atomic_store_n(&g_w46_tier_said, 1, __ATOMIC_RELEASE); }
    else if (g_ngf_mem_budget) c5_budget_decide();
}
static void w46_tier_assert(void) {
    if (!g_ngf_mem_tier || !g_c5_ring || __atomic_load_n(&g_w46_tier_said, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&g_w46_tier_said, 1, __ATOMIC_RELEASE);
    if (!g_ud_release) { say("  FATAL (w46_m9_4c): --ngf-mem-tier was given but the C5 ring was created without the tier decision (no 'w60_263 TIER' line) - stopping (exit 76)\n"); plat_exit(76); }
    say("  WARNING (w46_m9_4c): the C5 ring was created without the memory-tier decision - the run goes on with the default sizes (n287: a player start never stops on this developer check)\n");
}
static void s3_open0(void) {
    if (!g_c5_ring) { g_c5_ring = c5_new_id(); if (!g_c5_ring) { say("  NGF S3 --ngf-c5-open0: no resource id for the ring - off\n"); return; }
        w46_size_decide();   /* w46_m9_4c (Q30 INVALID): open0 never ran the w60_259 budget / w60_263 tier decision and kept the fixed 768 MB ring */
        c5_ring_create(); w47_gd_setup();   /* = ngf_c5_flip's size (= C5_RING_BYTES at the defaults) */
        UdrBufferFill bf; h_memset(&bf, 0, sizeof bf); bf.buffer = g_c5_ring; bf.bytes = C5_ALIGN; c5_emit_rec(UDR_OP_BUFFER_FILL, &bf, sizeof bf);
        if (g_ngf_c5_append) { g_c5_ctr = c5_new_id(); if (g_c5_ctr) { UdrBufferCreate cc = {g_c5_ctr, UDR_BUF_STORAGE | UDR_BUF_TRANSFER, C5_CTR_BYTES}; c5_emit_rec(UDR_OP_BUFFER_CREATE, &cc, sizeof cc);
            UdrBufferFill cf; h_memset(&cf, 0, sizeof cf); cf.buffer = g_c5_ctr; cf.bytes = C5_CTR_BYTES; c5_emit_rec(UDR_OP_BUFFER_FILL, &cf, sizeof cf); } }
        g_c5_stage = c5_new_id(); if (g_c5_stage) { UdrBufferCreate sc = {g_c5_stage, UDR_BUF_TRANSFER, C5_STAGE_BYTES}; c5_emit_rec(UDR_OP_BUFFER_CREATE, &sc, sizeof sc); } }
    g_w50_px.act = 0;   /* n216 PROGEXEC: the window reset drops any carried partial state */
    c5_lock(); g_c5_nx = g_c5_nb = g_c5_nord = g_c5_ndg = 0; g_c5_nalt = 0;
    g_c5_xseq = g_c5_bseq = g_c5_dseq = g_c5_aseq = 0; g_c5_xfl = g_c5_bfl = g_c5_dfl = g_c5_afl = 0; g_c5_fle = g_c5_ep; h_memset(g_c5_snp, 0, sizeof g_c5_snp);
    g_c5_nxlw = 0; g_c5_nwr = 0; g_w47_wfgen++; g_w50_tcgen++; g_c5_ring_used = C5_ALIGN; g_c5_perm = C5_ALIGN; nm_reset(); g_c5_vh = g_c5_vt = 0; g_c5_fep = 0; g_c5_ring_peak = 0; g_c5_eps[g_c5_ep & 63] = 0; h_memset(g_c5_dd, 0, (u64)C5_DD_N * sizeof(C5Dd)); g_c5_nbk = 0; g_c5_bktop = 0; g_c5_bkpeak = 0;
    if (g_ngf_c5_bulkmin >= 4 && g_ngf_c5_bulkmin <= 64 && !(g_ngf_c5_bulkmin & (g_ngf_c5_bulkmin - 1))) g_c5_bkmin = (u64)g_ngf_c5_bulkmin << 10; if (g_ngf_p1cr) c5_p1_reset();
    g_rf_xep = g_c5_ep; c5_unlock();   /* w60_254 R30: what ngf_c5_flip does at f + 1 == F0 */
    if (g_w47_im) w47_im_reset();   /* w47 IMMUT HOOK (one line, --ngf-c5-immut, dev, OFF): its table and pool reset with the ring */
    g_s3_o0_sub = g_submits;   /* game submits before the open (must be 0) */
    g_ngf_c5_frames = g_ngf_c5_frame;   /* K = N: F0 = 1 (s3_flip keeps both growing together) */
    __atomic_store_n(&g_c5_open0, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_c5_cap, 1, __ATOMIC_RELEASE); __atomic_store_n(&g_ngf_c5_win, 1, __ATOMIC_RELEASE); __atomic_store_n(&g_c5_sub, 1, __ATOMIC_RELEASE);
    g_s3_o0_ok = 1;
    say("  NGF S3 --ngf-c5-open0 (dev): recording opened at install (game submits so far "); say_dec((i64)g_s3_o0_sub); say("); NGF executes every flip from flip 1 (F0 = 1)\n");
}
static void s3_sample(u64 f) {
    if (g_c5_ring_used > g_s3_ring_hw) g_s3_ring_hw = g_c5_ring_used;
    if (g_c5_perm > g_s3_perm_hw) g_s3_perm_hw = g_c5_perm;
    if (g_c5_nord > g_s3_ord_hw) g_s3_ord_hw = g_c5_nord;
    if (f - g_s3_F0 == 1000) { g_s3_s0_ring = g_c5_ring_used; g_s3_s0_perm = g_c5_perm; g_s3_s0_flip = f; }
    if ((f - g_s3_F0) % 300 == 0) {
        say("  NGF S3: flip "); say_dec((i64)f); say(", executions "); say_dec((i64)(g_s3_flips + g_s3_subx)); say(", ring in use "); say_dec((i64)(g_c5_ring_used >> 10));
        say(" KB (peak "); say_dec((i64)(g_c5_ring_peak >> 10)); say(" KB), kept GPU-written "); say_dec((i64)(g_c5_perm >> 10)); say(" KB, order list "); say_dec((i64)g_c5_nord);
        say(", table full x/b "); say_dec((i64)g_c5_n[C5R_XFULL]); say("/"); say_dec((i64)g_c5_n[C5R_BFULL]); say(", stale "); say_dec((i64)g_c5_n[C5R_STALE]); say(", slot recycles "); say_dec((i64)g_c5_n[C5R_XRECY]); say("\n");
    }
}
/* ngf_c5_flip, first statement after the flip count (game thread): keep the window's last frame ahead, gate CPU-written waits */
static void s3_flip(u64 f) {
    if (!__atomic_load_n(&g_s3_on, __ATOMIC_ACQUIRE)) return;
    if (g_ngf_s4 && !__atomic_load_n(&g_s4_on, __ATOMIC_ACQUIRE) && __atomic_load_n(&g_s4.exiting, __ATOMIC_ACQUIRE)) {   /* w46_m9_4d (Q34 exit 78): a game flip
           after e5_finish began (s4_on_finish) and S4 already stopped (s4_report) is an exit artefact, not a missing prerequisite: no
           fail-fast, nothing executed for it; counted and printed (first 3 + the count) */
        u64 n = __atomic_add_fetch(&g_s3_lateflip, 1, __ATOMIC_RELAXED);
        if (n <= 3) { say("  NGF S3 (w46_m9_4d): flip "); say_dec((i64)f); say(" after the exit began (S4 completion path already stopped) - not executed, no prerequisite fail-fast; late flips so far "); say_dec((i64)n); say("\n"); }
        return; }
    if (g_ngf_only && g_ngf_s4 && !__atomic_load_n(&g_s4_on, __ATOMIC_ACQUIRE)) ngf_only_trip(NO_PREREQ, "the NGF S4 completion path is not running (--ngf-s4)");
    if (!g_s3_F0) { u32 K = g_ngf_c5_frames ? g_ngf_c5_frames : 1; u64 F0 = (u64)g_ngf_c5_frame - K + 1;
        if (f + C5_LEAD < F0) return;   /* before the recording start: the configured window start applies */
        g_s3_F0 = F0; }
    if ((u64)g_ngf_c5_frame < f + 2) { u32 d = (u32)(f + 2 - g_ngf_c5_frame); g_ngf_c5_frame += d; g_ngf_c5_frames += d; }   /* F0 = N - K + 1 unchanged */
    if (g_c5_open0 && f + C5_LEAD == (u64)g_ngf_c5_frame - g_ngf_c5_frames + 1) g_s3_o0_reopen++;   /* open0: the flip open block's condition (must stay 0) */
    if (f >= g_s3_F0) { g_s3_flips++; if (g_ngf_s4) s4_pre_exec(); s3_sample(f); }
}
/* e5_gpu.c gn_submit (a submit without a flip), after ngf_on_submit: execute what has been submitted so far, in submission order */
static void s3_submit(void) {
    if (!__atomic_load_n(&g_s3_on, __ATOMIC_ACQUIRE) || !__atomic_load_n(&g_c5_sub, __ATOMIC_ACQUIRE) || __atomic_load_n(&g_c5_cap, __ATOMIC_ACQUIRE) != 1) return;
    c5_lock(); u32 n = g_c5_nord; c5_unlock(); if (!n) return;
    if (g_ngf_s4) s4_pre_exec();
    g_c5_fin = 0; c5_execute(0); g_c5_fin = 1; g_s3_subx++;
}
static void s3_report(void) {   /* exit */
    if (!__atomic_load_n(&g_s3_on, __ATOMIC_ACQUIRE)) return;
    say("NGF S3 continuous execution (--ngf-s3, dev): from flip "); say_dec((i64)g_s3_F0); say(", flips executed "); say_dec((i64)g_s3_flips); say(", non-flip submit executions "); say_dec((i64)g_s3_subx);
    say("\n    high water: ring in use "); say_dec((i64)(g_s3_ring_hw >> 10)); say(" KB, kept GPU-written "); say_dec((i64)(g_s3_perm_hw >> 10)); say(" KB, order list "); say_dec((i64)g_s3_ord_hw);
    if (g_s3_s0_flip) { say("; growth since flip "); say_dec((i64)g_s3_s0_flip); say(": ring "); say_dec((i64)((i64)g_c5_ring_used - (i64)g_s3_s0_ring) / 1024); say(" KB, kept "); say_dec((i64)((i64)g_c5_perm - (i64)g_s3_s0_perm) / 1024); say(" KB"); }
    if (g_s3_o0_ok) { say("\n    --ngf-c5-open0: recording opened at install, game submits before it "); say_dec((i64)g_s3_o0_sub); say(" (must be 0), flip-open condition met afterwards "); say_dec((i64)g_s3_o0_reopen); say(" (must be 0)"); }
    if (g_w50_pex) { say("\n    n215 PROGEXEC (--ngf-c5-progexec "); say_dec((i64)g_w50_pex); say("): partial executions "); say_dec((i64)g_w50_pxn[0]); say(", records executed early "); say_dec((i64)g_w50_pxn[1]); say(", flips with one "); say_dec((i64)g_w50_pxn[2]); say(", stale states dropped "); say_dec((i64)g_w50_pxn[3]); }
    say("; table full x/b "); say_dec((i64)g_c5_n[C5R_XFULL]); say("/"); say_dec((i64)g_c5_n[C5R_BFULL]); say(" (records dropped: a validation failure for S3)\n");
    if (g_ngf_w9wb) { say("    audit w9 WAITBAR (--ngf-wait-barrier "); say_dec((i64)g_ngf_w9wb); say(g_ngf_w9wb >= 2 ? ", split" : ", count only"); say("): ordering points recorded "); say_dec((i64)g_w9_wb[0]);
        say(" (waitOnAddress "); say_dec((i64)g_w9_wb[6]); say(", fullBarrier / surfaceSync / flush / writeEvent "); say_dec((i64)g_w9_wb[7]); say("), no record slot "); say_dec((i64)g_w9_wb[5]);
        say("; executed "); say_dec((i64)g_w9_wb[1]); say(": INSIDE A PASS AFTER A STORAGE-BINDING DRAW (unordered without the split) "); say_dec((i64)g_w9_wb[2]);
        say(", inside a pass without one "); say_dec((i64)g_w9_wb[3]); say(", outside a pass "); say_dec((i64)g_w9_wb[4]); say("\n"); }
    if (g_ngf_w9wd) { say("    audit w9 WDCHK (--ngf-wd-check, count only): writeData calls "); say_dec((i64)g_w9_wd[0]); say(", into NGF GPU-written ranges at the call "); say_dec((i64)g_w9_wd[3]);
        say("; executed records READING writeData'd memory of the same / previous epoch "); say_dec((i64)g_w9_wd[1]); say(" (bindings "); say_dec((i64)g_w9_wd[2]); say("), first destinations:");
        for (u32 z = 0; z < g_w9_wdxn; z++) { say(" "); say_hex(g_w9_wdx[z]); } say("\n"); }
}
#include "ud_nflog.c"   /* w46 M8 item 2 (--ngf-flog, dev, OFF): NGF native frame log; after ngf_res.c / ngf_s4.c (reads their counters) */
