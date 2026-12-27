/* e3_platform.h - tiny host abstraction for E3 (Linux x86-64 / Windows x64 without SDK headers) */
#pragma once
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef signed char i8;
typedef int i32;
typedef long long i64;
#define SYSV __attribute__((sysv_abi))
#define UD_VERSION_SHOW "v0.6.0 Pre-Release 2"   /* what the player sees */
#define UD_VERSION "0.6.0.3"   /* the release this program is (log, file properties, compatibility test) */
/* w28_int: build kind. 1 = a development build (not a release): the updater never checks for, installs over or restores
   such a program (ud_update_main.h, ud_update_hook). A release sets 0 and a plain version number. UD_BUILD_KIND_MARK is
   stored in the program file and searched for by ud_update.exe. */
#define UD_DEV_BUILD 0
#define UD_BUILD_KIND_MARK "UD-BUILD-KIND=" "release"

static u64 g_main_va;
/* w36_feas (developer measurement build, Phase 1): options and hooks, all off unless --feas-* (feas.c) */
static int g_feas_attr, g_feas_up, g_feas_m2, g_feas_sample, g_feas_tex; static int g_feas_surf; static int g_feas_rtpool; static void feas_img_info(unsigned long long addr, unsigned int w, unsigned int h, unsigned int f, int depth); static void feas_tex_img(unsigned long long addr, int depth_or_rt); static void feas_copy_src(unsigned long long src, unsigned long long n, unsigned long long ra); static volatile unsigned long long g_fa_dd_n;
static void feas_classify(void **pg, i64 n, u64 caller); static void feas_wnote(u64 a, u64 n, int kind, u64 caller);
static void feas_libc(u64 d, u64 n, int kind, u64 ra); static void feas_submit(u32 count, void **dcb, u32 *dsz, void **ccb, u32 *csz);
static int g_ngf_res, g_ngf_res_cmp; static int g_nr_tbsync, g_nr_cpcheck; static int g_ngf_c5_tess; static int g_ngf_gs; static int g_w11_tfcull, g_w11_tpc, g_w11_sfetch, g_w11_gsinst, g_w11_gss0;   /* audit w11 (dev, OFF): --ngf-c5-tess-tfcull, --ngf-c5-tess-pc, --ngf-c5-stage-fetch, --ngf-gs-inst, --ngf-gs-s0 */ static int g_ngf_c5_tdraw; static int g_ngf_c5_tdiag, g_ngf_c5_tl1, g_ngf_c5_tflip, g_ngf_c5_ftess, g_ngf_c5_tnops, g_ngf_c5_tzall, g_ngf_c5_recyc; static int g_nsh_shapes; static int g_nsh_spipes; static int g_nsh_lazyb; static int g_nsh_bufm; static int g_nsh_spvd; static int g_nsh_nowr; static int g_nsh_shmask; static int g_nsh_prep; static int g_nsh_pack; static int g_nsh_dcache; static void ngf_res_submit_sync(void); static void ngf_res_flip(void); static void ngf_res_report(void); static void ngf_res_cmp_report(void); static void ngf_res_cmp_e6(unsigned long long addr, unsigned int vkfmt, unsigned int first, unsigned int nlev, const unsigned char *lin, const void *levels, unsigned int bpe);   /* v0.6.0 M-C C2 NGF resources (ngf_res.c / ngf_res_compare.c) */
static int g_ngf_pool_n; static int g_ngf_validate, g_ngf_validate_sync; static int g_ngf_dev_sel; static const char *g_opt_gpu_sel; static const char *g_ngf_vk_prof, *g_ngf_vk_prof_dir;   /* w60_228v (dev, off): --ngf-vk-profile NAME, --ngf-vk-profile-dir DIR */   /* w41_p0 (P0): --ngf-dev-select (dev, off); --gpu / settings gpu (was declared in e6_vk.c) */ static const char *g_pcache_path = "e6_pipeline_cache.bin", *g_pcache_tmp = "e6_pipeline_cache.tmp";   /* (moved from e6_vk.c, w41_p0) the driver pipeline-cache file; UntilDawn.exe: Cache\\vulkan_pipelines.bin; NGF takes its Cache folder from it */ static const char *g_prep_dir;   /* (moved from e6_prep.c, w41_p0) --cache-dir */ static int g_skp_state;   /* (moved from e6_vk.c, w41_p0) STATUS 86: 1 = the game's own skip prompt is in the legal-line movie (ud_skipprompt.c), -1 failed */ static int g_ngf_mrt_int; static int g_ngf_c5_twinfwd; static int g_opt_movie_auto, g_opt_anchor_skip;   /* w60_209 (dev, off): unattended comparison runs */ static unsigned int g_ngf_mem_ramchk; static int g_ngf_mem_wt, g_ngf_mem_wb, g_ngf_mem_gc; static int g_ngf_cube_arr, g_ngf_nocube_arr; static int g_ngf_pool_destroy; static int g_ngf_pool_exit, g_ngf_pool_prio, g_ngf_pool_prio_set; static int g_ngf_pool_nobuild; static int g_ngf_keycheck; static int g_ngf_desc; static int g_ngf_shlife; static void ngf_shlife_bind(unsigned long long code_addr, int stage, unsigned int flip); static unsigned int ngf_shlife_announced(unsigned long long code_addr);   /* v0.6.0 M-C C3 log-only shader lifecycle probe (ngf_shlife.c; --ngf-shlife) */
static unsigned long long g_ngf_c5_probeps = 0x8e7;   /* w60_166; n646 (PR2): starts at the play switch the launchers pass, so a player start has the independent page store */
/* n408 PERF (experimental switches, --ngf-c5-probe-ps): 0x7f1 label points, 0x7f6 bulk classes to 128 MB, 0x7f7 both; 0x7f8-0x7ff = both + one further experiment
   (0x7f8 write-back emit skips ranges with no GPU writer since the last split-point write-back, 0x7f9 the same decision verified without skipping). */
/* n468 COMBINED (agent GROUND, for the user's morning build; every part stays switchable on its own): 0x86f = label rule (n467, as 0x861) + hair-depth repair
   (n461 0x87b + HAIRDEPTH forward on) + PERF 0x7f7 + PERF depth-copy route (0x7fa); 0x86e = the same without the depth-copy route. */
/* n484 (agent OWNER): the owner switches 0x8d0-0x8df run on top of 0x86f (label rule + hair repair + 0x7f7 + depth route); 0x8db / 0x8dc also keep the per-flip light record (as 0x86d) */
#define N484_OW() (g_ngf_c5_probeps >= 0x8d0 && g_ngf_c5_probeps <= 0x8ef)   /* n492: 0x8e0-0x8ef too */
#define N468_ON() (g_ngf_c5_probeps == 0x86f || g_ngf_c5_probeps == 0x86e || g_ngf_c5_probeps == 0x86d || N484_OW())
/* n420 (agent GROUND): the in-memory light record (n465) cost 8-9 ms per flip on the game thread (plat_readable chain every flip call): it is OFF in the combined
   switches 0x86f / 0x86e and ON only with 0x87e, 0x860 and 0x86d (= 0x86f + the record, for the per-cut metric). N420_DZ = the depth-copy route of 0x86f. */
#define N420_REC() (g_ngf_c5_probeps == 0x87e || g_ngf_c5_probeps == 0x860 || g_ngf_c5_probeps == 0x86d || g_ngf_c5_probeps == 0x8db || g_ngf_c5_probeps == 0x8dc)
#define N420_DZ() (g_ngf_c5_probeps == 0x86f || g_ngf_c5_probeps == 0x86d || N484_OW())
#define PF_LBL() (g_ngf_c5_probeps == 0x7f1 || (g_ngf_c5_probeps >= 0x7f7 && g_ngf_c5_probeps <= 0x7ff) || N468_ON())
#define PF_BULK() (g_ngf_c5_probeps == 0x7f6 || (g_ngf_c5_probeps >= 0x7f7 && g_ngf_c5_probeps <= 0x7ff) || N468_ON())
/* w60_235 (--ngf-c5-pipewait, dev, OFF): in the C5 window a draw / dispatch whose pipeline or shader variant is still being
   translated / compiled WAITS for it (bounded) instead of being skipped (BLACKFRAME_ANALYSIS.md: n417b's new shot was never
   drawn; every window skipped 10-35 required draws as 'pipeline not ready'). */
/* x236 (--ngf-xfail, dev, default OFF; DIAGNOSTIC: logging + files only): every shader translation that fails is retried even
   when the SPIR-V cache holds a failure record for it, and is reported with its program (address, code hash, sizes, the FULL
   tracer message with the instruction offsets); the program bytes (code through footer + 32) are written to
   Logs\captures\ngf_xfail_<code hash>.bin for the offline tool; C5-window draws skipped for a FAILED pipeline name their VS / PS. */
static unsigned int g_ngf_xfail;
/* x236_2 (--ngf-progfoot, dev, default OFF; loader bug fix, XLAT_FAIL_ANALYSIS.md): nsh_prog_load reads a program page by page and
   searched every new page for "OrbShdr" even after the program's own footer was found. When that footer straddles a page end
   (footer + 32 past the page) the next page was read and the NEXT program's footer replaced it: wrong code length and slots
   (the 4 PS of N423: "untraced descriptor origin" / "undecodable instruction"). With the option the first footer is kept. */
static unsigned int g_ngf_progfoot;
static unsigned int g_ngf_c5_pipewait; static u64 g_c5_pw_n, g_c5_pw_us, g_c5_pw_max_us, g_c5_pw_to; static unsigned int g_c5_pw_giveup;
/* w60_236 (--ngf-mem-evict, P1C-CAP, dev, OFF; needs --ngf-mem --ngf-mem-gc --ngf-mem-wb): P1_PLAN s4 budget eviction. A kept-region
   span holding GPU-written bytes is released once every GPU write to it was written back to game memory and it was not
   used for 6 flips; a later binding re-uploads it from RAM. */
static int g_ngf_mem_evict;
/* w60_240 (--ngf-mem-evict-age N, dev; default 6 = unchanged): flips a written-back GPU-written span must be unused before it is
   released. N426: the heavy lodge shot writes ~25 MB of new GPU buffers per flip; 6 flips of retention > 128 MB. Offsets are
   resolved at submission, release needs the write-back done (= the frame completed on the GPU) and reuse is fence-tagged, so
   the C5_LEAD + 3 margin of the unwritten-span gc is not needed here (minimum 2). */
static unsigned int g_ngf_mem_evict_age = 6;
/* w60_241 (--ngf-mem-lasttag, dev, off): a span released by the gc (unused for N flips) is tagged with the frame of its LAST
   use, not the current frame: N427 failures had 491-585 retired spans (~35 MB) waiting for the current frame's fence although
   their last users were 2+ frames older. Reuse stays fence-backed (the last-use frame must have completed on the GPU). */
static int g_ngf_mem_lasttag;
/* w60_242 P1c-R (--ngf-p1cr, dev, off; needs --ngf-mem; P1CR_PLAN.md): the memory lifecycle rework - steady-state tables,
   no silent overflow, separate lifetime pools, pressure eviction, bounded compaction, write-back retry, soak telemetry. */
static int g_ngf_p1cr; static unsigned long long g_p1cr_wrnc; static int g_ngf_failfast;   /* w60_246 (dev, off) */
/* w60_237 (--ngf-mem-fit, P1C-CAP, dev, OFF): kept-region allocator against fragmentation (N422b: 741 live spans of 2048, yet
   1026 consolidations impossible): best-fit retired runs, whole-run allocation of an unmapped range, top reclaim. */
static int g_ngf_mem_fit; static u64 g_nm_fit_runs, g_nm_fit_top, g_nm_fit_fail;
static unsigned int g_ngf_c5_rcvb0, g_ngf_c5_rcvb1; static unsigned long long g_w46rv_n[4];   /* w46_mc1 --ngf-c5-recopy-vb MIN:MAX (dev, OFF): ranges / bytes / records recopied, ranges skipped (not in the ring) */
static unsigned long long g_w50_tl_a, g_w50_tl_b; static volatile unsigned long long g_w50_tl_flip;   /* w50 TIMELINE (--ngf-timeline A:B, dev, measurement) */
typedef struct { unsigned long long t, a, b; unsigned int k, f; } W50Ev; static W50Ev *g_w50_ev; static volatile unsigned int g_w50_evn;
enum { W50_EV_N = 1u << 21 };
static void w50_ev(unsigned k, unsigned long long a, unsigned long long b); static volatile unsigned long long g_w50_irb[64], g_w50_c5b[4];   /* w50 TIMELINE (dev): IR bytes by op; C5 copy bytes [0 bulk block fill, 1 circular, 2 kept (GPU-written)] */
static unsigned long long g_w50_bws[8]; static volatile unsigned long long g_n272_mb[2]; static volatile unsigned long long g_n273_minep = ~0ull; static unsigned long long g_n273_adv[2]; static unsigned g_n274_msk; static volatile unsigned long long g_n274_mskn[3]; static unsigned g_n275_ns; static volatile unsigned long long g_n275_nsn[5];   /* n275 NOSNAP (--ngf-mem-rmir-dgen-nosnap, dev, OFF, needs MSKIP): [0] draw-call snapshots skipped (wholly GPU-owned), [1] their bytes, [2] submit: span-bound, [3] submit: CPU part from RAM (merge), [4] submit: no GPU part at all -> RAM upload */
#define N275_SENT 0xFFFFFFFFFFFF0000ull   /* n274 MSKIP (--ngf-mem-rmir-dgen-mskip, dev, OFF): merges skipped (wholly GPU-owned), bytes, merges kept (partly CPU-owned) */   /* n273 L2SAFE (with --ngf-copyeng 2): ring-advance clamp to the oldest executed record epoch; advances / clamped */   /* n272 MERGESTAT: merged learned-range bytes, of them GPU-owned pieces (span copies) */   /* w50 BWSITE: BUFFER_WRITE bytes by site (0 c5 ring copy, 1 c5 circ table, 2 immut, 3 c5 other, 4 mem span complement, 5 pt span, 6 tables, 7 cefill) */
static unsigned g_w50_vspos, g_w50_vspb; enum { W50_VSP_BYTES = 8u << 20 }; static volatile unsigned g_w50_vsparm;   /* VSPOS: the NGF frame whose draws are captured (VSDUMP gated to it) */   /* w50 VSPOS (--ngf-diag-vspos, dev, OFF) */
extern int udr_dz; extern unsigned long long udr_dz_n[16]; extern unsigned udr_dz_mis(int i);   /* n411 PERF (switch 0x7fa / 0x7fb): depth-copy route of the renderer */
struct UdrCtx; extern int udr_poll_arb(struct UdrCtx *c); extern int udr_gpucat; extern unsigned long long udr_gpc_ns[8], udr_gpc_cbs, udr_gpc_full; extern unsigned long long udr_pfc_ns[24], udr_pfc_n[24]; extern void (*udr_ev)(unsigned k, unsigned long long a, unsigned long long b);   /* n409 PERF */   /* w50 GPUCAT (renderer, dev) */
extern int udr_mk_split; extern unsigned long long udr_mk_stat[4]; extern int udr_tile_given_pitch; extern unsigned long long udr_tile_given_n;   /* n286 */   /* n280 MKSPLIT (renderer) */
static int g_w50_opw; static unsigned long long g_w50_spvd; extern int udr_async_readback; extern unsigned long long udr_view_deferred; extern unsigned long long udr_async_rb_n; extern unsigned long long udr_fup_n, udr_fup_sub, udr_fup_bytes, udr_ce_subs, udr_ce_fallback; extern unsigned udr_ce_on, udr_ce_fam; extern unsigned long long udr_upb[8], udr_upn[8]; extern int udr_opprof_on; extern unsigned long long udr_opprof_t[128], udr_opprof_n[128];
static int g_w50_opval; static int g_w50_dcbx; static unsigned long long g_w50_dcbx_n; static unsigned long long g_w50_nokill, g_w50_noz; static int g_w50_ys; static unsigned long long g_w50_ys_from; static unsigned long long g_w50_ysa[64], g_w50_ysn[64], g_w50_ysmain; static unsigned long long g_rtrb_watch, g_c5_trb; static unsigned g_c5_trf; static unsigned g_ngf_c5_chunk; static void *g_fs_host_h[4]; static int g_ngf_c5_rtfwd;   /* w50: NGF host threads the --feas-sample sampler also samples (0 backend, 1 S4, 2 present) */ static int g_ngf_shaders; static unsigned int g_ngf_c5_frame, g_ngf_c5_probe, g_ngf_c5_frames, g_ngf_c5_recopy, g_ngf_c5_solo, g_ngf_c5_cepay, g_ngf_c5_dyntex, g_ngf_c5_nocepay, g_ngf_c5_nodyntex, g_ngf_c5_gaps, g_ngf_c5_storage, g_ngf_c5_fresh, g_ngf_c5_twinsamp, g_ngf_c5_clrcol, g_ngf_c5_dmaprobe, g_ngf_c5_storseed, g_ngf_c5_quad, g_ngf_c5_append, g_ngf_c5_lwexec, g_ngf_c5_vol, g_ngf_c5_dbounds, g_ngf_c5_rtalias, g_ngf_c5_disp, g_ngf_c5_bulk, g_ngf_c5_dsize, g_ngf_c5_freshbc, g_ngf_c5_onealias, g_ngf_c5_freshmax, g_ngf_c5_bulkmin, g_ngf_c5_nsps, g_ngf_c5_arrview, g_ngf_mem_wb2; static volatile unsigned int g_ngf_c5_win, g_ngf_c5_zclamp; static unsigned long long g_ngf_dbg_ps; static unsigned int g_ngf_dbg_pc, g_ngf_dbg_regs; static unsigned long long g_ngf_c5_sps[8]; static void ngf_c5_flip(unsigned long long disp); static void ngf_shader_flip(void); static void ngf_shader_report(void); static void ngf_shader_install(void);   /* v0.6.0 M-C C3 NGF shaders / pipelines (ngf_shader.c) */
#ifndef NGF_PM4_COMPARE
#define NGF_PM4_COMPARE 0   /* dev PM4 parity tool (ngf_compare.c): 0 = not compiled (default); only a dev build passes -DNGF_PM4_COMPARE=1 */
#endif
#if NGF_PM4_COMPARE   /* C4b dev cross-check (ngf_compare.c): E6 side hooks in e5_gpu.c / e6_vk.c */
static void nc_xc_e6_begin(unsigned long long dcb); static void nc_xc_e6_drawop(void); static void nc_xc_e6_draw(const void *vs, const void *ps); static void nc_xc_e6_end(void);
#endif
static int g_ngf_shadow; static void ngf_flip(void); static void ngf_on_submit(u32 count, void **dcb, u32 *dsz, void **ccb, u32 *csz);   /* v0.6.0 NGF shadow (ngf.c / ngf_submit.c) */
static void feas_m2_ev(int kind, u64 addr); static void feas_m2_gw(u64 lo, u64 hi, int shader); static void feas_flip(void);

/* ---------------- freestanding helpers ---------------- */
/* t107b: copies and fills were byte loops (the program is built without the C library) - the game's memcpy / memset (HLE)
   and every struct copy of ours used them: ~12% of the renderer thread in the stranger scene. Now 8 bytes at a time, and
   REP MOVSB / STOSB from 256 bytes (architecturally a byte-by-byte forward copy, so even overlapping calls give the
   results the byte loop gave). An overlapping copy to a higher address keeps the byte loop (its repeat-pattern result). */
