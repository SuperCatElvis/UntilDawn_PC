/* e5_gpu.c - E5: video output, the imported Gnm driver functions, PM4 command-buffer capture and a
 * minimal "fake GPU" that performs only the memory writes and events the CPU side waits for.
 * Nothing is rendered: the goal is to measure what the game asks the GPU to do.
 * Included by e3_hle.c after e4_threads.c. Every function called by game code uses the System V ABI. */

/* ---------------- options ---------------- */
static void plat_pad_start(void);   /* e5_system.c / e5_input_win.h */
static void libc_tables_init(void);
static PMutex g_gpu_lock;
static u64 g_t_lockw;
static void gpu_lock(void) { if (pm_trylock(&g_gpu_lock)) { u64 t0l_ = plat_ticks(); WAITING("GPU lock (held by the renderer)", pm_lock(&g_gpu_lock)); g_t_lockw += plat_ticks() - t0l_; } }
static void where(u64 a);
static void prof_start(void);
static int g_fibers_created; static u64 g_fiber_runs, g_audio_buffers_total, g_audio_dev_buffers, g_audio_peak;   /* counters owned by e5_fiber.c / e5_audio.c */
static int g_opt_frames = 600;      /* stop after this many flips */
static int g_opt_dump = -1;         /* raw dumps of the first N submits (default: 6 in play, 0 in replays; --dump N) */
static int g_opt_window = 1;
static void hp_start(void); static void hp_report(void);   /* t190 hitch profiler (below) */
static int g_opt_profile;         /* --profile: sample where every game thread spends its time during the menu frames;
                                     --profile-play: the same over consecutive windows of 1800 flips, a report after each */
static u64 g_prof_lo = 1800, g_prof_len = 1100; static void wts_prof_snap(void); static void wts_prof_say(void);   /* n205 WTSPROF */
static const char *g_cap_dir = "e5_capture";

/* ---------------- small string builder ---------------- */
typedef struct { char *b; int n, cap; } Sb;
static void sb_s(Sb *s, const char *t) { while (*t && s->n < s->cap - 1) s->b[s->n++] = *t++; s->b[s->n] = 0; }
static void sb_d(Sb *s, i64 v) { char b[24]; fmt_dec(b, v); sb_s(s, b); }
static void sb_x(Sb *s, u64 v) { char b[20]; fmt_hex(b, v); sb_s(s, b); }
static void sb_pad(Sb *s, int col) { while (s->n < col && s->n < s->cap - 1) s->b[s->n++] = ' '; s->b[s->n] = 0; }

static void *cap_open(const char *name) {
    char p[512]; Sb s = {p, 0, sizeof p}; sb_s(&s, g_cap_dir); sb_s(&s, "/"); sb_s(&s, name);
    return plat_open_write(p);
}

/* ---------------- statistics ---------------- */
static u64 g_op_n[256], g_op_dw[256];
static u64 g_t0_packets, g_t2_packets, g_bad_streams;
static u8 g_reg_ctx[0x400], g_reg_sh[0x400], g_reg_cfg[0x1000], g_reg_ucfg[0x4000];
static u64 g_stall_at; static u32 g_stall_ms; static u64 g_prep_ms_total;   /* w6_fast */
static u64 g_hi_from, g_hi_to, g_hi_every = 1; static u32 g_hi_ms; static u64 g_hi_n;   /* w3_cloth test: --hitch-inject FROM:TO:MS:EVERY */
static int g_rwd_secs = 120; static volatile u64 g_rwd_prog;   /* t156: replay watchdog (--replay-watchdog S, 0 = off) */
static u64 g_submits, g_flips, g_dcb_bytes, g_ccb_bytes, g_ib_follow, g_ib_bad;
static u64 g_draws, g_dispatches, g_label_writes, g_label_skipped, g_eop_irqs, g_dingdongs, g_compute_dw;
#include "ngf_only.c"   /* w46 M9 (--ngf-only, dev, default OFF; NOT run in the game until P1c-R): E6-off switch, fail-fast + R4 proof */
#include "ngf_s0.c"   /* w46_1 (P2 S0, --ngf-s0, dev, default off): sync-point inventory */
static u64 g_hle_calls[32];
static const char *g_hle_names[32] = {"?", "SetVsShader", "SetPsShader", "SetCsShader", "SetEsShader", "SetGsShader", "SetHsShader",
    "SetLsShader", "UpdateVsShader", "UpdatePsShader", "UpdateHsShader", "UpdateGsShader", "SetEmbeddedVsShader",
    "SetEmbeddedPsShader", "InsertWaitFlipDone", "InsertSetMarker", "InsertSetColorMarker", "InsertPushMarker",
    "InsertPushColorMarker", "InsertPopMarker", "DrawInitDefaultHardwareState200", "DispatchInitDefaultHardwareState"};
#define HLE_TAG 0x21454C48u   /* "HLE!" */

/* per-frame numbers (a frame ends at a flip) */
#define MAX_FRAMES 8192
typedef struct { u32 submits, draws, dispatches, packets, dwords, ms; } FrameStat;
static FrameStat g_frames[MAX_FRAMES];
static FrameStat g_cur;

/* shaders: unique programs by GPU address */
static const char *g_stage_names[8] = {"PS", "VS", "GS", "ES", "HS", "LS", "CS", "??"};
typedef struct { u64 addr; u32 size, uses; u8 stage, dumped; } ShaderRec;
#define MAX_SHADERS 16384
static ShaderRec g_shaders[MAX_SHADERS];
static int g_nshaders;
static u64 g_shader_bytes;
static u32 g_embedded_uses[2][8];

/* debug markers (render pass names) */
typedef struct { char s[64]; u32 n; } MarkerRec;
static MarkerRec g_markers[1024];
static int g_nmarkers;

static u32 shader_size(u64 addr) {
    /* PS4 shaders are followed by a ShaderBinaryInfo block that starts with "OrbShdr" */
    if (!mem_ok(addr, 4)) return 0;
    const u8 *p = (const u8 *)addr;
    for (u32 off = 0; off < 0x100000; off += 4) {
        if (!mem_ok(addr + off, 8)) return off;
        if (p[off] == 'O' && p[off + 1] == 'r' && p[off + 2] == 'b' && p[off + 3] == 'S' && p[off + 4] == 'h' && p[off + 5] == 'd' && p[off + 6] == 'r') return off;
    }
    /* fallback: first s_endpgm */
    for (u32 off = 0; off < 0x100000; off += 4) if (*(const u32 *)(p + off) == 0xBF810000u) return off + 4;
    return 0;
}
/* t107b: shader records by address (the linear search ran for every shader-address register write: ~10,000 per frame
   over 4,500 records by Hannah's scene, 5% of the renderer thread). Callers hold the GPU lock. */
enum { NS_N = 32768 };
static u64 g_ns_addr[NS_N]; static u32 g_ns_rec[NS_N];
/* t107g: the shader and marker bookkeeping has its own lock: the game's job threads call the Set*Shader / marker functions
   while building command buffers, and waited on the GPU lock for as long as the renderer held it (a whole submit) */
static PMutex g_note_lock; static int g_note_lock_init;
static void note_lock(void) { if (!g_note_lock_init) { g_note_lock_init = 1; pm_init(&g_note_lock); } pm_lock(&g_note_lock); }
static void note_unlock(void) { pm_unlock(&g_note_lock); }
/* t192: housekeeping off the game's and the renderer's threads. (1) Developer mode saves every new shader to a file;
   that was CreateFile + WriteFile + CloseHandle on the game thread that set the shader, under the note lock - a level's
   first frame meets ~1,000 new shaders: frames of 1-3.5 s (the longest hitches of every developer-mode session, STATUS
   242). The bytes are now copied and queued; a helper thread writes the files. (2) The 10-second memory report's detail
   pass (every sixth: it walks all game memory for zero pages, ~100 ms) ran on the renderer thread; now on the helper. */
enum { HK_N = 8192 };
typedef struct { char nm[96]; void *p; u32 n; } HkJob;
static HkJob g_hk[HK_N]; static volatile u32 g_hk_w, g_hk_r; static volatile int g_hk_started, g_hk_mem, g_hk_busy; static u64 g_hk_dropped, g_hk_written, g_hk_bytes;
static PMutex g_hk_lock;
static void mem_report(const char *why);
static void flog_drain(int final);   /* w31_perf --frame-log (e6_framelog.c) */
static void hk_write(const HkJob *j) { void *f = cap_open(j->nm); if (f) { plat_write_bin(f, j->p, j->n); plat_close(f); g_hk_written++; g_hk_bytes += j->n; } free(j->p); }
static void hk_drain(void) {
    for (;;) { HkJob j; int have = 0;
        pm_lock(&g_hk_lock); if (g_hk_r != g_hk_w) { j = g_hk[g_hk_r % HK_N]; g_hk_r++; have = 1; } pm_unlock(&g_hk_lock);
        if (!have) break; hk_write(&j); }
}
#ifdef _WIN32
static u32 __stdcall hk_thread(void *arg) {
    (void)arg;
    for (;;) { plat_sleep_ms(15);
        __atomic_store_n(&g_hk_busy, 1, __ATOMIC_RELEASE); hk_drain(); if (!NOE6_ON) flog_drain(0);   /* (w50 N1: no E6 frame log in production) */
        if (__atomic_exchange_n(&g_hk_mem, 0, __ATOMIC_ACQ_REL)) { say_cap_begin(); mem_report("every 10 s"); say_cap_end(); }
        __atomic_store_n(&g_hk_busy, 0, __ATOMIC_RELEASE); }
    return 0;
}
#endif
static int hk_start(void) {
    if (g_hk_started) return g_hk_started > 0;
    pm_init(&g_hk_lock);
#ifdef _WIN32
    g_hk_started = CreateThread(0, 1u << 20, (void *)hk_thread, 0, 0, 0) ? 1 : -1;
#else
    g_hk_started = -1;
#endif
    return g_hk_started > 0;
}
/* called with the note lock held (one producer at a time) */
static int hk_queue_file(const char *nm, const void *p, u32 n) {
    if (!hk_start() || g_hk_w - g_hk_r >= HK_N) { g_hk_dropped += g_hk_started > 0; return 0; }
    void *c = malloc(n); if (!c) return 0;
    h_memcpy(c, p, n);
    pm_lock(&g_hk_lock); HkJob *j = &g_hk[g_hk_w % HK_N]; int k = 0; for (; nm[k] && k < 95; k++) j->nm[k] = nm[k]; j->nm[k] = 0; j->p = c; j->n = n; g_hk_w++; pm_unlock(&g_hk_lock);
    return 1;
}
static void hk_finish(void) {   /* at exit: what is still queued is written now */
    if (g_hk_started <= 0) return;
    for (int i = 0; i < 400 && __atomic_load_n(&g_hk_busy, __ATOMIC_ACQUIRE); i++) plat_sleep_ms(5);
    hk_drain();
    if (g_hk_written || g_hk_dropped) { say("  shader files written by the helper thread (t192): "); say_dec((i64)g_hk_written); say(" ("); say_dec((i64)(g_hk_bytes >> 10)); say(" KB), not queued (queue full) "); say_dec((i64)g_hk_dropped); say("\n"); }
}
static void note_shader(u64 addr, int stage) {
    if (!addr) return;
    u32 h = (u32)((addr >> 8) * 0x9E3779B97F4A7C15ull >> 49) & (NS_N - 1), slot = 0xFFFFFFFFu;
    for (int k = 0; k < NS_N; k++, h = (h + 1) & (NS_N - 1)) {
        if (g_ns_addr[h] == addr) { g_shaders[g_ns_rec[h]].uses++; return; }
        if (!g_ns_addr[h]) { slot = h; break; } }
    if (g_nshaders >= MAX_SHADERS) return;
    if (slot != 0xFFFFFFFFu) { g_ns_addr[slot] = addr; g_ns_rec[slot] = (u32)g_nshaders; }
    ShaderRec *r = &g_shaders[g_nshaders++];
    r->addr = addr; r->stage = (u8)stage; r->uses = 1; r->size = shader_size(addr);
    g_shader_bytes += r->size;
    if (g_dev_mode && r->size && r->size < 0x100000) {
        char nm[96]; Sb s = {nm, 0, sizeof nm};
        sb_s(&s, "shaders/"); sb_s(&s, g_stage_names[stage]); sb_s(&s, "_"); sb_d(&s, g_nshaders - 1); sb_s(&s, ".bin");
        if (hk_queue_file(nm, (const void *)addr, (u32)r->size + 64)) r->dumped = 1;   /* t192: written by the helper thread */
        else if (g_hk_started < 0) { void *f = cap_open(nm); if (f) { plat_write_bin(f, (const void *)addr, r->size + 64); plat_close(f); r->dumped = 1; } }
    }
}
static int stage_of_sh_reg(u32 r) {
    switch (r) { case 0x008: return 0; case 0x048: return 1; case 0x088: return 2; case 0x0C8: return 3;
                 case 0x108: return 4; case 0x148: return 5; case 0x20C: return 6; }
    return -1;
}
static void note_marker(const char *str) {
    if (!str) return;
    char t[64]; int i = 0; for (; str[i] && i < 63; i++) t[i] = str[i]; t[i] = 0;
    for (int k = 0; k < g_nmarkers; k++) if (str_eq(g_markers[k].s, t)) { g_markers[k].n++; return; }
    if (g_nmarkers < 1024) { mem_copy(g_markers[g_nmarkers].s, t, (u64)i + 1); g_markers[g_nmarkers].n = 1; g_nmarkers++; }
}

/* shader seen by the Set*Shader calls: the game's job threads call these ~10000 times a frame while building command
   buffers, and the renderer sees every draw's shader registers: a known shader is found without a lock; the lock is taken
   the first time a shader appears */
enum { KNOWN_N = 32768 };
static u64 g_known_addr[KNOWN_N]; static u32 g_known_rec[KNOWN_N];
static void known_shader(u64 a, int stage) {
    if (!a) return;
    u32 h = (u32)((a >> 8) * 0x9E3779B97F4A7C15ull >> 49) & (KNOWN_N - 1);
    for (int k = 0; k < 64; k++, h = (h + 1) & (KNOWN_N - 1)) {
        u64 v = __atomic_load_n(&g_known_addr[h], __ATOMIC_ACQUIRE);
        if (v == a) return;   /* t107h: no use count here any more - six job threads adding to the same counters bounced
                                 their cache lines between cores (sceGnmSetPsShader was 8% of the main thread in t107g) */
        if (!v) break;
    }
    note_lock();
    int before = g_nshaders;
    note_shader(a, stage);
    int rec = -1; { u32 hh = (u32)((a >> 8) * 0x9E3779B97F4A7C15ull >> 49) & (NS_N - 1);   /* t107b: the index note_shader keeps */
        for (int k = 0; k < NS_N; k++, hh = (hh + 1) & (NS_N - 1)) { if (g_ns_addr[hh] == a) { rec = (int)g_ns_rec[hh]; break; } if (!g_ns_addr[hh]) break; } }
    (void)before;
    if (rec >= 0) {
        u32 h2 = (u32)((a >> 8) * 0x9E3779B97F4A7C15ull >> 49) & (KNOWN_N - 1);
        for (int k = 0; k < 64; k++, h2 = (h2 + 1) & (KNOWN_N - 1)) {
            u64 v = g_known_addr[h2];
            if (v == a) break;
            if (!v) { g_known_rec[h2] = (u32)rec; __atomic_store_n(&g_known_addr[h2], a, __ATOMIC_RELEASE); break; }
        }
    }
    note_unlock();
}
static const char *pm4_name(u32 op);
static volatile u32 g_aq_tid;   /* t144: the renderer thread's id (asynchronous submits) */
static int g_opt_aq = 1; static u64 g_t_aqwait, g_t_aqidle, g_n_aq_items, g_n_aq_waits, g_n_aq_sync;   /* t107g: asynchronous submits (below) */
#ifndef UD_NO_E6   /* w36 noe6 (11 Dec 2026, experiment): -DUD_NO_E6 leaves E6 out of the exe */
#include "e6_state.c"
#else
#include "noe6_stub.c"   /* w36 noe6: generated stand-ins (state only; every E6 function body is a counted no-op) */
#endif
static int g_emb_vs;                 /* an embedded (driver built-in) VS is bound */
static u64 g_dma_l2, g_dma_skip_why[8]; static u64 g_ce_dump_bad, g_ce_writes, g_ce_dumps, g_ce_dump_dw, g_dma_ops, g_dma_bytes_cpu, g_dma_skipped, g_ce_forced, g_dma_gds, g_dma_gds_rd;
/* w25_fix (--copy-log LO-HI, hex): GPU-side copies / fills whose source or destination touches [LO, HI) are logged (first
   3000): which path ran them (CP DMA on the CPU, the compute copy / fill done by the copy engine), source, destination,
   bytes, flip - e.g. the streaming staging area (0x2244000000-0x2256000000) -> the Dr Hill book's page textures */
static u64 g_cl_lo, g_cl_hi; static volatile u32 g_cl_n;
static void cl_note(const char *kind, u64 s, u64 d, u64 n, int ok) {
    if (!g_cl_hi || !n) return;
    if (!((s < g_cl_hi && s + n > g_cl_lo) || (d < g_cl_hi && d + n > g_cl_lo))) return;
    if (__atomic_add_fetch(&g_cl_n, 1, __ATOMIC_RELAXED) > 20000) return;
    say("  copy-log (w25_fix): "); say(kind); say(" "); say_hex(s); say(" -> "); say_hex(d); say(" +"); say_dec((i64)n); say(ok ? "" : " NOT DONE"); say(" flip "); say_dec((i64)g_flips); say("\n"); }
#include "w50_xc2.c"   /* w50 XC2 (dev only): first-divergence capture writer, shared by NGF and the E6 reference */
#include "w1_diag_io.c"   /* w1 DIAG (dev only, OFF): exact full-resolution tile fingerprints / raw dumps, shared by NGF and the E6 reference */
#ifndef UD_NO_E6
#include "e6_vk.c"
#ifndef UD_NO_NATIVE   /* w38_rel: release builds (-DUD_NO_NATIVE) leave the experimental native renderer out entirely */
#include "e7_native.c"   /* our native renderer behind the same interface (--renderer native, RENDERER_PLAN 12) */
/* from here on every renderer call goes through the selection in e7_native.c */
#define vkr_init rsel_init
#define vkr_begin_submit rsel_begin_submit
#define vkr_end_submit rsel_end_submit
#define vkr_draw rsel_draw
#define vkr_dispatch rsel_dispatch
#define vkr_snap rsel_snap
#define vkr_defer rsel_defer
#define vkr_write_data rsel_write_data
#define vkr_ce_dump rsel_ce_dump
#define vkr_dma_copy rsel_dma_copy
#define vkr_dma_fill rsel_dma_fill
#define vkr_mem_filled rsel_mem_filled
#define vkr_gds_fill rsel_gds_fill
#define vkr_gds_read rsel_gds_read
#define vkr_sync_point rsel_sync_point
#define vkr_set_predication rsel_set_predication
#define vkr_occlusion_dump rsel_occlusion_dump
#define vkr_flip rsel_flip
#define vkr_report rsel_report
#define vkr_on_fatal rsel_on_fatal
#define vkr_describe_addr rsel_describe_addr
#define vkr_crash_note rsel_crash_note
#define rc_on_submit rsel_rc_on_submit
#define rc_on_flip rsel_rc_on_flip
#define rc_on_doorbell rsel_rc_on_doorbell
#define rc_replay rsel_replay
#else
static const int g_rnative = 0;   /* E6 only: every vkr_* call goes straight to e6_vk.c */
#endif
#endif   /* UD_NO_E6 */

