/* ud_videoout.c - native video-out module (P2 S5 / NGF_ONLY_PLAN M4). w46 4 Dec 2026: PURE MOVE of the "video out" section of
   e5_gpu.c (VoAttr, frame pacing / fps caps, do_flip, sceVideoOut*), unchanged; still #included by e5_gpu.c at the same place in
   the unity build, so the compiled program is the same. eq_fire / flip-event registration stay in e5_gpu.c for now. */
/* ---------------- video out ---------------- */
typedef struct { u32 fmt, tiling, aspect, w, h, pitch, option, r0; u64 r1; } VoAttr;
static u64 g_vo_buffers[16]; static int g_vo_nbuf; static VoAttr g_vo_attr;
/* w46 S5 step 2 (P2 S5 / NGF_ONLY_PLAN M4; --ngf-vo, dev, default OFF; class A): the NGF FRAME ID = the game's flip CALL count
   (gn_submit_flip / gn_request_flip count it before the flip is queued or executed: the frame boundary NGF uses), and the DISPLAY
   COUNT at completion (do_flip, the flip executed; with --ngf-only the NGF present). Under the option the frame-based tools (w43
   scripted input, --time-log, audio diagnostics) read ud_frame() = the frame id; off: ud_frame() = g_flips, as before. */
static int g_ngf_vo; static volatile u64 g_vo_frame_id, g_vo_shown, g_vo_lag_max;
static u64 ud_frame(void) { return g_ngf_vo ? __atomic_load_n(&g_vo_frame_id, __ATOMIC_ACQUIRE) : g_flips; }
static void vo_frame_call(void) { if (g_ngf_vo) __atomic_add_fetch(&g_vo_frame_id, 1, __ATOMIC_ACQ_REL); }
static void vo_frame_shown(void) {
    if (!g_ngf_vo) return;
    u64 sh = __atomic_add_fetch(&g_vo_shown, 1, __ATOMIC_ACQ_REL), id = __atomic_load_n(&g_vo_frame_id, __ATOMIC_ACQUIRE);
    if (id > sh && id - sh > g_vo_lag_max) g_vo_lag_max = id - sh;   /* frames called but not yet displayed (async flip queue) */
}
static void vo_frame_report(void) {
    if (!g_ngf_vo) return;
    say("  NGF frame id (--ngf-vo, S5): frame ids (flip calls) "); say_dec((i64)g_vo_frame_id); say(", displayed (flips completed) "); say_dec((i64)g_vo_shown);
    say(", g_flips "); say_dec((i64)g_flips); say(", most frames called ahead of the display "); say_dec((i64)g_vo_lag_max); say("\n");
}
static int g_vo_rate;                       /* 0 = 60 Hz, 1 = 30 Hz, 2 = 20 Hz */
static u64 g_fps_after_flip; static int g_fps_after_val;
/* w14_speed (unattended speed tests; all off by default): more --fps-after FLIP:N and --fps-after-ms MS:N (time since the first
   flip); --uncapped-max N: with no frame-rate limit, at most N frames a second (default 240 = the physics step's floor; 0 = none);
   --exit-ms MS: end the run MS after the first flip; --shots-ms A,B,..: screenshots at these times since the first flip
   (the flip and its exact time are logged); --time-log: see e3_loader.c */
static u64 g_fpsa_at[16]; static int g_fpsa_val[16]; static u8 g_fpsa_ms[16], g_fpsa_done[16]; static int g_nfpsa;
static int g_opt_uncapped_max = 240;   /* w14_speed final: on by default (physics / cloth step floor is 1/240 s: above 240 fps they ran fps/240 x real time - 6.8x on the ~1630 fps splash screens); --uncapped-max 0 = none */ static u64 g_opt_exit_ms, g_shotms[64]; static int g_nshotms, g_shotms_next; static u64 g_flip1_tick;
static void tl_flip(void);   /* --fps-after FLIP:N (t192, unattended runs): the frame-rate limit becomes N (0 = none) at that flip - menus at the usual rate, the scene under test at another */
static int g_opt_fps;                       /* --fps N: frame-rate cap instead of the rate the game asks for (60); --fps 0 = no cap (-1) */
static u64 g_vo_flip_count, g_vo_tsc_last, g_vo_t0; static i64 g_vo_flip_arg; static int g_vo_cur = -1;
static u64 g_next_flip_tick, g_frame_tick;
static void e5_finish(const char *why);
#include "ud_vofin.h"   /* w46_m9_3: frame-limit exit handed off the S4 completion thread */

