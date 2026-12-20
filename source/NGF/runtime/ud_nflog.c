/* ud_nflog.c - w46 M8 item 2: NGF NATIVE FRAME LOG (--ngf-flog, development, default OFF). CLASS A (native; replaces the E6
   columns of w31_perf's --frame-log when E6 is gone - audit D3 "frame-log counters", N4; w46 NGF-only ladder commitment 5).
   Included at the end of ngf_s3.c (after ngf_res.c / ngf_s4.c: reads their counters, changes none of them). Called from
   ud_videoout.c do_flip_at (the flip path, every flip) and e5_finish (exit line + last records).
   Measurement only: nothing in the frame path changes; when the option is off, the only executed statement is the flag test.
   Sources (all native, all already counted elsewhere; read with atomic loads, never written here):
     dt         flip path tick delta (the same as w31_perf's dt)
     fcpu       QueryThreadCycleTime of the flip thread (looked up at run time), converted at the TSC rate measured over the run
     ngfcpu     ngf_res g_nr_t_cpu (NGF resource / recording work on game threads)
     back       ngf_res g_nr_t_back (NGF backend thread: execute + GPU wait)
     gpu / gpun udr_marker_done + udr_marker_gpu_ns (per NGF frame, udr timestamp queries; any thread)
     pres       udr_present_cpu_ns (CPU in udr's present path; atomic counter, w46 M8)
     s4lat      S4 core lat_sum / lat_n deltas (submit -> label write, S4 completion thread)
   Files: Logs\captures\ngf_frametimes.csv (one line per flip; core columns in ud_nflog_core.h), ngf_memlog.csv (one line per
   second: t_ms, flip, commit MB, working set MB, RAM free MB). Written on the flip thread every 64 flips (one WriteFile of
   <= ~9 KB); its cost is the next record's logw column. Exit line: p50 / p95 / p99 / max per metric, CPU and GPU separately,
   hitches > 33 / > 50 / > 100 ms. Records are kept for the whole run (no ring to overflow: written every 64 flips). */
#include "ud_nflog_core.h"
#ifdef _WIN32
__declspec(dllimport) void *WINAPI GetCurrentThread(void);
#endif
enum { NFL_BATCH = 64, NFL_X_N = 9 };
static NflStats g_nflg; static NflRec g_nfl_b[NFL_BATCH]; static u32 g_nfl_nb; static void *g_nfl_f, *g_nfl_mf;
static int g_nfl_init, g_nfl_dead, g_nfl_said_vk; static volatile int g_nfl_busy;
static u64 g_nfl_t1, g_nfl_tsc1, g_nfl_l_cyc, g_nfl_l_ncpu, g_nfl_l_back, g_nfl_l_pres, g_nfl_l_lsum, g_nfl_l_ln, g_nfl_logw, g_nfl_logw_all, g_nfl_lmem, g_nfl_first;
static u32 g_nfl_l_mk;
static u64 g_nfl_l2[NFL_X_N];   /* w46_m9: previous values of the appended columns (nfl_x_read order) */
static u64 nfl_thr_cyc(void) {
#ifdef _WIN32
    static int (WINAPI *qtct)(void *, u64 *); static int looked;
    if (!looked) { looked = 1; void *k = GetModuleHandleA("kernel32.dll"); if (k) qtct = (int (WINAPI *)(void *, u64 *))GetProcAddress(k, "QueryThreadCycleTime"); }
    u64 c = 0; return qtct && qtct(GetCurrentThread(), &c) ? c : 0;
#else
    return 0;
#endif
}
/* w46_m9: the appended sources, read in one place (atomic loads): 0 rec ticks, 1 sub ticks, 2 c5f ticks, 3 presents asked, 4 shown,
   5 acquire ns, 6 S4 hold ticks (ended), 7 S4 waitOnAddress ticks, 8 S4 flip-wait ticks */