/* ---------------- event delivery to equeues ---------------- */
typedef struct { u64 eq; u64 ident; short filter; } EvReg;
static EvReg g_flip_evs[16], g_eop_evs[16];
static int g_nflip_evs, g_neop_evs;
static void eq_fire(u64 qh, u64 ident, short filter, i64 data) {
    PSEq *q = (PSEq *)qh; if (!q) return;
    pm_lock(&q->m);
    EqReg *r = eq_find(q, ident, filter, 0);
    if (r) { r->triggered = 1; r->data = data; pc_broadcast(&q->c); }
    pm_unlock(&q->m);
}

/* ---------------- the fake GPU: memory writes the CPU waits for ---------------- */
static int vkr_write_data(u64 a, const u32 *src, u32 n);   /* e6_vk.c */
static void gpu_write(u64 addr, const void *src, u64 n) {
    if (g_ngf_sync_log) s2_e6(0, addr, src, n);   /* w46 S2 (dev): E6 fake-GPU write (labels at E6 completion) */
    if (mem_ok(addr, n)) { mem_copy((void *)addr, src, n); g_label_writes++; hw_note(addr, n, 1); }
    else { if (g_label_skipped++ < 8) { tr("    fake GPU: write to non-game address "); tr_hex(addr); tr("\n"); } }
}
/* End-of-pipe writes and interrupts mean "all earlier GPU work is done": while the Vulkan renderer has that work
   recorded or in flight they are queued behind it and applied once it has finished on the real GPU (vkr_defer). */
static void gpu_eop_irq_now(void);
static void gpu_defw_apply1(u64 addr, u64 val, u32 n, int irq) { if (n) gpu_write(addr, &val, n); if (irq) gpu_eop_irq_now(); }
static void gpu_apply_deferred(void) { vkr_end_submit(); }   /* end of a submit: the batch goes to the GPU, nothing waits */
static void gpu_write_late(u64 addr, const void *src, u32 n) { if (!vkr_defer(addr, src, n, 0)) gpu_write(addr, src, n); }
static void gpu_eop_irq(void) { if (g_feas_m2) feas_m2_ev(4, 0); if (!vkr_defer(0, 0, 0, 1)) gpu_eop_irq_now(); }
static void gpu_eop_irq_now(void) {
    g_eop_irqs++;
    for (int i = 0; i < g_neop_evs; i++) eq_fire(g_eop_evs[i].eq, g_eop_evs[i].ident, g_eop_evs[i].filter, 0);
}
static void gpu_eop_data(u64 addr, u32 data_sel, u32 lo, u32 hi) {
    if (g_feas_m2 && data_sel >= 1 && data_sel <= 4) feas_m2_ev(data_sel == 1 ? 1 : data_sel == 2 ? 2 : 3, addr);   /* w36_feas M2 */
    if (data_sel == 1) gpu_write_late(addr, &lo, 4);
    else if (data_sel == 2) { u64 v = lo | ((u64)hi << 32); gpu_write_late(addr, &v, 8); }
    else if (data_sel == 3 || data_sel == 4) { u64 v = game_tsc(); gpu_write_late(addr, &v, 8); }
}

#ifndef UD_NO_E6   /* w36 noe6 */
/* ---------------- PM4 parser ---------------- */
/* ---- constant engine (CE) and CP DMA ----
   The PS4 driver keeps descriptor tables in the constant engine's RAM (WRITE_CONST_RAM) and copies them to memory
   (DUMP_CONST_RAM) just before the draw engine (DE) needs them; INCREMENT/WAIT counters keep the two in step.
   Command buffers are first flattened into packet lists, then the CE and DE lists are interleaved by those counters. */
typedef struct { const u32 *p; u32 len; } Pk;
static Pk *g_coll; static u32 g_ncoll, g_capcoll; static int g_coll_over;
static Pk g_ce_list[1 << 19], g_de_list[1 << 21];
static u8 g_ce_ram[65536];
static u64 g_n_occl_dumps;
static int g_opt_pm4_pf; static void pm4_prefetch(const void *p, u64 bytes);   /* w5_perf (below) */
static void pm4_parse(const u32 *p, u64 ndw, int engine /*0 graphics DE, 1 constant engine, 2 compute*/, int depth) {
    if (g_ngf_only) ngf_only_trip(NO_PM4_PARSE, 0);   /* w46 M9 R4 */
    u64 i = 0;
    while (i < ndw) {
        __builtin_prefetch(p + i + 64); __builtin_prefetch(p + i + 96);   /* t107h: the command buffers were just written by the game's
            job threads on other cores; reading the packet headers was the renderer's busiest line (13% in pm4_parse) */
        u32 h = p[i], type = h >> 30;
        if (type == 3) {
            u32 cnt = (h >> 16) & 0x3FFF, op = (h >> 8) & 0xFF;
            u64 len = (u64)cnt + 2;
            if (i + len > ndw) { g_bad_streams++; return; }
            const u32 *b = p + i + 1;   /* body */
            if (g_coll && op != 0x3F && op != 0x33) {   /* collecting: remember the packet, execute later */
                if (g_ncoll < g_capcoll) { g_coll[g_ncoll].p = p + i; g_coll[g_ncoll].len = (u32)len; g_ncoll++; } else g_coll_over = 1;
                i += len; continue;
            }
            g_op_n[op]++; g_op_dw[op] += len; g_cur.packets++;
            g_pkt_pred = (int)(h & 1);   /* header bit 0: the packet obeys SET_PREDICATION */
            switch (op) {
            case 0x69: { u32 r = b[0] & 0xFFFF; for (u32 k = 0; k + 1 < len - 1 && r + k < 0x400; k++) g_reg_ctx[r + k] = 1;
                         if (engine == 0) st_set_ctx(r, b + 1, (u32)len - 2); break; }
            case 0x68: { u32 r = b[0] & 0xFFFF; for (u32 k = 0; k + 1 < len - 1 && r + k < 0x1000; k++) g_reg_cfg[r + k] = 1; break; }
            case 0x79: { u32 r = b[0] & 0xFFFF; for (u32 k = 0; k + 1 < len - 1 && r + k < 0x4000; k++) g_reg_ucfg[r + k] = 1;
                         if (engine == 0) st_set_uc(r, b + 1, (u32)len - 2); break; }
            case 0x26: g_index_base = (b[0] & ~1u) | ((u64)(b[1] & 0xFFFF) << 32); break;   /* INDEX_BASE */
            case 0x2A: g_index_type = b[0] & 3; break;                                        /* INDEX_TYPE */
            case 0x13: g_index_size = b[0]; break;                                            /* INDEX_BUFFER_SIZE */
            case 0x2F: g_num_instances = b[0] ? b[0] : 1; break;                              /* NUM_INSTANCES */
            case 0x76: {
                u32 r = b[0] & 0xFFFF, n = (u32)len - 2;
                if (engine != 1) st_set_sh(r, b + 1, n);
                if (engine == 0 && r <= SH_PGM_LO_VS && r + n > SH_PGM_LO_VS) g_emb_vs = 0;
                for (u32 k = 0; k < n && r + k < 0x400; k++) {
                    g_reg_sh[r + k] = 1;
                    int st = stage_of_sh_reg(r + k);
                    if (st >= 0) { u64 lo = b[1 + k], hi = (k + 1 < n) ? (b[2 + k] & 0xFF) : 0; known_shader((lo | (hi << 32)) << 8, st); }
                }
                break; }
            case 0x27: case 0x2D: case 0x35: case 0x24: case 0x25: case 0x2C: case 0x30: case 0x38:
                g_draws++; g_cur.draws++;
#if NGF_PM4_COMPARE
                if (depth == 0 && engine == 0 && (op == 0x27 || op == 0x2D || op == 0x35)) nc_xc_e6_drawop();   /* C4b dev: this dcb's draw ordinal (as nc_parse counts) */
#endif
                if (op == 0x2D) { st_report_draw("DRAW_INDEX_AUTO", b[0], 0); vkr_draw("DRAW_INDEX_AUTO", b[0], 0, 0); vkr_snap(g_frame_file ? g_frame_draw_no : 0); }
                else if (op == 0x27) { g_index_base = b[1] | ((u64)(b[2] & 0xFFFF) << 32); st_report_draw("DRAW_INDEX_2", b[3], 1); vkr_draw("DRAW_INDEX_2", b[3], 1, 0); vkr_snap(g_frame_file ? g_frame_draw_no : 0); }
                else if (op == 0x35) { st_report_draw("DRAW_INDEX_OFFSET_2", b[2], 1); vkr_draw("DRAW_INDEX_OFFSET_2", b[2], 1, b[1]); vkr_snap(g_frame_file ? g_frame_draw_no : 0); }
                else { st_report_draw(pm4_name(op), 0, 0); vkr_draw(pm4_name(op), 0, 0, 0); vkr_snap(g_frame_file ? g_frame_draw_no : 0); }
                break;
            case 0x15: case 0x16: g_dispatches++; g_cur.dispatches++;
                if (op == 0x15) { st_report_dispatch(b[0], b[1], b[2]); vkr_dispatch(b[0], b[1], b[2]); vkr_snap(g_frame_file ? g_frame_draw_no : 0); }
                break;
            case 0x3F: case 0x33: {           /* INDIRECT_BUFFER / INDIRECT_BUFFER_CONST */
                u64 a = (b[0] & ~3u) | ((u64)(b[1] & 0xFFFF) << 32); u64 n = b[2] & 0xFFFFF;
                if (depth < 4 && mem_ok(a, n * 4)) { g_ib_follow++; if (g_opt_pm4_pf) pm4_prefetch((const void *)a, n * 4); pm4_parse((const u32 *)a, n, op == 0x33 ? 1 : engine, depth + 1); }
                else g_ib_bad++;
                break; }
            case 0x37: {                      /* WRITE_DATA */
                u32 dst = (b[0] >> 8) & 0xF;
                if (engine != 1 && (dst == 1 || dst == 2 || dst == 5) && len > 4) {
                    u64 a = b[1] | ((u64)b[2] << 32);
                    /* in order with the draws around it (the GPU writes when the command processor gets there): draws
                       recorded before this packet must not see the new bytes, draws after it must */
                    if (g_feas_m2) feas_m2_ev(0, a);   /* w36_feas M2 */
#if NGF_PM4_COMPARE
                    s0_e6(S0_WDATA, a);   /* w46_1 S0 (dev reference) */
#endif
                    if (vkr_write_data(a, b + 3, (u32)(len - 4) * 4)) { if (g_ngf_sync_log) s2_e6(1, a, b + 3, (len - 4) * 4); } else gpu_write(a, b + 3, (len - 4) * 4);   /* w46 S2 (dev): GPU-path WRITE_DATA logged at parse */
                }
                break; }
            case 0x46: {                      /* EVENT_WRITE: occlusion counter dumps (PIXEL_PIPE_STAT_DUMP 0x39, ZPASS_DONE 0x15), cache flushes / partial flushes */
                u32 ev = b[0] & 0x3F;
                if (engine == 0 && len >= 4) { if (ev == 0x39 || ev == 0x15) { vkr_occlusion_dump((b[1] & ~7u) | ((u64)(b[2] & 0xFFFF) << 32)); g_n_occl_dumps++; if (g_feas_m2) feas_m2_ev(6, (b[1] & ~7u) | ((u64)(b[2] & 0xFFFF) << 32)); } }
                /* CS_PARTIAL_FLUSH 0x07, VS_PARTIAL_FLUSH 0x0F, PS_PARTIAL_FLUSH 0x10, CACHE_FLUSH_AND_INV_EVENT 0x16, FLUSH_AND_INV_DB_META 0x2C,
                   FLUSH_AND_INV_CB_META 0x2E, FLUSH_AND_INV_CB_PIXEL_DATA 0x31: the game wants earlier work finished / visible */
                if (engine == 0 && (ev == 0x07 || ev == 0x0F || ev == 0x10 || ev == 0x16 || ev == 0x2C || ev == 0x2E || ev == 0x31)) vkr_sync_point(1);
                break; }
            case 0x58: case 0x43:             /* ACQUIRE_MEM / SURFACE_SYNC: caches flushed / invalidated for a range before later work */
                if (engine == 0) vkr_sync_point(0);
                break;
            case 0x3C:                        /* WAIT_REG_MEM: the command processor stalls until a label holds a value - after an
                                                 EOS / EOP / RELEASE_MEM event that is "wait until earlier work has finished" */
#if NGF_PM4_COMPARE
                if (engine != 1 && len >= 4) { if (b[0] & 0x10) s0_e6(S0_WAIT, (b[1] & ~3u) | ((u64)(b[2] & 0xFFFF) << 32)); else s0_e6_regwait(); }   /* w46_1 S0 */
#endif
                if (engine != 1) { vkr_sync_point(2); spec_wait_reg_mem(); }   /* t181: the look-ahead thread waits for this point */
                break;
            case 0x20:                        /* SET_PREDICATION */
                if (engine == 0 && len >= 3) vkr_set_predication(b[0], b[1]);
                break;
            case 0x47: {                      /* EVENT_WRITE_EOP */
                if (len < 6) break;
                u64 a = (b[1] & ~3u) | ((u64)(b[2] & 0xFFFF) << 32);
#if NGF_PM4_COMPARE
                if ((b[2] >> 29) & 7) s0_e6(S0_EOP, a);   /* w46_1 S0 */
#endif
                gpu_eop_data(a, (b[2] >> 29) & 7, b[3], b[4]);
                if ((b[2] >> 24) & 3) gpu_eop_irq();
                break; }
            case 0x49: {                      /* RELEASE_MEM */
                if (len < 7) break;
                u64 a = (b[2] & ~3u) | ((u64)b[3] << 32);
#if NGF_PM4_COMPARE
                if ((b[1] >> 29) & 7) s0_e6(S0_EOP, a);   /* w46_1 S0 (RELEASE_MEM = the same API kind) */
#endif
                gpu_eop_data(a, (b[1] >> 29) & 7, b[4], b[5]);
                if ((b[1] >> 24) & 7) gpu_eop_irq();
                break; }
            case 0x48: {                      /* EVENT_WRITE_EOS */
                if (len < 5) break;
                u64 a = (b[1] & ~3u) | ((u64)(b[2] & 0xFFFF) << 32);
                if (((b[2] >> 29) & 7) == 2) { if (g_feas_m2) feas_m2_ev(5, a);
#if NGF_PM4_COMPARE
                    s0_e6(S0_EOS, a);   /* w46_1 S0 */
#endif
                    gpu_write_late(a, &b[3], 4); }
                break; }
            case 0x81:                        /* WRITE_CONST_RAM */
                if (len > 2) { u32 off = b[0] & 0xFFFC, n = (u32)len - 2; if (off + 4ull * n <= sizeof g_ce_ram) { mem_copy(g_ce_ram + off, b + 1, 4ull * n); g_ce_writes++; } }
                break;
            case 0x80:                        /* LOAD_CONST_RAM: memory -> CE RAM */
                if (len >= 5) { u64 a = b[0] | ((u64)b[1] << 32); u32 n = b[2] & 0x7FFF, off = b[3] & 0xFFFC;
                    if (off + 4ull * n <= sizeof g_ce_ram && mem_ok(a, 4ull * n)) { mem_copy(g_ce_ram + off, (const void *)a, 4ull * n); ov_apply(a, g_ce_ram + off, 4ull * n); } }
                break;
            case 0x83:                        /* DUMP_CONST_RAM: CE RAM -> memory */
                if (len >= 5) { u32 off = b[0] & 0xFFFC, n = b[1] & 0x7FFF; u64 a = b[2] | ((u64)(b[3] & 0xFFFF) << 32);
                    int ok = off + 4ull * n <= sizeof g_ce_ram && n && mem_ok(a, 4ull * n);
                    static int nlog;
                    if (nlog < 12) { nlog++; tr("    DUMP_CONST_RAM"); for (u32 q = 0; q + 1 < len && q < 6; q++) { tr(" "); tr_hex(b[q]); } tr(ok ? "  -> ok\n" : "  -> rejected\n"); }
#if NGF_PM4_COMPARE
                    if (ok) s0_e6(S0_CEDUMP, a);   /* w46_1 S0 */
#endif
                    if (ok) { if (!vkr_ce_dump(a, (const u32 *)(g_ce_ram + off), 4u * n)) { mem_copy((void *)a, g_ce_ram + off, 4ull * n); hw_note(a, 4ull * n, 4); } g_ce_dumps++; g_ce_dump_dw += n; if (g_feas_m2) feas_m2_ev(8, a); } else g_ce_dump_bad++; }
                break;
            case 0x50:                        /* DMA_DATA (CP DMA): memory copies and fills */
                if (len >= 7) {
                    u32 ctl = b[0], cmd = b[5], src_sel = (ctl >> 29) & 3, dst_sel = (ctl >> 20) & 3, n = cmd & 0x1FFFFF;
                    /* selector 3 is memory through the L2 cache (Gnm's kDmaDataDstMemoryUsingL2 / kDmaDataSrcMemoryUsingL2):
                       the same bytes as selector 0. These were all skipped before (~1,000 per frame). */
                    if (dst_sel == 3) { dst_sel = 0; g_dma_l2++; }
                    if (src_sel == 3) { src_sel = 0; g_dma_l2++; }
                    u64 src = b[1] | ((u64)b[2] << 32), dst = b[3] | ((u64)b[4] << 32);
                    int sas = (cmd >> 26) & 1, das = (cmd >> 27) & 1, saic = (cmd >> 28) & 1, daic = (cmd >> 29) & 1;
                    if (dst_sel == 1 && !das && !sas && n && (dst & 0xFFFFFFFFull) + n <= 65536) {   /* write to GDS (e.g. append counter reset) */
                        u32 off = (u32)dst;
#if NGF_PM4_COMPARE
                        s0_e6_gds(0);   /* w46_1 S0 */
#endif
                        if (src_sel == 2) { vkr_gds_fill(off, n, b[1]); g_dma_gds++; }
                        else if (src_sel == 0 && mem_ok(src, saic ? 4 : n) && n <= 1024) {
                            for (u32 q = 0; q < n / 4; q++) vkr_gds_fill(off + 4 * q, 4, ((const u32 *)src)[saic ? 0 : q]);
                            g_dma_gds++;
                        } else { g_dma_skipped++; g_dma_skip_why[0]++; }
                        break;
                    }
                    if (src_sel == 1 && dst_sel == 0 && !sas && !das && n && (src & 0xFFFFFFFFull) + n <= 65536 && mem_ok(dst, n)) {   /* GDS -> memory (counter read-back) */
#if NGF_PM4_COMPARE
                        s0_e6_gds(1);   /* w46_1 S0 */
#endif
                        vkr_gds_read((u32)src, dst, n); g_dma_gds_rd++; if (g_feas_m2) feas_m2_ev(7, dst); break; }
                    if (dst_sel != 0 || das || daic || sas || !n || !mem_ok(dst, n)) { g_dma_skipped++; g_dma_skip_why[dst_sel != 0 ? 1 : (das || sas) ? 2 : daic ? 3 : !n ? 4 : 5]++; break; }
#if NGF_PM4_COMPARE
                    s0_e6(S0_DMA, dst);   /* w46_1 S0: a memory destination E6 is about to write */
#endif
                    if (src_sel == 2 || (src_sel == 0 && saic)) {       /* fill with a dword (immediate data, or one fixed source dword) */
                        u32 v = b[1];
                        if (src_sel == 0) { if (!mem_ok(src, 4)) { g_dma_skipped++; g_dma_skip_why[6]++; break; } v = *(const u32 *)src; ov_apply(src, &v, 4); }
                        if (!vkr_dma_fill(dst, n, v)) { u32 *d = (u32 *)dst; for (u32 q = 0; q < n / 4; q++) d[q] = v; hw_note(dst, n, 5); }
                        vkr_mem_filled(dst, dst + (n & ~3u), v);
                    } else if (src_sel == 0 && mem_ok(src, n)) {
                        u8 *d = (u8 *)dst; const u8 *sp = (const u8 *)src;
                        cl_note("CP DMA copy", src, dst, n, 1);
                        if (vkr_dma_copy(dst, src, n)) {}
                        else { if (d < sp || d >= sp + n) for (u32 q = 0; q < n; q++) d[q] = sp[q]; else for (u32 q = n; q-- > 0;) d[q] = sp[q]; hw_note(dst, n, 5); }
                    } else { g_dma_skipped++; g_dma_skip_why[7]++; break; }
                    g_dma_ops++; g_dma_bytes_cpu += n;
                }
                break;
            case 0x10:                        /* NOP: our tagged driver packets */
                if (len >= 3 && b[0] == HLE_TAG && b[1] < 32) { g_hle_calls[b[1]]++; if (b[1] == 12 && engine == 0) g_emb_vs = 1; if (b[1] == 20 && engine == 0) st_init_default_hw(); }   /* t162: default state (scissors) */
                break;
            }
            i += len;
        } else if (type == 2) { g_t2_packets++; i++; }
        else if (type == 0) { u64 len = (((h >> 16) & 0x3FFF) + 1) + 1ull; g_t0_packets++; i += len; }
        else { g_bad_streams++; return; }
    }
}