static void update_window_text(void) {
    if (!g_opt_window) return;
    if (!g_dev_mode) { g_win.nlines = 0; return; }   /* the player sees only the game */
    static char tmp[8][128];
    Sb s;
    s = (Sb){tmp[0], 0, 128}; sb_s(&s, "Until Dawn - native Windows run (E6: own GCN -> Vulkan renderer)");
    s = (Sb){tmp[1], 0, 128}; sb_s(&s, "flips "); sb_d(&s, (i64)g_flips); sb_s(&s, "   submits "); sb_d(&s, (i64)g_submits);
    s = (Sb){tmp[2], 0, 128}; sb_s(&s, "last frame: draws "); sb_d(&s, g_flips ? g_frames[(g_flips - 1) % MAX_FRAMES].draws : 0);
    sb_s(&s, ", dispatches "); sb_d(&s, g_flips ? g_frames[(g_flips - 1) % MAX_FRAMES].dispatches : 0);
    s = (Sb){tmp[3], 0, 128}; sb_s(&s, "unique shaders seen: "); sb_d(&s, g_nshaders); sb_s(&s, "   game threads: "); sb_d(&s, g_nthreads);
    s = (Sb){tmp[4], 0, 128}; sb_s(&s, "(close this window to stop)");
    for (int i = 0; i < 5; i++) mem_copy(g_win.lines[i], tmp[i], 128);
    g_win.nlines = 5;
}

/* t145b: an address as eboot+X / prx+X when it is in one of the game's modules */
static void fp_say_addr(u64 a) {
    if (a >= (u64)g_eboot.base && a < (u64)g_eboot.base + g_eboot.size) { say("eboot+"); say_hex(a - (u64)g_eboot.base); }
    else if (g_prx.base && a >= (u64)g_prx.base && a < (u64)g_prx.base + g_prx.size) { say("prx+"); say_hex(a - (u64)g_prx.base); }
    else say_hex(a);
}
/* (t186 --vb-watch hardware write watchpoints: removed, v0.6.0 P5 / audit X5) */
/* (t145-t151 trap diagnostics --fp-trap, --fp-trap-full, --rsqrt-trap, --prop-probe, --ik-probe: removed, v0.6.0) */
/* t147: libm calls that returned NaN from non-NaN arguments (e3_hle.c mnan_note) */
static void mnan_report(int all) {
    int n = __atomic_load_n(&g_nmnan, __ATOMIC_ACQUIRE);
    for (int i = all ? 0 : g_mnan_printed; i < n; i++) { MNan *m = &g_mnan[i]; u64 ab, bb; mem_copy(&ab, &m->a, 8); mem_copy(&bb, &m->b, 8);
        say("    (t147) libm NaN: "); say(m->fn); say(" from "); fp_say_addr(m->ret); say(", arguments (double bits) "); say_hex(ab); say(" "); say_hex(bb);
        say(", first at flip "); say_dec((i64)m->frame); if (all) { say(", count "); say_dec(m->n); } say("\n"); }
    if (!all) g_mnan_printed = n;
    if (all) { say("    (t147) libm calls:"); for (int k = 0; k < 33; k++) if (g_mcalls[k]) { say(" "); say(g_mfnames[k]); say(" "); say_dec((i64)g_mcalls[k]); } say("\n"); }
}
/* w46 M5 item 3 (P2 S5, P2_DESIGN 2.7; --ngf-s5-pace, dev, default OFF): do_flip = vo_pace (display-rate pacing + the flip-call
   diagnostics: --fps-after, timed shots, --exit-ms, --stall, long frames) then do_flip_at (display count, frame log, flip status, flip
   events, frame limit) - the same statements in the same order as before the split. Under --ngf-s4 the flip completes on NGF's completion
   thread; with --ngf-s5-pace the pacing runs at the game's flip CALL (game thread, gn_submit_flip / gn_request_flip) and the completion
   thread runs do_flip_at only, so a paced flip never holds back the labels of later GPU work. */