typedef u64 __attribute__((may_alias, aligned(1))) u64_ua;
static inline void mem_copy_fwd(u8 *a, const u8 *b, u64 n) {   /* a <= b, or no overlap */
    if (n >= 256) { __asm__ volatile("rep movsb" : "+D"(a), "+S"(b), "+c"(n) : : "memory"); return; }
    if ((u64)(b - a) >= 8 || a >= b + n) { while (n >= 8) { *(u64_ua *)a = *(const u64_ua *)b; a += 8; b += 8; n -= 8; } }
    while (n--) *a++ = *b++;
}
static void mem_copy(void *d, const void *s, u64 n) {
    u8 *a = (u8 *)d; const u8 *b = (const u8 *)s;
    if (a <= b || a >= b + n) { mem_copy_fwd(a, b, n); return; }
    while (n--) *a++ = *b++;
}
static inline void mem_fill(void *d, int c, u64 n) {
    u8 *a = (u8 *)d;
    if (n >= 256) { __asm__ volatile("rep stosb" : "+D"(a), "+c"(n) : "a"(c) : "memory"); return; }
    u64 v = (u8)c * 0x0101010101010101ull;
    while (n >= 8) { *(u64_ua *)a = v; a += 8; n -= 8; }
    while (n--) *a++ = (u8)c;
}
static int str_eq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static int str_len(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int str_starts(const char *s, const char *p) { while (*p) if (*s++ != *p++) return 0; return 1; }
static u64 str_to_u64(const char *s) { u64 v = 0; while (*s >= '0' && *s <= '9') v = v * 10 + (u64)(*s++ - '0'); return v; }
static void fmt_hex(char *b, u64 v) {
    char t[17]; int i = 16; t[i] = 0;
    if (!v) t[--i] = '0';
    while (v) { t[--i] = "0123456789abcdef"[v & 15]; v >>= 4; }
    b[0] = '0'; b[1] = 'x'; mem_copy(b + 2, t + i, (u64)(17 - i));
}
static void fmt_dec(char *b, i64 v) {
    char t[24]; int i = 23; t[i] = 0; int neg = v < 0; u64 u = neg ? (u64)(-v) : (u64)v;
    if (!u) t[--i] = '0';
    while (u) { t[--i] = (char)('0' + u % 10); u /= 10; }
    if (neg) t[--i] = '-';
    mem_copy(b, t + i, (u64)(24 - i));
}
static void path_join(char *out, const char *dir, const char *rest) {
    int n = 0;
    while (*dir && n < 1000) out[n++] = *dir++;
    if (n && out[n - 1] != '/' && out[n - 1] != '\\') out[n++] = '/';
    while (*rest == '/') rest++;
    while (*rest && n < 1020) out[n++] = *rest++;
    out[n] = 0;
}

typedef void (*thread_body_fn)(void);
static void (*g_on_fatal)(void);
static int g_normal_exit;   /* set when the game is shut down on purpose (window closed): the summary is written, no error box */
static int g_dev_mode = 1;   /* developer features: capture keys, status text in the window, shader dumps (off in UntilDawn.exe unless developer = 1) */

/* ---------------- floating-point state of game threads ----------------
   The PS4 starts every thread with the FreeBSD amd64 defaults: x87 control word 0x037F (64-bit extended precision)
   and MXCSR 0x1F80. Windows x64 threads start with x87 precision 53 bits (0x027F). The game has ~16000 x87
   instructions (fsin, fsincos, long double), so its threads get the PS4 control word (--host-fpu: leave Windows'). */
static int g_opt_host_fpu, g_opt_ps4_mxcsr;   /* t187: --ps4-mxcsr = MXCSR 0x9FC0 (FTZ + DAZ), the default of the PS4's own libc (__fe_dfl_env, libc.prx 0x8aaa0; STATUS 236) */
static volatile u64 g_plat_frame;   /* current flip (for log records) */
/* called at the start of every game thread (and before the game's constructors on the main thread) */
static void plat_fp_thread_init(void) {
    if (!g_opt_host_fpu) { u16 cw = 0x037F; __asm__ volatile("fldcw %0" : : "m"(cw)); }
    if (g_opt_ps4_mxcsr) { u32 m = 0x9FC0; __asm__ volatile("ldmxcsr %0" : : "m"(m)); }
}

#include "e3_syscheck.h"
static volatile int g_timeout_play, g_timeout_hold; static volatile u64 g_timeout_held;   /* w6_fast: --timeout-play (plat_run_thread) */
#ifdef _WIN32
/* ---------------- Windows (kernel32 + msvcrt, declared by hand) ---------------- */
typedef u64 size_t;
#define WINAPI __attribute__((ms_abi))
__declspec(dllimport) void *WINAPI GetStdHandle(u32);
__declspec(dllimport) int WINAPI WriteFile(void *, const void *, u32, u32 *, void *);
__declspec(dllimport) void *WINAPI CreateFileA(const char *, u32, u32, void *, u32, u32, void *);
__declspec(dllimport) int WINAPI ReadFile(void *, void *, u32, u32 *, void *);
__declspec(dllimport) int WINAPI GetFileSizeEx(void *, i64 *);
__declspec(dllimport) int WINAPI CloseHandle(void *);
__declspec(dllimport) void *WINAPI VirtualAlloc(void *, u64, u32, u32);
__declspec(dllimport) u64 WINAPI VirtualQuery(const void *, void *, u64);
__declspec(dllimport) u32 WINAPI GetLastError(void);
__declspec(dllimport) int WINAPI SetThreadPriority(void *, int);
__declspec(dllimport) u32 WINAPI GetWriteWatch(u32, void *, u64, void **, u64 *, u32 *);
__declspec(dllimport) void WINAPI ExitProcess(u32);
__declspec(dllimport) int WINAPI TerminateProcess(void *, u32);
__declspec(dllimport) void *WINAPI AddVectoredExceptionHandler(u32, void *);
__declspec(dllimport) u32 WINAPI TlsAlloc(void);
__declspec(dllimport) int WINAPI TlsSetValue(u32, void *);
__declspec(dllimport) int WINAPI TlsFree(u32);   /* issue #9 (ud_compat's slot check) */
__declspec(dllimport) void *WINAPI CreateThread(void *, u64, void *, void *, u32, u32 *);
__declspec(dllimport) u32 WINAPI WaitForSingleObject(void *, u32);
__declspec(dllimport) void *WINAPI CreateEventA(void *, int, int, const char *);   /* w50 WTPAR worker wake-up */
__declspec(dllimport) int WINAPI SetEvent(void *);
__declspec(dllimport) void WINAPI Sleep(u32);
__declspec(dllimport) char *WINAPI GetCommandLineA(void);
__declspec(dllimport) int WINAPI QueryPerformanceCounter(i64 *);
__declspec(dllimport) int WINAPI QueryPerformanceFrequency(i64 *);
/* msvcrt */
void *malloc(size_t); void free(void *); void *calloc(size_t, size_t); void *realloc(void *, size_t);
void *_aligned_malloc(size_t, size_t); void _aligned_free(void *);
/* w20_mem v0.5 --alloc-log (diagnostic, default off): our own C-heap allocations of 1 MB and more, by source place (file:line):
   live bytes / count, peak, total made - long-lived tables, growth, leaks. Small allocations pass straight through (one branch).
   The table and the lock are only touched when the option is on. */
static volatile int g_opt_alloclog;
typedef struct { const char *f; int l; u64 live, peak, nlive, n, bytes; } AlSite;
enum { AL_SITES = 256, AL_BLK = 16384, AL_MIN = 1u << 20 };
static AlSite g_als[AL_SITES]; static int g_nals; static volatile int g_al_spin;
static struct { void *p; u64 n; u16 site; } g_alb[AL_BLK]; static u64 g_al_live, g_al_peak, g_al_dropped;
static void al_lock(void) { while (__atomic_exchange_n(&g_al_spin, 1, __ATOMIC_ACQUIRE)) { while (__atomic_load_n(&g_al_spin, __ATOMIC_RELAXED)) __builtin_ia32_pause(); } }
static void al_unlock(void) { __atomic_store_n(&g_al_spin, 0, __ATOMIC_RELEASE); }
static u32 al_h(void *p) { return (u32)(((u64)p >> 12) * 0x9E3779B97F4A7C15ull >> 50) & (AL_BLK - 1); }
static void al_add(void *p, u64 n, const char *f, int l) {   /* (lock held) */
    int s = -1; for (int i = 0; i < g_nals; i++) if (g_als[i].l == l && g_als[i].f == f) { s = i; break; }
    if (s < 0) { if (g_nals >= AL_SITES) { g_al_dropped++; return; } s = g_nals++; g_als[s].f = f; g_als[s].l = l; }
    u32 h = al_h(p), k = 0; while (g_alb[h].p && k < AL_BLK) { h = (h + 1) & (AL_BLK - 1); k++; }
    if (k == AL_BLK) { g_al_dropped++; return; }
    g_alb[h].p = p; g_alb[h].n = n; g_alb[h].site = (u16)s;
    AlSite *A = &g_als[s]; A->live += n; A->nlive++; A->n++; A->bytes += n; if (A->live > A->peak) A->peak = A->live;
    g_al_live += n; if (g_al_live > g_al_peak) g_al_peak = g_al_live;
}
static void al_del(void *p) {   /* (lock held) linear probing with backward-shift deletion */
    u32 i = al_h(p), k = 0;
    while (g_alb[i].p != p) { if (!g_alb[i].p || ++k >= AL_BLK) return; i = (i + 1) & (AL_BLK - 1); }
    AlSite *A = &g_als[g_alb[i].site]; A->live -= g_alb[i].n; A->nlive--; g_al_live -= g_alb[i].n;
    u32 j = i;
    for (;;) {
        g_alb[i].p = 0;
        for (;;) { j = (j + 1) & (AL_BLK - 1); if (!g_alb[j].p) return;
            u32 h = al_h(g_alb[j].p);   /* move j back to i unless its home lies cyclically in (i, j] */
            if (i <= j ? (i < h && h <= j) : (i < h || h <= j)) continue;
            break; }
        g_alb[i] = g_alb[j]; i = j;
    }
}
static void *ud_malloc_t(size_t n, const char *f, int l) { void *p = malloc(n); if (p && g_opt_alloclog && n >= AL_MIN) { al_lock(); al_add(p, n, f, l); al_unlock(); } return p; }
static void *ud_calloc_t(size_t a, size_t b, const char *f, int l) { void *p = calloc(a, b); if (p && g_opt_alloclog && a * b >= AL_MIN) { al_lock(); al_add(p, (u64)a * b, f, l); al_unlock(); } return p; }
static void *ud_realloc_t(void *o, size_t n, const char *f, int l) {
    if (!g_opt_alloclog) return realloc(o, n);
    void *p = realloc(o, n);
    if (p || !n) { al_lock(); if (o) al_del(o); if (p && n >= AL_MIN) al_add(p, n, f, l); al_unlock(); }
    return p;
}
/* w20_mem v0.5 --lean-tables (default off): the renderer's flat per-64-KB-page tables over the 300 GB page-table window (coherence,
   read guard, GPU-write prediction, read mirror, region / shadow indexes: ~0.3 GB of calloc'd, i.e. committed, memory of which only
   the parts for addresses in use are ever touched) are only RESERVED; a 64 KB piece is committed (zero-filled) by the exception handler
   the first time it is read or written (lean_fault). Less commit charge; RAM in use unchanged (untouched pages were never resident). */
__declspec(dllimport) int WINAPI VirtualFree(void *, u64, u32);   /* (also declared below) */
static int g_opt_lean_tables;
typedef struct { u64 lo, hi; } LeanTab;
enum { LEAN_MAX = 64 };
static LeanTab g_lean[LEAN_MAX]; static volatile int g_nlean; static volatile u64 g_lean_commits, g_lean_bytes, g_lean_fail;
static void *lean_calloc(u64 n, u64 sz) {
    u64 b = n * sz;
    if (!g_opt_lean_tables || b < (4u << 20)) return calloc(n, sz);
    b = (b + 0xFFFF) & ~0xFFFFull;
    int i = __atomic_fetch_add(&g_nlean, 1, __ATOMIC_ACQ_REL);
    if (i >= LEAN_MAX) { __atomic_sub_fetch(&g_nlean, 1, __ATOMIC_ACQ_REL); return calloc(n, sz); }
    void *p = VirtualAlloc(0, b, 0x2000, 0x04);   /* MEM_RESERVE (protection used when committed) */
    if (!p) { g_lean[i].lo = g_lean[i].hi = 0; return calloc(n, sz); }
    __atomic_add_fetch(&g_lean_bytes, b, __ATOMIC_RELAXED);
    g_lean[i].lo = (u64)p; __atomic_store_n(&g_lean[i].hi, (u64)p + b, __ATOMIC_RELEASE);
    return p;
}
static int lean_fault(u64 a) {   /* (exception handler, any thread) */
    int n = __atomic_load_n(&g_nlean, __ATOMIC_ACQUIRE); if (n > LEAN_MAX) n = LEAN_MAX;
    for (int i = 0; i < n; i++) { u64 hi = __atomic_load_n(&g_lean[i].hi, __ATOMIC_ACQUIRE);
        if (a >= g_lean[i].lo && a < hi) {
            u64 pg = a & ~0xFFFFull;
            if (VirtualAlloc((void *)pg, 0x10000, 0x1000, 0x04) != (void *)pg) { __atomic_add_fetch(&g_lean_fail, 1, __ATOMIC_RELAXED); return 0; }
            __atomic_add_fetch(&g_lean_commits, 1, __ATOMIC_RELAXED); return 1; } }
    return 0;
}
static int lean_owns(void *p) { int n = __atomic_load_n(&g_nlean, __ATOMIC_ACQUIRE); if (n > LEAN_MAX) n = LEAN_MAX; for (int i = 0; i < n; i++) if ((u64)p == g_lean[i].lo && g_lean[i].hi) return i + 1; return 0; }
static void ud_free_t(void *p) {
    if (p && g_nlean) { int i = lean_owns(p); if (i) { g_lean[i - 1].hi = 0; VirtualFree(p, 0, 0x8000); return; } }
    if (p && g_opt_alloclog) { al_lock(); al_del(p); al_unlock(); } free(p); }
#define malloc(n) ud_malloc_t((n), __FILE__, __LINE__)
#define calloc(a, b) ud_calloc_t((a), (b), __FILE__, __LINE__)
#define realloc(p, n) ud_realloc_t((p), (n), __FILE__, __LINE__)
#define free(p) ud_free_t(p)
double sin(double), cos(double), tan(double), asin(double), acos(double), atan(double), atan2(double, double);
double exp(double), log(double), log10(double), pow(double, double), fmod(double, double), sqrt(double);
double floor(double), ceil(double), sinh(double), ldexp(double, int), modf(double, double *), hypot(double, double);
int _stat64(const char *, void *);
long long time64_dummy;
__declspec(dllimport) int WINAPI SetFilePointerEx(void *, i64, i64 *, u32);
/* host file layer (kernel32 only; msvcrt.dll lacks the 64-bit seek functions) */
/* ---- long paths (WIP 0.1.2 user report: a 197-character game file name under a 66-character game folder is 263
   characters, over Windows' 260-character MAX_PATH, so the ...A functions said "missing"). A path of 240 characters
   or more goes to the ...W function as an extended-length path: made absolute by GetFullPathNameW (which also turns
   '/' into '\'), then prefixed with \\?\ (\\?\UNC\ for \\server\share). Shorter paths take the ...A functions as
   before, so nothing changes for them. ---- */
__declspec(dllimport) int WINAPI MultiByteToWideChar(u32, u32, const char *, int, u16 *, int);
__declspec(dllimport) int WINAPI WideCharToMultiByte(u32, u32, const u16 *, int, char *, int, const char *, int *);
__declspec(dllimport) u32 WINAPI GetFullPathNameW(const u16 *, u32, u16 *, u16 **);
__declspec(dllimport) int WINAPI VirtualFree(void *, u64, u32);
__declspec(dllimport) void *WINAPI CreateFileW(const u16 *, u32, u32, void *, u32, u32, void *);
enum { LP_MIN = 240, LP_CAP = 32768 };
static int lp_long(const char *p) { return str_len(p) >= LP_MIN; }
/* the extended-length wide form of p in a new heap block (0 on failure); free with lp_free */
static u16 *lp_wide(const char *p) {
    u16 *w = (u16 *)VirtualAlloc(0, 4ull * LP_CAP, 0x3000, 4); if (!w) return 0;
    u16 *rel = w, *full = w + LP_CAP;
    if (!MultiByteToWideChar(0 /* CP_ACP */, 0, p, -1, rel, LP_CAP)) { VirtualFree(w, 0, 0x8000); return 0; }
    u32 n = GetFullPathNameW(rel, LP_CAP - 8, full, 0);
    if (!n || n >= LP_CAP - 8) { VirtualFree(w, 0, 0x8000); return 0; }
    int unc = full[0] == '\\' && full[1] == '\\';
    if (unc && full[2] == '?') { for (u32 i = 0; i <= n; i++) rel[i] = full[i]; return w; }   /* already extended */
    const char *pre = unc ? "\\\\?\\UNC" : "\\\\?\\"; u32 k = 0;
    for (; pre[k]; k++) rel[k] = (u16)pre[k];
    for (u32 i = unc ? 1 : 0; i <= n; i++) rel[k++] = full[i];   /* UNC: \\server\share -> \\?\UNC\server\share */
    return w;
}
static void lp_free(u16 *w) { if (w) VirtualFree(w, 0, 0x8000); }
static void *lp_CreateFile(const char *p, u32 acc, u32 share, u32 disp, u32 fl) {
    if (!lp_long(p)) return CreateFileA(p, acc, share, 0, disp, fl, 0);
    u16 *w = lp_wide(p); if (!w) return (void *)-1;
    void *h = CreateFileW(w, acc, share, 0, disp, fl, 0); lp_free(w); return h;
}
static void *hf_open_rb(const char *p) { void *h = lp_CreateFile(p, 0x80000000u, 1, 3, 0x80); return h == (void *)-1 ? 0 : h; }
static void hf_close(void *f) { CloseHandle(f); }
static void (*g_coh_ensure_fn)(u64 a, u64 n);   /* t165 --gpu-coherence: memory the GPU holds is brought to RAM before a Windows call reads or writes it */
static void (*g_wbg_ensure_fn)(u64 a, u64 n);   /* t198 */
static void (*g_w47_rc_ens)(u64 a, u64 n); static int (*g_w47_rc_has)(u64 pg);   /* w47 RC: is this page watched (heap-watch scan skips it) */   /* w47 RC (--ngf-mem-cpuread, diagnostic): release watched pages before an OS call gets the buffer */
static volatile u64 g_coh_kernel_refused;   /* t165: Windows calls that failed with ERROR_NOACCESS (998) on game memory */
/* t165i --coh-test only: ReadFile straight into b (no coherence step), *err = GetLastError() on failure */
static u64 hf_read_raw(void *f, void *b, u32 n, u32 *err) { u32 got = 0; *err = 0; if (!ReadFile(f, b, n, &got, 0)) { *err = GetLastError(); return 0; } return got; }
static u64 hf_read(void *f, void *b, u64 n) {
    u64 tot = 0; u32 got;
    if (g_wbg_ensure_fn && n) g_wbg_ensure_fn((u64)b, n);
    if (g_coh_ensure_fn && n) g_coh_ensure_fn((u64)b, n);
    if (g_w47_rc_ens && n) g_w47_rc_ens((u64)b, n);
    for (int again = 0; tot < n; ) { u32 c = (u32)(n - tot > 0x40000000 ? 0x40000000 : n - tot);
        int rok = ReadFile(f, (u8 *)b + tot, c, &got, 0);
        if (!rok || !got) {
            if (!rok && GetLastError() == 998) {   /* (t165w, review 2 N16: only when the read failed - not a stale code at end of file) */ __atomic_add_fetch(&g_coh_kernel_refused, 1, __ATOMIC_RELAXED);   /* t165w: made GPU-held again meanwhile: once more after making it current */
                if ((g_coh_ensure_fn || g_wbg_ensure_fn) && again++ < (g_wbg_ensure_fn ? 8 : 3)) { if (g_wbg_ensure_fn) g_wbg_ensure_fn((u64)b + tot, n - tot); if (g_coh_ensure_fn) g_coh_ensure_fn((u64)b + tot, n - tot); continue; } }
            break; }
        tot += got; }
    return tot;
}
static i64 hf_seek(void *f, i64 o, int w) { i64 np = -1; return SetFilePointerEx(f, o, &np, (u32)w) ? np : -1; }
static i64 hf_tell(void *f) { return hf_seek(f, 0, 1); }

static void *g_stdout;
/* t145b: how long single WriteFile calls of the logs take (t145: an image creation of 1.6 s whose phases took 0 ms;
   the only work left in it was one log line) - counts, total and longest of the calls over 20 ms */
static volatile u64 g_pw_slow_n, g_pw_slow_ticks, g_pw_slow_max, g_pw_n;
static i64 g_pw_qpf;
static void pw_direct(void *h, const void *s, u32 n) {
    u32 w; i64 c0, c1;
    QueryPerformanceCounter(&c0);
    WriteFile(h, s, n, &w, 0);
    QueryPerformanceCounter(&c1);
    if (!g_pw_qpf) QueryPerformanceFrequency(&g_pw_qpf);
    u64 dt = (u64)(c1 - c0); g_pw_n++;
    if (dt > (u64)g_pw_qpf / 50) { __atomic_add_fetch(&g_pw_slow_n, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_pw_slow_ticks, dt, __ATOMIC_RELAXED); if (dt > g_pw_slow_max) g_pw_slow_max = dt; }
}
/* t146: log writes go through a ring buffer to a writer thread. t145b measured single WriteFile calls of a log
   line taking 1.2 s (Windows held the write); the renderer thread waited with it and the game froze. Now the
   thread that logs only copies the text (no lock: space is reserved with a compare-and-swap, so a suspended
   thread can never block another), and the writer thread does the WriteFile calls. If the writer is held for
   so long that the 8 MB ring fills, text is dropped and counted rather than waiting. The ring is written out
   before the process exits, before a crash report, before a file is closed and before binary writes to a file
   with text still queued. Records: u64 length | 1<<63 (committed), u64 handle, text padded to 8 bytes. */
enum { LW_RING = 8u << 20 };
static u8 *g_lw_ring; static volatile u64 g_lw_head, g_lw_tail, g_lw_dropped, g_lw_queued, g_lw_bwait; static volatile int g_lw_block;   /* w46_4: --log-block */ static volatile int g_lw_mode;   /* 0 not started, 1 queued, 2 direct, 4 starting */
static u64 lw_get8(u64 p) { return __atomic_load_n((u64 *)(g_lw_ring + (p & (LW_RING - 1))), __ATOMIC_ACQUIRE); }
static void lw_copy_out(u8 *d, u64 p, u64 n) { for (u64 i = 0; i < n; i++) d[i] = g_lw_ring[(p + i) & (LW_RING - 1)]; }
static void lw_zero(u64 p, u64 n) { for (u64 i = 0; i < n; i += 8) *(u64 *)(g_lw_ring + ((p + i) & (LW_RING - 1))) = 0; }
static u32 WINAPI lw_thread(void *arg) {
    (void)arg; static u8 buf[1 << 16];
    for (;;) {
        u64 t = g_lw_tail; int any = 0;
        while (t != __atomic_load_n(&g_lw_head, __ATOMIC_ACQUIRE)) {
            u64 h0 = lw_get8(t); if (!(h0 >> 63)) break;   /* reserved, not written yet */
            void *hd = (void *)lw_get8(t + 8); u64 n = 0;
            /* this record and the following committed ones for the same handle, in one write */
            for (;;) {
                u64 len = h0 & 0xFFFFFFFFu, rec = 16 + ((len + 7) & ~7ull);
                if (n && n + len > sizeof buf) break;
                if (len > sizeof buf) { u64 q = t + 16, r = len; while (r) { u64 k = r > sizeof buf ? sizeof buf : r; lw_copy_out(buf, q, k); pw_direct(hd, buf, (u32)k); q += k; r -= k; } }
                else { lw_copy_out(buf + n, t + 16, len); n += len; }
                lw_zero(t, rec); t += rec; __atomic_store_n(&g_lw_tail, t, __ATOMIC_RELEASE); any = 1;
                if (t == __atomic_load_n(&g_lw_head, __ATOMIC_ACQUIRE)) break;
                h0 = lw_get8(t); if (!(h0 >> 63) || (void *)lw_get8(t + 8) != hd) break;
            }
            if (n) pw_direct(hd, buf, (u32)n);
        }
        if (!any) Sleep(4);
    }
    return 0;
}
static void lw_start(void) {
    int z = 0; if (!__atomic_compare_exchange_n(&g_lw_mode, &z, 4, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    g_lw_ring = (u8 *)VirtualAlloc(0, LW_RING, 0x3000, 4);
    if (!g_lw_ring || !CreateThread(0, 1u << 20, (void *)lw_thread, 0, 0, 0)) { __atomic_store_n(&g_lw_mode, 2, __ATOMIC_RELEASE); return; }
    __atomic_store_n(&g_lw_mode, 1, __ATOMIC_RELEASE);
}
/* 1 while text for h (h = 0: any) is still queued */
static int lw_pending(void *h) {
    if (g_lw_mode != 1) return 0;
    u64 t = __atomic_load_n(&g_lw_tail, __ATOMIC_ACQUIRE), hd = __atomic_load_n(&g_lw_head, __ATOMIC_ACQUIRE);
    if (!h) return t != hd;
    while (t < hd) {
        u64 tn = __atomic_load_n(&g_lw_tail, __ATOMIC_ACQUIRE); if (tn > t) t = tn;   /* the writer moved on meanwhile */
        if (t >= hd) break;
        u64 h0 = lw_get8(t); if (!(h0 >> 63)) return 1;   /* not written yet (or being cleared): count it as pending */
        if ((void *)lw_get8(t + 8) == h) return 1;
        t += 16 + (((h0 & 0xFFFFFFFFu) + 7) & ~7ull);
    }
    return 0;
}
/* wait (at most ms) until nothing for h is queued; direct = 1: from now on write directly (exit, crash report) */
static void plat_log_flush(void *h, u32 ms, int direct) {
    for (u32 i = 0; i < ms && lw_pending(h); i++) Sleep(1);
    if (direct && g_lw_mode == 1) __atomic_store_n(&g_lw_mode, 2, __ATOMIC_RELEASE);
}
static void plat_write(void *h, const char *s) {
    if (!h) { if (!g_stdout) g_stdout = GetStdHandle((u32)-11); h = g_stdout; }
    u64 n = (u64)str_len(s); if (!n) return;
    if (!g_lw_mode) lw_start();
    if (g_lw_mode != 1 || n > LW_RING / 8) { if (g_lw_mode == 1) plat_log_flush(h, 3000, 0); pw_direct(h, s, (u32)n); return; }
    u64 need = 16 + ((n + 7) & ~7ull), p; u32 bw = 0;
    for (;;) {
        p = __atomic_load_n(&g_lw_head, __ATOMIC_ACQUIRE);
        if (p + need - __atomic_load_n(&g_lw_tail, __ATOMIC_ACQUIRE) > LW_RING) {
            if (g_lw_block && bw < 10000) { bw++; __atomic_add_fetch(&g_lw_bwait, 1, __ATOMIC_RELAXED); Sleep(1); continue; }   /* w46_4: wait for room (<= 10 s per message) */
            __atomic_add_fetch(&g_lw_dropped, n, __ATOMIC_RELAXED); return; }
        if (__atomic_compare_exchange_n(&g_lw_head, &p, p + need, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break;
    }
    *(u64 *)(g_lw_ring + ((p + 8) & (LW_RING - 1))) = (u64)h;
    for (u64 i = 0; i < n; i++) g_lw_ring[(p + 16 + i) & (LW_RING - 1)] = (u8)s[i];
    __atomic_store_n((u64 *)(g_lw_ring + (p & (LW_RING - 1))), n | (1ull << 63), __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_lw_queued, 1, __ATOMIC_RELAXED);
}
static void *plat_open_write(const char *p) { void *h = lp_CreateFile(p, 0x40000000u, 1, 2, 0x80); return h == (void *)-1 ? 0 : h; }
__declspec(dllimport) int WINAPI MoveFileExA(const char *, const char *, u32);
__declspec(dllimport) int WINAPI MoveFileExW(const u16 *, const u16 *, u32);
static int plat_replace_file(const char *from, const char *to) {
    if (!lp_long(from) && !lp_long(to)) return MoveFileExA(from, to, 1 /* MOVEFILE_REPLACE_EXISTING */);
    u16 *a = lp_wide(from), *b = lp_wide(to); int r = a && b ? MoveFileExW(a, b, 1) : 0; lp_free(a); lp_free(b); return r;
}
static void plat_close(void *h) { plat_log_flush(h, 5000, 0); CloseHandle(h); }   /* t146: its queued text first */
static void *plat_read_file(const char *p, u64 *size) {
    void *h = lp_CreateFile(p, 0x80000000u, 1, 3, 0x80);
    if (h == (void *)-1) return 0;
    i64 sz; GetFileSizeEx(h, &sz);
    u8 *b = (u8 *)VirtualAlloc(0, (u64)sz + 16, 0x3000, 4);
    u64 tot = 0; u32 got;
    while (tot < (u64)sz && ReadFile(h, b + tot, (u32)((u64)sz - tot > 0x40000000 ? 0x40000000 : (u64)sz - tot), &got, 0) && got) tot += got;
    CloseHandle(h);
    *size = tot;
    return b;
}
/* w60_228 (P1d, user 2 Dec 2026): the runtime's OWN page-protection table, so NGF's write-back never asks Windows
   (VirtualQuery on the game's reservations costs ~4 ms per call, N402). Every protection change this program makes goes
   through plat_protect / plat_protect_rwx / plat_commit* (the game itself has no mprotect import: its PS4 protection never
   changes after mapping), so the table is exact for game memory: per 4 KB page one byte, 0 = as committed by the runtime
   (read / write), otherwise the PAGE_* value set later (0xFF = guard / combined). Two levels over the low 1 TB (16 MB chunks of
   4096 bytes, allocated on first non-default write); above 1 TB nothing is recorded (ptab_known = 0 there). Lock-free:
   byte stores and loads are atomic; a chunk is installed with compare-exchange. Native Windows API only (VirtualAlloc). */
enum { PTAB_L1 = 65536, PTAB_SH = 24 };
static u8 *volatile g_ptab[PTAB_L1]; static volatile u64 g_ptab_chunks, g_ptab_out;
static void ptab_set(u64 a, u64 n, u32 prot) {
    if (!n) return;
    u8 v = (prot == 0x04 || prot == 0x40) ? 0 : (prot & ~0xFFu) ? 0xFF : (u8)prot;
    u64 lo = a >> 12, hi = (a + n + 4095) >> 12;
    for (u64 p = lo; p < hi; p++) {
        u64 i = p >> (PTAB_SH - 12); if (i >= PTAB_L1) { __atomic_add_fetch(&g_ptab_out, 1, __ATOMIC_RELAXED); return; }
        u8 *c = __atomic_load_n(&g_ptab[i], __ATOMIC_ACQUIRE);
        if (!c) { if (!v) { p |= (1ull << (PTAB_SH - 12)) - 1; continue; }   /* (a chunk never written is all default) */
            u8 *nc = (u8 *)VirtualAlloc(0, 1u << (PTAB_SH - 12), 0x3000, 0x04); if (!nc) return; u8 *z = 0;
            if (__atomic_compare_exchange_n(&g_ptab[i], &z, nc, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) { c = nc; __atomic_add_fetch(&g_ptab_chunks, 1, __ATOMIC_RELAXED); }
            else { VirtualFree(nc, 0, 0x8000); c = z; } }
        __atomic_store_n(&c[p & ((1u << (PTAB_SH - 12)) - 1)], v, __ATOMIC_RELEASE);
    }
}
static int ptab_known(u64 a) { return (a >> PTAB_SH) < PTAB_L1; }
static u32 ptab_get(u64 a) {   /* 0 = as committed (read / write); else the PAGE_* value (0xFF: guard / combined) */
    u64 i = a >> PTAB_SH; if (i >= PTAB_L1) return 0xFF;
    const u8 *c = __atomic_load_n(&g_ptab[i], __ATOMIC_ACQUIRE); return c ? __atomic_load_n(&c[(a >> 12) & ((1u << (PTAB_SH - 12)) - 1)], __ATOMIC_ACQUIRE) : 0;
}
static void *plat_alloc_rwx(u64 n) { return VirtualAlloc(0, n, 0x3000, 0x40); }
static void *plat_alloc_rw(u64 n) { return VirtualAlloc(0, n, 0x3000, 0x04); }
/* t165w: address space only (committed later, a piece at a time - no heap, usable inside an exception handler) */
static void *plat_reserve_any(u64 n) { return VirtualAlloc(0, n, 0x2000, 0x01); }
static void plat_release_rw(void *p, u64 n) { (void)n; VirtualFree(p, 0, 0x8000); }   /* t165x: back to the system (reserved with plat_reserve_any) */
static int plat_commit_rw(void *a, u64 n) { int ok = VirtualAlloc(a, n, 0x1000, 0x04) == a; if (ok) ptab_set((u64)a, n, 0x04); return ok; }
/* t165w: the protection at a (0: not committed / unknown) and where the same protection ends (*end) */
static u32 plat_query_span(u64 a, u64 *end) {
    struct { u64 base, abase; u32 aprot; u16 part, pad; u64 size; u32 state, prot, type, pad2; } mi;
    if (VirtualQuery((const void *)a, &mi, sizeof mi) != sizeof mi || mi.state != 0x1000) { *end = a; return 0; }
    *end = mi.base + mi.size; return mi.prot;
}
/* w20_mem: what is at a (for the FIXED-mapping stop): allocation base, region base / size, state (0x1000 commit, 0x2000 reserve,
   0x10000 free), type (0x20000 private, 0x40000 mapped, 0x1000000 image); 0 when the query fails */
static int plat_query_info(u64 a, u64 *abase, u64 *base, u64 *size, u32 *state, u32 *type) {
    struct { u64 base, abase; u32 aprot; u16 part, pad; u64 size; u32 state, prot, type, pad2; } mi;
    if (VirtualQuery((const void *)a, &mi, sizeof mi) != sizeof mi) return 0;
    *abase = mi.abase; *base = mi.base; *size = mi.size; *state = mi.state; *type = mi.type; return 1;
}
/* t165w: the page's current protection (0: not committed / unknown) */
static u32 plat_query_prot(u64 a) {
    struct { u64 base, abase; u32 aprot; u16 part, pad; u64 size; u32 state, prot, type, pad2; } mi;
    if (VirtualQuery((const void *)a, &mi, sizeof mi) != sizeof mi || mi.state != 0x1000) return 0;
    return mi.prot;
}
/* 1 when the page holding a is committed and writable (the lump repair writes only there, STATUS 47) */
static int plat_writable8(u64 a) {
    struct { u64 base, abase; u32 aprot; u16 part, pad; u64 size; u32 state, prot, type, pad2; } mi;
    if ((a & 0xFFF) > 0xFF8) return 0;
    if (VirtualQuery((const void *)a, &mi, sizeof mi) != sizeof mi) return 0;
    return mi.state == 0x1000 && !(mi.prot & 0x101) && (mi.prot & 0xCC);   /* READWRITE, WRITECOPY, EXECUTE_READWRITE, EXECUTE_WRITECOPY */
}
/* t126: is the page at a committed and readable; *end = where that answer stops holding (the end of its VirtualQuery region) */
static int plat_readable_span(u64 a, u64 *end) {
    struct { u64 base, abase; u32 aprot; u16 part, pad; u64 size; u32 state, prot, type, pad2; } mi;
    if (VirtualQuery((const void *)a, &mi, sizeof mi) != sizeof mi || !mi.size) { *end = a + 4096; return 0; }
    *end = mi.base + mi.size; if (*end <= a) *end = a + 4096;
    return mi.state == 0x1000 && !(mi.prot & 0x101) && (mi.prot & 0xEE);
}
/* 1 when [a, a+n) is committed, readable host memory (diagnostics that look at game objects outside the GPU-visible ranges) */
static int plat_readable(u64 a, u64 n) {
    u64 e = a + n;
    if (e < a || a >= 0x800000000000ull) return 0;   /* t145c: a range that wraps or lies above user space */
    while (a < e) {
        struct { u64 base, abase; u32 aprot; u16 part, pad; u64 size; u32 state, prot, type, pad2; } mi;
        if (VirtualQuery((const void *)a, &mi, sizeof mi) != sizeof mi) return 0;
        if (mi.state != 0x1000 || (mi.prot & 0x101) || !(mi.prot & 0xEE)) return 0;   /* MEM_COMMIT; not guard / no-access; readable */
        u64 end = mi.base + mi.size; if (end <= a) return 0;
        a = end;
    }
    return 1;
}
/* t148: guard reservations over the game's fixed-address window. t147 crashed at start: a host thread stack
   (Lump Loader, rsp 0x122ebfec10) had been placed by Windows inside 0x1220000000, the game's heap slot 1; the
   game's MAP_FIXED mapping there could only be given another address ("FIXED mapping moved") and the game wrote
   to the address it asked for (t112 D2 hit the same at 0x2c80000000). Before anything else runs, the window is
   reserved in 512 MB blocks (address space only: no RAM, no commit); a block is released just before a mapping
   at a fixed address inside it is made (plat_alloc_at / plat_reserve_at), so only game memory can land there. */
enum { GUARD_BLOCK = 512u << 20, GUARD_MAX = 512, GUARD_ENT = 16384 };
/* t163: the guard is a list of reserved ranges. A fixed mapping takes only its own part of a range: the rest is reserved
   again right after it (before, the whole 512 MB block was freed for the first mapping in it, and Windows could put a
   thread stack or other host memory into the rest; the game's next fixed mapping in that heap slot then "moved" and the
   game crashed on the address it asked for: chapter loads, flips 300 / 34760 of the t163 chapter sessions, Lump Loader
   at 0x1520000000 / 0x1904000000). Guard changes and the mapping between them happen under one lock. */
typedef struct { u64 lo, hi; } GuardEnt;
static GuardEnt *g_gr; static int g_ngr, g_guard_held, g_guard_busy, g_guard_n; static u64 g_guard_lo, g_guard_hi, g_guard_rereserved, g_guard_lost;
static volatile int g_guard_spin; static u64 g_guard_busy_at[4], g_guard_busy_what[4], g_guard_busy_type[4], g_guard_busy_size[4];
/* w16_rel rc4: the game's own heaps take the lowest 512 MB slots of the window (t130; user sessions: highest slot ever 15-42).
   Host memory found in the first 64 slots (0x1200000000-0x1a00000000) means a likely moved fixed mapping -> start again;
   above them it is only logged (and the clean stop of e3_hle.c h_map_direct remains the safety net). */
enum { GUARD_GAME_SLOTS = 64 };
static int g_guard_busy_low; static u64 g_guard_busy_low_at;
static void guard_lock(void) { while (__atomic_exchange_n(&g_guard_spin, 1, __ATOMIC_ACQUIRE)) { while (__atomic_load_n(&g_guard_spin, __ATOMIC_RELAXED)) __builtin_ia32_pause(); } }
static void guard_unlock(void) { __atomic_store_n(&g_guard_spin, 0, __ATOMIC_RELEASE); }
static void plat_guard_init(u64 lo, u64 hi) {
    g_gr = (GuardEnt *)VirtualAlloc(0, sizeof(GuardEnt) * GUARD_ENT, 0x103000, 0x04); if (!g_gr) return;   /* w16_rel rc3: MEM_TOP_DOWN - the guard's own list never lands in the window it guards */
    g_guard_lo = lo; g_guard_hi = hi; g_guard_n = (int)((hi - lo) / GUARD_BLOCK); if (g_guard_n > GUARD_MAX) g_guard_n = GUARD_MAX;
    for (int i = 0; i < g_guard_n; i++) { u64 a = lo + (u64)i * GUARD_BLOCK;
        if (VirtualAlloc((void *)a, GUARD_BLOCK, 0x2000, 0x01) == (void *)a) { g_gr[g_ngr].lo = a; g_gr[g_ngr].hi = a + GUARD_BLOCK; g_ngr++; g_guard_held++; }
        else {   /* t163: something is already there: guard the free parts of the block around it */
            if (g_guard_busy < 4) g_guard_busy_at[g_guard_busy] = a;
            g_guard_busy++;
            if (a < 0x1200000000ull + (u64)GUARD_GAME_SLOTS * GUARD_BLOCK) { if (!g_guard_busy_low) g_guard_busy_low_at = a; g_guard_busy_low++; }   /* w16_rel rc4 (w20_mem: absolute, so --guard-fixed-maps' lower start adds the early fixed mappings to it) */
            for (u64 q = a; q < a + GUARD_BLOCK; ) {
                struct { u64 base, abase; u32 aprot; u16 part, pad; u64 size; u32 state, prot, type, pad2; } mi;
                if (VirtualQuery((const void *)q, &mi, sizeof mi) != sizeof mi || !mi.size) break;
                u64 e = mi.base + mi.size; if (e > a + GUARD_BLOCK) e = a + GUARD_BLOCK;
                if (mi.state == 0x10000 && g_ngr < GUARD_ENT) {   /* MEM_FREE */
                    u64 lo = (q + 0xFFFF) & ~0xFFFFull, hi = e & ~0xFFFFull;
                    if (hi > lo && VirtualAlloc((void *)lo, hi - lo, 0x2000, 0x01) == (void *)lo) { g_gr[g_ngr].lo = lo; g_gr[g_ngr].hi = hi; g_ngr++; }
                } else if (g_guard_busy <= 4 && !g_guard_busy_what[g_guard_busy - 1]) { g_guard_busy_what[g_guard_busy - 1] = mi.abase; g_guard_busy_type[g_guard_busy - 1] = mi.type | (u64)mi.state << 32; g_guard_busy_size[g_guard_busy - 1] = mi.size; }
                if (e <= q) break; q = e;
            }
        } }   /* MEM_RESERVE, PAGE_NOACCESS */
}
/* frees the guard ranges overlapping [a, a + n); the freed ranges go to took[] (at most tmax; further overlaps are left
   reserved, and the mapping then fails as it would without the guard) */
static int guard_take(u64 a, u64 n, GuardEnt *took, int tmax) {
    int nt = 0; if (!g_ngr || !n || a + n <= g_guard_lo || a >= g_guard_hi) return 0;
    for (int i = 0; i < g_ngr && nt < tmax; ) {
        GuardEnt e = g_gr[i];
        if (e.hi <= a || e.lo >= a + n) { i++; continue; }
        VirtualFree((void *)e.lo, 0, 0x8000); took[nt++] = e; g_gr[i] = g_gr[--g_ngr];
    }
    return nt;
}
static void guard_add(u64 lo, u64 hi) {
    if (hi <= lo) return;
    if (g_ngr < GUARD_ENT && VirtualAlloc((void *)lo, hi - lo, 0x2000, 0x01) == (void *)lo) { g_gr[g_ngr].lo = lo; g_gr[g_ngr].hi = hi; g_ngr++; g_guard_rereserved++; }
    else g_guard_lost += hi - lo;
}
/* after the mapping: the freed ranges are reserved again - only their parts outside [a, a + n) (64 KB granules) when the
   mapping was made there, all of them when it failed */
static void guard_give_back(const GuardEnt *took, int nt, u64 a, u64 n, int mapped) {
    u64 al = a & ~0xFFFFull, bl = (a + n + 0xFFFF) & ~0xFFFFull;
    for (int k = 0; k < nt; k++) {
        if (!mapped) { guard_add(took[k].lo, took[k].hi); continue; }
        if (took[k].lo < al) guard_add(took[k].lo, al < took[k].hi ? al : took[k].hi);
        if (bl < took[k].hi) guard_add(bl > took[k].lo ? bl : took[k].lo, took[k].hi);
    }
}
/* (callers that only need the range free) */
static void plat_guard_release(u64 a, u64 n) { GuardEnt t[64]; guard_lock(); guard_take(a, n, t, 64); guard_unlock(); }
/* w42_p5 (v0.6.0 P5, audit M5): the Windows protection of game DATA memory (every mapping the game makes through the
   memory API, its pools / arenas / lazy regions, and our own data placed at fixed game addresses). 0x40 PAGE_EXECUTE_READWRITE
   = as before; --nx-data (dev, default off): 0x04 PAGE_READWRITE - data can never be executed. Set once, from the command
   line, before the first allocation (main pre-scans for it). Code keeps executable memory: the module images (eboot, prx)
   with their stub / cave / detour areas are allocated separately (plat_alloc_rwx in load_module). MEM_WRITE_WATCH is
   independent of this protection and stays on (write-tracking service, P1). */
static u32 g_data_prot = 0x40;
static int g_nx_data;   /* (g_data_prot == 0x04) */
/* game memory is allocated with MEM_WRITE_WATCH so the GPU layer can find pages the CPU changed */
static void *guard_map(void *a, u64 n, u32 type) {
    GuardEnt took[64]; int nt = 0, g = a && g_gr && (u64)a < g_guard_hi && (u64)a + n > g_guard_lo;
    if (g) { guard_lock(); nt = guard_take((u64)a, n, took, 64); }
    void *p = VirtualAlloc(a, n, type | 0x200000, g_data_prot); if (!p) p = VirtualAlloc(a, n, type, g_data_prot);
    if (g) { guard_give_back(took, nt, (u64)a, n, p == a); guard_unlock(); }
    return p;
}
static void *plat_alloc_at(void *a, u64 n) { return guard_map(a, n, 0x3000); }
/* t109: address space only (MEM_RESERVE, write-watched like plat_alloc_at); pieces of it are committed later with
   plat_commit. Reserved pages cost neither RAM nor commit. */
static void *plat_reserve_at(void *a, u64 n) { return guard_map(a, n, 0x2000); }
static int plat_commit(void *a, u64 n) { int ok = VirtualAlloc(a, n, 0x1000, g_data_prot) == a; if (ok) ptab_set((u64)a, n, g_data_prot); return ok; }
__declspec(dllimport) int WINAPI VirtualProtect(void *, u64, u32, u32 *);
static int plat_commit_ro(void *a, u64 n) { int ok = VirtualAlloc(a, n, 0x1000, 0x02) == a; if (ok) ptab_set((u64)a, n, 0x02); return ok; }   /* t111: PAGE_READONLY until imported */
static int plat_protect_rwx(void *a, u64 n) { u32 old; int ok = VirtualProtect(a, n, g_data_prot, &old) != 0; if (ok) ptab_set((u64)a, n, g_data_prot); return ok; }   /* (game data: writable again; executable only without --nx-data) */
static void *plat_alloc_data(u64 n) { return VirtualAlloc(0, n, 0x3000, g_data_prot); }   /* w42_p5 M5: game data anywhere (was plat_alloc_rwx) */
/* t109: committed memory of this process by kind, walking the address space (MEMORY_BASIC_INFORMATION per region).
   in_game(lo, hi) says how many bytes of [lo, hi) lie in game memory. */
__declspec(dllimport) void *WINAPI GetModuleHandleA(const char *); __declspec(dllimport) void *WINAPI GetProcAddress(void *, const char *);
/* t110: how much of [lo, hi) is in RAM, from up to 512 sampled pages (K32QueryWorkingSetEx; 0 when not available) */
static u64 plat_resident(u64 lo, u64 hi) {
    static int (WINAPI *qws)(void *, void *, u32); static int looked;
    if (!looked) { looked = 1; void *k = GetModuleHandleA("kernel32.dll"); if (k) qws = (int (WINAPI *)(void *, void *, u32))GetProcAddress(k, "K32QueryWorkingSetEx"); }
    if (!qws || hi <= lo) return 0;
    u64 np = (hi - lo) >> 12; if (!np) return 0;
    u32 ns = np < 512 ? (u32)np : 512;
    struct { u64 va, attr; } q[512];
    for (u32 i = 0; i < ns; i++) q[i].va = lo + ((np * i / ns) << 12);
    if (!qws((void *)(i64)-1, q, ns * 16)) return 0;
    u64 v = 0; for (u32 i = 0; i < ns; i++) if (q[i].attr & 1) v++;   /* Valid: in the working set */
    return (hi - lo) / ns * v;
}
/* t109: committed memory of this process by kind, walking the address space (MEMORY_BASIC_INFORMATION per region).
   in_game(lo, hi) says how many bytes of [lo, hi) lie in game memory. t110: the private memory outside game memory
   in RAM (sampled), and the largest such allocations. */
typedef struct { u64 abase, bytes, res; } PlatTopAlloc;
typedef struct { u64 priv, priv_game, mapped, image, nreg, other_res, image_res; PlatTopAlloc top[8]; } PlatMemWalk;
static void pmw_top(PlatMemWalk *o, u64 ab, u64 by, u64 rs) {
    if (!by) return;
    int k = 8; while (k > 0 && o->top[k - 1].bytes < by) k--;
    if (k >= 8) return;
    for (int j = 7; j > k; j--) o->top[j] = o->top[j - 1];
    o->top[k].abase = ab; o->top[k].bytes = by; o->top[k].res = rs;
}
static int plat_mem_walk(PlatMemWalk *o, u64 (*in_game)(u64, u64)) {
    for (u32 i = 0; i < sizeof *o; i++) ((u8 *)o)[i] = 0;
    u64 cur_ab = 0, cur_by = 0, cur_rs = 0;
    for (u64 a = 0x10000; a < 0x7FFFFFFF0000ull;) {
        struct { u64 base, abase; u32 aprot; u16 part, pad; u64 size; u32 state, prot, type, pad2; } mi;
        if (VirtualQuery((const void *)a, &mi, sizeof mi) != sizeof mi || !mi.size) break;
        if (mi.abase != cur_ab) { pmw_top(o, cur_ab, cur_by, cur_rs); cur_ab = mi.abase; cur_by = cur_rs = 0; }
        if (mi.state == 0x1000) {   /* MEM_COMMIT */
            if (mi.type == 0x20000) { u64 g = in_game ? in_game(mi.base, mi.base + mi.size) : 0; o->priv += mi.size; o->priv_game += g;
                if (!g) { u64 r = plat_resident(mi.base, mi.base + mi.size); o->other_res += r; cur_by += mi.size; cur_rs += r; } }
            else if (mi.type == 0x40000) o->mapped += mi.size;
            else if (mi.type == 0x1000000) { o->image += mi.size; o->image_res += plat_resident(mi.base, mi.base + mi.size); }
        }
        o->nreg++;
        u64 nx = mi.base + mi.size; if (nx <= a) break; a = nx;
    }
    pmw_top(o, cur_ab, cur_by, cur_rs);
    return 1;
}
/* t110: the heaps of this process (HeapSummary: committed bytes each); crt = the C runtime's heap (malloc) */
typedef struct { u64 n, committed, crt; u64 top[4]; } PlatHeaps;
static int plat_heaps(PlatHeaps *o) {
    for (u32 i = 0; i < sizeof *o; i++) ((u8 *)o)[i] = 0;
    void *k = GetModuleHandleA("kernel32.dll"); if (!k) return 0;
    u32 (WINAPI *gph)(u32, void **) = (u32 (WINAPI *)(u32, void **))GetProcAddress(k, "GetProcessHeaps");
    int (WINAPI *hs)(void *, u32, void *) = (int (WINAPI *)(void *, u32, void *))GetProcAddress(k, "HeapSummary");
    if (!gph || !hs) return 0;
    void *h[256]; u32 n = gph(256, h); if (n > 256) n = 256;
    void *crt = 0; { void *m = GetModuleHandleA("msvcrt.dll"); if (m) { i64 (*ghh)(void) = (i64 (*)(void))GetProcAddress(m, "_get_heap_handle"); if (ghh) crt = (void *)ghh(); } }
    for (u32 i = 0; i < n; i++) {
        struct { u32 cb; u64 alloc, committed, reserved, maxres; } sm; sm.cb = sizeof sm;
        if (!hs(h[i], 0, &sm)) continue;
        o->n++; o->committed += sm.committed; if (h[i] == crt) o->crt = sm.committed;
        int q = 4; while (q > 0 && o->top[q - 1] < sm.committed) q--;
        if (q < 4) { for (int j = 3; j > q; j--) o->top[j] = o->top[j - 1]; o->top[q] = sm.committed; }
    }
    return 1;
}
/* t113: the allocation (VirtualAlloc / mapping base) an address lies in; 0 when the address is free */
static u64 plat_alloc_base(const void *p) {
    struct { u64 base, abase; u32 aprot; u16 part, pad; u64 size; u32 state, prot, type, pad2; } mi;
    if (!p || VirtualQuery(p, &mi, sizeof mi) != sizeof mi || mi.state == 0x10000) return 0;
    return mi.abase;
}
/* t113: what the heaps hold (HeapWalk under HeapLock - at exit only: it holds each heap's lock while it walks):
   busy and free bytes per kind of heap (0 the C runtime's malloc heap, 1 the process heap: the graphics driver and
   Windows libraries, 2 other heaps), and the allocation bases of their segments and of their blocks of 1 MB and more,
   so the memory report can name those allocations */
typedef struct { u64 abase; u8 kind, big; } PlatHeapReg;
typedef struct { PlatHeapReg r[512]; int nr; u64 busy[3], nbusy[3], freeb[3], big[3], nbig[3]; int walked[3]; } PlatHeapWalk;
static void phw_add(PlatHeapWalk *o, u64 ab, u8 kind, u8 big) {
    if (!ab) return;
    for (int i = 0; i < o->nr; i++) if (o->r[i].abase == ab) return;
    if (o->nr < 512) { o->r[o->nr].abase = ab; o->r[o->nr].kind = kind; o->r[o->nr].big = big; o->nr++; }
}
static int plat_heap_walk(PlatHeapWalk *o) {
    for (u32 i = 0; i < sizeof *o; i++) ((u8 *)o)[i] = 0;
    void *k = GetModuleHandleA("kernel32.dll"); if (!k) return 0;
    u32 (WINAPI *gph)(u32, void **) = (u32 (WINAPI *)(u32, void **))GetProcAddress(k, "GetProcessHeaps");
    void *(WINAPI *gp)(void) = (void *(WINAPI *)(void))GetProcAddress(k, "GetProcessHeap");
    int (WINAPI *hw)(void *, void *) = (int (WINAPI *)(void *, void *))GetProcAddress(k, "HeapWalk");
    int (WINAPI *hl)(void *) = (int (WINAPI *)(void *))GetProcAddress(k, "HeapLock");
    int (WINAPI *hu)(void *) = (int (WINAPI *)(void *))GetProcAddress(k, "HeapUnlock");
    if (!gph || !gp || !hw || !hl || !hu) return 0;
    void *crt = 0; { void *m = GetModuleHandleA("msvcrt.dll"); if (m) { i64 (*ghh)(void) = (i64 (*)(void))GetProcAddress(m, "_get_heap_handle"); if (ghh) crt = (void *)ghh(); } }
    void *ph = gp();
    void *h[256]; u32 n = gph(256, h); if (n > 256) n = 256;
    for (u32 i = 0; i < n; i++) {
        u8 kind = h[i] == crt ? 0 : h[i] == ph ? 1 : 2;
        struct { void *data; u32 cb; u8 ovh, reg; u16 flags; union { struct { void *hmem; u32 res[3]; } b; struct { u32 committed, uncommitted; void *first, *last; } r; } u; } e;   /* PROCESS_HEAP_ENTRY */
        e.data = 0;
        if (!hl(h[i])) continue;
        o->walked[kind] = 1;
        while (hw(h[i], &e)) {
            if (e.flags & 0x0001) phw_add(o, plat_alloc_base(e.data), kind, 0);   /* PROCESS_HEAP_REGION: a segment */
            else if (e.flags & 0x0004) { o->busy[kind] += e.cb; o->nbusy[kind]++;   /* PROCESS_HEAP_ENTRY_BUSY */
                if (e.cb >= (1u << 20)) { o->big[kind] += e.cb; o->nbig[kind]++; phw_add(o, plat_alloc_base(e.data), kind, 1); } }
            else if (!(e.flags & 0x0002)) o->freeb[kind] += e.cb;   /* (not PROCESS_HEAP_UNCOMMITTED_RANGE): free and committed */
        }
        hu(h[i]);
    }
    return 1;
}
/* t107e: why plat_alloc_at(a, n) failed: the error code and the first allocation found inside [a, a+n) (0 when none) */
static u32 plat_alloc_fail_info(u64 a, u64 n, u64 *ob, u64 *osz, u32 *ostate, u32 *otype) {
    u32 err = GetLastError(); *ob = *osz = 0; *ostate = *otype = 0;
    for (u64 x = a; x < a + n;) {
        struct { u64 base, abase; u32 aprot; u16 part, pad; u64 size; u32 state, prot, type, pad2; } mi;
        if (VirtualQuery((const void *)x, &mi, sizeof mi) != sizeof mi || !mi.size) break;
        if (mi.state != 0x10000) { *ob = mi.abase; *osz = mi.base + mi.size - mi.abase; *ostate = mi.state; *otype = mi.type; break; }   /* not MEM_FREE */
        x = mi.base + mi.size;
    }
    return err;
}
/* w60_207 (P1e pulled into P1c; --ngf-mem-wt, dev, off): ONE write-tracking service. The OS write watch (GetWriteWatch) is
   reset by whoever asks first, so a second user would miss pages. Every resetting query goes through plat_dirty_pages; with the
   service on, the pages it returns are also appended to a journal (lock-free ring, per-slot sequence). Subscribers (ngf_mem)
   read the journal from their own cursor and the not-yet-reset pages with plat_dirty_list; a cursor overtaken by more than the
   ring size reports an overflow (the subscriber then checks everything). Native Windows API only; no PS4 model. */
enum { WT_RING = 1 << 17 };
typedef struct { volatile unsigned long long seq, page; } WtEnt;
static WtEnt g_wt_ring[WT_RING]; static volatile unsigned long long g_wt_seq; static int g_wt_on;
static void wt_note(void **pg, unsigned long long n) {
    for (unsigned long long i = 0; i < n; i++) { unsigned long long s = __atomic_fetch_add(&g_wt_seq, 1, __ATOMIC_RELAXED); WtEnt *e = &g_wt_ring[s & (WT_RING - 1)];
        __atomic_store_n(&e->seq, ~0ull, __ATOMIC_RELAXED); __atomic_store_n(&e->page, (unsigned long long)pg[i], __ATOMIC_RELAXED); __atomic_store_n(&e->seq, s, __ATOMIC_RELEASE); }
}
/* journal entries from *cur: calls f(ctx, page) for each; returns 0 ok, 1 overflow (entries lost; cursor moved to the oldest kept) */
static int wt_read(unsigned long long *cur, void (*f)(void *, unsigned long long), void *ctx) {
    unsigned long long end = __atomic_load_n(&g_wt_seq, __ATOMIC_ACQUIRE), c = *cur; int ovf = 0;
    if (end - c > WT_RING) { ovf = 1; c = end - WT_RING; }
    for (; c < end; c++) { WtEnt *e = &g_wt_ring[c & (WT_RING - 1)]; unsigned long long s = __atomic_load_n(&e->seq, __ATOMIC_ACQUIRE);
        if (s == ~0ull || s < c) break;   /* not written yet: read it next time */
        unsigned long long p = __atomic_load_n(&e->page, __ATOMIC_RELAXED);
        if (__atomic_load_n(&e->seq, __ATOMIC_ACQUIRE) != c) { ovf = 1; continue; }   /* overwritten meanwhile */
        f(ctx, p); }
    *cur = c; return ovf;
}
/* w60_220 (P1e, --ngf-wts, dev, off; P1E_DESIGN.md): ONE write-tracking service = a virtual write watch per client. Only this
   service resets the OS write watch (GetWriteWatch with reset). Every page a reset returns is also set in the pending set of
   every OTHER client; a client's own query returns the OS pages plus its pending pages in the range (ascending) and clears
   them. So each client sees exactly what an exclusive write watch would give it, whoever resets first. Client 0 = E6 and the
   other platform users (they already shared one OS state: unchanged among themselves), client 1 = ngf_mem. Pending sets:
   sparse bitsets, 1 MB chunks of 256 pages (open addressing, static). Native Windows API only; no PS4 model. Off: the
   plat_dirty_* functions below are exactly the old code. */
static u64 plat_ticks(void);
enum { WTS_CL = 4, WTS_HN = 1 << 16 };   /* n345: client 3 = the texture registry (WWTEX) */   /* w50 RMIR: client 2 = the NGF read mirror (subscribed only when on) */
typedef struct { u64 key, b[4]; } WtsChunk;   /* key = chunk index * 2 + 1 (0 = empty) */
static WtsChunk g_wts_h[WTS_CL][WTS_HN]; static u32 g_wts_nh[WTS_CL]; static u64 g_wts_pend[WTS_CL], g_wts_lo[WTS_CL], g_wts_hi[WTS_CL];
static int g_wts_on; static volatile int g_wts_lk; static u32 g_wts_ovf[WTS_CL];
static u64 g_wts_n_reset[WTS_CL], g_wts_n_ospg[WTS_CL], g_wts_n_given[WTS_CL], g_wts_n_merge[WTS_CL], g_wts_n_marked[WTS_CL], g_wts_n_list[WTS_CL], g_wts_t_lock;
static volatile u64 g_wts_os_t[WTS_CL], g_wts_os_n[WTS_CL], g_wts_spin_t, g_wts_spin_n;   /* n205 WTSPROF (dev diagnostic, always counted): OS write-watch query time per client, lock spin time */
/* w60_231 (P1e diagnostic for the N408b / N411a Chapter 1 freeze with --ngf-wts): the lock remembers its holder (thread id,
   caller, time taken). A waiter that spins for more than 2 s writes ONE report straight to the log handle (pw_direct: not
   through the log ring, which a stalled program may not drain) - holder, waiter, callers as exe RVAs (UntilDawn.map). No other
   behaviour change. */
__declspec(dllimport) u32 WINAPI GetCurrentThreadId(void); static u64 plat_ticks_per_sec(void); extern char __ImageBase;
static volatile u32 g_wts_own_tid; static volatile u64 g_wts_own_ra, g_wts_own_t; static volatile int g_wts_stall_said;
static u32 wts_fmt_hex(char *o, u64 v) { u32 n = 0; char t[16]; do { t[n++] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v); for (u32 i = 0; i < n; i++) o[i] = t[n - 1 - i]; return n; }
static u32 wts_fmt_s(char *o, const char *s) { u32 n = 0; while (s[n]) { o[n] = s[n]; n++; } return n; }
static volatile u32 g_wts_depth;   /* w60_232: re-entrant for its owner */
__attribute__((noinline)) static void wts_lock(void) {
    u64 ra = (u64)__builtin_return_address(0), t0 = 0; u32 sp = 0;
    if (g_wts_own_tid == GetCurrentThreadId()) { g_wts_depth++; return; }   /* (only this thread can have set it to its own id) */
    u64 ts_ = 0; if (__atomic_load_n(&g_wts_lk, __ATOMIC_RELAXED)) ts_ = plat_ticks();   /* n205 WTSPROF */
    while (__atomic_exchange_n(&g_wts_lk, 1, __ATOMIC_ACQUIRE)) { __builtin_ia32_pause(); if (!ts_) ts_ = plat_ticks();
        if (!(++sp & 0xFFFF)) { u64 now = plat_ticks(); if (!t0) t0 = now;
            else if (now - t0 > 2 * plat_ticks_per_sec() && !__atomic_exchange_n(&g_wts_stall_said, 1, __ATOMIC_RELAXED)) {
                char m[400]; u32 n = 0; u64 ib = (u64)&__ImageBase, ht = g_wts_own_t;
                n += wts_fmt_s(m + n, "\n*** w60_231 wts STALL: thread 0x"); n += wts_fmt_hex(m + n, GetCurrentThreadId());
                n += wts_fmt_s(m + n, " waited > 2 s for the write-tracking lock (caller exe+0x"); n += wts_fmt_hex(m + n, ra - ib);
                n += wts_fmt_s(m + n, "); holder thread 0x"); n += wts_fmt_hex(m + n, g_wts_own_tid);
                n += wts_fmt_s(m + n, " took it at caller exe+0x"); n += wts_fmt_hex(m + n, g_wts_own_ra - ib);
                n += wts_fmt_s(m + n, ", held for ms 0x"); n += wts_fmt_hex(m + n, ht && now > ht ? (now - ht) * 1000 / plat_ticks_per_sec() : 0);
                n += wts_fmt_s(m + n, "\n"); if (!g_stdout) g_stdout = GetStdHandle((u32)-11); pw_direct(g_stdout, m, n); } } }
    g_wts_own_tid = GetCurrentThreadId(); g_wts_own_ra = ra; g_wts_own_t = plat_ticks(); g_wts_depth = 1;
    if (ts_) { g_wts_spin_t += g_wts_own_t - ts_; g_wts_spin_n++; }   /* n205 WTSPROF (under the lock) */
}
static void wts_unlock(void) { if (--g_wts_depth) return; g_wts_own_tid = 0; __atomic_store_n(&g_wts_lk, 0, __ATOMIC_RELEASE); }
static u64 g_wts_n_stop, g_wts_t_stopwait, g_wts_t_stopwait_max; static int g_wts_stop_held; static u32 g_wts_nh_max[WTS_CL];   /* w60_232 */
/* w60_233 (P1e memory): pages are kept for a client only while it is SUBSCRIBED. Client 0 (E6 / platform) always; client 1
   (ngf_mem) from its window start (wts_clear(1), which already discarded everything before) to its window end (wts_unsub).
   N415: E6-only runs kept 426584 pages / 1814 chunks for a client that never asked (a long soak would hit the 32768-chunk
   limit). Same answers to every query: pages kept outside a window were discarded at the next window start anyway. */
static volatile int g_wts_sub[WTS_CL] = {1, 0}; static u64 g_wts_n_unsub_skip;
/* w47 WWSKIP (--ngf-c5-wwskip, dev EXPERIMENT, OFF; ngf_c5.c): an OBSERVER of the service's resets (g_w47_wkon = 0: no effect). Who
   resets is unchanged. Each resetting query is bracketed by a begin / end count (equal = no reset in progress), and every page whose OS
   watch a reset clears stamps its 64 KB block (direct-mapped table; aliasing only makes more blocks look written) with that reset's
   number, so C5 can ask without any lock whether a page was harvested after a given reset. A client-0 reset that does not come from
   WWSKIP's own pass is counted (another client-0 user: WWSKIP then stops). */
enum { W47_WK_STN = 1 << 20 };
static volatile int g_w47_wkon, g_w47_wkself; static volatile u64 g_w47_wksb, g_w47_wkse, g_w47_wkfor; static u32 *g_w47_wkst;
enum { W47_IM_PSN = 1 << 22 }; static u32 *g_w47_imps;   /* w47 IMMUT (--ngf-c5-immut, dev, OFF; ngf_c5.c): the same stamps per 4 KB PAGE (direct-mapped; 0 = not allocated) */
static void w47_wk_stamp(void **pg, u64 n) {   /* (service lock held) */
    u32 s = (u32)g_w47_wksb;
    for (u64 i = 0; i < n; i++) __atomic_store_n(&g_w47_wkst[((u64)pg[i] >> 16) & (W47_WK_STN - 1)], s, __ATOMIC_RELAXED);
    if (g_w47_imps) for (u64 i = 0; i < n; i++) __atomic_store_n(&g_w47_imps[((u64)pg[i] >> 12) & (W47_IM_PSN - 1)], s, __ATOMIC_RELAXED);   /* w47 IMMUT */
}
static WtsChunk *wts_chunk(u32 c, u64 ci, int make) {
    u64 k = ci * 2 + 1; u32 h = (u32)((ci * 0x9E3779B97F4A7C15ull) >> 40) & (WTS_HN - 1);
    for (u32 i = 0; i < 128; i++) { WtsChunk *e = &g_wts_h[c][(h + i) & (WTS_HN - 1)];
        if (e->key == k) return e;
        if (!e->key) { if (!make) return 0; if (g_wts_nh[c] >= WTS_HN / 2) { g_wts_ovf[c]++; return 0; } e->key = k; if (++g_wts_nh[c] > g_wts_nh_max[c]) g_wts_nh_max[c] = g_wts_nh[c]; return e; } }
    if (make) g_wts_ovf[c]++;
    return 0;
}
static void wts_mark(u32 c, u64 pg) {
    pg &= ~4095ull; WtsChunk *e = wts_chunk(c, pg >> 20, 1); if (!e) return;
    u32 bi = (u32)(pg >> 12) & 255; u64 m = 1ull << (bi & 63);
    if (e->b[bi >> 6] & m) return;
    e->b[bi >> 6] |= m; if (!g_wts_pend[c]++) { g_wts_lo[c] = pg; g_wts_hi[c] = pg + 4096; }
    else { if (pg < g_wts_lo[c]) g_wts_lo[c] = pg; if (pg + 4096 > g_wts_hi[c]) g_wts_hi[c] = pg + 4096; }
    g_wts_n_marked[c]++;
}
static int wts_in(u32 c, u64 lo, u64 hi) { return g_wts_pend[c] && lo < g_wts_hi[c] && g_wts_lo[c] < hi; }
/* pending pages of client c in [lo, hi) ascending, at most max; clr: taken out of the pending set */
static u64 wts_pages(u32 c, u64 lo, u64 hi, void **out, u64 max, int clr) {
    u64 n = 0; lo &= ~4095ull; if (!wts_in(c, lo, hi)) return 0;
    u64 a = lo > g_wts_lo[c] ? lo : g_wts_lo[c], z = hi < g_wts_hi[c] ? hi : g_wts_hi[c];
    for (u64 ci = a >> 20; ci <= (z - 1) >> 20 && n < max; ci++) { WtsChunk *e = wts_chunk(c, ci, 0); if (!e) continue;
        for (u32 w = 0; w < 4 && n < max; w++) { u64 bits = e->b[w];
            while (bits && n < max) { u32 t = (u32)__builtin_ctzll(bits); bits &= bits - 1;
                u64 pg = (ci << 20) | ((u64)(w * 64 + t) << 12); if (pg < lo || pg >= hi) continue;
                out[n++] = (void *)pg; if (clr) { e->b[w] &= ~(1ull << t); if (!--g_wts_pend[c]) g_wts_lo[c] = g_wts_hi[c] = 0; } } } }
    return n;
}
/* n268 WTSSAFE (--ngf-wts-safe, dev, OFF; 19 Dec write-watch audit): a resetting GetWriteWatch whose output array is smaller than the
   range's page count is undocumented on what happens to the pages it cannot report (Microsoft documents neither keep nor drop). Query
   in windows of at most (room) pages each, so the OS can never truncate: the windows not reached stay un-reset (reported next query). */
static int g_wts_safe; static u64 g_wts_win_n, g_wts_win_cut;
static int ww_reset_q(void *base, u64 size, void **out, u64 *pcnt, u32 *gran) {
    u64 max = *pcnt, a = (u64)base, e = a + size;
    if (!g_wts_safe || ((e + 4095) >> 12) - (a >> 12) <= max) return (int)GetWriteWatch(1, base, size, out, pcnt, gran);
    g_wts_win_n++; u64 n = 0;
    while (a < e && n < max) { u64 room = max - n, we = (a & ~4095ull) + room * 4096; if (we > e) we = e;
        u64 c = room; if (GetWriteWatch(1, (void *)a, we - a, out + n, &c, gran)) return -1; n += c; a = we; }
    if (a < e) g_wts_win_cut++;
    *pcnt = n; return 0;
}
/* the service's resetting query for client c (lock held by the caller) */
static i64 wts_reset_locked(u32 c, void *base, u64 size, void **out, u64 max) {
    u64 cnt = max; u32 gran = 0;
    int ww_ = g_w47_wkon; if (ww_) { __atomic_add_fetch(&g_w47_wksb, 1, __ATOMIC_SEQ_CST); if (c == 0 && !g_w47_wkself) g_w47_wkfor++; }   /* w47 WWSKIP (observer) */
    u64 tq_ = plat_ticks(); int ge_ = ww_reset_q(base, size, out, &cnt, &gran); g_wts_os_t[c] += plat_ticks() - tq_; g_wts_os_n[c]++;   /* n205 WTSPROF (lock held) */
    if (ge_) { if (ww_) __atomic_store_n(&g_w47_wkse, g_w47_wksb, __ATOMIC_SEQ_CST); return -1; }
    if (ww_) { w47_wk_stamp(out, cnt); __atomic_store_n(&g_w47_wkse, g_w47_wksb, __ATOMIC_SEQ_CST); }   /* (before the merge below reuses out[]) */
    g_wts_n_reset[c]++; g_wts_n_ospg[c] += cnt;
    if (g_wt_on && cnt) wt_note(out, cnt);   /* w60_207 journal (dev diagnostic) */
    for (u32 o = 0; o < WTS_CL; o++) if (o != c) { if (!g_wts_sub[o]) { g_wts_n_unsub_skip += cnt; continue; }   /* w60_233 */
        for (u64 i = 0; i < cnt; i++) wts_mark(o, (u64)out[i]); }
    u64 lo = (u64)base & ~4095ull, hi = (u64)base + size;
    if (wts_in(c, lo, hi)) { g_wts_n_merge[c]++;
        for (u64 i = 0; i < cnt; i++) wts_mark(c, (u64)out[i]);   /* (own OS pages join the pending ones: one ascending list) */
        u64 k = wts_pages(c, lo, hi, out, max, 1); if (k > cnt) g_wts_n_given[c] += k - cnt; cnt = k; }
    return (i64)cnt;
}
/* resetting query of client c: pages written in [base, base+size) since c's last query of them (-1: not watchable) */
static i64 wts_dirty(u32 c, void *base, u64 size, void **out, u64 max) {
    u64 t = plat_ticks(); wts_lock(); i64 r = wts_reset_locked(c, base, size, out, max); wts_unlock(); g_wts_t_lock += plat_ticks() - t; return r;
}
/* non-resetting query of client c (OS pages not yet reset + c's pending pages) */
static i64 wts_list(u32 c, void *base, u64 size, void **out, u64 max) {
    u64 cnt = max; u32 gran = 0; u64 lo = (u64)base & ~4095ull, hi = (u64)base + size;
    if (!g_wts_safe && !wts_in(c, lo, hi)) { if (GetWriteWatch(0, base, size, out, &cnt, &gran)) return -1; return (i64)cnt; }   /* (n268 WTSSAFE: unlocked pending test raced a concurrent reset) */
    wts_lock();
    if (g_wts_safe && !wts_in(c, lo, hi)) { int ge = (int)GetWriteWatch(0, base, size, out, &cnt, &gran); wts_unlock(); return ge ? -1 : (i64)cnt; }
    if (GetWriteWatch(0, base, size, out, &cnt, &gran)) { wts_unlock(); return -1; }
    g_wts_n_list[c]++;
    if (cnt < max) { for (u64 i = 0; i < cnt; i++) wts_mark(c, (u64)out[i]);   /* (written since c's last reset either way: safe in the pending set) */
        cnt = wts_pages(c, lo, hi, out, max, 0); }
    wts_unlock(); return (i64)cnt;
}
static void wts_clear(u32 c) { wts_lock(); for (u32 i = 0; i < WTS_HN; i++) g_wts_h[c][i].key = 0, g_wts_h[c][i].b[0] = g_wts_h[c][i].b[1] = g_wts_h[c][i].b[2] = g_wts_h[c][i].b[3] = 0;
    g_wts_nh[c] = 0; g_wts_pend[c] = 0; g_wts_lo[c] = g_wts_hi[c] = 0; g_wts_sub[c] = 1; wts_unlock(); }   /* w60_233: clear = subscribe */
static void wts_unsub(u32 c) { wts_lock(); for (u32 i = 0; i < WTS_HN; i++) if (g_wts_h[c][i].key) g_wts_h[c][i].key = 0, g_wts_h[c][i].b[0] = g_wts_h[c][i].b[1] = g_wts_h[c][i].b[2] = g_wts_h[c][i].b[3] = 0;
    g_wts_nh[c] = 0; g_wts_pend[c] = 0; g_wts_lo[c] = g_wts_hi[c] = 0; g_wts_sub[c] = c == 0; wts_unlock(); }   /* w60_233: window end (client 0 stays) */
static void say(const char *s); static void say_dec(i64 v);
/* w60_232: the service's report (was ngf_mem's nm_report: E6-only runs printed none). P1e gate counters + bitset memory + the
   stopped-thread regions that held the service lock (the w60_231 / N408b / N411a freeze fix). */
static void wts_report(void) {
    if (!g_wts_on) return; u64 tf = plat_ticks_per_sec();
    say("    w60_220 write-tracking service (--ngf-wts; client 0 = E6 / platform, 1 = ngf_mem): OS resets ");
    for (u32 c = 0; c < WTS_CL; c++) { say(c ? " / " : ""); say_dec((i64)g_wts_n_reset[c]); }
    say(", OS pages "); for (u32 c = 0; c < WTS_CL; c++) { say(c ? " / " : ""); say_dec((i64)g_wts_n_ospg[c]); }
    say(", pages set for the other client "); for (u32 c = 0; c < WTS_CL; c++) { say(c ? " / " : ""); say_dec((i64)g_wts_n_marked[c]); }
    say(", pages given from the pending set "); for (u32 c = 0; c < WTS_CL; c++) { say(c ? " / " : ""); say_dec((i64)g_wts_n_given[c]); }
    say(", merged queries "); for (u32 c = 0; c < WTS_CL; c++) { say(c ? " / " : ""); say_dec((i64)g_wts_n_merge[c]); }
    say(", merged lists "); for (u32 c = 0; c < WTS_CL; c++) { say(c ? " / " : ""); say_dec((i64)g_wts_n_list[c]); }
    say(", still pending "); for (u32 c = 0; c < WTS_CL; c++) { say(c ? " / " : ""); say_dec((i64)g_wts_pend[c]); }
    say(", set overflows "); for (u32 c = 0; c < WTS_CL; c++) { say(c ? " / " : ""); say_dec((i64)g_wts_ovf[c]); }
    say(", CPU time in the service "); say_dec((i64)(g_wts_t_lock * 1000000 / tf)); say(" us\n");
    if (g_wts_safe) { say("    n268 WTSSAFE: windowed resetting queries "); say_dec((i64)g_wts_win_n); say(", stopped with the array full (rest left un-reset) "); say_dec((i64)g_wts_win_cut); say("\n"); }
    say("    w60_232 write-tracking service memory: pending-set tables "); say_dec((i64)(sizeof g_wts_h / 1024)); say(" KB static (fixed), chunks in use at the peak ");
    for (u32 c = 0; c < WTS_CL; c++) { say(c ? " / " : ""); say_dec((i64)g_wts_nh_max[c]); } say(" of "); say_dec((i64)(WTS_HN / 2)); say(" allowed per client");
    say("; pages not kept for an unsubscribed client "); say_dec((i64)g_wts_n_unsub_skip);   /* w60_233 */
    say("; stopped-thread regions holding the service lock "); say_dec((i64)g_wts_n_stop); say(" (wait for the lock: total ");
    say_dec((i64)(g_wts_t_stopwait * 1000000 / tf)); say(" us, longest "); say_dec((i64)(g_wts_t_stopwait_max * 1000000 / tf)); say(" us)\n");
}
/* pages written by the CPU in [base, base+size) since the last call (reset); returns count, or -1 when not watchable */
__attribute__((noinline)) static i64 plat_dirty_pages(void *base, u64 size, void **out, u64 max) {
    u64 cnt = max; u32 gran = 0;
    if (g_wts_on) { i64 r = wts_dirty(0, base, size, out, max);   /* w60_220: client 0 of the service */
        if (g_feas_up && r > 0) feas_classify(out, r, (u64)__builtin_return_address(0));
        return r; }
    if (ww_reset_q(base, size, out, &cnt, &gran)) return -1;   /* n268 WTSSAFE */
    if (g_wt_on && cnt) wt_note(out, cnt);   /* w60_207: the write-tracking journal */
    if (g_feas_up && cnt) feas_classify(out, (i64)cnt, (u64)__builtin_return_address(0));   /* w36_feas M3 */
    return (i64)cnt;
}
/* t107b: the written pages without resetting (count, max = there may be more, -1 when not watchable) */
static i64 plat_dirty_list(void *base, u64 size, void **out, u64 max) {
    u64 cnt = max; u32 gran = 0;
    if (g_wts_on) return wts_list(0, base, size, out, max);   /* w60_220 */
    if (GetWriteWatch(0, base, size, out, &cnt, &gran)) return -1;
    return (i64)cnt;
}
/* same, without resetting (1 when any page in the range was written, 0 when none, -1 when not watchable) */
static i64 plat_any_dirty(void *base, u64 size) {
    void *pg[1]; u64 cnt = 1; u32 gran = 0;
    if (g_wts_on) { i64 r = wts_list(0, base, size, pg, 1); return r < 0 ? -1 : r ? 1 : 0; }   /* w60_220 */
    if (GetWriteWatch(0, base, size, pg, &cnt, &gran)) return -1;
    return cnt ? 1 : 0;
}
static volatile int g_plat_hard_exit;   /* w13_prep: shader-preparation workers are still inside the driver's compiler: the process ends without unloading the driver under them */
__declspec(dllimport) void *WINAPI GetCurrentProcess(void);
__declspec(dllimport) int WINAPI ReadProcessMemory(void *proc, const void *src, void *dst, u64 n, u64 *got);
/* w20_mem: copy n bytes of this process's memory without faulting (a page made inaccessible meanwhile - Fast Mode guards,
   coherence holds - makes it fail: 0) */
static int plat_read_safe(void *dst, const void *src, u64 n) { u64 got = 0; return ReadProcessMemory(GetCurrentProcess(), src, dst, n, &got) && got == n; }
static void plat_exit(int c) { plat_log_flush(0, 5000, 1); if (g_plat_hard_exit) TerminateProcess(GetCurrentProcess(), (u32)c); ExitProcess((u32)c); }   /* t146: the queued log text first */
static void plat_sleep_ms(u32 ms) { Sleep(ms); }
/* ---- the game's thread pointer and one extra per-thread slot (issue #9, w24_compat) ----
   The patched game code reads its thread pointer from a Windows TLS slot. Slots 0..63 live inside the TEB
   (TEB.TlsSlots, gs:[0x1480 + 8*idx]): one instruction, as before. Programs that inject DLLs (overlays, hooks,
   RGB / peripheral tools, the graphics driver itself) can use up those 64 before us; TlsAlloc then returns 64..1087,
   whose values Windows keeps in TEB.TlsExpansionSlots (gs:[0x1780] -> array, entry idx-64; the same storage
   TlsGetValue / TlsSetValue use, x64 TEB layout unchanged since Windows XP x64). Such a slot is read with two loads
   (patched sites jump to small stubs, e3_loader.c patch_tls). Slot codes: < 0x80000000 = gs:[code] (inline slot);
   0x80000000 | byte offset = expansion slot; TLS_SLOT_NONE = no slot.
   Both indices are taken at the very start of the program (entry), before the display / Vulkan driver DLLs load.
   --test-tls-burn N (test): N slots are taken first, so ours land at >= 64 on any PC. */
#define TLS_SLOT_NONE 0xFFFFFFFFu
static u32 g_tls_idx = TLS_SLOT_NONE, g_tls_extra_idx = TLS_SLOT_NONE, g_tls_burned;
static u32 tls_code(u32 idx) { return idx < 64 ? 0x1480 + 8 * idx : idx < 64 + 1024 ? 0x80000000u | (8 * (idx - 64)) : TLS_SLOT_NONE; }
static void plat_tls_reserve(int argc, char **argv) {
    for (int i = 1; i + 1 < argc; i++) if (str_eq(argv[i], "--test-tls-burn")) {
        u32 n = (u32)str_to_u64(argv[i + 1]); if (n > 1000) n = 1000;
        for (u32 k = 0; k < n; k++) if (TlsAlloc() != TLS_SLOT_NONE) g_tls_burned++;
    }
    if (g_tls_idx == TLS_SLOT_NONE) g_tls_idx = TlsAlloc();
    if (g_tls_extra_idx == TLS_SLOT_NONE) g_tls_extra_idx = TlsAlloc();
}
static u32 plat_tls_alloc_disp(void) {
    if (g_tls_idx == TLS_SLOT_NONE) g_tls_idx = TlsAlloc();
    u32 c = g_tls_idx == TLS_SLOT_NONE ? TLS_SLOT_NONE : tls_code(g_tls_idx);
    if (c == TLS_SLOT_NONE) { plat_write(0, "TlsAlloc found no free thread-local slot (all 1088 used by other programs' DLLs) - the game cannot start\n"); plat_exit(2); }
    return c;
}
static void plat_set_thread_pointer(void *tp) {
    TlsSetValue(g_tls_idx, tp);
    if (g_tls_extra_idx != TLS_SLOT_NONE) TlsSetValue(g_tls_extra_idx, 0);   /* (also makes this thread's expansion array exist) */
}
/* one more per-thread 8-byte slot for patched game code (slot code as above; 0 = none) */
static u32 plat_tls_extra_disp(void) {
    if (g_tls_extra_idx == TLS_SLOT_NONE) g_tls_extra_idx = TlsAlloc();
    u32 c = g_tls_extra_idx == TLS_SLOT_NONE ? TLS_SLOT_NONE : tls_code(g_tls_extra_idx);
    return c == TLS_SLOT_NONE ? 0 : c;
}
__declspec(dllimport) void *WINAPI TlsGetValue(u32);
static void *plat_get_thread_pointer(void) { return TlsGetValue(g_tls_idx); }

/* CONTEXT (x64) offsets */
#define CTX_RIP 0xF8
#define CTX_XMM0 0x1A0
typedef struct { u32 code; u32 flags; void *rec; void *address; u32 nparams; u32 pad; u64 info[15]; } ExcRec;
typedef struct { ExcRec *rec; u8 *ctx; } ExcPtrs;
#ifdef UD_NO_E6
enum { NOE6_ON = 1 };   /* w50 N1: production build, E6 absent */
#else
enum { NOE6_ON = 0 };
#endif
static void report_crash(const char *what, u64 code, u64 rip, u64 addr);
static void report_where(u64 rip, u64 rbp, u64 rsp);
static void crash_dump(const u64 *gregs, u64 rip, u64 fault);
static volatile u32 g_veh_ignore_tid, g_veh_ignore_tid2;   /* host-only threads (the controller readers, STATUS 49): their exceptions are left to Windows */
__declspec(dllimport) u32 WINAPI GetCurrentThreadId(void);
static int (*g_lz_fault_fn)(u64 addr, int write);   /* t111: game memory committed on first use (e3_hle.c lz_fault) */
static int (*g_w47_rc_fn)(u64 addr, int write, u64 rip);   /* w47 RC (--ngf-mem-cpuread, dev, OFF; diagnostic): claims only NON-EXECUTABLE data pages it protected itself */
static int (*g_coh_fault_fn)(u64 addr, int write, u64 rip);   /* t165 --gpu-coherence: CPU access to memory whose current bytes the GPU holds (e6_vk.c) */
static int (*g_wbg_fault_fn)(u64 addr, int write, u64 rip);   /* t198 label policy 4: a page with a GPU write into RAM in flight (e6_vk.c) */
#define HAVE_WBG_GUARDED 1
static void (*g_hp_stall_fn)(void);   /* w5_fast: more lines for the hitch profiler's stall report (e6_vk.c wbg_stall) */
static int (*g_wbg_last_fn)(u64 addr, int write, u64 rip);   /* w5_fast: label policy 4 - the last word on a fault in game memory no handler claimed (e6_vk.c wbg_fault_last) */
static int (*g_wbg_guarded_fn)(u64 a);   /* w3_perf: is this 4 KB page guarded now? (racy read, for scanners that would otherwise open it) */
static int plat_protect(void *a, u64 n, u32 prot, u32 *old) { u32 o = 0; int ok = VirtualProtect(a, n, prot, &o) != 0; if (old) *old = o; if (ok) ptab_set((u64)a, n, prot); return ok; }   /* t165; w60_228: recorded in the runtime's own table */
static WINAPI long plat_veh(ExcPtrs *ep) {
    u32 code = ep->rec->code;
#ifndef UD_NO_E6   /* w50 N1: in the production build (no E6) the handler resumes NOTHING: no page-fault service (E6 coherence / write-back guards,
                      lazy commit, lean tables, the dev CPU-read probe) and no trap-and-repair; every fault below is a crash report */
    if (code == 0xC0000005 && g_w47_rc_fn && ep->rec->nparams > 1 && ep->rec->info[0] != 8 && g_w47_rc_fn(ep->rec->info[1], ep->rec->info[0] == 1, *(u64 *)(ep->ctx + CTX_RIP))) return -1;   /* w47 RC */
    if (code == 0xC0000005 && g_nlean && ep->rec->nparams > 1 && ep->rec->info[0] != 8 && lean_fault(ep->rec->info[1])) return -1;   /* w20_mem v0.5 --lean-tables */
    if (code == 0xC0000005 && g_wbg_fault_fn && ep->rec->nparams > 1 && ep->rec->info[0] != 8 && g_wbg_fault_fn(ep->rec->info[1], ep->rec->info[0] == 1, *(u64 *)(ep->ctx + CTX_RIP))) return -1;   /* t198 */
    if (code == 0xC0000005 && g_coh_fault_fn && ep->rec->nparams > 1 && ep->rec->info[0] != 8 && g_coh_fault_fn(ep->rec->info[1], ep->rec->info[0] == 1, *(u64 *)(ep->ctx + CTX_RIP))) return -1;   /* t165 */
    if (code == 0xC0000005 && g_lz_fault_fn && ep->rec->nparams > 1 && ep->rec->info[0] != 8 && g_lz_fault_fn(ep->rec->info[1], ep->rec->info[0] == 1)) return -1;   /* read / write, not execute */
    if (code == 0xC0000005 && g_wbg_last_fn && ep->rec->nparams > 1 && ep->rec->info[0] != 8 && g_wbg_last_fn(ep->rec->info[1], ep->rec->info[0] == 1, *(u64 *)(ep->ctx + CTX_RIP))) return -1;   /* w5_fast */
#endif   /* UD_NO_E6 */
    if (g_veh_ignore_tid || g_veh_ignore_tid2) { u32 me = GetCurrentThreadId(); if (me == g_veh_ignore_tid || me == g_veh_ignore_tid2) return 0; }
    u64 *rip = (u64 *)(ep->ctx + CTX_RIP);
    /* (w42_p5 X3: no #UD is handled any more - EXTRQ and the CPU-compatibility sites are detoured at load, none trapped) */
    /* (w42_p5 X5b: no int3 is skipped any more - an int3 that reaches the handler is not in the static table: crash report below) */
    if (code == 0x406D1388 || code == 0x40010006 || code == 0x4001000A) return 0;  /* debugger notifications */
    if ((code & 0xF0000000u) != 0xC0000000u && code != 0x80000003) return 0;
    /* (w50 N1: --lump-repair (trap a call through a null pointer, rewrite registers, re-run) is REMOVED - user 12 Dec 18:08, audit X4) */
    { static volatile u32 crash_tid; u32 me = GetCurrentThreadId(); if (crash_tid == me) { plat_exit(3); return 0; } crash_tid = me; }   /* t111: a fault inside this thread's own crash report: stop */
    plat_log_flush(0, 2000, 1);   /* t146: queued log text out, then the report written directly */
    report_crash(code == 0x80000003 ? "GAME ASSERTION (int3 that cannot be detoured: not in the static table; never skipped)" : code == 0xC0000005 ? (ep->rec->nparams > 1 && ep->rec->info[0] == 8 ? "ACCESS VIOLATION (execute of non-executable memory)" : "ACCESS VIOLATION") : code == 0xC000001D ? "ILLEGAL INSTRUCTION" : "EXCEPTION",
                 code, *rip, ep->rec->nparams > 1 ? ep->rec->info[1] : 0);
    report_where(*rip, *(u64 *)(ep->ctx + 0xA0), *(u64 *)(ep->ctx + 0x98));
    crash_dump((const u64 *)(ep->ctx + 0x78), *rip, ep->rec->nparams > 1 ? ep->rec->info[1] : 0);   /* rax rcx rdx rbx rsp rbp rsi rdi r8-r15 */
    if (g_on_fatal) g_on_fatal();
    plat_exit(3);
    return 0;
}
static void plat_install_handlers(void) { AddVectoredExceptionHandler(1, (void *)plat_veh); }
static thread_body_fn g_body;
static WINAPI u32 thread_tramp(void *p) { (void)p; g_body(); return 0; }
__declspec(dllimport) u32 WINAPI SuspendThread(void *);
__declspec(dllimport) u32 WINAPI ResumeThread(void *);
__declspec(dllimport) int WINAPI GetThreadContext(void *, void *);
static void report_where(u64 rip, u64 rbp, u64 rsp); static void plat_stop_lock(void); static void plat_stop_unlock(void);
static u64 plat_ticks_per_sec(void); static u64 plat_ticks(void);
static int plat_run_thread(thread_body_fn fn, u64 stack, int timeout_s) {
    g_body = fn;
    void *t = CreateThread(0, stack, (void *)thread_tramp, 0, 0 /* commit the whole stack: PS4 code never probes its stack */, 0);
    if (!t) return -1;
    if (!g_timeout_play) { if (WaitForSingleObject(t, timeout_s <= 0 ? 0xFFFFFFFFu /* INFINITE: the player-facing program */ : (u32)timeout_s * 1000u) == 0) return 0; }
    else {   /* w6_fast --timeout-play: the seconds of the shader preparation screen do not count (g_timeout_hold) */
        u64 f = plat_ticks_per_sec(), left = (u64)timeout_s * f, last = plat_ticks();
        for (;;) { if (WaitForSingleObject(t, 200) == 0) return 0;
            u64 now = plat_ticks(), d = now - last; last = now;
            if (g_timeout_hold) { g_timeout_held += d; continue; }
            if (d >= left) break; left -= d; } }
    static __attribute__((aligned(16))) u8 ctx[1232];
    for (int k = 0; k < 3; k++) {
        plat_stop_lock();   /* t165w (review 2, N5) */
        SuspendThread(t);
        for (u64 z = 0; z < sizeof ctx; z++) ctx[z] = 0;
        *(u32 *)(ctx + 0x30) = 0x100003;           /* CONTEXT_CONTROL | CONTEXT_INTEGER */
        int okc = GetThreadContext(t, ctx);
        ResumeThread(t); plat_stop_unlock();
        if (okc) report_where(*(u64 *)(ctx + 0xF8), *(u64 *)(ctx + 0xA0), *(u64 *)(ctx + 0x98));   /* (reported with the thread running: the report may need locks) */
        Sleep(300);
    }
    return 1;
}
static u64 plat_ticks_per_sec(void) { i64 f; QueryPerformanceFrequency(&f); return (u64)f; }
static u64 plat_ticks(void) { i64 c; QueryPerformanceCounter(&c); return (u64)c; }
__declspec(dllimport) void WINAPI GetSystemTimeAsFileTime(u64 *);
/* wall-clock time: nanoseconds since 1970-01-01 UTC */
static u64 plat_wall_ns(void) { u64 ft = 0; GetSystemTimeAsFileTime(&ft); return (ft - 116444736000000000ull) * 100ull; }
__declspec(dllimport) int WINAPI GetModuleHandleExA(u32, const void *, void **);
__declspec(dllimport) u32 WINAPI GetModuleFileNameA(void *, char *, u32);
/* host module containing an address: its base (0 if none) and file name */
static u64 plat_module_of(u64 a, char *name, u32 n) {
    void *h = 0; name[0] = 0;
    if (!GetModuleHandleExA(6 /* FROM_ADDRESS | UNCHANGED_REFCOUNT */, (const void *)a, &h) || !h) return 0;
    u32 k = GetModuleFileNameA(h, name, n); if (k >= n) k = n - 1; name[k] = 0;
    return (u64)h;
}


/* ---- threads & sync (Windows) ---- */
__declspec(dllimport) void WINAPI InitializeCriticalSection(void *);
__declspec(dllimport) void WINAPI EnterCriticalSection(void *);
__declspec(dllimport) int WINAPI TryEnterCriticalSection(void *);
__declspec(dllimport) void WINAPI LeaveCriticalSection(void *);
__declspec(dllimport) void WINAPI InitializeConditionVariable(void *);
__declspec(dllimport) int WINAPI SleepConditionVariableCS(void *, void *, u32);
__declspec(dllimport) void WINAPI WakeConditionVariable(void *);
__declspec(dllimport) void WINAPI WakeAllConditionVariable(void *);
__declspec(dllimport) int WINAPI SwitchToThread(void);
__declspec(dllimport) void WINAPI ExitThread(u32);
__declspec(dllimport) void *WINAPI TlsGetValue(u32);
typedef struct { __attribute__((aligned(16))) u8 o[64]; } PMutex;   /* CRITICAL_SECTION (40 bytes), recursive */
typedef struct { __attribute__((aligned(16))) u8 o[16]; } PCond;    /* CONDITION_VARIABLE */
static void pm_init(PMutex *m) { InitializeCriticalSection(m->o); }
static void pm_lock(PMutex *m) { EnterCriticalSection(m->o); }
static int pm_trylock(PMutex *m) { return TryEnterCriticalSection(m->o) ? 0 : 1; }
static void pm_unlock(PMutex *m) { LeaveCriticalSection(m->o); }
static void pc_init(PCond *c) { InitializeConditionVariable(c->o); }
static int pc_wait(PCond *c, PMutex *m, i64 us) {     /* 0 = signalled, 1 = timeout */
    u32 ms = us < 0 ? 0xFFFFFFFFu : (u32)((us + 999) / 1000);
    return SleepConditionVariableCS(c->o, m->o, ms) ? 0 : 1;
}
static void pc_signal(PCond *c) { WakeConditionVariable(c->o); }
static void pc_broadcast(PCond *c) { WakeAllConditionVariable(c->o); }
static void pt_yield(void) { SwitchToThread(); }
static int pt_yield2(void) { return SwitchToThread() != 0; }   /* 1: another thread ran */
static void pt_exit(void) { ExitThread(0); }
static u32 g_cur_slot = 0xFFFFFFFFu;
static void pt_set_current(void *t) { if (g_cur_slot == 0xFFFFFFFFu) g_cur_slot = TlsAlloc(); TlsSetValue(g_cur_slot, t); }
static void *pt_get_current(void) { return g_cur_slot == 0xFFFFFFFFu ? 0 : TlsGetValue(g_cur_slot); }
typedef void (*pt_fn)(void *);
typedef struct { pt_fn fn; void *arg; } PtStart;
static WINAPI u32 pt_tramp(void *p) { PtStart s = *(PtStart *)p; free(p); s.fn(s.arg); return 0; }
static void *pt_create(pt_fn fn, void *arg, u64 stack) {
    PtStart *s = (PtStart *)malloc(sizeof *s); s->fn = fn; s->arg = arg;
    return CreateThread(0, stack, (void *)pt_tramp, s, 0 /* fully committed stack */, 0);
}
static void pt_set_priority_high(void *h) { if (h) SetThreadPriority(h, 2 /* THREAD_PRIORITY_HIGHEST */); }   /* t107h: the renderer thread */
__declspec(dllimport) void *WINAPI OpenThread(u32, int, u32);
__declspec(dllimport) u32 WINAPI GetCurrentThreadId(void);
static void *pt_self_handle(void) { return OpenThread(0x001F03FFu, 0, GetCurrentThreadId()); }
static void plat_suspend_thread(void *h) { SuspendThread(h); }
static void plat_stop_lock(void); static void plat_stop_unlock(void);
/* sample a thread: rip/rbp/rsp (t165w: under the thread-stop lock - two suspenders could each stop the other) */
static int pt_sample(void *h, u64 *rip, u64 *rbp, u64 *rsp) {
    static __attribute__((aligned(16))) u8 ctx[1232];
    plat_stop_lock();
    if (SuspendThread(h) == 0xFFFFFFFFu) { plat_stop_unlock(); return 0; }
    for (u64 z = 0; z < sizeof ctx; z++) ctx[z] = 0;
    *(u32 *)(ctx + 0x30) = 0x100003;
    int ok = GetThreadContext(h, ctx);
    if (ok) { *rip = *(u64 *)(ctx + 0xF8); *rbp = *(u64 *)(ctx + 0xA0); *rsp = *(u64 *)(ctx + 0x98); }
    ResumeThread(h);
    plat_stop_unlock();
    return ok;
}

/* (v0.6.0 P5, audit X5: the hardware write-watchpoint code (debug registers) is removed; these thread APIs are used below and by ngf.c / e5_gpu.c) */
__declspec(dllimport) int WINAPI SetThreadContext(void *, const void *);
__declspec(dllimport) void *WINAPI CreateToolhelp32Snapshot(u32, u32);
__declspec(dllimport) int WINAPI Thread32First(void *, void *);
__declspec(dllimport) int WINAPI Thread32Next(void *, void *);
__declspec(dllimport) u32 WINAPI GetCurrentProcessId(void);
/* t165: every other thread of the process stopped (and known to be stopped: GetThreadContext waits for that) / resumed.
   Used by the GPU-coherence handler while it rewrites pages no other thread may touch in between. While threads are
   stopped nothing here may take a lock another thread could hold (the process heap, the log): the threads come from
   NtGetNextThread (this process only, no allocation; t165j - t165i read the whole system's thread list twice, ~7 ms),
   and the list is walked again after stopping until it names no thread that started meanwhile. -1: could not be done
   (nothing stopped). */
__declspec(dllimport) u32 WINAPI GetThreadId(void *); __declspec(dllimport) int WINAPI GetExitCodeThread(void *, u32 *);
static PMutex g_stop_m; static volatile int g_stop_m_init;
static i32 (WINAPI *g_stop_gnt)(void *, void *, u32, u32, u32, void **);
static int stop_scan(u32 me, u32 *tids, void **hs, int *n, int max) {   /* stops the threads not yet in tids; returns how many were new, -1 on failure */
    void *h = 0; int added = 0;
    for (;;) {
        void *nh = 0;
        i32 st = g_stop_gnt((void *)-1, h, 0x2 | 0x8 | 0x800 | 0x100000 /* SUSPEND_RESUME, GET_CONTEXT, QUERY_LIMITED_INFORMATION, SYNCHRONIZE */, 0, 0, &nh);
        int keep_prev = 0;
        if (h) { for (int k = 0; k < *n; k++) if (hs[k] == h) { keep_prev = 1; break; } if (!keep_prev) CloseHandle(h); }
        if (st < 0) return st == (i32)0x8000001A /* STATUS_NO_MORE_ENTRIES */ ? added : -1;   /* (t165x, review 5 R5-5: any other error is a failure, not the end of the list - threads after it kept running) */
        if (!nh) return added;
        h = nh;
        u32 tid = GetThreadId(nh);
        if (tid == me) continue;
        int k = 0; while (k < *n && tids[k] != tid) k++;
        if (k < *n) continue;
        if (*n >= max) { CloseHandle(nh); return -1; }
        if (SuspendThread(nh) == 0xFFFFFFFFu) {   /* (t165x, R5-5: skipped only when it has really ended; review 6 X2-4: signalled = ended, handle closed on failure) */
            u32 xc = 259; if (WaitForSingleObject(nh, 0) == 0 || (GetExitCodeThread(nh, &xc) && xc != 259 /* STILL_ACTIVE */)) continue;   /* (review 7 N2: ending - its exit code is set before it is signalled) */
            CloseHandle(nh); return -1; }
        static __attribute__((aligned(16))) u8 ctx[1232];
        for (u64 z = 0; z < 0x34; z++) ctx[z] = 0;
        *(u32 *)(ctx + 0x30) = 0x100001;   /* CONTEXT_CONTROL: returns once the thread is really stopped */
        GetThreadContext(nh, ctx);
        tids[*n] = tid; hs[*n] = nh; (*n)++; added++;
    }
}
static void plat_resume_others(void **hs, int n) { for (int i = 0; i < n; i++) if (hs[i]) { ResumeThread(hs[i]); CloseHandle(hs[i]); }
    if (n >= 0) { if (g_wts_stop_held) { g_wts_stop_held = 0; wts_unlock(); } pm_unlock(&g_stop_m); } }   /* w60_232 */
static void plat_stop_ready(void) {
    if (!__atomic_load_n(&g_stop_m_init, __ATOMIC_ACQUIRE)) { static volatile int once; if (!__atomic_exchange_n(&once, 1, __ATOMIC_ACQ_REL)) {
            pm_init(&g_stop_m);
            void *nt = GetModuleHandleA("ntdll.dll"); if (nt) g_stop_gnt = (i32 (WINAPI *)(void *, void *, u32, u32, u32, void **))GetProcAddress(nt, "NtGetNextThread");
            __atomic_store_n(&g_stop_m_init, 1, __ATOMIC_RELEASE); } else while (!__atomic_load_n(&g_stop_m_init, __ATOMIC_ACQUIRE)) {} }
}
/* t165w: every piece of code that suspends threads holds this lock meanwhile (two at once could each suspend the other) */
static void plat_stop_lock(void) { plat_stop_ready(); pm_lock(&g_stop_m); }
static void plat_stop_unlock(void) { pm_unlock(&g_stop_m); }
static int plat_stop_others(void **hs, int max) {
    plat_stop_ready();
    if (!g_stop_gnt) return -1;
    pm_lock(&g_stop_m);
    /* w60_232 (P1e fix, N408b / N411a Chapter 1 freeze): the GPU-coherence handler queries the write-tracking service while every
       other thread is stopped (e6_vk.c plat_dirty_pages in the stopped region). A thread stopped while it held the service lock
       (ngf_mem's wts_dirty) left the handler spinning forever with the whole program stopped. The lock is now taken BEFORE any
       thread is stopped (order: g_stop_m, then the service lock; no service-lock holder takes g_stop_m) and released after
       they resume. Only with --ngf-wts; off: unchanged. */
    if (g_wts_on) { u64 t = plat_ticks(); wts_lock(); t = plat_ticks() - t; g_wts_t_stopwait += t; if (t > g_wts_t_stopwait_max) g_wts_t_stopwait_max = t; g_wts_n_stop++; g_wts_stop_held = 1; }
    static u32 tids[1024]; int n = 0; u32 me = GetCurrentThreadId();
    if (max > 1024) max = 1024;
    for (int pass = 0; pass < 16; pass++) {
        int r = stop_scan(me, tids, hs, &n, max);
        if (r < 0) { plat_resume_others(hs, n); return -1; }   /* (resumes and unlocks) */
        if (pass && r == 0) return n;   /* g_stop_m stays held until plat_resume_others */
    }
    plat_resume_others(hs, n); return -1;   /* threads kept starting */
}

/* ---- E5: binary output, folders, a presentation window (user32/gdi32 declared by hand) ---- */
__declspec(dllimport) int WINAPI CreateDirectoryA(const char *, void *);
__declspec(dllimport) void *WINAPI GetModuleHandleA(const char *);
__declspec(dllimport) u16 WINAPI RegisterClassExA(const void *);
__declspec(dllimport) void *WINAPI CreateWindowExA(u32, const char *, const char *, u32, int, int, int, int, void *, void *, void *, void *);
__declspec(dllimport) i64 WINAPI DefWindowProcA(void *, u32, u64, i64);
__declspec(dllimport) int WINAPI PeekMessageA(void *, void *, u32, u32, u32);
__declspec(dllimport) int WINAPI TranslateMessage(const void *);
__declspec(dllimport) i64 WINAPI DispatchMessageA(const void *);
__declspec(dllimport) void *WINAPI GetDC(void *);
__declspec(dllimport) int WINAPI ReleaseDC(void *, void *);
__declspec(dllimport) int WINAPI GetClientRect(void *, i32 *);
__declspec(dllimport) int WINAPI SetWindowTextA(void *, const char *);
__declspec(dllimport) void *WINAPI LoadCursorA(void *, const char *);
__declspec(dllimport) int WINAPI StretchDIBits(void *, int, int, int, int, int, int, int, int, const void *, const void *, u32, u32);
__declspec(dllimport) int WINAPI TextOutA(void *, int, int, const char *, int);
__declspec(dllimport) u32 WINAPI SetTextColor(void *, u32);
__declspec(dllimport) int WINAPI SetBkMode(void *, int);
__declspec(dllimport) u32 WINAPI SetBkColor(void *, u32);
__declspec(dllimport) int WINAPI PatBlt(void *, int, int, int, int, u32);
static void plat_write_bin(void *h, const void *p, u64 n) { u32 w; if (lw_pending(h)) plat_log_flush(h, 5000, 0); while (n) { u32 c = (u32)(n > 0x40000000 ? 0x40000000 : n); if (!WriteFile(h, p, c, &w, 0) || !w) break; p = (const u8 *)p + w; n -= w; } }
__declspec(dllimport) int WINAPI CreateDirectoryW(const u16 *, void *);
static void plat_mkdir(const char *p) { if (!lp_long(p)) { CreateDirectoryA(p, 0); return; } u16 *w = lp_wide(p); if (w) CreateDirectoryW(w, 0); lp_free(w); }
/* window state shared with the presenter */
typedef struct { volatile const u8 *pixels; volatile u32 w, h, pitch, linear; char lines[8][128]; volatile int nlines; volatile int open; volatile int focused; void *volatile hwnd, *volatile hinst; volatile int gdi_off; } PlatWin;
static PlatWin g_win;
static void (*g_on_window_close)(void);
static volatile int g_mcap_hide;   /* mouse aiming (e5_input_win.h): no pointer over the window */
__declspec(dllimport) void *WINAPI SetCursor(void *);
static int *g_disp_on_p; static volatile int *g_disp_toggle_p, *g_disp_refit_p;   /* w6_disp (g_disp is defined below) */
static WINAPI i64 plat_wndproc(void *hw, u32 msg, u64 wp, i64 lp) {
    if (msg == 0x0010 /*WM_CLOSE*/) { if (g_on_window_close) g_on_window_close(); return 0; }
    if (msg == 0x0020 /*WM_SETCURSOR*/ && g_mcap_hide && (lp & 0xFFFF) == 1 /*HTCLIENT*/) { SetCursor(0); return 1; }
    if (msg == 0x0014 /*WM_ERASEBKGND*/) return 1;
    if (msg == 0x0007 /*WM_SETFOCUS*/) g_win.focused = 1;
    if (msg == 0x0008 /*WM_KILLFOCUS*/) g_win.focused = 0;
    if (g_disp_on_p && *g_disp_on_p) {   /* w6_disp */
        if (msg == 0x0104 /*WM_SYSKEYDOWN*/ && wp == 0x0D && (lp & (1ll << 29)) && !(lp & (1ll << 30))) { *g_disp_toggle_p = 1; return 0; }   /* Alt+Enter (not its auto-repeat) */
        if (msg == 0x0106 /*WM_SYSCHAR*/ && wp == 0x0D) return 0;   /* (no beep) */
        if (msg == 0x0047 /*WM_WINDOWPOSCHANGED*/ || msg == 0x007E /*WM_DISPLAYCHANGE*/) *g_disp_refit_p |= 1;
        if (msg == 0x0232 /*WM_EXITSIZEMOVE*/) *g_disp_refit_p |= 2;
        if (msg == 0x02E0 /*WM_DPICHANGED*/) return 0;   /* the window keeps its size in pixels on a monitor with another scaling */
    }
    return DefWindowProcA(hw, msg, wp, lp);
}
static const char *g_win_title = "Until Dawn - E6 renderer (test build)";
static int g_win_borderless, g_win_cw = 1280, g_win_ch = 720;
__declspec(dllimport) int WINAPI GetSystemMetrics(int);
__declspec(dllimport) int WINAPI SetProcessDPIAware(void);
static int g_win_rs_w, g_win_rs_h, g_win_rs_mon_w, g_win_rs_mon_h;   /* w2: the scaled picture's size (--render-scale; 0 = the settings' window as it is); the monitor found */
__declspec(dllimport) void *WINAPI LoadIconA(void *, const char *);
__declspec(dllimport) int WINAPI AdjustWindowRect(i32 *, u32, int);
/* t105: the window title can be changed from any thread (the window thread applies it; no cross-thread SendMessage) */
static char g_win_title_buf[256]; static volatile int g_win_title_new;
static void plat_set_title(const char *t) { u32 i = 0; while (t[i] && i < sizeof g_win_title_buf - 1) { g_win_title_buf[i] = t[i]; i++; } g_win_title_buf[i] = 0; __atomic_store_n(&g_win_title_new, 1, __ATOMIC_RELEASE); }
static int plat_win_focused(void) { return g_win.focused; }
/* w3: the window as Windows has it (for the present check): client rectangle, window rectangle, monitor, DPI */
__declspec(dllimport) int WINAPI GetWindowRect(void *, i32 *);
static int g_win_dpi_called, g_win_dpi_before_window;
static void say(const char *s); static void say_dec(i64 v);
static void plat_win_report(void) {
    void *u = GetModuleHandleA("user32.dll"); i32 rc[4] = {0, 0, 0, 0}, wr[4] = {0, 0, 0, 0};
    if (!g_win.hwnd) { say("no window"); return; }
    GetClientRect(g_win.hwnd, rc); GetWindowRect(g_win.hwnd, wr);
    say("window client "); say_dec(rc[2]); say("x"); say_dec(rc[3]); say(", window rect "); say_dec(wr[0]); say(","); say_dec(wr[1]); say(" - "); say_dec(wr[2]); say(","); say_dec(wr[3]);
    say(g_win_borderless ? " (borderless)" : " (with a frame)");
    say(", primary monitor "); say_dec(GetSystemMetrics(0)); say("x"); say_dec(GetSystemMetrics(1));
    if (u) {
        void *(WINAPI *mfw)(void *, u32) = (void *(WINAPI *)(void *, u32))GetProcAddress(u, "MonitorFromWindow");
        int (WINAPI *gmi)(void *, void *) = (int (WINAPI *)(void *, void *))GetProcAddress(u, "GetMonitorInfoA");
        u32 (WINAPI *gdw)(void *) = (u32 (WINAPI *)(void *))GetProcAddress(u, "GetDpiForWindow");
        u32 (WINAPI *gds)(void) = (u32 (WINAPI *)(void))GetProcAddress(u, "GetDpiForSystem");
        int (WINAPI *ipa)(void) = (int (WINAPI *)(void))GetProcAddress(u, "IsProcessDPIAware");
        void *(WINAPI *gwc)(void *) = (void *(WINAPI *)(void *))GetProcAddress(u, "GetWindowDpiAwarenessContext");
        int (WINAPI *gac)(void *) = (int (WINAPI *)(void *))GetProcAddress(u, "GetAwarenessFromDpiAwarenessContext");
        if (mfw && gmi) { struct { u32 cb; i32 mon[4], work[4]; u32 fl; } mi; mi.cb = sizeof mi; void *hm = mfw(g_win.hwnd, 2);
            if (hm && gmi(hm, &mi)) { say(", the window's monitor "); say_dec(mi.mon[0]); say(","); say_dec(mi.mon[1]); say(" - "); say_dec(mi.mon[2]); say(","); say_dec(mi.mon[3]); } }
        if (gdw) { say(", window DPI "); say_dec(gdw(g_win.hwnd)); }
        if (gds) { say(", system DPI "); say_dec(gds()); }
        if (ipa) say(ipa() ? ", process DPI-aware" : ", process NOT DPI-aware");
        if (gwc && gac) { say(", window awareness "); say_dec(gac(gwc(g_win.hwnd))); say(" (0 unaware, 1 system, 2 per monitor)"); }
    }
    say(g_win_dpi_called ? (g_win_dpi_before_window ? ", SetProcessDPIAware called before the window was made" : ", SetProcessDPIAware called AFTER the window") : ", SetProcessDPIAware not called");
}
/* ------------------------------------------------------------------ w6_disp: the display system
   Display mode (borderless window covering one monitor | window), the monitor, the window's size and place. The process is
   DPI-aware per monitor (one window pixel = one monitor pixel at any Windows scaling), monitors are numbered primary
   first, then left to right / top to bottom. plat_disp_resolve() (main thread, before the window exists) turns the
   request in g_disp into the window's rectangle; the window thread makes the window from it, switches the mode on
   Alt+Enter, keeps a borderless window on the whole of the monitor it is on (moved with Win+Shift+arrow, resolution
   changed) and tells g_disp_changed_cb when something worth saving changed. Off (g_disp.on 0): the window as before. */
__declspec(dllimport) int WINAPI EnumDisplayMonitors(void *, const i32 *, void *, i64);
__declspec(dllimport) int WINAPI GetMonitorInfoA(void *, void *);
__declspec(dllimport) void *WINAPI MonitorFromWindow(void *, u32);
__declspec(dllimport) int WINAPI SetWindowPos(void *, void *, int, int, int, int, u32);
__declspec(dllimport) i64 WINAPI SetWindowLongPtrA(void *, int, i64);
typedef struct { void *h; i32 x, y, w, ht, wx, wy, ww, wh; int primary; char name[32]; } PlatMon;
static PlatMon g_mon[8]; static int g_nmon;
static struct {
    int on;                    /* the display system is in charge of the window */
    int borderless;            /* request, then the current mode */
    int mon_req;               /* 0 = auto (primary), else 1-based number */
    int cw_req, ch_req;        /* windowed: client size wanted */
    int have_pos; i32 px, py;  /* windowed: saved place of the window (outer top-left) */
    int sim_w, sim_h;          /* tests: as if the monitor had this size (borderless window of this size at the monitor's origin) */
    int mon;                   /* resolved: index into g_mon */
    i32 x, y; int w, h;        /* resolved: borderless: the window; windowed: place and CLIENT size */
    int out_w, out_h;          /* the client area's size at start (what the picture is fitted into) */
    int dpi_mode;              /* 2 per monitor v2, 1 system, 0 none */
    volatile int toggle_req, refit, changed;
    i32 rest[4]; int have_rest;   /* the window's rectangle before it went borderless */
} g_disp;
static void (*g_disp_changed_cb)(void);
static void plat_dpi_init(void) {
    static int done; if (done) return; done = 1;
    void *u = GetModuleHandleA("user32.dll");
    int (WINAPI *ctx)(i64) = u ? (int (WINAPI *)(i64))GetProcAddress(u, "SetProcessDpiAwarenessContext") : 0;
    if (ctx && ctx(-4)) g_disp.dpi_mode = 2;   /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 (Windows 10 1703) */
    else if (SetProcessDPIAware()) g_disp.dpi_mode = 1;
    g_win_dpi_called = 1; g_win_dpi_before_window = !g_win.hwnd;
}
static WINAPI int plat_mon_cb(void *hm, void *dc, i32 *rc, i64 lp) {
    (void)dc; (void)rc; (void)lp;
    struct { u32 cb; i32 mon[4], work[4]; u32 fl; char dev[32]; } mi; mi.cb = sizeof mi;
    if (g_nmon >= 8 || !GetMonitorInfoA(hm, &mi)) return 1;
    PlatMon *m = &g_mon[g_nmon++]; m->h = hm; m->x = mi.mon[0]; m->y = mi.mon[1]; m->w = mi.mon[2] - mi.mon[0]; m->ht = mi.mon[3] - mi.mon[1];
    m->wx = mi.work[0]; m->wy = mi.work[1]; m->ww = mi.work[2] - mi.work[0]; m->wh = mi.work[3] - mi.work[1]; m->primary = (int)(mi.fl & 1);
    for (int i = 0; i < 31; i++) { m->name[i] = mi.dev[i]; if (!mi.dev[i]) break; } m->name[31] = 0;
    return 1;
}
static void plat_mon_enum(void) {
    g_nmon = 0; EnumDisplayMonitors(0, 0, (void *)plat_mon_cb, 0);
    for (int i = 1; i < g_nmon; i++) for (int j = i; j > 0; j--) {   /* primary first, then by place */
        PlatMon *a = &g_mon[j - 1], *b = &g_mon[j];
        int lt = b->primary != a->primary ? b->primary : b->x != a->x ? b->x < a->x : b->y < a->y;
        if (!lt) break;
        PlatMon t = *a; *a = *b; *b = t; }
}
static int plat_mon_of_window(void *hw) { void *hm = MonitorFromWindow(hw, 2); for (int i = 0; i < g_nmon; i++) if (g_mon[i].h == hm) return i; return -1; }
/* 0: no monitor found (the caller keeps the old window code) */
static int plat_disp_resolve(void) {
    plat_dpi_init(); plat_mon_enum();
    if (!g_nmon) return 0;
    int mi = 0; if (g_disp.mon_req >= 1 && g_disp.mon_req <= g_nmon) mi = g_disp.mon_req - 1;
    g_disp.mon = mi; PlatMon *m = &g_mon[mi];
    int mw = g_disp.sim_w ? g_disp.sim_w : m->w, mh = g_disp.sim_h ? g_disp.sim_h : m->ht;
    if (g_disp.borderless) { g_disp.x = m->x; g_disp.y = m->y; g_disp.w = mw; g_disp.h = mh; g_disp.out_w = mw; g_disp.out_h = mh; return 1; }
    int cw = g_disp.cw_req > 0 ? g_disp.cw_req : 1280, ch = g_disp.ch_req > 0 ? g_disp.ch_req : 720;
    i32 r[4] = {0, 0, cw, ch}; AdjustWindowRect(r, 0x00CF0000u, 0);
    int fw = (r[2] - r[0]) - cw, fh = (r[3] - r[1]) - ch, aw = (g_disp.sim_w ? mw : m->ww) - fw, ah = (g_disp.sim_h ? mh : m->wh) - fh;
    if (aw > 160 && ah > 90 && (cw > aw || ch > ah)) {   /* larger than the monitor's work area: the largest window of the same shape that fits */
        if ((i64)aw * ch <= (i64)ah * cw) { ch = (int)((i64)ch * aw / cw); cw = aw; } else { cw = (int)((i64)cw * ah / ch); ch = ah; } }
    g_disp.w = cw; g_disp.h = ch; g_disp.out_w = cw; g_disp.out_h = ch;
    g_disp.x = m->wx + (m->ww - (cw + fw)) / 2; g_disp.y = m->wy + (m->wh - (ch + fh)) / 2;
    if (g_disp.have_pos && !g_disp.mon_req) {   /* the saved place, if its title bar is still on a monitor */
        for (int i = 0; i < g_nmon; i++) { PlatMon *q = &g_mon[i];
            if (g_disp.px + 120 > q->wx && g_disp.px + 120 < q->wx + q->ww && g_disp.py >= q->wy - 8 && g_disp.py + 40 < q->wy + q->wh) { g_disp.x = g_disp.px; g_disp.y = g_disp.py; g_disp.mon = i; break; } } }
    return 1;
}
static void plat_disp_window_rect(i32 *o) {   /* outer rectangle (x, y, w, h) for the resolved state */
    if (g_disp.borderless) { o[0] = g_disp.x; o[1] = g_disp.y; o[2] = g_disp.w; o[3] = g_disp.h; return; }
    i32 r[4] = {0, 0, g_disp.w, g_disp.h}; AdjustWindowRect(r, 0x00CF0000u, 0);
    o[0] = g_disp.x; o[1] = g_disp.y; o[2] = r[2] - r[0]; o[3] = r[3] - r[1];
}
/* window thread: the client area exactly w x h (the frame's size depends on the monitor's DPI, which AdjustWindowRect does not know) */
static void plat_disp_fix_client(void *hw, int w, int h) {
    i32 rc[4], wr[4]; if (!GetClientRect(hw, rc) || !GetWindowRect(hw, wr)) return;
    if (rc[2] == w && rc[3] == h) return;
    SetWindowPos(hw, 0, 0, 0, (wr[2] - wr[0]) + (w - rc[2]), (wr[3] - wr[1]) + (h - rc[3]), 0x0002 | 0x0004 | 0x0010 /* NOMOVE | NOZORDER | NOACTIVATE */);
}
/* window thread: Alt+Enter */
static void plat_disp_toggle(void *hw) {
    plat_mon_enum(); int mi = plat_mon_of_window(hw); if (mi < 0) mi = 0; if (!g_nmon) return;
    PlatMon *m = &g_mon[mi];
    if (!g_disp.borderless) {
        g_disp.have_rest = GetWindowRect(hw, g_disp.rest) != 0;
        g_disp.borderless = 1; g_disp.mon = mi;
        SetWindowLongPtrA(hw, -16, (i64)0x900A0000u);
        SetWindowPos(hw, 0, m->x, m->y, g_disp.sim_w ? g_disp.sim_w : m->w, g_disp.sim_h ? g_disp.sim_h : m->ht, 0x0004 | 0x0020 | 0x0040 /* NOZORDER | FRAMECHANGED | SHOWWINDOW */);
    } else {
        g_disp.borderless = 0; g_disp.mon = mi;
        SetWindowLongPtrA(hw, -16, (i64)0x10CF0000u);
        if (g_disp.have_rest) SetWindowPos(hw, 0, g_disp.rest[0], g_disp.rest[1], g_disp.rest[2] - g_disp.rest[0], g_disp.rest[3] - g_disp.rest[1], 0x0004 | 0x0020 | 0x0040);
        else {
            int cw = g_disp.cw_req > 0 ? g_disp.cw_req : 1280, ch = g_disp.ch_req > 0 ? g_disp.ch_req : 720;
            i32 r[4] = {0, 0, cw, ch}; AdjustWindowRect(r, 0x00CF0000u, 0);
            int ow = r[2] - r[0], oh = r[3] - r[1];
            if (ow > m->ww || oh > m->wh) { int fw = ow - cw, fh = oh - ch, aw = m->ww - fw, ah = m->wh - fh;
                if ((i64)aw * ch <= (i64)ah * cw) { ch = (int)((i64)ch * aw / cw); cw = aw; } else { cw = (int)((i64)cw * ah / ch); ch = ah; }
                ow = cw + fw; oh = ch + fh; }
            SetWindowPos(hw, 0, m->wx + (m->ww - ow) / 2, m->wy + (m->wh - oh) / 2, ow, oh, 0x0004 | 0x0020 | 0x0040);
            plat_disp_fix_client(hw, cw, ch); }
    }
    g_disp.changed = 1;
}
/* window thread: a borderless window covers the monitor it is on (after Win+Shift+arrow, a resolution change, a monitor unplugged) */
static void plat_disp_refit(void *hw) {
    { __declspec(dllimport) int WINAPI IsIconic(void *); if (IsIconic(hw)) return; }   /* PERF-PREPWIN: a minimised window is not moved back over the monitor */
    if (!g_disp.borderless || g_disp.sim_w) return;
    plat_mon_enum(); int mi = plat_mon_of_window(hw); if (mi < 0) return;
    PlatMon *m = &g_mon[mi]; i32 wr[4]; if (!GetWindowRect(hw, wr)) return;
    if (mi != g_disp.mon) { g_disp.mon = mi; g_disp.changed = 1; }
    if (wr[0] != m->x || wr[1] != m->y || wr[2] - wr[0] != m->w || wr[3] - wr[1] != m->ht) SetWindowPos(hw, 0, m->x, m->y, m->w, m->ht, 0x0004 | 0x0010);
}
/* window thread: the window (not borderless) was moved or resized by the user */
static void plat_disp_moved(void *hw) {
    if (g_disp.borderless) return;
    i32 rc[4], wr[4]; if (!GetClientRect(hw, rc) || !GetWindowRect(hw, wr) || rc[2] < 160 || rc[3] < 90) return;
    plat_mon_enum(); int mi = plat_mon_of_window(hw);
    if (rc[2] != g_disp.w || rc[3] != g_disp.h || wr[0] != g_disp.x || wr[1] != g_disp.y) { g_disp.w = rc[2]; g_disp.h = rc[3]; g_disp.cw_req = rc[2]; g_disp.ch_req = rc[3]; g_disp.x = wr[0]; g_disp.y = wr[1]; if (mi >= 0) g_disp.mon = mi; g_disp.changed = 1; }
}
__declspec(dllimport) void *WINAPI CreateIconFromResourceEx(const u8 *, u32, int, u32, int, int, u32);
static void *g_win_icon_big, *g_win_icon_small;   /* w38_rel: set before the window exists (e3_icon.c) */
static WINAPI u32 plat_window_thread(void *arg) {
    (void)arg;
    void *inst = GetModuleHandleA(0);
    struct { u32 cb, style; void *proc; int ce, we; void *inst, *icon, *cursor, *brush; const char *menu, *cls; void *sm; } wc;
    { u8 *z = (u8 *)&wc; for (u64 i = 0; i < sizeof wc; i++) z[i] = 0; }
    wc.cb = sizeof wc; wc.style = 3; wc.proc = (void *)plat_wndproc; wc.inst = inst; wc.cursor = LoadCursorA(0, (const char *)32512); wc.cls = "UD_E5";
    wc.icon = LoadIconA(inst, (const char *)1); wc.sm = wc.icon;   /* the game icon embedded in the exe (resource 1), if present */
    if (!wc.icon && g_win_icon_big) { wc.icon = g_win_icon_big; wc.sm = g_win_icon_small ? g_win_icon_small : g_win_icon_big; }   /* w38_rel: made from the player's own icon0.png (e3_icon.c) */
    RegisterClassExA(&wc);
    void *hw;
    if (g_win_rs_w) {   /* w2 (--render-scale): one window pixel = one monitor pixel (no DPI stretching by Windows), and a window as large as the
                           scaled picture when the monitor has room for it, else one covering the monitor (the picture is then filtered down) */
        SetProcessDPIAware(); g_win_dpi_called = 1; g_win_dpi_before_window = 1;
        i32 r[4] = {0, 0, g_win_rs_w, g_win_rs_h}; AdjustWindowRect(r, 0x00CF0000u, 0);
        if (g_win_rs_w == GetSystemMetrics(0) && g_win_rs_h == GetSystemMetrics(1)) g_win_borderless = 1;   /* exactly the monitor: borderless, pixel for pixel */
        else if (r[2] - r[0] <= GetSystemMetrics(0) && r[3] - r[1] <= GetSystemMetrics(1)) { if (!g_win_borderless) { g_win_cw = g_win_rs_w; g_win_ch = g_win_rs_h; } }
        else g_win_borderless = 1;
        g_win_rs_mon_w = GetSystemMetrics(0); g_win_rs_mon_h = GetSystemMetrics(1);
    }
    g_disp_on_p = &g_disp.on; g_disp_toggle_p = &g_disp.toggle_req; g_disp_refit_p = &g_disp.refit;
    if (g_disp.on) {   /* w6_disp: the rectangle plat_disp_resolve() chose */
        i32 o[4]; plat_disp_window_rect(o); g_win_borderless = g_disp.borderless;
        hw = CreateWindowExA(0, "UD_E5", g_win_title, g_disp.borderless ? 0x900A0000u /* popup, visible, sysmenu + minimise box (taskbar) */ : 0x10CF0000u, o[0], o[1], o[2], o[3], 0, 0, inst, 0);
        if (hw && !g_disp.borderless) plat_disp_fix_client(hw, g_disp.w, g_disp.h);
        g_disp.refit = 0;
    } else
    if (g_win_borderless) hw = CreateWindowExA(0, "UD_E5", g_win_title, 0x90000000u /* WS_POPUP | WS_VISIBLE */, 0, 0, GetSystemMetrics(0), GetSystemMetrics(1), 0, 0, inst, 0);
    else {   /* outer size for the requested client size */
        i32 r[4] = {0, 0, g_win_cw, g_win_ch}; AdjustWindowRect(r, 0x00CF0000u, 0);
        hw = CreateWindowExA(0, "UD_E5", g_win_title, 0x10CF0000u, (int)0x80000000, (int)0x80000000, r[2] - r[0], r[3] - r[1], 0, 0, inst, 0);
    }
    if (!hw) return 0;
    g_win.hwnd = hw; g_win.hinst = inst;
    g_win.open = 1;
    __attribute__((aligned(16))) u8 msg[64];
    struct { u32 size; i32 w, h; u16 planes, bpp; u32 comp, img; i32 xp, yp; u32 used, imp; } bi;
    for (;;) {
        while (PeekMessageA(msg, 0, 0, 0, 1)) { TranslateMessage(msg); DispatchMessageA(msg); }
        if (g_win_title_new) { g_win_title_new = 0; SetWindowTextA(hw, g_win_title_buf); }   /* t105: title set by another thread */
        if (g_disp.on) {   /* w6_disp */
            if (g_disp.toggle_req) { g_disp.toggle_req = 0; plat_disp_toggle(hw); g_win_borderless = g_disp.borderless; g_disp.refit = 0; }
            if (g_disp.refit) { int k_ = g_disp.refit; g_disp.refit = 0; if (g_disp.borderless) plat_disp_refit(hw); else if (k_ & 2) plat_disp_moved(hw); }
            if (g_disp.changed) { g_disp.changed = 0; if (g_disp_changed_cb) g_disp_changed_cb(); }
        }
        if (g_win.gdi_off) { Sleep(5); continue; }   /* Vulkan presents now */
        i32 rc[4]; GetClientRect(hw, rc);
        void *dc = GetDC(hw);
        if (g_win.pixels && g_win.w) {
            bi.size = 40; bi.w = (i32)g_win.pitch; bi.h = -(i32)g_win.h; bi.planes = 1; bi.bpp = 32; bi.comp = 0; bi.img = 0; bi.xp = bi.yp = 0; bi.used = bi.imp = 0;
            StretchDIBits(dc, 0, 0, rc[2], rc[3], 0, 0, (int)g_win.w, (int)g_win.h, (const void *)g_win.pixels, &bi, 0, 0x00CC0020);
        } else PatBlt(dc, 0, 0, rc[2], rc[3], 0x00000042 /*BLACKNESS*/);
        SetBkMode(dc, 2 /*OPAQUE*/); SetTextColor(dc, 0x00FFFFFF);
        SetBkColor(dc, 0x00000000);
        for (int i = 0; i < g_win.nlines; i++) TextOutA(dc, 12, 12 + 18 * i, g_win.lines[i], str_len(g_win.lines[i]));
        ReleaseDC(hw, dc);
        Sleep(16);
    }
}
__declspec(dllimport) u32 WINAPI timeBeginPeriod(u32);
__declspec(dllimport) short WINAPI GetAsyncKeyState(int);
static int plat_key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
__declspec(dllimport) int WINAPI GetCursorPos(i32 *);
__declspec(dllimport) int WINAPI ScreenToClient(void *, i32 *);
/* mouse position inside the game window, scaled to 0..65535 on each axis; 0 when the pointer is outside */

/* ---- sound: one waveOut stream per game audio port (16-bit stereo; Windows mixes the streams) ----
   plat_audio_write blocks until one of the queued buffers has finished playing, so the sound card's own clock
   paces the game's audio thread, as the PS4's audio hardware does. */
__declspec(dllimport) u32 WINAPI waveOutOpen(void **, u32, const void *, u64, u64, u32);
__declspec(dllimport) u32 WINAPI waveOutPrepareHeader(void *, void *, u32);
__declspec(dllimport) u32 WINAPI waveOutUnprepareHeader(void *, void *, u32);
__declspec(dllimport) u32 WINAPI waveOutWrite(void *, void *, u32);
__declspec(dllimport) u32 WINAPI waveOutReset(void *);
__declspec(dllimport) u32 WINAPI waveOutClose(void *);
__declspec(dllimport) u32 WINAPI waveOutGetPosition(void *, void *, u32);
typedef struct { char *data; u32 len, rec; u64 user; volatile u32 flags; u32 loops; void *next; u64 res; } PlatWaveHdr;
/* w27_audio: the number of waveOut buffers per port is a setting (--audio-dev-buffers N, 2..32; default 6 as before) */
enum { PLAT_AUDIO_NBUF = 6, PLAT_AUDIO_NBUF_MAX = 32 };
static u32 g_plat_audio_nbuf = PLAT_AUDIO_NBUF;
typedef struct { void *wo; u32 frames, next, nbuf; u64 submitted; PlatWaveHdr hdr[PLAT_AUDIO_NBUF_MAX]; } PlatAudio;
/* w27_audio (--audio-diag): what one plat_audio_write saw. queued_before: our buffers still queued when it was called (0 after
   the first = the device had run dry: an underrun); level: samples submitted but not yet played (waveOutGetPosition), -1 unknown */
typedef struct { u32 queued_before, sleeps, dropped, waited; u64 wait_ticks, max_sleep_ticks; i64 level; } PlatAudioStat;
static PlatAudio *plat_audio_open(u32 freq, u32 frames) {
    struct __attribute__((packed)) { u16 tag, ch; u32 rate, bps; u16 align, bits, cb; } fmt = { 1, 2, freq, freq * 4, 4, 16, 0 };
    u32 nb = g_plat_audio_nbuf < 2 ? 2 : g_plat_audio_nbuf > PLAT_AUDIO_NBUF_MAX ? PLAT_AUDIO_NBUF_MAX : g_plat_audio_nbuf;
    PlatAudio *a = (PlatAudio *)VirtualAlloc(0, sizeof(PlatAudio) + (u64)nb * frames * 4, 0x3000, 4);
    if (!a) return 0;
    if (waveOutOpen(&a->wo, 0xFFFFFFFFu, &fmt, 0, 0, 0)) return 0;   /* WAVE_MAPPER, CALLBACK_NULL */
    a->frames = frames; a->nbuf = nb;
    char *buf = (char *)(a + 1);
    for (u32 i = 0; i < nb; i++) {
        a->hdr[i].data = buf + (u64)i * frames * 4; a->hdr[i].len = frames * 4;
        waveOutPrepareHeader(a->wo, &a->hdr[i], sizeof(PlatWaveHdr));
    }
    return a;
}
/* the blocking part of a write: wait (polling 1 ms sleeps, at most 500) until our next device buffer is free; st->waited = 1 */
static void plat_audio_wait(PlatAudio *a, PlatAudioStat *st) {
    PlatWaveHdr *h = &a->hdr[a->next];
    u32 q = 0; for (u32 i = 0; i < a->nbuf; i++) if (a->hdr[i].flags & 0x10) q++;
    st->queued_before = q; st->sleeps = 0; st->dropped = 0; st->wait_ticks = 0; st->max_sleep_ticks = 0; st->level = -1; st->waited = 1;
    struct { u32 type, v, pad; } mt = { 2 /* TIME_SAMPLES */, 0, 0 };
    if (!waveOutGetPosition(a->wo, &mt, 12) && mt.type == 2) st->level = (i64)(a->submitted - (u64)mt.v);   /* (32-bit sample count: wraps after 24 h) */
    if (st->level < 0 && st->level != -1) st->level = 0;
    u64 w0 = plat_ticks();
    for (int w = 0; (h->flags & 0x10) && w < 500; w++) { u64 s0 = plat_ticks(); Sleep(1); u64 d = plat_ticks() - s0; if (d > st->max_sleep_ticks) st->max_sleep_ticks = d; st->sleeps++; }
    st->wait_ticks = plat_ticks() - w0;
}
static void plat_audio_write2(PlatAudio *a, const short *lr, u32 frames, PlatAudioStat *st) {
    if (!a) return;
    PlatWaveHdr *h = &a->hdr[a->next];
    if (st) { if (!st->waited) plat_audio_wait(a, st); }
    else
        for (int w = 0; (h->flags & 0x10) && w < 500; w++) Sleep(1);   /* WHDR_INQUEUE: still playing */
    if (h->flags & 0x10) { if (st) st->dropped = 1; return; }   /* the device stopped consuming: drop this buffer rather than block the game */
    if (frames > a->frames) frames = a->frames;
    short *d = (short *)h->data; for (u32 i = 0; i < frames * 2; i++) d[i] = lr[i];
    h->len = frames * 4;
    waveOutWrite(a->wo, h, sizeof(PlatWaveHdr));
    a->submitted += frames;
    a->next = (a->next + 1) % a->nbuf;
}
static void plat_audio_write(PlatAudio *a, const short *lr, u32 frames) { plat_audio_write2(a, lr, frames, 0); }
static void plat_audio_close(PlatAudio *a) {
    if (!a) return;
    waveOutReset(a->wo);
    for (u32 i = 0; i < a->nbuf; i++) waveOutUnprepareHeader(a->wo, &a->hdr[i], sizeof(PlatWaveHdr));
    waveOutClose(a->wo);
}
/* w27_audio (--audio-prio): the calling thread's Windows priority; mmcss = 1: also the "Pro Audio" multimedia class (avrt.dll) */
__declspec(dllimport) void *WINAPI LoadLibraryA(const char *);
__declspec(dllimport) int WINAPI GetThreadPriority(void *);
__declspec(dllimport) void *WINAPI GetCurrentThread(void);
static int plat_audio_thread_prio(int winprio, int mmcss) {
    int ok = SetThreadPriority(GetCurrentThread(), winprio) != 0;
    if (mmcss) { void *m = LoadLibraryA("avrt.dll"); void *(WINAPI *av)(const char *, u32 *) = m ? (void *(WINAPI *)(const char *, u32 *))GetProcAddress(m, "AvSetMmThreadCharacteristicsA") : 0;
        u32 ix = 0; if (!av || !av("Pro Audio", &ix)) ok = 0; }
    return ok;
}
static int plat_this_thread_prio(void) { return GetThreadPriority(GetCurrentThread()); }
static int plat_mouse(u32 *x, u32 *y) {
    i32 pt[2], rc[4];
    if (!g_win.hwnd || !GetCursorPos(pt) || !ScreenToClient(g_win.hwnd, pt) || !GetClientRect(g_win.hwnd, rc) || rc[2] <= 0 || rc[3] <= 0) return 0;
    if (pt[0] < 0 || pt[1] < 0 || pt[0] >= rc[2] || pt[1] >= rc[3]) return 0;
    *x = (u32)((u64)pt[0] * 65535 / (u64)(rc[2] - 1 ? rc[2] - 1 : 1)); *y = (u32)((u64)pt[1] * 65535 / (u64)(rc[3] - 1 ? rc[3] - 1 : 1));
    return 1;
}
static void plat_timer_1ms(void) { timeBeginPeriod(1); }
static void plat_window_open(void) { CreateThread(0, 0x100000, (void *)plat_window_thread, 0, 0, 0); }

/* ---- E5: writable host files and directory queries (save data) ---- */
__declspec(dllimport) u32 WINAPI GetFileAttributesA(const char *);
__declspec(dllimport) void *WINAPI FindFirstFileA(const char *, void *);
__declspec(dllimport) int WINAPI FindNextFileA(void *, void *);
__declspec(dllimport) int WINAPI FindClose(void *);
__declspec(dllimport) int WINAPI DeleteFileA(const char *);
__declspec(dllimport) int WINAPI SetEndOfFile(void *);
static void *hf_open_rw(const char *p, int create, int trunc) {
    u32 disp = trunc ? (create ? 2 /*CREATE_ALWAYS*/ : 5 /*TRUNCATE_EXISTING*/) : (create ? 4 /*OPEN_ALWAYS*/ : 3 /*OPEN_EXISTING*/);
    void *h = lp_CreateFile(p, 0xC0000000u, 3, disp, 0x80); return h == (void *)-1 ? 0 : h;
}
static u64 hf_write(void *f, const void *b, u64 n) {   /* (t165w, review 3 NF10: like hf_read - a page held again between making it current and the call: once more) */
    u32 w; u64 t = 0; if (g_wbg_ensure_fn && n) g_wbg_ensure_fn((u64)b, n); if (g_coh_ensure_fn && n) g_coh_ensure_fn((u64)b, n); if (g_w47_rc_ens && n) g_w47_rc_ens((u64)b, n);
    for (int again = 0; t < n; ) { u32 c = (u32)(n - t > 0x40000000 ? 0x40000000 : n - t); int ok = WriteFile(f, (const u8 *)b + t, c, &w, 0);
        if (!ok || !w) { if (!ok && GetLastError() == 998) { __atomic_add_fetch(&g_coh_kernel_refused, 1, __ATOMIC_RELAXED); if ((g_coh_ensure_fn || g_wbg_ensure_fn) && again++ < (g_wbg_ensure_fn ? 8 : 3)) { if (g_wbg_ensure_fn) g_wbg_ensure_fn((u64)b + t, n - t); if (g_coh_ensure_fn) g_coh_ensure_fn((u64)b + t, n - t); continue; } } break; }
        t += w; }
    return t; }
__declspec(dllimport) u32 WINAPI GetFileAttributesW(const u16 *);
static u32 lp_attrs(const char *p) { if (!lp_long(p)) return GetFileAttributesA(p); u16 *w = lp_wide(p); u32 a = w ? GetFileAttributesW(w) : 0xFFFFFFFFu; lp_free(w); return a; }
static int plat_is_dir(const char *p) { u32 a = lp_attrs(p); return a != 0xFFFFFFFFu && (a & 0x10); }
/* ---- UntilDawn.exe start-up: file sizes, the exe's folder, a message box for the player ---- */
__declspec(dllimport) int WINAPI GetFileAttributesExA(const char *, int, void *);
__declspec(dllimport) int WINAPI GetFileAttributesExW(const u16 *, int, void *);
__declspec(dllimport) int WINAPI SetCurrentDirectoryA(const char *);
__declspec(dllimport) int WINAPI MessageBoxA(void *, const char *, const char *, u32);
static i64 plat_file_size(const char *p) {   /* -1: missing (or a folder) */
    __attribute__((aligned(8))) u8 d[40];
    int ok;
    if (!lp_long(p)) ok = GetFileAttributesExA(p, 0, d); else { u16 *w = lp_wide(p); ok = w ? GetFileAttributesExW(w, 0, d) : 0; lp_free(w); }
    if (!ok || (*(u32 *)d & 0x10)) return -1;
    return (i64)(((u64)*(u32 *)(d + 28) << 32) | *(u32 *)(d + 32));
}
static void plat_exe_dir(char *out, u32 n) {
    u32 k = GetModuleFileNameA(0, out, n); if (!k || k >= n) { out[0] = '.'; out[1] = 0; return; }
    while (k && out[k - 1] != '\\' && out[k - 1] != '/') k--;
    if (k) k--; out[k] = 0;
}
static void plat_chdir(const char *p) { SetCurrentDirectoryA(p); }
__declspec(dllimport) int WINAPI CreateProcessA(const char *, char *, void *, void *, int, u32, void *, const char *, void *, void *);
__declspec(dllimport) int WINAPI GetExitCodeProcess(void *, u32 *);
/* run this program again with a command line, wait for it, return its exit code (-1: could not start) */
static int plat_run_child(char *cmdline) {
    __attribute__((aligned(8))) u8 si[104] = {0}, pi[24] = {0}; *(u32 *)si = 104;
    if (!CreateProcessA(0, cmdline, 0, 0, 0, 0x08000000 /* CREATE_NO_WINDOW */, 0, 0, si, pi)) return -1;
    void *ph = *(void **)pi, *th = *(void **)(pi + 8); u32 code = 0;
    WaitForSingleObject(ph, 0xFFFFFFFFu); GetExitCodeProcess(ph, &code); CloseHandle(th); CloseHandle(ph);
    return (int)code;
}
static void plat_exe_path(char *out, u32 n) { u32 k = GetModuleFileNameA(0, out, n); if (k >= n) k = n - 1; out[k] = 0; }
/* w16_rel rc4: start this program again with EXACTLY its own command line (GetCommandLineW: untouched - entry() tokenizes the
   ANSI copy in place, which truncated rc3's copy), the internal marker "--relaunched N:ADDR" inserted after the program token
   (an earlier marker dropped); same program file, same working directory (inherited; nothing has changed it yet), same std
   handles. Waits for it and returns its exit code (-1: could not start). Nothing of ours has been opened at this point. */
__declspec(dllimport) u16 *WINAPI GetCommandLineW(void);
__declspec(dllimport) int WINAPI CreateProcessW(const u16 *, u16 *, void *, void *, int, u32, void *, const u16 *, void *, void *);
__declspec(dllimport) u32 WINAPI GetModuleFileNameW(void *, u16 *, u32);
static int plat_relaunch(int n, u64 addr) {
    static u16 cl[32768], exe[32768]; u32 en = GetModuleFileNameW(0, exe, 32767); if (!en || en >= 32767) return -1; exe[en] = 0;
    const u16 *s = GetCommandLineW(); if (!s) return -1;
    const u16 *t0 = s;   /* the program token, kept as written (with its quotes) */
    if (*s == '"') { s++; while (*s && *s != '"') s++; if (*s) s++; } else while (*s && *s != ' ' && *s != '\t') s++;
    const u16 *t1 = s;
    while (*s == ' ' || *s == '\t') s++;
    { static const char mk[] = "--relaunched"; int m = 1; for (int i = 0; mk[i]; i++) if (s[i] != (u16)mk[i]) { m = 0; break; }
      if (m && (s[12] == ' ' || s[12] == '\t')) { s += 12; while (*s == ' ' || *s == '\t') s++; while (*s && *s != ' ' && *s != '\t') s++; while (*s == ' ' || *s == '\t') s++; } }
    u32 k = 0, cap = 32767;
    for (const u16 *c = t0; c < t1 && k < cap; c++) cl[k++] = *c;
    char mb[48]; { int j = 0; const char *p0 = " --relaunched "; while (*p0) mb[j++] = *p0++;
        u32 v = (u32)n; char tt[12]; int m = 0; do { tt[m++] = (char)('0' + v % 10); v /= 10; } while (v); while (m) mb[j++] = tt[--m];
        mb[j++] = ':'; mb[j++] = '0'; mb[j++] = 'x'; static const char hx[] = "0123456789abcdef"; int st = 0;
        for (int sh = 60; sh >= 0; sh -= 4) { int d = (int)((addr >> sh) & 15); if (d || st || !sh) { mb[j++] = hx[d]; st = 1; } } mb[j] = 0; }
    for (const char *c = mb; *c && k < cap; c++) cl[k++] = (u16)(u8)*c;
    if (*s) { if (k < cap) cl[k++] = ' '; for (const u16 *c = s; *c && k < cap; c++) cl[k++] = *c; }
    if (k >= cap) return -1;
    cl[k] = 0;
    __attribute__((aligned(8))) u8 si[104] = {0}, pi[24] = {0}; *(u32 *)si = 104;
    *(u32 *)(si + 60) = 0x100;   /* STARTF_USESTDHANDLES */
    *(void **)(si + 80) = GetStdHandle((u32)-10); *(void **)(si + 88) = GetStdHandle((u32)-11); *(void **)(si + 96) = GetStdHandle((u32)-12);
    if (!CreateProcessW(exe, cl, 0, 0, 1, 0, 0, 0, si, pi)) return -1;
    void *ph = *(void **)pi, *th = *(void **)(pi + 8); u32 code = 0;
    WaitForSingleObject(ph, 0xFFFFFFFFu); GetExitCodeProcess(ph, &code); CloseHandle(th); CloseHandle(ph);
    return (int)code;
}
static int plat_test_occupy(u64 a) { return VirtualAlloc((void *)a, 0x10000, 0x2000, 0x01) == (void *)a; }   /* (tests: MEM_RESERVE, PAGE_NOACCESS) */
__declspec(dllimport) u32 WINAPI GetEnvironmentVariableA(const char *, char *, u32);
/* w38_rel: UD_TEST_NO_DIALOG=1 (unattended tests only) - the message goes to the console instead of a window that would wait */
static void plat_message_box(const char *title, const char *text) { char e[4]; if (GetEnvironmentVariableA("UD_TEST_NO_DIALOG", e, sizeof e) == 1 && e[0] == '1') { plat_write(0, "[dialog suppressed for the test] "); plat_write(0, title); plat_write(0, "\n"); return; }
    MessageBoxA(0, text, title, 0x10 /* MB_ICONERROR */ | 0x10000 /* MB_SETFOREGROUND */); }
/* system facts for the log and the compatibility check (STATUS 88): physical memory, logical processors, Windows version */
typedef struct { u32 len, load; u64 phys_total, phys_avail, page_total, page_avail, virt_total, virt_avail, virt_ext; } PlatMemStatus;
__declspec(dllimport) int WINAPI GlobalMemoryStatusEx(PlatMemStatus *);
typedef struct { u16 arch, res; u32 page; void *lo, *hi; u64 mask; u32 nproc, type, alloc_gran; u16 lvl, rev; } PlatSysInfo;   /* SYSTEM_INFO (the two address limits are pointers) */
__declspec(dllimport) void WINAPI GetNativeSystemInfo(PlatSysInfo *);
typedef struct { u32 size, major, minor, build, platform; u16 csd[128]; } PlatOsVer;
static u64 plat_phys_mem(void) { PlatMemStatus m; m.len = sizeof m; return GlobalMemoryStatusEx(&m) ? m.phys_total : 0; }
static u64 plat_commit_avail(void) { PlatMemStatus m; m.len = sizeof m; return GlobalMemoryStatusEx(&m) ? m.page_avail : 0; }
/* t108: memory for the log - this process (private commit, working set, their peaks) and the system (free RAM, free commit) */
__declspec(dllimport) void *WINAPI GetProcAddress(void *, const char *);
typedef struct { u64 priv, priv_peak, ws, ws_peak, sys_avail, sys_total, commit_avail, commit_total, faults; } PlatProcMem;
static int plat_proc_mem(PlatProcMem *o) {
    for (u32 i = 0; i < sizeof *o; i++) ((u8 *)o)[i] = 0;
    PlatMemStatus m; m.len = sizeof m; if (GlobalMemoryStatusEx(&m)) { o->sys_avail = m.phys_avail; o->sys_total = m.phys_total; o->commit_avail = m.page_avail; o->commit_total = m.page_total; }
    static int (WINAPI *gpmi)(void *, void *, u32); static int looked;
    if (!looked) { looked = 1; void *k = GetModuleHandleA("kernel32.dll"); if (k) gpmi = (int (WINAPI *)(void *, void *, u32))GetProcAddress(k, "K32GetProcessMemoryInfo"); }
    /* PROCESS_MEMORY_COUNTERS_EX: cb, PageFaultCount, PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage,
       QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage, PrivateUsage */
    struct { u32 cb, faults; u64 ws_peak, ws, qpp_peak, qpp, qnp_peak, qnp, pf, pf_peak, priv; } c = {0};
    c.cb = sizeof c;
    if (gpmi && gpmi((void *)(i64)-1, &c, sizeof c)) { o->priv = c.priv; o->priv_peak = c.pf_peak; o->ws = c.ws; o->ws_peak = c.ws_peak; o->faults = c.faults; return 1; }
    return 0;
}
static u32 g_sim_ncpu;   /* w21_perf --sim-cpus N: the logical processor count our rules see (and the process kept on processors 0..N-1) */
static u32 plat_ncpu(void) { if (g_sim_ncpu) return g_sim_ncpu; PlatSysInfo si; for (u32 i = 0; i < sizeof si; i++) ((u8 *)&si)[i] = 0; GetNativeSystemInfo(&si); return si.nproc >= 1 && si.nproc <= 4096 ? si.nproc : 1; }   /* (the current processor group: at most 64) */
__declspec(dllimport) void *WINAPI GetProcAddress(void *, const char *);
static int plat_os_version(u32 *major, u32 *minor, u32 *build) {   /* RtlGetVersion: the real version, not the compatibility-shimmed one */
    void *nt = GetModuleHandleA("ntdll.dll"); if (!nt) return 0;
    u32 (WINAPI *rgv)(PlatOsVer *) = (u32 (WINAPI *)(PlatOsVer *))GetProcAddress(nt, "RtlGetVersion"); if (!rgv) return 0;
    PlatOsVer v; v.size = sizeof v; if (rgv(&v)) return 0;
    *major = v.major; *minor = v.minor; *build = v.build; return 1;
}
/* t107h: on a CPU with performance and efficiency cores (Intel 12th gen and later), keep a thread on the cores of the
   highest efficiency class (the performance cores). Windows 10+ (CPU sets), looked up at run time. Returns the number
   of logical processors the thread is kept on, 0 when nothing was changed (not a hybrid CPU, or no CPU-set support). */
static int plat_thread_on_pcores(void *thread) { if (g_sim_ncpu) return 0;   /* w21_perf --sim-cpus: no hybrid-core placement (a 4-core / 8-thread CPU has none) */
    void *k = GetModuleHandleA("kernel32.dll"); if (!k || !thread) return 0;
    int (WINAPI *gi)(void *, u32, u32 *, void *, u32) = (int (WINAPI *)(void *, u32, u32 *, void *, u32))GetProcAddress(k, "GetSystemCpuSetInformation");
    int (WINAPI *ss)(void *, const u32 *, u32) = (int (WINAPI *)(void *, const u32 *, u32))GetProcAddress(k, "SetThreadSelectedCpuSets");
    if (!gi || !ss) return 0;
    static u8 buf[64 * 1024]; u32 len = 0;
    if (!gi(buf, sizeof buf, &len, 0, 0) || len > sizeof buf) return 0;
    /* SYSTEM_CPU_SET_INFORMATION: u32 Size, u32 Type (0 = CpuSetInformation), u32 Id, u16 Group, u8 LogicalProcessorIndex,
       u8 CoreIndex, u8 LastLevelCacheIndex, u8 NumaNodeIndex, u8 EfficiencyClass, ... */
    int best = -1, lo = 256;
    for (u32 o = 0; o + 24 <= len; ) { u32 sz = *(u32 *)(buf + o), ty = *(u32 *)(buf + o + 4); if (sz < 24) break;
        if (ty == 0) { int ec = buf[o + 18]; if (ec > best) best = ec; if (ec < lo) lo = ec; } o += sz; }
    if (best < 0 || best == lo) return 0;   /* one class only: not a hybrid CPU */
    static u32 ids[256]; u32 n = 0;
    for (u32 o = 0; o + 24 <= len && n < 256; ) { u32 sz = *(u32 *)(buf + o), ty = *(u32 *)(buf + o + 4); if (sz < 24) break;
        if (ty == 0 && buf[o + 18] == best) ids[n++] = *(u32 *)(buf + o + 8); o += sz; }
    return n && ss(thread, ids, n) ? (int)n : 0;
}
/* t181f: the efficiency cores of a hybrid CPU (lowest efficiency class); 0 when not hybrid */
static int plat_thread_on_ecores(void *thread) { if (g_sim_ncpu) return 0;   /* w21_perf --sim-cpus: no hybrid-core placement (a 4-core / 8-thread CPU has none) */
    void *k = GetModuleHandleA("kernel32.dll"); if (!k || !thread) return 0;
    int (WINAPI *gi)(void *, u32, u32 *, void *, u32) = (int (WINAPI *)(void *, u32, u32 *, void *, u32))GetProcAddress(k, "GetSystemCpuSetInformation");
    int (WINAPI *ss)(void *, const u32 *, u32) = (int (WINAPI *)(void *, const u32 *, u32))GetProcAddress(k, "SetThreadSelectedCpuSets");
    if (!gi || !ss) return 0;
    static u8 buf[64 * 1024]; u32 len = 0;
    if (!gi(buf, sizeof buf, &len, 0, 0) || len > sizeof buf) return 0;
    int best = -1, lo = 256;
    for (u32 o = 0; o + 24 <= len; ) { u32 sz = *(u32 *)(buf + o), ty = *(u32 *)(buf + o + 4); if (sz < 24) break;
        if (ty == 0) { int ec = buf[o + 18]; if (ec > best) best = ec; if (ec < lo) lo = ec; } o += sz; }
    if (best < 0 || best == lo) return 0;
    static u32 ids[256]; u32 n = 0;
    for (u32 o = 0; o + 24 <= len && n < 256; ) { u32 sz = *(u32 *)(buf + o), ty = *(u32 *)(buf + o + 4); if (sz < 24) break;
        if (ty == 0 && buf[o + 18] == lo) ids[n++] = *(u32 *)(buf + o + 8); o += sz; }
    return n && ss(thread, ids, n) ? (int)n : 0;
}
/* t133: a set of 6 logical processors on 6 different physical cores (the PS4's 6 game cores), as an affinity mask; the
   performance cores on a hybrid CPU. 0 when the machine has fewer than 6 cores or the information is unavailable. */
__declspec(dllimport) u64 WINAPI SetThreadAffinityMask(void *, u64);
__declspec(dllimport) void *WINAPI GetCurrentThread(void);
static u64 plat_six_core_mask(void) { if (g_sim_ncpu) return 0;   /* w21_perf --sim-cpus: no hybrid-core placement (a 4-core / 8-thread CPU has none) */
    void *k = GetModuleHandleA("kernel32.dll"); if (!k) return 0;
    int (WINAPI *gi)(void *, u32, u32 *, void *, u32) = (int (WINAPI *)(void *, u32, u32 *, void *, u32))GetProcAddress(k, "GetSystemCpuSetInformation");
    if (!gi) return 0;
    static u8 buf[64 * 1024]; u32 len = 0;
    if (!gi(buf, sizeof buf, &len, 0, 0) || len > sizeof buf) return 0;
    int best = -1;
    for (u32 o = 0; o + 24 <= len; ) { u32 sz = *(u32 *)(buf + o), ty = *(u32 *)(buf + o + 4); if (sz < 24) break; if (ty == 0) { int ec = buf[o + 18]; if (ec > best) best = ec; } o += sz; }
    if (best < 0) return 0;
    u64 mask = 0; int n = 0; u8 seen[256]; for (int i = 0; i < 256; i++) seen[i] = 0;
    for (u32 o = 0; o + 24 <= len && n < 6; ) { u32 sz = *(u32 *)(buf + o), ty = *(u32 *)(buf + o + 4); if (sz < 24) break;
        if (ty == 0 && buf[o + 18] == best && *(u16 *)(buf + o + 12) == 0) { u8 lp = buf[o + 14], core = buf[o + 15]; if (!seen[core] && lp < 64) { seen[core] = 1; mask |= 1ull << lp; n++; } } o += sz; }
    return n == 6 ? mask : 0;
}
static int plat_sim_cpus(u32 n) {   /* w21_perf --sim-cpus N: the whole process on logical processors 0..N-1 */
    if (n < 1 || n > 63) return 0; g_sim_ncpu = n;
    void *k = GetModuleHandleA("kernel32.dll"); if (!k) return 0;
    int (WINAPI *spa)(void *, u64) = (int (WINAPI *)(void *, u64))GetProcAddress(k, "SetProcessAffinityMask");
    return spa && spa(GetCurrentProcess(), (1ull << n) - 1) != 0;
}
/* n221 HIQOS (--ngf-hiqos [2], dev, OFF): opt the process out of Windows power throttling (EcoQoS: a background / unfocused
   window's threads go to efficiency cores and Sleep(1) becomes 15.6 ms) - execution speed + timer resolution kept. 2 = also the
   game's submitting thread on the performance cores (hybrid CPUs only; nothing changes on other CPUs). Run-time lookup. */
static u32 g_ngf_hiqos;
static int plat_hiqos(void) { void *k = GetModuleHandleA("kernel32.dll"); if (!k) return 0;
    int (WINAPI *sp)(void *, int, void *, u32) = (int (WINAPI *)(void *, int, void *, u32))GetProcAddress(k, "SetProcessInformation");
    struct { u32 ver, ctl, st; } st_ = {1, 1 | 4, 0};   /* PROCESS_POWER_THROTTLING_STATE: version 1, EXECUTION_SPEED | IGNORE_TIMER_RESOLUTION, state 0 = off */
    return sp && sp(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &st_, sizeof st_) != 0; }
static int plat_thread_affinity(void *h, u64 mask) { return h && mask && SetThreadAffinityMask(h, mask) != 0; }
static int plat_thread_priority(void *h, int winprio) { return h && SetThreadPriority(h, winprio) != 0; }
static void *plat_this_thread(void) { return GetCurrentThread(); }
static void plat_set_log(void *h) { g_stdout = h; }
static void *plat_log_handle(void) { return g_stdout; }
__declspec(dllimport) int WINAPI DeleteFileW(const u16 *);
static int plat_unlink(const char *p) { if (!lp_long(p)) return DeleteFileA(p) ? 0 : -1; u16 *w = lp_wide(p); int r = w && DeleteFileW(w); lp_free(w); return r ? 0 : -1; }
__declspec(dllimport) int WINAPI RemoveDirectoryA(const char *);
__declspec(dllimport) int WINAPI RemoveDirectoryW(const u16 *);
static int plat_rmdir(const char *p) { if (!lp_long(p)) return RemoveDirectoryA(p) ? 0 : -1; u16 *w = lp_wide(p); int r = w && RemoveDirectoryW(w); lp_free(w); return r ? 0 : -1; }
/* set a file's length (the position is kept) */
static int hf_truncate(void *f, i64 len) {
    i64 cur = 0; if (!SetFilePointerEx(f, 0, &cur, 1)) return -1;
    int ok = SetFilePointerEx(f, len, 0, 0) && SetEndOfFile(f);
    SetFilePointerEx(f, cur, 0, 0); return ok ? 0 : -1;
}
/* calls cb(name, ctx) for every plain file of 'dir' (not recursive) */
__declspec(dllimport) void *WINAPI FindFirstFileW(const u16 *, void *);
__declspec(dllimport) int WINAPI FindNextFileW(void *, void *);
/* calls cb(name, ctx) for the entries of 'dir': want_dirs 0 = plain files, 1 = subdirectories (not "." / "..") */
static void lp_list(const char *dir, int want_dirs, void (*cb)(const char *, void *), void *ctx) {
    char pat[1100]; path_join(pat, dir, "*");
    if (!lp_long(pat)) {
        __attribute__((aligned(8))) u8 fd[592];
        void *h = FindFirstFileA(pat, fd);
        if (h == (void *)-1) return;
        do { const char *nm = (const char *)(fd + 44); int isd = (*(u32 *)fd & 0x10) != 0;
             if (want_dirs ? (isd && nm[0] != '.') : !isd) cb(nm, ctx); } while (FindNextFileA(h, fd));
        FindClose(h); return;
    }
    u16 *w = lp_wide(pat); if (!w) return;
    __attribute__((aligned(8))) u8 fdw[600]; char nm[1100];
    void *h = FindFirstFileW(w, fdw); lp_free(w);
    if (h == (void *)-1) return;
    do { int isd = (*(u32 *)fdw & 0x10) != 0;
         if (!WideCharToMultiByte(0 /* CP_ACP */, 0, (const u16 *)(fdw + 44), -1, nm, sizeof nm, 0, 0)) continue;
         if (want_dirs ? (isd && nm[0] != '.') : !isd) cb(nm, ctx); } while (FindNextFileW(h, fdw));
    FindClose(h);
}
static void plat_list_files(const char *dir, void (*cb)(const char *, void *), void *ctx) { lp_list(dir, 0, cb, ctx); }
__declspec(dllimport) int WINAPI VirtualFree(void *, u64, u32);
static void plat_free_pages(void *p) { if (p) VirtualFree(p, 0, 0x8000 /* MEM_RELEASE */); }
/* calls cb(name) for every subdirectory of 'dir' */
static void plat_list_dirs(const char *dir, void (*cb)(const char *, void *), void *ctx) { lp_list(dir, 1, cb, ctx); }
int e3_main(int argc, char **argv);
void *memset(void *d, int c, u64 n) { mem_fill(d, c, n); return d; }
void *memcpy(void *d, const void *s, u64 n) { mem_copy(d, s, n); return d; }
int _fltused = 0;
static char *next_arg(char **p) {
    char *s = *p;
    while (*s == ' ' || *s == '\t') s++;
    if (!*s) return 0;
    char *r;
    if (*s == '"') { r = ++s; while (*s && *s != '"') s++; } else { r = s; while (*s && *s != ' ' && *s != '\t') s++; }
    if (*s) *s++ = 0;
    *p = s;
    return r;
}
void entry(void) {
    static char *argv[256]; int argc = 0;
    char *cl = GetCommandLineA(), *a;
    while (argc < 255 && (a = next_arg(&cl))) argv[argc++] = a;
    plat_tls_reserve(argc, argv);   /* issue #9: our TLS slots first, before any display / driver / overlay DLL takes them */
    plat_exit(e3_main(argc, argv));
}
#else
static u64 plat_module_of(u64 a, char *name, u32 n) { (void)a; (void)n; name[0] = 0; return 0; }
/* ---------------- Linux ---------------- */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <signal.h>
#include <ucontext.h>
#include <pthread.h>
#include <time.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <asm/prctl.h>
static void *hf_open_rb(const char *p) { return fopen(p, "rb"); }
static void hf_close(void *f) { fclose((FILE *)f); }
static void (*g_coh_ensure_fn)(u64 a, u64 n); static volatile u64 g_coh_kernel_refused; static void (*g_wbg_ensure_fn)(u64 a, u64 n); static int (*g_wbg_fault_fn)(u64 addr, int write, u64 rip);
static u64 hf_read(void *f, void *b, u64 n) { return fread(b, 1, n, (FILE *)f); }
static u64 hf_read_raw(void *f, void *b, u32 n, u32 *err) { *err = 0; return fread(b, 1, n, (FILE *)f); }
static i64 hf_seek(void *f, i64 o, int w) { return fseeko((FILE *)f, o, w) == 0 ? ftello((FILE *)f) : -1; }
static i64 hf_tell(void *f) { return ftello((FILE *)f); }
static void plat_write(void *h, const char *s) {
    if (!h) { fputs(s, stdout); fflush(stdout); } else { fputs(s, (FILE *)h); fflush((FILE *)h); }
}
static void *plat_open_write(const char *p) { return fopen(p, "wb"); }
static i64 plat_file_size(const char *p) { struct stat st; if (stat(p, &st) || S_ISDIR(st.st_mode)) return -1; return (i64)st.st_size; }
static int plat_run_child(char *cmdline) { int r = system(cmdline); return r < 0 ? -1 : (r >> 8) & 255; }
static int plat_relaunch(int n, u64 addr) { (void)n; (void)addr; return -1; }   /* (w16_rel rc3: Windows only) */
static int plat_test_occupy(u64 a) { (void)a; return 0; }
static void plat_exe_path(char *out, u32 n) { ssize_t k = readlink("/proc/self/exe", out, n - 1); if (k < 0) k = 0; out[k] = 0; }
static void plat_exe_dir(char *out, u32 n) { ssize_t k = readlink("/proc/self/exe", out, n - 1); if (k <= 0) { out[0] = '.'; out[1] = 0; return; } out[k] = 0; while (k && out[k - 1] != '/') k--; if (k) k--; out[k] = 0; }
static void plat_chdir(const char *p) { if (chdir(p)) {} }
static void plat_message_box(const char *title, const char *text) { fprintf(stderr, "[%s]\n%s\n", title, text); }
static u64 plat_phys_mem(void) { long pages = sysconf(_SC_PHYS_PAGES), ps = sysconf(_SC_PAGESIZE); return pages > 0 && ps > 0 ? (u64)pages * (u64)ps : 0; }
static u64 plat_commit_avail(void) { return plat_phys_mem(); }
typedef struct { u64 priv, priv_peak, ws, ws_peak, sys_avail, sys_total, commit_avail, commit_total, faults; } PlatProcMem;
static int plat_proc_mem(PlatProcMem *o) { for (u32 i = 0; i < sizeof *o; i++) ((u8 *)o)[i] = 0; o->sys_total = plat_phys_mem(); return 0; }
static u32 g_sim_ncpu;
static u32 plat_ncpu(void) { if (g_sim_ncpu) return g_sim_ncpu; long n = sysconf(_SC_NPROCESSORS_ONLN); return n > 0 ? (u32)n : 1; }
static int plat_sim_cpus(u32 n) { g_sim_ncpu = n; return 0; }
static int plat_thread_on_ecores(void *thread) { (void)thread; return 0; }
static int plat_thread_on_pcores(void *thread) { (void)thread; return 0; }
static int plat_os_version(u32 *major, u32 *minor, u32 *build) { *major = 0; *minor = 0; *build = 0; return 0; }
static void plat_free_pages(void *p) { (void)p; }
static void plat_set_title(const char *t) { (void)t; }
static int plat_win_focused(void) { return 0; }
static void plat_set_log(void *h) { (void)h; }
static const char *g_win_title = "Until Dawn"; static int g_win_borderless, g_win_cw = 1280, g_win_ch = 720;   /* window settings (Windows only) */
static int g_win_rs_w, g_win_rs_h, g_win_rs_mon_w, g_win_rs_mon_h;
static void *plat_log_handle(void) { return 0; }
static void plat_suspend_thread(void *h) { (void)h; }
static int plat_replace_file(const char *from, const char *to) { return rename(from, to) == 0; }
static void plat_close(void *h) { fclose((FILE *)h); }
static void *plat_read_file(const char *p, u64 *size) {
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    fseeko(f, 0, SEEK_END); i64 sz = ftello(f); fseeko(f, 0, SEEK_SET);
    u8 *b = (u8 *)malloc((size_t)sz + 16);
    *size = fread(b, 1, (size_t)sz, f);
    fclose(f);
    return b;
}
static void *plat_reserve_any(u64 n) { void *p = mmap(0, n, 0, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); return p == MAP_FAILED ? 0 : p; }
static void plat_release_rw(void *p, u64 n) { munmap(p, n); }
static int plat_commit_rw(void *a, u64 n) { return mprotect(a, n, 3) == 0; }
static u32 plat_query_prot(u64 a) { (void)a; return 0x04; }
static int plat_query_info(u64 a, u64 *abase, u64 *base, u64 *size, u32 *state, u32 *type) { (void)a; *abase = *base = *size = 0; *state = *type = 0; return 0; }
static u32 plat_query_span(u64 a, u64 *end) { *end = a + 0x10000; return 0x04; }
static void plat_stop_lock(void) {} static void plat_stop_unlock(void) {}
static void *plat_alloc_rwx(u64 n) { void *p = mmap(0, n, 7, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); return p == MAP_FAILED ? 0 : p; }
static int plat_read_safe(void *dst, const void *src, u64 n) { (void)dst; (void)src; (void)n; return 0; }   /* w20_mem (Linux test builds: no scan) */
static int plat_readable(u64 a, u64 n) { (void)a; (void)n; return 0; }   /* (Linux test builds: diagnostics read GPU-visible memory only) */
static int plat_readable_span(u64 a, u64 *end) { *end = ~0ull; (void)a; return 1; }
static void *plat_alloc_rw(u64 n) { void *p = mmap(0, n, 3, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); return p == MAP_FAILED ? 0 : p; }
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
static void plat_guard_init(u64 lo, u64 hi) { (void)lo; (void)hi; }
static int g_guard_held, g_guard_busy, g_ngr; static u64 g_guard_rereserved, g_guard_lost; static u64 g_guard_busy_at[4], g_guard_busy_size[4]; static int g_guard_busy_low; static u64 g_guard_busy_low_at;
static void *plat_alloc_at(void *a, u64 n) { void *p = mmap(a, n, g_data_prot == 0x04 ? 3 : 7, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0); return (p == MAP_FAILED || p != a) ? 0 : p; }
static void *plat_reserve_at(void *a, u64 n) { void *p = mmap(a, n, 0, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0); return (p == MAP_FAILED || p != a) ? 0 : p; }
static u32 g_data_prot = 0x40; static int g_nx_data;   /* (w42_p5 M5: see the Windows part; 0x04 -> PROT_READ|PROT_WRITE) */
static int plat_commit(void *a, u64 n) { return mprotect(a, n, g_data_prot == 0x04 ? 3 : 7) == 0; }
static int plat_commit_ro(void *a, u64 n) { return mprotect(a, n, 1) == 0; }
static int plat_protect_rwx(void *a, u64 n) { return mprotect(a, n, g_data_prot == 0x04 ? 3 : 7) == 0; }
static void *plat_alloc_data(u64 n) { void *p = mmap(0, n, g_data_prot == 0x04 ? 3 : 7, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); return p == MAP_FAILED ? 0 : p; }
static int (*g_lz_fault_fn)(u64 addr, int write);   /* (t111: unused on Linux: lazy memory is off there) */
static int (*g_coh_fault_fn)(u64 addr, int write, u64 rip);   /* (t165: unused on Linux) */
static int plat_protect(void *a, u64 n, u32 prot, u32 *old) { if (old) *old = 4; return mprotect(a, n, prot == 1 ? 0 : 3) == 0; }
typedef struct { u64 abase, bytes, res; } PlatTopAlloc;
typedef struct { u64 priv, priv_game, mapped, image, nreg, other_res, image_res; PlatTopAlloc top[8]; } PlatMemWalk;
static int plat_mem_walk(PlatMemWalk *o, u64 (*in_game)(u64, u64)) { (void)in_game; for (u32 i = 0; i < sizeof *o; i++) ((u8 *)o)[i] = 0; return 0; }
typedef struct { u64 n, committed, crt; u64 top[4]; } PlatHeaps;
static int plat_heaps(PlatHeaps *o) { for (u32 i = 0; i < sizeof *o; i++) ((u8 *)o)[i] = 0; return 0; }
typedef struct { u64 abase; u8 kind, big; } PlatHeapReg;
typedef struct { PlatHeapReg r[512]; int nr; u64 busy[3], nbusy[3], freeb[3], big[3], nbig[3]; int walked[3]; } PlatHeapWalk;
static int plat_heap_walk(PlatHeapWalk *o) { for (u32 i = 0; i < sizeof *o; i++) ((u8 *)o)[i] = 0; return 0; }
static u64 plat_alloc_base(const void *p) { (void)p; return 0; }
static u32 plat_alloc_fail_info(u64 a, u64 n, u64 *ob, u64 *osz, u32 *ostate, u32 *otype) { (void)a; (void)n; *ob = *osz = 0; *ostate = *otype = 0; return 0; }
static i64 plat_dirty_pages(void *base, u64 size, void **out, u64 max) { (void)base; (void)size; (void)out; (void)max; return -1; }
enum { WTS_CL = 3 }; static int g_wts_on; static u32 g_wts_ovf[WTS_CL]; static u64 g_wts_n_reset[WTS_CL], g_wts_n_ospg[WTS_CL], g_wts_n_given[WTS_CL], g_wts_n_merge[WTS_CL], g_wts_n_marked[WTS_CL], g_wts_n_list[WTS_CL], g_wts_t_lock, g_wts_pend[WTS_CL];   /* w60_220: no write watch here */
static i64 wts_dirty(u32 c, void *base, u64 size, void **out, u64 max) { (void)c; (void)base; (void)size; (void)out; (void)max; return -1; }
static void wts_clear(u32 c) { (void)c; }
static int g_wt_on; static volatile unsigned long long g_wt_seq; static int wt_read(unsigned long long *cur, void (*f)(void *, unsigned long long), void *ctx) { (void)cur; (void)f; (void)ctx; return 1; }   /* w60_207: no write watch here */
static i64 plat_any_dirty(void *base, u64 size) { (void)base; (void)size; return -1; }
static i64 plat_dirty_list(void *base, u64 size, void **out, u64 max) { (void)base; (void)size; (void)out; (void)max; return -1; }
static int plat_stop_others(void **hs, int max) { (void)hs; (void)max; return 0; }
static void plat_resume_others(void **hs, int n) { (void)hs; (void)n; }
static volatile int g_plat_hard_exit;
static void plat_exit(int c) { fflush(0); _exit(c); }
static void plat_sleep_ms(u32 ms) { usleep(ms * 1000); }
static __thread u64 g_gs_cell;
static u32 plat_tls_alloc_disp(void) { return 0; }
static u32 plat_tls_extra_disp(void) { return 0; }
static u32 g_tls_idx, g_tls_extra_idx, g_tls_burned;   /* (Windows only; for the log line) */
static void plat_set_thread_pointer(void *tp) {
    g_gs_cell = (u64)tp;
    syscall(SYS_arch_prctl, ARCH_SET_GS, (unsigned long)&g_gs_cell);
}
static void *plat_get_thread_pointer(void) { return (void *)g_gs_cell; }
static void report_crash(const char *what, u64 code, u64 rip, u64 addr);
static void report_where(u64 rip, u64 rbp, u64 rsp);
static void plat_sig(int sig, siginfo_t *si, void *uc_) {
    ucontext_t *uc = (ucontext_t *)uc_;
    u64 *rip = (u64 *)&uc->uc_mcontext.gregs[REG_RIP];
    report_crash(sig == SIGSEGV ? "ACCESS VIOLATION (SIGSEGV)" : sig == SIGILL ? "ILLEGAL INSTRUCTION (SIGILL)" : sig == SIGTRAP ? "GAME ASSERTION (int3 that cannot be detoured; never skipped)" : "SIGNAL",
                 (u64)sig, *rip, (u64)si->si_addr);
    report_where(*rip, (u64)uc->uc_mcontext.gregs[REG_RBP], (u64)uc->uc_mcontext.gregs[REG_RSP]);
    if (g_on_fatal) g_on_fatal();
    plat_exit(3);
}
static void plat_install_handlers(void) {
    static u8 altstack[1 << 16];
    stack_t ss = {0}; ss.ss_sp = altstack; ss.ss_size = sizeof altstack; sigaltstack(&ss, 0);
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = plat_sig; sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGILL, &sa, 0); sigaction(SIGTRAP, &sa, 0); sigaction(SIGSEGV, &sa, 0); sigaction(SIGBUS, &sa, 0); sigaction(SIGFPE, &sa, 0);
}
static thread_body_fn g_body;
static void *thread_tramp(void *p) {
    static __thread u8 alt[1 << 16];
    stack_t ss = {0}; ss.ss_sp = alt; ss.ss_size = sizeof alt; sigaltstack(&ss, 0);
    (void)p; g_body(); return 0;
}
static void report_where(u64 rip, u64 rbp, u64 rsp);
static void plat_sample(int sig, siginfo_t *si, void *uc_) {
    (void)sig; (void)si;
    ucontext_t *uc = (ucontext_t *)uc_;
    report_where((u64)uc->uc_mcontext.gregs[REG_RIP], (u64)uc->uc_mcontext.gregs[REG_RBP], (u64)uc->uc_mcontext.gregs[REG_RSP]);
}
static int plat_run_thread(thread_body_fn fn, u64 stack, int timeout_s) {
    g_body = fn;
    pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, stack);
    pthread_t t;
    if (pthread_create(&t, &a, thread_tramp, 0)) return -1;
    if (timeout_s <= 0) { pthread_join(t, 0); return 0; }
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_sec += timeout_s;
    if (pthread_timedjoin_np(t, 0, &ts) == 0) return 0;
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = plat_sample; sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGUSR1, &sa, 0);
    for (int k = 0; k < 3; k++) { pthread_kill(t, SIGUSR1); usleep(300000); }
    return 1;
}
static u64 plat_ticks_per_sec(void) { return 1000000000ull; }
static u64 plat_ticks(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec; }
static u64 plat_wall_ns(void) { struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec; }

/* ---- threads & sync (Linux) ---- */
typedef struct { pthread_mutex_t m; } PMutex;
typedef struct { pthread_cond_t c; } PCond;
static void pm_init(PMutex *m) { pthread_mutexattr_t a; pthread_mutexattr_init(&a); pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE); pthread_mutex_init(&m->m, &a); }
static void pm_lock(PMutex *m) { pthread_mutex_lock(&m->m); }
static int pm_trylock(PMutex *m) { return pthread_mutex_trylock(&m->m) ? 1 : 0; }
static void pm_unlock(PMutex *m) { pthread_mutex_unlock(&m->m); }
static void pc_init(PCond *c) { pthread_condattr_t a; pthread_condattr_init(&a); pthread_condattr_setclock(&a, CLOCK_MONOTONIC); pthread_cond_init(&c->c, &a); }
static int pc_wait(PCond *c, PMutex *m, i64 us) {
    if (us < 0) { pthread_cond_wait(&c->c, &m->m); return 0; }
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += us / 1000000; ts.tv_nsec += (us % 1000000) * 1000;
    if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
    return pthread_cond_timedwait(&c->c, &m->m, &ts) ? 1 : 0;
}
static void pc_signal(PCond *c) { pthread_cond_signal(&c->c); }
static void pc_broadcast(PCond *c) { pthread_cond_broadcast(&c->c); }
static void pt_yield(void) { sched_yield(); }
static int pt_yield2(void) { sched_yield(); return 1; }
static void pt_exit(void) { pthread_exit(0); }
static __thread void *g_cur_thread;
static void pt_set_current(void *t) { g_cur_thread = t; }
static void *pt_get_current(void) { return g_cur_thread; }
typedef void (*pt_fn)(void *);
typedef struct { pt_fn fn; void *arg; } PtStart;
static void *pt_tramp(void *p) {
    static __thread u8 alt[1 << 16];
    stack_t ss = {0}; ss.ss_sp = alt; ss.ss_size = sizeof alt; sigaltstack(&ss, 0);
    PtStart s = *(PtStart *)p; free(p); s.fn(s.arg); return 0;
}
static void *pt_create(pt_fn fn, void *arg, u64 stack) {
    PtStart *s = (PtStart *)malloc(sizeof *s); s->fn = fn; s->arg = arg;
    pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, stack); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_t *t = (pthread_t *)malloc(sizeof *t);
    if (pthread_create(t, &a, pt_tramp, s)) return 0;
    return t;
}
static void pt_set_priority_high(void *h) { (void)h; }
static u64 plat_six_core_mask(void) { return 0; }
static int plat_thread_affinity(void *h, u64 mask) { (void)h; (void)mask; return 0; }
static int plat_thread_priority(void *h, int p) { (void)h; (void)p; return 0; }
static void *plat_this_thread(void) { return 0; }
static void *pt_self_handle(void) { pthread_t *t = (pthread_t *)malloc(sizeof *t); *t = pthread_self(); return t; }
static volatile u64 g_smp_rip, g_smp_rbp, g_smp_rsp; static volatile int g_smp_done;
static void pt_sample_sig(int sig, siginfo_t *si, void *uc_) {
    (void)sig; (void)si; ucontext_t *uc = (ucontext_t *)uc_;
    g_smp_rip = (u64)uc->uc_mcontext.gregs[REG_RIP]; g_smp_rbp = (u64)uc->uc_mcontext.gregs[REG_RBP]; g_smp_rsp = (u64)uc->uc_mcontext.gregs[REG_RSP];
    g_smp_done = 1;
}
static int pt_sample(void *h, u64 *rip, u64 *rbp, u64 *rsp) {
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = pt_sample_sig; sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGUSR2, &sa, 0);
    g_smp_done = 0;
    if (pthread_kill(*(pthread_t *)h, SIGUSR2)) return 0;
    for (int i = 0; i < 200 && !g_smp_done; i++) usleep(1000);
    if (!g_smp_done) return 0;
    *rip = g_smp_rip; *rbp = g_smp_rbp; *rsp = g_smp_rsp; return 1;
}