static void nfl_x_read(u64 *x, UdrCtx *vk, int s4) {
    x[0] = __atomic_load_n(&g_ngf_ticks, __ATOMIC_RELAXED); x[1] = __atomic_load_n(&g_nfl_sub_t, __ATOMIC_RELAXED); x[2] = __atomic_load_n(&g_nfl_c5f_t, __ATOMIC_RELAXED);
    x[3] = x[4] = x[5] = 0; if (vk) { udr_u64 a, b, c; udr_present_counts(vk, &a, &b, &c); x[3] = a; x[4] = b; x[5] = c; }
    x[6] = s4 ? __atomic_load_n(&g_s4.t_wb_stall, __ATOMIC_RELAXED) : 0; x[7] = s4 ? __atomic_load_n(&g_s4.t_wait, __ATOMIC_RELAXED) : 0;
    x[8] = s4 ? __atomic_load_n(&g_s4.t_flip_wait, __ATOMIC_RELAXED) : 0;
}
static UdrCtx *nfl_vk(void) { return __atomic_load_n(&g_nr_vk, __ATOMIC_ACQUIRE); }
/* w46_m9_3 (coordinator 6 Dec, T14 / T15 localisation): PER-FLIP COUNTER LOG under --ngf-flog. Every flip, each counter of the groups
   below is read (atomic load, never written here) and every NON-ZERO change since the previous flip is one row of
   captures\ngf_flipcnt.csv "flip,id,delta"; ngf_flipcnt_names.csv maps id -> group, name (the exit-report wording). Sources: the C5
   reasons table (draws skipped / not recorded by reason, dyntex not made, R12 pool busy, ...), tessellation and geometry-shader
   tables, descriptor-resolution skips, GPU texel copies with an unresolved destination, udr backend error records. */