#include "ud_pace.h"
#include "ud_hrwait.h"   /* w46 M7 item 3 (--pace-hrtimer, dev, OFF): high-resolution waitable timer for the pacer wait */
static u32 g_whide_a, g_whide_b; static int g_whide_icon = -1, g_whide_done;   /* w46 M8 (--win-hide-flips A:B, dev, OFF): test aid - the game minimises its own window at flip A and restores it at flip B (ShowWindowAsync, looked up at run time); hidden / power-throttled pacing tests (Q14) */
static void vo_whide_flip(u64 fl) {
#ifdef _WIN32
    static int (WINAPI *swa)(void *, int); static int (WINAPI *ici)(void *); static int looked;
    if (!looked) { looked = 1; void *u = GetModuleHandleA("user32.dll"); if (u) { swa = (int (WINAPI *)(void *, int))GetProcAddress(u, "ShowWindowAsync"); ici = (int (WINAPI *)(void *))GetProcAddress(u, "IsIconic"); } }
    void *h = g_win.hwnd;
    if (fl == g_whide_a || fl == g_whide_b) { int show = fl == g_whide_a ? 6 /* SW_MINIMIZE */ : 9 /* SW_RESTORE */; int ok = h && swa ? swa(h, show) >= 0 : 0;
        say("  --win-hide-flips (dev): window "); say(show == 6 ? "MINIMISE" : "RESTORE"); say(" requested at flip "); say_dec((i64)fl); say(ok ? "\n" : " - NO WINDOW / ShowWindowAsync missing\n"); if (show == 9) g_whide_done = 1; }
    if (fl == g_whide_a + 60 && h && ici) g_whide_icon = ici(h) ? 1 : 0;   /* the OS applied it (checked 60 flips later) */
#else
    (void)fl;
#endif
}
static void vo_whide_say(void) { if (!g_whide_a) return; say("  --win-hide-flips (dev): minimised flips "); say_dec((i64)g_whide_a); say(" - "); say_dec((i64)g_whide_b); say(", iconic 60 flips after "); say(g_whide_icon < 0 ? "not checked" : g_whide_icon ? "yes" : "NO"); say(g_whide_done ? ", restored\n" : ", NOT restored (run ended first)\n"); }
static volatile u64 g_nfl_sub_t, g_nfl_c5f_t;   /* w46_m9 (--ngf-flog only): ticks in NGF submit handling (ngf_on_submit) / C5 flip execution (ngf_c5_flip) on game threads */
static u32 g_ngf_rtdump;   /* w46_m9_3 T16 (--ngf-rtdump N | list | A:B:S, dev, OFF): number of frames to dump (ngf_rtdump.c) */
static int g_ngf_flog; static void nfl_flip(u64 flip, u64 dt_ticks, u64 now); static void nfl_report(void);   /* w46 M8 item 2 (--ngf-flog, dev, OFF): NGF native frame log, ud_nflog.c */
static int g_pace_hr; enum { UD_HRW_MARGIN_US = 500 };   /* wake 0.5 ms before the deadline, then yield to it as before (M7 host matrix: 250 / 500 / 1000 equal within noise) */
static int g_ngf_s5_pace; static u64 g_s5_paced, g_s5_pace_ticks;
/* w46 M5 item 4 (audit D2 / N2; --ngf-vo-ev, dev, default OFF): flip events registered and fired by video out itself (ud_vo_ev.h), not
   through e5_gpu.c's event table shared with E6's EOP path. vo_eq_fire = the native kernel event queue (e4_threads.c), same statements
   as e5_gpu.c eq_fire (tests\vo_ev_static.py checks the bodies are identical). */
#include "ud_vo_ev.h"
static int g_ngf_vo_ev; static UdVoEvs g_vo_evs;
/* w46 M6 item 4 (audit N2 / D2; --ngf-vo-native, dev, default OFF, honoured only with --ngf-only, resolved in vo_open before the first
   flip): the flip completion (do_flip_at) runs without E6 state - video out's own lock instead of e5_gpu.c's g_gpu_lock (the E6
   renderer's lock), and none of: E6 replay capture (rc_on_flip, reads the constant-engine RAM copy g_ce_ram), E6 GPU frame dumps
   (frame_end / frame_begin, e6_state.c), E6 renderer statistics (vkr_perf_window / vkr_ab_flip / prep_counts), E6 replay state
   (g_rp_running). Every other statement is the same, in the same order (tests\vo_native_static.py). No PM4 or register write anywhere. */