static void dump_buffer(const char *kind, int k, const void *p, u64 bytes) {
    char nm[96]; Sb s = {nm, 0, sizeof nm};
    sb_s(&s, "submit"); sb_d(&s, (i64)g_submits); sb_s(&s, "_"); sb_s(&s, kind); sb_d(&s, k); sb_s(&s, ".pm4");
    void *f = cap_open(nm);
    if (f) { plat_write_bin(f, p, bytes); plat_close(f); }
}

/* ---------------- Gnm submission ---------------- */
static int g_opt_ce_ahead, g_opt_pm4_runs;   /* t198 */
/* w5_perf --pm4-prefetch: the command buffers were written a moment ago by the game's job threads on other cores, so
   every 64 bytes the first pass over a buffer reads (the pass that collects the packets) is a cache line fetched from
   another core, one after the other (the old profile: pm4_parse 18 % of the renderer's own code). The whole buffer is
   asked for before that pass, so the fetches overlap. Reads only: nothing else changes. */
static u64 g_n_pm4_pf;
static void pm4_prefetch(const void *p, u64 bytes) {
    if (bytes > (4u << 20)) bytes = 4u << 20;
    const char *q = (const char *)p; for (u64 o = 0; o < bytes; o += 64) __builtin_prefetch(q + o, 0, 2);
    g_n_pm4_pf += bytes;
}
static void submit_impl(u32 count, void **dcb, u32 *dcb_sz, void **ccb, u32 *ccb_sz) {
    if (g_ngf_only) ngf_only_trip(NO_SUBMIT_IMPL, 0);   /* w46 M9 R4 */
    const char *wo_ = wait_begin("renderer: translating a submit to Vulkan");
    u64 tsub0_ = plat_ticks();
    gpu_lock();
    vkr_lw_check(1);   /* t107g: what the previous submit read, checked again now (late-write diagnostic) */
    rc_on_submit(count, dcb, dcb_sz, ccb, ccb_sz);   /* replay capture: memory changed since the last snapshot + this submit */
    vkr_begin_submit();
    spec_submit_begin(count, dcb, dcb_sz);   /* t181: the look-ahead thread reads this submit's command buffers */
    int dump = (int)g_submits < g_opt_dump || g_frame_file != 0;   /* capture frames (P / O) also keep their raw command buffers */
    for (u32 k = 0; k < count; k++) {
        u32 nde = 0, nce = 0;
        g_coll_over = 0;
        if (ccb && ccb[k] && ccb_sz && ccb_sz[k]) {
            g_ccb_bytes += ccb_sz[k];
            if (dump) dump_buffer("ccb", (int)k, ccb[k], ccb_sz[k]);
            g_coll = g_ce_list; g_capcoll = sizeof g_ce_list / sizeof g_ce_list[0]; g_ncoll = 0;
            if (g_opt_pm4_pf) { pm4_prefetch(ccb[k], ccb_sz[k]); if (dcb && dcb[k] && dcb_sz && dcb_sz[k]) pm4_prefetch(dcb[k], dcb_sz[k]); }
            pm4_parse((const u32 *)ccb[k], ccb_sz[k] / 4, 1, 0);
            nce = g_ncoll;
        }
        if (dcb && dcb[k] && dcb_sz && dcb_sz[k]) {
            g_dcb_bytes += dcb_sz[k]; g_cur.dwords += dcb_sz[k] / 4;
            if (dump) dump_buffer("dcb", (int)k, dcb[k], dcb_sz[k]);
            g_coll = g_de_list; g_capcoll = sizeof g_de_list / sizeof g_de_list[0]; g_ncoll = 0;
            if (g_opt_pm4_pf && !(ccb && ccb[k] && ccb_sz && ccb_sz[k])) pm4_prefetch(dcb[k], dcb_sz[k]);
            pm4_parse((const u32 *)dcb[k], dcb_sz[k] / 4, 0, 0);
            nde = g_ncoll;
        }
        g_coll = 0;
        if (g_coll_over) { static int nlog; if (nlog++ < 4) tr("    command buffer too large for the CE/DE scheduler (packets dropped)\n"); }
        /* run CE ahead of DE as far as the counters allow (CE waits while ce - de >= diff; DE waits until ce > de) */
        u32 i = 0, j = 0; i64 ce = 0, de = 0;
#if NGF_PM4_COMPARE
        if (g_ngf_desc && dcb && dcb[k]) nc_xc_e6_begin((u64)dcb[k]);   /* C4b dev cross-check */
#endif
        spec_ce(k, 0);
        while (i < nde || j < nce) {
            int moved = 0;
            while (j < nce) {
                const u32 *h = g_ce_list[j].p; u32 op = (h[0] >> 8) & 0xFF;
                if (op == 0x88 && ce - de >= (i64)h[1] && i < nde) break;
                if (g_opt_pm4_runs && op != 0x84 && op != 0x88) {   /* t198 --pm4-runs: the packets that follow in memory up to the next counter packet, in one call */
                    const u32 *end = h + g_ce_list[j].len; u32 j2 = j + 1;
                    while (j2 < nce && g_ce_list[j2].p == end) { u32 o2 = (end[0] >> 8) & 0xFF; if (o2 == 0x84 || o2 == 0x88) break; end += g_ce_list[j2].len; j2++; }
                    pm4_parse(h, (u64)(end - h), 1, 0); j = j2; moved = 1; continue; }
                pm4_parse(h, g_ce_list[j].len, 1, 0); j++; moved = 1;
                if (op == 0x84) { ce++; spec_ce(k, (u32)ce); }   /* (t198: counted after the packet, and published for the look-ahead thread) */
            }
            while (i < nde) {
                const u32 *h = g_de_list[i].p; u32 op = (h[0] >> 8) & 0xFF;
                if (op == 0x86 && !(ce > de) && j < nce) break;
                if (op == 0x85) de++;
                if (g_opt_pm4_runs && op != 0x85 && op != 0x86) {
                    const u32 *end = h + g_de_list[i].len; u32 i2 = i + 1;
                    while (i2 < nde && g_de_list[i2].p == end) { u32 o2 = (end[0] >> 8) & 0xFF; if (o2 == 0x85 || o2 == 0x86) break; end += g_de_list[i2].len; i2++; }
                    pm4_parse(h, (u64)(end - h), 0, 0); i = i2; moved = 1; continue; }
                pm4_parse(h, g_de_list[i].len, 0, 0); i++; moved = 1;
                if (op == 0x85 && g_opt_ce_ahead && j < nce) break;   /* t198 --ce-ahead: the constant engine takes its lead back after every draw-engine step */
            }
            if (!moved) {   /* counters disagree with our model: keep going in DE order */
                g_ce_forced++;
                if (i < nde) { const u32 *h = g_de_list[i].p; if (((h[0] >> 8) & 0xFF) == 0x85) de++; pm4_parse(h, g_de_list[i].len, 0, 0); i++; }
                else { const u32 *h = g_ce_list[j].p; if (((h[0] >> 8) & 0xFF) == 0x84) ce++; pm4_parse(h, g_ce_list[j].len, 1, 0); j++; spec_ce(k, (u32)ce); }
            }
        }
#if NGF_PM4_COMPARE
        if (g_ngf_desc) nc_xc_e6_end();
#endif
        spec_ce(k + 1, 0);
    }
    spec_submit_end();   /* t181 */
    g_submits++; g_cur.submits++;
    gpu_apply_deferred();
    vkr_lw_check(0);   /* t107g: and when this submit has been translated */
    pm_unlock(&g_gpu_lock);
    __atomic_fetch_add(&g_t_submit, plat_ticks() - tsub0_, __ATOMIC_RELAXED);
    wait_end(wo_);
}

#else   /* w36 noe6 (UD_NO_E6): the PM4 parser, constant engine and E6 submit path are not in this exe */
static u8 g_ce_ram[65536];   /* (named by E6 replay capture calls only; never written) */
static int g_opt_pm4_pf, g_opt_ce_ahead, g_opt_pm4_runs;   /* (E6 option flags still parsed by e3_loader.c; nothing reads them) */
static void pm4_parse(const u32 *p, u64 ndw, int engine, int depth) { (void)p; (void)ndw; (void)engine; (void)depth; ngf_only_trip(NO_PM4_PARSE, "noe6 build: no PM4 parser in this exe"); }
static void submit_impl(u32 count, void **dcb, u32 *dcb_sz, void **ccb, u32 *ccb_sz) { (void)count; (void)dcb; (void)dcb_sz; (void)ccb; (void)ccb_sz; ngf_only_trip(NO_SUBMIT_IMPL, "noe6 build: no E6 command processor in this exe"); }
static void noe6_report(void) {   /* exit block: which E6 stand-ins were reached (each is a no-op in this build) */
    u64 tot = 0; int nf = 0; for (int i = 0; i < NOE6_NF; i++) if (g_noe6_hits[i]) { tot += g_noe6_hits[i]; nf++; }
    say("  w36 NOE6 report: flips completed without E6 "); say_dec((i64)g_flips); say(", E6 stand-in calls "); say_dec((i64)tot); say(" in "); say_dec(nf); say(" functions");
    int first = 1; for (int i = 0; i < NOE6_NF; i++) if (g_noe6_hits[i]) { say(first ? ": " : "; "); first = 0; say(g_noe6_fn[i]); say(" "); say_dec((i64)g_noe6_hits[i]); }
    say("\n");
}
#endif   /* UD_NO_E6 */

#include "ud_videoout.c"   /* w46 S5: video out (VoAttr, pacing, do_flip, sceVideoOut*) moved verbatim, same place in the unity build */
/* ---------------- Gnm driver functions that write into the game's command buffers ---------------- */
/* Each writes one PM4 type-3 NOP of exactly 'n' dwords: [hdr][HLE_TAG][fn id][arg lo][arg hi][arg2 lo][arg2 hi]...
   so the stream stays parseable and a later GPU layer can recognise and replace them. */
static void nop_fill(u32 *cmd, u32 n, u32 fn, u64 a, u64 b) {
    if (!cmd || !n) return;
    g_hle_calls[fn]++;
#ifdef UD_NO_E6
    (void)a; (void)b; return;   /* w50 N1 (audit B2, user 12 Dec 18:08): the production build writes NO PS4 command words into the game's command
                                   buffers - the reserved space is left untouched; nothing reads it (NGF records at the library entries) */
#endif
    if (n == 1) { cmd[0] = 0x80000000u; return; }       /* type-2 filler */
    cmd[0] = 0xC0001000u | ((n - 2) << 16);
    u32 v[6] = {HLE_TAG, fn, (u32)a, (u32)(a >> 32), (u32)b, (u32)(b >> 32)};
    for (u32 i = 1; i < n; i++) cmd[i] = i - 1 < 6 ? v[i - 1] : 0;
}
/* write a SET_SH_REG / SET_CONTEXT_REG packet; returns the next free dword */
static u32 *pk_set(u32 *p, u32 op, u32 reg, int cnt, u32 a, u32 b, u32 c) {
    p[0] = 0xC0000000u | ((u32)cnt << 16) | (op << 8); p[1] = reg;
    u32 v[3] = {a, b, c}; for (int i = 0; i < cnt; i++) p[2 + i] = v[i];
    return p + 2 + cnt;
}
#define SH(p, r, n, a, b, c) pk_set(p, 0x76, r, n, a, b, c)
#define CX(p, r, n, a, b, c) pk_set(p, 0x69, r, n, a, b, c)
/* emit the same register packets as Sony's driver, then fill the rest with a tagged NOP */
static void emit_shader_regs(u32 *cmd, u32 n, u32 fn, const u32 *r, u32 mod, u64 extra) {
#ifdef UD_NO_E6
    (void)r; (void)mod; (void)extra; if (cmd && n) g_hle_calls[fn]++; return;   /* w50 N1 (audit B2): no SET_SH_REG / SET_CONTEXT_REG packets */
#endif
    u32 tmp[64], *p = tmp;
    if (!cmd || !r) { nop_fill(cmd, n, fn, (u64)r, mod); return; }
    switch (fn) {
    case 1: case 8: {                                   /* VS */
        u32 rs1 = mod ? ((r[2] & 0xfcfffc3fu) | mod) : r[2];
        p = SH(p, 0x48, 2, r[0], 0, 0); p = SH(p, 0x4A, 2, rs1, r[3], 0);
        p = CX(p, 0x207, 1, r[6], 0, 0); p = CX(p, 0x1B1, 1, r[4], 0, 0); p = CX(p, 0x1C3, 1, r[5], 0, 0); break; }
    case 2: case 9:                                     /* PS */
        p = SH(p, 0x08, 2, r[0], 0, 0); p = SH(p, 0x0A, 2, r[2], r[3], 0);
        p = CX(p, 0x1C4, 2, r[4], r[5], 0); p = CX(p, 0x1B3, 2, r[6], r[7], 0); p = CX(p, 0x1B6, 1, r[8], 0, 0);
        p = CX(p, 0x1B8, 1, r[9], 0, 0); p = CX(p, 0x203, 1, r[10], 0, 0); p = CX(p, 0x8F, 1, r[11], 0, 0); break;
    case 3:                                             /* CS */
        p = SH(p, 0x20C, 2, r[0], 0, 0); p = SH(p, 0x212, 2, r[2], r[3], 0); p = SH(p, 0x207, 3, r[4], r[5], r[6]); break;
    case 4: {                                           /* ES */
        u32 rs1 = mod ? ((r[2] & 0xfcfffc3fu) | mod) : r[2];
        p = SH(p, 0xC8, 2, r[0], 0, 0); p = SH(p, 0xCA, 2, rs1, r[3], 0); break; }
    case 5: case 11:                                    /* GS */
        p = SH(p, 0x88, 2, r[0], 0, 0); p = SH(p, 0x8A, 2, r[2], r[3], 0);
        p = CX(p, 0x2E5, 1, r[4], 0, 0); p = CX(p, 0x29B, 1, r[5], 0, 0); p = CX(p, 0x2E4, 1, r[6], 0, 0); break;
    case 6: case 10:                                    /* HS */
        p = SH(p, 0x108, 2, r[0], 0, 0); p = SH(p, 0x10A, 2, r[2], r[3], 0);
        p = CX(p, 0x286, 2, r[5], r[6], 0); p = CX(p, 0x2DB, 1, r[4], 0, 0); p = CX(p, 0x2D6, 1, (u32)extra, 0, 0); break;
    case 7: {                                           /* LS */
        u32 rs1 = mod ? ((r[2] & 0xfcfffc3fu) | mod) : r[2];
        p = SH(p, 0x148, 2, r[0], 0, 0); p = SH(p, 0x14A, 2, rs1, r[3], 0); break; }
    }
    u32 used = (u32)(p - tmp);
    if (used + 3 > n) { nop_fill(cmd, n, fn, (u64)r, mod); return; }   /* does not fit: placeholder only */
    for (u32 i = 0; i < used; i++) cmd[i] = tmp[i];
    nop_fill(cmd + used, n - used, fn, (u64)r, mod);
}
static u64 regs_addr(const u32 *regs) { return regs ? ((u64)regs[0] | ((u64)(regs[1] & 0xFF) << 32)) << 8 : 0; }
static void reg_shader(const u32 *regs, int stage) { known_shader(regs_addr(regs), stage); }
static SYSV int gn_set_vs(u32 *c, u32 n, const u32 *r, u32 m) { TRACE("sceGnmSetVsShader", c, n, r); emit_shader_regs(c, n, 1, r, m, 0); reg_shader(r, 1); return 0; }
static SYSV int gn_set_ps(u32 *c, u32 n, const u32 *r) { TRACE("sceGnmSetPsShader", c, n, r); emit_shader_regs(c, n, 2, r, 0, 0); reg_shader(r, 0); return 0; }
static SYSV int gn_set_cs(u32 *c, u32 n, const u32 *r) { TRACE("sceGnmSetCsShader", c, n, r); emit_shader_regs(c, n, 3, r, 0, 0); reg_shader(r, 6); return 0; }
static SYSV int gn_set_es(u32 *c, u32 n, const u32 *r, u32 m) { TRACE("sceGnmSetEsShader", c, n, r); emit_shader_regs(c, n, 4, r, m, 0); reg_shader(r, 3); return 0; }
static SYSV int gn_set_gs(u32 *c, u32 n, const u32 *r) { TRACE("sceGnmSetGsShader", c, n, r); emit_shader_regs(c, n, 5, r, 0, 0); reg_shader(r, 2); return 0; }
static SYSV int gn_set_hs(u32 *c, u32 n, const u32 *r, u64 t) { TRACE("sceGnmSetHsShader", c, n, r); emit_shader_regs(c, n, 6, r, 0, t); reg_shader(r, 4); return 0; }
static SYSV int gn_set_ls(u32 *c, u32 n, const u32 *r, u32 m) { TRACE("sceGnmSetLsShader", c, n, r); emit_shader_regs(c, n, 7, r, m, 0); reg_shader(r, 5); return 0; }
static SYSV int gn_upd_vs(u32 *c, u32 n, const u32 *r, u32 m) { TRACE("sceGnmUpdateVsShader", c, n, r); emit_shader_regs(c, n, 8, r, m, 0); reg_shader(r, 1); return 0; }
static SYSV int gn_upd_ps(u32 *c, u32 n, const u32 *r) { TRACE("sceGnmUpdatePsShader", c, n, r); emit_shader_regs(c, n, 9, r, 0, 0); reg_shader(r, 0); return 0; }
static SYSV int gn_upd_hs(u32 *c, u32 n, const u32 *r, u64 t) { TRACE("sceGnmUpdateHsShader", c, n, r); emit_shader_regs(c, n, 10, r, 0, t); reg_shader(r, 4); return 0; }
static SYSV int gn_upd_gs(u32 *c, u32 n, const u32 *r) { TRACE("sceGnmUpdateGsShader", c, n, r); emit_shader_regs(c, n, 11, r, 0, 0); reg_shader(r, 2); return 0; }
static SYSV int gn_emb_vs(u32 *c, u32 n, u32 id, u32 m) { TRACE("sceGnmSetEmbeddedVsShader", c, n, id); nop_fill(c, n, 12, id, m); if (id < 8) g_embedded_uses[0][id]++; return 0; }
static SYSV int gn_emb_ps(u32 *c, u32 n, u32 id) { TRACE("sceGnmSetEmbeddedPsShader", c, n, id); nop_fill(c, n, 13, id, 0); if (id < 8) g_embedded_uses[1][id]++; return 0; }
static SYSV int gn_wait_flip(u32 *c, u32 n, u32 vo, u32 idx) { TRACE("sceGnmInsertWaitFlipDone", c, n, idx); nop_fill(c, n, 14, vo, idx); return 0; }
static SYSV int gn_marker(u32 *c, u32 n, const char *s) { TRACE("sceGnmInsertSetMarker", c, n, s); nop_fill(c, n, 15, (u64)s, 0); note_lock(); note_marker(s); note_unlock(); return 0; }
static SYSV int gn_cmarker(u32 *c, u32 n, const char *s, u32 col) { TRACE("sceGnmInsertSetColorMarker", c, n, s); nop_fill(c, n, 16, (u64)s, col); note_lock(); note_marker(s); note_unlock(); return 0; }
static SYSV int gn_push(u32 *c, u32 n, const char *s) { TRACE("sceGnmInsertPushMarker", c, n, s); nop_fill(c, n, 17, (u64)s, 0); note_lock(); note_marker(s); note_unlock(); return 0; }
static SYSV int gn_cpush(u32 *c, u32 n, const char *s, u32 col) { TRACE("sceGnmInsertPushColorMarker", c, n, s); nop_fill(c, n, 18, (u64)s, col); note_lock(); note_marker(s); note_unlock(); return 0; }
static SYSV int gn_pop(u32 *c, u32 n) { TRACE("sceGnmInsertPopMarker", c, n, 0); nop_fill(c, n, 19, 0, 0); return 0; }
static SYSV u32 gn_draw_init(u32 *c, u32 n) { TRACE("sceGnmDrawInitDefaultHardwareState200", c, n, 0); u32 k = n < 0x100 ? n : 0x100; nop_fill(c, k, 20, 0, 0); return k; }
static SYSV u32 gn_dispatch_init(u32 *c, u32 n) { TRACE("sceGnmDispatchInitDefaultHardwareState", c, n, 0); u32 k = n < 0x100 ? n : 0x100; nop_fill(c, k, 21, 0, 0); return k; }