/* ---- E5: binary output, folders; no window on Linux (headless) ---- */
static void plat_write_bin(void *h, const void *p, u64 n) { fwrite(p, 1, n, (FILE *)h); }
static void plat_mkdir(const char *p) { mkdir(p, 0755); }
typedef struct { volatile const u8 *pixels; volatile u32 w, h, pitch, linear; char lines[8][128]; volatile int nlines; volatile int open; volatile int focused; void *volatile hwnd, *volatile hinst; volatile int gdi_off; } PlatWin;
static PlatWin g_win;
static void (*g_on_window_close)(void);
static void plat_window_open(void) {}
static void plat_win_report(void) {}
typedef struct { void *h; i32 x, y, w, ht, wx, wy, ww, wh; int primary; char name[32]; } PlatMon;
static PlatMon g_mon[8]; static int g_nmon;
static struct { int on, borderless, mon_req, cw_req, ch_req, have_pos; i32 px, py; int sim_w, sim_h, mon; i32 x, y; int w, h, out_w, out_h, dpi_mode; volatile int toggle_req, refit, changed; } g_disp;
static void (*g_disp_changed_cb)(void);
static int plat_disp_resolve(void) { return 0; }
static void plat_timer_1ms(void) {}
static int plat_key(int vk) { (void)vk; return 0; }