static int g_ngf_vo_native; static PMutex g_vo_lock; static u64 g_vo_native_flips;
static void vo_eq_fire(u64 qh, u64 ident, short filter, i64 data) {
    PSEq *q = (PSEq *)qh; if (!q) return;
    pm_lock(&q->m);
    EqReg *r = eq_find(q, ident, filter, 0);
    if (r) { r->triggered = 1; r->data = data; pc_broadcast(&q->c); }
    pm_unlock(&q->m);
}
static u64 vo_pace(void) {
    /* pace like a 60/30/20 Hz display */
    if (g_fps_after_flip && g_flips == g_fps_after_flip) { g_opt_fps = g_fps_after_val; say("  frame-rate limit from flip "); say_dec((i64)g_flips); say(": "); if (g_opt_fps > 0) say_dec(g_opt_fps); else say("none"); say(" (--fps-after)\n"); }
    if (g_nfpsa || g_opt_exit_ms || g_nshotms) {   /* w14_speed */
        u64 ms_ = g_flip1_tick ? (plat_ticks() - g_flip1_tick) * 1000 / plat_ticks_per_sec() : 0;
        for (int i = 0; i < g_nfpsa; i++) if (!g_fpsa_done[i] && (g_fpsa_ms[i] ? (g_flip1_tick && ms_ >= g_fpsa_at[i]) : g_flips >= g_fpsa_at[i])) {
            g_fpsa_done[i] = 1; g_opt_fps = g_fpsa_val[i]; say("  frame-rate limit from flip "); say_dec((i64)g_flips); say(" ("); say_dec((i64)ms_); say(" ms): ");
            if (g_opt_fps > 0) say_dec(g_opt_fps); else say("none"); say(" (w14_speed --fps-after / --fps-after-ms)\n"); }
        while (g_flip1_tick && g_shotms_next < g_nshotms && ms_ >= g_shotms[g_shotms_next]) {
            if (g_nshot_more < 64) g_shot_more[g_nshot_more++] = g_flips + 1;   /* (the flip count is raised before the present) */
            say("  timed screenshot (w14_speed): "); say_dec((i64)g_shotms[g_shotms_next]); say(" ms wanted, flip "); say_dec((i64)g_flips + 1); say(" at "); say_dec((i64)ms_); say(" ms\n"); g_shotms_next++; }
        if (g_opt_exit_ms && g_flip1_tick && ms_ >= g_opt_exit_ms) g_opt_frames = (int)g_flips + 1;   /* ends at this flip (below) */
    }
    u64 hz = g_opt_fps > 0 ? (u64)g_opt_fps : g_opt_fps < 0 ? (u64)(g_opt_uncapped_max > 0 ? g_opt_uncapped_max : 0) : (u64)(g_vo_rate == 1 ? 30 : g_vo_rate == 2 ? 20 : 60);
    u64 f = plat_ticks_per_sec(), interval = hz ? f / hz : 0;
    u64 now = plat_ticks();
    if (g_stall_ms && g_flips == g_stall_at) {   /* --stall FLIP:MS - freeze the game's main thread here (diagnostic) */
        say("  diagnostic stall: main thread frozen for "); say_dec(g_stall_ms); say(" ms at flip "); say_dec((i64)g_flips); say("\n");
        plat_sleep_ms(g_stall_ms); now = plat_ticks(); g_next_flip_tick = now;
    }
    if (g_hi_ms && g_flips >= g_hi_from && g_flips <= g_hi_to && (g_flips - g_hi_from) % g_hi_every == 0) { plat_sleep_ms(g_hi_ms); now = plat_ticks(); g_hi_n++; }   /* w3_cloth test: a long frame */
    if (ud_pace_target(g_next_flip_tick, interval, now)) {   /* sleep to ~1 ms before the deadline, then yield until it (Sleep granularity is 1 ms at best) */
        u64 ms = (g_next_flip_tick - now) * 1000 / f, tp0_ = now;
        if (g_pace_hr && g_hrw_state > 0) { u64 us = (g_next_flip_tick - now) * 1000000 / f; if (us > UD_HRW_MARGIN_US) WAITING("flip: display-rate pacing (high-resolution timer)", ud_hrwait_us(us - UD_HRW_MARGIN_US)); }   /* w46 M7 item 3 */
        else if (ms > 1) WAITING("flip: display-rate pacing", plat_sleep_ms((u32)(ms - 1)));
        while ((now = plat_ticks()) < g_next_flip_tick) pt_yield();
        g_t_pace += now - tp0_;
    }
    g_next_flip_tick = ud_pace_advance(g_next_flip_tick, interval, now);
    return now;
}
static void vo_hrwait_say(void) {   /* w46 M7 item 3: exit line (only with the option) */
    if (!g_pace_hr) return;
    say("  pacer high-resolution timer (--pace-hrtimer, dev): "); say(g_hrw_state > 0 ? "available" : "NOT available (Sleep path kept)"); say(", timer waits "); say_dec((i64)g_hrw_waits);
    say(" ("); say_dec((i64)(g_hrw_wait_us / 1000)); say(" ms), errors "); say_dec((i64)g_hrw_errs); say(", timers created "); say_dec((i64)g_hrw_creates); say("\n");
}
static void rtrb_flip_snap(u64 flip);   /* ngf_rtrb.c (w50 X1) */
static void do_flip_at(int idx, i64 arg, u64 now) {
    u64 f = plat_ticks_per_sec();
    int vn = g_ngf_vo_native;   /* M6 item 4 (--ngf-vo-native): 0 = the old statements */
    if (vn) { pm_lock(&g_vo_lock); g_vo_native_flips++; } else gpu_lock();
    if (g_opt_flog) flog_flip(g_flips + 1, now - g_frame_tick, now);   /* w31_perf --frame-log */
    if (g_ngf_flog) nfl_flip(g_flips + 1, now - g_frame_tick, now);   /* w46 M8 item 2 (--ngf-flog, dev) */
    g_cur.ms = (u32)((now - g_frame_tick) * 1000 / f); g_frame_tick = now;
    g_frames[g_flips % MAX_FRAMES] = g_cur; h_memset(&g_cur, 0, sizeof g_cur);
    if (!vn) { frame_end(); frame_begin(g_flips + 2); }   /* E6 GPU frame dumps (--dump) */
    g_flips++; g_plat_frame = g_flips;
    vo_frame_shown();   /* w46 S5 step 2 (--ngf-vo, dev) */
    g_w50_tl_flip = g_flips; w50_ev(9, g_flips, 0); if (g_w50_opw) udr_opprof_on = g_w50_tl_b && g_flips >= g_w50_tl_a && g_flips <= g_w50_tl_b; if (g_w50_tl_b) { w50_ev(15, g_w50_c5b[0], g_w50_c5b[1]); w50_ev(16, g_w50_irb[16], g_w50_irb[17]); unsigned long long o_ = 0; for (int i_ = 0; i_ < 64; i_++) if (i_ != 16 && i_ != 17) o_ += g_w50_irb[i_]; w50_ev(17, o_, g_w50_c5b[2]); w50_ev(18, g_w50_bws[0], g_w50_bws[4]); w50_ev(19, g_w50_bws[5], g_w50_bws[1] + g_w50_bws[2] + g_w50_bws[3] + g_w50_bws[6] + g_w50_bws[7]); }
    if (g_w50_ys_from && !g_w50_ys && g_flips >= (g_w50_ys_from & ~(1ull << 63))) g_w50_ys = 1;   /* w50 --ngf-yield-sites FLIP */
    rtrb_flip_snap(g_flips);   /* w50 X1 (dev, only with --ngf-rt-readback): what the CPU sees of the read-back targets at this flip */
    if (g_whide_a) vo_whide_flip(g_flips);   /* w46 M8 (--win-hide-flips, dev) */
    if (g_mnan_printed != g_nmnan) mnan_report(0);   /* t147 */
    if (g_feas_attr | g_feas_up | g_feas_m2 | g_feas_sample | g_feas_tex | g_feas_rtpool) feas_flip();   /* w36_feas */
    if (g_ngf_shadow) ngf_flip();   /* v0.6.0 NGF shadow (dev) */
    if (g_ngf_res) ngf_res_flip();   /* v0.6.0 M-C C2 NGF resources (dev) */
    if (g_ngf_shaders) ngf_shader_flip();   /* v0.6.0 M-C C3 NGF shaders / pipelines (dev) */
    /* v0.6.0 C5: the frame boundary is the game's flip CALL (gn_submit_flip / gn_request_flip), not this (possibly asynchronous) flip */
    g_vo_flip_count++; g_vo_cur = idx; g_vo_flip_arg = arg; g_vo_tsc_last = game_tsc();
    if (vn) pm_unlock(&g_vo_lock); else pm_unlock(&g_gpu_lock);
    if (!vn) { gpu_lock(); rc_on_flip(idx, idx >= 0 && idx < g_vo_nbuf ? g_vo_buffers[idx] : 0, g_ce_ram); pm_unlock(&g_gpu_lock); }   /* (not with --ngf-vo-native) E6 replay capture: end / start at the frame boundary */
    if (idx >= 0 && idx < g_vo_nbuf) { g_win.pixels = (const u8 *)g_vo_buffers[idx]; g_win.w = g_vo_attr.w; g_win.h = g_vo_attr.h; g_win.pitch = g_vo_attr.pitch ? g_vo_attr.pitch : g_vo_attr.w;
                                       if (!g_ngf_only) WAITING("renderer: present", vkr_flip(g_vo_buffers[idx], g_vo_attr.w, g_vo_attr.h)); }   /* w46 M9: --ngf-only: NGF presents (ngf_c5.c) */
    if (g_flips == 1) { prof_start(); hp_start(); g_flip1_tick = plat_ticks(); }
    tl_flip();   /* w14_speed --time-log */
    if (g_flips == 1) { say("\n>>> FIRST FLIP: frame 1 submitted to the display (buffer "); say_dec(idx); say(") on thread \""); say(cur_thread_name()); say("\"\n"); }
    {   /* frame rate: wall-clock time of the last 60 flips, and the slowest single frame among them */
        static u64 t60; static u32 worst; u64 tf = plat_ticks_per_sec();
        u32 ms = g_frames[(g_flips - 1) % MAX_FRAMES].ms; if (ms > worst) worst = ms;
        if (g_flips % 60 == 0) {
            u64 now2 = plat_ticks();
            say("    flips "); say_dec((i64)g_flips); say(", submits "); say_dec((i64)g_submits); say(", draws so far "); say_dec((i64)g_draws); say(", shaders "); say_dec(g_nshaders);
            if (t60) { u64 fps10 = (u64)60 * 10 * tf / (now2 - t60 ? now2 - t60 : 1); say(", fps "); say_dec((i64)(fps10 / 10)); say("."); say_dec((i64)(fps10 % 10)); say(" (slowest frame "); say_dec(worst); say(" ms)"); }
            if (!vn && g_prep_rec_on && !g_rp_running) { char l[300]; Sb t = {l, 0, sizeof l}; sb_s(&t, "; "); prep_counts(&t); say(l); }   /* t163 */
            say("\n");
            if (!vn && t60 && !g_rp_running) vkr_perf_window(g_flips, now2 - t60, g_draws);
            if (!vn && !g_rp_running) vkr_ab_flip(g_flips);   /* t183 --ab-period */
            if (g_flips % 600 == 0 && (vn || !g_rp_running)) { if (hk_start()) __atomic_store_n(&g_hk_mem, 1, __ATOMIC_RELEASE); else mem_report("every 10 s"); }   /* t192: on the helper thread */
            t60 = now2; worst = 0;
        }
    }
    update_window_text();
    if (g_ngf_vo_ev) ud_vo_ev_fire_all(&g_vo_evs, ud_vo_ev_data(arg, g_vo_flip_count), vo_eq_fire);   /* M5 item 4: video out's own registry */
    else for (int i = 0; i < g_nflip_evs; i++) eq_fire(g_flip_evs[i].eq, g_flip_evs[i].ident, g_flip_evs[i].filter, (arg << 16) | (i64)((g_vo_flip_count & 0xF) << 12));
    if ((int)g_flips >= g_opt_frames) vofin_call(e5_finish, "frame limit reached");   /* w46_m9_3: = e5_finish here except on the S4 completion thread (ud_vofin.h) */
}
static void do_flip(int idx, i64 arg) { u64 now = vo_pace(); do_flip_at(idx, arg, now); }
/* --ngf-s5-pace: the game thread paces at its flip call (counted); the S4 completion thread completes the flip without pacing */
static void vo_pace_call(void) { u64 t0 = plat_ticks(); vo_pace(); g_s5_paced++; g_s5_pace_ticks += plat_ticks() - t0; }
static void do_flip_nopace(int idx, i64 arg) { do_flip_at(idx, arg, plat_ticks()); }