/* ---------------- t107g: asynchronous submits ----------------
   The game's submit call used to translate and record the whole submit before returning, so the game's own time and
   the renderer's added up (second stranger shot: game 10-15 ms + renderer 20-36 ms per frame, ~20 fps). Now the call
   hands the command buffers to the renderer thread and returns: the game builds the next frame while the renderer
   works on this one, as it does with the PS4's GPU. Graphics submits, compute doorbells and flips go through one queue
   and are run in call order. The game can be at most one frame ahead: a flip waits while the previous one is still
   queued (and any call waits while the queue is full). Labels and end-of-pipe interrupts are still written when the
   GPU work is done (completion thread), so the game's own synchronisation works as on the PS4; command buffers stay
   the game's until then. The renderer starts on a submit later than before, which also gives the game's job threads
   time to finish data they write after the submit call (see e6_latewrite.c). --sync-submit: the old behaviour. */
static void ding_impl(u32 vq, u32 next); static volatile int g_finishing;
enum { AQ_N = 64, AQ_CB = 256, AQ_SUBMIT = 1, AQ_FLIP = 2, AQ_DING = 4 };
typedef struct { int kind, has_dsz, has_ccb, has_csz, idx; u32 count, vq, next, mxcsr; i64 arg; void *dcb[AQ_CB]; u32 dsz[AQ_CB]; void *ccb[AQ_CB]; u32 csz[AQ_CB]; } AqItem;
static AqItem *g_aq; static volatile u64 g_aq_head, g_aq_tail; static int g_aq_flips, g_aq_started;   /* started: 0 no, 1 starting, 2 running, 3 failed */
static PMutex g_aq_m; static PCond g_aq_cv;
static u32 aq_get_mxcsr(void) { return __builtin_ia32_stmxcsr(); }
static int aq_waiting(void) { return __atomic_load_n(&g_aq_tail, __ATOMIC_ACQUIRE) != __atomic_load_n(&g_aq_head, __ATOMIC_ACQUIRE); }   /* t182: something queued (the scan ahead stops) */
static void prescan_hook(void) {
#ifdef _WIN32
    g_ps_stop = aq_waiting;
#endif
}
static void aq_thread(void *arg) {
    if (arg) pt_set_current(arg);   /* (a registered thread: stall reports and the profiler see the renderer) */
    g_aq_tid = GetCurrentThreadId();
    for (;;) {
        pm_lock(&g_aq_m);
        if (g_aq_head == g_aq_tail && !g_rnative) {   /* t182: nothing queued: the next submit's write-tracking scan ahead of it (once) */
            pm_unlock(&g_aq_m);
            if (!pm_trylock(&g_gpu_lock)) { prescan_hook(); vkr_prescan(); pm_unlock(&g_gpu_lock); }
            pm_lock(&g_aq_m);
        }
        if (g_aq_head == g_aq_tail) { u64 t0 = plat_ticks(); while (g_aq_head == g_aq_tail) pc_wait(&g_aq_cv, &g_aq_m, -1); g_t_aqidle += plat_ticks() - t0; }
        AqItem *it = &g_aq[g_aq_head % AQ_N];
        pm_unlock(&g_aq_m);
        __builtin_ia32_ldmxcsr(it->mxcsr);   /* the submitting thread's floating-point mode */
        if (it->kind & AQ_DING) ding_impl(it->vq, it->next);
        if (it->kind & AQ_SUBMIT) submit_impl(it->count, it->dcb, it->has_dsz ? it->dsz : 0, it->has_ccb ? it->ccb : 0, it->has_csz ? it->csz : 0);
        if (it->kind & AQ_FLIP) do_flip(it->idx, it->arg);
        pm_lock(&g_aq_m);
        if (it->kind & AQ_FLIP) g_aq_flips--;
        g_aq_head++;
        pc_broadcast(&g_aq_cv);
        pm_unlock(&g_aq_m);
    }
}
/* queue one call; 0 = run it on the calling thread (off, a replay, or more command buffers than an entry holds) */
static int aq_put(int kind, u32 count, void **dcb, u32 *dsz, void **ccb, u32 *csz, int idx, i64 arg, u32 vq, u32 next) {
    if (g_ngf_only) ngf_only_trip(NO_AQ_PUT, 0);   /* w46 M9 R4 */
    if (!g_opt_aq || g_rp_running || g_finishing) return 0;
    /* t144: a replay capture runs with synchronous submits (everything queued is run first): the game's thread records
       the captured frame itself, so it cannot build the next frame - and overwrite this one's data - meanwhile.
       (Captures with asynchronous submits replayed with wrong vertex data: the game kept writing during the 2-3 s
       memory snapshot.) */
    if ((g_rc_req || g_rc_active) && __atomic_load_n(&g_aq_started, __ATOMIC_ACQUIRE) == 2) {
        pm_lock(&g_aq_m); while (g_aq_head != g_aq_tail) pc_wait(&g_aq_cv, &g_aq_m, -1); pm_unlock(&g_aq_m);
        g_n_aq_sync++; return 0; }
    if (__atomic_load_n(&g_aq_started, __ATOMIC_ACQUIRE) != 2) {   /* first call (a doorbell may race the first submit: one thread sets up) */
        int z = 0;
        if (__atomic_compare_exchange_n(&g_aq_started, &z, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            g_aq = (AqItem *)plat_alloc_rw(sizeof(AqItem) * AQ_N);
            if (g_aq) { pm_init(&g_aq_m); pc_init(&g_aq_cv); }
            PThread *rt = g_aq ? thread_new("E6 renderer (asynchronous submits)") : 0;
            void *h = rt ? pt_create(aq_thread, rt, 16ull << 20) : 0;
            if (!h) { if (rt) rt->done = 1; g_opt_aq = 0; __atomic_store_n(&g_aq_started, 3, __ATOMIC_RELEASE); say("    asynchronous submits: could not start the renderer thread (submits run on the game's thread)\n"); return 0; }
            rt->host = h;
            pt_set_priority_high(h);   /* t107h: the renderer sets the pace in heavy scenes; the game's threads (one spins in a
                                          yield loop while it waits for the GPU) must not take its processor time */
            { int np = plat_thread_on_pcores(h);   /* t107i: and on a CPU with efficiency cores it stays on the performance cores
                   (t107h: the same draws took the renderer thread 37 ms instead of 31 on the game's own thread) */
              if (np) { say("    renderer thread kept on the "); say_dec(np); say(" performance-core processors\n"); } }
            __atomic_store_n(&g_aq_started, 2, __ATOMIC_RELEASE);
            say("    asynchronous submits: on (renderer thread started; --sync-submit for the old behaviour)\n");
        } else { int st; while ((st = __atomic_load_n(&g_aq_started, __ATOMIC_ACQUIRE)) == 1) pt_yield(); if (st != 2) return 0; }
    }
    if ((kind & AQ_SUBMIT) && count > AQ_CB) {   /* (never seen: run everything queued, then this one here) */
        pm_lock(&g_aq_m); while (g_aq_head != g_aq_tail) pc_wait(&g_aq_cv, &g_aq_m, -1); pm_unlock(&g_aq_m);
        g_n_aq_sync++; return 0;
    }
    pm_lock(&g_aq_m);
    if (g_aq_tail - g_aq_head >= AQ_N || ((kind & AQ_FLIP) && g_aq_flips >= 1)) {
        u64 t0 = plat_ticks(); g_n_aq_waits++;
        const char *wo_ = wait_begin("waiting for the renderer (asynchronous submits: one frame ahead at most)");
        while (g_aq_tail - g_aq_head >= AQ_N || ((kind & AQ_FLIP) && g_aq_flips >= 1)) pc_wait(&g_aq_cv, &g_aq_m, -1);
        wait_end(wo_);
        g_t_aqwait += plat_ticks() - t0;
    }
    AqItem *it = &g_aq[g_aq_tail % AQ_N];
    it->kind = kind; it->count = count; it->idx = idx; it->arg = arg; it->vq = vq; it->next = next; it->mxcsr = aq_get_mxcsr();
    it->has_dsz = dsz != 0; it->has_ccb = ccb != 0; it->has_csz = csz != 0;
    for (u32 k = 0; (kind & AQ_SUBMIT) && k < count; k++) {
        it->dcb[k] = dcb ? dcb[k] : 0; it->dsz[k] = dsz ? dsz[k] : 0; it->ccb[k] = ccb ? ccb[k] : 0; it->csz[k] = csz ? csz[k] : 0; }
    if (kind & AQ_FLIP) { g_aq_flips++; if (g_opt_flog) flog_note_game_thread(); }   /* w31_perf */
    g_aq_tail++; g_n_aq_items++;
    pc_broadcast(&g_aq_cv);
    pm_unlock(&g_aq_m);
    return 1;
}
static int aq_ding(u32 vq, u32 next) { return aq_put(AQ_DING, 0, 0, 0, 0, 0, 0, 0, vq, next); }
/* everything queued has run (exit, reports) */
static void aq_drain(void) {
    if (g_aq_started != 2) return;
    pm_lock(&g_aq_m); while (g_aq_head != g_aq_tail) pc_wait(&g_aq_cv, &g_aq_m, 1000000); pm_unlock(&g_aq_m);
}

/* ---------------- Gnm submission / events / queues ---------------- */
static SYSV int gn_submit(u32 count, void **dcb, u32 *dsz, void **ccb, u32 *csz) {
    TRACE("sceGnmSubmitCommandBuffers", count, dcb, dsz); w50_ev(1, g_submits, 0);
    if (g_feas_attr) feas_submit(count, dcb, dsz, ccb, csz);   /* w36_feas M1 */
    if (g_ngf_shadow) ngf_on_submit(count, dcb, dsz, ccb, csz);   /* v0.6.0 NGF shadow (dev) */
    if (g_submits == 0) { say("\n>>> FIRST GPU SUBMIT on thread \""); say(cur_thread_name()); say("\"\n"); }
    if (g_ngf_s3) s3_submit();   /* w46 M10 (dev): a submit without a flip executes on NGF at its call */
    w50_ev(2, g_submits, 0);
    if (g_ngf_only) return 0;   /* w46 M9: NGF took the lists at the API boundary (ngf_on_submit); E6 queue / command processor not used */
    if (aq_put(AQ_SUBMIT, count, dcb, dsz, ccb, csz, 0, 0, 0, 0)) return 0;
    submit_impl(count, dcb, dsz, ccb, csz);
    return 0;
}
static SYSV int gn_submit_flip(u32 count, void **dcb, u32 *dsz, void **ccb, u32 *csz, u32 vo, u32 idx, u32 mode, i64 arg) {
    TRACE("sceGnmSubmitAndFlipCommandBuffers", count, idx, arg); (void)vo; (void)mode; w50_ev(1, g_submits, 1);
    if (g_feas_attr) feas_submit(count, dcb, dsz, ccb, csz);   /* w36_feas M1 */
    if (g_ngf_shadow) ngf_on_submit(count, dcb, dsz, ccb, csz);   /* v0.6.0 NGF shadow (dev) */
    w50_ev(20, 0, 0);   /* w50 TIMELINE: after ngf_on_submit */
    if (g_submits == 0) { say("\n>>> FIRST GPU SUBMIT (with flip) on thread \""); say(cur_thread_name()); say("\"\n"); }
    vo_frame_call();   /* w46 S5 step 2 (--ngf-vo, dev): the NGF frame id at the flip CALL */
    int s4f = g_ngf_s4 && s4_flip_rec((int)idx, arg);   /* w46 M11 (dev): the flip completes on NGF's completion thread */
    { u64 t_nfl = g_ngf_flog ? plat_ticks() : 0;   /* w46_m9 (--ngf-flog, dev): C5 flip execution time */
    if (g_ngf_c5_frame) ngf_c5_flip((int)idx >= 0 && (int)idx < g_vo_nbuf ? g_vo_buffers[idx] : 0);   /* C5 (w60_116): after this flip's lists were seen by NGF */
      if (t_nfl) __atomic_add_fetch(&g_nfl_c5f_t, plat_ticks() - t_nfl, __ATOMIC_RELAXED); }
    if (g_ngf_only) { if (s4f) { if (g_ngf_s5_pace) vo_pace_call(); s4_flip_wait(); } else do_flip((int)idx, arg); return 0; }   /* w46 M9: no E6 queue / command processor; M5 S5: --ngf-s5-pace paces here */
    if (aq_put(AQ_SUBMIT | AQ_FLIP, count, dcb, dsz, ccb, csz, (int)idx, arg, 0, 0)) return 0;
    submit_impl(count, dcb, dsz, ccb, csz);
    do_flip((int)idx, arg);
    return 0;
}
static SYSV int gn_request_flip(u64 a, u64 b, u64 c, u64 d) {
    TRACE("sceGnmRequestFlipAndSubmitDone", a, b, c); (void)d;
    vo_frame_call();   /* w46 S5 step 2 (--ngf-vo, dev) */
    int s4f = g_ngf_s4 && s4_flip_rec((int)b, (i64)d);   /* w46 M11 (dev) */
    { u64 t_nfl = g_ngf_flog ? plat_ticks() : 0;   /* w46_m9 (--ngf-flog, dev) */
    if (g_ngf_c5_frame) ngf_c5_flip((int)b >= 0 && (int)b < g_vo_nbuf ? g_vo_buffers[(int)b] : 0);   /* C5 (w60_116) */
      if (t_nfl) __atomic_add_fetch(&g_nfl_c5f_t, plat_ticks() - t_nfl, __ATOMIC_RELAXED); }
    if (g_ngf_only) { if (s4f) { if (g_ngf_s5_pace) vo_pace_call(); s4_flip_wait(); } else do_flip((int)b, (i64)d); return 0; }   /* w46 M9; M5 S5 */
    if (aq_put(AQ_FLIP, 0, 0, 0, 0, 0, (int)b, (i64)d, 0, 0)) return 0;
    do_flip((int)b, (i64)d);
    return 0;
}
static SYSV int gn_submit_done(void) { TRACE("sceGnmSubmitDone", 0, 0, 0); return 0; }
static SYSV int gn_add_eq(u64 eq, u32 id, void *udata) {
    TRACE("sceGnmAddEqEvent", eq, id, udata);
    if (g_neop_evs < 16) { g_eop_evs[g_neop_evs].eq = eq; g_eop_evs[g_neop_evs].ident = id; g_eop_evs[g_neop_evs].filter = -14; g_neop_evs++; }
    return eq_add(eq, id, -14, udata, 0, 0);
}
static SYSV int gn_del_eq(u64 eq, u32 id) { return eq_del(eq, (int)id, -14); }
static SYSV int gn_eq_type(SceKEvent *e) { TRACE("sceGnmGetEqEventType", e, 0, 0); return e ? (int)e->data : 0; }
static SYSV u64 gn_eq_time(SceKEvent *e) { (void)e; return game_tsc(); }
static SYSV int gn_one(void) { return 1; }
static SYSV u32 gn_cu_mask(u32 m) { return m; }

typedef struct { u32 *ring; u32 size_dw; u32 *rptr; u32 last; int used; } CQueue;
static CQueue g_cq[64];
static SYSV int gn_map_cq(u32 pipe, u32 queue, void *ring, u32 size_dw, u32 *rptr) {
    TRACE("sceGnmMapComputeQueue", pipe, queue, size_dw);
    if (g_ngf_only) ngf_cq_map_note(pipe, queue);   /* w46 M12 (dev): counted (a mapped queue alone runs no work) */
    if (g_ngf_only && g_ngf_cq_native) return ngf_cq_map(pipe, queue, rptr);   /* w46 M6 item 4 (--ngf-cq-native, dev): NGF's own queue table (ngf_only.c); the ring is not kept; no PM4 is read or produced, no register write */
    for (int i = 0; i < 64; i++) if (!g_cq[i].used) {
        g_cq[i].used = 1; g_cq[i].ring = (u32 *)ring; g_cq[i].size_dw = size_dw; g_cq[i].rptr = rptr; g_cq[i].last = 0;
        if (rptr) *rptr = 0;
        tr("    compute queue "); tr_dec(i + 1); tr(": pipe "); tr_dec(pipe); tr(" queue "); tr_dec(queue); tr(" ring "); tr_hex(size_dw * 4ull); tr(" bytes\n");
        return i + 1;
    }
    return (int)0x80D17000;
}
static SYSV int gn_map_cq_prio(u32 pipe, u32 queue, void *ring, u32 size_dw, u32 *rptr, u32 prio) { (void)prio; return gn_map_cq(pipe, queue, ring, size_dw, rptr); }
static SYSV int gn_unmap_cq(u32 vq) { if (g_ngf_only && g_ngf_cq_native) { ngf_cq_unmap(vq); return 0; }   /* w46 M6 item 4 (--ngf-cq-native): no PM4 */
    if (vq >= 1 && vq <= 64) g_cq[vq - 1].used = 0; return 0; }
static int aq_ding(u32 vq, u32 next);
#ifndef UD_NO_E6   /* w36 noe6 */
static void ding_impl(u32 vq, u32 next) {
    CQueue *q = &g_cq[vq - 1];
    if (!q->used) return;   /* (unmapped while the doorbell was queued) */
    gpu_lock();
    rc_on_doorbell(vq, q->ring, q->size_dw, q->last, next);
    g_dingdongs++;
    if (next >= q->last) { pm4_parse(q->ring + q->last, next - q->last, 2, 0); g_compute_dw += next - q->last; }
    else { pm4_parse(q->ring + q->last, q->size_dw - q->last, 2, 0); pm4_parse(q->ring, next, 2, 0); g_compute_dw += q->size_dw - q->last + next; }
    q->last = next;
    gpu_apply_deferred();
    pm_unlock(&g_gpu_lock);
    if (q->rptr) __atomic_store_n(q->rptr, next, __ATOMIC_RELEASE);
}
#else
static void ding_impl(u32 vq, u32 next) { (void)vq; (void)next; ngf_only_trip(NO_PM4_PARSE, "noe6 build: no compute-queue command processing in this exe"); }
#endif
static SYSV void gn_dingdong(u32 vq, u32 next) {
    if (g_feas_attr) g_fa_dd_n++;   /* w36_feas M1 v6 */
    TRACE("sceGnmDingDong", vq, next, 0);
    if (g_ngf_only && g_ngf_cq_native) { if (ngf_cq_mapped(vq)) ngf_cq_doorbell(vq, next); return; }   /* w46 M6 item 4 (--ngf-cq-native): NGF's table; a mapped doorbell = the R4 fail-fast; the ring is never read, no PM4 is read or produced */
    if (vq < 1 || vq > 64 || !g_cq[vq - 1].used) return;
    if (g_ngf_only) { ngf_cq_doorbell(vq, next); return; }   /* w46 M12 (dev): no native compute-queue path (S0: 0 doorbells in 12 scenes); the ring is never read */
    if (aq_ding(vq, next)) return;   /* t107g: in order with the queued submits (the renderer thread runs it) */
    ding_impl(vq, next);
}

/* ---------------- report ---------------- */
static const char *pm4_name(u32 op) {
    switch (op) {
    case 0x10: return "NOP"; case 0x11: return "SET_BASE"; case 0x12: return "CLEAR_STATE"; case 0x13: return "INDEX_BUFFER_SIZE";
    case 0x15: return "DISPATCH_DIRECT"; case 0x16: return "DISPATCH_INDIRECT"; case 0x1D: return "ATOMIC_GDS"; case 0x1E: return "ATOMIC_MEM";
    case 0x1F: return "OCCLUSION_QUERY"; case 0x20: return "SET_PREDICATION"; case 0x22: return "COND_EXEC"; case 0x23: return "PRED_EXEC";
    case 0x24: return "DRAW_INDIRECT"; case 0x25: return "DRAW_INDEX_INDIRECT"; case 0x26: return "INDEX_BASE"; case 0x27: return "DRAW_INDEX_2";
    case 0x28: return "CONTEXT_CONTROL"; case 0x2A: return "INDEX_TYPE"; case 0x2C: return "DRAW_INDIRECT_MULTI"; case 0x2D: return "DRAW_INDEX_AUTO";
    case 0x2F: return "NUM_INSTANCES"; case 0x30: return "DRAW_INDEX_MULTI_AUTO"; case 0x33: return "INDIRECT_BUFFER_CONST"; case 0x34: return "STRMOUT_BUFFER_UPDATE";
    case 0x35: return "DRAW_INDEX_OFFSET_2"; case 0x37: return "WRITE_DATA"; case 0x38: return "DRAW_INDEX_INDIRECT_MULTI"; case 0x3A: return "MEM_SEMAPHORE";
    case 0x3C: return "WAIT_REG_MEM"; case 0x3F: return "INDIRECT_BUFFER"; case 0x40: return "COPY_DATA"; case 0x42: return "PFP_SYNC_ME";
    case 0x43: return "SURFACE_SYNC"; case 0x46: return "EVENT_WRITE"; case 0x47: return "EVENT_WRITE_EOP"; case 0x48: return "EVENT_WRITE_EOS";
    case 0x49: return "RELEASE_MEM"; case 0x4A: return "PREAMBLE_CNTL"; case 0x50: return "DMA_DATA"; case 0x58: return "ACQUIRE_MEM";
    case 0x68: return "SET_CONFIG_REG"; case 0x69: return "SET_CONTEXT_REG"; case 0x6A: return "SET_CONTEXT_REG_INDIRECT"; case 0x76: return "SET_SH_REG";
    case 0x77: return "SET_SH_REG_OFFSET"; case 0x79: return "SET_UCONFIG_REG"; case 0x80: return "LOAD_CONST_RAM"; case 0x81: return "WRITE_CONST_RAM";
    case 0x83: return "DUMP_CONST_RAM"; case 0x84: return "INCREMENT_CE_COUNTER"; case 0x85: return "INCREMENT_DE_COUNTER"; case 0x86: return "WAIT_ON_CE_COUNTER";
    case 0x88: return "WAIT_ON_DE_COUNTER_DIFF"; case 0x8B: return "SWITCH_BUFFER";
    }
    return "?";
}
static int count_set(const u8 *a, int n) { int c = 0; for (int i = 0; i < n; i++) c += a[i]; return c; }

static volatile int g_finishing;
static void e5_write_report(void) {
    static char buf[1 << 16]; Sb s = {buf, 0, sizeof buf};
#ifndef UD_NO_E6   /* w50 N1: the PM4 capture report exists only with E6 (production writes no PS4 commands and parses none) */
    void *f = cap_open("pm4_summary.txt");
    sb_s(&s, "E5 GPU command capture - Until Dawn (CUSA02636)\n\n");
    sb_s(&s, "flips "); sb_d(&s, (i64)g_flips); sb_s(&s, ", submits "); sb_d(&s, (i64)g_submits);
    sb_s(&s, ", DCB bytes "); sb_d(&s, (i64)g_dcb_bytes); sb_s(&s, ", CCB bytes "); sb_d(&s, (i64)g_ccb_bytes);
    sb_s(&s, "\ndraws "); sb_d(&s, (i64)g_draws); sb_s(&s, ", dispatches "); sb_d(&s, (i64)g_dispatches);
    sb_s(&s, ", compute queue doorbells "); sb_d(&s, (i64)g_dingdongs); sb_s(&s, " ("); sb_d(&s, (i64)g_compute_dw); sb_s(&s, " dwords)");
    sb_s(&s, "\nindirect buffers followed "); sb_d(&s, (i64)g_ib_follow); sb_s(&s, ", not followed "); sb_d(&s, (i64)g_ib_bad);
    sb_s(&s, "\nfake-GPU memory writes (labels/fences) "); sb_d(&s, (i64)g_label_writes); sb_s(&s, ", skipped (address not game memory) "); sb_d(&s, (i64)g_label_skipped);
    sb_s(&s, ", end-of-pipe interrupts "); sb_d(&s, (i64)g_eop_irqs);
    sb_s(&s, "\ntype-0 packets "); sb_d(&s, (i64)g_t0_packets); sb_s(&s, ", type-2 "); sb_d(&s, (i64)g_t2_packets); sb_s(&s, ", unparseable streams "); sb_d(&s, (i64)g_bad_streams);
    sb_s(&s, "\n\nregisters written (distinct): context "); sb_d(&s, count_set(g_reg_ctx, 0x400)); sb_s(&s, ", SH "); sb_d(&s, count_set(g_reg_sh, 0x400));
    sb_s(&s, ", config "); sb_d(&s, count_set(g_reg_cfg, 0x1000)); sb_s(&s, ", uconfig "); sb_d(&s, count_set(g_reg_ucfg, 0x4000));
    sb_s(&s, "\n\nPM4 type-3 opcodes (count, dwords):\n");
    for (int pass = 0; pass < 1; pass++)
        for (int op = 0; op < 256; op++) if (g_op_n[op]) {
            sb_s(&s, "  0x"); { char b[20]; fmt_hex(b, (u64)op); sb_s(&s, b + 2); } sb_s(&s, " "); sb_s(&s, pm4_name((u32)op)); sb_pad(&s, s.n + 0);
            sb_s(&s, "  "); sb_d(&s, (i64)g_op_n[op]); sb_s(&s, "  "); sb_d(&s, (i64)g_op_dw[op]); sb_s(&s, "\n");
        }
    sb_s(&s, "\nGnm driver calls (written as tagged NOPs):\n");
    for (int i = 1; i < 22; i++) if (g_hle_calls[i]) { sb_s(&s, "  "); sb_s(&s, g_hle_names[i]); sb_s(&s, "  "); sb_d(&s, (i64)g_hle_calls[i]); sb_s(&s, "\n"); }
    sb_s(&s, "\nembedded driver shaders used: VS ids");
    for (int i = 0; i < 8; i++) if (g_embedded_uses[0][i]) { sb_s(&s, " "); sb_d(&s, i); sb_s(&s, "x"); sb_d(&s, g_embedded_uses[0][i]); }
    sb_s(&s, ", PS ids");
    for (int i = 0; i < 8; i++) if (g_embedded_uses[1][i]) { sb_s(&s, " "); sb_d(&s, i); sb_s(&s, "x"); sb_d(&s, g_embedded_uses[1][i]); }
    int per[8] = {0}; u64 bytes[8] = {0};
    for (int i = 0; i < g_nshaders; i++) { per[g_shaders[i].stage]++; bytes[g_shaders[i].stage] += g_shaders[i].size; }
    sb_s(&s, "\n\nunique shaders: "); sb_d(&s, g_nshaders); sb_s(&s, " ("); sb_d(&s, (i64)g_shader_bytes); sb_s(&s, " bytes of GCN code)\n");
    for (int st = 0; st < 7; st++) if (per[st]) { sb_s(&s, "  "); sb_s(&s, g_stage_names[st]); sb_s(&s, " "); sb_d(&s, per[st]); sb_s(&s, " ("); sb_d(&s, (i64)bytes[st]); sb_s(&s, " bytes)\n"); }
    sb_s(&s, "\ndebug markers (render passes), first 200:\n");
    for (int i = 0; i < g_nmarkers && i < 200; i++) { sb_s(&s, "  "); sb_s(&s, g_markers[i].s); sb_s(&s, "  x"); sb_d(&s, g_markers[i].n); sb_s(&s, "\n"); }
    if (f) { plat_write_bin(f, buf, (u64)s.n); plat_close(f); }
#else
    (void)s;
#endif
    void *fc = cap_open("frames.csv");
    if (fc) {
        plat_write(fc, "frame,submits,draws,dispatches,packets,dcb_dwords,ms\n");
        for (u64 i = 0; i < g_flips && i < MAX_FRAMES; i++) {
            char l[160]; Sb t = {l, 0, sizeof l}; FrameStat *fs = &g_frames[i];
            sb_d(&t, (i64)i + 1); sb_s(&t, ","); sb_d(&t, fs->submits); sb_s(&t, ","); sb_d(&t, fs->draws); sb_s(&t, ","); sb_d(&t, fs->dispatches);
            sb_s(&t, ","); sb_d(&t, fs->packets); sb_s(&t, ","); sb_d(&t, fs->dwords); sb_s(&t, ","); sb_d(&t, fs->ms); sb_s(&t, "\n");
            plat_write(fc, l);
        }
        plat_close(fc);
    }
    void *fs = cap_open("shaders.csv");
    if (fs) {
        plat_write(fs, "index,stage,address,size_bytes,uses,dumped\n");
        for (int i = 0; i < g_nshaders; i++) {
            char l[160]; Sb t = {l, 0, sizeof l}; ShaderRec *r = &g_shaders[i];
            sb_d(&t, i); sb_s(&t, ","); sb_s(&t, g_stage_names[r->stage]); sb_s(&t, ","); sb_x(&t, r->addr); sb_s(&t, ","); sb_d(&t, r->size);
            sb_s(&t, ","); sb_d(&t, r->uses); sb_s(&t, ","); sb_d(&t, r->dumped); sb_s(&t, "\n");
            plat_write(fs, l);
        }
        plat_close(fs);
    }
}
static void e5_print_top_calls(void) {
    say("\nmost-called OS functions:");
    static int done[IMP_MAX];
    for (int k = 0; k < 12; k++) {
        int best = -1;
        for (int i = 0; i < N_IMPORTS; i++) if (!done[i] && g_called[i] && (best < 0 || g_called[i] > g_called[best])) best = i;
        if (best < 0) break;
        done[best] = 1;
        say(k % 3 ? ", " : "\n    "); say(g_imports[best].name); say(" "); say_dec(g_called[best]);
    }
    say("\n");
}
/* ---------------- sampling profiler (--profile) ----------------
   Every ~2 ms each game thread is paused for a moment and its instruction pointer read: game code (eboot / prx), or
   inside one of our OS functions (which one: the thread's last OS call). Flips g_prof_lo .. g_prof_lo + g_prof_len only. */
#ifdef _WIN32
enum { PROF_SPOTS = 2048 };
enum { PROF_HOST = 4096 };   /* t107: samples in our own exe, by 16-byte block (map with UntilDawn.map) */
typedef struct { u64 n, game, host, other; u32 imp[IMP_MAX + 1]; u64 spot_k[PROF_SPOTS]; u32 spot_n[PROF_SPOTS]; const char *wn[32]; u32 wc[32]; u64 cs_k[256]; u32 cs_n[256]; u32 hk[PROF_HOST]; u32 hn[PROF_HOST]; u64 mod_k[16]; u32 mod_n[16]; u64 oc_k[512]; u32 oc_n[512]; } ProfT;
/* t115: samples in neither the game nor our exe, by module (the graphics driver, ntdll, the C runtime ...): module ranges
   found once with GetModuleHandleEx (base) and the image size from its PE header */
static u64 g_prof_exe_lo, g_prof_exe_hi;
typedef struct { u64 lo, hi; char name[40]; } ProfMod;
static ProfMod g_prof_mod[48]; static int g_prof_nmod;
static u64 prof_mod_of(u64 rip) {
    for (int i = 0; i < g_prof_nmod; i++) if (rip >= g_prof_mod[i].lo && rip < g_prof_mod[i].hi) return g_prof_mod[i].lo;
    char nm[260]; u64 b = plat_module_of(rip, nm, sizeof nm);
    if (!b || g_prof_nmod >= 48) return 0;
    u32 lf = *(const u32 *)(b + 0x3C); u64 sz = *(const u32 *)(b + lf + 0x50);
    ProfMod *M = &g_prof_mod[g_prof_nmod]; M->lo = b; M->hi = b + sz;
    const char *base = nm; for (const char *q = nm; *q; q++) if (*q == '\\' || *q == '/') base = q + 1;
    int k = 0; while (base[k] && k < 39) { M->name[k] = base[k]; k++; } M->name[k] = 0;
    g_prof_nmod++;
    return b;
}
/* t115: for a sample in another module, the first return address on the stack that lies in our exe right after a call
   instruction: which of our functions called into the driver / Windows (an e6_defer wrapper w_X names the Vulkan command).
   The stack is read after the thread runs on (a sample: a value may be stale), never past its committed end. */
static u64 prof_our_caller(u64 rsp) {
    if (!rsp || (rsp & 7)) return 0;
    struct { u64 base, abase; u32 aprot; u16 part, pad; u64 size; u32 state, prot, type, pad2; } mi;
    if (VirtualQuery((const void *)rsp, &mi, sizeof mi) != sizeof mi || mi.state != 0x1000 || (mi.prot & 0x101)) return 0;
    u64 end = mi.base + mi.size; if (end <= rsp) return 0;
    u64 nq = (end - rsp) / 8; if (nq > 4096) nq = 4096;
    const u64 *sp = (const u64 *)rsp; u64 lo = g_prof_exe_lo, hi = g_prof_exe_hi;
    for (u64 q = 0; q < nq; q++) { u64 v = sp[q];
        if (v > lo + 0x1006 && v < hi) { const u8 *c = (const u8 *)v;
            if (c[-5] == 0xE8 || (c[-6] == 0xFF && (c[-5] == 0x15 || (c[-5] & 0xF8) == 0x90)) || (c[-2] == 0xFF && (c[-1] & 0xF8) == 0xD0) || (c[-3] == 0xFF && (c[-2] & 0xF8) == 0x50)) return v - lo; } }
    return 0;
}
static const char *prof_mod_name(u64 b) { for (int i = 0; i < g_prof_nmod; i++) if (g_prof_mod[i].lo == b) return g_prof_mod[i].name; return "(no module)"; }
static ProfT *g_prof_t[MAX_THREADS]; static u64 g_prof_rounds;
/* t115: --profile-replay: the replay runs on the program's own thread (no game threads); it is sampled from the third
   repeat to the last (steady state) */
static void *volatile g_prof_xh; static ProfT *g_prof_x; static volatile int g_prof_x_on, g_prof_x_busy;
static void prof_report(void);
/* one sample of one thread: pause it, read rip / rsp, let it run on, then attribute (game code, our exe by 16-byte block,
   other modules, or the thread's wait / last OS call). t: the game thread (0: the replay thread); i: its index (-1) */
static void prof_one(ProfT *P, void *h, const PThread *t, int i, u8 *ctx) {
    plat_stop_lock();   /* t165w (review 2, N5) */
    if (SuspendThread(h) == 0xFFFFFFFFu) { plat_stop_unlock(); return; }
    for (u64 z = 0; z < 0x40; z++) ctx[z] = 0;
    *(u32 *)(ctx + 0x30) = 0x100001;           /* CONTEXT_CONTROL */
    int ok = GetThreadContext(h, ctx);
    int ix = t ? t->last_ix : 0; const char *wt = t ? t->wait : 0;
    u64 rsp = *(u64 *)(ctx + 0x98);
    ResumeThread(h); plat_stop_unlock();
    if (!ok) return;
    u64 rip = *(u64 *)(ctx + 0xF8);
    int rend = !t || (t->name[0] == 'E' && t->name[1] == '6');   /* the renderer thread (or the replay thread) */
    P->n++;
    int game = (rip >= (u64)g_eboot.base && rip < (u64)g_eboot.base + g_eboot.size) || (g_prx_loaded && rip >= (u64)g_prx.base && rip < (u64)g_prx.base + g_prx.size);
    if (!game && (rip < g_prof_exe_lo || rip >= g_prof_exe_hi)) {   /* t115: in some other module (driver, Windows) */
        P->other++; u64 mb = prof_mod_of(rip); int k = 0;
        while (k < 16 && P->mod_n[k] && P->mod_k[k] != mb) k++;
        if (k < 16) { P->mod_k[k] = mb; P->mod_n[k]++; }
        if (rend || g_opt_profile == 2) {   /* n207: every game thread under --profile-window (job threads' waits inside our recording handlers) */   /* who in our code called into that module (n204: also the game main thread under --profile-window / --profile-play) */
            int mi = 63; for (int q = 0; q < g_prof_nmod; q++) if (g_prof_mod[q].lo == mb) { mi = q; break; }
            u64 key = (prof_our_caller(rsp) << 8 | (u64)mi) + 1; u32 hh = (u32)(key * 0x9E3779B97F4A7C15ull >> 55);
            for (int pr = 0; pr < 64; pr++, hh = (hh + 1) & 511) { if (P->oc_k[hh] == key) { P->oc_n[hh]++; break; } if (!P->oc_k[hh]) { P->oc_k[hh] = key; P->oc_n[hh] = 1; break; } } } }
    if (!game && rip >= g_prof_exe_lo && rip < g_prof_exe_hi) {   /* t107: where in our own code (renderer, HLE) */
        P->host++; u32 k = (u32)((rip - g_prof_exe_lo) >> 4) + 1, hh = (k * 2654435761u >> 20) & (PROF_HOST - 1);
        for (int pr = 0; pr < 64; pr++, hh = (hh + 1) & (PROF_HOST - 1)) { if (P->hk[hh] == k) { P->hn[hh]++; break; } if (!P->hk[hh]) { P->hk[hh] = k; P->hn[hh] = 1; break; } } }
    if (game) {
        P->game++;
        u64 k = rip >> 6; u32 hh = (u32)(k * 0x9E3779B97F4A7C15ull >> 53) & (PROF_SPOTS - 1);
        for (int pr = 0; pr < 64; pr++, hh = (hh + 1) & (PROF_SPOTS - 1)) {
            if (P->spot_k[hh] == k) { P->spot_n[hh]++; break; }
            if (!P->spot_k[hh]) { P->spot_k[hh] = k; P->spot_n[hh] = 1; break; }
        }
    } else if (wt) {
        int k = 0; while (k < 32 && P->wn[k] && P->wn[k] != wt) k++;
        if (k < 32) { P->wn[k] = wt; P->wc[k]++; }
    } else P->imp[ix >= 0 && ix <= N_IMPORTS ? ix : 0]++;
    if (!game && i == 0) {   /* main thread outside game code: which game call site led here (first game return address on the stack) */
        const u64 *sp = (const u64 *)rsp; u64 lo = (u64)g_eboot.base, hi = lo + g_eboot.size, site = 0;
        for (int q = 0; q < 2048 && rsp; q++) { u64 v = sp[q]; if (v > lo + 6 && v < hi) { const u8 *c = (const u8 *)v; if (c[-5] == 0xE8 || (c[-6] == 0xFF && c[-5] == 0x15) || c[-2] == 0xFF || c[-3] == 0xFF) { site = v; break; } } }
        if (site) { u32 hh = (u32)(site * 0x9E3779B97F4A7C15ull >> 56); for (int pr = 0; pr < 256; pr++, hh = (hh + 1) & 255) { if (P->cs_k[hh] == site) { P->cs_n[hh]++; break; } if (!P->cs_k[hh]) { P->cs_k[hh] = site; P->cs_n[hh] = 1; break; } } }
    }
}
static void prof_thread(void *arg) {
    (void)arg;
    static __attribute__((aligned(16))) u8 ctx[1232];
    for (;;) {
        plat_sleep_ms(g_opt_profile == 2 ? 4 : 2);
        if (g_opt_profile == 3) {   /* t115: the replay thread, while prof_replay_begin .. prof_replay_end */
            __atomic_store_n(&g_prof_x_busy, 1, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&g_prof_x_on, __ATOMIC_SEQ_CST) && g_prof_xh && g_prof_x) { g_prof_rounds++; prof_one(g_prof_x, g_prof_xh, 0, -1, ctx); }
            __atomic_store_n(&g_prof_x_busy, 0, __ATOMIC_SEQ_CST);
            continue;
        }
        if (g_flips < g_prof_lo || !g_prof_rounds) wts_prof_snap();   /* n205 WTSPROF: the window's start values */
        if (g_flips < g_prof_lo) continue;
        if (g_flips >= g_prof_lo + g_prof_len) {   /* window over: report it; --profile-play goes on with the next one */
            if (g_opt_profile != 2) return;
            prof_report();
            for (int i = 0; i < MAX_THREADS; i++) if (g_prof_t[i]) h_memset(g_prof_t[i], 0, sizeof(ProfT));
            g_prof_rounds = 0; g_prof_lo = g_flips;
            continue;
        }
        g_prof_rounds++;
        int nt = g_nthreads;
        for (int i = 0; i < nt; i++) {
            PThread *t = g_threads[i];
            if (!t || !t->host || t->done) continue;
            if (!g_prof_t[i]) { g_prof_t[i] = (ProfT *)calloc(1, sizeof(ProfT)); if (!g_prof_t[i]) continue; }
            prof_one(g_prof_t[i], t->host, t, i, ctx);
        }
    }
}
static void prof_start(void) {
    if (!g_opt_profile || g_opt_profile == 3) return;
    { char en[260]; u64 eb = plat_module_of((u64)(void *)prof_start, en, sizeof en);   /* our exe's extent (SizeOfImage) */
      if (eb) { u32 lf = *(const u32 *)(eb + 0x3C); g_prof_exe_lo = eb; g_prof_exe_hi = eb + *(const u32 *)(eb + lf + 0x50); } }
    pt_create(prof_thread, 0, 0x40000); }