typedef struct { const char *grp; const char *const *nm; volatile u64 *v; u32 n; } NflCg;
enum { NFL_CG_MAX = 16, NFL_CBUF = 1 << 16 };
static u32 nfl_cnt_groups(NflCg *g);   /* the game: below; the host test (NFL_HOST_TEST): its own stub groups */
#ifndef NFL_HOST_TEST
static const char *const k_nfl_s_dcc[1] = {"draws skipped: answer not a pipeline"}, *const k_nfl_s_dcp[1] = {"draws skipped: pipeline not ready"};
static const char *const k_nfl_s_cpu[1] = {"GPU texel copies: destination not resolved"}, *const k_nfl_s_cpn[1] = {"GPU texel copies: destination never registered"};
static const char *const k_nfl_s_err[1] = {"udr backend error records"};
static u32 nfl_cnt_groups(NflCg *g) {
    u32 n = 0;
    g[n++] = (NflCg){"c5", g_c5_rn, g_c5_n, C5R_N}; g[n++] = (NflCg){"c5-tess", g_c5_tnm, g_c5_tn, C5T_N}; g[n++] = (NflCg){"c5-gs", g_c5_gnm, g_c5_gn, C5G_N};
    g[n++] = (NflCg){"desc", k_nfl_s_dcc, (volatile u64 *)&g_nsh_dc_skip_cls, 1}; g[n++] = (NflCg){"desc", k_nfl_s_dcp, (volatile u64 *)&g_nsh_dc_skip_pipe, 1};
    g[n++] = (NflCg){"res", k_nfl_s_cpu, (volatile u64 *)&g_nr_cp_unres, 1}; g[n++] = (NflCg){"res", k_nfl_s_cpn, (volatile u64 *)&g_nr_cp_unres_cls[0], 1};
    g[n++] = (NflCg){"res", k_nfl_s_err, (volatile u64 *)&g_nr_back_errs, 1};
    return n;
}
#endif
static NflCg g_nfl_cg[NFL_CG_MAX]; static u32 g_nfl_ncg, g_nfl_ncnt; static u64 *g_nfl_cprev; static void *g_nfl_cf; static char *g_nfl_cbuf; static u32 g_nfl_cn;
static u64 g_nfl_crows; static int g_nfl_cdead;
static void nfl_cnt_flush(void) {
    if (!g_nfl_cn || g_nfl_cdead) return;
    if (!g_nfl_cf) { g_nfl_cf = cap_open("ngf_flipcnt.csv"); void *nf = cap_open("ngf_flipcnt_names.csv");
        if (!g_nfl_cf || !nf) { say("  NGF frame log (--ngf-flog): cannot create captures\\ngf_flipcnt.csv - per-flip counters off\n"); g_nfl_cdead = 1; if (nf) plat_close(nf); return; }
        const char *h = "flip,id,delta\n"; plat_write_bin(g_nfl_cf, h, (u64)str_len(h)); h = "id,group,name\n"; plat_write_bin(nf, h, (u64)str_len(h));
        u32 id = 0; for (u32 k = 0; k < g_nfl_ncg; k++) for (u32 i = 0; i < g_nfl_cg[k].n; i++, id++) { char l[400]; Sb t = {l, 0, sizeof l};
            sb_d(&t, id); sb_s(&t, ","); sb_s(&t, g_nfl_cg[k].grp); sb_s(&t, ",\""); sb_s(&t, g_nfl_cg[k].nm[i] ? g_nfl_cg[k].nm[i] : "?"); sb_s(&t, "\"\n"); plat_write_bin(nf, l, (u64)t.n); }
        plat_close(nf); }
    plat_write_bin(g_nfl_cf, g_nfl_cbuf, (u64)g_nfl_cn); g_nfl_cn = 0;
}
static void nfl_cnt_init(void) {   /* first logged flip: groups, baseline values, row buffer (a failure only turns this part off) */
    g_nfl_ncg = nfl_cnt_groups(g_nfl_cg); g_nfl_ncnt = 0; for (u32 k = 0; k < g_nfl_ncg; k++) g_nfl_ncnt += g_nfl_cg[k].n;
    g_nfl_cprev = (u64 *)plat_alloc_rw((u64)(g_nfl_ncnt ? g_nfl_ncnt : 1) * 8); g_nfl_cbuf = (char *)plat_alloc_rw(NFL_CBUF);
    if (!g_nfl_cprev || !g_nfl_cbuf) { g_nfl_cdead = 1; say("  NGF frame log (--ngf-flog): no memory for the per-flip counters - that part off\n"); return; }
    u32 id = 0; for (u32 k = 0; k < g_nfl_ncg; k++) for (u32 i = 0; i < g_nfl_cg[k].n; i++) g_nfl_cprev[id++] = __atomic_load_n(&g_nfl_cg[k].v[i], __ATOMIC_RELAXED);
}
static void nfl_cnt_flip(u64 flip) {
    if (g_nfl_cdead) return;
    u32 id = 0;
    for (u32 k = 0; k < g_nfl_ncg; k++) for (u32 i = 0; i < g_nfl_cg[k].n; i++, id++) {
        u64 x = __atomic_load_n(&g_nfl_cg[k].v[i], __ATOMIC_RELAXED), d = x - g_nfl_cprev[id]; if (!d) continue;
        g_nfl_cprev[id] = x; g_nfl_crows++;
        if (g_nfl_cn > NFL_CBUF - 64) nfl_cnt_flush();
        if (g_nfl_cdead) return;
        Sb t = {g_nfl_cbuf + g_nfl_cn, 0, 64}; sb_d(&t, (i64)flip); sb_s(&t, ","); sb_d(&t, id); sb_s(&t, ","); sb_d(&t, (i64)d); sb_s(&t, "\n"); g_nfl_cn += (u32)t.n; }
}
static void nfl_write_batch(void) {   /* flip thread or exit (g_nfl_busy held) */
    if (!g_nfl_nb) return;
    if (!g_nfl_f) { g_nfl_f = cap_open("ngf_frametimes.csv"); g_nfl_mf = cap_open("ngf_memlog.csv");
        if (g_nfl_f) plat_write_bin(g_nfl_f, k_nfl_cols, (u64)str_len(k_nfl_cols));
        if (g_nfl_mf) { const char *h = "t_ms,flip,commit_mb,ws_mb,ram_free_mb\n"; plat_write_bin(g_nfl_mf, h, (u64)str_len(h)); }
        if (!g_nfl_f) { say("  NGF frame log (--ngf-flog): cannot create captures\\ngf_frametimes.csv - off\n"); g_nfl_dead = 1; g_nfl_nb = 0; return; } }
    static char buf[NFL_BATCH * 256]; int n = 0;
    for (u32 i = 0; i < g_nfl_nb; i++) n += nfl_fmt(&g_nfl_b[i], buf + n, (int)sizeof buf - n);
    plat_write_bin(g_nfl_f, buf, (u64)n); g_nfl_nb = 0;
}
static void nfl_mem_line(u64 now, u64 flip) {
    if (!g_nfl_mf) return;
    PlatProcMem pm; int ok = plat_proc_mem(&pm); u64 f = plat_ticks_per_sec(); if (!f) f = 1;
    char l[160]; Sb t = {l, 0, sizeof l};
    sb_d(&t, (i64)((now - g_nfl_t1) * 1000 / f)); sb_s(&t, ","); sb_d(&t, (i64)flip); sb_s(&t, ",");
    sb_d(&t, ok ? (i64)(pm.priv >> 20) : -1); sb_s(&t, ","); sb_d(&t, ok ? (i64)(pm.ws >> 20) : -1); sb_s(&t, ","); sb_d(&t, ok ? (i64)(pm.sys_avail >> 20) : -1); sb_s(&t, "\n");
    plat_write_bin(g_nfl_mf, l, (u64)t.n);
}
/* ud_videoout.c do_flip_at, before g_frame_tick moves (dt_ticks = since the previous flip) */
static void nfl_flip(u64 flip, u64 dt_ticks, u64 now) {
    if (g_nfl_dead || __atomic_load_n(&g_finishing, __ATOMIC_ACQUIRE)) return;
    if (__atomic_exchange_n(&g_nfl_busy, 1, __ATOMIC_ACQ_REL)) return;   /* (the exit drain owns it) */
    u64 f = plat_ticks_per_sec(); if (!f) f = 1;
    u64 cyc = nfl_thr_cyc(), tsc = __builtin_ia32_rdtsc();
    u64 ncpu = __atomic_load_n(&g_nr_t_cpu, __ATOMIC_RELAXED), back = __atomic_load_n(&g_nr_t_back, __ATOMIC_RELAXED);
    UdrCtx *vk = nfl_vk(); u64 pres = vk ? udr_present_cpu_ns(vk) : 0;
    int s4 = __atomic_load_n(&g_s4_on, __ATOMIC_ACQUIRE); u64 lsum = s4 ? __atomic_load_n(&g_s4.lat_sum, __ATOMIC_RELAXED) : 0, ln = s4 ? __atomic_load_n(&g_s4.lat_n, __ATOMIC_RELAXED) : 0;
    if (!g_nfl_init) {
        u32 *mem = (u32 *)plat_alloc_rw((u64)NFL_NM * NFL_HB * sizeof(u32));
        if (!mem) { say("  NGF frame log (--ngf-flog): no memory for the histograms - off\n"); g_nfl_dead = 1; __atomic_store_n(&g_nfl_busy, 0, __ATOMIC_RELEASE); return; }
        nfl_init(&g_nflg, mem); g_nfl_init = 1; g_nfl_t1 = now; g_nfl_tsc1 = tsc; g_nfl_first = flip; g_nfl_lmem = now; g_nfl_said_vk = vk != 0;
        g_nfl_l_cyc = cyc; g_nfl_l_ncpu = ncpu; g_nfl_l_back = back; g_nfl_l_pres = pres; g_nfl_l_lsum = lsum; g_nfl_l_ln = ln; g_nfl_l_mk = vk ? udr_marker_done(vk) : 0; nfl_x_read(g_nfl_l2, vk, s4); nfl_cnt_init();
        say("  NGF frame log (--ngf-flog, dev): first flip "); say_dec((i64)flip); say(vk ? ", NGF device present\n" : ", NO NGF device yet (gpu / pres columns -1 until it exists)\n");
        __atomic_store_n(&g_nfl_busy, 0, __ATOMIC_RELEASE); return;
    }
#define NFL_GPU_LAG 32   /* w46_m9_3: tags a GPU time may trail udr_marker_done (async slot retirement; mk_gns ring is 256) */
#define NUS(t) ((u32)((t) * 1000000ull / f))
    NflRec r; u32 *v = r.v;
    v[0] = (u32)flip; v[1] = (u32)((now - g_nfl_t1) * 1000 / f); v[2] = NUS(dt_ticks);
    { u64 dtk = now - g_nfl_t1, dts = tsc - g_nfl_tsc1; double cpu = dtk && dts ? (double)dts * (double)f / (double)dtk / 1e6 : 0;   /* TSC cycles per us, over the run */
      v[3] = cyc && g_nfl_l_cyc && cpu > 100 ? (u32)((double)(cyc - g_nfl_l_cyc) / cpu) : NFL_NA; }
    v[4] = NUS(ncpu - g_nfl_l_ncpu); v[5] = NUS(back - g_nfl_l_back);
    v[6] = NFL_NA; v[7] = 0;
    if (vk) {
        if (!g_nfl_said_vk && !g_nfl_l_mk) { g_nfl_said_vk = 1; g_nfl_l_mk = udr_marker_done(vk); }
        u32 d = udr_marker_done(vk), a = g_nfl_l_mk; u64 sum = 0; u32 got = 0, miss = 0;
        if ((int)(d - a) > 256) { g_nflg.gpu_lost += (u32)(d - a) - 256; a = d - 256; }
        /* w46_m9_3: with --ngf-async the timeline marks a tag done (udr_marker_done) BEFORE its slot is retired and its GPU time published
           (mk_gns); Q27 lost 174 / 180 flips to that race. A tag not published yet is retried at the next flip (counted on the flip it
           resolves on), and counted as missing only once it is NFL_GPU_LAG tags behind the done tag; -1 (no timestamps) is missing. */
        u32 t = a + 1;
        for (; (int)(d - t) >= 0; t++) { udr_u64 ns = 0; int k = udr_marker_gpu_ns(vk, t, &ns);
            if (k == 1) { sum += ns; got++; nfl_add(&g_nflg, NFM_GPU, ns / 1000); }
            else if (k == 0 && (int)(d - t) < NFL_GPU_LAG) break;
            else miss++; }
        g_nflg.gpu_missing += miss; g_nfl_l_mk = t - 1;
        v[6] = got ? (u32)(sum / 1000) : NFL_NA; v[7] = got;   /* w46_m9_3: -1 when no tag resolved on this flip (deferred or missing) */
        v[8] = (u32)((pres - g_nfl_l_pres) / 1000);   /* pres is ns */
    } else v[8] = NFL_NA;
    v[9] = s4 && ln > g_nfl_l_ln ? NUS((lsum - g_nfl_l_lsum) / (ln - g_nfl_l_ln)) : NFL_NA;
    v[10] = (u32)g_nfl_logw;
    { u64 x[NFL_X_N]; nfl_x_read(x, vk, s4); u64 *l = g_nfl_l2;   /* w46_m9: appended columns (us unless counts) */
      v[11] = NUS(x[0] - l[0]); v[12] = NUS(x[1] - l[1]); v[13] = NUS(x[2] - l[2]);
      if (vk && l[3] <= x[3]) { v[14] = (u32)(x[3] - l[3]); v[15] = (u32)(x[4] - l[4]); v[16] = (u32)((x[5] - l[5]) / 1000); } else v[14] = v[15] = v[16] = NFL_NA;   /* (no device: -1; the first flip with a device counts everything since it appeared) */
      if (s4) { u64 o = __atomic_load_n(&g_s4.t_wb_open, __ATOMIC_ACQUIRE);
          v[17] = NUS(x[6] - l[6]); v[18] = o && now > o ? (u32)((now - o) * 1000 / f) : 0; v[19] = NUS(x[7] - l[7]); v[20] = NUS(x[8] - l[8]); }
      else v[17] = v[18] = v[19] = v[20] = NFL_NA;
      for (int k = 0; k < NFL_X_N; k++) l[k] = x[k]; }
#undef NUS
    nfl_account(&g_nflg, &r);
    g_nfl_l_cyc = cyc; g_nfl_l_ncpu = ncpu; g_nfl_l_back = back; g_nfl_l_pres = pres; g_nfl_l_lsum = lsum; g_nfl_l_ln = ln;
    nfl_cnt_flip(flip);   /* w46_m9_3 */
    g_nfl_b[g_nfl_nb++] = r;
    if (g_nfl_nb == NFL_BATCH) { u64 w0 = plat_ticks(); nfl_write_batch(); nfl_cnt_flush(); if (now - g_nfl_lmem >= f) { g_nfl_lmem = now; nfl_mem_line(now, flip); }
        g_nfl_logw = (plat_ticks() - w0) * 1000000ull / f; g_nfl_logw_all += g_nfl_logw; }
    else g_nfl_logw = 0;
    __atomic_store_n(&g_nfl_busy, 0, __ATOMIC_RELEASE);
}
static void nfl_say_m(const char *name, int m) {
    say(name); say(" p50 / p95 / p99 / max "); say_dec((i64)nfl_pct(&g_nflg, m, 500)); say(" / "); say_dec((i64)nfl_pct(&g_nflg, m, 950)); say(" / ");
    say_dec((i64)nfl_pct(&g_nflg, m, 990)); say(" / "); say_dec((i64)g_nflg.max[m]); say(" us (n "); say_dec((i64)g_nflg.n[m]); say(")");
}
/* e5_finish (exit line + last records); flips after g_finishing are not logged */
static void nfl_report(void) {
    if (!g_ngf_flog) return;
    for (int i = 0; i < 2000 && __atomic_exchange_n(&g_nfl_busy, 1, __ATOMIC_ACQ_REL); i++) plat_sleep_ms(1);
    if (!g_nfl_init) { say("  NGF frame log (--ngf-flog, dev): no flip logged\n"); return; }
    if (!g_nfl_dead) { nfl_write_batch(); nfl_mem_line(plat_ticks(), g_nfl_first + g_nflg.recs); }
    if (!g_nfl_dead) nfl_cnt_flush();
    if (g_nfl_cf) { plat_close(g_nfl_cf); g_nfl_cf = 0; }
    if (g_nfl_f) { plat_close(g_nfl_f); g_nfl_f = 0; } if (g_nfl_mf) { plat_close(g_nfl_mf); g_nfl_mf = 0; }
    say("  NGF frame log (--ngf-flog, dev): flips logged "); say_dec((i64)g_nflg.recs); say(" from flip "); say_dec((i64)g_nfl_first + 1);
    say("; hitches > 33 / > 50 / > 100 ms: "); say_dec((i64)g_nflg.hitch33); say(" / "); say_dec((i64)g_nflg.hitch50); say(" / "); say_dec((i64)g_nflg.hitch100);
    say("; log writes "); say_dec((i64)(g_nfl_logw_all / 1000)); say(" ms (captures\\ngf_frametimes.csv, ngf_memlog.csv)\n");
    say("    w46_m9_3 per-flip counters (captures\\ngf_flipcnt.csv + ngf_flipcnt_names.csv): counters "); say_dec((i64)g_nfl_ncnt); say(" in "); say_dec((i64)g_nfl_ncg);
    say(" groups, rows (non-zero changes) "); say_dec((i64)g_nfl_crows); say(g_nfl_cdead ? " - OFF (no memory / file)\n" : "\n");
    say("    frame interval:"); nfl_say_m(" dt", NFM_DT); say("\n");
    say("    CPU:"); nfl_say_m(" flip thread", NFM_FCPU); nfl_say_m("; NGF game-thread work", NFM_NGFCPU); nfl_say_m("; NGF backend (execute + GPU wait)", NFM_BACK);
    nfl_say_m("; present", NFM_PRES); say("\n");
    say("    GPU (udr timestamps, per NGF frame):"); nfl_say_m("", NFM_GPU); say(", frames without GPU time "); say_dec((i64)g_nflg.gpu_missing); say(", skipped (> 256 behind) "); say_dec((i64)g_nflg.gpu_lost); say("\n");
    if (g_nflg.n[NFM_S4LAT]) { say("    S4 submit -> label write (frame means):"); nfl_say_m("", NFM_S4LAT); say("\n"); }
    {   /* w46_m9: NGF-only measurement (present rate, acquire, NGF CPU on game threads, S4 host waits) */
        u64 x[NFL_X_N]; UdrCtx *vk = nfl_vk(); int s4 = __atomic_load_n(&g_s4_on, __ATOMIC_ACQUIRE); nfl_x_read(x, vk, s4);
        u64 f = plat_ticks_per_sec(); if (!f) f = 1; u64 run_ms = g_nflg.recs ? (plat_ticks() - g_nfl_t1) * 1000 / f : 0;
        say("    w46_m9 NGF CPU on game threads (rec + sub + c5f):"); nfl_say_m("", NFM_NGFGT); say("; totals rec "); say_dec((i64)(x[0] * 1000 / f));
        say(" ms, sub "); say_dec((i64)(x[1] * 1000 / f)); say(" ms, c5f "); say_dec((i64)(x[2] * 1000 / f)); say(" ms\n");
        say("    w46_m9 present (udr P3): asked "); say_dec((i64)x[3]); say(", shown "); say_dec((i64)x[4]); say(" in "); say_dec((i64)run_ms); say(" ms = ");
        say_dec(run_ms ? (i64)(x[4] * 10000 / run_ms) : 0); say(" shown per 10 s; acquire wait total "); say_dec((i64)(x[5] / 1000000)); say(" ms,"); nfl_say_m(" per flip", NFM_AQW); say("\n");
        if (s4) { say("    w46_m9 S4 host waits: label holds for write-back total "); say_dec((i64)(x[6] * 1000 / f)); say(" ms,"); nfl_say_m(" per flip", NFM_S4HOLD);
            say("; waitOnAddress "); say_dec((i64)(x[7] * 1000 / f)); say(" ms; flip call on frames in flight "); say_dec((i64)(x[8] * 1000 / f)); say(" ms,"); nfl_say_m(" per flip", NFM_FWAIT); say("\n"); }
    }
    g_nfl_dead = 1; __atomic_store_n(&g_nfl_busy, 0, __ATOMIC_RELEASE);
}