static SYSV int vo_open(int user, int bus, int index, void *param) {
    TRACE("sceVideoOutOpen", user, bus, index); (void)param;
    say("\n>>> sceVideoOutOpen: display opened (E4's end point)\n");
#ifdef UD_NO_E6   /* w50 N1: production build - E6 is not compiled in; NGF is the only renderer (g_ngf_only fixed on at start) */
    if (!g_ngf_only) { say("  FATAL: production build without NGF-only (internal error)\n"); plat_exit(78); }
#endif
    g_vo_t0 = plat_ticks();
    if (g_ngf_vo_native) { if (g_ngf_only) { pm_init(&g_vo_lock); say("  ngf: DEV --ngf-vo-native: the flip completes without E6's GPU lock, replay capture, frame dumps and renderer statistics\n"); }   /* M6 item 4 */
                           else { g_ngf_vo_native = 0; say("  ngf: --ngf-vo-native ignored (needs --ngf-only)\n"); } }
    if (g_ngf_cq_native && !g_ngf_only) say("  ngf: --ngf-cq-native ignored (needs --ngf-only)\n");   /* M6 item 4 */
    if (g_opt_window && g_ngf_only) { ngf_only_start(); if (!g_win.hwnd) plat_window_open(); plat_pad_start(); }   /* w46 M9 (--ngf-only, dev): no E6 renderer / pipeline preparation */
    else if (g_opt_window) { plat_window_open(); vkr_init(); plat_pad_start(); { u64 tp0_ = plat_ticks(); g_timeout_hold = 1; prep_run(); g_timeout_hold = 0; g_prep_ms_total = (plat_ticks() - tp0_) * 1000 / plat_ticks_per_sec(); } }   /* w6_fast: --timeout-play, and the time-out line says how long it took */   /* controllers: STATUS 49; t159: shader preparation, before the game's first screen */
    update_window_text();
    return 1;
}
static SYSV int vo_close(int h) { (void)h; return 0; }
static SYSV void vo_set_attr(VoAttr *a, u32 fmt, u32 tiling, u32 aspect, u32 w, u32 h, u32 pitch) {
    TRACE("sceVideoOutSetBufferAttribute", fmt, tiling, w);
    h_memset(a, 0, sizeof *a);
    a->fmt = fmt; a->tiling = tiling; a->aspect = aspect; a->w = w; a->h = h; a->pitch = pitch;
}
static SYSV int vo_register(int h, int start, void *const *addrs, int num, const VoAttr *a) {
    TRACE("sceVideoOutRegisterBuffers", start, num, a ? a->w : 0); (void)h;
    if (a) g_vo_attr = *a;
    for (int i = 0; i < num && start + i < 16; i++) g_vo_buffers[start + i] = (u64)addrs[i];
    if (start + num > g_vo_nbuf) g_vo_nbuf = start + num;
    say("    display buffers: "); say_dec(num); say(" x "); say_dec(g_vo_attr.w); say("x"); say_dec(g_vo_attr.h);
    say(" pitch "); say_dec(g_vo_attr.pitch); say(" format "); say_hex(g_vo_attr.fmt); say(g_vo_attr.tiling ? " linear\n" : " tiled\n");
    return 0;
}
static SYSV int vo_set_flip_rate(int h, int rate) {
    TRACE("sceVideoOutSetFlipRate", h, rate, 0);
    if (rate != g_vo_rate) { say("    display flip rate set to "); say_dec(rate == 1 ? 30 : rate == 2 ? 20 : 60); say(" Hz (game request "); say_dec(rate); say(") at flip "); say_dec((i64)g_flips); say("\n"); }
    g_vo_rate = rate; return 0;
}
static SYSV int vo_add_flip_event(u64 eq, int h, void *udata) {
    TRACE("sceVideoOutAddFlipEvent", eq, h, udata);
    if (g_ngf_vo_ev) ud_vo_ev_add(&g_vo_evs, eq, 6, -13);   /* M5 item 4 (--ngf-vo-ev) */
    else if (g_nflip_evs < 16) { g_flip_evs[g_nflip_evs].eq = eq; g_flip_evs[g_nflip_evs].ident = 6; g_flip_evs[g_nflip_evs].filter = -13; g_nflip_evs++; }
    return eq_add(eq, 6, -13, udata, 0, 0);
}
typedef struct { u64 count, process_time, tsc; i64 flip_arg; u64 submit_tsc, r0; i32 gc_queue_num, flip_pending_num, current_buffer; u32 r1; } VoFlipStatus;
static SYSV int vo_get_flip_status(int h, VoFlipStatus *st) {
    TRACE("sceVideoOutGetFlipStatus", h, st, 0);
    h_memset(st, 0, sizeof *st);
    st->count = g_vo_flip_count; st->tsc = g_vo_tsc_last; st->submit_tsc = g_vo_tsc_last;
    st->process_time = (plat_ticks() - g_vo_t0) * 1000000ull / plat_ticks_per_sec();
    st->flip_arg = g_vo_flip_arg; st->current_buffer = g_vo_cur; st->flip_pending_num = 0; st->gc_queue_num = 0;
    return 0;
}
typedef struct { u64 count, process_time, tsc, r0; u8 flags, pad[7]; } VoVblankStatus;
static SYSV int vo_get_vblank_status(int h, VoVblankStatus *st) {
    TRACE("sceVideoOutGetVblankStatus", h, st, 0);
    h_memset(st, 0, sizeof *st);
    u64 us = (plat_ticks() - g_vo_t0) * 1000000ull / plat_ticks_per_sec();
    st->count = us * 60 / 1000000; st->process_time = us; st->tsc = game_tsc();   /* the game's 60 Hz timing contract (rulings X2 / S2): display rate is reported by GetResolutionStatus, not here */
    return 0;
}
typedef struct { u32 full_w, full_h, pane_w, pane_h; u64 refresh; float inches; u16 flags, r0; u32 r1[3]; } VoResStatus;
/* w50 N1 (audit S2, ruled 30 Nov: report the ACTUAL PC display): the monitor the game window is on - its size and its current refresh
   rate (Windows EnumDisplaySettings). The API's refresh field has a code for 59.94 Hz (3); any other rate is reported as 0 (no code;
   not guessed). Game TIMING is kept separately (vblank status below stays the game's 60 Hz timing contract, ruling X2 / S2). */