/* t156: replay watchdog. A replay that makes no progress (no capture record read, no pipeline compile finished) for
   --replay-watchdog seconds (120 by default) reports where the replay thread and every pipeline compiler thread are -
   the instruction (module+offset; exe+offset is named by UntilDawn.map) and the first return addresses into our exe on
   its stack - then ends the program with exit code 5, so the benchmark script runs the replay again instead of waiting
   for someone to close it. A replay has no game threads, so the stall report of play (stall_watch) never runs there. */
static void *g_rwd_main; static u64 g_rwd_exe_lo, g_rwd_exe_hi;
static void rwd_where(u64 a) {
    if (a >= g_rwd_exe_lo && a < g_rwd_exe_hi) { say("exe+"); say_hex(a - g_rwd_exe_lo); return; }
    char nm[260]; u64 b = plat_module_of(a, nm, sizeof nm);
    if (!b) { say_hex(a); return; }
    const char *base = nm; for (const char *q = nm; *q; q++) if (*q == '\\' || *q == '/') base = q + 1;
    say(base); say("+"); say_hex(a - b);
}
static void rwd_one(const char *name, int ix, void *h) {
    static __attribute__((aligned(16))) u8 ctx[1232]; u64 ret[12]; int nr = 0;
    say("  ["); say(name); if (ix >= 0) say_dec(ix); say("]");
    if (!h) { say(" (no handle)\n"); return; }
    for (u64 z = 0; z < 0x40; z++) ctx[z] = 0;
    *(u32 *)(ctx + 0x30) = 0x100001;           /* CONTEXT_CONTROL */
    plat_stop_lock();   /* t165w (review 2, N5) */
    if (SuspendThread(h) == 0xFFFFFFFFu) { plat_stop_unlock(); say(" (could not pause it)\n"); return; }
    int ok = GetThreadContext(h, ctx);
    u64 rip = *(u64 *)(ctx + 0xF8), rsp = *(u64 *)(ctx + 0x98);
    if (ok && rsp && !(rsp & 7)) {   /* (read while it is paused: the stack cannot change under us) */
        struct { u64 base, abase; u32 aprot; u16 part, pad; u64 size; u32 state, prot, type, pad2; } mi;
        if (VirtualQuery((const void *)rsp, &mi, sizeof mi) == sizeof mi && mi.state == 0x1000 && !(mi.prot & 0x101)) {
            u64 end = mi.base + mi.size, nq = end > rsp ? (end - rsp) / 8 : 0; if (nq > 8192) nq = 8192;
            const u64 *sp = (const u64 *)rsp;
            for (u64 q = 0; q < nq && nr < 12; q++) { u64 v = sp[q];
                if (v > g_rwd_exe_lo + 0x1006 && v < g_rwd_exe_hi) { const u8 *c = (const u8 *)v;
                    if (c[-5] == 0xE8 || (c[-6] == 0xFF && (c[-5] == 0x15 || (c[-5] & 0xF8) == 0x90)) || (c[-2] == 0xFF && (c[-1] & 0xF8) == 0xD0) || (c[-3] == 0xFF && (c[-2] & 0xF8) == 0x50)) ret[nr++] = v; } } } }
    ResumeThread(h); plat_stop_unlock();
    if (!ok) { say(" (no context)\n"); return; }
    say(" at "); rwd_where(rip); say("\n    returns into our code:");
    for (int k = 0; k < nr; k++) { say(" "); rwd_where(ret[k]); }
    say(nr ? "\n" : " (none found)\n");
}
static void rwd_thread(void *arg) {
    (void)arg; u64 last = ~0ull, since = plat_ticks(), f = plat_ticks_per_sec();
    for (;;) {
        plat_sleep_ms(1000);
        u64 now = plat_ticks(), p = g_rwd_prog + (u64)__atomic_load_n(&g_pj_done, __ATOMIC_ACQUIRE);
        if (p != last) { last = p; since = now; continue; }
        if ((now - since) / f < (u64)g_rwd_secs) continue;
        say("\n>>> replay watchdog (t156): no progress for "); say_dec(g_rwd_secs); say(" s - where the replay is:\n");
        say("  pipeline jobs queued "); say_dec((i64)g_pj_queued); say(", taken "); say_dec((i64)g_pj_claimed); say(", finished "); say_dec((i64)g_pj_done);
        say("; capture records read "); say_dec((i64)g_rwd_prog); say("\n");
        rwd_one("replay thread", -1, g_rwd_main);
        for (int i = 0; i < g_pj_threads && i < PJOB_THREADS_MAX; i++) rwd_one("pipeline compiler ", i, g_pj_th[i]);
        say(">>> end of watchdog report: the replay is ended (exit code 5)\n");
        vl("  replay watchdog (t156): no progress for "); vl_d(g_rwd_secs); vl(" s; the replay was ended (report in the console output)\n");
        plat_log_flush(0, 5000, 1);
        TerminateProcess((void *)(intptr_t)-1, 5);
        return;
    }
}
static void rwd_start(void) {
    if (g_rwd_secs <= 0 || g_rwd_main) return;
    { char en[260]; u64 eb = plat_module_of((u64)(void *)rwd_start, en, sizeof en);
      if (eb) { u32 lf = *(const u32 *)(eb + 0x3C); g_rwd_exe_lo = eb; g_rwd_exe_hi = eb + *(const u32 *)(eb + lf + 0x50); } }
    g_rwd_main = pt_self_handle();
    pt_create(rwd_thread, 0, 0x40000);
}
/* t115: --profile-replay (called by the replay from its second repeat to the last) */
static void prof_replay_begin(void) {
    if (g_opt_profile != 3 || g_prof_x) return;
    { char en[260]; u64 eb = plat_module_of((u64)(void *)prof_start, en, sizeof en);
      if (eb) { u32 lf = *(const u32 *)(eb + 0x3C); g_prof_exe_lo = eb; g_prof_exe_hi = eb + *(const u32 *)(eb + lf + 0x50); } }
    g_prof_x = (ProfT *)calloc(1, sizeof(ProfT)); g_prof_xh = pt_self_handle();
    if (!g_prof_x || !g_prof_xh) { say("profile: could not start (no memory or thread handle)\n"); return; }
    __atomic_store_n(&g_prof_x_on, 1, __ATOMIC_SEQ_CST);
    pt_create(prof_thread, 0, 0x40000);
}
static void prof_replay_end(void) {
    if (g_opt_profile != 3 || !__atomic_load_n(&g_prof_x_on, __ATOMIC_SEQ_CST)) return;
    __atomic_store_n(&g_prof_x_on, 0, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&g_prof_x_busy, __ATOMIC_SEQ_CST)) SwitchToThread();   /* (a sample in progress finishes first) */
    prof_report();
}
static void prof_report_one(ProfT *P, const char *name, int i);
static u64 g_wtsp0[2 * WTS_CL + 2], g_wtsp_f0;   /* n205 WTSPROF (dev diagnostic): write-tracking OS query time per client over the profile window */
static void wts_prof_snap(void) { for (u32 c = 0; c < WTS_CL; c++) { g_wtsp0[c] = g_wts_os_t[c]; g_wtsp0[WTS_CL + c] = g_wts_os_n[c]; } g_wtsp0[2 * WTS_CL] = g_wts_spin_t; g_wtsp0[2 * WTS_CL + 1] = g_wts_spin_n; g_wtsp_f0 = g_flips; }
static void wts_prof_say(void) {
    u64 hz = plat_ticks_per_sec(), fl = g_flips > g_wtsp_f0 ? g_flips - g_wtsp_f0 : 1; if (!hz) hz = 1;
    say("\n  n205 WTSPROF write-tracking OS queries (GetWriteWatch with reset, any thread) over the window ("); say_dec((i64)fl); say(" flips): per client calls / ms total / us per flip:");
    static const char *const nm[WTS_CL] = {" 0 (E6-platform / WWSKIP / IMMUT / FRESHSKIP arming)", " 1 (ngf_mem GPU-written check)", " 2 (RMIR read mirror)"};
    for (u32 c = 0; c < WTS_CL; c++) { u64 t = g_wts_os_t[c] - g_wtsp0[c], n = g_wts_os_n[c] - g_wtsp0[WTS_CL + c];
        say("\n    client"); say(nm[c]); say(": "); say_dec((i64)n); say(" / "); say_dec((i64)(t * 1000 / hz)); say(" / "); say_dec((i64)(t * 1000000 / hz / fl)); }
    { u64 t = g_wts_spin_t - g_wtsp0[2 * WTS_CL], n = g_wts_spin_n - g_wtsp0[2 * WTS_CL + 1];
      say("\n    lock contended "); say_dec((i64)n); say(" times, spin ms "); say_dec((i64)(t * 1000 / hz)); say(" ("); say_dec((i64)(t * 1000000 / hz / fl)); say(" us per flip)\n"); }
}
static void prof_pct(u64 a, u64 b) { u64 p = b ? a * 1000 / b : 0; say_dec((i64)(p / 10)); say("."); say_dec((i64)(p % 10)); say("%"); }
static void prof_report(void) {
    if (!g_opt_profile || !g_prof_rounds) return;
    wts_prof_say();   /* n205 WTSPROF */
    { char hb[200]; Sb ht = {hb, 0, sizeof hb};   /* t107b: one say() (the renderer thread's perf lines interleaved with the pieces) */
      if (g_opt_profile == 3) { sb_s(&ht, "\n=== where the replay thread spends its time (the repeats after the first, "); sb_d(&ht, (i64)g_prof_rounds); sb_s(&ht, " samples) ===\n"); }
      else { sb_s(&ht, "\n=== where the game threads spend their time (flips "); sb_d(&ht, (i64)g_prof_lo); sb_s(&ht, "-"); sb_d(&ht, (i64)(g_flips < g_prof_lo + g_prof_len ? g_flips : g_prof_lo + g_prof_len));
      sb_s(&ht, ", "); sb_d(&ht, (i64)g_prof_rounds); sb_s(&ht, " samples per thread) ===\n"); } say(hb); }
    if (g_opt_profile == 3) { if (g_prof_x && g_prof_x->n) prof_report_one(g_prof_x, "replay (renderer work)", -1); return; }
    for (int i = 0; i < g_nthreads; i++) {
        ProfT *P = g_prof_t[i]; if (!P || !P->n) continue;
        /* skip threads that only ever sit in one wait */
        u64 top = 0; for (int k = 0; k <= N_IMPORTS; k++) if (P->imp[k] > top) top = P->imp[k];
        if (P->game * 50 < P->n && top * 100 > P->n * 97 && i != 0) continue;
        prof_report_one(P, g_threads[i]->name, i);
    }
}
static void prof_report_one(ProfT *P, const char *name, int i) {
    {
        say("  ["); say(name); say("] game code "); prof_pct(P->game, P->n);
        for (int r = 0; r < 32; r++) {   /* blocked / renderer time, largest first */
            int b = -1; for (int k = 0; k < 32; k++) if (P->wn[k] && P->wc[k] && (b < 0 || P->wc[k] > P->wc[b])) b = k;
            if (b < 0 || P->wc[b] * 100 < P->n) break;
            say(", "); say(P->wn[b]); say(" "); prof_pct(P->wc[b], P->n); P->wc[b] = 0;
        }
        static u8 used[IMP_MAX + 1];
        for (int k = 0; k <= N_IMPORTS; k++) used[k] = 0;
        for (int r = 0; r < 5; r++) {
            int b = -1; for (int k = 0; k <= N_IMPORTS; k++) if (!used[k] && P->imp[k] && (b < 0 || P->imp[k] > P->imp[b])) b = k;
            if (b < 0 || P->imp[b] * 100 < P->n) break;
            used[b] = 1; say(", "); say(b ? g_imports[b - 1].name : "(host code, no OS call yet)"); say(" "); prof_pct(P->imp[b], P->n);
        }
        say("\n");
        if (i == 0) {   /* main thread: game call sites it was in when outside game code */
            say("      main thread outside game code, by calling site:");
            for (int r = 0; r < 6; r++) {
                int b = -1; for (int k = 0; k < 256; k++) if (P->cs_n[k] && (b < 0 || P->cs_n[k] > P->cs_n[b])) b = k;
                if (b < 0) break;
                say(" "); where(P->cs_k[b]); say(" "); prof_pct(P->cs_n[b], P->n); P->cs_n[b] = 0;
            }
            say("\n");
        }
        if (P->other * 20 >= P->n && (i <= 0 || g_opt_profile == 2 || (name[0] == 'E' && name[1] == '6'))) {   /* n207: all threads under --profile-window */   /* t115: time in other modules (the graphics driver, Windows, the C runtime): main and renderer threads */
            say("      other modules "); prof_pct(P->other, P->n); say(":");
            for (int r = 0; r < 8; r++) {
                int b = -1; for (int k = 0; k < 16; k++) if (P->mod_n[k] && (b < 0 || P->mod_n[k] > P->mod_n[b])) b = k;
                if (b < 0 || P->mod_n[b] * 200 < P->n) break;
                say(" "); say(P->mod_k[b] ? prof_mod_name(P->mod_k[b]) : "(no module)"); say(" "); prof_pct(P->mod_n[b], P->n); P->mod_n[b] = 0;
            }
            say("\n");
            int any = 0;
            for (int r = 0; r < 40; r++) {   /* t115: the renderer's calls into other modules, by our calling site (exe+offset of the return address) */
                int b = -1; for (int k = 0; k < 512; k++) if (P->oc_n[k] && (b < 0 || P->oc_n[k] > P->oc_n[b])) b = k;
                if (b < 0 || P->oc_n[b] * 500 < P->n) break;
                if (!any++) say("      other modules by our calling site:");
                u64 key = P->oc_k[b] - 1; u32 mi = (u32)(key & 0xFF);
                say(" "); say(mi < (u32)g_prof_nmod ? g_prof_mod[mi].name : "?"); say("<+"); say_hex(key >> 8); say(" "); prof_pct(P->oc_n[b], P->n); P->oc_n[b] = 0;
            }
            if (any) say("\n");
        }
        if (P->host * 20 >= P->n) {   /* t107: hottest blocks of our own code (exe offsets from the image base; UntilDawn.map names them) */
            say("      our code "); prof_pct(P->host, P->n); say(", hottest 16-byte blocks (exe+offset):");
            for (int r = 0; r < 160; r++) {
                int b = -1; for (int k = 0; k < PROF_HOST; k++) if (P->hn[k] && (b < 0 || P->hn[k] > P->hn[b])) b = k;
                if (b < 0) break;
                say(" +"); say_hex((u64)(P->hk[b] - 1) << 4); say(":"); say_dec((i64)P->hn[b]); P->hn[b] = 0;
            }
            say("\n");
        }
        if (P->game * 20 >= P->n) {   /* hottest game-code spots (64-byte blocks) */
            say("      hottest game code:");
            static u8 su[PROF_SPOTS];
            for (int k = 0; k < PROF_SPOTS; k++) su[k] = 0;
            for (int r = 0; r < 6; r++) {
                int b = -1; for (int k = 0; k < PROF_SPOTS; k++) if (!su[k] && P->spot_n[k] && (b < 0 || P->spot_n[k] > P->spot_n[b])) b = k;
                if (b < 0) break;
                su[b] = 1; say(" "); where(P->spot_k[b] << 6); say(" "); prof_pct(P->spot_n[b], P->n);
            }
            say("\n");
        }
    }
}
/* ---------------- t190: hitch profiler (--hitch-profile [MS]) ----------------
   Only while a frame is late: once HP_START ms have passed since the last flip, every game thread (and the renderer
   thread) is sampled every ~2 ms - game code by 16-byte block, our wait labels / OS calls with the game code that called
   them, other modules (driver, Windows) by module, our own code by 16-byte block. When the frame ends after MS ms or more
   (default 50) the frame's samples are printed per thread ("hitch" lines) and added to a session summary printed at exit.
   Frames that are not late are never sampled (no cost); a late frame costs its samples (~10 us each). */