typedef struct { int dummy; } PlatAudio;   /* Linux harness: no sound device (the caller paces with the timer) */
static PlatAudio *plat_audio_open(u32 freq, u32 frames) { (void)freq; (void)frames; return 0; }
static void plat_audio_write(PlatAudio *a, const short *lr, u32 frames) { (void)a; (void)lr; (void)frames; }
typedef struct { u32 queued_before, sleeps, dropped, waited; u64 wait_ticks, max_sleep_ticks; i64 level; } PlatAudioStat;
static void plat_audio_write2(PlatAudio *a, const short *lr, u32 frames, PlatAudioStat *st) { (void)a; (void)lr; (void)frames; (void)st; }
static void plat_audio_wait(PlatAudio *a, PlatAudioStat *st) { (void)a; st->waited = 1; st->queued_before = 0; st->sleeps = 0; st->dropped = 0; st->wait_ticks = 0; st->max_sleep_ticks = 0; st->level = -1; }
static void plat_audio_close(PlatAudio *a) { (void)a; }
static u32 g_plat_audio_nbuf = 6;
static int plat_audio_thread_prio(int winprio, int mmcss) { (void)winprio; (void)mmcss; return 0; }
static int plat_this_thread_prio(void) { return 0; }
static int plat_mouse(u32 *x, u32 *y) { (void)x; (void)y; return 0; }