static int vo_disp_hz(void) {
#ifdef _WIN32
    static int hz = -1; if (hz >= 0) return hz; hz = 0;
    void *u = GetModuleHandleA("user32.dll"); int (WINAPI *eds)(const char *, u32, void *) = u ? (int (WINAPI *)(const char *, u32, void *))GetProcAddress(u, "EnumDisplaySettingsA") : 0;
    u8 dm[156]; h_memset(dm, 0, sizeof dm); *(u16 *)(dm + 36) = (u16)sizeof dm;   /* DEVMODEA: dmSize at 36, dmDisplayFrequency at 120 */
    const char *dev = (g_disp.mon >= 0 && g_disp.mon < g_nmon && g_mon[g_disp.mon].name[0]) ? g_mon[g_disp.mon].name : 0;
    if (eds && eds(dev, 0xFFFFFFFFu /* ENUM_CURRENT_SETTINGS */, dm)) hz = (int)*(u32 *)(dm + 120);
    return hz;
#else
    return 0;
#endif
}
static SYSV int vo_get_res_status(int h, VoResStatus *st) {
    TRACE("sceVideoOutGetResolutionStatus", h, st, 0);
    h_memset(st, 0, sizeof *st);
    u32 w = 1920, ht = 1080;
    if (g_nmon > 0) { int mi = (g_disp.mon >= 0 && g_disp.mon < g_nmon) ? g_disp.mon : 0; if (g_mon[mi].w > 0 && g_mon[mi].ht > 0) { w = (u32)g_mon[mi].w; ht = (u32)g_mon[mi].ht; } }
    int hz = vo_disp_hz();
    st->full_w = w; st->full_h = ht; st->pane_w = w; st->pane_h = ht; st->refresh = (hz >= 59 && hz <= 61) ? 3 /* 59.94 / 60 Hz */ : 0; st->inches = 0.0f;
    { static int said; if (!said) { said = 1; say("  video out (w50 N1, native display report): "); say_dec(w); say("x"); say_dec(ht); say(" at "); say_dec(hz); say(" Hz (API refresh code "); say_dec((i64)st->refresh); say(")\n"); } }
    return 0;
}
static SYSV int vo_ok(void) { return 0; }