enum { HP_KEYS = 96, HP_THR = 96, HP_SUM = 512 };
typedef struct { u64 a, b, c[3]; u32 type, n; } HpKey;   /* t190b: c = the game call chain found on the stack */   /* type 1 game code (a = eboot offset), 2 wait (a = label, b = game caller),
                                                      3 OS call (a = import index, b = game caller), 4 other module (a = base),
                                                      5 our code (a = exe offset), 6 prx code (a = offset) */
typedef struct { u32 n, nk; HpKey k[HP_KEYS]; } HpThr;
static int g_opt_hitch; static u32 g_hp_report_ms = 50, g_hp_start_ms = 30; static int g_hp_e6_detail;   /* t196: --hitch-renderer */
static HpThr *g_hp; static HpKey *g_hp_sum; static u32 g_hp_nsum; static u64 g_hp_count, g_hp_ms_total, g_hp_samples;
static const char *g_hp_names[HP_THR];
static void hp_add(HpKey *k, u32 *nk, u32 cap, u32 type, u64 a, u64 b, const u64 *c, u32 n) {
    for (u32 i = 0; i < *nk; i++) if (k[i].type == type && k[i].a == a && k[i].b == b && k[i].c[0] == c[0] && k[i].c[1] == c[1] && k[i].c[2] == c[2]) { k[i].n += n; return; }
    if (*nk < cap) { k[*nk].type = type; k[*nk].a = a; k[*nk].b = b; k[*nk].c[0] = c[0]; k[*nk].c[1] = c[1]; k[*nk].c[2] = c[2]; k[*nk].n = n; (*nk)++; }
}
/* t190b: the game's call chain of a sampled thread - stack scan from rsp for return addresses into the game's code
   (each checked: a call instruction just before it); up to 3, skipping the one already known (b) */