/* ---- E5: writable host files and directory queries (save data) ---- */
#include <dirent.h>
static void *hf_open_rw(const char *p, int create, int trunc) {
    FILE *f = 0;
    if (trunc) f = create ? fopen(p, "w+b") : (fopen(p, "rb") ? fopen(p, "w+b") : 0);
    else { f = fopen(p, "r+b"); if (!f && create) f = fopen(p, "w+b"); }
    return f;
}
static u64 hf_write(void *f, const void *b, u64 n) { u64 r = fwrite(b, 1, n, (FILE *)f); fflush((FILE *)f); return r; }
static int plat_is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
static int plat_unlink(const char *p) { return unlink(p); }
static int plat_rmdir(const char *p) { return rmdir(p); }
static int hf_truncate(void *f, i64 len) { fflush((FILE *)f); return ftruncate(fileno((FILE *)f), (off_t)len); }
static void plat_list_dirs(const char *dir, void (*cb)(const char *, void *), void *ctx) {
    DIR *d = opendir(dir); if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) { if (e->d_name[0] == '.') continue; char p[1100]; path_join(p, dir, e->d_name); if (plat_is_dir(p)) cb(e->d_name, ctx); }
    closedir(d);
}
#include <sched.h>
int e3_main(int argc, char **argv);
#ifndef E3_NO_MAIN
int main(int argc, char **argv) { return e3_main(argc, argv); }
#endif
#endif

/* n612 combined candidate: native decal stream-out is OFF with 0x881 and with the page-store switches 0x8e7 / 0x8eb / 0x8ec, so the store arm carries the same graphics configuration as the confirmed play build (decals unconfirmed). */
/* n630 (graphics, 27 Dec): the play switch 0x8e7 draws the decal stream-out draws again (n622 refused them: 5836 in the user's run). */
#define NGF_SO_OFF(v) ((v) == 0x881 || (v) == 0x8eb || (v) == 0x8ec)