static int hp_is_ret_in(u64 v, u64 lo, u64 hi) {
    if (v < lo + 8 || v >= hi) return 0;
    const u8 *p = (const u8 *)v;
    if (p[-5] == 0xE8) return 1;
    for (int len = 2; len <= 7; len++) { const u8 *q = p - len; if (q[0] == 0xFF && ((q[1] >> 3) & 7) == 2) return 1; if (len >= 3 && (q[0] & 0xF0) == 0x40 && q[1] == 0xFF && ((q[2] >> 3) & 7) == 2) return 1; }
    return 0;
}
static void hp_chain_in(u64 rsp, u64 skip, u64 *c, u64 lo, u64 hi) {
    int n = 0; c[0] = c[1] = c[2] = 0;
    u64 p = rsp & ~7ull, pgend = 0;
    for (int i = 0; i < 4096 && n < 3; i++, p += 8) {
        if (p >= pgend) { if (!plat_readable(p & ~0xfffull, 4096)) break; pgend = (p & ~0xfffull) + 4096; }
        u64 v = *(const u64 *)p;
        if (hp_is_ret_in(v, lo, hi) && v != skip && (!n || c[n - 1] != v - lo)) c[n++] = v - lo; }
}
static void hp_chain(u64 rsp, u64 skip, u64 *c) { hp_chain_in(rsp, skip, c, (u64)g_eboot.base, (u64)g_eboot.base + g_eboot.size); }
static void hp_say_key(const HpKey *k) {
    u64 eb = (u64)g_eboot.base;
    switch (k->type) {
    case 1: say("game eboot+"); say_hex(k->a); break;
    case 6: say("game prx+"); say_hex(k->a); break;
    case 2: say("waiting: "); say((const char *)k->a); if (k->b) { say(" (from eboot+"); say_hex(k->b - eb); say(")"); } break;
    case 3: say("OS call "); say(k->a ? g_imports[k->a - 1].name : "(none yet)"); if (k->b) { say(" (from eboot+"); say_hex(k->b - eb); say(")"); } break;
    case 4: say("in "); say(prof_mod_name(k->a)); if (k->b) { say(" (last OS call from eboot+"); say_hex(k->b - eb); say(")"); } break;
    case 5: say("our code exe+"); say_hex(k->a); break;
    case 8: say("renderer code exe+"); say_hex(k->a); if (k->c[0]) { say(" < exe+"); say_hex(k->c[0]); if (k->c[1]) { say(" < exe+"); say_hex(k->c[1]); } if (k->c[2]) { say(" < exe+"); say_hex(k->c[2]); } } return;
    case 7: say("in "); say(prof_mod_name(k->a)); if (k->c[0]) { say(" < exe+"); say_hex(k->c[0]); if (k->c[1]) { say(" < exe+"); say_hex(k->c[1]); } if (k->c[2]) { say(" < exe+"); say_hex(k->c[2]); } } return;
    default: say("?"); }
    if (k->c[0]) { say(" <"); for (int i = 0; i < 3 && k->c[i]; i++) { say(i ? " < eboot+" : " eboot+"); say_hex(k->c[i]); } }
}
static int g_w50_hph;   /* w50 --hitch-host (dev, OFF) */
static void hp_one(HpThr *H, void *h, PThread *t, u8 *ctx) {
    plat_stop_lock();
    if (SuspendThread(h) == 0xFFFFFFFFu) { plat_stop_unlock(); return; }
    for (u64 z = 0; z < 0x40; z++) ctx[z] = 0;
    *(u32 *)(ctx + 0x30) = 0x100001;
    int ok = GetThreadContext(h, ctx);
    int ix = t->last_ix; const char *wt = t->wait; u64 lret = t->last_ret;
    ResumeThread(h); plat_stop_unlock();
    if (!ok) return;
    u64 rip = *(u64 *)(ctx + 0xF8), rsp = *(u64 *)(ctx + 0x98), eb = (u64)g_eboot.base, ch[3];
    H->n++; g_hp_samples++;
    if (rip >= eb && rip < eb + g_eboot.size) { hp_chain(rsp, 0, ch); hp_add(H->k, &H->nk, HP_KEYS, 1, (rip - eb) & ~15ull, 0, ch, 1); }
    else if (g_prx_loaded && rip >= (u64)g_prx.base && rip < (u64)g_prx.base + g_prx.size) { hp_chain(rsp, 0, ch); hp_add(H->k, &H->nk, HP_KEYS, 6, (rip - (u64)g_prx.base) & ~15ull, 0, ch, 1); }
    else if (t->name[0] == 'E' && t->name[1] == '6') { ch[0] = ch[1] = ch[2] = 0;   /* the renderer: our own code */
        /* t196 (--hitch-renderer): "translating a submit" is not a wait - it is the renderer at work, and in the three
           sessions of bench/results_dev it is all the profile says about 97 of the 126 hitch frames that were not
           diagnostics keys. With the option the sample is filed by where the renderer is: our code by 256-byte block
           with our callers from the stack (type 8), another module (the driver, Windows) with our callers (type 7). */
        if (wt && g_hp_e6_detail && str_eq(wt, "renderer: translating a submit to Vulkan")) wt = 0;
        if (wt) hp_add(H->k, &H->nk, HP_KEYS, 2, (u64)wt, 0, ch, 1);
        else if (g_hp_e6_detail && rip >= g_prof_exe_lo && rip < g_prof_exe_hi) { hp_chain_in(rsp, 0, ch, g_prof_exe_lo, g_prof_exe_hi); hp_add(H->k, &H->nk, HP_KEYS, 8, (rip - g_prof_exe_lo) & ~255ull, 0, ch, 1); }
        else if (rip >= g_prof_exe_lo && rip < g_prof_exe_hi) hp_add(H->k, &H->nk, HP_KEYS, 5, (rip - g_prof_exe_lo) & ~15ull, 0, ch, 1);
        else { hp_chain_in(rsp, 0, ch, g_prof_exe_lo, g_prof_exe_hi); hp_add(H->k, &H->nk, HP_KEYS, 7, prof_mod_of(rip), 0, ch, 1); } }   /* t190b: our callers (exe offsets, the linker map names them) */
    else { hp_chain(rsp, lret, ch);
        if (wt) hp_add(H->k, &H->nk, HP_KEYS, 2, (u64)wt, lret, ch, 1);
        else if (rip >= g_prof_exe_lo && rip < g_prof_exe_hi && g_w50_hph) { hp_chain_in(rsp, 0, ch, g_prof_exe_lo, g_prof_exe_hi); hp_add(H->k, &H->nk, HP_KEYS, 8, (rip - g_prof_exe_lo) & ~255ull, 0, ch, 1); }   /* w50 --hitch-host: a game thread in OUR code: where (256-byte block) + our callers */
        else if (rip >= g_prof_exe_lo && rip < g_prof_exe_hi) hp_add(H->k, &H->nk, HP_KEYS, 3, ix >= 0 && ix <= N_IMPORTS ? (u64)ix : 0, lret, ch, 1);
        else if (g_w50_hph) { hp_chain_in(rsp, 0, ch, g_prof_exe_lo, g_prof_exe_hi); hp_add(H->k, &H->nk, HP_KEYS, 7, prof_mod_of(rip), 0, ch, 1); }   /* w50 (--hitch-host, dev): a game thread in another module (ntdll ...): OUR callers */
        else hp_add(H->k, &H->nk, HP_KEYS, 4, prof_mod_of(rip), lret, ch, 1); }
}
static void hp_print_top(HpKey *k, u32 nk, u32 n, int max) {
    u8 used[HP_SUM] = {0};
    for (int r = 0; r < max; r++) { int b = -1; for (u32 i = 0; i < nk; i++) if (!used[i] && (b < 0 || k[i].n > k[b].n)) b = (int)i;
        if (b < 0 || k[b].n * 50 < n) break;   /* under 2 % */
        used[b] = 1; say(r ? "; " : " "); hp_say_key(&k[b]); say(" "); say_dec((i64)(k[b].n * 100 / (n ? n : 1))); say("%"); }
}
static void hp_finish(u64 flip, u64 ms) {
    g_hp_count++; g_hp_ms_total += ms;
    say("    hitch (t190): frame "); say_dec((i64)flip); say(" took "); say_dec((i64)ms); say(" ms; where the threads were in its late part (samples ~2 ms apart):\n");
    for (int i = 0; i < HP_THR; i++) { HpThr *H = &g_hp[i]; if (!H->n) continue;
        { u32 top = 0; for (u32 q = 0; q < H->nk; q++) if (H->k[q].n > top) top = H->k[q].n;
          const char *nm = g_hp_names[i] ? g_hp_names[i] : "?"; int key = i == 0 || (nm[0] == 'E' && nm[1] == '6') || (nm[0] == 'L' && nm[1] == 'u');
          if (key || top * 20 < H->n * 19) { say("      ["); say(nm); say("] "); say_dec((i64)H->n); say(":"); hp_print_top(H->k, H->nk, H->n, g_hp_e6_detail && nm[0] == 'E' && nm[1] == '6' ? 10 : 5); say("\n"); } }
        for (u32 q = 0; q < H->nk; q++) { HpKey *K = &H->k[q]; u32 tmp = g_hp_nsum;
            /* session summary per thread name: key b holds the caller for waits / OS calls; thread name folded into the type's high bits by index */
            hp_add(g_hp_sum, &tmp, HP_SUM, K->type | (u32)i << 8, K->a, K->b, K->c, K->n); g_hp_nsum = tmp; }
        H->n = 0; H->nk = 0; }
}
static void hp_report(void) {
    if (!g_opt_hitch || !g_hp_sum) return;
    say("\n=== hitch profile (t190): "); say_dec((i64)g_hp_count); say(" frames of "); say_dec(g_hp_report_ms); say(" ms or more, "); say_dec((i64)(g_hp_ms_total / 1000)); say(" s in all, ");
    say_dec((i64)g_hp_samples); say(" samples ===\n");
    for (int i = 0; i < HP_THR; i++) { HpKey tmp[HP_SUM]; u32 nk = 0, n = 0;
        for (u32 q = 0; q < g_hp_nsum; q++) if ((g_hp_sum[q].type >> 8) == (u32)i) { tmp[nk] = g_hp_sum[q]; tmp[nk].type &= 0xff; n += tmp[nk].n; nk++; }
        if (!n) continue;
        say("  ["); say(g_hp_names[i] ? g_hp_names[i] : "?"); say("] "); say_dec((i64)n); say(" samples:"); hp_print_top(tmp, nk, n, 10); say("\n"); }
}
static void hp_thread(void *arg) {
    (void)arg; static __attribute__((aligned(16))) u8 ctx[1232];
    u64 f = plat_ticks_per_sec(), cur = ~0ull, fstart = 0; int active = 0;
    for (;;) {
        plat_sleep_ms(2);
        u64 fl = __atomic_load_n(&g_flips, __ATOMIC_ACQUIRE);
        if (fl != cur) {   /* a flip happened: the frame we sampled (if any) has ended */
            if (active) { u64 end = g_frame_tick, ms = end > fstart ? (end - fstart) * 1000 / f : 0; if (ms >= g_hp_report_ms) hp_finish(cur + 1, ms); else for (int i = 0; i < HP_THR; i++) { g_hp[i].n = 0; g_hp[i].nk = 0; } }
            cur = fl; active = 0; fstart = g_frame_tick; }
        u64 now = plat_ticks();
        if (now <= fstart || (now - fstart) * 1000 / f < g_hp_start_ms) continue;
        /* w5_fast: a frame that never ends was never reported (hp_finish runs at the next flip) - after 8 s without a flip,
           and every 30 s from then on, where the threads have been since (label policy 4 stalls: Chapter 1 flip 4832) */
        { static u64 st_flip = ~0ull, st_next; if (st_flip != cur) { st_flip = cur; st_next = fstart + 8 * f; }
          if (active && cur > 300 && now >= st_next && !g_finishing) { st_next = now + 30 * f;   /* (w6_fast: not while the program is ending - every run printed one after its last flip) */
              say("*** no flip for "); say_dec((i64)((now - fstart) / f)); say(" s after flip "); say_dec((i64)cur); say(" (w5_fast); where the threads were (samples ~2 ms apart, since the last such report):\n");
              for (int i = 0; i < HP_THR; i++) { HpThr *H = &g_hp[i]; if (!H->n) continue; const char *nm = g_hp_names[i] ? g_hp_names[i] : "?";
                  u32 top = 0; for (u32 q = 0; q < H->nk; q++) if (H->k[q].n > top) top = H->k[q].n;
                  int key = i == 0 || (nm[0] == 'E' && nm[1] == '6') || nm[0] == '(' || top * 20 < H->n * 19;
                  if (key) { say("      ["); say(nm); say("] "); say_dec((i64)H->n); say(":"); hp_print_top(H->k, H->nk, H->n, 10); say("\n"); }
                  H->n = 0; H->nk = 0; }
              if (g_hp_stall_fn) g_hp_stall_fn(); } }
        active = 1;
        int nt = g_nthreads; if (nt > HP_THR) nt = HP_THR;
        for (int i = 0; i < nt; i++) { PThread *t = g_threads[i]; if (!t || !t->host || t->done) continue; g_hp_names[i] = t->name; hp_one(&g_hp[i], t->host, t, ctx); }
    }
}
static u64 lbl_dn(void) { return g_draws + g_dispatches; }   /* w5_fast (--label-trailing) */
static void hp_start(void) {
    if (!g_opt_hitch || g_hp) return;
    g_hp = (HpThr *)calloc(HP_THR, sizeof(HpThr)); g_hp_sum = (HpKey *)calloc(HP_SUM, sizeof(HpKey)); if (!g_hp || !g_hp_sum) return;
    if (!g_prof_exe_lo) { char en[260]; u64 eb = plat_module_of((u64)(void *)hp_start, en, sizeof en);
      if (eb) { u32 lf = *(const u32 *)(eb + 0x3C); g_prof_exe_lo = eb; g_prof_exe_hi = eb + *(const u32 *)(eb + lf + 0x50); } }
    say("  hitch profiler on (t190, --hitch-profile): frames of "); say_dec(g_hp_report_ms); say(" ms or more are reported with where every thread was after "); say_dec(g_hp_start_ms); say(" ms\n");
    pt_create(hp_thread, 0, 0x40000);
}
#else
static void hp_start(void) {}
static void hp_report(void) {}
static void prof_start(void) {}
static void prof_report(void) {}
static void prof_replay_begin(void) {}
static void prof_replay_end(void) {}
#endif
static void e5_print_gpu_summary(void) {
    hk_finish();
    prof_report(); hp_report();
    e5_print_top_calls();
    say("\n=== GPU capture ===\nflips "); say_dec((i64)g_flips); say(", submits "); say_dec((i64)g_submits);
    say(", draws "); say_dec((i64)g_draws); say(", dispatches "); say_dec((i64)g_dispatches);
    say("\nunique shaders "); say_dec(g_nshaders); say(" ("); say_dec((i64)g_shader_bytes); say(" bytes)");
#ifndef UD_NO_E6
    say(", distinct registers: context "); say_dec(count_set(g_reg_ctx, 0x400)); say(", SH "); say_dec(count_set(g_reg_sh, 0x400));
    say(", uconfig "); say_dec(count_set(g_reg_ucfg, 0x4000));
    say("\nfake-GPU label writes "); say_dec((i64)g_label_writes); say(", EOP interrupts "); say_dec((i64)g_eop_irqs);
    say(", unparseable streams "); say_dec((i64)g_bad_streams);
#endif
    if (g_n_aq_items) { u64 f = plat_ticks_per_sec() / 1000; if (!f) f = 1; say("\nasynchronous submits (t107g): "); say_dec((i64)g_n_aq_items); say(" calls queued, the game waited for the renderer ");
        say_dec((i64)g_n_aq_waits); say(" times ("); say_dec((i64)(g_t_aqwait / f)); say(" ms), the renderer waited for the game "); say_dec((i64)(g_t_aqidle / f)); say(" ms, run on the game's thread instead "); say_dec((i64)g_n_aq_sync); }
    else say(g_opt_aq ? "" : "\nasynchronous submits: off (--sync-submit)");
    say("\ngraph programs resolved by name (dlsym): "); say_dec(g_dlsym_ok); say(", not found "); say_dec(g_dlsym_fail);
    say(", sound-device buffers "); say_dec((i64)g_audio_dev_buffers); say(" (peak level "); say_dec((i64)g_audio_peak); say("/1000)"); say(", fibers "); say_dec(g_fibers_created); say(" ("); say_dec((i64)g_fiber_runs); say(" runs), audio buffers "); say_dec((i64)g_audio_buffers_total);
    say("\ndetails: "); say(g_cap_dir); say(NOE6_ON ? "\\frames.csv, shaders.csv\n" : "\\pm4_summary.txt, frames.csv, shaders.csv\n");
}
static void audio_diag_finish(void);   /* e5_audio.c, w27_audio */
static int g_opt_exit_terminate;   /* w25_fix (--exit-terminate): a normal stop ends with TerminateProcess (no DLL unload) */
/* w25_fix (--exit-watchdog S): if the stop has not ended the process S seconds after it began (drhill_log_01 / 02: the
   report stopped after the thread sample and the window had to be killed), the log says which part it was in and the
   process ends (exit code 6) */
static int g_opt_exit_wd; static volatile int g_exit_stage;
static const char *const k_exit_stage[] = {"start", "capture writer", "report files", "thread sample", "GPU summary", "renderer report", "fatal hook", "process exit"};
#ifdef _WIN32
__declspec(dllimport) void *WINAPI GetCurrentProcess(void); __declspec(dllimport) void *WINAPI GetCurrentThread(void);
__declspec(dllimport) void *WINAPI GetModuleHandleA(const char *); __declspec(dllimport) void *WINAPI GetProcAddress(void *, const char *);
typedef void *(WINAPI *ExwLookup)(u64, u64 *, void *); typedef void *(WINAPI *ExwUnwind)(u32, u64, u64, void *, void *, void **, u64 *, void *);
typedef int (WINAPI *ExwDup)(void *, void *, void *, void **, u32, int, u32);   /* (kernel32 exports, resolved at run time: not in the link set) */
static ExwLookup g_exw_look; static ExwUnwind g_exw_unw;
static void *g_exit_th;   /* w60_216: the stopping thread (duplicated handle), for the watchdog's stack samples */
static void exit_wd_stack(void) {   /* w60_216 diag (N378-N380 stop hangs): the stopping thread's native call stack from the unwind
                                       tables, 3 samples; collected while it is suspended, printed after it runs on (no locks held) */
    static __attribute__((aligned(16))) u8 ctx[1232]; u64 pcs[24];
    for (int k = 0; k < 3 && g_exit_th; k++) {
        int n = 0;
        if (SuspendThread(g_exit_th) == 0xFFFFFFFFu) return;
        for (u64 z = 0; z < sizeof ctx; z++) ctx[z] = 0;
        *(u32 *)(ctx + 0x30) = 0x10000B;   /* CONTEXT_FULL */
        if (GetThreadContext(g_exit_th, ctx)) {
            for (u64 rip = *(u64 *)(ctx + 0xF8); n < 24 && rip; rip = *(u64 *)(ctx + 0xF8)) {
                pcs[n++] = rip; u64 base = 0; void *fe = g_exw_look ? g_exw_look(rip, &base, 0) : 0;
                if (fe && g_exw_unw) { void *hd = 0; u64 ef = 0; g_exw_unw(0, base, rip, fe, ctx, &hd, &ef, 0); }
                else { u64 sp = *(u64 *)(ctx + 0x98); *(u64 *)(ctx + 0xF8) = *(u64 *)sp; *(u64 *)(ctx + 0x98) = sp + 8; } } }
        ResumeThread(g_exit_th);
        say("    stopping thread, sample "); say_dec(k + 1); say(":");
        for (int i = 0; i < n; i++) { char nm[260]; u64 mb = plat_module_of(pcs[i], nm, sizeof nm); const char *b = nm; for (const char *q = nm; *q; q++) if (*q == '\\' || *q == '/') b = q + 1;
            say(" "); if (mb) { say(b); say("+"); say_hex(pcs[i] - mb); } else { say("?"); say_hex(pcs[i]); } }
        say("\n"); plat_log_flush(0, 2000, 1); plat_sleep_ms(300);
    }
}
static WINAPI u32 exit_wd_thread(void *arg) {
    (void)arg; plat_sleep_ms((u32)g_opt_exit_wd * 1000u);
    int st = g_exit_stage; say("\n*** exit watchdog (w25_fix): the stop did not finish within "); say_dec(g_opt_exit_wd); say(" s; it was in: ");
    say(st >= 0 && st < 8 ? k_exit_stage[st] : "?"); say(" - ending the process\n"); plat_log_flush(0, 3000, 1);
    exit_wd_stack();   /* w60_216 */
    TerminateProcess((void *)(intptr_t)-1, 6); return 0; }
#endif
static void e5_finish(const char *why) {
    if (__atomic_exchange_n(&g_finishing, 1, __ATOMIC_ACQ_REL)) { for (;;) plat_sleep_ms(1000); }
    s4_on_finish();   /* w46_m9_3: S4 flip waits end now (no flip completes once the exit runs; a2 / a1 Q28 timeout) */
#ifdef _WIN32
    if (g_opt_exit_wd > 0) { void *k32 = GetModuleHandleA("kernel32.dll"); ExwDup dup = k32 ? (ExwDup)GetProcAddress(k32, "DuplicateHandle") : 0;   /* w60_216 */
        if (k32) { g_exw_look = (ExwLookup)GetProcAddress(k32, "RtlLookupFunctionEntry"); g_exw_unw = (ExwUnwind)GetProcAddress(k32, "RtlVirtualUnwind"); }
        if (dup) dup(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_exit_th, 0, 0, 2 /* SAME_ACCESS */); CreateThread(0, 1u << 16, (void *)exit_wd_thread, 0, 0, 0); }
#endif
    say("\n>>> stopping: "); say(why); say("\n");
    plat_log_flush(0, 2000, 1);   /* t165: the stop reason on disk at once (a stop that hangs later is then visible) */
    g_normal_exit = 1;   /* the player closed the game / the frame limit: no error message */
    audio_diag_finish();   /* w27_audio: --audio-diag summary, CSV / WAV closed */
    SAY_ATOMIC(vo_frame_report());   /* w46 S5 step 2 (--ngf-vo, dev) */
    SAY_ATOMIC(ngf_only_report());   /* w46 M9 R4 proof (--ngf-only, dev) */
#ifdef UD_NO_E6
    SAY_ATOMIC(noe6_report());   /* w36 noe6 experiment */
#endif
    SAY_ATOMIC(ud_wnote_say());   /* w46 M7 item 2 (--ud-wnote, dev) */
    SAY_ATOMIC(vo_hrwait_say());   /* w46 M7 item 3 (--pace-hrtimer, dev) */
    SAY_ATOMIC(nfl_report());   /* w46 M8 item 2 (--ngf-flog, dev) */
    SAY_ATOMIC(vo_whide_say());   /* w46 M8 (--win-hide-flips, dev) */
#ifndef UD_NO_E6   /* w50 N1: E6 frame log / replay capture writer are not in the production build */
    flog_drain(1);   /* w31_perf --frame-log: the rest of the frame log */
    g_exit_stage = 1; rc_wait_writer();
#endif
    say("    (stopping: capture writer idle)\n"); plat_log_flush(0, 2000, 1);
    g_exit_stage = 2; e5_write_report();
    say("    (stopping: report files written)\n"); plat_log_flush(0, 2000, 1);
    say("\nwhere each game thread is now:");
    g_exit_stage = 3; sample_other_threads();
    if (g_opt_exit_wd) { say("    (stopping: threads sampled)\n"); plat_log_flush(0, 2000, 1); }
    g_exit_stage = 4; e5_print_gpu_summary();
    if (g_opt_exit_wd) { say("    (stopping: GPU summary written)\n"); plat_log_flush(0, 2000, 1); }
    g_exit_stage = 5;
#ifndef UD_NO_E6
    vkr_report();   /* (E6 renderer report: not in the production build) */
#endif
    g_exit_stage = 6; if (g_on_fatal) g_on_fatal();
    g_exit_stage = 7;
    if (g_opt_exit_terminate) { say("    (stopping: --exit-terminate: ending the process without unloading the system libraries)\n"); g_plat_hard_exit = 1; }   /* w25_fix: F11_bonus hung in ExitProcess after this point for 40 min */
    plat_exit(0);
}
static void e5_window_closed(void) { e5_finish("window closed by user"); }
/* stall watchdog: when no frame reaches the screen for 8 s, report where every game thread is (once per stall, then
   every 60 s) - the frame-based tools (capture key, long-frame lines) cannot run while frames are not coming */
static void stall_watch(void *arg) {
    (void)arg; u64 last = 0, since = plat_ticks(), f = plat_ticks_per_sec(); int reports = 0;
    for (;;) {
        plat_sleep_ms(1000);
        if (g_finishing) return;
        u64 now = plat_ticks(), fl = g_flips;
        if (fl != last) { last = fl; since = now; reports = 0; continue; }
        if (!fl) continue;
        u64 secs = (now - since) / f;
        if ((reports == 0 && secs >= 8) || (reports > 0 && secs >= 8 + 60ull * (u64)reports)) {
            say("\n>>> no new frame for "); say_dec((i64)secs); say(" s (last flip "); say_dec((i64)fl); say("): where each game thread is"); 
            sample_other_threads();
            say(">>> end of stall report\n");
            reports++;
        }
    }
}
static PMutex g_save_lock, g_np_lock, g_audio_lock;
/* replay (e6_capture.c): a captured compute doorbell, with the queue as it was */
static void rc_replay_doorbell(u32 vq, u32 *ring, u32 size_dw, u32 last, u32 next) {
    if (vq < 1 || vq > 64) return;
    CQueue *q = &g_cq[vq - 1]; q->used = 1; q->ring = ring; q->size_dw = size_dw; q->rptr = 0; q->last = last;
    gn_dingdong(vq, next);
}
static void e5_init(void) {
    g_rc_submit_fn = submit_impl; g_rc_doorbell_fn = rc_replay_doorbell; g_rc_ce_ram = g_ce_ram;
    pm_init(&g_gpu_lock); pm_init(&g_save_lock); pm_init(&g_np_lock); pm_init(&g_audio_lock);
    if (!g_note_lock_init) { g_note_lock_init = 1; pm_init(&g_note_lock); }
    plat_timer_1ms();
    libc_tables_init();
    plat_mkdir(g_cap_dir);
    { char p[256]; Sb s = {p, 0, sizeof p}; sb_s(&s, g_cap_dir); sb_s(&s, "/shaders"); plat_mkdir(p); }
    g_on_window_close = e5_window_closed;
    pt_create(stall_watch, 0, 1u << 20);
#ifndef UD_NO_E6
    frame_begin(1);   /* (E6 frame dumps) */
#endif
    mem_register(g_eboot.base, g_eboot.size + 0x100000);
}

/* ---------------- network: no companion app ever connects ---------------- */
static SYSV int net_accept_block(int s, void *addr, u32 *alen) {
    TRACE("sceNetAccept", s, addr, alen);
    for (;;) plat_sleep_ms(1000);     /* a listening socket with no client blocks forever */
    return -1;
}

static const HleEntry g_hle_gpu[] = {
    {"sceNetAccept", (void *)net_accept_block},
    {"sceVideoOutOpen", (void *)vo_open}, {"sceVideoOutClose", (void *)vo_close}, {"sceVideoOutSetBufferAttribute", (void *)vo_set_attr},
    {"sceVideoOutRegisterBuffers", (void *)vo_register}, {"sceVideoOutSetFlipRate", (void *)vo_set_flip_rate},
    {"sceVideoOutAddFlipEvent", (void *)vo_add_flip_event}, {"sceVideoOutGetFlipStatus", (void *)vo_get_flip_status},
    {"sceVideoOutGetVblankStatus", (void *)vo_get_vblank_status}, {"sceVideoOutGetResolutionStatus", (void *)vo_get_res_status},
    {"sceVideoOutSetWindowModeMargins", (void *)vo_ok}, {"sceVideoOutGetDeviceCapabilityInfo_", (void *)vo_ok},
    {"sceGnmSetVsShader", (void *)gn_set_vs}, {"sceGnmSetPsShader", (void *)gn_set_ps}, {"sceGnmSetCsShader", (void *)gn_set_cs},
    {"sceGnmSetEsShader", (void *)gn_set_es}, {"sceGnmSetGsShader", (void *)gn_set_gs}, {"sceGnmSetHsShader", (void *)gn_set_hs},
    {"sceGnmSetLsShader", (void *)gn_set_ls}, {"sceGnmUpdateVsShader", (void *)gn_upd_vs}, {"sceGnmUpdatePsShader", (void *)gn_upd_ps},
    {"sceGnmUpdateHsShader", (void *)gn_upd_hs}, {"sceGnmUpdateGsShader", (void *)gn_upd_gs},
    {"sceGnmSetEmbeddedVsShader", (void *)gn_emb_vs}, {"sceGnmSetEmbeddedPsShader", (void *)gn_emb_ps},
    {"sceGnmInsertWaitFlipDone", (void *)gn_wait_flip}, {"sceGnmInsertSetMarker", (void *)gn_marker},
    {"sceGnmInsertSetColorMarker", (void *)gn_cmarker}, {"sceGnmInsertPushMarker", (void *)gn_push},
    {"sceGnmInsertPushColorMarker", (void *)gn_cpush}, {"sceGnmInsertPopMarker", (void *)gn_pop},
    {"sceGnmDrawInitDefaultHardwareState200", (void *)gn_draw_init}, {"sceGnmDispatchInitDefaultHardwareState", (void *)gn_dispatch_init},
    {"sceGnmSubmitCommandBuffers", (void *)gn_submit}, {"sceGnmSubmitAndFlipCommandBuffers", (void *)gn_submit_flip},
    {"sceGnmRequestFlipAndSubmitDone", (void *)gn_request_flip}, {"sceGnmSubmitDone", (void *)gn_submit_done},
    {"sceGnmAddEqEvent", (void *)gn_add_eq}, {"sceGnmDeleteEqEvent", (void *)gn_del_eq},
    {"sceGnmGetEqEventType", (void *)gn_eq_type}, {"sceGnmGetEqTimeStamp", (void *)gn_eq_time},
    {"sceGnmAreSubmitsAllowed", (void *)gn_one}, {"sceGnmLogicalCuMaskToPhysicalCuMask", (void *)gn_cu_mask},
    {"sceGnmLogicalCuIndexToPhysicalCuIndex", (void *)gn_cu_mask},
    {"sceGnmMapComputeQueue", (void *)gn_map_cq}, {"sceGnmMapComputeQueueWithPriority", (void *)gn_map_cq_prio},
    {"sceGnmUnmapComputeQueue", (void *)gn_unmap_cq}, {"sceGnmDingDong", (void *)gn_dingdong},
    {0, 0}};
