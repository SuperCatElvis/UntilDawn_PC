/* ngf_shader.c - v0.6.0 M-C step C3 (a + b): NGF native SHADERS and PIPELINES. Ours. Development build only.
   Included after ngf_res.c in e3_loader.c. Off unless --ngf-shaders (which implies --ngf-shadow and --ngf-res).

   What it does, at every draw ngf.c records (ngf_shader_draw, one call from ngf_draw):
     a) the program of each stage -> SPIR-V, translated ONCE per variant by gcn2spv NATIVE mode (udr_shaderc_compile: tracing, binding
        plan and the translation all take the program's CODE only; its memory callback refuses every address outside the code, see
        udr_shaderc.c tr_read and the counter udr_shaderc_rd_refused). One translation thread (gcn2spv is not thread-safe; its full
        translation is also serialised against E6's by a lock in gcn2spv.c). Results are kept in memory while a pipeline needs them and
        on disk (Cache\ngf_spirv\<variant>.spv + index.txt carrying the translator version). Failures are counted by reason.
     b) the pipeline key {VS variant, PS program, state} -> a VkPipeline on the NGF device (the one ngf_res.c creates), made by a pool of
        worker threads through udr_pipe_build (a VkPipelineCache persisted to Cache\ngf_vulkan_pipelines.bin with the vendor / device /
        driver / pipeline-cache-UUID header check, udr_pcache_header_ok). Dynamic rendering: the formats are in the pipeline.
   NOT here: executing draws (C5), descriptor resolution (C4), graphics pipeline libraries (C3d), the manifest (C3c).

   Binding rules (NGF_DESIGN.md, ROADMAP_v060.md s0 / s0.7 / s8): this file never reads PM4, never calls into or reads E6 (e6_*, V.,
   vimg_*) and has no register file. The E6 translator modes S1-S3 (scalar evaluation over game memory, the g2s memo keyed by game
   memory) are not used: udr_shaderc_compile calls g2s_translate with G2SIn.native set, which goes straight to the full translation
   (gcn2spv.c g2s_translate_m: "if (in->native) return g2s_translate_full"). The only game memory this file reads: the shader
   program (code + footer, from its code address) and the fetch shader the vertex program calls (its code, from the user-data
   pointer; the generated GCN of generateFetchShader 0x25220 - see NOTES for why this is still code, not metadata). Both are counted.
   Everything else comes from typed API values that ngf.c recorded.

   Descriptor SHAPES (image dimension / number format, buffer data format) select SPIR-V types in native mode. They are descriptor
   CONTENT (T# / V# words) and are not known before descriptor resolution (C4): C3 uses ONE static default shape per binding (policy
   NSH_SHAPE_POLICY, part of every key). The variant is therefore right for programs whose real shapes equal the default; the open
   problem is reported in the metrics (bindings by kind that carried the default shape). */
#ifndef UD_NO_NATIVE
#include "../renderer/udr_shaderc.h"
#include "../renderer/udr_shader_sig.h"

enum { NSH_VER = 5 /* n241: 4 -> 5 - translator defaults changed (PCF weights, run-time compare): every cached SPIR-V / recipe / manifest rebuilt */ /* C4a: 3 -> 4 (cache file: 32 bytes per binding, the binding's origin src / kind / api slot / reg / dwords / table dword / literals are kept). N81: 2 -> 3 (loop guard / control modes; the default back to the pre-N80 form); a non-default
                      --ngf-guard / --ngf-loopctl adds itself to the variant key below, so caches never mix modes */, NSH_SHAPE_POLICY = 1, NSH_PROG_N = 16384, NSH_VAR_N = 32768, NSH_PIPE_N = 32768, NSH_DISK_N = 65536, NSH_JOBQ = 65536,
       NSH_RT_CACHE = 128, NSH_UNS_N = 96, NSH_REASON_N = 48, NSH_FETCH_MAX = 1024, NSH_PS_MAXIN = 32, NSH_MAXB = 64, NSH_THREADS_MAX = 12 };
/* variant states */
enum { NV_NONE, NV_QUEUED, NV_READY, NV_FAILED, NV_ONDISK };
/* pipeline states */
enum { NP_NEW, NP_WAIT_VS, NP_WAIT_PS, NP_QUEUED, NP_BUILDING, NP_READY, NP_FAILED };
/* unsupported-state fields (reported with the raw value) */
enum { UF_STAGES, UF_PRIM, UF_CBMODE, UF_CBROP, UF_BLEND_SRC, UF_BLEND_DST, UF_BLEND_FN, UF_DS_BOUNDS, UF_STENCIL_OP, UF_POLYOFFSET, UF_POLYMODE,
       UF_CULL_BOTH, UF_DBRC_unused, UF_ZINFO, UF_STENCIL_ONLY, UF_RT_FORMAT, UF_RT_MSAA, UF_N };
static const char *const g_nsh_uf_name[UF_N] = {"VGT_SHADER_STAGES_EN (stages)", "primitive type", "CB mode (setCbControl)", "CB raster op", "blend source factor",
    "blend destination factor", "blend combine function", "depth bounds enable (device lacks the feature)", "stencil op", "polygon offset (1 = front values never set, 2 = only the back face is drawn: back values not recorded, 0x1xx = depth format index)", "polygon mode not fill",
    "both faces culled", "(unused)", "depth target Z format", "stencil-only depth target", "render target format", "render target samples"};
/* why a draw has no pipeline (impossible) */
enum { IM_STATE, IM_NOVS, IM_PROG, IM_FETCH, IM_RT, IM_TRANSLATE, IM_PIPELINE, IM_BIND, IM_N };
static const char *const g_nsh_im_name[IM_N] = {"unsupported state", "no vertex shader set", "program code not readable", "fetch shader not readable / not recorded",
    "render target not in the NGF registry", "shader translation failed", "pipeline creation failed", "too many bindings"};

static int ngf_res_rt_cached(u64 base, u32 *fmt, u32 *w, u32 *h, int *msaa);
typedef struct { u64 addr, code_hash, sentinel; u8 *code; u32 code_bytes; int fetch_reg; UdrShaderSig sig; u32 live, chk, rd_trk, rd_seq; } NshProg;   /* chk: the flip (+1) at which the code at addr was last verified */   /* fetch_reg: user SGPR of the fetch pointer, -1 none */
typedef struct {   /* what the translation thread needs; owned by the request */
    u64 var_key; u32 var, prog, stage, fix_z, base, early_z, fetch_bytes, reload; u8 *fetch; void *next;
    u32 ty, ty_nvgpr, ty_vcc, ty_nuser, ty_interp; u8 ty_in_loc[NSH_PS_MAXIN], ty_in_fl[NSH_PS_MAXIN];   /* R1-b: typed stage inputs (ty = 1: filled) */
    u32 shaped, check, nshp; u16 shp_b[NSH_MAXB]; u32 (*shp)[8], (*shpf)[8];   /* C4c: plan binding -> canonical shape words (shp) / full words for the check (shpf) */
    u32 mrt_int;   /* w60_204 (--ngf-mrt-int): PS integer colour targets, 2 bits per target 0-7 (1 uint, 2 sint; G2SIn ps_mrt_int) */
    u32 cs_lds, cs_tidig, cs_tgid, cs_tgsize, cs_thr[3];   /* C5 compute (stage UDRC_CS): typed compute inputs from NgfCs */
    u32 gmode, gnloc, gvpp, gmaxv, gncomp, goprim, gninst, gnparam; u16 gmap[4 + 4 * 32];   /* w60_214 (--ngf-gs): native geometry stage (gcn2spv gsn_mode 1 ES / 2 GS; 0 none); user data at binding base - 1 */
    u32 tflags, tpcb, tpcn, gflags;   /* audit w11: G2SIn tess_flags / tess_pcbase / tess_pcbytes / gsn_flags (0 = unchanged) */
    u32 tmode, tstride, tcp, tocp, tnloc, tmaxl, tminl, tpart, ttopo;   /* w60_190 (--ngf-c5-tess-draw): native tessellation stage (gcn2spv tess_mode 5 LS / 6 HS / 7 DS; 0 none); LS / HS user data at binding base - 1 */
} NshReq;
typedef struct { u8 src, kind, api_slot, reg, dwords, pad; u16 table_dword; u32 lit[2]; } NshOrg;   /* C4a: where a binding's descriptor comes from (UdrPlanBinding: src UDR_SRC_*, kind = the slot / pointer slot kind, api slot, first user SGPR (EUD: 16 + table dword), dwords, table dword (CODE: byte offset from the code start), CODE literals = V# dwords 2 and 3) */
typedef struct { u32 n; u16 b[NSH_MAXB]; u32 w[NSH_MAXB][8]; } NshShw;   /* C4c-2: a shaped variant's canonical shape words (by binding index j; b = plan binding) */
typedef struct { u64 key, whash; void *tmpl; NshShw *shw; u32 state, stage, nwords, nbind, refs, prog; u32 *words; u16 b_binding[NSH_MAXB]; u8 b_type[NSH_MAXB], b_access[NSH_MAXB], on_disk, reason, pad[2]; u64 t_ticks; NshOrg org[NSH_MAXB];
    u8 b_bcls[NSH_MAXB], b_bfl[NSH_MAXB]; u32 b_cext[NSH_MAXB]; u8 b_shm[NSH_MAXB], b_ucl[NSH_MAXB]; } NshVar;   /* b_ucl (N133 dev): the most demanding buffer use: 1 scalar, 2 raw MUBUF, 3 typed MUBUF (FORMAT), 4 MTBUF, 5 vertex fetch, 6 other */   /* b_shm (C4c-4): shape relevance of a buffer binding: 0 full shape (unknown / typed / fetch), 1 no format bits (raw MUBUF + scalar only), 2 none (scalar loads only) */   /* C5 prep (--ngf-buf-meas): buffer class 1 constant-like / 2 bulk / 3 GPU-written (0 unknown: e.g. loaded from disk); fl bits 1 static scalar, 2 dynamic scalar, 4 vector, 8 vertex fetch; cext = bytes the static scalar loads reach */
typedef struct {
    u64 key, vkey, pre_ps_key; u32 state, vs_var, ps_var, ps_prog, flip, pad; UdrPipelineCreate *pc; NshReq *ps_req; UdrPipe *pipe; int vkres; u8 reason, has_ps, shaped, alias; u64 t_ticks;
    UdrPipelineCreate *tpc; u32 base1, lazy;
    UdrPipelineCreate *xpc;   /* C5 (--ngf-c5-frame): a copy of the create info of a compiled pipeline (its bindings / formats, for udr_pipe_register) */   /* C4c-2: tpc = the base pipeline's create info kept for its shaped pipelines; base1 = a shaped pipeline's base (index + 1); alias = same SPIR-V as the base (uses the base's VkPipeline, no compile) */
} NshPipe;
typedef struct { u64 key; u32 bytes; u8 state, reason; u16 pad; } NshDisk;   /* state: 1 ok on disk, 2 failed */
typedef struct { u32 field, value, used, pad; u64 n; } NshUns;
typedef struct { u32 dbrc, dclear, sclear, used; u64 n; } NshExp;   /* explicit depth ops (DB render control clear / copy / resummarize) */
typedef struct { volatile u32 lk; u32 epoch, len, pad; u64 addr, hash; } NshFc;   /* fetch shader cache, by address; valid for one flip */
typedef struct { char txt[96]; u64 n; } NshReason;

static NshProg *g_nsh_prog; static NshVar *g_nsh_var; static NshPipe *g_nsh_pipe; static NshDisk *g_nsh_disk; static u32 *g_nsh_jobq;
static u32 g_nsh_nprog, g_nsh_nvar, g_nsh_npipe, g_nsh_ndisk, g_nsh_jq_h, g_nsh_jq_t;
static u32 *g_nsh_pidx, *g_nsh_vidx, *g_nsh_gidx;
static u64 *g_nsh_gkey; static volatile u32 *g_nsh_gchk;
typedef struct { u64 sentinel; u32 code_bytes, rd_trk, rd_seq, pad[3]; } NshPv;   /* N63: what the per-flip program check reads, one 32-byte record per slot (NshProg is large and cold) */
static NshPv *g_nsh_pv; static volatile u64 g_nsh_rd_full;   /* checks that ran the full readability test */   /* N54: program address per index slot (probe without touching NshProg); flip of the last check per program slot */   /* open-addressing indexes: pipeline key -> slot+1, variant key -> slot+1, program address -> slot+1 */
static u32 g_nsh_wait[NSH_PIPE_N], g_nsh_nwait;
static NshReq *g_nsh_rq_h, *g_nsh_rq_t;
static volatile u32 g_nsh_lk, g_nsh_on_flag; static int g_nsh_on;
static UdrCtx *g_nsh_dev; static void *g_nsh_pcache; static UdrDeviceIds g_nsh_ids;
enum { NSH_PATH = 1300 };
static char g_nsh_seed[NSH_PATH], g_nsh_rc_dir[NSH_PATH]; static u64 g_nsh_seedn[3], g_nsh_rcsave, g_nsh_rcdbg[12]; static int g_nsh_noloc, g_nsh_inv; static u64 g_nsh_locc[10];   /* n278 SHLOC: off switch, counters (0 entries loaded, 1 from (1 cache 2 seed), 2 looked up, 3 found by index, 4 bad / changed, 5 no entry, 6 files opened, 7 bytes read, 8 ms, 9 saved) */   /* n276 SEED (--ngf-prepare-seed DIR, dev, OFF): a manifest + recipe set read when the run's own are missing / rejected (fresh install) */
static char g_nsh_cache[NSH_PATH], g_nsh_dir[NSH_PATH], g_nsh_idx_path[NSH_PATH], g_nsh_pc_path[NSH_PATH];   /* the run's Cache folder (--cache-dir, else the folder of the driver pipeline cache file, else .\Cache) and the files in it */
static int g_nsh_pool_n, g_nsh_idx_dirty, g_nsh_idx_ver_ok = 1;
static volatile int g_nsh_save_req;

/* metrics (atomics where several threads write) */
static u64 g_nsh_draws, g_nsh_d_ready, g_nsh_d_pend_tr, g_nsh_d_pend_pipe, g_nsh_d_imp[IM_N], g_nsh_d_new_pipe, g_nsh_win_draws, g_nsh_win_ready;
static u64 g_nsh_progs_seen, g_nsh_prog_unread, g_nsh_prog_badsig, g_nsh_prog_changed, g_nsh_code_bytes_read, g_nsh_code_held, g_nsh_fetch_n, g_nsh_fetch_bytes, g_nsh_fetch_bad;
static u64 g_nsh_vars_req[2], g_nsh_vars_ok[2], g_nsh_vars_fail[2], g_nsh_hit_mem, g_nsh_hit_disk, g_nsh_hit_dfail, g_nsh_words_freed, g_nsh_words_reload, g_nsh_disk_write_fail, g_nsh_disk_read_bad;
static int g_nsh_pk_lastvk;
static u64 g_nsh_pk_seen, g_nsh_pk_created, g_nsh_pk_failed, g_nsh_pk_over, g_nsh_pk_vkfail[4], g_nsh_pk_cache_saved_bytes, g_nsh_pc_loaded_bytes, g_nsh_pc_saves;
static u64 g_nsh_tt[5];   /* N56: translation thread wall time (QPC ticks): probe / translate / store, stores, translate cycles */
static u64 g_nsh_t_tr, g_nsh_t_tr_max, g_nsh_t_pool, g_nsh_t_pool_max, g_nsh_t_cpu, g_nsh_t_cpu_max, g_nsh_t_frame_tr, g_nsh_t_frame_cpu, g_nsh_t_frame_pool, g_nsh_frame_worst_comp, g_nsh_frame_worst_cpu;
static u64 g_nsh_disk_bytes, g_nsh_flips, g_nsh_lastcsv, g_nsh_shape_bind[8], g_nsh_pc_hdr_bad, g_nsh_idx_loaded, g_nsh_pending_hi;
static u64 g_nsh_rt_miss[8], g_nsh_rt_hit, g_nsh_depth_reg_hit, g_nsh_depth_reg_miss, g_nsh_note_zclip, g_nsh_note_provoking;
static NshUns g_nsh_uns[NSH_UNS_N]; static u64 g_nsh_uns_over;
enum { NSH_EXP_N = 32 };
static NshExp g_nsh_exp[NSH_EXP_N]; static u64 g_nsh_d_explicit, g_nsh_exp_over, g_nsh_db_keys, g_nsh_db_unset, g_nsh_po_keys, g_nsh_po_zmis, g_nsh_fc_hit, g_nsh_fc_miss, g_nsh_fc_inval, g_nsh_prog_chk, g_nsh_cache_hit, g_nsh_cache_miss, g_nsh_last_ready, g_nsh_last_draws, g_nsh_last_imp, g_nsh_last_exp; static u32 g_nsh_db_min = 0x7F800000, g_nsh_db_max;
/* w46_m9_14 (--ngf-ps-helpers N, dev, default 0): the game's pixel-shader wave semantics in NGF's translations (STATUS 50-52, 93; the E6
   work confirmed them as the cause of glowing 32x32 squares, speckle and hair noise). Bit 0: helper invocations start OFF in the
   programs that can observe them (atomic counters, storage / fragment-list writes) - gcn2spv nat_live_exec. Bit 1: conditional branches
   decided per 2x2 quad before implicit-LOD samples - gcn2spv nat_quad_branch (existing, never switched on by NGF). Standard SPIR-V only
   (HelperInvocation built-in, OpGroupNonUniformQuadSwap needs the device's subgroup quad support: see the confirmation line). */
static u32 g_ngf_ps_helpers; static u64 g_nsh_ps_helpers_n; static int g_nsh_ps_helpers_noquad;
static u64 g_nsh_mrt_int_n;   /* w60_204: draw evaluations with an integer colour target (--ngf-mrt-int) */
static NshFc g_nsh_fc[1024];
static NshReason g_nsh_reason[NSH_REASON_N]; static u32 g_nsh_nreason;
static volatile u64 g_nsh_rtc[NSH_RT_CACHE];   /* (base >> 8) | fmt << 40 | (flip & 0xFFFF) << 48: one word, so a reader never sees half an update */

static void nsh_lock(void) { ngf_lock_c(&g_nsh_lk, 0); }   /* N70: contention measured */
static void nsh_unlock(void) { feas_unlock(&g_nsh_lk); }
static float nsh_f(u32 b) { float f; mem_copy(&f, &b, 4); return f; }
static u32 nsh_bits(float f) { u32 b; mem_copy(&b, &f, 4); return b; }
static u64 nsh_ms(u64 ticks) { u64 f = plat_ticks_per_sec() / 1000; return f ? ticks / f : 0; }
static u64 nsh_m(u64 h, u64 v) { h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2); h *= 0xff51afd7ed558ccdull; h ^= h >> 32; return h; }
static u64 nsh_hb(u64 h, const void *p, u64 n) {
    const u8 *b = (const u8 *)p; u64 i = 0;
    for (; i + 8 <= n; i += 8) { u64 v; __builtin_memcpy(&v, b + i, 8); h = nsh_m(h, v); }   /* N48: inline load (mem_copy is a call under -fno-builtin) */
    u64 t = 0; for (u32 k = 0; i < n; i++, k += 8) t |= (u64)b[i] << k;
    return nsh_m(h, t ^ (n << 56));
}
static void nsh_hex16(char *o, u64 v) { for (int i = 15; i >= 0; i--) { o[i] = "0123456789abcdef"[v & 15]; v >>= 4; } o[16] = 0; }
static void nsh_add(u64 *c, u64 v) { __atomic_add_fetch(c, v, __ATOMIC_RELAXED); }
static u32 g_ngf_c5_tsy; static u64 g_w46_tsy_n[8]; static u64 g_w46_zc_n;   /* w46_mc5 --ngf-c5-twinsync (dev, OFF) counters (ngf_c5.c); zclamp pipelines */
static u32 g_ngf_c5_norst; static u64 g_w46nr_n; static u32 g_ngf_c5_vpsnap; static u64 g_w46ps_n[2];   /* w46_mc4 --ngf-c5-vspal-snap */   /* w46_mc2 --ngf-c5-norestart (tentative; defined again below) */
static void nsh_max(u64 *c, u64 v) { u64 o = __atomic_load_n(c, __ATOMIC_RELAXED); while (v > o && !__atomic_compare_exchange_n(c, &o, v, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {} }

/* ---------------------------------------------------------------------------------------------- counters by reason */
static int nsh_uns_slot(u32 field, u32 value) {   /* the slot of "unsupported state (field, value)"; -1 when the table is full. Lock-free when it exists. */
    for (u32 i = 0; i < NSH_UNS_N; i++) { if (!__atomic_load_n(&g_nsh_uns[i].used, __ATOMIC_ACQUIRE)) break; if (g_nsh_uns[i].field == field && g_nsh_uns[i].value == value) return (int)i; }
    nsh_lock();
    for (u32 i = 0; i < NSH_UNS_N; i++) {
        if (g_nsh_uns[i].used) { if (g_nsh_uns[i].field == field && g_nsh_uns[i].value == value) { nsh_unlock(); return (int)i; } continue; }
        g_nsh_uns[i].field = field; g_nsh_uns[i].value = value; __atomic_store_n(&g_nsh_uns[i].used, 1, __ATOMIC_RELEASE); nsh_unlock(); return (int)i;
    }
    nsh_unlock(); return -1;
}
static int nsh_exp_slot(u32 dbrc, u32 dclear, u32 sclear) {
    for (u32 i = 0; i < NSH_EXP_N; i++) { if (!__atomic_load_n(&g_nsh_exp[i].used, __ATOMIC_ACQUIRE)) break; if (g_nsh_exp[i].dbrc == dbrc && g_nsh_exp[i].dclear == dclear && g_nsh_exp[i].sclear == sclear) return (int)i; }
    nsh_lock();
    for (u32 i = 0; i < NSH_EXP_N; i++) {
        if (g_nsh_exp[i].used) { if (g_nsh_exp[i].dbrc == dbrc && g_nsh_exp[i].dclear == dclear && g_nsh_exp[i].sclear == sclear) { nsh_unlock(); return (int)i; } continue; }
        g_nsh_exp[i].dbrc = dbrc; g_nsh_exp[i].dclear = dclear; g_nsh_exp[i].sclear = sclear; __atomic_store_n(&g_nsh_exp[i].used, 1, __ATOMIC_RELEASE); nsh_unlock(); return (int)i;
    }
    nsh_unlock(); return -1;
}
/* a failure message -> a reason slot: the message up to its first number (offsets, addresses are cut), stage prefix (g_nsh_lk held) */
static u32 nsh_reason_id(int stage_failed, const char *msg) {
    static const char *const st[5] = {"", "trace: ", "plan: ", "shape: ", "translate: "};
    char t[96]; u32 k = 0; const char *p = st[stage_failed >= 0 && stage_failed < 5 ? stage_failed : 0];
    while (*p && k < 20) t[k++] = *p++;
    while (*msg && k < sizeof t - 1) { if (*msg == '@' || (msg[0] == ' ' && ((msg[1] >= '0' && msg[1] <= '9') || (msg[1] >= 'a' && msg[1] <= 'f' && msg[2] >= '0' && msg[2] <= '9')))) break; t[k++] = *msg++; }
    while (k && t[k - 1] == ' ') k--;
    t[k] = 0;
    for (u32 i = 0; i < g_nsh_nreason; i++) { int same = 1; for (u32 j = 0; j < sizeof t; j++) { if (g_nsh_reason[i].txt[j] != t[j]) { same = 0; break; } if (!t[j]) break; } if (same) return i; }
    if (g_nsh_nreason >= NSH_REASON_N) return NSH_REASON_N - 1;
    u32 id = g_nsh_nreason++; mem_copy(g_nsh_reason[id].txt, t, k + 1); return id;
}

/* ---------------------------------------------------------------------------------------------- game memory (shader code only) */
static u64 g_nsh_ph[5], g_nsh_rt_look;   /* N45: cycles per full-evaluation phase (decode / programs / fetch / key + find / new key); registry lookups past the cache */
/* N50: CROSS-FLIP result table (global; the per-cb table lives in NgfSt, which the game's per-frame cb init clears). Key = hash of the
   key-field snapshot + draw kind (no flip). A hit is used only after validation of everything the full evaluation reads outside the
   snapshot: the VS / PS program slots (nsh_prog_get, verified once per flip; changed code = a new slot), the fetch shader (pointer +
   content hash of this flip), the registry generations of every bound colour / depth target. Entries: seqlock (odd = being written). */
enum { NSH_XM = 1 << 15 };
typedef struct { volatile u32 seq; u32 cls, pidx1, imp; int slot, fetch_reg; u32 vp, pp; u64 h, fa, fh, rtsig; volatile u32 vep; } NshXm;   /* vep: N54 the flip in which programs + fetch content were last validated (racy, advisory) */
#ifndef NSH_PROF
#define NSH_PROF 0   /* N53: 1 = per-part timers in the cross-flip hit and the program check (N52 profile; they cost ~170 us / flip in ch1) */
#endif
__declspec(dllimport) void *WINAPI CreateSemaphoreA(void *, i32, i32, const char *);
__declspec(dllimport) int WINAPI ReleaseSemaphore(void *, i32, i32 *);
static void *g_nsh_jsem; static void *g_nsh_wth[64];   /* N73 */
static u32 g_nsh_live, g_nsh_spawned, g_nsh_exited;   /* N74 --ngf-pool-exit: workers alive / started / exited when idle (under nsh_lock) */
static WINAPI u32 nsh_pool_thread(void *arg);
static void nsh_pool_spawn_locked(void) {   /* N74: one more worker when the pool is below its limit (nsh_lock held) */
    if (!g_ngf_pool_exit || g_nsh_live >= (u32)g_nsh_pool_n) return;
    void *th = CreateThread(0, 1u << 20, (void *)nsh_pool_thread, (void *)(i64)g_nsh_spawned, 0, 0);
    if (th) { g_nsh_live++; g_nsh_spawned++; CloseHandle(th); }
}
static u64 g_nsh_xp[5], g_nsh_vp[2];
static u64 g_nsh_kc_n, g_nsh_kc_done, g_nsh_kc_bad, g_nsh_kc_ex[8][3], g_nsh_kc_pc[5][2], g_nsh_kc_rc[4][2]; static u32 g_nsh_kc_nex;
static volatile i64 g_nsh_kc_evt;   /* N69: cached answers still to check after an invalidation event */   /* N67 key self-check */   /* N52 profile: cross-flip hit = snapshot + hash / programs / fetch / RT generations / rest; program check = readability / read + hash */
static NshXm *g_nsh_xm; static u64 g_nsh_xm_fast, g_nsh_xm_hit, g_nsh_xm_inval, g_nsh_xm_busy;
static u64 nsh_rtsig(const NgfSt *s) {
    u64 h = 0x5254ull; for (int i = 0; i < 8; i++) if (s->rt[i]) h = nsh_m(h, (u64)ngf_res_bgen(s->rt[i]) << 3 | (u64)i);
    return s->depth ? nsh_m(h, (u64)ngf_res_bgen(s->depth) << 3 | 7u) : h;
}
static u64 g_nsh_memo_hit, g_nsh_cyc[5], g_nsh_cyc_n[5], g_nsh_tsc_per_tick;   /* N44: cycles / draws per path; cycle-counter ticks per QPC tick */   /* N43 iteration 4: draws answered from the command buffer's per-flip result table */
static volatile u64 g_nsh_len_ext, g_nsh_len_noend;   /* N43: programs whose code was extended past the footer length / with no decodable end before the footer */
static int nsh_rd_ok(u64 a, u64 n) { return a > 0x10000 && a < 0x7FFFFFFFFF00ull && (mem_ok(a, n) || plat_readable(a, n)); }
/* the program at addr: its code + footer are read page by page until the footer ("OrbShdr") is complete (as udr_prod.c prog_load, without
   reading past it). 0 = not readable / not a program. */
static int nsh_prog_load(u64 addr, NshProg *p, u64 *bytes_read) {
    u64 cap = 8192, have = 0; u8 *buf = (u8 *)malloc(cap); if (!buf) return 0;
    u64 k = ~0ull;
    while (have < 0x40000) {
        u64 pend = ((addr + have) | 0xFFF) + 1, chunk = pend - (addr + have);
        if (!nsh_rd_ok(addr + have, chunk)) break;
        if (have + chunk > cap) { u8 *nb = (u8 *)realloc(buf, cap * 2 + chunk); if (!nb) { free(buf); return 0; } buf = nb; cap = cap * 2 + chunk; }
        mem_copy(buf + have, (const void *)(addr + have), chunk); have += chunk;
        if (!(g_ngf_progfoot && k != ~0ull))   /* x236_2 (--ngf-progfoot): once found, the program's own footer is never replaced by a later one */
        for (u64 q = (have > chunk + 7 ? (have - chunk - 7) & ~3ull : 0); q + 7 <= have; q += 4)
            if (buf[q] == 'O' && buf[q + 1] == 'r' && buf[q + 2] == 'b' && buf[q + 3] == 'S' && buf[q + 4] == 'h' && buf[q + 5] == 'd' && buf[q + 6] == 'r') { k = q; break; }
        if (k != ~0ull && have >= k + 32) break;
    }
    *bytes_read += have;
    if (k == ~0ull || have < k + 32 || !udr_shader_sig_parse(buf, k + 32, &p->sig) || p->sig.code_bytes > k || !p->sig.code_bytes || (p->sig.code_bytes & 3)) { free(buf); return 0; }
    p->code_bytes = p->sig.code_bytes;
    { u32 ext = g2s_code_extent((const u32 *)buf, (u32)(k / 4));   /* N43: a footer length that stops before code a branch reaches */
      if (ext > p->code_bytes && ext <= k) { p->code_bytes = ext; g_nsh_len_ext++; } else if (!ext) g_nsh_len_noend++; }
    p->code = (u8 *)malloc(p->code_bytes); if (!p->code) { free(buf); return 0; }
    mem_copy(p->code, buf, p->code_bytes); free(buf);
    p->addr = addr; p->code_hash = nsh_hb(0x4e475348ull, p->code, p->code_bytes);
    u32 cp, reg; p->fetch_reg = udr_res_find_fetch_call(p->code, p->code_bytes, &cp, &reg) ? (int)reg : -1;
    return 1;
}
/* cheap check that the code at the address is still the one loaded (the first and last 64 bytes) */
static u64 nsh_sentinel_nc(u64 addr, u32 n);
static volatile u64 g_nsh_rd_skip, g_nsh_rd_host;   /* N53: program checks without a readability test / checks that needed the host test */
static u64 nsh_sentinel(u64 addr, u32 n) {
    u8 t[128]; u32 a = n < 64 ? n : 64, b = n < 64 ? 0 : 64;
    if (!nsh_rd_ok(addr, n)) return 0;
    if (a == 64) __builtin_memcpy(t, (const void *)addr, 64); else mem_copy(t, (const void *)addr, a);
    if (b) __builtin_memcpy(t + a, (const void *)(addr + n - b), 64);   /* N48: inline copies */
    return nsh_hb(0x5345ull, t, a + b) | 1;
}
static u64 nsh_sentinel_nc(u64 addr, u32 n) {
    u8 t[128]; u32 a = n < 64 ? n : 64, b = n < 64 ? 0 : 64;
    if (a == 64) __builtin_memcpy(t, (const void *)addr, 64); else mem_copy(t, (const void *)addr, a);
    if (b) __builtin_memcpy(t + a, (const void *)(addr + n - b), 64);
    return nsh_hb(0x5345ull, t, a + b) | 1;
}
/* program slot for a code address (-1 none; reason counted). Lock-free when the program is known; its code is verified (first / last 64 bytes)
   once per flip (ep = flip + 1), loaded on first sight; code that changed at an address becomes a new slot. */
static int nsh_prog_get(u64 addr, u32 ep) {
    u32 h0 = (u32)((addr >> 4) * 0x9E3779B97F4A7C15ull >> 40) & (NSH_PROG_N - 1), h = h0; int slot = -1, reload = 0;
    for (u32 n = 0; n < NSH_PROG_N; n++, h = (h + 1) & (NSH_PROG_N - 1)) {
        u32 v = __atomic_load_n(&g_nsh_gidx[h], __ATOMIC_ACQUIRE); if (!v) break;
        if (g_nsh_gkey[h] == addr) { slot = (int)(v - 1); break; }
    }
    if (slot >= 0) {
        if (__atomic_load_n(&g_nsh_gchk[slot], __ATOMIC_RELAXED) == ep) return slot;
        /* N53: the readability check is skipped while the program lies in tracked game memory (mem_ok) and the runtime's mapping
           table has not changed since the last check (g_memiv_seq unchanged and even): a mapped range stays readable. */
        u64 v0 = NSH_PROF ? __builtin_ia32_rdtsc() : 0; u32 mseq = __atomic_load_n(&g_memiv_seq, __ATOMIC_ACQUIRE); int rdok;
        NshPv *pv = &g_nsh_pv[slot];
        if (pv->rd_trk && !(mseq & 1) && pv->rd_seq == mseq) rdok = 1;
        else { int trk = mem_ok(addr, pv->code_bytes); rdok = trk || nsh_rd_ok(addr, pv->code_bytes); pv->rd_trk = (u32)trk; pv->rd_seq = mseq; nsh_add(&g_nsh_rd_full, 1); if (!trk) nsh_add(&g_nsh_rd_host, 1); }
        u64 v1 = NSH_PROF ? __builtin_ia32_rdtsc() : 0; if (NSH_PROF) nsh_add(&g_nsh_vp[0], v1 - v0);
        u64 sn = rdok ? nsh_sentinel_nc(addr, pv->code_bytes) : 0; if (NSH_PROF) nsh_add(&g_nsh_vp[1], __builtin_ia32_rdtsc() - v1);
        if (!sn) { nsh_add(&g_nsh_prog_unread, 1); return -1; }
        if (sn == pv->sentinel) { __atomic_store_n(&g_nsh_gchk[slot], ep, __ATOMIC_RELAXED); nsh_add(&g_nsh_prog_chk, 1); return slot; }
        reload = 1;   /* the code at this address changed (streamed out and replaced): a new program */
        if (g_ngf_keycheck) __atomic_store_n(&g_nsh_kc_evt, 4096, __ATOMIC_RELAXED);   /* N69 */
    }
    NshProg np; mem_fill(&np, 0, sizeof np); u64 br = 0;
    if (!nsh_prog_load(addr, &np, &br)) { nsh_add(&g_nsh_prog_unread, 1); nsh_add(&g_nsh_code_bytes_read, br); return -1; }
    np.sentinel = nsh_sentinel(addr, np.code_bytes); np.live = 1; np.chk = ep; np.rd_trk = 0; np.rd_seq = 1;   /* (odd = not yet checked against the table) */
    nsh_add(&g_nsh_code_bytes_read, br);
    nsh_lock();
    h = h0; int hit = -1; u32 hat = ~0u;
    for (u32 n = 0; n < NSH_PROG_N; n++, h = (h + 1) & (NSH_PROG_N - 1)) { u32 v = g_nsh_gidx[h]; if (!v) { if (hat == ~0u) hat = h; break; } if (g_nsh_prog[v - 1].addr == addr) { hit = (int)(v - 1); hat = h; break; } }
    if (hit >= 0 && !reload) { free(np.code); slot = hit; }   /* another thread loaded it first */
    else if (g_nsh_nprog >= NSH_PROG_N - 1 || hat == ~0u) { free(np.code); slot = -1; }
    else if (hit >= 0 && g_nsh_prog[hit].sentinel == np.sentinel) { free(np.code); slot = hit; }   /* another thread already replaced it */
    else {
        slot = (int)g_nsh_nprog++; g_nsh_prog[slot] = np; g_nsh_code_held += np.code_bytes;
        g_nsh_pv[slot].sentinel = np.sentinel; g_nsh_pv[slot].code_bytes = np.code_bytes; g_nsh_pv[slot].rd_trk = 0; g_nsh_pv[slot].rd_seq = 1;   /* N63 */
        if (hit >= 0) g_nsh_prog_changed++; else g_nsh_progs_seen++;
        g_nsh_gchk[slot] = ep; g_nsh_gkey[hat] = addr;   /* N54: before the index entry is published */
        __atomic_store_n(&g_nsh_gidx[hat], (u32)slot + 1, __ATOMIC_RELEASE);   /* (a changed program: the index now points at the new slot; old variants keep theirs) */
    }
    nsh_unlock();
    return slot;
}

/* ---------------------------------------------------------------------------------------------- tables */
static int nsh_idx_find(const u32 *idx, u32 mask, const u64 *keys_base, size_t stride, u64 key, u32 *hslot) {   /* generic probe: key at keys_base + slot * stride */
    u32 h = (u32)(key * 0x9E3779B97F4A7C15ull >> 40) & mask;
    for (u32 n = 0; n <= mask; n++, h = (h + 1) & mask) {
        u32 v = idx[h]; if (!v) { *hslot = h; return -1; }
        if (*(const u64 *)((const u8 *)keys_base + (size_t)(v - 1) * stride) == key) { *hslot = h; return (int)(v - 1); }
    }
    *hslot = ~0u; return -1;
}
static int nsh_var_find(u64 key, u32 *hs) { return nsh_idx_find(g_nsh_vidx, NSH_VAR_N - 1, &g_nsh_var[0].key, sizeof(NshVar), key, hs); }
static int nsh_pipe_find_lf(u64 key) {   /* no lock: a published slot is complete (release store in the inserter); the record's key never changes */
    u32 h = (u32)(key * 0x9E3779B97F4A7C15ull >> 40) & (NSH_PIPE_N - 1);
    for (u32 n = 0; n < NSH_PIPE_N; n++, h = (h + 1) & (NSH_PIPE_N - 1)) {
        u32 v = __atomic_load_n(&g_nsh_pidx[h], __ATOMIC_ACQUIRE); if (!v) return -1;
        if (g_nsh_pipe[v - 1].key == key) return (int)(v - 1);
    }
    return -1;
}
static int nsh_pipe_find(u64 key, u32 *hs) { return nsh_idx_find(g_nsh_pidx, NSH_PIPE_N - 1, &g_nsh_pipe[0].key, sizeof(NshPipe), key, hs); }
static NshDisk *nsh_disk_find(u64 key, int create) {
    u32 h = (u32)(key * 0x9E3779B97F4A7C15ull >> 40) & (NSH_DISK_N - 1);
    for (u32 n = 0; n < NSH_DISK_N; n++, h = (h + 1) & (NSH_DISK_N - 1)) {
        NshDisk *d = &g_nsh_disk[h];
        if (d->state && d->key == key) return d;
        if (!d->state) { if (!create) return 0; d->key = key; g_nsh_ndisk++; return d; }
    }
    return 0;
}
static u32 g_w50_tr;   /* n209 TESSRETRY (ngf_c5.c): n211 - a reload request (words needed: tess / GS pipeline) loads the SPIR-V from disk, not the SP-1 recipe's metadata only */
static void *g_nsh_trev; static u32 g_nsh_trwake; static volatile u64 g_nsh_trwn[3];   /* n208 TRWAKE (--ngf-tr-wake, dev, OFF): [0] wakes signalled [1] idle waits [2] of them ended by a signal */
static void nsh_enqueue(NshReq *r) { r->next = 0; if (g_nsh_rq_t) g_nsh_rq_t->next = r; else g_nsh_rq_h = r; g_nsh_rq_t = r; if (g_nsh_trev) { SetEvent(g_nsh_trev); g_nsh_trwn[0]++; } }   /* n208 TRWAKE: the idle translation thread wakes at once (it drains the whole queue before waiting again, so an auto-reset event loses no request) */
static u64 nsh_pending_count(void) { return g_nsh_rq_h ? 1 : 0; }

/* a variant gets a reference for the pipeline that waits on it (g_nsh_lk held) */
static void nsh_var_unref(u32 v) {
    NshVar *x = &g_nsh_var[v]; if (x->refs) x->refs--;
    if (!x->refs && x->state == NV_READY && x->on_disk && x->words) { free(x->words); x->words = 0; __atomic_store_n(&x->state, NV_ONDISK, __ATOMIC_RELEASE); g_nsh_words_freed++; }
}

/* ---------------------------------------------------------------------------------------------- state decode (typed API values -> Vulkan terms) */
static int nsh_fmt_color_ok(u32 f) {   /* a UdrFormat a colour attachment can be: not depth, not block compressed */
    if (!f || f >= UDR_FMT_COUNT) return 0;
    if (f == UDR_FMT_D16_UNORM || f == UDR_FMT_D32_FLOAT || f == UDR_FMT_D32_FLOAT_S8_UINT || f == UDR_FMT_D16_UNORM_S8_UINT) return 0;
    if ((f >= UDR_FMT_BC1_UNORM && f <= UDR_FMT_BC7_SRGB) || f == UDR_FMT_BC4_SNORM || f == UDR_FMT_BC5_SNORM || f == UDR_FMT_BC6H_SFLOAT) return 0;
    return 1;
}
typedef struct { u32 fix_z, early_z; int slot, explicit_op; u32 imp; } NshDec;
/* The pipeline-state part of UdrPipelineCreate from the draw's typed native state (s->ts, s->sh; R1-a / R1-d: the only decode, no register words).
   0 = ok; else the draw is impossible (imp = IM_*) and the unsupported (field, value) has been counted. */
static int nsh_decode_tx(const NgfSt *s, u8 kind, UdrPipelineCreate *pc, NshDec *dd, int tess);
static int nsh_decode_t(const NgfSt *s, u8 kind, UdrPipelineCreate *pc, NshDec *dd) { return nsh_decode_tx(s, kind, pc, dd, 0); }
/* tess (w60_190, --ngf-c5-tess-draw): the LS / HS / DS stage set and the patch primitive are the caller's (native tessellation) */
static int nsh_decode_tx(const NgfSt *s, u8 kind, UdrPipelineCreate *pc, NshDec *dd, int tess) {
    const NgfTs *t = &s->ts;
    mem_fill(pc, 0, (u64)((const u8 *)&pc->nbind - (const u8 *)pc)); pc->nbind = 0; pc->depth_bias = 0; pc->bias_constant = pc->bias_slope = pc->bias_clamp = 0; mem_fill(dd, 0, sizeof *dd);
    dd->slot = -1;
    #define UNS(f, v) do { dd->slot = nsh_uns_slot((f), (u32)(v)); dd->imp = IM_STATE; return 1; } while (0)
    if (t->stages_bad && !tess) { if (g_ngf_c5_tess) ngf_tess_census(s); UNS(UF_STAGES, t->stages_badv); }
    int dclr = 0;   /* w60_159 (--ngf-c5-clrcol): a DB clear (depth / stencil only) on a draw with a PS and colour targets -> also its colour draw */
    if (t->dop & 0x1F) {
        if (g_ngf_c5_clrcol && g_ngf_c5_frame && s->ps && t->cb_mode == 1 && !(t->dop & 0x1C)) dclr = 1;
        else { dd->explicit_op = 1; dd->slot = nsh_exp_slot(t->dop & 0x1F, t->dclear, t->sclear); return 1; } }
    if (!t->topo_ok && tess != 1) UNS(UF_PRIM, t->topo_badv);   /* (w60_214: tess 2 = a geometry-shader draw: its own topology) */
    pc->topology = t->topo; pc->primitive_restart = (kind != 2 && t->topo_strip) ? 1 : 0;
    if (g_ngf_c5_norst && pc->primitive_restart) { pc->primitive_restart = 0; u64 nn = __atomic_add_fetch(&g_w46nr_n, 1, __ATOMIC_RELAXED); if (nn == 1 || nn == 10 || nn == 100 || nn == 1000 || nn == 10000) { say("  w46 NORESTART USE: strip pipeline states made without restart "); say_dec((i64)nn); say("\n"); } }   /* w46_mc2 (dev, OFF) */
    if (tess == 1) { pc->topology = UDR_TOPO_PATCHES; pc->primitive_restart = 0; }
    if (t->poly_bad) UNS(UF_POLYMODE, t->poly_badv);
    if (t->cull_front && t->cull_back) UNS(UF_CULL_BOTH, 3);
    pc->cull = t->cull_front ? UDR_CULL_FRONT : t->cull_back ? UDR_CULL_BACK : UDR_CULL_NONE;
    pc->front_ccw = t->front_cw ? 0 : 1;
    if (t->provoking_last) nsh_add(&g_nsh_note_provoking, 1);
    if (t->zclip_off) nsh_add(&g_nsh_note_zclip, 1);
    if (g_ngf_c5_zclamp == 2 || (g_ngf_c5_zclamp == 1 && t->zclip_off)) { pc->depth_clamp = 1; u64 zn = __atomic_add_fetch(&g_w46_zc_n, 1, __ATOMIC_RELAXED);   /* w46_mc5: USE line */
        if (zn == 1 || zn == 10 || zn == 100 || zn == 1000 || zn == 10000) { say("  w46 ZCLAMP USE: pipelines made with depth clamp (Z clip disabled) "); say_dec((i64)zn); say("\n"); } }   /* w60_139 (dev, default off): Z clip disabled -> Vulkan depth clamp (as E6 t183); 2 = every pipeline (diagnostic) */
    dd->fix_z = !t->clip_01;
    if (t->cb_bad == 1) UNS(UF_CBMODE, t->cb_badv);
    if (t->cb_bad == 2) UNS(UF_CBROP, t->cb_badv);
    u32 ncol = 0;
    if (t->cb_mode == 1) for (u32 rt = 0; rt < 8; rt++) {
        if (!s->rt[rt] || !t->wmask[rt]) continue;
        u32 fmt = 0, w = 0, h = 0; int msaa = 0;
        if (!ngf_res_rt_cached(s->rt[rt], &fmt, &w, &h, &msaa)) { if (!s->rtfmt[rt]) { nsh_add(&g_nsh_rt_miss[rt], 1); dd->imp = IM_RT; return 1; } msaa = 0; }
        if (s->rtfmt[rt]) fmt = s->rtfmt[rt];   /* w60_135 (C5): the format the game set for this target (the memory may be registered with another) */
        if (!nsh_fmt_color_ok(fmt)) UNS(UF_RT_FORMAT, fmt);
        if (msaa) UNS(UF_RT_MSAA, 2);
        pc->color_format[rt] = fmt;
        UdrBlend bl; mem_fill(&bl, 0, sizeof bl);
        if (t->bl_en[rt]) {
            static const u32 uf[7] = {0, UF_BLEND_SRC, UF_BLEND_SRC, UF_BLEND_DST, UF_BLEND_DST, UF_BLEND_FN, UF_BLEND_FN};
            if (t->bl_bad[rt]) UNS(uf[t->bl_bad[rt] < 7 ? t->bl_bad[rt] : 0], t->bl_badv[rt]);
            bl.enable = 1; bl.src_color = t->bl_sc[rt]; bl.dst_color = t->bl_dc[rt]; bl.src_alpha = t->bl_sa[rt]; bl.dst_alpha = t->bl_da[rt]; bl.op_color = t->bl_oc[rt]; bl.op_alpha = t->bl_oa[rt];
        } else { bl.src_color = UDR_BF_ONE; bl.src_alpha = UDR_BF_ONE; }
        bl.write_mask = t->wmask[rt]; pc->blend[rt] = bl;
        ncol = rt + 1;
    }
    pc->ncolor = ncol;
    if (dclr && !ncol) { dd->explicit_op = 1; dd->slot = nsh_exp_slot(t->dop & 0x1F, t->dclear, t->sclear); return 1; }
    int has_depth = s->depth != 0; u32 dfmt = UDR_FMT_UNDEFINED; int dstencil = 0;
    if (has_depth) {
        if (t->d_kind == NGF_DK_BAD) UNS(UF_ZINFO, t->d_zv);
        if (t->d_kind == NGF_DK_NONE && t->d_stencil && t->st_en) UNS(UF_STENCIL_ONLY, t->d_sv);
        if (t->d_kind == NGF_DK_D16) dfmt = UDR_FMT_D16_UNORM; else if (t->d_kind == NGF_DK_D32S8) { dfmt = UDR_FMT_D32_FLOAT_S8_UINT; dstencil = 1; }
        { u32 f2, w2, h2; int m2; if (dfmt && ngf_res_rt_cached(s->depth, &f2, &w2, &h2, &m2)) nsh_add(&g_nsh_depth_reg_hit, 1); else if (dfmt) nsh_add(&g_nsh_depth_reg_miss, 1); }
    }
    pc->depth_format = dfmt;
    if (dfmt && t->z_bounds) {
        if (!g_nsh_ids.depth_bounds) UNS(UF_DS_BOUNDS, 8);
        pc->depth_bias |= 2; nsh_add(&g_nsh_db_keys, 1);
        if (!s->db_set) nsh_add(&g_nsh_db_unset, 1);
        else { float lo = nsh_f(s->db_min), hi = nsh_f(s->db_max); if (lo < nsh_f(g_nsh_db_min)) g_nsh_db_min = s->db_min; if (hi > nsh_f(g_nsh_db_max)) g_nsh_db_max = s->db_max; }
    }
    if (dfmt && (t->po_front || t->po_back)) {
        int front = t->po_front && !t->cull_front, back = t->po_back && !t->cull_back;
        u32 zd = t->d_kind == NGF_DK_D16 ? NGF_PZ_D16 : NGF_PZ_D32F;
        if (front) {
            if (!s->po_set) UNS(UF_POLYOFFSET, 1);
            u32 zi = s->sh.po_zset ? s->sh.po_zk : zd;   /* R1-b: typed depth format */
            if (zi == NGF_PZ_BAD) UNS(UF_POLYOFFSET, 0x100 | (s->sh.po_zbadv & 0xFF));
            if (s->sh.po_zset && zi != zd) nsh_add(&g_nsh_po_zmis, 1);
            pc->depth_bias |= 1; pc->bias_slope = nsh_f(s->po_scale) / 16.0f; pc->bias_constant = zi == NGF_PZ_D32F ? nsh_f(s->po_off) : nsh_f(s->po_off) / 4.0f; pc->bias_clamp = nsh_f(s->po_clamp);
            nsh_add(&g_nsh_po_keys, 1);
        } else if (back) UNS(UF_POLYOFFSET, 2);
    }
    if (dfmt) { pc->depth_test = t->z_test; pc->depth_write = t->z_write; pc->depth_compare = t->z_cmp; }
    if (dfmt && g_w50_noz && s->ps == g_w50_noz) { pc->depth_test = 0; static int s_said; if (!s_said++) say("  w50 NOZ: diagnostic pipeline without the depth test\n"); }
    if (dstencil && t->st_en) {
        for (int face = 0; face < 2; face++) {
            int f = face && t->st_back;
            if ((t->st_badf >> f) & 1) UNS(UF_STENCIL_OP, t->st_badv);
            UdrStencilFace st; st.fail = t->st_fail[f]; st.depth_fail = t->st_zfail[f]; st.pass = t->st_pass[f]; st.compare = t->st_cmp[f]; st.read_mask = t->st_rmask; st.write_mask = t->st_wmask;
            if (face) pc->stencil_back = st; else pc->stencil_front = st;
        }
        if (!t->st_back) pc->stencil_back = pc->stencil_front;
        pc->stencil_test = 1;
    }
    if (dclr) { pc->depth_test = 0; pc->depth_write = 0; pc->stencil_test = 0; }   /* w60_159: the colour half; the depth / stencil clear is its own record */
    pc->push_bytes = 128;
    #undef UNS
    return 0;
}
/* R1-b: typed variant keys (typed stage state only; no register words). */
static u64 nsh_ty_vsig(const NgfSh *h) { return nsh_m(0x54595653ull, (u64)h->vs_nvgpr | (u64)h->vs_vcc << 16 | (u64)h->vs_nuser << 24); }
static u64 nsh_ty_pre(const NgfSh *h, u64 base, u64 code_hash, u32 early) {
    u64 x = nsh_m(nsh_m(nsh_m(base ^ 0x5053, code_hash), nsh_m(0x54595053ull, (u64)h->ps_nvgpr | (u64)h->ps_nuser << 24)), nsh_m((u64)h->ps_interp, early));
    u32 n = h->psin_n > NSH_PS_MAXIN ? NSH_PS_MAXIN : h->psin_n; x = nsh_m(x, n); x = nsh_hb(x, h->psin_loc, n); x = nsh_hb(x, h->psin_fl, n);
    if (h->ps_cbsl) x = nsh_m(x, 0x4342534Cull | (u64)h->ps_cbsl << 32);   /* n635: a variant of its own */
    return nsh_m(x, NSH_SHAPE_POLICY | 0x5701);
}
static void nsh_req_ty(NshReq *q, const NgfSh *h, u32 stage) {   /* R1-b: the typed stage inputs of a translation request */
    q->ty = 1;
    if (stage == UDRC_VS) { q->ty_nvgpr = h->vs_nvgpr; q->ty_vcc = h->vs_vcc; q->ty_nuser = h->vs_nuser; }
    else { q->ty_nvgpr = h->ps_nvgpr; q->ty_vcc = 0; q->ty_nuser = h->ps_nuser; q->ty_interp = h->ps_interp;
        for (u32 i = 0; i < NSH_PS_MAXIN; i++) { q->ty_in_loc[i] = i < h->psin_n ? h->psin_loc[i] : 0; q->ty_in_fl[i] = i < h->psin_n ? h->psin_fl[i] : 0; } }
}
static void nsh_in_ty(UdrShadercIn *in, const NshReq *r) {   /* typed translator input: the register words are left 0 */
    in->ty = 1;   /* (the caller zeroed *in: the translator's register inputs stay 0) */
    in->ty_nvgpr = r->ty_nvgpr; in->ty_vcc = r->ty_vcc; in->ty_nuser = r->ty_nuser; in->ty_interp = r->ty_interp;
    if (r->stage == UDRC_CS) { in->ty_cs_lds_dw = r->cs_lds; in->ty_cs_tidig = r->cs_tidig; in->ty_cs_tgid = r->cs_tgid; in->ty_cs_tgsize = r->cs_tgsize; for (int k = 0; k < 3; k++) in->cs_threads[k] = r->cs_thr[k]; }   /* C5 compute: typed; the local size is native metadata */
    for (int k = 0; k < 32; k++) { in->ty_in_loc[k] = k < NSH_PS_MAXIN ? r->ty_in_loc[k] : 0; in->ty_in_fl[k] = k < NSH_PS_MAXIN ? r->ty_in_fl[k] : 0; }
    if (r->stage == UDRC_PS) for (int k = 0; k < 8; k++) in->ps_mrt_int[k] = (unsigned char)((r->mrt_int >> (2 * k)) & 3);   /* w60_204 */
}
/* ---------------------------------------------------------------------------------------------- disk cache */
typedef struct { u32 magic, ver, stage, nbind, nwords, pad; u64 sum; } NshFileHdr;   /* then nbind * {u32 binding, type, access, src | kind << 8 | reg << 16 | dwords << 24, api_slot | table_dword << 16, lit0, lit1, 0} (32 bytes; C4a, format version 4) then the words; sum = hash of all of that (N58) */
enum { NSH_MAGIC = 0x3253474E };   /* N58: format 2 (payload checksum); format-1 files fail the magic test and are re-translated */
static u64 g_nsh_disk_sum_bad;   /* files rejected by the checksum (corrupted / truncated content) */
static void nsh_path(char *o, u64 key) { char h[20]; nsh_hex16(h, key); u32 k = 0; const char *d = g_nsh_dir; while (*d) o[k++] = *d++; o[k++] = '/'; for (int i = 0; i < 16; i++) o[k++] = h[i]; o[k++] = '.'; o[k++] = 's'; o[k++] = 'p'; o[k++] = 'v'; o[k] = 0; }
static u64 g_nsh_wr_short;   /* N58: writes not published because the file came out short */
static int nsh_file_write2(const char *path, const void *a, u64 na, const void *b, u64 nb) {
    char tmp[NSH_PATH + 8]; u32 k = 0; const char *p = path; while (*p && k < NSH_PATH) tmp[k++] = *p++; tmp[k++] = '.'; tmp[k++] = 't'; tmp[k++] = 'm'; tmp[k++] = 'p'; tmp[k] = 0;
    void *f = plat_open_write(tmp); if (!f) return 0;
    plat_write_bin(f, a, na); if (nb) plat_write_bin(f, b, nb); plat_close(f);
    /* N58: publish only a complete file (plat_write_bin reports nothing: a short write, e.g. a full disk, must not replace the target) */
    if (plat_file_size(tmp) != na + nb) { plat_unlink(tmp); nsh_add(&g_nsh_wr_short, 1); return 0; }
    return plat_replace_file(tmp, path);
}

/* ---------------------------------------------------------------------------------------------- SP-1 pack store (--ngf-pack, dev, default off)
   Cache\ngf_pack.bin: append-only blobs {magic, raw bytes, stored bytes, varint bytes, content hash, checksum} + data compressed
   with NGF's own ngf_lz.h (varint word pre-pass + LZ77). One blob per DISTINCT content (the whole cache record: header,
   bindings, SPIR-V); identical records are stored once. Cache\ngf_pack.jnl: {header} then one checksummed entry per variant key
   -> blob. Loading stops at the first bad / torn entry and cuts the journal there; a blob is checked (size, checksum, exact
   decode) at every read; anything rejected is translated again. The legacy per-file folder is still read (fallback). */
#include "ngf_lz.h"
typedef struct { u32 magic, raw, comp, vbytes; u64 chash, csum; } NshPkB;
typedef struct { u64 vkey, chash, off; u32 raw, comp, vbytes, flags; u64 esum; } NshPkJ;
typedef struct { u64 key, chash, off; u32 raw, comp, vbytes, pad; } NshPkE;
typedef struct { u64 internal, internal_hi; u32 off, off_hi; void *ev; } NshOv;
enum { NSH_PKB_MAGIC = 0x424B504E, NSH_PKJ_MAGIC = 0x4A4B504E, NSH_PK_N = 1 << 17 };
static NshPkE *g_nsh_pkv, *g_nsh_pkc; static void *g_nsh_pk_wh, *g_nsh_pk_jh, *g_nsh_pk_rh; static u64 g_nsh_pk_end;
static char g_nsh_pk_path[NSH_PATH], g_nsh_pkj_path[NSH_PATH];
static u64 g_nsh_pkn[16];   /* 0 journal entries loaded, 1 journal cut (torn / bad), 2 blobs written, 3 dedupe entries, 4 raw bytes stored, 5 pack bytes written, 6 reads, 7 read rejected, 8 read ticks, 9 decode ticks, 10 legacy file reads, 11 write failures, 12 entries dropped (blob past the end), 13 journal reset (version), 14 entries total, 15 pack bytes */
static u32 g_nsh_pk_tab[1 << NGF_LZ_HBITS];   /* compressor scratch (the writer thread only) */
static NshPkE *nsh_pk_slot(NshPkE *t, u64 k, int create) {
    u32 h = (u32)(k * 0x9E3779B97F4A7C15ull >> 40) & (NSH_PK_N - 1);
    for (u32 n = 0; n < NSH_PK_N; n++, h = (h + 1) & (NSH_PK_N - 1)) { NshPkE *e = &t[h]; if (e->key == k) return e; if (!e->key) { if (!create) return 0; e->key = k; return e; } }
    return 0;
}
static int nsh_pk_write_at(void *h, u64 off, const void *p, u64 n) {
    i64 np; if (!SetFilePointerEx(h, (i64)off, &np, 0)) return 0;
    const u8 *b = (const u8 *)p; while (n) { u32 c = (u32)(n > 0x40000000 ? 0x40000000 : n), w = 0; if (!WriteFile(h, b, c, &w, 0) || w != c) return 0; b += c; n -= c; }
    return 1;
}
static int nsh_pk_read_at(u64 off, void *p, u32 n) {
    NshOv ov; mem_fill(&ov, 0, sizeof ov); ov.off = (u32)off; ov.off_hi = (u32)(off >> 32); u32 got = 0;
    return ReadFile(g_nsh_pk_rh, p, n, &got, &ov) && got == n;
}
static void nsh_pack_open(void) {
    Sb a = {g_nsh_pk_path, 0, NSH_PATH}; sb_s(&a, g_nsh_cache); sb_s(&a, "/ngf_pack.bin"); g_nsh_pk_path[a.n] = 0;
    Sb b = {g_nsh_pkj_path, 0, NSH_PATH}; sb_s(&b, g_nsh_cache); sb_s(&b, "/ngf_pack.jnl"); g_nsh_pkj_path[b.n] = 0;
    g_nsh_pkv = (NshPkE *)calloc(NSH_PK_N, sizeof(NshPkE)); g_nsh_pkc = (NshPkE *)calloc(NSH_PK_N, sizeof(NshPkE));
    if (!g_nsh_pkv || !g_nsh_pkc) { g_nsh_pack = 0; return; }
    u32 jh[4] = {NSH_PKJ_MAGIC, 1, NSH_VER, NSH_SHAPE_POLICY};
    u64 jn = 0, jvalid = 0; u8 *j = (u8 *)plat_read_file(g_nsh_pkj_path, &jn); int reset = 0;
    int hok = j && jn >= 16; for (int q = 0; hok && q < 4; q++) if (((const u32 *)j)[q] != jh[q]) hok = 0; if (hok) jvalid = 16; else if (j && jn) reset = 1;
    g_nsh_pk_wh = lp_CreateFile(g_nsh_pk_path, 0xC0000000u, 3, reset ? 2 : 4, 0x80); if (g_nsh_pk_wh == (void *)-1) g_nsh_pk_wh = 0;   /* CREATE_ALWAYS on a version change, else OPEN_ALWAYS */
    g_nsh_pk_jh = lp_CreateFile(g_nsh_pkj_path, 0xC0000000u, 3, reset ? 2 : 4, 0x80); if (g_nsh_pk_jh == (void *)-1) g_nsh_pk_jh = 0;
    g_nsh_pk_rh = lp_CreateFile(g_nsh_pk_path, 0x80000000u, 3, 3, 0x80); if (g_nsh_pk_rh == (void *)-1) g_nsh_pk_rh = 0;
    if (!g_nsh_pk_wh || !g_nsh_pk_jh || !g_nsh_pk_rh) { say("  NGF pack: cannot open the pack files - off\n"); g_nsh_pack = 0; if (j) plat_free_pages(j); return; }
    if (reset) g_nsh_pkn[13]++;
    i64 psz = 0; GetFileSizeEx(g_nsh_pk_wh, &psz); g_nsh_pk_end = (u64)psz;
    if (jvalid) {
        const NshPkJ *e = (const NshPkJ *)(j + 16); u64 ne = (jn - 16) / sizeof(NshPkJ);
        for (u64 i = 0; i < ne; i++, jvalid += sizeof(NshPkJ)) {
            if (nsh_hb(0x4A4E4Cull, &e[i], sizeof(NshPkJ) - 8) != e[i].esum) break;
            if (e[i].off + sizeof(NshPkB) + e[i].comp > g_nsh_pk_end) { g_nsh_pkn[12]++; continue; }
            NshPkE *v = nsh_pk_slot(g_nsh_pkv, e[i].vkey, 1), *c = nsh_pk_slot(g_nsh_pkc, e[i].chash, 1); if (!v || !c) break;
            v->chash = e[i].chash; v->off = e[i].off; v->raw = e[i].raw; v->comp = e[i].comp; v->vbytes = e[i].vbytes;
            if (!c->raw) { c->off = e[i].off; c->raw = e[i].raw; c->comp = e[i].comp; c->vbytes = e[i].vbytes; }
            NshDisk *d = nsh_disk_find(e[i].vkey, 1); if (d) { if (d->state != 1) g_nsh_disk_bytes += e[i].raw; d->state = 1; d->bytes = e[i].raw; }
            g_nsh_pkn[0]++;
        }
        if (jvalid < jn) g_nsh_pkn[1]++;
    } else jvalid = 0;
    if (!jvalid) { if (!nsh_pk_write_at(g_nsh_pk_jh, 0, jh, 16)) g_nsh_pkn[11]++; jvalid = 16; }
    { i64 np; SetFilePointerEx(g_nsh_pk_jh, (i64)jvalid, &np, 0); SetEndOfFile(g_nsh_pk_jh); }   /* cut a torn tail: the next entry follows the last good one */
    g_nsh_pkn[14] = g_nsh_pkn[0];
    if (j) plat_free_pages(j);
}
static u64 g_nsh_pkj_end;
static int nsh_pack_put(u64 vkey, const u8 *buf, u64 total) {   /* the writer thread only */
    u64 ch = nsh_hb(0x43484153ull, buf, total) | 1;
    nsh_lock(); NshPkE *c = nsh_pk_slot(g_nsh_pkc, ch, 0); NshPkE hit; int dup = c && c->raw == total; if (dup) hit = *c; nsh_unlock();
    if (!dup) {
        u64 vb = 0; u8 *v = 0; const u8 *src = buf; u64 sn = total;
        if (!(total & 3)) { v = (u8 *)malloc(5 * (total >> 2) + 8); if (v) { vb = ngf_vw_enc((const unsigned *)buf, total >> 2, v); src = v; sn = vb; } }
        u8 *o = (u8 *)malloc(sizeof(NshPkB) + ngf_lz_bound(sn)); if (!o) { free(v); nsh_add(&g_nsh_pkn[11], 1); return 0; }
        u64 z = ngf_lz_compress(src, sn, o + sizeof(NshPkB), g_nsh_pk_tab); free(v);
        NshPkB *bh = (NshPkB *)o; bh->magic = NSH_PKB_MAGIC; bh->raw = (u32)total; bh->comp = (u32)z; bh->vbytes = (u32)vb; bh->chash = ch; bh->csum = nsh_hb(0x504B42ull, o + sizeof(NshPkB), z);
        u64 off = g_nsh_pk_end; int ok = nsh_pk_write_at(g_nsh_pk_wh, off, o, sizeof(NshPkB) + z); free(o);
        if (!ok) { nsh_add(&g_nsh_pkn[11], 1); return 0; }
        g_nsh_pk_end += sizeof(NshPkB) + z; nsh_add(&g_nsh_pkn[2], 1); nsh_add(&g_nsh_pkn[4], total); nsh_add(&g_nsh_pkn[5], sizeof(NshPkB) + z);
        hit.key = ch; hit.chash = ch; hit.off = off; hit.raw = (u32)total; hit.comp = (u32)z; hit.vbytes = (u32)vb;
    } else nsh_add(&g_nsh_pkn[3], 1);
    NshPkJ e; mem_fill(&e, 0, sizeof e); e.vkey = vkey; e.chash = ch; e.off = hit.off; e.raw = hit.raw; e.comp = hit.comp; e.vbytes = hit.vbytes; e.esum = nsh_hb(0x4A4E4Cull, &e, sizeof e - 8);
    if (!g_nsh_pkj_end) { i64 np = 0; SetFilePointerEx(g_nsh_pk_jh, 0, &np, 2); g_nsh_pkj_end = (u64)np; }
    if (!nsh_pk_write_at(g_nsh_pk_jh, g_nsh_pkj_end, &e, sizeof e)) { nsh_add(&g_nsh_pkn[11], 1); return 0; }
    g_nsh_pkj_end += sizeof e;
    nsh_lock();
    if (!dup) { NshPkE *c2 = nsh_pk_slot(g_nsh_pkc, ch, 1); if (c2) { u64 k = c2->key; *c2 = hit; c2->key = k; } }
    NshPkE *v2 = nsh_pk_slot(g_nsh_pkv, vkey, 1); if (v2) { v2->chash = ch; v2->off = hit.off; v2->raw = hit.raw; v2->comp = hit.comp; v2->vbytes = hit.vbytes; }
    g_nsh_pkn[14]++;
    nsh_unlock();
    return 1;
}
static u8 *nsh_pack_get(u64 vkey, u64 *n) {   /* any thread; malloc'd record, 0 = not in the pack / rejected */
    nsh_lock(); NshPkE *v = g_nsh_pkv ? nsh_pk_slot(g_nsh_pkv, vkey, 0) : 0; NshPkE e; int have = v && v->raw; if (have) e = *v; nsh_unlock();
    if (!have) return 0;
    u64 t0 = plat_ticks(); u8 *cb = (u8 *)malloc(sizeof(NshPkB) + e.comp); if (!cb) return 0;
    int ok = nsh_pk_read_at(e.off, cb, (u32)(sizeof(NshPkB) + e.comp)); u64 t1 = plat_ticks(); nsh_add(&g_nsh_pkn[8], t1 - t0); nsh_add(&g_nsh_pkn[6], 1);
    const NshPkB *bh = (const NshPkB *)cb; u8 *out = 0;
    if (ok && bh->magic == NSH_PKB_MAGIC && bh->raw == e.raw && bh->comp == e.comp && bh->vbytes == e.vbytes && bh->chash == e.chash && nsh_hb(0x504B42ull, cb + sizeof(NshPkB), e.comp) == bh->csum) {
        out = (u8 *)malloc((u64)e.raw + 8);
        if (out && e.vbytes) { u8 *vv = (u8 *)malloc((u64)e.vbytes + 8);
            if (!vv || ngf_lz_decompress(cb + sizeof(NshPkB), e.comp, vv, e.vbytes) != e.vbytes || ngf_vw_dec(vv, e.vbytes, (unsigned *)out, e.raw >> 2) != (e.raw >> 2)) { free(out); out = 0; }
            free(vv); }
        else if (out && ngf_lz_decompress(cb + sizeof(NshPkB), e.comp, out, e.raw) != e.raw) { free(out); out = 0; }
        if (out && (nsh_hb(0x43484153ull, out, e.raw) | 1) != e.chash) { free(out); out = 0; }   /* the decoded record is exactly the stored content */
    }
    free(cb); nsh_add(&g_nsh_pkn[9], plat_ticks() - t1);
    if (!out) { nsh_add(&g_nsh_pkn[7], 1); return 0; }
    *n = e.raw; return out;
}
/* load a variant from disk into x (translation thread; no lock held). 1 = ok. */
static int nsh_disk_load(u64 key, u32 stage, NshVar *out_meta, u32 **words) {
    char path[NSH_PATH + 24]; nsh_path(path, key);
    u64 n = 0; u8 *f = g_nsh_pack ? nsh_pack_get(key, &n) : 0; int fromp = f != 0;   /* SP-1: the pack first, then the legacy file */
    if (!f) { f = (u8 *)plat_read_file(path, &n); if (!f) return 0; if (g_nsh_pack) nsh_add(&g_nsh_pkn[10], 1); }
    int ok = 0; const NshFileHdr *h = (const NshFileHdr *)f;
    if (n >= sizeof *h && h->magic == NSH_MAGIC && h->ver == NSH_VER && h->stage == stage && h->nbind <= NSH_MAXB && h->nwords >= 5 && sizeof *h + 32ull * h->nbind + 4ull * h->nwords == n) {
        const u32 *bd = (const u32 *)(f + sizeof *h), *w = bd + 8 * h->nbind;
        int sum_ok = nsh_hb(0x53554dull, f + sizeof *h, n - sizeof *h) == h->sum;   /* N58: exact size + payload checksum */
        if (!sum_ok) nsh_add(&g_nsh_disk_sum_bad, 1);
        if (sum_ok && w[0] == 0x07230203) {
            u32 *cp = (u32 *)malloc(4ull * h->nwords);
            if (cp) { mem_copy(cp, w, 4ull * h->nwords); *words = cp; out_meta->nwords = h->nwords; out_meta->nbind = h->nbind;
                for (u32 j = 0; j < h->nbind; j++) { const u32 *q = bd + 8 * j; out_meta->b_binding[j] = (u16)q[0]; out_meta->b_type[j] = (u8)q[1]; out_meta->b_access[j] = (u8)q[2];
                    NshOrg *o = &out_meta->org[j]; o->src = (u8)q[3]; o->kind = (u8)(q[3] >> 8); o->reg = (u8)(q[3] >> 16); o->dwords = (u8)(q[3] >> 24); o->api_slot = (u8)q[4]; o->table_dword = (u16)(q[4] >> 16); o->lit[0] = q[5]; o->lit[1] = q[6]; out_meta->b_shm[j] = (q[7] >> 24) == 0x5D ? (u8)(q[7] & 3) : 0; }
                ok = 1; }
        }
    }
    if (fromp) free(f); else plat_free_pages(f);
    if (!ok) nsh_add(&g_nsh_disk_read_bad, 1);
    return ok;
}
static u64 g_nsh_idx_bad;   /* N58: index files ignored (no END line or checksum mismatch: interrupted / corrupted) */
static void nsh_index_load(void) {
    u64 n = 0; char *t = (char *)plat_read_file(g_nsh_idx_path, &n); if (!t) return;
    {   /* N58: verify the closing "END <hash>" line; without it nothing in the index is trusted (files are still found by name) */
        u64 m = n; if (m && t[m - 1] == '\n') m--; if (m && t[m - 1] == '\r') m--;
        u64 ls = m; while (ls && t[ls - 1] != '\n') ls--;
        int good = m - ls == 20 && t[ls] == 'E' && t[ls + 1] == 'N' && t[ls + 2] == 'D' && t[ls + 3] == ' ';
        if (good) { u64 v = 0; for (int k = 0; k < 16; k++) { char ch = t[ls + 4 + k]; int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1; if (d < 0) { good = 0; break; } v = v << 4 | (u64)d; }
                    if (good && nsh_hb(0x494458ull, t, ls) != v) good = 0; }
        if (!good) { g_nsh_idx_bad++; plat_free_pages(t); return; }
        n = ls;   /* parse only the verified part */
    }
    u64 i = 0; int first = 1;
    while (i < n) {
        u64 e = i; while (e < n && t[e] != '\n') e++;
        char *l = t + i; u64 len = e - i; if (len && l[len - 1] == '\r') len--;
        if (first) { first = 0;   /* "NGFSPV <file format> <translator version> <shape policy>" */
            u32 a = 0, b = 0, c = 0, fld = 0; for (u64 k = 6; k < len; k++) { if (l[k] == ' ') { fld++; continue; } if (l[k] < '0' || l[k] > '9') continue; u32 *q = fld == 1 ? &a : fld == 2 ? &b : &c; *q = *q * 10 + (u32)(l[k] - '0'); }
            if (len < 6 || l[0] != 'N' || a != 1 || b != NSH_VER || c != NSH_SHAPE_POLICY) { g_nsh_idx_ver_ok = 0; plat_free_pages(t); return; }
        } else if (len >= 20 && (l[0] == 'O' || l[0] == 'F') && l[1] == ' ') {
            u64 key = 0; for (int k = 0; k < 16; k++) { char ch = l[2 + k]; key = key << 4 | (u64)(ch >= 'a' ? ch - 'a' + 10 : ch - '0'); }
            u32 bytes = 0; u64 q = 19; while (q < len && l[q] >= '0' && l[q] <= '9') { bytes = bytes * 10 + (u32)(l[q] - '0'); q++; }
            NshDisk *d = nsh_disk_find(key, 1);
            if (d) {
                d->state = l[0] == 'O' ? 1 : 2; d->bytes = bytes;
                if (l[0] == 'F') { while (q < len && l[q] == ' ') q++; char msg[96]; u32 m = 0; while (q < len && m < 95) msg[m++] = l[q++]; msg[m] = 0; d->reason = (u8)nsh_reason_id(0, msg); }
                else g_nsh_disk_bytes += bytes;
                g_nsh_idx_loaded++;
            }
        }
        i = e + 1;
    }
    plat_free_pages(t);
}
static void nsh_index_save(void) {   /* temp + rename; the index only lists what is on disk and the failures (the files are named by their key) */
    nsh_lock(); if (!g_nsh_idx_dirty) { nsh_unlock(); return; } g_nsh_idx_dirty = 0;
    u64 cap = 256 + (u64)g_nsh_ndisk * 140; char *b = (char *)malloc(cap); if (!b) { nsh_unlock(); return; }
    u64 k = 0; const char *hd = "NGFSPV 1 "; while (*hd) b[k++] = *hd++;
    { char t[24]; fmt_dec(t, NSH_VER); for (char *p = t; *p; p++) b[k++] = *p; b[k++] = ' '; fmt_dec(t, NSH_SHAPE_POLICY); for (char *p = t; *p; p++) b[k++] = *p; b[k++] = '\n'; }
    for (u32 i = 0; i < NSH_DISK_N && k + 160 < cap; i++) { NshDisk *d = &g_nsh_disk[i]; if (!d->state) continue;
        b[k++] = d->state == 1 ? 'O' : 'F'; b[k++] = ' '; nsh_hex16(b + k, d->key); k += 16; b[k++] = ' ';
        char t[24]; fmt_dec(t, d->bytes); for (char *p = t; *p; p++) b[k++] = *p;
        if (d->state == 2) { b[k++] = ' '; const char *m = g_nsh_reason[d->reason < NSH_REASON_N ? d->reason : 0].txt; while (*m && k + 4 < cap) b[k++] = *m++; }
        b[k++] = '\n'; }
    nsh_unlock();
    { u64 hs = nsh_hb(0x494458ull, b, k); const char *e = "END "; while (*e) b[k++] = *e++; nsh_hex16(b + k, hs); k += 16; b[k++] = '\n'; }   /* N58 */
    nsh_file_write2(g_nsh_idx_path, b, k, 0, 0); free(b);
}

/* ---------------------------------------------------------------------------------------------- VkPipelineCache on disk (header check: udr, w41_p0 P0) */
static int nsh_pc_header_ok(const void *data, u64 n, const UdrDeviceIds *id) { (void)id; return udr_pcache_header_ok(g_nsh_dev, data, n); }   /* id = udr_device_ids(g_nsh_dev) */
enum { NSH_PC_MAGIC = 0x4350474E };   /* "NGPC" (N60) */
static u64 g_nsh_pc_wrap_bad;   /* driver pipeline-cache files rejected by the NGF wrapper (old format / damaged) */
void udr_set_ir_pcache(UdrCtx *c, void *pc);   /* udr_vk.c (n652) */
static u64 g_nsh_pc_last_n; static volatile u32 g_nsh_pc_busy;
static void nsh_pc_save(void) {
    if (!g_nsh_pcache || !g_nsh_dev) return;
    while (__atomic_exchange_n(&g_nsh_pc_busy, 1, __ATOMIC_ACQUIRE)) plat_sleep_ms(5);   /* the periodic save and the exit save share the temp file */
    u64 n = udr_pcache_data(g_nsh_dev, g_nsh_pcache, 0, 0); if (!n) { __atomic_store_n(&g_nsh_pc_busy, 0, __ATOMIC_RELEASE); return; }
    void *b = malloc(n); if (!b) { __atomic_store_n(&g_nsh_pc_busy, 0, __ATOMIC_RELEASE); return; }
    u64 got = udr_pcache_data(g_nsh_dev, g_nsh_pcache, b, n);
    /* N60: NGF wrapper {magic, version, size, checksum} before the driver's blob, so a damaged file is rejected before the driver sees it */
    u64 hw[3]; hw[0] = (u64)NSH_PC_MAGIC | (u64)1 << 32; hw[1] = got; hw[2] = nsh_hb(0x5043ull, b, got);
    if (got >= 32 && nsh_file_write2(g_nsh_pc_path, hw, sizeof hw, b, got)) { g_nsh_pk_cache_saved_bytes = got; g_nsh_pc_saves++; g_nsh_pc_last_n = got; }
    free(b); __atomic_store_n(&g_nsh_pc_busy, 0, __ATOMIC_RELEASE);
}

/* ---------------------------------------------------------------------------------------------- SP-1 shader & pipeline preparation (--ngf-prepare, dev, default off; NGF_C3_SHADERPREP.md s9)
   Manifest (Cache\ngf_manifest.bin): one record per pipeline NGF compiled - pipeline key, stage variant keys (and the base's for a
   shaped pipeline), the full native create info. Hashes and native state only, no game bytes. At start-up every record is
   prepared: the variants' binding metadata is loaded (kept resident: no SPIR-V re-read in gameplay), the pipelines are built on
   workers and KEPT; at gameplay the pipeline worker takes the prepared VkPipeline instead of compiling. New pipelines are added to
   the manifest. Never a different shader: the keys are the same keys the runtime computes. */
typedef struct { u64 pkey, vs, ps, bvs, bps; u32 has_ps, pad; UdrPipelineCreate pc; } NshMf;
typedef struct { u32 magic, ver, nsh_ver, policy, rec_bytes, n; u64 sum; } NshMfHdr;
enum { NSH_MF_MAGIC = 0x464D474E, NSH_MF_SET = 1 << 16, NSH_PP_N = 1 << 16, NSH_RV_N = 1 << 17 };
typedef struct { u64 key; UdrPipe *pipe; u32 state, pad; } NshPp;   /* state 1 prepared, 2 taken by gameplay, 3 failed / missing variant */
typedef struct { u64 key; NshVar *m; u32 idx, pad; } NshRv;
static NshMf *g_nsh_mf; static u32 g_nsh_mf_n, g_nsh_mf_cap, g_nsh_mf_n0; static u64 *g_nsh_mf_set; static int g_nsh_mf_dirty; static char g_nsh_mf_path[NSH_PATH];
static NshPp *g_nsh_pp; static NshRv *g_nsh_rv;
typedef struct { u64 key; u32 slot, pad; } NshPpx;   /* N137: content key -> prepared slot */
static NshPpx *g_nsh_ppx; static u64 g_nsh_ppk[3];
/* SP-1 dev: why a pipeline compiled at run time was not prepared. VS [0 variant in the manifest, 1 new variant of a manifest base
   (new descriptor shape of a known shader), 2 new variant, base new or unshaped]; PS [3, 4, 5 the same, 6 no PS]; 7 both
   variants known (new combination / create info); 8 its base pipeline was in the manifest */
static u64 g_nsh_rtm[9];   /* [0 prepared taken by content key (pipeline key differed), 1 content keys indexed, 2 index full] */
static u64 nsh_ckey(const UdrPipelineCreate *pc, u64 vs_wh, u64 ps_wh) { return nsh_m(nsh_m(nsh_hb(0x43504B59ull, pc, sizeof *pc), vs_wh), ps_wh) | 1; }
static NshPpx *nsh_ppx_slot(u64 k, int create) {
    u32 h = (u32)(k * 0x9E3779B97F4A7C15ull >> 40) & (NSH_PP_N - 1);
    for (u32 n = 0; n < NSH_PP_N; n++, h = (h + 1) & (NSH_PP_N - 1)) { NshPpx *e = &g_nsh_ppx[h]; if (e->key == k) return e; if (!e->key) { if (!create) return 0; e->key = k; return e; } }
    return 0;
}
static u64 g_nsh_ppc[20];   /* 0 records loaded, 1 recorded this run, 2 variants, 3 loaded, 4 missing, 5 pipelines prepared, 6 build failed, 7 missing variant, 8 variant phase ms, 9 resident variant hits (gameplay), 10 prepared pipelines taken, 11 worker loaded words (no resident words), 12 pipeline phase ms, 13 threads, 14 peak words bytes, 15 manifest rejected, 16 build ticks sum, 17 build ticks max, 18 commit used by preparation (MB), 19 unused at exit */
static int nsh_set64(u64 *t, u32 cap, u64 k) {   /* 1 inserted, 0 present, -1 full (k != 0) */
    u32 h = (u32)(k * 0x9E3779B97F4A7C15ull >> 40) & (cap - 1);
    for (u32 n = 0; n < cap; n++, h = (h + 1) & (cap - 1)) { if (t[h] == k) return 0; if (!t[h]) { t[h] = k; return 1; } }
    return -1;
}
static NshPp *nsh_pp_slot(u64 k, int create) {
    u32 h = (u32)(k * 0x9E3779B97F4A7C15ull >> 40) & (NSH_PP_N - 1);
    for (u32 n = 0; n < NSH_PP_N; n++, h = (h + 1) & (NSH_PP_N - 1)) { NshPp *e = &g_nsh_pp[h]; if (e->key == k) return e; if (!e->key) { if (!create) return 0; e->key = k; return e; } }
    return 0;
}
static NshRv *nsh_rv_slot(u64 k, int create) {
    u32 h = (u32)(k * 0x9E3779B97F4A7C15ull >> 40) & (NSH_RV_N - 1);
    for (u32 n = 0; n < NSH_RV_N; n++, h = (h + 1) & (NSH_RV_N - 1)) { NshRv *e = &g_nsh_rv[h]; if (e->key == k) return e; if (!e->key) { if (!create) return 0; e->key = k; return e; } }
    return 0;
}
static int nsh_mf_push(const NshMf *r) {   /* (g_nsh_lk held, or single-threaded at start-up) */
    if (!r->pkey || nsh_set64(g_nsh_mf_set, NSH_MF_SET, r->pkey) != 1) return 0;
    if (g_nsh_mf_n == g_nsh_mf_cap) { u32 nc = g_nsh_mf_cap ? g_nsh_mf_cap * 2 : 1024; NshMf *nm = (NshMf *)realloc(g_nsh_mf, (u64)nc * sizeof *nm); if (!nm) return 0; g_nsh_mf = nm; g_nsh_mf_cap = nc; }
    g_nsh_mf[g_nsh_mf_n++] = *r; return 1;
}
static void nsh_mf_add(const NshPipe *p, const UdrPipelineCreate *pc) {   /* a pipeline was compiled (pool worker, g_nsh_lk held) */
    if (!g_nsh_prep || !g_nsh_mf_set || !pc) return;
    NshMf r; mem_fill(&r, 0, sizeof r); r.pkey = p->key; r.vs = g_nsh_var[p->vs_var].key; r.ps = p->has_ps ? g_nsh_var[p->ps_var].key : 0; r.has_ps = p->has_ps;
    if (p->base1) { const NshPipe *b = &g_nsh_pipe[p->base1 - 1]; r.bvs = g_nsh_var[b->vs_var].key; r.bps = b->has_ps ? g_nsh_var[b->ps_var].key : 0; }
    r.pc = *pc;
    if (nsh_mf_push(&r)) { g_nsh_ppc[1]++; g_nsh_mf_dirty = 1; }
}
static void nsh_mf_load(void) {
    u64 n = 0; u8 *f = (u8 *)plat_read_file(g_nsh_mf_path, &n); if (!f) return;
    const NshMfHdr *h = (const NshMfHdr *)f;
    if (n >= sizeof *h && h->magic == NSH_MF_MAGIC && h->ver == 1 && h->nsh_ver == NSH_VER && h->policy == NSH_SHAPE_POLICY && h->rec_bytes == sizeof(NshMf)
        && sizeof *h + (u64)h->n * sizeof(NshMf) == n && nsh_hb(0x4D46ull, f + sizeof *h, n - sizeof *h) == h->sum) {
        const NshMf *r = (const NshMf *)(f + sizeof *h);
        for (u32 i = 0; i < h->n; i++) if (nsh_mf_push(&r[i])) g_nsh_ppc[0]++;
    } else g_nsh_ppc[15]++;
    plat_free_pages(f);
}
static void nsh_mf_save(void) {   /* the whole manifest, temp + rename (only when it grew) */
    if (!g_nsh_prep || !g_nsh_mf_set) return;
    nsh_lock(); if (!g_nsh_mf_dirty) { nsh_unlock(); return; } g_nsh_mf_dirty = 0;
    u32 cnt = g_nsh_mf_n; u64 bytes = (u64)cnt * sizeof(NshMf); u8 *b = (u8 *)malloc(bytes ? bytes : 1); if (!b) { g_nsh_mf_dirty = 1; nsh_unlock(); return; }
    mem_copy(b, g_nsh_mf, bytes); nsh_unlock();
    NshMfHdr h; mem_fill(&h, 0, sizeof h); h.magic = NSH_MF_MAGIC; h.ver = 1; h.nsh_ver = NSH_VER; h.policy = NSH_SHAPE_POLICY; h.rec_bytes = sizeof(NshMf); h.n = cnt; h.sum = nsh_hb(0x4D46ull, b, bytes);
    nsh_file_write2(g_nsh_mf_path, &h, sizeof h, b, bytes); free(b);
}
static u64 *g_nsh_pq_vk; static u8 *g_nsh_pq_vst; static u32 **g_nsh_pq_w; static NshVar **g_nsh_pq_m; static u32 *g_nsh_pq_ps; static u32 g_nsh_pq_nv; static u64 g_nsh_pq_wb, g_nsh_pq_budget; static volatile u32 g_nsh_pq_i;
static void nsh_prep_var(u32 i) {
    NshVar *m = (NshVar *)calloc(1, sizeof *m); u32 *w = 0; if (!m) { nsh_add(&g_nsh_ppc[4], 1); return; }
    if (!nsh_disk_load(g_nsh_pq_vk[i], g_nsh_pq_vst[i], m, &w)) { free(m); nsh_add(&g_nsh_ppc[4], 1); return; }
    m->key = g_nsh_pq_vk[i]; m->stage = g_nsh_pq_vst[i]; m->whash = nsh_hb(0x57484153ull, w, 4ull * m->nwords); m->on_disk = 1;   /* the same identity the translation thread computes (alias / dedupe) */
    u64 wb = 4ull * m->nwords, now = __atomic_add_fetch(&g_nsh_pq_wb, wb, __ATOMIC_RELAXED);
    if (now > g_nsh_pq_budget) { free(w); w = 0; __atomic_sub_fetch(&g_nsh_pq_wb, wb, __ATOMIC_RELAXED); } else nsh_max(&g_nsh_ppc[14], now);   /* words beyond the budget: re-read by the pipeline phase */
    g_nsh_pq_w[i] = w; g_nsh_pq_m[i] = m; nsh_add(&g_nsh_ppc[3], 1);
}
static const u32 *nsh_prep_words(u64 key, u32 stage, u32 *nw, u32 **tmp) {
    NshRv *e = key ? nsh_rv_slot(key, 0) : 0; if (!e || !e->m) return 0;
    *nw = e->m->nwords; if (g_nsh_pq_w[e->idx]) return g_nsh_pq_w[e->idx];
    NshVar t; mem_fill(&t, 0, sizeof t); if (!nsh_disk_load(key, stage, &t, tmp)) return 0; *nw = t.nwords; return *tmp;
}
static void nsh_prep_pipe(u32 i) {
    const NshMf *r = &g_nsh_mf[i]; if (g_nsh_pq_ps[i] == ~0u) return; NshPp *e = &g_nsh_pp[g_nsh_pq_ps[i]];
    u32 vn = 0, pn = 0, *tv = 0, *tp = 0; const u32 *vw = nsh_prep_words(r->vs, UDRC_VS, &vn, &tv), *pw = r->has_ps ? nsh_prep_words(r->ps, UDRC_PS, &pn, &tp) : 0;
    if (!vw || (r->has_ps && !pw)) { e->state = 3; nsh_add(&g_nsh_ppc[7], 1); free(tv); free(tp); return; }
    UdrPipe *pipe = 0; u64 t0 = plat_ticks();
    int rr = udr_pipe_build(g_nsh_dev, &r->pc, vw, vn, pw, pn, g_nsh_pcache, &pipe);
    u64 dt = plat_ticks() - t0; nsh_add(&g_nsh_ppc[16], dt); nsh_max(&g_nsh_ppc[17], dt);
    if (rr == 0) { e->pipe = pipe; e->state = 1; nsh_add(&g_nsh_ppc[5], 1); } else { e->state = 3; nsh_add(&g_nsh_ppc[6], 1); }
    free(tv); free(tp);
}
static WINAPI u32 nsh_prep_thread(void *arg) {
    int ph = (int)(i64)arg;
    for (;;) { u32 i = __atomic_fetch_add(&g_nsh_pq_i, 1, __ATOMIC_RELAXED);
        if (ph == 1) { if (i >= g_nsh_pq_nv) break; nsh_prep_var(i); } else { if (i >= g_nsh_mf_n) break; nsh_prep_pipe(i); } }
    return 0;
}
static u64 nsh_lz4(const u8 *s, u64 n, u8 *d, u64 dn); static u8 *nsh_fl_core(const u8 *d, u64 n, u64 *outlen);
#include "ngf_prepui.c"
static void nsh_prep_phase(int ph, u32 nt) {
    void *th[64]; u32 k = 0; g_nsh_pq_i = 0;
    for (u32 i = 0; i < nt && i < 64; i++) { void *h = CreateThread(0, 1u << 20, (void *)nsh_prep_thread, (void *)(i64)ph, 0, 0); if (h) th[k++] = h; }
    if (!k) nsh_prep_thread((void *)(i64)ph);
    for (u32 i = 0; i < k; i++) { while (WaitForSingleObject(th[i], 100) == 0x102) nui_tick(ph == 1 ? "LOADING SHADERS" : "BUILDING PIPELINES", g_nsh_pq_i, ph == 1 ? g_nsh_pq_nv : g_nsh_mf_n, ph == 1 ? 0 : g_nsh_ppc[5]); CloseHandle(th[i]); }
}
static void nsh_rc_load(void); static void nsh_inv_run(u32 nt); static void nsh_seed_rc(void); static void nsh_rc_save(void); static void nsh_fl_run(u32 nt, const u64 *vk, const u8 *vst, u32 nv); static u64 g_nsh_flc[24], g_nsh_vr[5];   /* SP-1 first launch (after the disk cache code) */
/* REGRESSION GUARD PERF-IRPREP (n661): the records of compute / tessellation / geometry pipelines (udr_vk.c) kept in the cache folder
   (ngf_irpipes.bin), merged with the seed's, built during preparation on all workers. File: u64 magic, then {u64 checksum, record} back to
   back; a record with a wrong checksum or an impossible length is left out (it is made again when the game asks for it). A record holds its own
   SPIR-V: neither the graphics preparation nor the fetch-shader work is involved. */
void udr_set_ir_record(void (*cb)(const void *, u64)); int udr_ir_build(UdrCtx *c, const void *rec, u64 n);
#define NSH_IR_FILE 0x3250524946474E55ull
enum { NSH_IR_MAX = 8192 };
static u8 *g_nsh_ir; static u64 g_nsh_ir_n, g_nsh_ir_cap, g_nsh_ir_off[NSH_IR_MAX], g_nsh_ir_key[NSH_IR_MAX]; static u32 g_nsh_ir_cnt;
static u64 g_nsh_ir_com; static u32 g_nsh_ir_cut;
static volatile u32 g_nsh_ir_next, g_nsh_ir_done, g_nsh_ir_ok, g_nsh_ir_bad; static volatile int g_nsh_ir_dirty; static volatile long g_nsh_ir_lk;
static void nsh_ir_add(const void *rec, u64 n) {
    u64 key = nsh_hb(0x4952ull, (const u8 *)rec, n);
    while (__atomic_exchange_n(&g_nsh_ir_lk, 1, __ATOMIC_ACQUIRE)) plat_sleep_ms(1);
    u32 i = 0; while (i < g_nsh_ir_cnt && g_nsh_ir_key[i] != key) i++;
    u64 need = g_nsh_ir_n + 8 + n;
    if (i == g_nsh_ir_cnt && i < NSH_IR_MAX && need <= g_nsh_ir_cap) {
        while (g_nsh_ir_com < need && VirtualAlloc(g_nsh_ir + g_nsh_ir_com, 8u << 20, 0x1000 /* commit */, 4)) g_nsh_ir_com += 8u << 20;
        if (g_nsh_ir_com < need) need = 0; } else need = 0;
    if (need) { mem_copy(g_nsh_ir + g_nsh_ir_n, &key, 8); mem_copy(g_nsh_ir + g_nsh_ir_n + 8, rec, n); g_nsh_ir_off[i] = g_nsh_ir_n + 8; g_nsh_ir_key[i] = key; g_nsh_ir_n += 8 + n; g_nsh_ir_cnt++; g_nsh_ir_dirty = 1; }
    __atomic_store_n(&g_nsh_ir_lk, 0, __ATOMIC_RELEASE);
}
static void nsh_ir_load(const char *dir) {
    if (!dir[0]) return;
    char p[NSH_PATH + 40]; Sb s = {p, 0, sizeof p}; sb_s(&s, dir); sb_s(&s, "/ngf_irpipes.bin"); p[s.n] = 0;
    u64 n = 0; u8 *f = (u8 *)plat_read_file(p, &n); if (!f) return;
    if (n >= 8 && *(const u64 *)f == NSH_IR_FILE)
        for (u64 at = 8; at + 16 <= n;) { u64 sum; u32 b; mem_copy(&sum, f + at, 8); mem_copy(&b, f + at + 12, 4); if (b < 8 || b > n - at - 8 || (b & 3)) { g_nsh_ir_cut++; break; }
            if (nsh_hb(0x4952ull, f + at + 8, b) == sum) nsh_ir_add(f + at + 8, b); else g_nsh_ir_cut++;
            at += 8 + (u64)b; }
    plat_free_pages(f);
}
static void nsh_ir_save(void) {   /* writer thread (and the end of preparation) */
    if (!g_nsh_ir_dirty) return;
    g_nsh_ir_dirty = 0; u64 m = NSH_IR_FILE, n = __atomic_load_n(&g_nsh_ir_n, __ATOMIC_ACQUIRE);   /* appended bytes never change: safe to write while adding goes on */
    char p[NSH_PATH + 40]; Sb s = {p, 0, sizeof p}; sb_s(&s, g_nsh_cache); sb_s(&s, "/ngf_irpipes.bin"); p[s.n] = 0;
    nsh_file_write2(p, (const u8 *)&m, 8, g_nsh_ir, n);
}
static WINAPI u32 nsh_ir_thread(void *arg) {
    (void)arg;
    for (;;) { u32 i = __atomic_fetch_add(&g_nsh_ir_next, 1, __ATOMIC_RELAXED); if (i >= g_nsh_ir_cnt) return 0;
        const u8 *r = g_nsh_ir + g_nsh_ir_off[i]; int k = udr_ir_build(g_nsh_dev, r, *(const u32 *)(r + 4));
        __atomic_add_fetch(k == 1 ? &g_nsh_ir_ok : &g_nsh_ir_bad, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_nsh_ir_done, 1, __ATOMIC_RELEASE); }
}
static void nsh_ir_prepare(void) {
    g_nsh_ir_cap = 256ull << 20; g_nsh_ir = (u8 *)VirtualAlloc(0, g_nsh_ir_cap, 0x2000 /* reserve only */, 1); if (!g_nsh_ir) { g_nsh_ir_cap = 0; return; }
    u64 t0 = plat_ticks();
    nsh_ir_load(g_nsh_cache); u32 own = g_nsh_ir_cnt; nsh_ir_load(g_nsh_seed); u32 seeded = g_nsh_ir_cnt - own;
    void *th[64]; u32 k = 0, nt = (u32)g_nsh_pool_n;
    for (u32 i = 0; i < nt && i < 64 && i < g_nsh_ir_cnt; i++) { void *h = CreateThread(0, 1u << 20, (void *)nsh_ir_thread, 0, 0, 0); if (h) th[k++] = h; }
    if (!k && g_nsh_ir_cnt) nsh_ir_thread(0);
    u64 last = plat_ticks(), gap = 0; u32 upd = 0;
    for (u32 i = 0; i < k; i++) { while (WaitForSingleObject(th[i], 100) == 0x102) { nui_tick("BUILDING EFFECT PIPELINES", g_nsh_ir_done, g_nsh_ir_cnt, g_nsh_ir_ok); u64 now = plat_ticks(); if (now - last > gap) gap = now - last; last = now; upd++; } CloseHandle(th[i]); }
    udr_set_ir_record(nsh_ir_add);
    say("  n661 IRPREP: compute / tessellation / geometry pipelines recorded "); say_dec((i64)own); say(" (own) + "); say_dec((i64)seeded); say(" (seed), built during preparation "); say_dec((i64)g_nsh_ir_ok);
    say(", not usable "); say_dec((i64)g_nsh_ir_bad); say(", in "); say_dec((i64)((plat_ticks() - t0) * 1000 / plat_ticks_per_sec())); say(" ms; records left out "); say_dec((i64)g_nsh_ir_cut); say("; screen updates meanwhile "); say_dec((i64)upd); say(", longest gap "); say_dec((i64)(gap * 1000 / plat_ticks_per_sec())); say(" ms\n");
}
static void nsh_prepare(void) {   /* start-up (blocking: the Preparing Shaders screen is SP-3); g_nsh_dev / g_nsh_pcache ready */
    Sb a = {g_nsh_mf_path, 0, NSH_PATH}; sb_s(&a, g_nsh_cache); sb_s(&a, "/ngf_manifest.bin"); g_nsh_mf_path[a.n] = 0;
    if (!g_nsh_seed[0]) {   /* n281 PR1: the release's shader_seed folder next to the program (metadata only: pipeline list, recipes, location index) is the default seed */
        char ed_[NSH_PATH], sd_[NSH_PATH + 32], mf_[NSH_PATH + 64]; plat_exe_dir(ed_, sizeof ed_); path_join(sd_, ed_, "shader_seed"); path_join(mf_, sd_, "ngf_manifest.bin");
        if (plat_file_size(mf_) > 0) { u32 k_ = 0; while (sd_[k_] && k_ + 1 < NSH_PATH) { g_nsh_seed[k_] = sd_[k_]; k_++; } g_nsh_seed[k_] = 0; } }
    g_nsh_mf_set = (u64 *)calloc(NSH_MF_SET, 8); g_nsh_pp = (NshPp *)calloc(NSH_PP_N, sizeof(NshPp)); g_nsh_rv = (NshRv *)calloc(NSH_RV_N, sizeof(NshRv)); g_nsh_ppx = (NshPpx *)calloc(NSH_PP_N, sizeof(NshPpx));
    if (!g_nsh_mf_set || !g_nsh_pp || !g_nsh_rv || !g_nsh_ppx) { say("  NGF prepare: allocation failed - off\n"); g_nsh_prep = 0; return; }
    u64 c0 = plat_commit_avail(), t0 = plat_ticks(); g_nsh_vr[4] = (u64)udr_vram_usage(g_nsh_dev, &g_nsh_vr[0], &g_nsh_vr[2]);
    nsh_mf_load();
    /* REGRESSION GUARD PERF-SEEDMERGE (n650): the seed is ADDED to our own records, never only used when we have none - an existing
       profile (old or small manifest) ignored the whole seed (user run n622: 1967 own records, 0 from the seed). Duplicates drop by key. */
    if (g_nsh_seed[0]) {
        char sv_[NSH_PATH]; mem_copy(sv_, g_nsh_mf_path, NSH_PATH); Sb s_ = {g_nsh_mf_path, 0, NSH_PATH}; sb_s(&s_, g_nsh_seed); sb_s(&s_, "/ngf_manifest.bin"); g_nsh_mf_path[s_.n] = 0;
        u64 r15_ = g_nsh_ppc[15]; u32 own_ = g_nsh_mf_n; nsh_mf_load(); g_nsh_seedn[0] = g_nsh_mf_n - own_; if (g_nsh_ppc[15] > r15_) g_nsh_seedn[2]++; if (g_nsh_mf_n > own_) g_nsh_mf_dirty = 1; mem_copy(g_nsh_mf_path, sv_, NSH_PATH); }
    g_nsh_mf_n0 = g_nsh_mf_n; nsh_rc_load();
    if (g_nsh_seed[0]) nsh_seed_rc();   /* n276 SEED: recipes (n650: always merged, PERF-SEEDMERGE) */
    if (g_nsh_inv) { u32 nt_ = (u32)g_nsh_pool_n; { u32 c = plat_ncpu(); if (c > 1 && c - 1 > nt_) nt_ = c - 1; } nsh_inv_run(nt_ ? nt_ : 1); }   /* n279 INVENTORY (dev) */
    if (g_nsh_seed[0]) { say("  n276 SEED (--ngf-prepare-seed, dev): "); say(g_nsh_seed); say(" - manifest pipelines taken from the seed "); say_dec((i64)g_nsh_seedn[0]); say(g_nsh_seedn[2] ? " (seed manifest rejected)" : ""); say(", recipes taken from the seed "); say_dec((i64)g_nsh_seedn[1]); say("\n"); }
    u32 nt = (u32)g_nsh_pool_n; { u32 c = plat_ncpu(); if (c > 1 && c - 1 > nt) nt = c - 1; } if (nt > 64) nt = 64; if (!nt) nt = 1; g_nsh_ppc[13] = nt;
    if (g_nsh_mf_n) {
        u32 cap = 5 * g_nsh_mf_n + 16; g_nsh_pq_vk = (u64 *)calloc(cap, 8); g_nsh_pq_vst = (u8 *)calloc(cap, 1); g_nsh_pq_w = (u32 **)calloc(cap, sizeof(u32 *)); g_nsh_pq_m = (NshVar **)calloc(cap, sizeof(NshVar *)); g_nsh_pq_ps = (u32 *)calloc(g_nsh_mf_n, 4);
        if (!g_nsh_pq_vk || !g_nsh_pq_vst || !g_nsh_pq_w || !g_nsh_pq_m || !g_nsh_pq_ps) { say("  NGF prepare: allocation failed - nothing prepared\n"); return; }
        for (u32 i = 0; i < g_nsh_mf_n; i++) {   /* the distinct variants (the base's too: the shaped variants' templates) */
            const NshMf *r = &g_nsh_mf[i]; u64 ks[4] = {r->vs, r->ps, r->bvs, r->bps}; u8 st[4] = {UDRC_VS, UDRC_PS, UDRC_VS, UDRC_PS};
            for (int j = 0; j < 4; j++) { if (!ks[j]) continue; NshRv *e = nsh_rv_slot(ks[j], 1); if (!e || e->m || e->idx) continue; e->idx = g_nsh_pq_nv + 1; g_nsh_pq_vk[g_nsh_pq_nv] = ks[j]; g_nsh_pq_vst[g_nsh_pq_nv] = st[j]; g_nsh_pq_nv++; }
            NshPp *p = nsh_pp_slot(r->pkey, 1); g_nsh_pq_ps[i] = p ? (u32)(p - g_nsh_pp) : ~0u;
        }
        for (u32 h = 0; h < NSH_RV_N; h++) if (g_nsh_rv[h].key) g_nsh_rv[h].idx--;   /* (idx was +1 while building) */
        g_nsh_ppc[2] = g_nsh_pq_nv;
        nsh_fl_run(nt, g_nsh_pq_vk, g_nsh_pq_vst, g_nsh_pq_nv);   /* SP-1 first launch: variants with no SPIR-V cache entry, from the player's files */
        { u64 av = plat_commit_avail() / 8; g_nsh_pq_budget = av < (512ull << 20) ? av : (512ull << 20); }   /* RAM budget for words held between the phases */
        nsh_prep_phase(1, nt);
        for (u32 h = 0; h < NSH_RV_N; h++) if (g_nsh_rv[h].key) g_nsh_rv[h].m = g_nsh_pq_m[g_nsh_rv[h].idx];
        u64 t1 = plat_ticks(); g_nsh_ppc[8] = nsh_ms(t1 - t0);
        nsh_prep_phase(2, nt);
        g_nsh_ppc[12] = nsh_ms(plat_ticks() - t1);
        for (u32 i = 0; i < g_nsh_mf_n; i++) {   /* N137: index the prepared pipelines by content as well */
            const NshMf *r = &g_nsh_mf[i]; if (g_nsh_pq_ps[i] == ~0u || g_nsh_pp[g_nsh_pq_ps[i]].state != 1) continue;
            NshRv *ev = nsh_rv_slot(r->vs, 0), *ep = r->has_ps ? nsh_rv_slot(r->ps, 0) : 0;
            if (!ev || !ev->m || !ev->m->whash || (r->has_ps && (!ep || !ep->m || !ep->m->whash))) continue;
            NshPpx *x = nsh_ppx_slot(nsh_ckey(&r->pc, ev->m->whash, r->has_ps ? ep->m->whash : 0), 1);
            if (!x) { g_nsh_ppk[2]++; continue; } if (!x->slot) { x->slot = g_nsh_pq_ps[i] + 1; g_nsh_ppk[1]++; } }
        for (u32 i = 0; i < g_nsh_pq_nv; i++) { free(g_nsh_pq_w[i]); g_nsh_pq_w[i] = 0; }   /* words are not kept: the metadata stays resident, the VkPipelines are kept */
        { u64 c1 = plat_commit_avail(); g_nsh_ppc[18] = c0 > c1 ? (c0 - c1) >> 20 : 0; }
        g_nsh_vr[4] = (u64)(udr_vram_usage(g_nsh_dev, &g_nsh_vr[1], &g_nsh_vr[3]) && g_nsh_vr[4]);
    }
    say("  NGF prepare (--ngf-prepare, SP-1 dev): manifest "); say(g_nsh_mf_path); say(" "); say_dec((i64)g_nsh_ppc[0]); say(" pipelines"); if (g_nsh_ppc[15]) say(" (file rejected: version / damaged)");
    say("; variants "); say_dec((i64)g_nsh_ppc[3]); say(" of "); say_dec((i64)g_nsh_ppc[2]); say(" loaded ("); say_dec((i64)g_nsh_ppc[4]); say(" missing) in "); say_dec((i64)g_nsh_ppc[8]); say(" ms");
    say("; pipelines prepared "); say_dec((i64)g_nsh_ppc[5]); say(", failed "); say_dec((i64)g_nsh_ppc[6]); say(", variant missing "); say_dec((i64)g_nsh_ppc[7]); say(" in "); say_dec((i64)g_nsh_ppc[12]); say(" ms");
    say(" on "); say_dec((i64)nt); say(" threads (build time sum "); say_dec((i64)nsh_ms(g_nsh_ppc[16])); say(" ms, max "); say_dec((i64)nsh_ms(g_nsh_ppc[17])); say(" ms); peak words held "); say_dec((i64)(g_nsh_ppc[14] >> 20)); say(" MB, commit used "); say_dec((i64)g_nsh_ppc[18]); say(" MB\n");
    if (g_nsh_vr[4] && g_nsh_vr[1]) { say("  NGF prepare VRAM (device-local heaps, this process, VK_EXT_memory_budget): before "); say_dec((i64)(g_nsh_vr[0] >> 20)); say(" MB, after "); say_dec((i64)(g_nsh_vr[1] >> 20)); say(" MB (+"); say_dec((i64)(g_nsh_vr[1] > g_nsh_vr[0] ? (g_nsh_vr[1] - g_nsh_vr[0]) >> 20 : 0)); say(" MB), budget "); say_dec((i64)(g_nsh_vr[3] >> 20)); say(" MB\n"); } else say("  NGF prepare VRAM: not available (no VK_EXT_memory_budget)\n");
    say("  NGF prepare first launch (SP-1 dev): recipes loaded "); say_dec((i64)g_nsh_flc[1]); if (g_nsh_flc[2]) say(" (file rejected)");
    say("; variants with no SPIR-V cache entry "); say_dec((i64)g_nsh_flc[3]); say(", with a recipe "); say_dec((i64)g_nsh_flc[4]); say(", needing the run-time fetch shader "); say_dec((i64)g_nsh_flc[5]);
    say("; programs wanted "); say_dec((i64)g_nsh_flc[6]); say(", found in the player's files "); say_dec((i64)g_nsh_flc[7]); say(" (files "); say_dec((i64)g_nsh_flc[9]); say(" of "); say_dec((i64)g_nsh_flc[22]);
    say(", read "); say_dec((i64)(g_nsh_flc[10] >> 20)); say(" MB, data "); say_dec((i64)(g_nsh_flc[11] >> 20)); say(" MB, footers "); say_dec((i64)g_nsh_flc[8]); say(", "); say_dec((i64)g_nsh_flc[12]); say(" ms on "); say_dec((i64)g_nsh_flc[19]); say(" threads, peak "); say_dec((i64)g_nsh_flc[20]); say(" MB)");
    say("; translated "); say_dec((i64)g_nsh_flc[13]); say(" in "); say_dec((i64)g_nsh_flc[17]); say(" ms: SPIR-V identical to the recorded "); say_dec((i64)g_nsh_flc[14]); say(", DIFFERS "); say_dec((i64)g_nsh_flc[15]);
    say(", failed "); say_dec((i64)g_nsh_flc[16]); say(", program not found "); say_dec((i64)g_nsh_flc[18]); say(", cache write failed "); say_dec((i64)g_nsh_flc[21]); say("\n");
    if (g_nsh_flc[6]) { say("  n278 SHLOC (indexed lookup, hash-verified): index entries "); say_dec((i64)g_nsh_locc[0]); say(g_nsh_locc[1] == 1 ? " (from the cache)" : g_nsh_locc[1] == 2 ? " (from the seed)" : g_nsh_noloc ? " (off: --ngf-no-shloc)" : " (none)");
        say("; programs looked up "); say_dec((i64)g_nsh_locc[2]); say(", found by the index "); say_dec((i64)g_nsh_locc[3]); say(", index entry bad / changed "); say_dec((i64)g_nsh_locc[4]); say(", no entry "); say_dec((i64)g_nsh_locc[5]);
        say("; files opened "); say_dec((i64)g_nsh_locc[6]); say(", read "); say_dec((i64)(g_nsh_locc[7] >> 10)); say(" KB in "); say_dec((i64)g_nsh_locc[8]); say(" ms; full scan for the rest: files "); say_dec((i64)g_nsh_flc[9]); say("; index saved "); say_dec((i64)g_nsh_locc[9]); say(" entries\n"); }
}

/* ---------------------------------------------------------------------------------------------- translation thread */
static u64 g_nsh_sv_noshape, g_nsh_sv[8];   /* C4c: [0 shaped variants requested, 1 ready, 2 failed, 3 checked, 4 check SPIR-V identical, 5 differs, 6 no template, 7 table full] */
static int nsh_shape_cb(void *ctx, const UdrPlanBinding *b, udr_u32 use, udr_u32 *w) {
    const NshReq *r = (const NshReq *)ctx;
    for (int i = 0; i < 8; i++) w[i] = 0;
    if (r && r->nshp) {   /* C4c: this binding's shape from the draw's descriptor words */
        for (u32 j = 0; j < r->nshp; j++) if (r->shp_b[j] == b->binding) { const u32 *src = r->check == 2 ? r->shpf[j] : r->shp[j]; for (int i = 0; i < 8; i++) w[i] = src[i]; return 1; }
        nsh_add(&g_nsh_sv_noshape, 1); }
    if (use == UDR_USE_IMAGE) { w[1] = 10u << 20; w[3] = (9u << 28) | 0xFAC; nsh_add(&g_nsh_shape_bind[0], 1); }              /* 2D, 8_8_8_8 unorm, identity swizzle */
    else if (use == UDR_USE_SAMPLER) { nsh_add(&g_nsh_shape_bind[1], 1); }                                                  /* all zero */
    else { w[3] = 0xFAC | (7u << 12) | (14u << 15); nsh_add(&g_nsh_shape_bind[2], 1); }                                    /* buffer: 32_32_32_32 float, identity swizzle */
    return 1;
}
static void *nsh_alloc(udr_u64 n) { return calloc(1, n ? (size_t)n : 1); }
static void nsh_free(void *p) { free(p); }
static UdrShadercOut *g_nsh_so;
/* x236 (--ngf-xfail, dev): failed translations (translation thread only) and C5-window draws skipped for a failed pipeline (game threads) */
typedef struct { u64 addr, code_hash, var_key; u32 stage, code_bytes, sig_bytes, footer, nslots, sf, shaped, dumped, retried; char err[160]; } NshXf;
enum { NSH_XF_N = 32, NSH_XP_N = 32 };
static NshXf g_nsh_xf[NSH_XF_N]; static u32 g_nsh_nxf, g_nsh_xf_more;
typedef struct { u64 vs, ps, pkey; volatile u64 n; } NshXp;
static NshXp g_nsh_xpd[NSH_XP_N]; static volatile u32 g_nsh_nxpd; static volatile u64 g_nsh_xpd_more;
static void nsh_xf_note(const NshReq *r, const char *err, int sf, int retried) {
    if (g_nsh_nxf >= NSH_XF_N) { g_nsh_xf_more++; return; }
    const NshProg *pg = &g_nsh_prog[r->prog]; NshXf *x = &g_nsh_xf[g_nsh_nxf++];
    x->addr = pg->addr; x->code_hash = pg->code_hash; x->var_key = r->var_key; x->stage = r->stage; x->code_bytes = pg->code_bytes; x->sig_bytes = pg->sig.code_bytes;
    x->footer = pg->sig.footer_pos; x->nslots = pg->sig.nslots; x->sf = (u32)sf; x->shaped = r->shaped; x->retried = (u32)retried;
    { u32 k = 0; while (err[k] && k < sizeof x->err - 1) { x->err[k] = err[k]; k++; } x->err[k] = 0; }
    for (u32 i = 0; i + 1 < g_nsh_nxf; i++) if (g_nsh_xf[i].code_hash == x->code_hash && g_nsh_xf[i].dumped) { x->dumped = 4; return; }   /* one file per program */
    u64 n = (u64)pg->sig.footer_pos + 32;   /* the program as it is in game memory now: code .. footer + 32 (the offline tool parses it like nsh_prog_load) */
    if (!pg->addr || n < pg->code_bytes || n > 0x40000 || !nsh_rd_ok(pg->addr, n)) { x->dumped = 3; return; }
    u8 *b = (u8 *)malloc(n); if (!b) { x->dumped = 3; return; }
    mem_copy(b, (const void *)pg->addr, n);
    int same = 1; for (u32 i = 0; i < pg->code_bytes; i++) if (b[i] != pg->code[i]) { same = 0; break; }
    char path[600], d[24]; Sb sb = {path, 0, sizeof path}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_xfail_"); fmt_hex(d, pg->code_hash); sb_s(&sb, d); sb_s(&sb, same ? ".bin" : "_changed.bin");
    void *f = plat_open_write(path); if (f) { plat_write_bin(f, b, n); plat_close(f); x->dumped = same ? 1 : 2; } else x->dumped = 3;
    if (!same) { Sb s2 = {path, 0, sizeof path}; sb_s(&s2, g_cap_dir); sb_s(&s2, "/ngf_xfail_"); sb_s(&s2, d); sb_s(&s2, "_held.code"); void *g = plat_open_write(path); if (g) { plat_write_bin(g, pg->code, pg->code_bytes); plat_close(g); } }   /* the code NGF translated */
    free(b);
}
static void nsh_xp_note(u64 vs, u64 ps, u64 pkey) {
    u32 n = __atomic_load_n(&g_nsh_nxpd, __ATOMIC_ACQUIRE); if (n > NSH_XP_N) n = NSH_XP_N;
    for (u32 i = 0; i < n; i++) if (g_nsh_xpd[i].pkey == pkey && g_nsh_xpd[i].ps == ps && g_nsh_xpd[i].vs == vs) { __atomic_add_fetch(&g_nsh_xpd[i].n, 1, __ATOMIC_RELAXED); return; }
    u32 k = __atomic_fetch_add(&g_nsh_nxpd, 1, __ATOMIC_ACQ_REL); if (k >= NSH_XP_N) { __atomic_add_fetch(&g_nsh_xpd_more, 1, __ATOMIC_RELAXED); return; }
    g_nsh_xpd[k].vs = vs; g_nsh_xpd[k].ps = ps; g_nsh_xpd[k].pkey = pkey; __atomic_add_fetch(&g_nsh_xpd[k].n, 1, __ATOMIC_RELEASE);   /* (a racing duplicate entry is harmless: report only) */
}
/* w47 EXACT (--ngf-c5-exact, dev EXPERIMENT, default OFF; --ngf-c5-exact-check adds the check). The exact read reach of a READ-ONLY
   buffer binding, derived once per variant from the variant's own SPIR-V. Native translation (gcn2spv emit_native_mem_helpers): every
   access to a buffer binding is a call of that binding's helper (ld / st / atomic) whose argument 0 is the byte offset into the binding;
   the helper reads / writes the one dword (offset & ~3). When every call of the helpers of a binding passes an offset with a CONSTANT upper
   bound (OpConstant folded through IAdd / IMul / ShiftLeft / ShiftRight / And / Or / Xor / Select / Phi / CopyObject / Bitcast / UDiv /
   UMod), the shader reads no byte at or beyond reach = (max offset & ~3) + 4, and c5_bind binds / copies [base, base + reach) instead of
   num_records * stride (or the 4 KB pointer-table size). Kept at the declared size (counted): an offset that is not constant-bounded (an
   OpLoad, a parameter, ...), any use of the binding's variable or access chain outside that pattern (or in a parameter-less function), a
   write / atomic helper that is called, no call found, a binding declared twice, the SPIR-V not readable, a saving below 256 bytes.
   Bound tracking errs on the safe side only (an unknown value is never assumed small). The check (--ngf-c5-exact-check) compares, for every
   variant TRANSLATED in this run (shaped variants included), the SPIR-V reach with the GCN translator's own use list (S_LOAD extent of a
   pointer table / S_BUFFER_LOAD immediate offset + size; a MUBUF / soffset use = dynamic): a GCN reach above the SPIR-V reach, or a GCN
   dynamic use where the SPIR-V found a constant reach, is a MISMATCH (must be 0) and that binding keeps the declared size.
   Only bytes the GPU never reads are left out: the record's contents in every byte the shader reads are the old path's. Write bindings,
   write-back, spans of written memory and ordering are not touched. No PS4 state: the variant's SPIR-V and the descriptor words only. */
enum { W47XR_OK, W47XR_DYN, W47XR_STRUCT, W47XR_WRITE, W47XR_CHECK };
typedef struct { u64 key; u32 n, pad; u32 reach[NSH_MAXB]; u8 why[NSH_MAXB]; } W47XrV;   /* reach 0 = keep the declared size (why) */
typedef struct { u64 key; volatile u32 fresh; u32 n; u32 reach[NSH_MAXB]; u8 st[NSH_MAXB]; } W47XrG;   /* check: st 0 no use, 1 constant, 2 dynamic, 3 inconclusive */
typedef struct { u32 id, np, called, entry; u64 acm, wrm, bdm; } W47XrF;
typedef struct { u32 callee, ok, fi, pad; u64 v; } W47XrC;   /* fi: index + 1 of the called function, 0 = not defined here */
static void *volatile g_w47_xrvt, *volatile g_w47_xrgt; static volatile u64 g_w47_xrn[24]; static volatile u32 g_w47_xrmis;
static void w47_xr_n(u32 k, u64 v) { __atomic_add_fetch(&g_w47_xrn[k], v, __ATOMIC_RELAXED); }
static void **w47_xr_arr(void *volatile *pp) {   /* NSH_VAR_N pointers, made by the first user */
    void *t = __atomic_load_n(pp, __ATOMIC_ACQUIRE); if (t) return (void **)t;
    void *n = calloc(NSH_VAR_N, sizeof(void *)); if (!n) return 0; void *z = 0;
    if (!__atomic_compare_exchange_n(pp, &z, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) { free(n); return (void **)z; }
    return (void **)n;
}
static int w47_xr_isbuf(u32 type) { return type == UDR_BIND_UNIFORM_BUFFER || type == UDR_BIND_STORAGE_BUFFER; }
static int w47_xr_lit(u32 op, u32 k) {   /* 1: word k of an instruction with opcode op is a literal in the SPIR-V grammar (never an id) */
    switch (op) {
    case 12: return k == 4;   /* OpExtInst: instruction number */
    case 61: return k >= 4;   /* OpLoad: memory operands */
    case 62: return k >= 3;   /* OpStore: memory operands */
    case 79: case 82: return k >= 5;   /* OpVectorShuffle components / OpCompositeInsert indexes */
    case 81: return k >= 4;   /* OpCompositeExtract indexes */
    case 87: case 88: case 95: case 98: return k == 5;   /* image sample / fetch / read: image operands mask */
    case 89: case 90: case 96: return k == 6;   /* depth-compare sample / gather: image operands mask */
    case 99: return k == 4;   /* OpImageWrite: image operands mask */
    case 246: return k >= 3;   /* OpLoopMerge: control */
    case 247: return k >= 2;   /* OpSelectionMerge: control */
    case 250: return k >= 4;   /* OpBranchConditional: weights */
    case 251: return k >= 3 && (k & 1);   /* OpSwitch: case literals */
    }
    return 0;
}
static void w47_xr_spv(const u32 *w, u32 nw, const NshVar *m, W47XrV *o) {   /* translation thread: o->reach / o->why for every binding */
    u32 nb = m->nbind < NSH_MAXB ? m->nbind : NSH_MAXB; o->n = nb;
    for (u32 j = 0; j < nb; j++) { o->reach[j] = 0; o->why[j] = W47XR_STRUCT; }
    if (!w || nw < 5 || w[0] != 0x07230203u || w[3] < 2 || w[3] > (1u << 22)) return;
    enum { XF = 512, XC = 65536, XE = 8 };
    u32 bound = w[3], vj[NSH_MAXB], ent[XE], ne = 0, nf = 0, nc = 0; u64 dup = 0; int fail = 0, cur = -1;
    for (u32 j = 0; j < NSH_MAXB; j++) vj[j] = 0;
    u64 *ub = (u64 *)malloc(8ull * bound); u8 *pv = (u8 *)calloc(bound, 1), *ac = (u8 *)calloc(bound, 1), *kn = (u8 *)calloc(bound, 1);
    W47XrF *fn = (W47XrF *)calloc(XF, sizeof(W47XrF)); W47XrC *cl = (W47XrC *)malloc((u64)XC * sizeof(W47XrC));
    if (!ub || !pv || !ac || !kn || !fn || !cl) fail = 1;
    for (u32 i = 5; !fail && i < nw; ) {   /* pass 1: Binding decorations of the plan's buffer bindings, entry points */
        u32 l = w[i] >> 16, op = w[i] & 0xFFFF; if (!l || i + l > nw) { fail = 1; break; }
        if (op == 71 && l >= 4 && w[i + 2] == 33 && w[i + 1] < bound) { for (u32 j = 0; j < nb; j++) if (m->b_binding[j] == w[i + 3] && w47_xr_isbuf(m->b_type[j])) {
                if (vj[j] && vj[j] != w[i + 1]) dup |= 1ull << j; vj[j] = w[i + 1]; pv[w[i + 1]] = (u8)(j + 1); } }
        if (op == 15 && l >= 3) { if (ne < XE) ent[ne++] = w[i + 2]; else fail = 1; }
        i += l; }
#define XK(id) ((id) < bound && kn[id])
#define XS(v) do { u64 v_ = (v); if (w[i + 2] < bound && v_ <= 0xFFFFFFFFull) { kn[w[i + 2]] = 1; ub[w[i + 2]] = v_; } } while (0)
    for (u32 i = 5; !fail && i < nw; ) {   /* pass 2: constant upper bounds, helper functions, calls */
        u32 l = w[i] >> 16, op = w[i] & 0xFFFF;
        if (op == 43 && l == 4) XS(w[i + 3]);   /* OpConstant (32-bit) */
        if (op == 54 && l >= 3) { if (nf >= XF) { fail = 1; break; } cur = (int)nf; fn[nf].id = w[i + 2]; nf++; i += l; continue; }
        if (op == 56) { cur = -1; i += l; continue; }
        if (cur >= 0) {
            W47XrF *f = &fn[cur];
            if (op == 55) f->np++;
            for (u32 k = 1; k < l; k++) { u32 id = w[i + k]; if (id >= bound || w47_xr_lit(op, k)) continue;   /* every operand word but the known literal positions (another literal equal to an id only errs on the safe side) */
                if (pv[id] && !((op == 65 || op == 66) && k == 3)) f->bdm |= 1ull << (pv[id] - 1);
                if (ac[id]) { if (op == 61 && k == 3) { } else if (op == 62 && k == 1) f->wrm |= 1ull << (ac[id] - 1); else f->bdm |= 1ull << (ac[id] - 1); } }
            if ((op == 65 || op == 66) && l >= 4 && w[i + 3] < bound && pv[w[i + 3]] && w[i + 2] < bound) { ac[w[i + 2]] = pv[w[i + 3]]; f->acm |= 1ull << (pv[w[i + 3]] - 1); }
            if (l >= 5) { u32 a = w[i + 3], b = w[i + 4];
                if (op == 128 && XK(a) && XK(b)) XS(ub[a] + ub[b]);   /* IAdd */
                else if (op == 132 && XK(a) && XK(b) && (!ub[a] || ub[b] <= 0xFFFFFFFFull / ub[a])) XS(ub[a] * ub[b]);   /* IMul */
                else if (op == 196 && XK(a) && XK(b) && ub[b] < 32) XS(ub[a] << ub[b]);   /* ShiftLeftLogical */
                else if ((op == 194 || op == 134) && XK(a)) XS(ub[a]);   /* ShiftRightLogical / UDiv: never above the operand */
                else if (op == 199 && (XK(a) || XK(b))) XS(XK(a) && XK(b) ? (ub[a] < ub[b] ? ub[a] : ub[b]) : XK(a) ? ub[a] : ub[b]);   /* BitwiseAnd */
                else if ((op == 197 || op == 198) && XK(a) && XK(b)) { u64 mx = ub[a] > ub[b] ? ub[a] : ub[b], p2 = 1; while (p2 <= mx) p2 <<= 1; XS(p2 - 1); }   /* Or / Xor */
                else if (op == 137 && XK(b) && ub[b]) XS(XK(a) && ub[a] < ub[b] - 1 ? ub[a] : ub[b] - 1);   /* UMod */
                else if (op == 137 && XK(a)) XS(ub[a]);
                else if (op == 169 && l >= 6 && XK(w[i + 4]) && XK(w[i + 5])) XS(ub[w[i + 4]] > ub[w[i + 5]] ? ub[w[i + 4]] : ub[w[i + 5]]);   /* Select */
                else if (op == 245) { u64 mx = 0; int all = 1; for (u32 k = 3; k < l; k += 2) { if (!XK(w[i + k])) { all = 0; break; } if (ub[w[i + k]] > mx) mx = ub[w[i + k]]; } if (all) XS(mx); } }   /* Phi (an operand not yet defined: unknown) */
            if ((op == 83 || op == 124) && l >= 4 && XK(w[i + 3])) XS(ub[w[i + 3]]);   /* CopyObject / Bitcast */
            if (op == 57 && l >= 4) { if (nc >= XC) { fail = 1; break; } cl[nc].callee = w[i + 3]; cl[nc].fi = 0; cl[nc].ok = l >= 5 && XK(w[i + 4]); cl[nc].v = cl[nc].ok ? ub[w[i + 4]] : 0; nc++; }   /* FunctionCall: argument 0 */
        }
        i += l; }
#undef XK
#undef XS
    if (!fail) {
        for (u32 f = 0; f < nf; f++) for (u32 e = 0; e < ne; e++) if (fn[f].id == ent[e]) fn[f].entry = 1;
        for (u32 c = 0; c < nc; c++) for (u32 f = 0; f < nf; f++) if (fn[f].id == cl[c].callee) { fn[f].called = 1; cl[c].fi = f + 1; break; }
        u64 bad = 0; for (u32 f = 0; f < nf; f++) if (fn[f].entry || fn[f].called) bad |= fn[f].bdm;
        for (u32 j = 0; j < nb; j++) { u64 bit = 1ull << j;
            if (!w47_xr_isbuf(m->b_type[j]) || !vj[j] || (dup & bit) || (bad & bit)) continue;   /* W47XR_STRUCT */
            int any = 0, dyn = 0, wr = 0, noprm = 0; u64 mx = 0;
            for (u32 f = 0; f < nf; f++) if ((fn[f].acm & bit) && !fn[f].np && (fn[f].entry || fn[f].called)) noprm = 1;
            if (noprm) continue;
            for (u32 c = 0; c < nc; c++) { u32 fi = cl[c].fi; if (!fi) continue; const W47XrF *f = &fn[fi - 1]; if (!(f->acm & bit)) continue;
                any = 1; if (f->wrm & bit) wr = 1; if (!cl[c].ok) dyn = 1; else if (cl[c].v > mx) mx = cl[c].v; }
            if (wr) { o->why[j] = W47XR_WRITE; continue; }
            if (dyn || mx > 0xFFFFFFF0ull) { o->why[j] = W47XR_DYN; continue; }
            if (!any) continue;
            o->reach[j] = (u32)((mx & ~3ull) + 4); o->why[j] = W47XR_OK; }
    }
    free(ub); free(pv); free(ac); free(kn); free(fn); free(cl);
}
static void w47_xr_gcn(const NshProg *pg, const NshReq *r, const UdrShadercOut *o) {   /* check (translation thread, inside nsh_translate_pg): the GCN use list's reach */
    if (r->var >= NSH_VAR_N || r->check == 2) return;   /* (the shaped gate's second translation of the same program) */
    W47XrG *volatile *tg = (W47XrG *volatile *)w47_xr_arr(&g_w47_xrgt); if (!tg) return;
    W47XrG *g = __atomic_load_n(&tg[r->var], __ATOMIC_ACQUIRE);
    if (!g) { g = (W47XrG *)calloc(1, sizeof *g); if (!g) return; W47XrG *z = 0; if (!__atomic_compare_exchange_n(&tg[r->var], &z, g, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) { free(g); g = z; } }
    __atomic_store_n(&g->fresh, 0, __ATOMIC_RELEASE);
    u32 nb = o->plan.nbind < NSH_MAXB ? o->plan.nbind : NSH_MAXB; int trust = !o->map.unreached && !o->map.decode_error && !o->map.overflow;
    g->key = r->var_key; g->n = nb; u8 dy[NSH_MAXB], ic[NSH_MAXB], cs[NSH_MAXB]; for (u32 j = 0; j < NSH_MAXB; j++) { g->reach[j] = 0; g->st[j] = 0; dy[j] = ic[j] = cs[j] = 0; }
    for (u32 i = 0; i < o->map.nuse && i < UDR_RES_MAX; i++) { u32 bj = o->plan.use_binding[i]; if (bj >= nb) continue; const UdrResUse *u = &o->map.use[i]; u32 end = 0;
        if (u->use == UDR_USE_TABLE) { if (u->extent == 0xFFFF) { dy[bj] = 1; continue; } end = 4u * u->extent; }
        else if (u->use == UDR_USE_CBUF) { const u8 *cd = u->pc < 0x100000 ? pg->code : r->fetch; u32 pc = u->pc < 0x100000 ? u->pc : u->pc - 0x100000, cb = u->pc < 0x100000 ? pg->code_bytes : r->fetch_bytes, w0;
            if (!cd || pc + 4 > cb) { ic[bj] = 1; continue; } mem_copy(&w0, cd + pc, 4); u32 op = (w0 >> 22) & 31;
            if ((w0 >> 27) != 0x18 || op < 8 || op > 12) { ic[bj] = 1; continue; }
            if ((w0 >> 8) & 1) end = (w0 & 0xFF) * 4 + (4u << (op - 8)); else if ((w0 & 0xFF) == 0xFF) { ic[bj] = 1; continue; } else { dy[bj] = 1; continue; } }   /* literal: inconclusive; soffset SGPR: dynamic */
        else if (u->use == UDR_USE_BUFFER) { if (u->access) dy[bj] = 1; continue; }
        else continue;
        cs[bj] = 1; if (end > g->reach[bj]) g->reach[bj] = end; }
    for (u32 j = 0; j < nb; j++) g->st[j] = (u8)(!trust ? 3 : dy[j] ? 2 : ic[j] ? 3 : cs[j] ? 1 : 0);
    __atomic_store_n(&g->fresh, 1, __ATOMIC_RELEASE);
}
static void w47_xr_ready(const NshReq *r, const NshVar *nv) {   /* translation thread, before the variant is READY (outside nsh_lock) */
    if (r->var >= NSH_VAR_N || !nv->nbind) return;
    W47XrV *volatile *tv = (W47XrV *volatile *)w47_xr_arr(&g_w47_xrvt); if (!tv) return;
    W47XrG *volatile *tg = g_w47_xrc ? (W47XrG *volatile *)w47_xr_arr(&g_w47_xrgt) : 0;
    W47XrV *old = __atomic_load_n(&tv[r->var], __ATOMIC_ACQUIRE); W47XrG *g = tg ? __atomic_load_n(&tg[r->var], __ATOMIC_ACQUIRE) : 0;
    int chk = g && __atomic_load_n(&g->fresh, __ATOMIC_ACQUIRE) && g->key == r->var_key;
    if (old && old->key == r->var_key && !chk) return;   /* (a reload of the same variant: same SPIR-V) */
    u64 t0 = plat_ticks(); const u32 *wd = nv->words; u32 nw = nv->nwords, *own = 0;
    if (!wd) { NshVar *tm = (NshVar *)calloc(1, sizeof(NshVar));   /* SP-1 prepared variant (no words held): its SPIR-V from the cache */
        if (tm && nsh_disk_load(r->var_key, r->stage, tm, &own)) { if (tm->nbind == nv->nbind) { wd = own; nw = tm->nwords; } }
        free(tm); }
    W47XrV *v = (W47XrV *)calloc(1, sizeof *v); if (!v) { free(own); return; }
    v->key = r->var_key;
    if (wd) { w47_xr_spv(wd, nw, nv, v); w47_xr_n(12, 1); } else { v->n = nv->nbind < NSH_MAXB ? nv->nbind : NSH_MAXB; for (u32 j = 0; j < v->n; j++) v->why[j] = W47XR_STRUCT; w47_xr_n(13, 1); }
    free(own);
    for (u32 j = 0; j < v->n; j++) if (w47_xr_isbuf(nv->b_type[j])) { w47_xr_n(14, 1); if (v->reach[j]) w47_xr_n(15, 1); }
    if (chk) {
        for (u32 j = 0; j < v->n && j < g->n; j++) { if (!w47_xr_isbuf(nv->b_type[j]) || !v->reach[j]) continue;
            w47_xr_n(16, 1); u32 st = g->st[j];
            int mis = st == 2 || (st == 1 && g->reach[j] > v->reach[j]);
            if (mis) { w47_xr_n(18, 1);
                if (__atomic_add_fetch(&g_w47_xrmis, 1, __ATOMIC_RELAXED) <= 8) { say("  w47 EXACT CHECK MISMATCH: variant "); say_hex(r->var_key); say(" binding "); say_dec((i64)nv->b_binding[j]);
                    say(" SPIR-V reach "); say_dec((i64)v->reach[j]); say(st == 2 ? " GCN dynamic use" : " GCN reach "); if (st != 2) say_dec((i64)g->reach[j]); say(" -> declared size kept\n"); }
                v->reach[j] = 0; v->why[j] = W47XR_CHECK; }
            else if (st == 1 && g->reach[j] == v->reach[j]) w47_xr_n(17, 1);
            else if (st == 1) w47_xr_n(20, 1);
            else w47_xr_n(19, 1); }
        __atomic_store_n(&g->fresh, 0, __ATOMIC_RELEASE); }
    __atomic_store_n(&tv[r->var], v, __ATOMIC_RELEASE);   /* (an older table is left allocated: a recording thread may still read it) */
    w47_xr_n(21, plat_ticks() - t0);
}
static u64 w47_xr_narrow(const NshVar *x, u32 j, u32 type, u64 bytes, int tbl) {   /* c5_bind (any recording thread): a read-only buffer binding; never above bytes */
    w47_xr_n(0, 1);
    W47XrV *volatile *tv = (W47XrV *volatile *)__atomic_load_n(&g_w47_xrvt, __ATOMIC_ACQUIRE);
    u64 vi = ((u64)(const u8 *)x - (u64)(const u8 *)g_nsh_var) / sizeof(NshVar);
    W47XrV *v = tv && (u64)(const u8 *)x >= (u64)(const u8 *)g_nsh_var && vi < NSH_VAR_N ? __atomic_load_n(&tv[vi], __ATOMIC_ACQUIRE) : 0;
    if (!v || v->key != x->key || j >= v->n) { w47_xr_n(4, 1); return bytes; }
    u32 rc = v->reach[j];
    if (!rc) { u32 why = v->why[j]; w47_xr_n(why == W47XR_DYN ? 5 : why == W47XR_WRITE ? 7 : why == W47XR_CHECK ? 8 : 6, 1); return bytes; }
    if (rc >= bytes) { w47_xr_n(9, 1); return bytes; }
    if (bytes - rc < 256) { w47_xr_n(10, 1); return bytes; }
    w47_xr_n(1, 1); w47_xr_n(2, bytes); w47_xr_n(3, bytes - rc); w47_xr_n(tbl ? 11 : type == UDR_BIND_UNIFORM_BUFFER ? 22 : 23, 1);
    return rc;
}
static void w47_xr_line(void) {   /* periodic (C5 frame hook, every 250 flips; run totals) */
    static u64 n_; if (!g_w47_xr || ++n_ % 250) return;
    u64 c[24]; for (int i = 0; i < 24; i++) c[i] = __atomic_load_n(&g_w47_xrn[i], __ATOMIC_RELAXED);
    u64 tu = plat_ticks_per_sec() / 1000000; if (!tu) tu = 1;
    say("  w47 EXACT: narrowed "); say_dec((i64)c[1]); say(" = "); say_dec(c[0] ? (i64)(c[1] * 1000 / c[0]) : 0); say(" per mille of read-only buffer bindings ("); say_dec((i64)c[0]);
    say("; pointer tables "); say_dec((i64)c[11]); say(", uniform "); say_dec((i64)c[22]); say(", storage "); say_dec((i64)c[23]); say("), binding bytes removed "); say_dec((i64)(c[3] >> 20)); say(" MB of ");
    say_dec((i64)(c[2] >> 20)); say(" MB ("); say_dec((i64)(c[3] / n_ >> 10)); say(" KB per flip, before dedupe)");
    say("; kept: no analysis "); say_dec((i64)c[4]); say(", dynamic offset "); say_dec((i64)c[5]); say(", use not recognised / none "); say_dec((i64)c[6]); say(", written "); say_dec((i64)c[7]);
    say(", check mismatch "); say_dec((i64)c[8]); say(", reach >= size "); say_dec((i64)c[9]); say(", saving < 256 B "); say_dec((i64)c[10]);
    say("; variants analysed "); say_dec((i64)c[12]); say(" (SPIR-V not readable "); say_dec((i64)c[13]); say("), buffer bindings with a constant reach "); say_dec((i64)c[15]); say(" of "); say_dec((i64)c[14]);
    say(", analysis "); say_dec((i64)(c[21] / tu)); say(" us; hazards / pass splits avoided 0 (C5 orders by full barriers, no range hazards)");
    if (g_w47_xrc) { say("; CHECK (--ngf-c5-exact-check): compared "); say_dec((i64)c[16]); say(", agree "); say_dec((i64)c[17]); say(", SPIR-V wider "); say_dec((i64)c[20]);
        say(", inconclusive "); say_dec((i64)c[19]); say(", MISMATCHES "); say_dec((i64)c[18]); say(" (must be 0)"); }
    say(" (flips "); say_dec((i64)n_); say(")\n");
}
/* translate one request (translation thread). Fills x (words malloc'd) or a failure reason. 1 = ok. */
static int nsh_translate_pg(const NshProg *pg, const NshReq *r, NshVar *x, char *err, int *stage_failed);
static volatile u64 g_w50_rlf[2];   /* n228 RELOAD: reloads translated from the template / translated without one (counted) */
static int nsh_translate(const NshReq *r, NshVar *x, char *err, int *stage_failed) { return nsh_translate_pg(&g_nsh_prog[r->prog], r, x, err, stage_failed); }
static int nsh_translate_pg(const NshProg *pg, const NshReq *r, NshVar *x, char *err, int *stage_failed) {   /* SP-1 first launch: pg may be a program found in the player's files */
    UdrShadercIn in; mem_fill(&in, 0, sizeof in); udr_shaderc_tag = pg->code_hash;
    in.code = pg->code; in.code_bytes = pg->code_bytes; in.sig = &pg->sig; in.stage = r->stage;
    if (r->stage == UDRC_PS) { in.ps_early_z = (int)(r->early_z & 1); in.ps_cb_slots = (r->early_z & 0xFE) | ((r->early_z >> 10) & 1);   /* n635: slot mask in bits 1-7 and 10 */ in.ps_quad_mask = (r->early_z >> 12) & 0xF; in.ps_nokill = (r->early_z >> 16) & 1; if (in.ps_nokill) say("  w50 NOKILL: diagnostic PS variant translated (V_CMPX keep EXEC)\n"); }   /* w50 S1: bits 12-15 = the per-quad pixel mask */   /* w46_m9_14: bits 8 / 9 of early_z carry --ngf-ps-helpers (they reach the variant key and the recipe record with it) */
    if (r->stage != UDRC_PS && r->stage != UDRC_CS && ((g2s_diag_bigpos[0] && pg->addr == g2s_diag_bigpos[0]) || (g2s_diag_bigpos[1] && pg->addr == g2s_diag_bigpos[1]) || (g2s_diag_bigpos[0] && !(g_w50_vspos && g2s_diag_bigpos[0] > 1) && pg->code_bytes >= 24 && ((const u32 *)pg->code)[0] == 0xbeeb03ffu && ((const u32 *)pg->code)[2] == 0xc09a0d10u && ((const u32 *)pg->code)[3] == 0xc09c0d0cu && ((const u32 *)pg->code)[4] == 0xc09e0d00u))) { in.vs_bigpos = g_w50_vspos ? 2 : 1; say(g_w50_vspos ? "  w50 VSPOS: capturing VS translated, program 0x" : "  w50 BIGPOS: diagnostic VS translated, program 0x"); say_hex(pg->addr); say("\n"); }   /* w50 diag */
    if (r->stage == UDRC_PS && g_ngf_dbg_ps && pg->addr == g_ngf_dbg_ps) { in.dbg_pc = g_ngf_dbg_pc; in.dbg_regs = g_ngf_dbg_regs; say("  NGF dbg: PS translated with dbg_pc\n"); }   /* w60_140 dev */
    in.fix_z = (int)r->fix_z; in.binding_base = r->base; in.alloc = nsh_alloc; in.free = nsh_free; in.fetch_code = r->fetch; in.fetch_bytes = r->fetch_bytes;
    in.shape = nsh_shape_cb; in.ctx = (void *)r; in.no_contract = 0; in.live_exec = r->stage == UDRC_PS ? (int)(r->early_z >> 8 & 1) : 0; in.quad_branch = r->stage == UDRC_PS ? (int)(r->early_z >> 9 & 1) : 0;
    nsh_in_ty(&in, r);   /* R1-d: typed inputs only (ty = 1; the translator's register inputs stay 0) */
    if (r->tmode >= 5 && r->tmode <= 7) {   /* w60_190: native Vulkan tessellation stages (LS -> VS, HS -> TCS, DS -> TES) */
        in.tess_mode = (int)r->tmode; in.tess_stride = r->tstride; in.tess_cp = r->tcp; in.tess_ocp = r->tocp; in.tess_nloc = r->tnloc;
        in.tess_maxl = r->tmaxl; in.tess_minl = r->tminl; in.tess_part = r->tpart; in.tess_topo = r->ttopo; in.index_binding = 0xFFFF; in.tess_flags = r->tflags; in.tess_pcbase = r->tpcb; in.tess_pcbytes = r->tpcn;
        in.tess_binding = (r->tmode < 7 && r->base) ? r->base - 1 : 0xFFFF; }
    if (r->gmode) {   /* w60_214 */
        in.gsn_mode = (int)r->gmode; in.gsn_nloc = r->gnloc; in.gsn_vpp = r->gvpp; in.gsn_maxv = r->gmaxv; in.gsn_ncomp = r->gncomp; in.gsn_oprim = r->goprim; in.gsn_ninst = r->gninst; in.gsn_nparam = r->gnparam; in.gsn_flags = r->gflags;
        for (int k = 0; k < 4 + 4 * 32; k++) in.gsn_map[k] = r->gmap[k];
        in.index_binding = 0xFFFF; in.tess_binding = r->base ? r->base - 1 : 0xFFFF; }
    UdrShadercOut *o = g_nsh_so;
    int ok = udr_shaderc_compile(&in, o);
    if (!ok) { u32 k = 0; const char *e = o->err; while (*e && k < 159) err[k++] = *e++; err[k] = 0; *stage_failed = o->stage_failed; udr_shaderc_free(o); return 0; }
    /* the SPIR-V must use exactly the bindings of the plan (udr_prod.c compile): a mismatch means the layout would not match the shader */
    { const u32 *w = o->spv.spv; u32 nw = o->spv.n, bad = 0;
      for (u32 i = 5; i < nw; ) { u32 l = w[i] >> 16, op = w[i] & 0xFFFF; if (!l) break;
          if (op == 71 && l >= 4 && w[i + 2] == 33 && !(g2s_native_bias && w[i + 3] == G2S_BIAS_BINDING) && !(g_w50_vspos && w[i + 3] == G2S_BIAS_BINDING - 1) /* P1b: the bias table (layout: nsh_bias_add) */ && !(r->gmode == 2 && (r->gflags & 2) && w[i + 3] == G2S_SO_BINDING) /* REGRESSION GUARD DECAL (n433; n453 / n455, lost in the n431 port): the stream-out window of a native geometry stage (layout: c5_gpipe) */ && (w[i + 3] < r->base || w[i + 3] >= r->base + o->plan.nbind) && !(((r->tmode >= 5 && r->tmode < 7) || r->gmode) && r->base && w[i + 3] == r->base - 1)) bad++;   /* (w60_190: the LS / HS user-data buffer at base - 1) */
          i += l; }
      if (bad || o->plan.nbind > NSH_MAXB) { const char *m = bad ? "SPIR-V binding outside the plan" : "too many bindings in the plan"; u32 k = 0; while (*m) err[k++] = *m++; err[k] = 0; *stage_failed = 4; udr_shaderc_free(o); return 0; } }
    x->nwords = o->spv.n; x->nbind = o->plan.nbind;
    x->words = (u32 *)malloc(4ull * o->spv.n); if (!x->words) { const char *m = "out of memory"; u32 k = 0; while (*m) err[k++] = *m++; err[k] = 0; *stage_failed = 4; udr_shaderc_free(o); return 0; }
    mem_copy(x->words, o->spv.spv, 4ull * o->spv.n);
    for (u32 j = 0; j < o->plan.nbind; j++) {
        const UdrPlanBinding *pb = &o->plan.b[j];
        x->b_binding[j] = (u16)(r->base + pb->binding); x->b_type[j] = (u8)pb->type;
        x->b_access[j] = (u8)((pb->access & UDR_RES_READ ? UDR_ACCESS_READ : 0) | (pb->access & UDR_RES_WRITE ? UDR_ACCESS_WRITE : 0) | (pb->access & UDR_RES_ATOMIC ? UDR_ACCESS_ATOMIC : 0));
        { NshOrg *og = &x->org[j]; og->src = pb->src; og->kind = pb->kind; og->api_slot = pb->api_slot; og->reg = pb->reg; og->dwords = pb->dwords; og->table_dword = pb->table_dword; og->lit[0] = pb->lit[0]; og->lit[1] = pb->lit[1]; }   /* C4a */
    }
    if (g_w50_spvd && pg->addr == g_w50_spvd) {   /* w50 SPVDUMP (--ngf-diag-spvdump ADDR, dev, OFF): the translated SPIR-V + its binding plan -> captures (offline spvi model) */
        static u32 s_n; char p[300], t[24]; u32 m = 0; for (const char *q = g_cap_dir; *q && m < 240; q++) p[m++] = *q; for (const char *q = "/w50_spv_"; *q; q++) p[m++] = *q;
        u32 v = s_n++; t[0] = (char)('0' + v / 10 % 10); t[1] = (char)('0' + v % 10); p[m++] = t[0]; p[m++] = t[1]; u32 m0 = m;
        for (const char *q = ".spv"; *q; q++) p[m++] = *q; p[m] = 0; void *h = plat_open_write(p); if (h) { plat_write_bin(h, o->spv.spv, 4ull * o->spv.n); plat_close(h); }
        m = m0; for (const char *q = ".txt"; *q; q++) p[m++] = *q; p[m] = 0; h = plat_open_write(p);
        if (h) { char L[4096]; Sb b = {L, 0, (int)sizeof L}; sb_s(&b, "stage "); sb_d(&b, (i64)r->stage); sb_s(&b, " base "); sb_d(&b, (i64)r->base); sb_s(&b, " words "); sb_d(&b, (i64)o->spv.n); sb_s(&b, " shaped "); sb_d(&b, (i64)r->shaped); sb_s(&b, "\n");
            for (u32 j = 0; j < o->plan.nbind; j++) { const UdrPlanBinding *pb = &o->plan.b[j]; sb_s(&b, "B "); sb_d(&b, (i64)(r->base + pb->binding)); sb_s(&b, " type "); sb_d(&b, (i64)pb->type); sb_s(&b, " src "); sb_d(&b, (i64)pb->src);
                sb_s(&b, " kind "); sb_d(&b, (i64)pb->kind); sb_s(&b, " reg "); sb_d(&b, (i64)pb->reg); sb_s(&b, " tdw "); sb_d(&b, (i64)pb->table_dword); sb_s(&b, " dwords "); sb_d(&b, (i64)pb->dwords); sb_s(&b, " access "); sb_d(&b, (i64)pb->access); sb_s(&b, "\n"); }
            L[b.n < (int)sizeof L ? b.n : (int)sizeof L - 1] = 0; plat_write(h, L); plat_close(h); }
        m = m0; for (const char *q = ".gcn.txt"; *q; q++) p[m++] = *q; p[m] = 0; h = plat_open_write(p);   /* n185: the program's instructions (names + raw words), decoded by gcn2spv */
        if (h) { u32 pc = 0, ni = 0; while (pc + 4 <= pg->code_bytes && ni < 4000) { const char *nm_ = "?"; int ep_ = 0; u32 av = (pg->code_bytes - pc) / 4; const u32 *cw = (const u32 *)(pg->code + pc); int nw = g2s_disasm1(cw, av, &nm_, &ep_); char L[160]; Sb b = {L, 0, (int)sizeof L};
                sb_s(&b, "0x"); { char t[20]; nsh_hex16(t, pc); sb_s(&b, t + 12); } sb_s(&b, " "); sb_s(&b, nm_); for (int k = 0; k < (nw > 0 ? nw : 1) && k < 3; k++) { char t[20]; nsh_hex16(t, cw[k]); sb_s(&b, " "); sb_s(&b, t + 8); } sb_s(&b, "\n"); L[b.n < (int)sizeof L ? b.n : (int)sizeof L - 1] = 0; plat_write(h, L);
                ni++; if (nw <= 0) break; if (ep_) break; pc += 4u * (u32)nw; } plat_close(h); }   /* S_ENDPGM ends it */
        say("  w50 SPVDUMP: translation of the probed program written\n"); }
    {   /* C4c-4: which descriptor bits each buffer binding's instructions can see (the use list is complete only for a fully walked program) */
        u8 cb[NSH_MAXB], fm[NSH_MAXB], ot[NSH_MAXB], uc[NSH_MAXB]; for (u32 j = 0; j < NSH_MAXB; j++) { cb[j] = fm[j] = ot[j] = uc[j] = 0; }
        int trust = !o->map.unreached && !o->map.decode_error && !o->map.overflow;
        for (u32 i = 0; i < o->map.nuse && i < UDR_RES_MAX; i++) { u32 bj = o->plan.use_binding[i]; if (bj >= o->plan.nbind || bj >= NSH_MAXB) continue; const UdrResUse *u = &o->map.use[i];
            u32 c = 6;
            if (u->use == UDR_USE_CBUF) { cb[bj] = 1; c = 1; }
            else if (u->use == UDR_USE_BUFFER && u->pc < 0x100000 && u->pc + 4 <= pg->code_bytes) { u32 w0; mem_copy(&w0, pg->code + u->pc, 4); if ((w0 >> 26) == 0x38 && ((w0 >> 18) & 0x7F) >= 8) { fm[bj] = 1; c = 2; } else { ot[bj] = 1; c = (w0 >> 26) == 0x38 ? 3 : (w0 >> 26) == 0x3A ? 4 : 6; } }   /* MUBUF ops 0-7 = *_FORMAT_*; MTBUF / fetch / other = full shape */
            else { ot[bj] = 1; c = u->use == UDR_USE_BUFFER ? 5 : 6; }
            if (c > uc[bj]) uc[bj] = (u8)c; }
        for (u32 j = 0; j < o->plan.nbind && j < NSH_MAXB; j++) { const UdrPlanBinding *pb = &o->plan.b[j];
            int buf = pb->type == UDR_BIND_UNIFORM_BUFFER || pb->type == UDR_BIND_STORAGE_BUFFER;
            x->b_shm[j] = (!trust || !buf || ot[j]) ? 0 : fm[j] ? 1 : cb[j] ? 2 : 0; x->b_ucl[j] = buf ? uc[j] : 0; }
    }
    if (g_nsh_bufm) {   /* C5 prep: how each buffer binding is read (the translator's use list; S_BUFFER_LOAD offsets decoded: SMRD imm / literal) */
        u8 fl[NSH_MAXB]; u32 ce[NSH_MAXB]; for (u32 j = 0; j < NSH_MAXB; j++) { fl[j] = 0; ce[j] = 0; }
        for (u32 i = 0; i < o->map.nuse && i < UDR_RES_MAX; i++) { u32 bj = o->plan.use_binding[i]; if (bj >= o->plan.nbind || bj >= NSH_MAXB) continue; const UdrResUse *u = &o->map.use[i];
            if (u->use == UDR_USE_BUFFER) { fl[bj] |= u->pc >= 0x100000 ? 8 : 4; continue; }
            if (u->use != UDR_USE_CBUF) continue;
            if (u->pc + 4 > pg->code_bytes) { fl[bj] |= 2; continue; }
            u32 w0, off = 0; mem_copy(&w0, pg->code + u->pc, 4); u32 op = (w0 >> 22) & 31;
            if ((w0 >> 27) != 0x18 || op < 8 || op > 12) { fl[bj] |= 2; continue; }
            if ((w0 >> 8) & 1) off = w0 & 0xFF; else if ((w0 & 0xFF) == 0xFF && u->pc + 8 <= pg->code_bytes) mem_copy(&off, pg->code + u->pc + 4, 4); else { fl[bj] |= 2; continue; }
            u32 end = (off + (1u << (op - 8))) * 4; if (end > ce[bj]) ce[bj] = end; fl[bj] |= 1; }
        for (u32 j = 0; j < o->plan.nbind && j < NSH_MAXB; j++) { const UdrPlanBinding *pb = &o->plan.b[j]; x->b_bfl[j] = fl[j]; x->b_cext[j] = ce[j];
            int buf = pb->type != UDR_BIND_SAMPLED_IMAGE && pb->type != UDR_BIND_STORAGE_IMAGE && pb->type != UDR_BIND_COMBINED && pb->type != UDR_BIND_SAMPLER;
            x->b_bcls[j] = !buf ? 0 : (pb->access & (UDR_RES_WRITE | UDR_RES_ATOMIC)) ? 3 : fl[j] == 1 ? 1 : 2; }
    }
    if (g_w47_xrc) w47_xr_gcn(pg, r, o);   /* w47 EXACT check HOOK (one line, --ngf-c5-exact-check, dev, OFF): the GCN use list's reach per binding */
    udr_shaderc_free(o);
    return 1;
}
typedef struct NshWr { u64 key, total; u8 *buf; struct NshWr *next; u32 var; } NshWr;   /* var: N59 the variant slot (freed after its file is written) */   /* N57: one queued SPIR-V cache file */
enum { NSH_WQ_CAP = 64 << 20 };   /* N58: bytes the writer queue may hold; beyond it the caller writes synchronously (never drops) */
static NshWr *g_nsh_wq_h, *g_nsh_wq_t; static u64 g_nsh_wq_n, g_nsh_wq_hi, g_nsh_wq_queued, g_nsh_wq_done, g_nsh_wq_ticks, g_nsh_wq_bytes, g_nsh_wq_bytes_hi, g_nsh_wq_sync; static volatile u32 g_nsh_wq_busy;
static u8 *nsh_disk_rec(const NshReq *r, const NshVar *x, u64 *out_total);
static void nsh_disk_store(const NshReq *r, const NshVar *x) {
    u64 total = 0; u8 *buf = nsh_disk_rec(r, x, &total);
    if (!buf) { nsh_add(&g_nsh_disk_write_fail, 1); return; }
    /* N57: the file write is ASYNCHRONOUS (N56: synchronous per-variant writes, ~3-6 ms each, were 85-95 % of the translation
       thread's wall time and the whole cold-cache "pending translation" latency). The record is queued; nsh_wr_thread writes it
       and then marks the index entry. Records still queued at exit are lost: a partial cache is always valid (redone next time). */
    if (g_nsh_nowr) { free(buf); nsh_add(&g_nsh_wq_sync, 1); return; }   /* N129 test: --ngf-spv-nowrite */
    nsh_lock(); int full = g_nsh_wq_bytes + total > (u64)NSH_WQ_CAP; nsh_unlock();
    NshWr *q = full ? 0 : (NshWr *)malloc(sizeof *q);
    if (!q) {   /* queue at its bound (or no memory): SKIP this optional cache write - never stall translation; the variant stays
                   usable in memory and is translated again on a later launch */
        free(buf); nsh_add(&g_nsh_wq_sync, 1); return;
    }
    q->key = r->var_key; q->buf = buf; q->total = total; q->next = 0; q->var = r->var;
    nsh_lock();
    if (g_nsh_wq_t) g_nsh_wq_t->next = q; else g_nsh_wq_h = q; g_nsh_wq_t = q;
    g_nsh_wq_n++; g_nsh_wq_queued++; if (g_nsh_wq_n > g_nsh_wq_hi) g_nsh_wq_hi = g_nsh_wq_n;
    g_nsh_wq_bytes += total; if (g_nsh_wq_bytes > g_nsh_wq_bytes_hi) g_nsh_wq_bytes_hi = g_nsh_wq_bytes;
    nsh_unlock();
}
static u8 *nsh_disk_rec(const NshReq *r, const NshVar *x, u64 *out_total) {   /* the cache record (header, bindings, SPIR-V); malloc'd */
    NshFileHdr h; mem_fill(&h, 0, sizeof h); h.magic = NSH_MAGIC; h.ver = NSH_VER; h.stage = r->stage; h.nbind = x->nbind; h.nwords = x->nwords;
    u32 bd[8 * NSH_MAXB]; for (u32 j = 0; j < x->nbind; j++) { u32 *q = bd + 8 * j; const NshOrg *o = &x->org[j];
        q[0] = x->b_binding[j]; q[1] = x->b_type[j]; q[2] = x->b_access[j]; q[3] = (u32)o->src | (u32)o->kind << 8 | (u32)o->reg << 16 | (u32)o->dwords << 24; q[4] = (u32)o->api_slot | (u32)o->table_dword << 16; q[5] = o->lit[0]; q[6] = o->lit[1]; q[7] = 0x5D000000u | x->b_shm[j]; }   /* q[7] (C4c-4): 0x5D tag + shape relevance (0 in older files = full shape) */
    u64 total = sizeof h + 32ull * x->nbind + 4ull * x->nwords;
    u8 *buf = (u8 *)malloc(total); if (!buf) return 0;
    mem_copy(buf, &h, sizeof h); mem_copy(buf + sizeof h, bd, 32ull * x->nbind); mem_copy(buf + sizeof h + 32ull * x->nbind, x->words, 4ull * x->nwords);
    ((NshFileHdr *)buf)->sum = nsh_hb(0x53554dull, buf + sizeof h, total - sizeof h);   /* N58 */
    *out_total = total; return buf;
}
/* ---------------------------------------------------------------------------------------------- SP-1 first launch (--ngf-prepare, dev, default off)
   Recipes (Cache\ngf_recipes.bin): per translated variant what the translator needed, as native metadata only - the variant key,
   the program's code hash and length (never its code), stage, typed stage inputs, z options, binding base, the shape vector, the
   hash of the run-time fetch content (if any) and the hash of the SPIR-V it gave. A launch with a manifest + recipes and NO SPIR-V
   cache (a genuine first launch) finds the programs in the PLAYER'S OWN game files (eboot.bin, all_programs.prx,
   localcachepink\lumps\*.core; scanned on worker threads within a RAM budget, stopping once all are found), translates them on
   this machine and keeps a result only when its SPIR-V hash equals the recorded one (else the variant is translated at run time
   as before). A variant that needs the game's run-time fetch shader is not prepared from files (counted). Nothing from the game
   files is written anywhere except this machine's SPIR-V cache. */
typedef struct { u64 vkey, code_hash, whash, fetch_hash; u32 code_bytes, stage, fix_z, early_z, base, fetch_bytes, ty_nvgpr, ty_vcc, ty_nuser, ty_interp, nshp, rec_bytes; u8 in_loc[NSH_PS_MAXIN], in_fl[NSH_PS_MAXIN]; } NshRc;   /* then nshp * {u32 plan binding, u32 w[8]} */
typedef struct { u32 magic, ver, nsh_ver, policy, n, pad; u64 bytes, sum; } NshRcHdr;
typedef struct { u64 key, off; } NshRcx;
enum { NSH_RC_MAGIC = 0x4352474E, NSH_RC_N = 1 << 17 };
static u8 *g_nsh_rc; static u64 g_nsh_rc_n, g_nsh_rc_bytes, g_nsh_rc_cap; static NshRcx *g_nsh_rcx; static int g_nsh_rc_dirty; static char g_nsh_rc_path[NSH_PATH];
/* g_nsh_flc: 0 recorded this run, 1 loaded, 2 file rejected, 3 variants without a SPIR-V cache entry, 4 of them with a recipe, 5 need
   the run-time fetch shader, 6 programs wanted, 7 programs found, 8 OrbShdr footers seen, 9 files scanned, 10 bytes read, 11 bytes
   decompressed, 12 scan ms, 13 translated, 14 SPIR-V identical (cached), 15 differs (not cached), 16 translation failed, 17
   translate ms, 18 program not found, 19 scan threads, 20 peak scan RAM MB, 21 cache write failed, 22 files listed */
static NshRcx *nsh_rcx_slot(u64 k, int create) {
    if (!g_nsh_rcx || !k) return 0; u32 h = (u32)(k * 0x9E3779B97F4A7C15ull >> 40) & (NSH_RC_N - 1);
    for (u32 n = 0; n < NSH_RC_N; n++, h = (h + 1) & (NSH_RC_N - 1)) { NshRcx *e = &g_nsh_rcx[h]; if (e->key == k) return e; if (!e->key) { if (!create) return 0; e->key = k; e->off = ~0ull; return e; } }
    return 0;
}
static int nsh_rc_push(const NshRc *c, const u8 *shp) {   /* (g_nsh_lk held, or start-up) 1 added */
    NshRcx *x = nsh_rcx_slot(c->vkey, 1); if (!x || x->off != ~0ull || c->nshp > NSH_MAXB) return 0;
    u64 nb = sizeof *c + 36ull * c->nshp;
    if (g_nsh_rc_bytes + nb > g_nsh_rc_cap) { u64 nc = g_nsh_rc_cap ? g_nsh_rc_cap * 2 : (1ull << 20); while (nc < g_nsh_rc_bytes + nb) nc *= 2;
        u8 *p = (u8 *)realloc(g_nsh_rc, nc); if (!p) return 0; g_nsh_rc = p; g_nsh_rc_cap = nc; }
    NshRc t = *c; t.rec_bytes = (u32)nb; mem_copy(g_nsh_rc + g_nsh_rc_bytes, &t, sizeof t); if (c->nshp) mem_copy(g_nsh_rc + g_nsh_rc_bytes + sizeof t, shp, 36ull * c->nshp);
    x->off = g_nsh_rc_bytes; g_nsh_rc_bytes += nb; g_nsh_rc_n++; return 1;
}
/* n652 run-time fetch shaders: generated during play from the vertex layout, so they are not in the game's files. Keep each one (named by its
   hash) in this machine's cache, so that the next preparation can translate the variants that need it. Local data; never in a distributed seed. */
static void nsh_fetch_path(char *o, const char *dir, u64 h) { Sb a = {o, 0, NSH_PATH + 40}; sb_s(&a, dir); sb_s(&a, "/ngf_fetch"); o[a.n] = 0; if (dir == g_nsh_cache) plat_mkdir(o);
    char x[17]; nsh_hex16(x, h); sb_s(&a, "/"); sb_s(&a, x); sb_s(&a, ".bin"); o[a.n] = 0; }
static u8 *nsh_fetch_load(u64 h, u32 bytes) {
    for (int k = 0; k < 2; k++) { const char *dir = k ? g_nsh_seed : g_nsh_cache; if (!dir[0]) continue; char p[NSH_PATH + 40]; nsh_fetch_path(p, dir, h); u64 n = 0; u8 *f = (u8 *)plat_read_file(p, &n); if (!f) continue;
        u8 *r = n == bytes && nsh_hb(0x46455443ull, f, n) == h ? (u8 *)malloc(n) : 0; if (r) mem_copy(r, f, n); plat_free_pages(f); if (r) return r; }
    return 0;
}
static void nsh_rc_add(const NshReq *r, u64 wh) {   /* a variant was translated (translation thread, g_nsh_lk held) */
    g_nsh_rcdbg[4]++; if (!g_nsh_rcx) { g_nsh_rcdbg[5]++; return; } if (!wh) { g_nsh_rcdbg[6]++; return; } if (r->check == 2) { g_nsh_rcdbg[7]++; return; }
    const NshProg *pg = &g_nsh_prog[r->prog]; NshRc c; mem_fill(&c, 0, sizeof c);
    c.vkey = r->var_key; c.code_hash = pg->code_hash; c.code_bytes = pg->code_bytes; c.whash = wh; c.stage = r->stage; c.fix_z = r->fix_z; c.early_z = r->early_z | (r->mrt_int << 16); c.base = r->base;   /* w60_204: mrt_int in early_z bits 16-31 (0 without --ngf-mrt-int: the record layout is unchanged) */
    c.fetch_bytes = r->fetch ? r->fetch_bytes : 0; c.fetch_hash = c.fetch_bytes ? nsh_hb(0x46455443ull, r->fetch, r->fetch_bytes) : 0;
    if (c.fetch_bytes) { char p_[NSH_PATH + 40]; nsh_fetch_path(p_, g_nsh_cache, c.fetch_hash); if (plat_file_size(p_) != (i64)c.fetch_bytes) nsh_file_write2(p_, r->fetch, c.fetch_bytes, 0, 0); }
    c.ty_nvgpr = r->ty_nvgpr; c.ty_vcc = r->ty_vcc; c.ty_nuser = r->ty_nuser; c.ty_interp = r->ty_interp;
    for (u32 i = 0; i < NSH_PS_MAXIN; i++) { c.in_loc[i] = r->ty_in_loc[i]; c.in_fl[i] = r->ty_in_fl[i]; }
    static u8 sb[36 * NSH_MAXB]; u32 n = r->shp ? r->nshp : 0; if (n > NSH_MAXB) { g_nsh_rcdbg[8]++; return; } c.nshp = n;
    for (u32 j = 0; j < n; j++) { u32 b = r->shp_b[j]; mem_copy(sb + 36 * j, &b, 4); mem_copy(sb + 36 * j + 4, r->shp[j], 32); }
    if (nsh_rc_push(&c, sb)) { g_nsh_rc_dirty = 1; g_nsh_flc[0]++; } else g_nsh_rcdbg[9]++;
}
static void nsh_rc_load(void) {
    Sb a = {g_nsh_rc_path, 0, NSH_PATH}; sb_s(&a, g_nsh_rc_dir[0] ? g_nsh_rc_dir : g_nsh_cache); sb_s(&a, "/ngf_recipes.bin"); g_nsh_rc_path[a.n] = 0;
    if (!g_nsh_rcx) g_nsh_rcx = (NshRcx *)calloc(NSH_RC_N, sizeof(NshRcx)); if (!g_nsh_rcx) return;
    u64 n = 0; u8 *f = (u8 *)plat_read_file(g_nsh_rc_path, &n); if (!f) return;
    NshRcHdr h; mem_fill(&h, 0, sizeof h); if (n >= sizeof h) mem_copy(&h, f, sizeof h);
    if (n >= sizeof h && h.magic == NSH_RC_MAGIC && h.ver == 1 && h.nsh_ver == NSH_VER && h.policy == NSH_SHAPE_POLICY && sizeof h + h.bytes == n && nsh_hb(0x5243ull, f + sizeof h, h.bytes) == h.sum) {
        u64 o = sizeof h;
        while (o + sizeof(NshRc) <= n) { NshRc c; mem_copy(&c, f + o, sizeof c); u64 nb = sizeof c + 36ull * c.nshp;
            if (c.nshp > NSH_MAXB || c.rec_bytes != nb || o + nb > n) { g_nsh_flc[2]++; break; }
            if (nsh_rc_push(&c, f + o + sizeof c)) g_nsh_flc[1]++; o += nb; }
    } else g_nsh_flc[2]++;
    plat_free_pages(f);
}
static void nsh_seed_rc(void) {   /* n276 SEED: the seed's recipes; later saves go to our own cache */
    u64 own_ = g_nsh_flc[1]; mem_copy(g_nsh_rc_dir, g_nsh_seed, NSH_PATH); nsh_rc_load(); g_nsh_rc_dir[0] = 0; g_nsh_seedn[1] = g_nsh_flc[1] - own_; if (g_nsh_flc[1] > own_) g_nsh_rc_dirty = 1;
    Sb a = {g_nsh_rc_path, 0, NSH_PATH}; sb_s(&a, g_nsh_cache); sb_s(&a, "/ngf_recipes.bin"); g_nsh_rc_path[a.n] = 0;
}
static void nsh_rc_save(void) {   /* temp + rename (only when it grew) */
    if (!g_nsh_prep || !g_nsh_rcx) return;
    nsh_lock(); if (!g_nsh_rc_dirty) { nsh_unlock(); return; } g_nsh_rc_dirty = 0;
    u64 bytes = g_nsh_rc_bytes; u8 *b = (u8 *)malloc(bytes ? bytes : 1); if (!b) { g_nsh_rc_dirty = 1; nsh_unlock(); return; }
    mem_copy(b, g_nsh_rc, bytes); u32 cnt = (u32)g_nsh_rc_n; nsh_unlock();
    NshRcHdr h; mem_fill(&h, 0, sizeof h); h.magic = NSH_RC_MAGIC; h.ver = 1; h.nsh_ver = NSH_VER; h.policy = NSH_SHAPE_POLICY; h.n = cnt; h.bytes = bytes; h.sum = nsh_hb(0x5243ull, b, bytes);
    int ok_ = nsh_file_write2(g_nsh_rc_path, &h, sizeof h, b, bytes); free(b); g_nsh_rcsave = ok_ ? 1000000 + cnt : 2000000 + cnt;   /* n276b: last save result (1e6 + n = written, 2e6 + n = failed) */
}
/* the programs wanted: code hash -> the copy found in the player's files (read-only table during the scan; found claimed atomically) */
typedef struct { u64 hash; u8 *code; u32 bytes, need_bytes; volatile u32 found, pad; UdrShaderSig sig; u64 dpos; u32 fi, tlen, cont, lpad; } NshFlp;   /* n278: dpos/fi/tlen/cont = where the scan found it */
static NshFlp *g_nsh_flp; static u32 g_nsh_flp_cap;
/* n279 INVENTORY (--ngf-shader-inventory, dev, OFF): the scan reads EVERY file of the player's installation and lists every distinct
   shader program (code hash, length, footer type, where) - metadata only - to measure how much of the game's whole program set the
   recorded recipes cover. ngf_inventory.bin in the Cache folder. */
typedef struct { volatile u64 hash; u32 len, type, cnt, fi; u64 dpos; u32 nslots, cont; } NshInv;
enum { NSH_INV_N = 1 << 20 };
static NshInv *g_nsh_invt; static volatile u64 g_nsh_invn, g_nsh_invdup;
static void nsh_inv_put(u64 h, u32 len, const UdrShaderSig *sg, u32 fi, u64 dpos, u32 cont) {
    if (!g_nsh_invt || !h) return; u32 i = (u32)(h * 0x9E3779B97F4A7C15ull >> 40) & (NSH_INV_N - 1);
    for (u32 n = 0; n < NSH_INV_N; n++, i = (i + 1) & (NSH_INV_N - 1)) { NshInv *e = &g_nsh_invt[i]; u64 k = __atomic_load_n(&e->hash, __ATOMIC_ACQUIRE);
        if (k == h) { __atomic_add_fetch(&e->cnt, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_nsh_invdup, 1, __ATOMIC_RELAXED); return; }
        if (!k) { u64 z = 0; if (__atomic_compare_exchange_n(&e->hash, &z, h, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) { e->len = len; e->type = sg->program_type; e->nslots = sg->nslots; e->fi = fi; e->dpos = dpos; e->cont = cont; e->cnt = 1; __atomic_add_fetch(&g_nsh_invn, 1, __ATOMIC_RELAXED); return; }
            if (z == h) { __atomic_add_fetch(&e->cnt, 1, __ATOMIC_RELAXED); return; } } }
}
/* n278 SHLOC (with --ngf-prepare, dev): an index of WHERE each wanted shader program was found in the player's own files (file path
   relative to the game folder, file size, offset inside the file's data, length, code hash) - metadata only, never game bytes.
   The next first launch reads only those ranges (for a Decima container only the LZ4 blocks that cover the range), checks each
   program exactly as the scan does (footer parse + the code hash), and scans the files in full only for what is still missing.
   ngf_shloc.bin in the Cache folder (else the seed folder); unknown or mismatching entries are ignored (the full scan finds them). */
typedef struct { u64 hash, dpos, fsize; u32 need, tlen, cont, fidx, want, pad; } NshLoc;
typedef struct { u32 magic, ver, n, nf; u64 sum, pad; } NshLocHdr;
enum { NSH_LOC_MAGIC = 0x434C534E, NSH_LOC_NAME = 256 };
static NshLoc *g_nsh_loc; static u32 g_nsh_loc_n, g_nsh_loc_cap; static char (*g_nsh_locf)[NSH_LOC_NAME]; static u32 g_nsh_locf_n, g_nsh_locf_cap;
static int g_nsh_loc_dirty;   /* 0 entries loaded, 1 from (1 cache 2 seed), 2 programs looked up, 3 found by index, 4 index miss (bad / changed), 5 no entry, 6 files opened, 7 bytes read, 8 ms, 9 saved entries */
static char (*g_nsh_fl_f)[600]; static u32 g_nsh_fl_nf, g_nsh_fl_fcap; static volatile u32 g_nsh_fl_i, g_nsh_fl_left; static volatile u64 g_nsh_fl_mem; static u64 g_nsh_fl_budget;
static NshFlp *nsh_flp_slot(u64 h, int create) {
    if (!g_nsh_flp || !g_nsh_flp_cap) return 0;   /* n279 INVENTORY: the scan may run with no wanted table */
    u32 i = (u32)(h * 0x9E3779B97F4A7C15ull >> 40) & (g_nsh_flp_cap - 1);
    for (u32 n = 0; n < g_nsh_flp_cap; n++, i = (i + 1) & (g_nsh_flp_cap - 1)) { NshFlp *e = &g_nsh_flp[i]; if (e->hash == h) return e; if (!e->hash) { if (!create) return 0; e->hash = h; return e; } }
    return 0;
}
static u64 nsh_lz4(const u8 *s, u64 n, u8 *d, u64 dn) {   /* one LZ4 block (Decima containers); bytes written */
    u64 i = 0, o = 0;
    while (i < n) {
        u32 tok = s[i++]; u64 ll = tok >> 4;
        if (ll == 15) { u32 b; do { if (i >= n) return o; b = s[i++]; ll += b; } while (b == 255); }
        if (o + ll > dn || i + ll > n) return o;
        mem_copy(d + o, s + i, ll); o += ll; i += ll;
        if (i >= n || o >= dn) break;
        if (i + 2 > n) return o;
        u64 off = (u64)s[i] | (u64)s[i + 1] << 8; i += 2;
        u64 ml = tok & 15;
        if (ml == 15) { u32 b; do { if (i >= n) return o; b = s[i++]; ml += b; } while (b == 255); }
        ml += 4;
        if (!off || off > o || o + ml > dn) return o;
        for (u64 k = 0; k < ml; k++) d[o + k] = d[o + k - off];
        o += ml;
    }
    return o;
}
static u8 *nsh_fl_core(const u8 *d, u64 n, u64 *outlen) {   /* a Decima container -> its data (0: not one) */
    if (n < 32) return 0;
    u32 magic, bsz; u64 dlen; mem_copy(&magic, d, 4); mem_copy(&bsz, d + 4, 4); mem_copy(&dlen, d + 8, 8);
    if (magic != 0xCB10C183u || !bsz || bsz > (4u << 20) || dlen > (4ull << 30)) return 0;
    u32 nb = (u32)((dlen + bsz - 1) / bsz); if (32 + 4ull * nb > n) return 0;
    const u8 *cs = d + 32; u8 *out = (u8 *)plat_alloc_rw(dlen + 64); if (!out) return 0;
    u64 pos = 32 + 4ull * nb, o = 0;
    for (u32 b = 0; b < nb; b++) {
        u32 c; mem_copy(&c, cs + 4ull * b, 4); u64 want = (b + 1 < nb) ? bsz : dlen - (u64)b * bsz;
        if (c > (4u << 20) || pos + c > n) break;
        if (c == want) mem_copy(out + o, d + pos, want); else if (nsh_lz4(d + pos, c, out + o, want) != want) break;
        pos += c; o += want;
    }
    *outlen = o; return out;
}
static void nsh_fl_scan(const u8 *d, u64 n, u32 fi_, u32 cont_) {   /* every program footer in the data: the code exactly as nsh_prog_load reads it from memory */
    for (u64 p = 0; p + 40 <= n && g_nsh_fl_left; p++) {
        if (d[p] != 'O' || d[p + 1] != 'r' || d[p + 2] != 'b' || d[p + 3] != 'S' || d[p + 4] != 'h' || d[p + 5] != 'd' || d[p + 6] != 'r') continue;
        UdrShaderSig s; udr_u64 start;
        if (!udr_shader_sig_parse(d, p + 28, &s) || s.footer_pos != p || !s.code_bytes || (s.code_bytes & 3)) continue;
        if (!udr_shader_code_start(d, p + 28, &s, &start)) continue;
        nsh_add(&g_nsh_flc[8], 1);
        u64 span = p - start; if (span > 0x40000 || span < s.code_bytes || p + 32 > n) continue;
        u8 *t = (u8 *)malloc(span + 32); if (!t) continue; mem_copy(t, d + start, span + 32);   /* code .. footer + 4, as the memory read sees it */
        UdrShaderSig s2; if (!udr_shader_sig_parse(t, span + 32, &s2) || s2.code_bytes != s.code_bytes) { free(t); continue; }
        u32 len = s2.code_bytes, ext = g2s_code_extent((const u32 *)t, (u32)(span / 4)); if (ext > len && ext <= span) len = ext;   /* N43, as nsh_prog_load */
        u64 h = nsh_hb(0x4e475348ull, t, len); if (g_nsh_invt) nsh_inv_put(h, len, &s2, fi_, start, cont_); NshFlp *e = nsh_flp_slot(h, 0);
        if (!e || e->need_bytes != len || __atomic_exchange_n(&e->found, 1, __ATOMIC_ACQ_REL)) { free(t); continue; }
        e->code = t; e->bytes = len; e->sig = s2; e->dpos = start; e->tlen = (u32)(span + 32); e->fi = fi_; e->cont = cont_ ? 1 : 0; g_nsh_loc_dirty = 1;   /* n278 */
        __atomic_sub_fetch(&g_nsh_fl_left, 1, __ATOMIC_ACQ_REL); nsh_add(&g_nsh_flc[7], 1);
    }
}
static WINAPI u32 nsh_fl_thread(void *arg) {
    (void)arg;
    for (;;) {
        if (!__atomic_load_n(&g_nsh_fl_left, __ATOMIC_ACQUIRE)) break;
        u32 i = __atomic_fetch_add(&g_nsh_fl_i, 1, __ATOMIC_RELAXED); if (i >= g_nsh_fl_nf) break;
        i64 fs = plat_file_size(g_nsh_fl_f[i]); if (fs <= 0) continue;
        u64 need = 3ull * (u64)fs;   /* the file + its data (LZ4 ~2x) */
        for (;;) { u64 m = __atomic_load_n(&g_nsh_fl_mem, __ATOMIC_ACQUIRE);
            if (m == 0 || m + need <= g_nsh_fl_budget) { if (__atomic_compare_exchange_n(&g_nsh_fl_mem, &m, m + need, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) { nsh_max(&g_nsh_flc[20], (m + need) >> 20); break; } continue; }
            plat_sleep_ms(2); }
        u64 n = 0; u8 *d = (u8 *)plat_read_file(g_nsh_fl_f[i], &n);
        if (d) { nsh_add(&g_nsh_flc[9], 1); nsh_add(&g_nsh_flc[10], n);
            u64 dn = 0; u8 *dec = nsh_fl_core(d, n, &dn);
            if (dec) { plat_free_pages(d); d = 0; nsh_add(&g_nsh_flc[11], dn); nsh_fl_scan(dec, dn, i, 1); plat_free_pages(dec); } else nsh_fl_scan(d, n, i, 0);
            if (d) plat_free_pages(d); }
        __atomic_sub_fetch(&g_nsh_fl_mem, need, __ATOMIC_ACQ_REL);
    }
    return 0;
}
static void nsh_fl_add_file(const char *path) {
    if (g_nsh_fl_nf == g_nsh_fl_fcap) { u32 nc = g_nsh_fl_fcap ? g_nsh_fl_fcap * 2 : 256; char (*p)[600] = (char (*)[600])realloc(g_nsh_fl_f, 600ull * nc); if (!p) return; g_nsh_fl_f = p; g_nsh_fl_fcap = nc; }
    u32 k = 0; while (path[k] && k < 599) { g_nsh_fl_f[g_nsh_fl_nf][k] = path[k]; k++; } g_nsh_fl_f[g_nsh_fl_nf][k] = 0; g_nsh_fl_nf++;
}
static void nsh_fl_dir_cb(const char *name, void *ctx) { char p[1200]; path_join(p, (const char *)ctx, name); nsh_fl_add_file(p); }
static u32 nsh_locf_get(const char *rel, int create) {   /* file table index (~0u: none) */
    for (u32 i = 0; i < g_nsh_locf_n; i++) if (str_eq(g_nsh_locf[i], rel)) return i;
    if (!create) return ~0u;
    if (g_nsh_locf_n == g_nsh_locf_cap) { u32 nc = g_nsh_locf_cap ? g_nsh_locf_cap * 2 : 64; char (*p)[NSH_LOC_NAME] = (char (*)[NSH_LOC_NAME])realloc(g_nsh_locf, (u64)NSH_LOC_NAME * nc); if (!p) return ~0u; g_nsh_locf = p; g_nsh_locf_cap = nc; }
    mem_fill(g_nsh_locf[g_nsh_locf_n], 0, NSH_LOC_NAME);   /* n281 AUDIT FIX: the whole name slot is zeroed - the seed audit found uninitialised heap bytes (game code fragments) after the name */
    u32 k = 0; while (rel[k] && k + 1 < NSH_LOC_NAME) { g_nsh_locf[g_nsh_locf_n][k] = rel[k]; k++; } g_nsh_locf[g_nsh_locf_n][k] = 0; return g_nsh_locf_n++;
}
static NshLoc *nsh_loc_find(u64 h) { for (u32 i = 0; i < g_nsh_loc_n; i++) if (g_nsh_loc[i].hash == h) return &g_nsh_loc[i]; return 0; }
static void nsh_loc_put(const NshLoc *l) {
    NshLoc *e = nsh_loc_find(l->hash); if (e) { *e = *l; return; }
    if (g_nsh_loc_n == g_nsh_loc_cap) { u32 nc = g_nsh_loc_cap ? g_nsh_loc_cap * 2 : 1024; NshLoc *p = (NshLoc *)realloc(g_nsh_loc, sizeof(NshLoc) * nc); if (!p) return; g_nsh_loc = p; g_nsh_loc_cap = nc; }
    g_nsh_loc[g_nsh_loc_n++] = *l;
}
static const char *nsh_loc_rel(const char *full) {   /* the path relative to the game folder (0: outside it) */
    if (!g_game_dir) return 0; u32 k = 0; while (g_game_dir[k]) { char a = g_game_dir[k], b = full[k]; if (a >= 'A' && a <= 'Z') a += 32; if (b >= 'A' && b <= 'Z') b += 32; if (a == '\\') a = '/'; if (b == '\\') b = '/'; if (a != b) return 0; k++; }
    while (full[k] == '/' || full[k] == '\\') k++; return full + k;
}
static int nsh_loc_load(const char *dir) {
    if (!dir || !dir[0]) return 0; char p[NSH_PATH + 32]; Sb a = {p, 0, sizeof p}; sb_s(&a, dir); sb_s(&a, "/ngf_shloc.bin"); p[a.n] = 0;
    u64 n = 0; u8 *f = (u8 *)plat_read_file(p, &n); if (!f) return 0;
    NshLocHdr h; int ok = 0; mem_fill(&h, 0, sizeof h); if (n >= sizeof h) mem_copy(&h, f, sizeof h);
    u64 need = sizeof h + (u64)h.nf * NSH_LOC_NAME + (u64)h.n * sizeof(NshLoc);
    if (n >= sizeof h && h.magic == NSH_LOC_MAGIC && h.ver == 1 && h.nf < 65536 && h.n < (1u << 22) && need == n && nsh_hb(0x4C4F43ull, f + sizeof h, n - sizeof h) == h.sum) {
        const char (*fn)[NSH_LOC_NAME] = (const char (*)[NSH_LOC_NAME])(f + sizeof h); const NshLoc *e = (const NshLoc *)(f + sizeof h + (u64)h.nf * NSH_LOC_NAME);
        for (u32 i = 0; i < h.n; i++) { if (e[i].fidx >= h.nf) continue; char nm[NSH_LOC_NAME]; mem_copy(nm, fn[e[i].fidx], NSH_LOC_NAME); nm[NSH_LOC_NAME - 1] = 0;
            NshLoc l = e[i]; l.want = 0; l.pad = 0; l.fidx = nsh_locf_get(nm, 1); if (l.fidx == ~0u) continue; nsh_loc_put(&l); }
        ok = 1; }
    plat_free_pages(f); return ok;
}
static void nsh_loc_save(void) {
    if (!g_nsh_loc_n || !g_nsh_cache[0]) return;
    u64 bytes = (u64)g_nsh_locf_n * NSH_LOC_NAME + (u64)g_nsh_loc_n * sizeof(NshLoc); u8 *b = (u8 *)calloc(1, bytes ? bytes : 1); if (!b) return;
    mem_copy(b, g_nsh_locf, (u64)g_nsh_locf_n * NSH_LOC_NAME); mem_copy(b + (u64)g_nsh_locf_n * NSH_LOC_NAME, g_nsh_loc, (u64)g_nsh_loc_n * sizeof(NshLoc));
    NshLocHdr h; mem_fill(&h, 0, sizeof h); h.magic = NSH_LOC_MAGIC; h.ver = 1; h.n = g_nsh_loc_n; h.nf = g_nsh_locf_n; h.sum = nsh_hb(0x4C4F43ull, b, bytes);
    char p[NSH_PATH + 32]; Sb a = {p, 0, sizeof p}; sb_s(&a, g_nsh_cache); sb_s(&a, "/ngf_shloc.bin"); p[a.n] = 0;
    if (nsh_file_write2(p, &h, sizeof h, b, bytes)) g_nsh_locc[9] = g_nsh_loc_n; free(b);
}
static int nsh_read_at(void *fh, u64 off, void *dst, u64 n) {
    if (hf_seek(fh, (i64)off, 0) != (i64)off) return 0; u64 tot = 0; u32 got;
    while (tot < n && ReadFile(fh, (u8 *)dst + tot, (u32)(n - tot > 0x40000000 ? 0x40000000 : n - tot), &got, 0) && got) tot += got;
    nsh_add(&g_nsh_locc[7], tot); return tot == n;
}
static int nsh_loc_take(NshFlp *e, u8 *t, u32 tlen) {   /* t = code .. footer + 4 (owned): checked exactly as the scan */
    u32 span = tlen - 32; UdrShaderSig s2;
    if (tlen < 64 || !udr_shader_sig_parse(t, tlen, &s2) || !s2.code_bytes || (s2.code_bytes & 3) || s2.code_bytes > span) { free(t); return 0; }   /* as the scan's second parse; the code hash below decides */
    u32 len = s2.code_bytes, ext = g2s_code_extent((const u32 *)t, span / 4); if (ext > len && ext <= span) len = ext;
    if (len != e->need_bytes || nsh_hb(0x4e475348ull, t, len) != e->hash || __atomic_exchange_n(&e->found, 1, __ATOMIC_ACQ_REL)) { free(t); return 0; }
    e->code = t; e->bytes = len; e->sig = s2; __atomic_sub_fetch(&g_nsh_fl_left, 1, __ATOMIC_ACQ_REL); nsh_add(&g_nsh_flc[7], 1); return 1;
}
static volatile u32 g_nsh_loc_i;
static WINAPI u32 nsh_loc_thread(void *arg) {   /* one file of the index at a time: read only the programs' ranges */
    (void)arg;
    for (;;) {
        u32 fi = __atomic_fetch_add(&g_nsh_loc_i, 1, __ATOMIC_RELAXED); if (fi >= g_nsh_locf_n) break;
        u32 cnt = 0; for (u32 k = 0; k < g_nsh_loc_n; k++) if (g_nsh_loc[k].fidx == fi && g_nsh_loc[k].want) cnt++;
        if (!cnt) continue;
        char full[1200]; path_join(full, g_game_dir, g_nsh_locf[fi]);
        void *fh = lp_CreateFile(full, 0x80000000u, 1, 3, 0x80); if (fh == (void *)-1) { nsh_add(&g_nsh_locc[4], cnt); continue; }
        nsh_add(&g_nsh_locc[6], 1); i64 fsz = 0; GetFileSizeEx(fh, &fsz);
        u32 *ctab = 0; u64 *cpos = 0; u32 bsz = 0, nb = 0; u64 dlen = 0; int cont_ok = 0;
        for (u32 k = 0; k < g_nsh_loc_n; k++) { NshLoc *l = &g_nsh_loc[k]; if (l->fidx != fi || !l->want) continue;
            NshFlp *e = nsh_flp_slot(l->hash, 0); if (!e || e->found) continue;
            if ((u64)fsz != l->fsize || l->tlen < 64 || l->tlen > 0x40000 + 32) { nsh_add(&g_nsh_locc[4], 1); continue; }
            u8 *t = (u8 *)malloc(l->tlen); if (!t) continue; int got = 0;
            if (!l->cont) got = nsh_read_at(fh, l->dpos, t, l->tlen);
            else {
                if (!ctab && !cont_ok) { u8 hd[32]; cont_ok = -1;
                    if (nsh_read_at(fh, 0, hd, 32)) { u32 magic; mem_copy(&magic, hd, 4); mem_copy(&bsz, hd + 4, 4); mem_copy(&dlen, hd + 8, 8);
                        if (magic == 0xCB10C183u && bsz && bsz <= (4u << 20) && dlen <= (4ull << 30)) { nb = (u32)((dlen + bsz - 1) / bsz);
                            ctab = (u32 *)malloc(4ull * nb + 4); cpos = (u64 *)malloc(8ull * nb + 8);
                            if (ctab && cpos && nsh_read_at(fh, 32, ctab, 4ull * nb)) { u64 p = 32 + 4ull * nb; for (u32 b = 0; b < nb; b++) { cpos[b] = p; p += ctab[b]; } cont_ok = 1; } } } }
                if (cont_ok == 1 && l->dpos + l->tlen <= dlen) {
                    u32 b0 = (u32)(l->dpos / bsz), b1 = (u32)((l->dpos + l->tlen - 1) / bsz); u64 o0 = (u64)b0 * bsz, ol = (u64)(b1 - b0 + 1) * bsz;
                    u8 *dec = (u8 *)malloc(ol + 64), *cb = (u8 *)malloc((u64)bsz + 64); u64 o = 0; int bad = !dec || !cb;
                    for (u32 b = b0; !bad && b <= b1; b++) { u64 want = (b + 1 < nb) ? bsz : dlen - (u64)b * bsz; u32 c = ctab[b];
                        if (c > (4u << 20) || c > bsz + 64 || !nsh_read_at(fh, cpos[b], cb, c)) { bad = 1; break; }
                        if (c == want) mem_copy(dec + o, cb, want); else if (nsh_lz4(cb, c, dec + o, want) != want) { bad = 1; break; }
                        o += want; }
                    if (!bad && l->dpos - o0 + l->tlen <= o) { mem_copy(t, dec + (l->dpos - o0), l->tlen); got = 1; }
                    free(dec); free(cb); }
            }
            if (got && nsh_loc_take(e, t, l->tlen)) { e->dpos = l->dpos; e->tlen = l->tlen; e->fi = ~0u; nsh_add(&g_nsh_locc[3], 1); }
            else { if (!got) free(t); nsh_add(&g_nsh_locc[4], 1); }
        }
        free(ctab); free(cpos); CloseHandle(fh);
    }
    return 0;
}
static void nsh_inv_run(u32 nt) {   /* n279 INVENTORY: start-up, dev; blocking (reads the whole installation once) */
    if (!g_game_dir) { say("  n279 INVENTORY: no game folder - skipped\n"); return; }
    g_nsh_invt = (NshInv *)calloc(NSH_INV_N, sizeof(NshInv)); if (!g_nsh_invt) { say("  n279 INVENTORY: no memory - skipped\n"); return; }
    u64 t0 = plat_ticks(); char p[1200];
    path_join(p, g_game_dir, "eboot.bin"); nsh_fl_add_file(p); path_join(p, g_game_dir, "all_programs.prx"); nsh_fl_add_file(p);
    path_join(p, g_game_dir, "localcachepink/lumps"); plat_list_files(p, nsh_fl_dir_cb, p);
    { u64 av = plat_commit_avail() / 4; g_nsh_fl_budget = av < (3ull << 30) ? av : (3ull << 30); if (g_nsh_fl_budget < (1ull << 30)) g_nsh_fl_budget = 1ull << 30; }
    u64 f9 = g_nsh_flc[9], f10 = g_nsh_flc[10], f8 = g_nsh_flc[8];
    g_nsh_fl_left = 0x7FFFFFFFu; u32 st = nt > 8 ? 8 : nt; if (!st) st = 1;
    { void *th[8]; u32 k = 0; g_nsh_fl_i = 0;
      for (u32 i = 0; i < st; i++) { void *h = CreateThread(0, 1u << 20, (void *)nsh_fl_thread, 0, 0, 0); if (h) th[k++] = h; }
      if (!k) nsh_fl_thread(0);
      for (u32 i = 0; i < k; i++) { while (WaitForSingleObject(th[i], 100) == 0x102) nui_tick("READING GAME FILES", g_nsh_fl_i, g_nsh_fl_nf, 0); CloseHandle(th[i]); } }
    g_nsh_fl_left = 0; u64 ms = nsh_ms(plat_ticks() - t0);
    u64 bt[16], btc[16], bytes = 0, inexe = 0; mem_fill(bt, 0, sizeof bt); mem_fill(btc, 0, sizeof btc);
    /* coverage: the distinct programs of the recipes held (this cache + seed) */
    u64 rc_prog = 0, rc_in = 0, rc_vs = 0, rc_ps = 0; u64 *seen = (u64 *)calloc(1u << 16, 8);
    for (u64 o = 0; seen && o + sizeof(NshRc) <= g_nsh_rc_bytes; ) { NshRc c; mem_copy(&c, g_nsh_rc + o, sizeof c); if (!c.rec_bytes) break; o += c.rec_bytes;
        u32 j = (u32)(c.code_hash * 0x9E3779B97F4A7C15ull >> 48); int dup = 0; for (u32 n = 0; n < (1u << 16); n++, j = (j + 1) & 0xFFFF) { if (seen[j] == c.code_hash) { dup = 1; break; } if (!seen[j]) { seen[j] = c.code_hash; break; } }
        if (dup) continue; rc_prog++; if (c.stage == UDRC_VS) rc_vs++; else if (c.stage == UDRC_PS) rc_ps++;
        u32 i = (u32)(c.code_hash * 0x9E3779B97F4A7C15ull >> 40) & (NSH_INV_N - 1);
        for (u32 n = 0; n < NSH_INV_N; n++, i = (i + 1) & (NSH_INV_N - 1)) { if (g_nsh_invt[i].hash == c.code_hash) { rc_in++; btc[g_nsh_invt[i].type & 15]++; break; } if (!g_nsh_invt[i].hash) break; } }
    free(seen);
    u32 nrec = 0; for (u32 i = 0; i < NSH_INV_N; i++) { NshInv *e = &g_nsh_invt[i]; if (!e->hash) continue; nrec++; bt[e->type & 15]++; bytes += e->len; if (e->fi < 2) inexe++; }
    /* the inventory file (metadata only: hash, length, footer type, slot count, occurrences, file + offset) */
    { u64 nb = (u64)nrec * sizeof(NshInv); NshInv *b = (NshInv *)malloc(nb ? nb : 1); u32 k = 0;
      if (b) { for (u32 i = 0; i < NSH_INV_N; i++) if (g_nsh_invt[i].hash) b[k++] = g_nsh_invt[i];
        char ip[NSH_PATH + 32]; Sb a = {ip, 0, sizeof ip}; sb_s(&a, g_nsh_cache); sb_s(&a, "/ngf_inventory.bin"); ip[a.n] = 0; u32 hd[4] = {0x564E494E, 1, k, (u32)g_nsh_fl_nf};
        nsh_file_write2(ip, hd, sizeof hd, b, nb); free(b); } }
    say("  n279 INVENTORY (--ngf-shader-inventory, dev): files "); say_dec((i64)(g_nsh_flc[9] - f9)); say(" of "); say_dec((i64)g_nsh_fl_nf); say(", read "); say_dec((i64)((g_nsh_flc[10] - f10) >> 20)); say(" MB in "); say_dec((i64)ms);
    say(" ms; program footers "); say_dec((i64)(g_nsh_flc[8] - f8)); say(", DISTINCT programs "); say_dec((i64)nrec); say(" ("); say_dec((i64)(bytes >> 20)); say(" MB of code; in eboot / all_programs.prx "); say_dec((i64)inexe); say(")\n    by footer type:");
    for (u32 t = 0; t < 16; t++) if (bt[t]) { say(" t"); say_dec(t); say(" "); say_dec((i64)bt[t]); say(" (recorded "); say_dec((i64)btc[t]); say(")"); }
    say("\n    COVERAGE: distinct programs in the recipes held "); say_dec((i64)rc_prog); say(" (VS "); say_dec((i64)rc_vs); say(", PS "); say_dec((i64)rc_ps); say("), of them in the inventory "); say_dec((i64)rc_in);
    say(" -> "); say_dec(nrec ? (i64)(rc_in * 10000 / nrec) : 0); say(" / 10000 of the distinct programs on disk have a recorded recipe\n");
    free(g_nsh_invt); g_nsh_invt = 0; free(g_nsh_fl_f); g_nsh_fl_f = 0; g_nsh_fl_nf = g_nsh_fl_fcap = 0;
}
static void nsh_fl_run(u32 nt, const u64 *vk, const u8 *vst, u32 nv) {   /* start-up, before the variant phase; single-threaded except the scan */
    if (!g_nsh_rcx || !g_nsh_rc_n || !nv) return;
    u32 *want = (u32 *)calloc(nv, 4); if (!want) return; u32 nw = 0;
    for (u32 i = 0; i < nv; i++) {   /* the variants with no SPIR-V cache entry (pack or file) */
        if (g_nsh_pack) { u64 pn = 0; u8 *pr = nsh_pack_get(vk[i], &pn); if (pr) { free(pr); continue; } }
        char path[NSH_PATH + 24]; nsh_path(path, vk[i]); if (plat_file_size(path) > 0) continue;
        g_nsh_flc[3]++; NshRcx *x = nsh_rcx_slot(vk[i], 0); if (!x || x->off == ~0ull) continue;
        NshRc c; mem_copy(&c, g_nsh_rc + x->off, sizeof c); if (c.stage != vst[i]) continue;
        g_nsh_flc[4]++; if (c.fetch_bytes) { u8 *fb = nsh_fetch_load(c.fetch_hash, c.fetch_bytes); if (!fb) { g_nsh_flc[5]++; continue; } free(fb); }
        want[nw++] = i; }
    if (!nw) { free(want); return; }
    g_nsh_flp_cap = 1; while (g_nsh_flp_cap < 2 * nw + 16) g_nsh_flp_cap *= 2;
    g_nsh_flp = (NshFlp *)calloc(g_nsh_flp_cap, sizeof(NshFlp)); if (!g_nsh_flp) { free(want); return; }
    for (u32 k = 0; k < nw; k++) { NshRcx *x = nsh_rcx_slot(vk[want[k]], 0); NshRc c; mem_copy(&c, g_nsh_rc + x->off, sizeof c);
        NshFlp *e = nsh_flp_slot(c.code_hash, 1); if (e && !e->need_bytes) { e->need_bytes = c.code_bytes; g_nsh_flc[6]++; } }
    g_nsh_fl_left = (u32)g_nsh_flc[6];
    u64 t0 = plat_ticks();
    if (!g_nsh_noloc && g_game_dir) {   /* n278 SHLOC: the indexed lookup first (hash-verified); the full scan below only for what is still missing */
        u64 tl0 = plat_ticks();
        if (!g_nsh_loc_n) { if (nsh_loc_load(g_nsh_cache)) g_nsh_locc[1] = 1; else if (g_nsh_seed[0] && nsh_loc_load(g_nsh_seed)) { g_nsh_locc[1] = 2; g_nsh_loc_dirty = 1; } }
        g_nsh_locc[0] = g_nsh_loc_n;
        for (u32 i = 0; i < g_nsh_flp_cap; i++) { NshFlp *e = &g_nsh_flp[i]; if (!e->hash || !e->need_bytes) continue; g_nsh_locc[2]++; e->fi = ~0u;
            NshLoc *l = nsh_loc_find(e->hash); if (l && l->need == e->need_bytes) l->want = 1; else g_nsh_locc[5]++; }
        if (g_nsh_loc_n) { u32 lt = nt > 8 ? 8 : nt; if (!lt) lt = 1; void *th[8]; u32 k = 0; g_nsh_loc_i = 0;
            for (u32 i = 0; i < lt; i++) { void *h = CreateThread(0, 1u << 20, (void *)nsh_loc_thread, 0, 0, 0); if (h) th[k++] = h; }
            if (!k) nsh_loc_thread(0);
            for (u32 i = 0; i < k; i++) { WaitForSingleObject(th[i], 0xFFFFFFFFu); CloseHandle(th[i]); }
            for (u32 i = 0; i < g_nsh_loc_n; i++) g_nsh_loc[i].want = 0; }
        g_nsh_locc[8] = nsh_ms(plat_ticks() - tl0);
    }
    if (g_nsh_fl_left) {   /* n278: the full scan only when something is still missing */
    if (g_game_dir) { char p[1200];   /* the player's own files: the executables first (few, small), then the lumps */
        path_join(p, g_game_dir, "eboot.bin"); nsh_fl_add_file(p); path_join(p, g_game_dir, "all_programs.prx"); nsh_fl_add_file(p);
        path_join(p, g_game_dir, "localcachepink/lumps"); plat_list_files(p, nsh_fl_dir_cb, p); }
    g_nsh_flc[22] = g_nsh_fl_nf;
    { u64 av = plat_commit_avail() / 4; g_nsh_fl_budget = av < (3ull << 30) ? av : (3ull << 30); if (g_nsh_fl_budget < (1ull << 30)) g_nsh_fl_budget = 1ull << 30; }
    u32 st = nt > 8 ? 8 : nt; if (!st) st = 1; g_nsh_flc[19] = st;
    { void *th[8]; u32 k = 0; g_nsh_fl_i = 0;
      for (u32 i = 0; i < st; i++) { void *h = CreateThread(0, 1u << 20, (void *)nsh_fl_thread, 0, 0, 0); if (h) th[k++] = h; }
      if (!k) nsh_fl_thread(0);
      for (u32 i = 0; i < k; i++) { while (WaitForSingleObject(th[i], 100) == 0x102) nui_tick("READING GAME FILES", g_nsh_fl_i, g_nsh_fl_nf, 0); CloseHandle(th[i]); } }
    }   /* n278 */
    if (!g_nsh_noloc) {   /* n278 SHLOC: record where the scan found programs (relative path, size, offset, length - no game bytes) */
        for (u32 i = 0; i < g_nsh_flp_cap; i++) { NshFlp *e = &g_nsh_flp[i]; if (!e->code || e->fi == ~0u || e->fi >= g_nsh_fl_nf) continue;
            const char *rel = nsh_loc_rel(g_nsh_fl_f[e->fi]); if (!rel) continue; i64 fs = plat_file_size(g_nsh_fl_f[e->fi]); if (fs <= 0) continue;
            NshLoc l; mem_fill(&l, 0, sizeof l); l.hash = e->hash; l.dpos = e->dpos; l.fsize = (u64)fs; l.need = e->need_bytes; l.tlen = e->tlen; l.cont = e->cont; l.fidx = nsh_locf_get(rel, 1);
            if (l.fidx != ~0u) { nsh_loc_put(&l); g_nsh_loc_dirty = 1; } }
        if (g_nsh_loc_dirty) { nsh_loc_save(); g_nsh_loc_dirty = 0; }
    }
    u64 t1 = plat_ticks(); g_nsh_flc[12] = nsh_ms(t1 - t0);
    UdrShadercOut *so0 = g_nsh_so; if (!g_nsh_so) g_nsh_so = (UdrShadercOut *)calloc(1, sizeof *g_nsh_so);
    if (g_nsh_so) for (u32 k = 0; k < nw; k++) {   /* translate (the translator is not thread-safe: one thread) */
        NshRcx *x = nsh_rcx_slot(vk[want[k]], 0); NshRc c; mem_copy(&c, g_nsh_rc + x->off, sizeof c); const u8 *shp = g_nsh_rc + x->off + sizeof c;
        NshFlp *e = nsh_flp_slot(c.code_hash, 0); if (!e || !e->code) { g_nsh_flc[18]++; continue; }
        NshProg pg; mem_fill(&pg, 0, sizeof pg); pg.code = e->code; pg.code_bytes = e->bytes; pg.sig = e->sig; pg.code_hash = c.code_hash;
        { u32 cp, reg; pg.fetch_reg = udr_res_find_fetch_call(pg.code, pg.code_bytes, &cp, &reg) ? (int)reg : -1; }
        NshReq r; mem_fill(&r, 0, sizeof r); r.var_key = c.vkey; r.stage = c.stage; r.fix_z = c.fix_z; r.early_z = c.early_z & 0xFFFF; r.mrt_int = c.early_z >> 16; r.base = c.base;
        r.ty = 1; r.ty_nvgpr = c.ty_nvgpr; r.ty_vcc = c.ty_vcc; r.ty_nuser = c.ty_nuser; r.ty_interp = c.ty_interp;
        for (u32 i = 0; i < NSH_PS_MAXIN; i++) { r.ty_in_loc[i] = c.in_loc[i]; r.ty_in_fl[i] = c.in_fl[i]; }
        u32 (*sw)[8] = 0;
        if (c.nshp) { sw = (u32 (*)[8])malloc(32ull * c.nshp); if (!sw) { g_nsh_flc[16]++; continue; }
            for (u32 j = 0; j < c.nshp; j++) { u32 b; mem_copy(&b, shp + 36ull * j, 4); r.shp_b[j] = (u16)b; mem_copy(sw[j], shp + 36ull * j + 4, 32); }
            r.nshp = c.nshp; r.shp = sw; r.shaped = 1; }
        NshVar v; mem_fill(&v, 0, sizeof v); char err[160]; err[0] = 0; int sf = 0;
        u8 *fb = 0; if (c.fetch_bytes) { fb = nsh_fetch_load(c.fetch_hash, c.fetch_bytes); r.fetch = fb; r.fetch_bytes = c.fetch_bytes; }
        int ok = nsh_translate_pg(&pg, &r, &v, err, &sf); free(sw); free(fb);
        if (!(k & 15)) nui_tick("TRANSLATING SHADERS", k, nw, 0);
        if (!ok) { g_nsh_flc[16]++; continue; }
        g_nsh_flc[13]++;
        if (nsh_hb(0x57484153ull, v.words, 4ull * v.nwords) != c.whash) { g_nsh_flc[15]++; free(v.words); continue; }   /* never a different shader */
        g_nsh_flc[14]++;
        u64 total = 0; u8 *buf = nsh_disk_rec(&r, &v, &total); free(v.words);
        char path[NSH_PATH + 24]; nsh_path(path, c.vkey);
        int wok = buf && (g_nsh_pack ? nsh_pack_put(c.vkey, buf, total) : nsh_file_write2(path, buf, total, 0, 0));   /* (the writer thread is not running yet) */
        if (wok) { NshDisk *d = nsh_disk_find(c.vkey, 1); if (d) { if (d->state != 1) g_nsh_disk_bytes += total; d->state = 1; d->bytes = (u32)total; g_nsh_idx_dirty = 1; } }
        else g_nsh_flc[21]++;
        free(buf);
    }
    if (!so0 && g_nsh_so) { free(g_nsh_so); g_nsh_so = 0; }   /* (the translation thread allocates its own) */
    g_nsh_flc[17] = nsh_ms(plat_ticks() - t1);
    for (u32 i = 0; i < g_nsh_flp_cap; i++) free(g_nsh_flp[i].code);
    free(g_nsh_flp); g_nsh_flp = 0; free(g_nsh_fl_f); g_nsh_fl_f = 0; g_nsh_fl_nf = g_nsh_fl_fcap = 0; free(want);
}
static u64 g_nsh_wq_drain_ms, g_nsh_wq_freed;
static WINAPI u32 nsh_wr_thread(void *arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), -2);   /* below the translation thread */
    NgfTag *tg = ngf_ttag("SPIR-V cache writer");
    u64 pc_t = plat_ticks();
    for (;;) {
        /* REGRESSION GUARD PERF-PCSAVE (n652): the driver cache was written only at a clean exit (a killed or crashed run lost it). Every 3 minutes,
           when it has grown by 1 MB or more. */
        if (g_nsh_pcache && plat_ticks() - pc_t > 180 * plat_ticks_per_sec()) { pc_t = plat_ticks(); u64 n_ = udr_pcache_data(g_nsh_dev, g_nsh_pcache, 0, 0);
            if (n_ > (g_nsh_pc_last_n ? g_nsh_pc_last_n : g_nsh_pc_loaded_bytes) + (1u << 20)) nsh_pc_save(); }
        if (g_nui_done == 1) { static u64 h_; if (!h_) h_ = plat_ticks(); else if (plat_ticks() - h_ > 10 * plat_ticks_per_sec()) { g_nui_done = 2; nui_state("10 s after preparation"); } }
        { static u64 is_; if (g_nsh_ir_dirty && plat_ticks() - is_ > 2 * plat_ticks_per_sec()) { is_ = plat_ticks(); nsh_ir_save(); } }
        nsh_lock(); NshWr *q = g_nsh_wq_h; if (q) { g_nsh_wq_h = q->next; if (!g_nsh_wq_h) g_nsh_wq_t = 0; g_nsh_wq_n--; g_nsh_wq_busy = 1; } nsh_unlock();
        tg->iters++; if (!q) { tg->sleeps++; plat_sleep_ms(5); continue; }
        tg->jobs++; u64 tb0 = __builtin_ia32_rdtsc();
        char path[NSH_PATH + 24]; nsh_path(path, q->key);
        u64 t0 = plat_ticks();
        int ok = g_nsh_pack ? nsh_pack_put(q->key, q->buf, q->total) : nsh_file_write2(path, q->buf, q->total, 0, 0);
        nsh_add(&g_nsh_wq_ticks, plat_ticks() - t0);
        nsh_lock();
        if (ok) { NshDisk *d = nsh_disk_find(q->key, 1); if (d) { if (d->state != 1) g_nsh_disk_bytes += q->total; d->state = 1; d->bytes = (u32)q->total; g_nsh_idx_dirty = 1; } g_nsh_wq_done++;
                  /* N59: the variant is now on disk: release its words when nothing holds it (the rule of nsh_var_unref) - before, every
                     variant translated in the run stayed in memory (~40 MB heap in ch1, N57) */
                  NshVar *x = &g_nsh_var[q->var];
                  if (x->key == q->key) { x->on_disk = 1; if (!x->refs && x->state == NV_READY && x->words) { free(x->words); x->words = 0; __atomic_store_n(&x->state, NV_ONDISK, __ATOMIC_RELEASE); g_nsh_words_freed++; g_nsh_wq_freed++; } } }
        else g_nsh_disk_write_fail++;
        g_nsh_wq_bytes -= q->total; g_nsh_wq_busy = 0;   /* (the byte count drops only once the file is written: the bound covers in-flight data) */
        nsh_unlock();
        free(q->buf); free(q); tg->busy += __builtin_ia32_rdtsc() - tb0;
    }
}
/* advance the pipelines waiting on translations (g_nsh_lk held) */
static u64 g_w6_spb[3];   /* w6 W6-5: see nsh_dc_draw */
static u64 g_nsh_spk[8], g_nsh_spd[6], g_nsh_sps[8];   /* C4c-2 shaped pipelines: [0 -, 1 created, 2 aliased to the base (same SPIR-V), 3 compiled, 4 compile failed, 5 table full / no template, 6 failed (variant), 7 binding count differs]; record-time draws [0 chosen, 1 shaped compiled ready, 2 alias, 3 pending, 4 failed, 5 not chosen]; submit [0 draws re-chosen, 1 ready, 2 alias, 3 pending, 4 failed, 5 no shape record / too many changes] */
static void nsh_var_need(u32 v) {   /* a pipeline takes a reference on a variant (g_nsh_lk held); words freed to disk are reloaded */
    NshVar *x = &g_nsh_var[v]; x->refs++;
    if (x->state == NV_ONDISK) { NshReq *q2 = (NshReq *)calloc(1, sizeof *q2); if (q2) { q2->var_key = x->key; q2->var = v; q2->stage = x->stage; q2->reload = 1; q2->prog = x->prog; x->state = NV_QUEUED; nsh_enqueue(q2); g_nsh_words_reload++; } }
}
static u64 g_nsh_lzk[2];   /* --ngf-lazy-base: base pipelines not compiled, shaped pipelines compiled instead of aliasing a lazy base */
/* P1b (--ngf-mem): every NGF pipeline layout gets the byte-bias table (G2S_BIAS_BINDING, a read-only storage buffer, all
   stages of the pipeline); the C5 record paths bind it for every draw / dispatch (ngf_mem.c). n = bindings so far. */
static u64 g_nsh_bias_full;
static u32 nsh_bias_add(UdrBindingDesc *b, u32 n, u32 stages) {
    if (!g2s_native_bias) return n;
    if (n >= UDR_MAX_BINDINGS) { g_nsh_bias_full++; return n; }
    b[n].binding = G2S_BIAS_BINDING; b[n].type = UDR_BIND_STORAGE_BUFFER; b[n].stages = stages; b[n].access = UDR_ACCESS_READ; n++;
    if (g_w50_vspos && n < UDR_MAX_BINDINGS) { b[n].binding = G2S_BIAS_BINDING - 1; b[n].type = UDR_BIND_STORAGE_BUFFER; b[n].stages = stages; b[n].access = UDR_ACCESS_READ | UDR_ACCESS_WRITE | UDR_ACCESS_ATOMIC; n++; }   /* w50 VSPOS (dev) */
    return n;
}
static int nsh_lazy_base(NshPipe *p) {   /* a base pipeline whose variants are ready: no VkPipeline (g_nsh_lk held) */
    p->lazy = 1; __atomic_store_n(&p->state, NP_READY, __ATOMIC_RELEASE); free(p->pc);   /* w6 W6-3: READY published after the fields lock-free readers use (c5_pipe_resolve) */ p->pc = 0; nsh_var_unref(p->vs_var); if (p->has_ps) nsh_var_unref(p->ps_var); g_nsh_lzk[0]++; return 1;
}
enum { NSH_SD_N = 1 << 16 };
static u64 g_nsh_sdk[NSH_SD_N]; static u32 g_nsh_sdi[NSH_SD_N]; static u64 g_nsh_sdd[3];   /* C4c-3 --ngf-spv-dedupe: (base, VS SPIR-V, PS SPIR-V) -> the shaped pipeline compiled for it; [0 aliased to an earlier shaped pipeline, 1 first of its SPIR-V (compiled), 2 table full] */
static int nsh_sp_alias(NshPipe *p) {   /* a shaped pipeline whose stage SPIR-V equals its base's (or, --ngf-spv-dedupe, an earlier shaped pipeline's of the same base): no compile (g_nsh_lk held) */
    const NshPipe *b = &g_nsh_pipe[p->base1 - 1]; const NshVar *sv = &g_nsh_var[p->vs_var], *bv = &g_nsh_var[b->vs_var];
    u64 psh = p->has_ps ? g_nsh_var[p->ps_var].whash : 0;
    int same = sv->whash && sv->whash == bv->whash && (!p->has_ps || (psh && psh == g_nsh_var[b->ps_var].whash));
    if (same && !b->lazy) { p->alias = 1; __atomic_store_n(&p->state, NP_READY, __ATOMIC_RELEASE); free(p->pc);   /* w6 W6-3: alias before READY (c5_pipe_resolve reads alias / base1 after an acquire load of state) */ p->pc = 0; nsh_var_unref(p->vs_var); if (p->has_ps) nsh_var_unref(p->ps_var); g_nsh_spk[2]++; return 1; }
    if (same) g_nsh_lzk[1]++;
    if (g_nsh_spvd && sv->whash && (!p->has_ps || psh)) {
        u32 self = (u32)(p - g_nsh_pipe); u64 k2 = nsh_m(nsh_m(b->key ^ 0x535044ull, sv->whash), psh) | 1; u32 h = (u32)(k2 >> 44) & (NSH_SD_N - 1);
        for (u32 n = 0; n < 64; n++, h = (h + 1) & (NSH_SD_N - 1)) {
            if (g_nsh_sdk[h] == k2) { u32 t = g_nsh_sdi[h] - 1; if (t == self) return 0;
                p->alias = 2; p->pad = t + 1; __atomic_store_n(&p->state, NP_READY, __ATOMIC_RELEASE); free(p->pc);   /* w6 W6-3 */ p->pc = 0; nsh_var_unref(p->vs_var); if (p->has_ps) nsh_var_unref(p->ps_var); g_nsh_sdd[0]++; return 1; }
            if (!g_nsh_sdk[h]) { g_nsh_sdk[h] = k2; g_nsh_sdi[h] = self + 1; g_nsh_sdd[1]++; return 0; }
        }
        g_nsh_sdd[2]++;
    }
    return 0;
}
static void nsh_advance(void) {
    u32 keep = 0;
    for (u32 i = 0; i < g_nsh_nwait; i++) {
        u32 pi = g_nsh_wait[i]; NshPipe *p = &g_nsh_pipe[pi]; int done = 0;
        if (p->state == NP_WAIT_VS) {
            NshVar *v = &g_nsh_var[p->vs_var];
            if (v->state == NV_FAILED) { p->state = NP_FAILED; p->reason = IM_TRANSLATE; g_nsh_pk_failed++; nsh_var_unref(p->vs_var); if (p->ps_req) { free(p->ps_req->fetch); free(p->ps_req); p->ps_req = 0; } done = 1; }
            else if (v->state == NV_READY || v->state == NV_ONDISK) {
                if (v->state == NV_ONDISK) {   /* words were freed: reload (a reference is held, so they stay once loaded) */
                    NshReq *q = (NshReq *)calloc(1, sizeof *q); if (q) { q->var_key = v->key; q->var = p->vs_var; q->stage = UDRC_VS; q->reload = 1; q->prog = v->prog; v->state = NV_QUEUED; nsh_enqueue(q); g_nsh_words_reload++; } }
                else if (!p->has_ps && p->shaped && nsh_sp_alias(p)) done = 1;
                else if (!p->has_ps && !p->shaped && g_nsh_lazyb) done = nsh_lazy_base(p);
                else if (!p->has_ps) {   /* a vertex-only pipeline (no pixel shader): the VS's bindings only */
                    UdrPipelineCreate *pc = p->pc; u32 n = 0;
                    for (u32 j = 0; j < v->nbind; j++, n++) { pc->bind[n].binding = v->b_binding[j]; pc->bind[n].type = v->b_type[j]; pc->bind[n].stages = 1u << UDR_STAGE_VS; pc->bind[n].access = v->b_access[j]; }
                    n = nsh_bias_add(pc->bind, n, 1u << UDR_STAGE_VS);
                    pc->nbind = n; p->state = NP_QUEUED; g_nsh_jobq[g_nsh_jq_t++ & (NSH_JOBQ - 1)] = pi; done = 1; if (g_nsh_jsem) ReleaseSemaphore(g_nsh_jsem, 1, 0); nsh_pool_spawn_locked(); }
                else {   /* the PS is translated with its bindings numbered after the VS's (udr_prod.c: binding base = VS plan size) */
                    NshReq *q = p->ps_req; q->base = v->nbind; p->ps_req = 0;
                    u64 vk = nsh_m(p->pre_ps_key, v->nbind); q->var_key = vk;
                    u32 hs; int ix = nsh_var_find(vk, &hs);
                    if (ix < 0) {
                        if (g_nsh_nvar >= NSH_VAR_N - 1) { p->state = NP_FAILED; p->reason = IM_TRANSLATE; g_nsh_pk_failed++; nsh_var_unref(p->vs_var); free(q->fetch); free(q); done = 1; }
                        else { ix = (int)g_nsh_nvar++; NshVar *x = &g_nsh_var[ix]; mem_fill(x, 0, sizeof *x); x->key = vk; x->state = NV_QUEUED; x->stage = UDRC_PS; x->prog = q->prog; g_nsh_vidx[hs] = (u32)ix + 1;
                               g_nsh_vars_req[1]++; q->var = (u32)ix; nsh_enqueue(q); p->ps_var = (u32)ix; g_nsh_var[ix].refs++; p->state = NP_WAIT_PS; }
                    } else { p->ps_var = (u32)ix; g_nsh_var[ix].refs++; p->state = NP_WAIT_PS; free(q->fetch); free(q);
                             if (g_nsh_var[ix].state == NV_ONDISK) { NshReq *q2 = (NshReq *)calloc(1, sizeof *q2); if (q2) { q2->var_key = vk; q2->var = (u32)ix; q2->stage = UDRC_PS; q2->reload = 1; q2->prog = p->ps_prog; g_nsh_var[ix].state = NV_QUEUED; nsh_enqueue(q2); g_nsh_words_reload++; } } }
                }
            }
        }
        if (!done && p->state == NP_WAIT_PS && p->shaped) {   /* C4c-2: a shaped pipeline waits on its own (shaped) VS too */
            const NshVar *sv = &g_nsh_var[p->vs_var];
            if (sv->state == NV_FAILED) { p->state = NP_FAILED; p->reason = IM_TRANSLATE; g_nsh_pk_failed++; g_nsh_spk[6]++; nsh_var_unref(p->vs_var); nsh_var_unref(p->ps_var); done = 1; }
            else if (sv->state == NV_READY && g_nsh_var[p->ps_var].state == NV_READY && sv->nbind != g_nsh_var[g_nsh_pipe[p->base1 - 1].vs_var].nbind) {
                p->state = NP_FAILED; p->reason = IM_BIND; g_nsh_pk_failed++; g_nsh_spk[7]++; nsh_var_unref(p->vs_var); nsh_var_unref(p->ps_var); done = 1; }
            else if (sv->state == NV_READY && g_nsh_var[p->ps_var].state == NV_READY && nsh_sp_alias(p)) done = 1;
            else if (sv->state != NV_READY) { g_nsh_wait[keep++] = pi; continue; } }
        if (!done && p->state == NP_WAIT_PS) {
            NshVar *v = &g_nsh_var[p->ps_var];
            if (v->state == NV_FAILED) { p->state = NP_FAILED; p->reason = IM_TRANSLATE; g_nsh_pk_failed++; nsh_var_unref(p->vs_var); nsh_var_unref(p->ps_var); done = 1; }
            else if (v->state == NV_READY) {
                NshVar *vv = &g_nsh_var[p->vs_var]; UdrPipelineCreate *pc = p->pc; u32 n = 0;
                if (!p->shaped && g_nsh_lazyb) done = nsh_lazy_base(p);
                else if (vv->nbind + v->nbind > UDR_MAX_BINDINGS) { p->state = NP_FAILED; p->reason = IM_BIND; g_nsh_pk_failed++; nsh_var_unref(p->vs_var); nsh_var_unref(p->ps_var); done = 1; }
                else {
                    for (u32 j = 0; j < vv->nbind; j++, n++) { pc->bind[n].binding = vv->b_binding[j]; pc->bind[n].type = vv->b_type[j]; pc->bind[n].stages = 1u << UDR_STAGE_VS; pc->bind[n].access = vv->b_access[j]; }
                    for (u32 j = 0; j < v->nbind; j++, n++) { pc->bind[n].binding = v->b_binding[j]; pc->bind[n].type = v->b_type[j]; pc->bind[n].stages = 1u << UDR_STAGE_PS; pc->bind[n].access = v->b_access[j]; }
                    n = nsh_bias_add(pc->bind, n, (1u << UDR_STAGE_VS) | (1u << UDR_STAGE_PS));
                    pc->nbind = n; p->state = NP_QUEUED; g_nsh_jobq[g_nsh_jq_t++ & (NSH_JOBQ - 1)] = pi; done = 1; if (g_nsh_jsem) ReleaseSemaphore(g_nsh_jsem, 1, 0); nsh_pool_spawn_locked();
                }
            }
        }
        if (!done) g_nsh_wait[keep++] = pi;
        else if (p->state == NP_QUEUED) { /* handed to the pool */ }
    }
    g_nsh_nwait = keep;
}
/* a VS-only pipeline needs no PS: when the VS is ready, advance() queues it (has_ps == 0) */
static WINAPI u32 nsh_tr_thread(void *arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), g_nsh_trwake >= 2 ? 0 : -1);   /* n208 TRWAKE 2: normal priority (the game's job threads spin-yield at normal) */
    g2s_lk_tag_tid = GetCurrentThreadId(); NgfTag *tg = ngf_ttag("shader translation");   /* N55: tag this thread in the shared translator lock statistics (dev) */
    g_nsh_so = (UdrShadercOut *)calloc(1, sizeof *g_nsh_so);
    u64 last_save = plat_ticks();
    for (;;) {
        nsh_lock(); NshReq *r = g_nsh_rq_h; if (r) { g_nsh_rq_h = (NshReq *)r->next; if (!g_nsh_rq_h) g_nsh_rq_t = 0; } nsh_unlock();
        tg->iters++;
        if (!r) {
            if (g_nsh_save_req || plat_ticks() - last_save > 120 * plat_ticks_per_sec()) { g_nsh_save_req = 0; last_save = plat_ticks(); nsh_index_save(); nsh_mf_save(); nsh_rc_save(); }
            tg->sleeps++; if (g_nsh_trev) { g_nsh_trwn[1]++; if (WaitForSingleObject(g_nsh_trev, 2) == 0) g_nsh_trwn[2]++; } else plat_sleep_ms(2); continue; }   /* n208 TRWAKE: same 2 ms bound, woken by a request */
        u64 t0 = plat_ticks(), tb0 = __builtin_ia32_rdtsc(); tg->jobs++;
        NshVar nv; mem_fill(&nv, 0, sizeof nv); char err[160]; err[0] = 0; int sf = 0, ok = 0, from_disk = 0, dfail = 0; u32 reason = 0;
        nsh_lock(); NshDisk *dk = nsh_disk_find(r->var_key, 0); int dstate = dk ? dk->state : 0; u32 dreason = dk ? dk->reason : 0; nsh_unlock();
        int xretry = dstate == 2 && !r->reload && g_ngf_xfail;   /* x236 (--ngf-xfail, dev): a failure record is translated again (to see why) */
        if (dstate == 2 && !r->reload && !xretry) { dfail = 1; ok = 0; reason = dreason; }
        else {
            if (g_nsh_rv && !g_nsh_bufm && !(r->reload && g_w50_tr)) { NshRv *e = nsh_rv_slot(r->var_key, 0); if (e && e->m && e->m->stage == r->stage) { nv = *e->m; nv.words = 0; from_disk = 2; nsh_add(&g_nsh_ppc[9], 1); } }   /* SP-1 */
            if (!from_disk && ((dstate == 1 && !g_nsh_bufm) || r->reload)) from_disk = nsh_disk_load(r->var_key, r->stage, &nv, &nv.words);   /* --ngf-buf-meas: translate (the buffer classes come from the translator; the disk record has none) */
            if (!from_disk && !dstate && !r->reload && !g_nsh_bufm) { char path[NSH_PATH + 24]; nsh_path(path, r->var_key); if (plat_file_size(path) > 0) from_disk = nsh_disk_load(r->var_key, r->stage, &nv, &nv.words); }
            u64 tp1 = plat_ticks(); nsh_add(&g_nsh_tt[0], tp1 - t0);   /* N56: wall time of one request = disk probe / load, translation, disk store */
            if (from_disk) ok = 1;
            else { u64 tc0 = __builtin_ia32_rdtsc(); NshReq rt_; const NshReq *rq_ = r;
                   if (r->reload && !g_nsh_var[r->var].tmpl) g_w50_rlf[1]++;   /* n228 RELOAD: no template - translated from the reload request as before (counted) */
                   if (r->reload && g_nsh_var[r->var].tmpl) { rt_ = *(const NshReq *)g_nsh_var[r->var].tmpl; rt_.next = 0; rt_.var = r->var; rt_.reload = r->reload; rq_ = &rt_; g_w50_rlf[0]++; }   /* n228 RELOAD: a reload whose disk record failed is translated from the variant's full template (stage modes, base, fetch, shape), never from the stripped reload request */
                   ok = nsh_translate(rq_, &nv, err, &sf); u64 tc1 = __builtin_ia32_rdtsc(); u64 tp2 = plat_ticks(); nsh_add(&g_nsh_tt[1], tp2 - tp1); nsh_add(&g_nsh_tt[4], tc1 - tc0);
                   if (!ok) { nsh_lock(); reason = nsh_reason_id(sf, err); nsh_unlock(); if (g_ngf_xfail) nsh_xf_note(r, err, sf, xretry); } else if (r->stage == UDRC_CS) { } else { nsh_disk_store(r, &nv); nsh_add(&g_nsh_tt[2], plat_ticks() - tp2); nsh_add(&g_nsh_tt[3], 1); } }
        }
        u64 dt = plat_ticks() - t0;
        if (g_w47_xr && ok) w47_xr_ready(r, &nv);   /* w47 EXACT HOOK (one line, --ngf-c5-exact, dev, OFF): the variant's constant reach per binding, before it is READY */
        u64 wh = from_disk == 2 ? nv.whash : ok && nv.words && nv.nwords ? nsh_hb(0x57484153ull, nv.words, 4ull * nv.nwords) : 0;   /* C4c-2: SPIR-V identity (dedupe vs the base) */
        nsh_lock();
        NshVar *x = &g_nsh_var[r->var];
        if (ok && (g_nsh_shapes || r->stage == UDRC_CS || r->tmode) && !r->shaped && !r->reload && !x->tmpl) {   /* C4c: what a shaped variant of this one needs (C5: always for compute) */
            NshReq *t = (NshReq *)calloc(1, sizeof *t); if (t) { *t = *r; t->next = 0; t->fetch = 0; if (r->fetch_bytes) { t->fetch = (u8 *)malloc(r->fetch_bytes); if (t->fetch) mem_copy(t->fetch, r->fetch, r->fetch_bytes); else t->fetch_bytes = 0; } x->tmpl = t; } }
        if (r->shaped) { g_nsh_sv[ok ? 1 : 2]++; }
        if (ok && r->shaped && r->check && !from_disk && r->shpf) {   /* C4c gate: the same program with the FULL descriptor words must give identical SPIR-V */
            nsh_unlock();
            NshReq c2 = *r; c2.check = 2; NshVar v2; mem_fill(&v2, 0, sizeof v2); char e2[160]; int sf2 = 0;
            int ok2 = nsh_translate(&c2, &v2, e2, &sf2);
            int same = ok2 && v2.nwords == nv.nwords && nv.words && v2.words; for (u32 k = 0; same && k < nv.nwords; k++) if (v2.words[k] != nv.words[k]) same = 0;
            free(v2.words);
            nsh_lock(); g_nsh_sv[3]++; g_nsh_sv[same ? 4 : 5]++;
        }
        if (ok) {
            for (u32 j = 0; j < nv.nbind; j++) { x->b_binding[j] = nv.b_binding[j]; x->b_type[j] = nv.b_type[j]; x->b_access[j] = nv.b_access[j]; x->org[j] = nv.org[j]; x->b_shm[j] = nv.b_shm[j]; x->b_ucl[j] = from_disk ? 0 : nv.b_ucl[j]; if (!from_disk) { x->b_bcls[j] = nv.b_bcls[j]; x->b_bfl[j] = nv.b_bfl[j]; x->b_cext[j] = nv.b_cext[j]; } }   /* (a reload from disk keeps the classes of the translation) */
            x->nbind = nv.nbind; x->nwords = nv.nwords; x->words = nv.words; x->whash = wh; { NshDisk *d2 = nsh_disk_find(r->var_key, 0); x->on_disk = d2 && d2->state == 1; } __atomic_store_n(&x->state, NV_READY, __ATOMIC_RELEASE);   /* n228: published after every field (lock-free readers: c5_tstate / c5_pw_pending_v) */   /* n277: this comment was unterminated since n228 and swallowed the recipe call below (no ngf_recipes.bin since 8 Dec) */
            g_nsh_rcdbg[0]++; if (from_disk) g_nsh_rcdbg[1]++; else if (!g_nsh_prep) g_nsh_rcdbg[2]++; else if (r->stage == UDRC_CS) g_nsh_rcdbg[3]++;   /* n276c/n277 recipe gate counters */
            if (!from_disk && g_nsh_prep && r->stage != UDRC_CS) nsh_rc_add(r, wh);   /* SP-1 first launch: the variant's recipe (native metadata) */
            g_nsh_vars_ok[r->stage == UDRC_PS]++;
            if (from_disk == 1 && !r->reload) g_nsh_hit_disk++;
            x->t_ticks = dt;
            if (!x->refs && x->on_disk) { free(x->words); x->words = 0; __atomic_store_n(&x->state, NV_ONDISK, __ATOMIC_RELEASE); }
        } else {
            x->state = NV_FAILED; x->reason = (u8)reason; g_nsh_vars_fail[r->stage == UDRC_PS]++; g_nsh_reason[reason < NSH_REASON_N ? reason : 0].n++;
            if (dfail) g_nsh_hit_dfail++;
            else if (r->stage != UDRC_CS) { NshDisk *d = nsh_disk_find(r->var_key, 1); if (d) { d->state = 2; d->reason = (u8)reason; d->bytes = 0; g_nsh_idx_dirty = 1; } }
        }
        nsh_advance();
        nsh_unlock();
        free(r->fetch); free(r->shp); free(r->shpf); free(r);
        nsh_add(&g_nsh_t_tr, dt); nsh_max(&g_nsh_t_tr_max, dt); nsh_add(&g_nsh_t_frame_tr, dt); tg->busy += __builtin_ia32_rdtsc() - tb0;
    }
    return 0;
}

/* ---------------------------------------------------------------------------------------------- pipeline pool */
/* N72: the pipeline workers BLOCK on a semaphore (one count per queued job) instead of polling the queue with Sleep(2);
   --ngf-pool N (dev) sets the worker count (default: cores - 1, RAM-bounded, as before). */
static WINAPI u32 nsh_pool_thread(void *arg) {
    (void)arg; NgfTag *tg = ngf_ttag("pipeline worker"); u64 cl = ngf_tcpu();
    SetThreadPriority(GetCurrentThread(), g_ngf_pool_prio_set ? g_ngf_pool_prio : -1);   /* N74: --ngf-pool-prio N (test) */
    for (;;) {
        nsh_lock();
        tg->iters++;
        if (g_nsh_jq_h == g_nsh_jq_t) { nsh_unlock(); tg->sleeps++; u64 c0 = ngf_tcpu(); tg->cpu_rest += c0 - cl;
            if (g_ngf_pool_exit) {   /* N74: wait at most 200 ms for a job, then leave if the queue is still empty */
                if (WaitForSingleObject(g_nsh_jsem, 200) == 0x102 /* WAIT_TIMEOUT */) {
                    nsh_lock(); int empty = g_nsh_jq_h == g_nsh_jq_t; if (empty) { g_nsh_live--; g_nsh_exited++; } nsh_unlock();
                    if (empty) return 0;
                }
            } else if (g_nsh_jsem) WaitForSingleObject(g_nsh_jsem, 0xFFFFFFFFu); else plat_sleep_ms(2);   /* a count may be left by a job another worker took: the loop re-checks */
            cl = ngf_tcpu(); tg->cpu_sleep += cl - c0; continue; }
        tg->jobs++; u64 tb0 = __builtin_ia32_rdtsc(); u64 cj = ngf_tcpu(); tg->cpu_rest += cj - cl;
        u32 pi = g_nsh_jobq[g_nsh_jq_h++ & (NSH_JOBQ - 1)]; NshPipe *p = &g_nsh_pipe[pi]; p->state = NP_BUILDING; p->t_ticks = plat_ticks();   /* N76: start (the duration replaces it on return) */
        NshVar *vv = &g_nsh_var[p->vs_var], *pv = p->has_ps ? &g_nsh_var[p->ps_var] : 0;
        const u32 *vw = vv->words, *pw = pv ? pv->words : 0; u32 vn = vv->nwords, pn = pv ? pv->nwords : 0;
        UdrPipelineCreate *pc = p->pc; UdrPipe *pre = 0;
        if (g_nsh_pp) { NshPp *e = nsh_pp_slot(p->key, 0);   /* SP-1: prepared at start-up */
            if (!(e && e->state == 1) && g_nsh_ppx && pc && vv->whash && (!pv || pv->whash)) {   /* N137: same create info + same SPIR-V = the same pipeline */
                NshPpx *x = nsh_ppx_slot(nsh_ckey(pc, vv->whash, pv ? pv->whash : 0), 0); NshPp *e2 = x && x->slot ? &g_nsh_pp[x->slot - 1] : 0;
                if (e2 && e2->state == 1) { e = e2; g_nsh_ppk[0]++; } }
            if (e && e->state == 1) { pre = e->pipe; e->pipe = 0; e->state = 2; g_nsh_ppc[10]++; }
            if (!pre && g_nsh_rv) { const NshPipe *b = p->base1 ? &g_nsh_pipe[p->base1 - 1] : 0;   /* SP-1 dev: classify the miss */
                int vk = nsh_rv_slot(vv->key, 0) != 0, vb = b && nsh_rv_slot(g_nsh_var[b->vs_var].key, 0) != 0, pk = 1;
                g_nsh_rtm[vk ? 0 : vb ? 1 : 2]++;
                if (pv) { pk = nsh_rv_slot(pv->key, 0) != 0; int pb = b && b->has_ps && nsh_rv_slot(g_nsh_var[b->ps_var].key, 0) != 0; g_nsh_rtm[pk ? 3 : pb ? 4 : 5]++; } else g_nsh_rtm[6]++;
                if (vk && pk) g_nsh_rtm[7]++;
                if (b && nsh_pp_slot(b->key, 0)) g_nsh_rtm[8]++; } }
        nsh_unlock();
        u32 *tvw = 0, *tpw = 0;
        if (!pre && !g_ngf_pool_nobuild && (!vw || (pv && !pw))) {   /* SP-1: a resident variant keeps no words: read them here (worker thread, not the translation thread) */
            NshVar tm; mem_fill(&tm, 0, sizeof tm);
            if (!vw && nsh_disk_load(vv->key, UDRC_VS, &tm, &tvw)) { vw = tvw; vn = tm.nwords; }
            if (pv && !pw && nsh_disk_load(pv->key, UDRC_PS, &tm, &tpw)) { pw = tpw; pn = tm.nwords; }
            if (tvw || tpw) nsh_add(&g_nsh_ppc[11], 1);
        }
        u64 t0 = plat_ticks(); UdrPipe *pipe = pre;
        if (g_ngf_validate) { char m[96]; Sb b = {m, 0, sizeof m}; sb_s(&b, "[ngf] build START pipe "); char t[24]; fmt_dec(t, pi); sb_s(&b, t); sb_s(&b, " tid "); fmt_dec(t, GetCurrentThreadId()); sb_s(&b, t); sb_s(&b, "\n"); m[b.n] = 0; nr_vk_log(m); }
        int r = pre ? 0 : g_ngf_pool_nobuild ? -1003 : vw && (!pv || pw) ? udr_pipe_build(g_nsh_dev, pc, vw, vn, pw, pn, g_nsh_pcache, &pipe) : -1003;
        u64 dt = plat_ticks() - t0; free(tvw); free(tpw);
        nsh_lock();
        p->t_ticks = dt; p->vkres = r;
        if (g_ngf_validate) { char m[96]; Sb b = {m, 0, sizeof m}; sb_s(&b, "[ngf] build END pipe "); char t[24]; fmt_dec(t, pi); sb_s(&b, t); sb_s(&b, " result "); fmt_dec(t, (u64)(i64)r); sb_s(&b, t); sb_s(&b, "\n"); m[b.n] = 0; nr_vk_log(m); }
        if (r == 0 && g_ngf_pool_destroy) { udr_pipe_free(g_nsh_dev, pipe); pipe = 0; }   /* N75 test: created, then destroyed at once (still counted READY: test only) */
        if (p->shaped) g_nsh_spk[r == 0 ? 3 : 4]++;
        if (r == 0) { p->pipe = pipe; g_nsh_pk_created++; nsh_mf_add(p, pc);
            if (g_ngf_c5_frame && pc && !p->xpc) { UdrPipelineCreate *xp = (UdrPipelineCreate *)malloc(sizeof *pc); if (xp) { mem_copy(xp, pc, sizeof *pc); __atomic_store_n(&p->xpc, xp, __ATOMIC_RELEASE); } }
            __atomic_store_n(&p->state, NP_READY, __ATOMIC_RELEASE); }   /* n220 XPCORD: publish READY only after pipe / xpc are set (C5 readers poll state lock-free: c5_pw_wait / c5_pipe_resolve, then read xpc) */
        else { p->state = NP_FAILED; p->reason = IM_PIPELINE; g_nsh_pk_failed++; g_nsh_pk_vkfail[r <= -1000 ? 0 : r < 0 ? 1 : 2]++; g_nsh_pk_lastvk = r; }
        free(p->pc); p->pc = 0;
        nsh_var_unref(p->vs_var); if (p->has_ps) nsh_var_unref(p->ps_var);
        nsh_unlock(); tg->busy += __builtin_ia32_rdtsc() - tb0; cl = ngf_tcpu(); tg->cpu_job += cl - cj;
        nsh_add(&g_nsh_t_pool, dt); nsh_max(&g_nsh_t_pool_max, dt); nsh_add(&g_nsh_t_frame_pool, dt);
    }
    return 0;
}

/* ---------------------------------------------------------------------------------------------- fetch shader cache */
static void ngf_shader_fetch_invalidate(u64 dst) {   /* generateFetchShader 0x25220 wrote new code at dst (ngf.c K_FETCHGEN) */
    if (!g_nsh_on) return;
    NshFc *e = &g_nsh_fc[(u32)((dst >> 4) * 0x9E3779B97F4A7C15ull >> 40) & 1023];
    if (e->addr == dst) { e->addr = 0; nsh_add(&g_nsh_fc_inval, 1); if (g_ngf_keycheck && __atomic_load_n(&g_nsh_kc_evt, __ATOMIC_RELAXED) < 256) __atomic_store_n(&g_nsh_kc_evt, 256, __ATOMIC_RELAXED); }   /* N69 */
}
/* the fetch shader's code at fa (the readable part, at most NSH_FETCH_MAX bytes, cut after S_SETPC_B64) -> fb; its length, 0 = unreadable / malformed */
static u32 nsh_fetch_read(u64 fa, u8 *fb) {
    u64 have = 0;
    while (have < NSH_FETCH_MAX) {
        u64 pend = ((fa + have) | 0xFFF) + 1, ch = pend - (fa + have);
        if (have + ch > NSH_FETCH_MAX) ch = NSH_FETCH_MAX - have;
        if (!nsh_rd_ok(fa + have, ch)) break;
        mem_copy(fb + have, (const void *)(fa + have), ch); have += ch;
    }
    nsh_add(&g_nsh_fetch_n, 1); nsh_add(&g_nsh_fetch_bytes, have);
    return have >= 8 ? udr_res_fetch_length(fb, (u32)have) : 0;
}
/* hash of the fetch shader at fa, cached by address for the current flip (and dropped when 0x25220 writes at that address) */
static int nsh_fetch_hash(u64 fa, u32 ep, u64 *hash, u32 *len) {
    NshFc *e = &g_nsh_fc[(u32)((fa >> 4) * 0x9E3779B97F4A7C15ull >> 40) & 1023];
    if (!__atomic_exchange_n(&e->lk, 1, __ATOMIC_ACQUIRE)) {
        if (e->addr == fa && e->epoch == ep) { *hash = e->hash; *len = e->len; __atomic_store_n(&e->lk, 0, __ATOMIC_RELEASE); nsh_add(&g_nsh_fc_hit, 1); return 1; }
        __atomic_store_n(&e->lk, 0, __ATOMIC_RELEASE);
    }
    u8 fb[NSH_FETCH_MAX]; u32 n = nsh_fetch_read(fa, fb);
    nsh_add(&g_nsh_fc_miss, 1);
    if (!n) return 0;
    *hash = nsh_hb(0x4645ull, fb, n); *len = n;
    if (!__atomic_exchange_n(&e->lk, 1, __ATOMIC_ACQUIRE)) { e->addr = fa; e->epoch = ep; e->len = n; e->hash = *hash; __atomic_store_n(&e->lk, 0, __ATOMIC_RELEASE); }
    return 1;
}
/* the fetch shader pointer the vertex program's user-data registers hold (VS = stage 2): pointer kind, or two dwords */
static int nsh_fetch_ptr(const NgfSt *s, int freg, u64 *fa) {
    const NgfStageUd *ud = &s->ud[2];
    for (u32 i = 0; i < ud->nslots; i++) {
        const NgfUd *e = &ud->slot[i];
        if (e->reg == (u32)freg && e->kind == 2) { *fa = e->v0 & 0xFFFFFFFFFFFFull; return *fa != 0; }
        if (e->reg == (u32)freg && e->kind == 1) {
            for (u32 j = 0; j < ud->nslots; j++) if (ud->slot[j].reg == (u32)freg + 1 && ud->slot[j].kind == 1) { *fa = (e->v0 & 0xFFFFFFFFull) | ((ud->slot[j].v0 & 0xFFFFull) << 32); return *fa != 0; }
            return 0;
        }
    }
    return 0;
}

/* ---------------------------------------------------------------------------------------------- C4a: descriptor resolution (--ngf-desc, measurement only) */
/* At each draw whose answer is a READY pipeline: for every binding of the VS and PS variants, find its descriptor words where the program takes them from
   (the origin the variant kept) - the user SGPRs the user-data calls wrote (ngf.c ngf_sg_call), a table a pointer names + a dword offset, or the program's own
   code - and classify them. Nothing is bound, created or cached; the result is only counted. Stage indices (Gnm user-data calls, a1): PS = 1, VS = 2
   (CS 0, GS 3, ES 4, HS 5, LS 6; NGF_ENTRY_MAP 3.6; the VS = 2 is what nsh_fetch_ptr already relies on). */
enum { DR_OK, DR_CE, DR_SLOT_UNSET, DR_PTR_UNSET, DR_NO_EUD, DR_RANGE, DR_ZERO_PTR, DR_TBL_UNREAD, DR_NOPROG, DR_NA, DR_N };
static const char *const g_nsh_dr_name[DR_N] = {"resolved", "resolved from a table inside a CE dump destination (untrusted)", "slot not set (user SGPRs not all written)", "table pointer SGPRs not set",
    "no extended-user-data pointer slot in the signature", "register range / dwords out of range", "table pointer is 0", "table not readable", "program not available", "counted only (GDS)"};
static const char *const g_nsh_dc_srcname[6] = {"NONE", "SLOT", "EUD", "TABLE", "CODE", "GDS"};
enum { NDI_ZERO, NDI_BAD, NDI_HIT, NDI_MISS, NDI_BUSY, NDI_DWORDS, NDI_N };
enum { NDB_ZERO, NDB_NOREC, NDB_READ, NDB_UNREAD, NDB_N };
static u64 g_nsh_dc_timed, g_nsh_dc_src[6][DR_N], g_nsh_dc_stage_bind[2], g_nsh_dc_draws, g_nsh_dc_skip_cls, g_nsh_dc_skip_pipe, g_nsh_dc_cyc, g_nsh_dc_tbl, g_nsh_dc_ce[3];   /* ce: recent page, stale page, exact base */
static u64 g_nsh_dc_img[3][NDI_N], g_nsh_dc_fmt[3], g_nsh_dc_size[2], g_nsh_dc_smp[3][2], g_nsh_dc_buf[3][NDB_N], g_nsh_dc_buf_nochk;   /* [0] trusted words, [1] words from a CE dump destination */
#if NGF_PM4_COMPARE
static u64 nsh_dc_maddr(const NgfStageUd *ud, const NshProg *pg, const NshOrg *o) {   /* C4b dev: the game-memory address a table binding's words were read from (0 = not from memory) */
    if (o->src != UDR_SRC_EUD && o->src != UDR_SRC_TABLE) return 0;
    u32 pr = 0, doff;
    if (o->src == UDR_SRC_EUD) { if (o->reg < 16) return 0; doff = (u32)o->reg - 16; int f = 0;
        for (u32 i = 0; i < pg->sig.nslots && i < 64; i++) if (pg->sig.slot[i].kind == UDR_SIG_PTR_EXTENDED_USER_DATA) { pr = pg->sig.slot[i].start_reg; f = 1; break; }
        if (!f) return 0; }
    else { pr = o->reg; doff = o->table_dword; }
    if (pr > 14 || (ud->sgm & (3u << pr)) != (3u << pr)) return 0;
    u64 ptr = ((u64)ud->sg[pr] | (u64)ud->sg[pr + 1] << 32) & 0xFFFFFFFFFFFFull; return ptr ? ptr + 4ull * doff : 0;
}
#endif
static int nsh_dc_words(const NgfStageUd *ud, const NshProg *pg, const NshOrg *o, u32 *w, u32 *ce, u64 *rg, u32 *rboff) {
    u32 dw = o->dwords; *ce = 0; *rg = 0;
    if (o->src == UDR_SRC_GDS) return DR_NA;
    if (!dw || dw > 8) return DR_RANGE;
    if (o->src == UDR_SRC_SLOT) {
        if (o->reg > 16 || dw > 16u - o->reg) return DR_RANGE;
        u32 m = ((1u << dw) - 1) << o->reg; if ((ud->sgm & m) != m) return DR_SLOT_UNSET;
        for (u32 i = 0; i < dw; i++) w[i] = ud->sg[o->reg + i];
        return DR_OK;
    }
    if (o->src == UDR_SRC_CODE) {
        if (!pg->addr || dw < 4) return DR_NOPROG;
        u64 a = pg->addr + o->table_dword;   /* the program's own data: V# base = the code address + the byte offset the program adds; dwords 2 and 3 are its literals */
        w[0] = (u32)a; w[1] = (u32)(a >> 32); w[2] = o->lit[0]; w[3] = o->lit[1]; for (u32 i = 4; i < dw; i++) w[i] = 0;
        return DR_OK;
    }
    if (o->src != UDR_SRC_EUD && o->src != UDR_SRC_TABLE) return DR_RANGE;
    u32 pr = 0, doff;
    if (o->src == UDR_SRC_EUD) {
        if (o->reg < 16) return DR_RANGE;
        doff = (u32)o->reg - 16; int f = 0;
        for (u32 i = 0; i < pg->sig.nslots && i < 64; i++) if (pg->sig.slot[i].kind == UDR_SIG_PTR_EXTENDED_USER_DATA) { pr = pg->sig.slot[i].start_reg; f = 1; break; }
        if (!f) return DR_NO_EUD;
    } else { pr = o->reg; doff = o->table_dword; }
    if (pr > 14 || (ud->sgm & (3u << pr)) != (3u << pr)) return DR_PTR_UNSET;
    u64 ptr = ((u64)ud->sg[pr] | (u64)ud->sg[pr + 1] << 32) & 0xFFFFFFFFFFFFull; if (!ptr) return DR_ZERO_PTR;
    u64 addr = ptr + 4ull * doff, bytes = 4ull * dw;
    { u64 q = 0, b = 0; int f = ngf_r2_find(addr, bytes, &q, &b); *ce = 8u | (f ? 1u : 0); if (f) { *rg = q; *rboff = (u32)(addr - b); } }   /* R2: by address only; bit 3: a table address was computed */
    if (!mem_ok(addr, bytes)) return DR_TBL_UNREAD;
    mem_copy(w, (const void *)addr, bytes);
    if ((*ce & 1) && g_ngf_c5_cepay && __atomic_load_n(&g_ngf_c5_win, __ATOMIC_ACQUIRE)) {   /* w60_152: only in the C5 window (N214: whole-run cepay changed the game's progress) */ u32 v[8]; for (u32 i = 0; i < dw; i++) v[i] = w[i];   /* w60_137 */
        int pr2 = ngf_r2_payload(*rg, *rboff, dw, w);
        if (pr2 > 0) { u32 df = 0; for (u32 i = 0; i < dw; i++) df |= v[i] ^ w[i]; __atomic_add_fetch(&g_ngf_cep[0], 1, __ATOMIC_RELAXED); if (df) __atomic_add_fetch(&g_ngf_cep[1], 1, __ATOMIC_RELAXED); }
        else __atomic_add_fetch(&g_ngf_cep[pr2 < 0 ? 3 : 2], 1, __ATOMIC_RELAXED); }
    return (*ce & 1) ? DR_CE : DR_OK;
}
/* N104 (dev): registry hits whose registered format differs from the descriptor's: top (descriptor fmt, registered fmt) pairs,
   with the size relation (same size / other size) - view reinterpretation vs another surface at the same address. Data only. */
static u64 g_nsh_al[4], g_nsh_al_n[5], g_nsh_al_fam[7];   /* N105: [no alias matches, an alias matches size only, an alias matches fmt + size, busy]; aliases at the address 0..4+; family of the first */
/* C4c (dev, --ngf-desc): the descriptor SHAPE of a binding = only the bits that change the SPIR-V (gcn2spv: its translation
   cache key + the native paths): image = T# type (word 3 bits 28-31) + integer number format (word 1 nfmt 4 / 5); sampler =
   depth-compare function (S# word 0 bits 12-14); buffer = V# word 3 bits 0-23 (dst_sel, nfmt, dfmt, index stride, add_tid)
   + swizzle enable (word 1 bit 31) + stride when swizzled / add_tid. Never an address or a size. */
static u64 g_nsh_shm_n[3];   /* C4c-4 buffer shapes computed with relevance [full, no format bits, none] */
static const u32 *nsh_shm_apply(u32 *type, const u32 *w, u32 dw, u32 *tmp) {   /* C4c-4: the descriptor words as the binding's instructions see them */
    u32 m = (*type >> 8) & 3; *type &= 0xFF;
    if (!m || dw < 4 || (*type != UDR_BIND_UNIFORM_BUFFER && *type != UDR_BIND_STORAGE_BUFFER)) return w;
    const u32 d3 = 0xFAC | (7u << 12) | (14u << 15);   /* the C3 default buffer word 3 (nsh_shape_cb) */
    for (int i = 0; i < 8; i++) tmp[i] = (u32)i < dw ? w[i] : 0;
    if (m == 2) { tmp[1] = 0; tmp[3] = d3; } else tmp[3] = (tmp[3] & ~0x7FFFFu) | d3;   /* 1: dst_sel / nfmt / dfmt (word 3 bits 0-18) unseen by raw loads */
    return tmp;
}
static u32 nsh_shape_canon(u32 type, const u32 *w, u32 dw) {
    u32 tmpw[8]; w = nsh_shm_apply(&type, w, dw, tmpw);
    if (type == UDR_BIND_SAMPLED_IMAGE || type == UDR_BIND_STORAGE_IMAGE || type == UDR_BIND_COMBINED) {
        if (dw < 8) return 0x10000000u; u32 nf = (w[1] >> 26) & 0xF; return 0x20000000u | ((w[3] >> 28) << 4) | (nf == 4 || nf == 5 ? 1u : 0u) | (type == UDR_BIND_STORAGE_IMAGE ? 2u : 0u); }
    if (type == UDR_BIND_SAMPLER) { if (dw < 4) return 0x30000000u; u32 fn = (w[0] >> 12) & 7;   /* w3_tex: + the XY filter of a compare sampler (gcn2spv's PCF weights) */
        return 0x40000000u | fn | ((g2s_native_pcf && fn && (((w[2] >> 20) | (w[2] >> 22)) & 1)) ? 8u : 0u); }
    if (dw < 4) return 0x50000000u;
    u32 swz = w[1] >> 31, at = (w[3] >> 23) & 1, h = (w[3] & 0xFFFFFFu) * 0x9E3779B1u;
    h ^= swz * 0x85EBCA6Bu; if (swz || at) h ^= ((w[1] >> 16) & 0x3FFF) * 0xC2B2AE35u;
    return 0x60000000u | (h & 0x0FFFFFFFu);
}
static void nsh_shape_words(u32 type, const u32 *w, u32 dw, u32 *c) {   /* canonical shape words: only the bits nsh_shape_canon keeps */
    u32 tmpw[8]; w = nsh_shm_apply(&type, w, dw, tmpw);
    for (int i = 0; i < 8; i++) c[i] = 0;
    if (type == UDR_BIND_SAMPLED_IMAGE || type == UDR_BIND_STORAGE_IMAGE || type == UDR_BIND_COMBINED) {
        if (dw < 8) return; u32 nf = (w[1] >> 26) & 0xF; c[1] = (10u << 20) | ((nf == 4 || nf == 5) ? nf << 26 : 0u); c[3] = (w[3] & 0xF0000000u) | 0xFAC; return; }
    if (type == UDR_BIND_SAMPLER) { if (dw >= 4) { c[0] = w[0] & (7u << 12); if (g2s_native_pcf && c[0] && (((w[2] >> 20) | (w[2] >> 22)) & 1)) c[2] = 1u << 20; } return; }   /* w3_tex: XY filter of a compare sampler */
    if (dw < 4) return;
    u32 swz = w[1] >> 31, at = (w[3] >> 23) & 1; c[3] = w[3] & 0xFFFFFFu; c[1] = (w[1] & 0x80000000u) | ((swz || at) ? (w[1] & (0x3FFFu << 16)) : 0u);
}
static int nsh_shape_isdef(u32 type, u32 sc); static int nsh_use_of(u32 type); static u64 g_nsh_svc[2][10];   /* N133 dev (see nsh_shape_variant) */
static u64 g_nsh_shs[1 << 16]; static u32 g_nsh_shsi[1 << 16];   /* C4c: shaped variant keys already requested (direct-mapped) + their variant index + 1 (C4c-2) */
static u32 nsh_shape_variant(u32 var, const u16 *pb, u32 (*shp)[8], u32 (*shpf)[8], u32 n, u64 sh) {   /* the shaped variant's index, ~0u none */
    const NshVar *pv = &g_nsh_var[var]; u64 svk = nsh_m(pv->key, sh ^ 0x5348415045ull); u32 ix = (u32)(svk >> 48) & 0xFFFF;
    if (__atomic_load_n(&g_nsh_shs[ix], __ATOMIC_ACQUIRE) == svk) { u32 vi = __atomic_load_n(&g_nsh_shsi[ix], __ATOMIC_RELAXED); if (vi && __atomic_load_n(&g_nsh_shs[ix], __ATOMIC_ACQUIRE) == svk && g_nsh_var[vi - 1].key == svk) return vi - 1; }
    nsh_lock();
    const NshReq *t = (const NshReq *)pv->tmpl; u32 hs;
    if (!t) { g_nsh_sv[6]++; nsh_unlock(); return ~0u; }
    { int fx = nsh_var_find(svk, &hs); if (fx >= 0) { nsh_unlock(); __atomic_store_n(&g_nsh_shs[ix], 0, __ATOMIC_RELEASE); __atomic_store_n(&g_nsh_shsi[ix], (u32)fx + 1, __ATOMIC_RELAXED); __atomic_store_n(&g_nsh_shs[ix], svk, __ATOMIC_RELEASE); return (u32)fx; } }
    if (g_nsh_nvar >= NSH_VAR_N - 1) { g_nsh_sv[7]++; nsh_unlock(); return ~0u; }
    NshShw *shw = (NshShw *)calloc(1, sizeof *shw); if (shw) { shw->n = n; for (u32 j = 0; j < n; j++) { shw->b[j] = pb[j]; for (int i = 0; i < 8; i++) shw->w[j][i] = shp[j][i]; } }
    NshReq *q = (NshReq *)calloc(1, sizeof *q);
    if (q) { *q = *t; q->next = 0; q->reload = 0; q->shaped = 1; q->var_key = svk; q->fetch = 0; q->shp = (u32 (*)[8])malloc(32ull * n); q->shpf = 0;
        if (t->fetch_bytes && t->fetch) { q->fetch = (u8 *)malloc(t->fetch_bytes); if (q->fetch) mem_copy(q->fetch, t->fetch, t->fetch_bytes); else q->fetch_bytes = 0; }
        q->check = shpf && (g_nsh_sv[0] & 7) == 0; if (q->check) { q->shpf = (u32 (*)[8])malloc(32ull * n); if (q->shpf) mem_copy(q->shpf, shpf, 32ull * n); else q->check = 0; }
        if (!q->shp) { free(q->fetch); free(q->shpf); free(q); q = 0; } }
    u32 res = ~0u;
    if (!q) free(shw);
    if (q) {
        q->nshp = n; for (u32 j = 0; j < n; j++) q->shp_b[j] = pb[j]; mem_copy(q->shp, shp, 32ull * n);
        u32 nx = g_nsh_nvar++; NshVar *x = &g_nsh_var[nx]; mem_fill(x, 0, sizeof *x); x->key = svk; x->state = NV_QUEUED; x->stage = pv->stage; x->prog = pv->prog; x->shw = shw; g_nsh_vidx[hs] = nx + 1;
        q->var = nx; nsh_enqueue(q); g_nsh_sv[0]++; res = nx;
        {   /* N133 dev: what makes this variant differ from its base: per binding with a non-default shape [stage][0 image, 1 sampler, 2-7 buffer by use class 1-6, 8 buffer class unknown]; [stage][9] variants */
            u32 sg = pv->stage == UDRC_PS ? 1 : 0; g_nsh_svc[sg][9]++;
            for (u32 j = 0; j < n; j++) { u32 k = 0; while (k < pv->nbind && pv->b_binding[k] != pb[j]) k++; if (k >= pv->nbind) continue;
                u32 ty = pv->b_type[k], u = (u32)nsh_use_of(ty), sc = nsh_shape_canon(ty, shp[j], 8); if (nsh_shape_isdef(ty, sc)) continue;
                g_nsh_svc[sg][u == 0 ? 0 : u == 1 ? 1 : pv->b_ucl[k] ? 1 + pv->b_ucl[k] : 8]++; } }
    }
    nsh_unlock();
    if (res != ~0u) { __atomic_store_n(&g_nsh_shs[ix], 0, __ATOMIC_RELEASE); __atomic_store_n(&g_nsh_shsi[ix], res + 1, __ATOMIC_RELAXED); __atomic_store_n(&g_nsh_shs[ix], svk, __ATOMIC_RELEASE); }
    return res;
}
/* C4c-2: the shaped pipeline of base pipeline bpi for the draw's VS / PS shape vectors (index + 1, 0 none); created on first use */
static u32 nsh_spipe_get(u32 bpi, const u64 *vec, const u32 *svar) {
    const NshPipe *b = &g_nsh_pipe[bpi];
    u64 k = nsh_m(nsh_m(b->key ^ 0x5350495045ull, vec[0]), b->has_ps ? vec[1] : 0);
    int ix = nsh_pipe_find_lf(k); if (ix >= 0) return (u32)ix + 1;
    nsh_lock(); u32 hs; ix = nsh_pipe_find(k, &hs);
    if (ix < 0) {
        UdrPipelineCreate *np = 0;
        if (g_nsh_npipe >= NSH_PIPE_N - 1 || hs == ~0u || !b->tpc || !(np = (UdrPipelineCreate *)malloc(sizeof *np))) { g_nsh_spk[5]++; nsh_unlock(); return 0; }
        mem_copy(np, b->tpc, sizeof *np);
        u32 pix = g_nsh_npipe++; NshPipe *p = &g_nsh_pipe[pix]; mem_fill(p, 0, sizeof *p);
        p->key = k; p->vkey = b->vkey; p->pre_ps_key = b->pre_ps_key; p->vs_var = svar[0]; p->ps_var = b->has_ps ? svar[1] : 0; p->ps_prog = b->ps_prog; p->has_ps = b->has_ps;
        p->pc = np; p->flip = (u32)g_nsh_flips; p->shaped = 1; p->base1 = bpi + 1; p->state = b->has_ps ? NP_WAIT_PS : NP_WAIT_VS;
        nsh_var_need(svar[0]); if (b->has_ps) nsh_var_need(svar[1]);
        __atomic_store_n(&g_nsh_pidx[hs], pix + 1, __ATOMIC_RELEASE); g_nsh_wait[g_nsh_nwait++] = pix; g_nsh_spk[1]++;
        nsh_advance(); ix = (int)pix;
    }
    nsh_unlock(); return (u32)ix + 1;
}
static int nsh_sp_class(u32 sp) {   /* 1 compiled ready, 2 alias, 3 pending, 4 failed */
    const NshPipe *p = &g_nsh_pipe[sp - 1]; u32 st = __atomic_load_n(&p->state, __ATOMIC_ACQUIRE);
    if (st == NP_READY) return p->alias ? 2 : 1; if (st == NP_FAILED) return 4; return 3;
}
/* submit (ngf_rf_resolve): CE words changed some bindings' shapes -> the variant(s) and pipeline for the final shapes */
static void nsh_sp_submit(NgfDraw *d, const u64 *nv, const NgfShCh *ch, u32 nch, u32 lost) {
    nsh_add(&g_nsh_sps[0], 1);
    if (lost || !d->sp) { nsh_add(&g_nsh_sps[5], 1); return; }   /* (refs are bounded at 32 per draw = the change list: lost cannot happen) */
    const NshPipe *p = &g_nsh_pipe[d->sp - 1]; if (!p->base1) { nsh_add(&g_nsh_sps[5], 1); return; }
    const NshPipe *b = &g_nsh_pipe[p->base1 - 1]; u32 svar[2] = {p->vs_var, p->ps_var};
    for (u32 st = 0; st < 2; st++) {
        if (nv[st] == d->sv[st]) continue;
        if (st == 1 && !p->has_ps) { nsh_add(&g_nsh_sps[5], 1); return; }
        const NshShw *rs = g_nsh_var[svar[st]].shw; if (!rs) { nsh_add(&g_nsh_sps[6], 1); return; }
        NshShw *w = (NshShw *)malloc(sizeof *w); if (!w) { nsh_add(&g_nsh_sps[5], 1); return; }
        mem_copy(w, rs, sizeof *w);
        for (u32 c = 0; c < nch; c++) if (ch[c].st == st && ch[c].j < w->n) nsh_shape_words(ch[c].type, ch[c].w, ch[c].dw, w->w[ch[c].j]);
        u32 v2 = nsh_shape_variant(st == 0 ? b->vs_var : b->ps_var, w->b, w->w, 0, w->n, nv[st]);
        free(w);
        if (v2 == ~0u) { nsh_add(&g_nsh_sps[4], 1); return; }
        svar[st] = v2;
    }
    u32 sp2 = nsh_spipe_get(p->base1 - 1, nv, svar);
    if (!sp2) { nsh_add(&g_nsh_sps[4], 1); return; }
    d->sp = sp2; d->sv[0] = nv[0]; d->sv[1] = nv[1]; nsh_add(&g_nsh_sps[nsh_sp_class(sp2)], 1);
}
static u32 nsh_shape16(u32 sc) { return ((sc ^ (sc >> 16)) & 0xFFFE) | 1u; }
static u64 g_nsh_sh_def[3][2], g_nsh_sh_ce[3], g_nsh_sh_draws[3], g_nsh_sh_pairs, g_nsh_sh_vecs, g_nsh_sh_full;   /* [img / smp / buf][default, other]; CE refs record vs submit shape [agree, differ, record-time unknown]; draws [all bindings default, some other, a binding unresolved]; distinct (pipeline, stage, vector); distinct vectors */
static u64 *g_nsh_sh_set, *g_nsh_sh_vset;
static int nsh_set_ins(u64 *t, u32 cap, u64 k, u64 *cnt) {
    if (!t) return 0; if (!k) k = 1; u32 h = (u32)((k * 0x9E3779B97F4A7C15ull) >> 40) & (cap - 1);
    for (u32 n = 0; n < 128; n++, h = (h + 1) & (cap - 1)) { u64 v = __atomic_load_n(&t[h], __ATOMIC_RELAXED); if (v == k) return 0;
        if (!v) { u64 z = 0; if (__atomic_compare_exchange_n(&t[h], &z, k, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) { nsh_add(cnt, 1); return 1; } if (z == k) return 0; } }
    nsh_add(&g_nsh_sh_full, 1); return 0; }
static u32 g_nsh_sh_dc[3];   /* the canonical shapes of the C3 default words (nsh_shape_cb) */
static int nsh_use_of(u32 type) { return type == UDR_BIND_SAMPLER ? 1 : (type == UDR_BIND_SAMPLED_IMAGE || type == UDR_BIND_STORAGE_IMAGE || type == UDR_BIND_COMBINED) ? 0 : 2; }
/* w46_m9_18 (--ngf-shape-unk N, dev, default OFF): a binding whose descriptor words are not known at record time no longer drops the WHOLE draw
   to the base pipeline (every binding at the fixed default shape). The unknown binding alone takes the default shape, the others keep theirs.
   1 = only the append counter (it has no shape: a raw storage buffer), 2 = every binding without words. */
static u32 g_nsh_shunk; static u64 g_nsh_shunk_n[2], g_nsh_shunk_draws;
static u32 g_ngf_c5_dimg, g_c5_dimg; static u64 g_c5_dimg_n[2];   /* w46_m9_18 --ngf-c5-dummyimg (ngf_c5.c): the placeholder image id; [2D sampled bindings given the placeholder, missing bindings of another kind (draw still rejected)] */
static u32 g_ngf_c5_depsz, g_c5_dszh[8][5];   /* w46_m9_24 R36 --ngf-c5-dep-sz; typed / registered depth sizes that differ: typed w, h, registered w, h, count */
static u64 g_c5_calv_h[8][6];   /* w46_m9_25 R29 (measurement): sampled images with an alias of the size but an incompatible format: base, alias format, wanted format, w, h, count */
/* w46_m9_28 R29 (--ngf-c5-buf-fwd, dev, default off): the game fills the memory of a registered image through a compute dispatch that
   binds that memory as a written buffer (seen: the 1920x1080 R8 image sampled by the forward and hair-lighting passes, written by a
   dispatch with no input but constants, every frame). NGF keeps buffer-written memory in spans; the image never received the bytes.
   After such a dispatch the written bytes are copied span -> staging buffer -> the image (core Vulkan copies). Rows are taken in
   address order at width * texel bytes: exact for content that is uniform over the surface (a memory fill); tile order is not undone.
   Reads: NGF registry entries, NGF span offsets, the binding the game supplied. No E6 symbol, no register word. Counters: [0] written
   buffer bindings of dispatches looked up, [1] of them over a registered image of that size, [2] forwards emitted, [3] refused. */
static u32 g_ngf_c5_buffwd; static u64 g_bfw_n[4];
static u32 g_ngf_c5_freshchain; static u64 g_frc_n;   /* w46_m9_35 R40 --ngf-c5-fresh-chain N: bindings of mip-chained registry textures above 1 MB taken content-keyed */
/* audit w10 BIND (dev options, all default OFF; the counters run always - "w10 BIND" line of the C5 report):
   --ngf-c5-viewchk  a registry image whose view format is not Vulkan view-compatible with the image (texel size / block class differ) is not
                     bound (undefined reinterpretation); the alias / twin / dynamic-texture lookups resolve the T# instead
   --ngf-c5-viewsz   colour aliases are sampled through any view-compatible format (same texel size, same block class), not only sRGB/UNORM pairs
   --ngf-c5-mipalias a single-level T# with base level > 0 finds the alias its storage write made (keyed by the LEVEL's size), exact size only
   --ngf-c5-dtgpuw   no image is built from game memory for a base NGF renders / stores to (that memory does not hold the GPU's texels)
   n: [0] registry bindings with an incompatible view, [1] registry bindings of another size (cls 2), [2] incompatible registry bindings dropped,
      [3] alias views accepted by size class only, [4] level > 0 reads bound to a level-0-sized alias (old lookup), [5] level > 0 reads bound to
      the level's alias, [6] dynamic textures asked for over a GPU-written base, [7] of them refused */
/* audit w10 --ngf-c5-aliasswz: a colour alias / depth twin bound for a T# keeps the T#'s DST_SEL swizzle (it was dropped: identity), as the
   registry and dynamic-texture bindings do; n: [8] alias bindings, [9] twin bindings whose non-identity T# swizzle was / would be dropped */
/* audit w10 (coordinator 17 Dec, light-shaft soft-particle depth): n [10] R32F / R16 reads of a depth / stencil base of the window that found
   no twin (served by the registry colour image / fresh / dyntex instead of the depth the game rendered), [11] twin lookups that skipped a
   twin of the exact key because the registry identity at the base changed (a new, empty twin is made for the next depth use) */
static u32 g_w10_viewchk, g_w10_viewsz, g_w10_mipalias, g_w10_dtgpuw, g_w10_aliasswz; static u64 g_w10_bn[12];
static u32 g_ngf_c5_freshres; static u64 g_frr_n[4];   /* w46_m9_34 R39 --ngf-c5-fresh-res: [0] fresh candidates checked, [1] kept with the registry image (bound level not resident), [2] taken fresh */
static u32 g_ngf_c5_rtfmt;   /* w46_m9_24 R29 --ngf-c5-rt-fmt: the size rule of --ngf-c5-rt-vp + the format the pipeline writes */
static u32 g_ngf_c5_rtvp;   /* w46_m9_23 R30 --ngf-c5-rt-vp (ngf_c5.c c5_target, ngf_res.c ngf_res_rt_image_vp) */
static u32 g_ngf_c5_clrtyped; static u64 g_c5_clu_n[2];   /* w46_m9_21 R28 --ngf-c5-clr-typed (ngf_c5.c c5_clear): [standalone depth / stencil clears whose buffer is not registered, of them issued by the typed size] */
static u32 g_ngf_c5_d16stg; static u64 g_n234_d16stg_n;   /* n234 D16STG (audit w2 D16STG; --ngf-c5-d16stg, dev, OFF; ngf_c5.c c5_stg_over) */
static u32 g_ngf_c5_vpclear; static u64 g_c5_vpc_n[3];   /* w46_m9_19 --ngf-c5-vpclear (ngf_c5.c): [depth / stencil clears, of them made smaller by the viewport, of them empty (skipped)] */
static u32 g_c5_xrf_f[8][4];   /* w46_m9_22: --ngf-x-rtfill 'target format not handled' by kind: [udr format, width, height, count] */
static u32 g_ngf_x_rtfill; static u64 g_c5_xrf_n[5];   /* w46_m9_20 --ngf-x-rtfill (ngf_c5.c): EXPERIMENTAL PROOF, not a fix. [dispatches with one written buffer, of them at a registered render target's address, uniform pattern -> image cleared, pattern not uniform / not readable, target format not handled] */
static u32 g_ngf_c5_ibsz, g_ngf_c5_norst; static u64 g_w46ib_n[4], g_w46nr_n;   /* w46_mc2 --ngf-c5-ibsize / --ngf-c5-norestart (dev, OFF): [indexed-offset draws reading past setIndexBufferSize, fixed, not fixed (no scratch), indices past the size]; strip pipelines made without restart */
static u32 g_ngf_c5_quadx; static u64 g_c5_qx_n[4];   /* w46_m9_18 --ngf-c5-quadx (ngf_c5.c): [indexed quad lists converted, auto lists over 4096 quads converted, not converted (no space / unreadable), quads] */
static void nsh_shape_defw(u32 type, u32 *c, u32 *f) {   /* the C3 default words of a binding type (as nsh_shape_init), canonical and full */
    static const u32 wi[8] = {0, 10u << 20, 0, (9u << 28) | 0xFAC, 0, 0, 0, 0}, ws[8] = {0, 0, 0, 0, 0, 0, 0, 0}, wb[8] = {0, 0, 0, 0xFAC | (7u << 12) | (14u << 15), 0, 0, 0, 0};
    int u = type == UDR_BIND_SAMPLER ? 1 : (type == UDR_BIND_SAMPLED_IMAGE || type == UDR_BIND_STORAGE_IMAGE || type == UDR_BIND_COMBINED) ? 0 : 2;
    const u32 *w = u == 0 ? wi : u == 1 ? ws : wb; nsh_shape_words(type, w, u == 0 ? 8 : 4, c); if (f) for (int i = 0; i < 8; i++) f[i] = w[i]; }
static int nsh_shunk_takes(u32 src) { return g_nsh_shunk > 1 || (g_nsh_shunk == 1 && src == UDR_SRC_GDS); }
static void nsh_shape_init(void) {
    if (g_nsh_sh_dc[0]) return;
    u32 wi[8] = {0, 10u << 20, 0, (9u << 28) | 0xFAC, 0, 0, 0, 0}, ws[4] = {0, 0, 0, 0}, wb[4] = {0, 0, 0, 0xFAC | (7u << 12) | (14u << 15)};
    g_nsh_sh_dc[1] = nsh_shape_canon(UDR_BIND_SAMPLER, ws, 4); g_nsh_sh_dc[2] = nsh_shape_canon(UDR_BIND_STORAGE_BUFFER, wb, 4);
    g_nsh_sh_set = (u64 *)calloc(1u << 20, 8); g_nsh_sh_vset = (u64 *)calloc(1u << 18, 8);
    __atomic_store_n(&g_nsh_sh_dc[0], nsh_shape_canon(UDR_BIND_SAMPLED_IMAGE, wi, 8), __ATOMIC_RELEASE);
}
static int nsh_shape_isdef(u32 type, u32 sc) { int u = nsh_use_of(type); u32 d = g_nsh_sh_dc[u]; if (u == 0) return (sc & ~2u) == (d & ~2u); return sc == d; }
/* submit side (ngf_rf_resolve): the record-time shape (packed in the ref's type bits 16-31, 0 = unknown) vs the submit-time words */
static void nsh_shape_ref(u32 tp, const u32 *w, u32 dw) {
    u32 rs = tp >> 16; u32 sc = nsh_shape_canon(tp & 0xFFFF, w, dw);
    if (!rs) nsh_add(&g_nsh_sh_ce[2], 1); else nsh_add(&g_nsh_sh_ce[nsh_shape16(sc) == rs ? 0 : 1], 1);
}
typedef struct { u32 df, rf; u64 n_same, n_other; } NshFp; static NshFp g_nsh_fp[24]; static u32 g_nsh_fp_n; static u64 g_nsh_fp_other; static volatile u32 g_nsh_fp_lk;
static void nsh_fp_note(u32 df, u32 rf, int same) {
    feas_lock(&g_nsh_fp_lk);
    u32 i = 0; for (; i < g_nsh_fp_n; i++) if (g_nsh_fp[i].df == df && g_nsh_fp[i].rf == rf) break;
    if (i == g_nsh_fp_n) { if (g_nsh_fp_n < 24) { g_nsh_fp[i].df = df; g_nsh_fp[i].rf = rf; g_nsh_fp_n++; } else i = 99; }
    if (i == 99) g_nsh_fp_other++; else if (same) g_nsh_fp[i].n_same++; else g_nsh_fp[i].n_other++;
    feas_unlock(&g_nsh_fp_lk);
}
/* C4d (dev, --ngf-desc-cache): descriptor words -> an NGF binding record (UdrBinding fields: image id + view format + swizzle + mip
   range / sampler id / buffer range), cached by the words (two 64-bit hashes + type; images also by the registry generation of
   their base). Striped locks; a miss resolves with BLOCKING registry lookups (never skipped). Consumed by C5. */
typedef struct { u64 k1, k2; u32 type, gen; UdrBinding b; u32 cls, ifmt; } NshDc;   /* ifmt (audit w10 VIEWCHK): the registry image's own format, 0 none */
enum { NSH_DC_N = 1 << 16, NSH_DC_LK = 256 };
static NshDc *g_nsh_dct; static volatile u32 g_nsh_dclk[NSH_DC_LK];
static u64 g_nsh_dc_kc[2], g_nsh_dc_kn[2];   /* C4d-2: CPU ticks / bindings: [images + samplers (cached), buffers (direct)] */
static u64 g_nsh_dcs[16], g_nsh_dc_img_cls[5], g_nsh_dc_cyc2, g_nsh_dc_n2, g_nsh_dc_buf_bytes, g_nsh_dc_lvlmiss;   /* dcs: 0 lookups, 1 hits, 2 misses, 3 stale (generation), 4 images resolved, 5 not registered, 6 samplers, 7 sampler failed, 8 buffers, 9 buffer zero base, 10 buffer unreadable, 11 evictions, 12 view-format, 13 T# undecodable */
typedef struct { u64 dcs[16], dc_img_cls[5], dc_cyc2, dc_n2, dc_buf_bytes, dc_lvlmiss, dc_kc[2], dc_kn[2], bm[24]; } NshTl;
static NshTl *g_nsh_tls[256]; static volatile u32 g_nsh_tlid[256]; static NshTl g_nsh_tl_sink;   /* per-thread blocks by thread id (no CRT TLS in this exe) */
static NshTl *nsh_tl(void) {
    u32 tid; __asm__ volatile("movl %%gs:0x48, %0" : "=r"(tid));   /* TEB ClientId.UniqueThread (x64) */
    u32 h = (tid * 2654435761u) >> 24;
    for (u32 n = 0; n < 256; n++, h = (h + 1) & 255) {
        u32 v = __atomic_load_n(&g_nsh_tlid[h], __ATOMIC_ACQUIRE);
        if (v == tid) { NshTl *t = __atomic_load_n(&g_nsh_tls[h], __ATOMIC_ACQUIRE); return t ? t : &g_nsh_tl_sink; }
        if (!v) { u32 z = 0; if (__atomic_compare_exchange_n(&g_nsh_tlid[h], &z, tid, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) { NshTl *t = (NshTl *)calloc(1, sizeof *t); __atomic_store_n(&g_nsh_tls[h], t, __ATOMIC_RELEASE); return t ? t : &g_nsh_tl_sink; }
                  if (z == tid) { NshTl *t = __atomic_load_n(&g_nsh_tls[h], __ATOMIC_ACQUIRE); return t ? t : &g_nsh_tl_sink; } }
    }
    return &g_nsh_tl_sink;   /* (over 256 threads: a shared sink; counts may race, never crash) */
}
static void nsh_tla(u64 *c, u64 v) { *c += v; }
static u64 g_nsh_bm[24];
static void nsh_tl_fold(void) {   /* report time: per-thread counters into the globals (once) */
    static int done; if (done) return; done = 1;
    for (u32 i = 0; i < 257; i++) { const NshTl *t = i < 256 ? __atomic_load_n(&g_nsh_tls[i], __ATOMIC_ACQUIRE) : &g_nsh_tl_sink; if (!t) continue;
        for (int k = 0; k < 16; k++) g_nsh_dcs[k] += t->dcs[k]; for (int k = 0; k < 5; k++) g_nsh_dc_img_cls[k] += t->dc_img_cls[k];
        g_nsh_dc_cyc2 += t->dc_cyc2; g_nsh_dc_n2 += t->dc_n2; g_nsh_dc_buf_bytes += t->dc_buf_bytes; g_nsh_dc_lvlmiss += t->dc_lvlmiss;
        for (int k = 0; k < 2; k++) { g_nsh_dc_kc[k] += t->dc_kc[k]; g_nsh_dc_kn[k] += t->dc_kn[k]; } for (int k = 0; k < 24; k++) g_nsh_bm[k] += t->bm[k]; }
}
static void nsh_dc_resolve(u32 type, const u32 *w, u32 dw, NshDc *e) {
    h_memset(&e->b, 0, sizeof e->b); e->b.type = type; e->cls = 0; e->gen = 0; e->ifmt = 0;
    if (type == UDR_BIND_SAMPLED_IMAGE || type == UDR_BIND_STORAGE_IMAGE || type == UDR_BIND_COMBINED) {
        UdrTexDesc d; if (dw < 8 || udr_tsharp_decode(w, &d)) { nsh_tla(&nsh_tl()->dcs[13], 1); e->cls = 9; return; }
        NgfImgBind ib; if (!ngf_res_img_bind(&d, &ib)) { nsh_tla(&nsh_tl()->dcs[5], 1); e->cls = 8; e->gen = ngf_res_bgen(d.base); return; }
        e->gen = ib.gen; e->cls = ib.cls; e->ifmt = ib.img_fmt; e->b.id = ib.id; e->b.view_format = ib.view_fmt; e->b.base_mip = ib.base_mip; e->b.mip_count = ib.mip_count;
        e->b.swizzle = type == UDR_BIND_STORAGE_IMAGE ? 0 : (w[3] & 0xFFF) == 0xFAC ? 0 : (w[3] & 0xFFF);   /* T# DST_SEL (identity -> 0) */
        nsh_tla(&nsh_tl()->dcs[4], 1); nsh_tla(&nsh_tl()->dc_img_cls[ib.cls < 4 ? ib.cls : 4], 1); if (ib.view_fmt) nsh_tla(&nsh_tl()->dcs[12], 1); if (ib.lvl_missing) nsh_tla(&nsh_tl()->dc_lvlmiss, 1);
        if (type == UDR_BIND_COMBINED && dw >= 12) e->b.sampler = ngf_res_sampler(w + 8);
    } else if (type == UDR_BIND_SAMPLER) {
        if (dw < 4) { nsh_tla(&nsh_tl()->dcs[7], 1); return; }
        e->b.id = ngf_res_sampler(w); nsh_tla(&nsh_tl()->dcs[e->b.id ? 6 : 7], 1);
    } else {
        nsh_tla(&nsh_tl()->dcs[8], 1); if (dw < 4) return;
        u64 base = (u64)w[0] | ((u64)(w[1] & 0xFFF) << 32), stride = (w[1] >> 16) & 0x3FFF, bytes = stride ? stride * (u64)w[2] : (u64)w[2];
        e->b.offset = base; e->b.range = bytes;   /* C5: the range is copied into NGF's buffer ring at submit (CPU memory) */
        if (!base) nsh_tla(&nsh_tl()->dcs[9], 1); else if (g_nsh_bufm && !mem_ok(base, bytes < 4096 ? (bytes ? bytes : 1) : 4096)) nsh_tla(&nsh_tl()->dcs[10], 1);   /* C4d-3: readability only measured (C5 checks the range it copies) */
        nsh_tla(&nsh_tl()->dc_buf_bytes, bytes);
    }
}
static void nsh_dc_cache(u32 type, const u32 *w, u32 dw) {
    u64 t0 = __builtin_ia32_rdtsc();
    if (type != UDR_BIND_SAMPLER && type != UDR_BIND_SAMPLED_IMAGE && type != UDR_BIND_STORAGE_IMAGE && type != UDR_BIND_COMBINED) {
        NshDc tmp; nsh_dc_resolve(type, w, dw, &tmp); u64 c = __builtin_ia32_rdtsc() - t0;
        nsh_tla(&nsh_tl()->dc_kc[1], c); nsh_tla(&nsh_tl()->dc_kn[1], 1); nsh_tla(&nsh_tl()->dc_cyc2, c); nsh_tla(&nsh_tl()->dc_n2, 1); return; }
    if (!g_nsh_dct) { NshDc *n = (NshDc *)calloc(NSH_DC_N, sizeof(NshDc)); if (n) { NshDc *z = 0; if (!__atomic_compare_exchange_n(&g_nsh_dct, &z, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) free(n); } if (!g_nsh_dct) return; }
    u64 k1 = 1469598103934665603ull, k2 = 0x9E3779B97F4A7C15ull; u32 n = dw > 12 ? 12 : dw;
    for (u32 i = 0; i < n; i++) { k1 = (k1 ^ w[i]) * 1099511628211ull; k2 = (k2 + w[i]) * 0xC2B2AE3D27D4EB4Full; k2 ^= k2 >> 29; }
    k1 ^= type; k2 ^= (u64)dw << 56; if (!k1) k1 = 1;
    u32 ix = (u32)(k1 >> 40) & (NSH_DC_N - 1); volatile u32 *lk = &g_nsh_dclk[ix & (NSH_DC_LK - 1)]; NshDc *e = &g_nsh_dct[ix];
    nsh_tla(&nsh_tl()->dcs[0], 1);
    feas_lock(lk);
    int img = type == UDR_BIND_SAMPLED_IMAGE || type == UDR_BIND_STORAGE_IMAGE || type == UDR_BIND_COMBINED;
    if (e->k1 == k1 && e->k2 == k2 && e->type == type) {
        if (!img || e->gen == ngf_res_bgen(((u64)w[0] << 8) | ((u64)(w[1] & 0x3F) << 40))) { nsh_tla(&nsh_tl()->dcs[1], 1); feas_unlock(lk); goto done; }
        nsh_tla(&nsh_tl()->dcs[3], 1);
    } else { nsh_tla(&nsh_tl()->dcs[2], 1); if (e->k1) nsh_tla(&nsh_tl()->dcs[11], 1); }
    e->k1 = k1; e->k2 = k2; e->type = type; nsh_dc_resolve(type, w, dw, e);
    feas_unlock(lk);
done:
    { u64 c = __builtin_ia32_rdtsc() - t0; nsh_tla(&nsh_tl()->dc_kc[0], c); nsh_tla(&nsh_tl()->dc_kn[0], 1); nsh_tla(&nsh_tl()->dc_cyc2, c); nsh_tla(&nsh_tl()->dc_n2, 1); }
}
/* C5 prep (--ngf-buf-meas): bm[0..2] bindings constant / bulk / written, 3 class unknown, 4 constant bytes read (static), 5 constant
   bindings whose V# range is below the static extent, 6 bulk + written bytes (V# range, each clipped at 64 MB), 7 vertex-fetch bindings,
   8 CE-backed skipped, 9 ranges clipped, 10 dynamic-scalar bulk bindings, 11 regions content-hashed, 12 of them seen in an earlier flip,
   13 content changed since that flip, 14 bytes of the changed regions, 15 hash cycles, 16 draws measured, 17 per-flip region table full;
   per flip (shared): distinct (base, range) regions and their bytes, peak and sum; run-distinct regions and bytes */
enum { NBM_FT = 1 << 16, NBM_RT = 1 << 20 };
static u64 *g_nbm_ft, *g_nbm_rk, *g_nbm_rh; static volatile u64 g_nbm_fn, g_nbm_fb, g_nbm_fh; static u64 g_nbm_fpk_n, g_nbm_fpk_b, g_nbm_fsum_n, g_nbm_fsum_b, g_nbm_flips, g_nbm_rn, g_nbm_rb, g_nbm_rfull, g_nbm_fl_cur;
static u64 nbm_hash_region(u64 base, u64 n) {   /* sampled content hash: 64 bytes of each 4 KB page, at most 256 pages */
    u64 h = 0x43354255ull; u64 lim = n < (1ull << 16) ? n : (1ull << 16);   /* 16 pages (N118: 256 pages x 512 regions cost 2.4-10 ms per flip) */
    for (u64 p = 0; p < lim; p += 4096) { u64 a = base + p, k = lim - p < 64 ? lim - p : 64; if (!mem_ok(a, k)) { h = nsh_m(h, 0xDEAD); continue; } h = nsh_hb(h, (const void *)a, k); }
    return h | 1;
}
static void nsh_bm_note(NshTl *t, u32 cls, u32 fl, u32 cext, const u32 *w, u32 dw) {
    if (dw < 4) return;
    if (!cls || cls > 3) { t->bm[3]++; return; }
    u64 base = (u64)w[0] | ((u64)(w[1] & 0xFFF) << 32), stride = (w[1] >> 16) & 0x3FFF, bytes = stride ? stride * (u64)w[2] : (u64)w[2];
    t->bm[cls - 1]++; if (fl & 8) t->bm[7]++; if (fl & 2) t->bm[10]++;
    if (cls == 1) { t->bm[4] += cext < bytes ? cext : bytes; if (bytes < cext) t->bm[5]++; return; }
    if (bytes > (64ull << 20)) { bytes = 64ull << 20; t->bm[9]++; }
    t->bm[6] += bytes;
    if (!base || !g_nbm_ft) return;
    u64 key = nsh_m(base, bytes) | 1, fk = nsh_m(key, __atomic_load_n(&g_nbm_fl_cur, __ATOMIC_RELAXED)) | 1;
    u32 h = (u32)(fk >> 40) & (NBM_FT - 1); int first = 0;
    for (u32 n = 0; n < 32; n++, h = (h + 1) & (NBM_FT - 1)) { u64 v = __atomic_load_n(&g_nbm_ft[h], __ATOMIC_RELAXED); if (v == fk) break;
        if (!v) { u64 z = 0; if (__atomic_compare_exchange_n(&g_nbm_ft[h], &z, fk, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) { first = 1; break; } if (z == fk) break; }
        if (n == 31) t->bm[17]++; }
    if (!first) return;
    __atomic_add_fetch(&g_nbm_fn, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_nbm_fb, bytes, __ATOMIC_RELAXED);
    u32 r = (u32)(key >> 36) & (NBM_RT - 1); u64 *slot = 0; int isnew = 0;
    for (u32 n = 0; n < 64; n++, r = (r + 1) & (NBM_RT - 1)) { u64 v = __atomic_load_n(&g_nbm_rk[r], __ATOMIC_RELAXED); if (v == key) { slot = &g_nbm_rh[r]; break; }
        if (!v) { u64 z = 0; if (__atomic_compare_exchange_n(&g_nbm_rk[r], &z, key, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) { slot = &g_nbm_rh[r]; isnew = 1; break; } if (z == key) { slot = &g_nbm_rh[r]; break; } } }
    if (!slot) { __atomic_add_fetch(&g_nbm_rfull, 1, __ATOMIC_RELAXED); return; }
    if (isnew) { __atomic_add_fetch(&g_nbm_rn, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_nbm_rb, bytes, __ATOMIC_RELAXED); }
    if (__atomic_add_fetch(&g_nbm_fh, 1, __ATOMIC_RELAXED) > 64) return;   /* at most 64 regions hashed per flip */
    u64 c0 = __builtin_ia32_rdtsc(), hv = nbm_hash_region(base, bytes); t->bm[15] += __builtin_ia32_rdtsc() - c0; t->bm[11]++;
    u64 old = __atomic_exchange_n(slot, hv, __ATOMIC_RELAXED);
    if (old) { t->bm[12]++; if (old != hv) { t->bm[13]++; t->bm[14] += bytes; } }
}
static void nsh_bm_flip(void) {
    if (!g_nsh_bufm) return;
    if (!g_nbm_ft) { g_nbm_ft = (u64 *)calloc(NBM_FT, 8); g_nbm_rk = (u64 *)calloc(NBM_RT, 8); g_nbm_rh = (u64 *)calloc(NBM_RT, 8); if (!g_nbm_ft || !g_nbm_rk || !g_nbm_rh) { free(g_nbm_ft); free(g_nbm_rk); free(g_nbm_rh); g_nbm_ft = g_nbm_rk = g_nbm_rh = 0; g_nsh_bufm = 0; return; } }
    u64 n = __atomic_exchange_n(&g_nbm_fn, 0, __ATOMIC_RELAXED), b = __atomic_exchange_n(&g_nbm_fb, 0, __ATOMIC_RELAXED); __atomic_store_n(&g_nbm_fh, 0, __ATOMIC_RELAXED);
    if (g_nbm_flips) { g_nbm_fsum_n += n; g_nbm_fsum_b += b; if (n > g_nbm_fpk_n) g_nbm_fpk_n = n; if (b > g_nbm_fpk_b) g_nbm_fpk_b = b; }
    g_nbm_flips++; __atomic_store_n(&g_nbm_fl_cur, g_nbm_flips, __ATOMIC_RELAXED);
    if ((g_nbm_flips & 15) == 0) h_memset(g_nbm_ft, 0, 8ull * NBM_FT);   /* keys carry the flip number: a clear every 16 flips keeps the table from filling */
}
static void nsh_bm_report(void) {
    if (!g_nsh_bufm) return;
    u64 *m = g_nsh_bm, tb = m[0] + m[1] + m[2], fl = g_nbm_flips > 1 ? g_nbm_flips - 1 : 1, tps = plat_ticks_per_sec(), tk = g_nsh_tsc_per_tick ? g_nsh_tsc_per_tick : 1, mhz = tps / 1000000 ? tps / 1000000 : 1;
    say("      C5 prep buffer measurement (--ngf-buf-meas; trusted record-time words, CE-backed skipped "); say_dec((i64)m[8]); say("): bindings "); say_dec((i64)tb); say(": constant-like "); say_dec((i64)m[0]); say(", bulk read "); say_dec((i64)m[1]); say(" (vertex fetch "); say_dec((i64)m[7]); say(", dynamic scalar "); say_dec((i64)m[10]); say("), GPU-written "); say_dec((i64)m[2]); say(", class unknown "); say_dec((i64)m[3]);
    say("; constant bytes read "); say_dec((i64)(m[0] ? m[4] / m[0] : 0)); say(" per binding avg, "); say_dec((i64)(m[4] / fl / 1024)); say(" KB per flip (V# range below the static extent "); say_dec((i64)m[5]); say(")");
    say("; bulk + written V# bytes "); say_dec((i64)((m[1] + m[2]) ? m[6] / (m[1] + m[2]) / 1024 : 0)); say(" KB per binding avg (clipped at 64 MB: "); say_dec((i64)m[9]); say(")\n");
    say("        regions (distinct base + range) per flip: avg "); say_dec((i64)(g_nbm_fsum_n / fl)); say(" / "); say_dec((i64)(g_nbm_fsum_b / fl >> 20)); say(" MB, peak "); say_dec((i64)g_nbm_fpk_n); say(" / "); say_dec((i64)(g_nbm_fpk_b >> 20)); say(" MB; distinct over the run "); say_dec((i64)g_nbm_rn); say(" / "); say_dec((i64)(g_nbm_rb >> 20)); say(" MB (table full "); say_dec((i64)g_nbm_rfull); say(", per-flip table full "); say_dec((i64)m[17]); say(")");
    say("; content (sampled hash of <= 16 pages, <= 64 regions per flip): hashed "); say_dec((i64)m[11]); say(", seen in an earlier flip "); say_dec((i64)m[12]); say(", CHANGED "); say_dec((i64)m[13]); say(" ("); say_dec((i64)(m[14] >> 20)); say(" MB); hash CPU "); say_dec((i64)(m[15] / tk * 1000 / mhz / 1000 / fl)); say(" us per flip (measurement cost)\n");
}
/* w46_m9_14 (--ngf-mipseen, dev, default OFF): NATIVE feed of the game's mip statistics report (sceGnmSetupMipStatsReport; e3_hle.c
   'popin'). The game's texture streaming keeps a texture's top level resident only when the platform reports the texture as sampled;
   with no report it keeps level 1 of everything and the top level only from its distance heuristic (STATUS 243, confirmed live).
   Until now only E6's draw path marked textures (e6_vk.c ms_seen), so in NGF-only NO texture was ever reported. Here every sampled-image
   binding of a draw NGF records marks its texture (T# word 0, the key ms_report looks up); the report itself is the existing
   --mip-stats drawn writer (the option switches it on when no --mip-stats mode was given). No E6 data, no GPU model: which textures
   the game's own draws bind. Which LEVEL a draw samples is not measured (drawn = 'top level wanted', more than a PS4 asks for). */
static u32 g_ngf_mipseen; static u64 g_nsh_ms_marks;
static void nsh_dc_class(u32 type, const u32 *w, u32 dw, int tr) {
    if (g_ngf_mipseen && dw >= 8 && (type == UDR_BIND_SAMPLED_IMAGE || type == UDR_BIND_COMBINED)) { ms_seen(w[0]); __atomic_fetch_add(&g_nsh_ms_marks, 1, __ATOMIC_RELAXED); }
    if (g_nsh_dcache && tr != 1) nsh_dc_cache(type, w, dw);   /* trusted words (record time) and submit-time CE words; not the stale record-time CE memory */
    if (type == UDR_BIND_SAMPLED_IMAGE || type == UDR_BIND_STORAGE_IMAGE || type == UDR_BIND_COMBINED) {
        if (dw != 8) { nsh_add(&g_nsh_dc_img[tr][NDI_DWORDS], 1); return; }
        u32 z = 0; for (u32 i = 0; i < 8; i++) z |= w[i];
        if (!z) { nsh_add(&g_nsh_dc_img[tr][NDI_ZERO], 1); return; }
        UdrTexDesc d; if (udr_tsharp_decode(w, &d)) { nsh_add(&g_nsh_dc_img[tr][NDI_BAD], 1); return; }
        u32 f = 0, rw = 0, rh = 0; int r = ngf_res_try_lookup(d.base, &f, &rw, &rh);
        if (r < 0) { nsh_add(&g_nsh_dc_img[tr][NDI_BUSY], 1); return; }
        if (!r) { nsh_add(&g_nsh_dc_img[tr][NDI_MISS], 1); if (tr == 2) ngf_res_miss_sample(&d); return; }
        nsh_add(&g_nsh_dc_img[tr][NDI_HIT], 1);
        nsh_add(&g_nsh_dc_fmt[!f ? 2 : f == d.fmt ? 0 : 1], 1); nsh_add(&g_nsh_dc_size[rw == d.w && rh == d.h ? 0 : 1], 1);
        if (f && f != d.fmt) { nsh_fp_note(d.fmt, f, rw == d.w && rh == d.h);
            u32 na = 0, fam0 = 0; int a = ngf_res_alias_probe(d.base, d.fmt, d.w, d.h, &na, &fam0);
            nsh_add(&g_nsh_al[a < 0 ? 3 : a], 1); nsh_add(&g_nsh_al_n[na > 4 ? 4 : na], 1); nsh_add(&g_nsh_al_fam[fam0 > 6 ? 6 : fam0], 1); }
    } else if (type == UDR_BIND_SAMPLER) {
        nsh_add(&g_nsh_dc_smp[tr][(w[0] | w[1] | w[2] | w[3]) != 0], 1);
    } else {   /* UDR_BIND_STORAGE_BUFFER / UNIFORM_BUFFER: a V# */
        if (dw < 4) { nsh_add(&g_nsh_dc_buf[tr][NDB_ZERO], 1); return; }
        u64 base = (u64)w[0] | (u64)(w[1] & 0xFFF) << 32; u32 stride = (w[1] >> 16) & 0x3FFF, rec = w[2];
        if (!(w[0] | w[1] | w[2] | w[3])) { nsh_add(&g_nsh_dc_buf[tr][NDB_ZERO], 1); return; }
        nsh_add(&g_nsh_dc_buf_nochk, 1);   /* (inside a registered image: not checked) */
        if (!base || !rec) { nsh_add(&g_nsh_dc_buf[tr][NDB_NOREC], 1); return; }
        u64 sz = (u64)rec * (stride ? stride : 1); if (sz > 4096) sz = 4096;
        nsh_add(&g_nsh_dc_buf[tr][mem_ok(base, sz) ? NDB_READ : NDB_UNREAD], 1);
    }
}
#include "ngf_c5.c"   /* C5 M5-0 (--ngf-c5-frame): the frame rendered by NGF alone (uses the resolution below) */
static void nsh_dc_draw(const NgfSt *s, u8 kind, u32 count, u32 off, u64 iaddr) {
    if (g_ngf_tl && !(g_ngf_c5_tdraw && g_ngf_c5_frame && s->tess.stages == 0x45)) w46_tl_other(s, kind, count);   /* w46_m9_11 HOOK (--ngf-tess-log, dev, OFF): other stage sets / PS in range */
    if (g_ngf_c5_tdraw && g_ngf_c5_frame && s->tess.stages == 0x45) { u32 tk_ = g_ngf_tl ? w46_tl_pre(s, kind, count) : 0; ngf_c5_tdraw(s, kind, count, off, iaddr); if (tk_) w46_tl_post(); return; }   /* w46_m9_11 HOOK: pre / post around the tessellated draw */
    if (g_ngf_gs && g_ngf_c5_frame && s->tess.stages == 0xb0) { ngf_c5_gdraw(s, kind, count, off, iaddr); return; }   /* w60_214 (--ngf-gs): native geometry stage (its own path) */   /* w60_190: native tessellation (its own path) */
    int c5 = g_ngf_c5_frame && __atomic_load_n(&g_c5_cap, __ATOMIC_ACQUIRE) == 1; if (c5) c5_cnt(C5R_WINDOW, 1);
    if (!s->nsh.valid || s->nsh.cls != 0 || !s->nsh.pidx1) { nsh_add(&g_nsh_dc_skip_cls, 1);
        if (c5) { if (s->nsh.valid && s->nsh.cls == 2) c5_clear(s); else c5_cnt(C5R_CLS, 1); }   /* C5: explicit depth ops (class 2) */
        return; }
    if (c5) c5_pw_wait(0, s->nsh.pidx1 - 1);   /* w60_235 (--ngf-c5-pipewait) */
    const NshPipe *p = &g_nsh_pipe[s->nsh.pidx1 - 1];
    if (__atomic_load_n(&p->state, __ATOMIC_ACQUIRE) != NP_READY) { nsh_add(&g_nsh_dc_skip_pipe, 1); if (c5) { c5_cnt(C5R_PIPE, 1); if (g_ngf_xfail && __atomic_load_n(&p->state, __ATOMIC_ACQUIRE) == NP_FAILED) nsh_xp_note(s->vs, s->ps, p->key); if (s->ts.dop & 0x1F) c5_clear(s); } return; }   /* w60_164: a clrcol draw not made still clears (its own record) */
    NgfC5W *cw = c5 ? (g_w47_cw ? w47_cw_get() : (NgfC5W *)calloc(1, sizeof(NgfC5W))) : 0; u32 c5sp = 0;   /* w47 CWPOOL (--ngf-c5-cwpool): pooled block */ if (cw) cw->ps = s->ps;   /* w60_167 */   /* heap, not the game thread's stack (fibers) */
    nsh_add(&g_nsh_dc_draws, 1);
    nsh_shape_init(); int sh_all = 1, sh_unk = 0;
#if NGF_PM4_COMPARE
    nc_xc_begin();
#endif
    u32 shp[NSH_MAXB][8], shpf[NSH_MAXB][8]; u16 shb[NSH_MAXB]; u32 svar[2] = {~0u, ~0u}; u64 svec[2] = {0, 0};
    for (int st = 0; st < 2; st++) {
        u64 vec = 0x5348415045ull + (u64)st;
        if (st == 1 && !p->has_ps) break;
        const NshVar *x = &g_nsh_var[st == 0 ? p->vs_var : p->ps_var]; const NgfStageUd *ud = &s->ud[st == 0 ? 2 : 1];
        u32 nb = x->nbind; if (nb > NSH_MAXB || x->prog >= NSH_PROG_N) { if (cw && !cw->bad) cw->bad = C5R_UNRES; continue; }
        const NshProg *pg = &g_nsh_prog[x->prog];
        for (u32 j = 0; j < nb; j++) {
            const NshOrg *o = &x->org[j]; u32 w[8], ce = 0; u32 src = o->src < 6 ? o->src : 0; u64 rg = 0; u32 rboff = 0;
#if NGF_PROF   /* w47 P53 (profile builds only): [3] descriptor words, [4] C5 binding capture */
            u64 q0_ = __builtin_ia32_rdtsc(); int r = nsh_dc_words(ud, pg, o, w, &ce, &rg, &rboff); u64 q1_ = __builtin_ia32_rdtsc();
            if (cw) c5_bind(cw, x, j, r, w, o->dwords);
            u64 q2_ = __builtin_ia32_rdtsc(); __atomic_add_fetch(&g_w47_dp[3], q1_ - q0_, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_dp[4], q2_ - q1_, __ATOMIC_RELAXED);
#else
            int r = nsh_dc_words(ud, pg, o, w, &ce, &rg, &rboff);
            if (cw) c5_bind(cw, x, j, r, w, o->dwords);
#endif
            u32 shm = g_nsh_shmask ? x->b_shm[j] : 0, tyt = x->b_type[j] | shm << 8; if (g_nsh_shmask && nsh_use_of(x->b_type[j]) == 2) nsh_add(&g_nsh_shm_n[shm], 1);
            u32 sc = (r == DR_OK || r == DR_CE) ? nsh_shape_canon(tyt, w, o->dwords) : 0;
            int dsh = !sc && nsh_shunk_takes(o->src); if (dsh) { sc = g_nsh_sh_dc[nsh_use_of(x->b_type[j])]; nsh_add(&g_nsh_shunk_n[o->src == UDR_SRC_GDS ? 0 : 1], 1); }   /* w46_m9_18 */
            if (sc) { int u = nsh_use_of(x->b_type[j]), df = nsh_shape_isdef(x->b_type[j], sc); nsh_add(&g_nsh_sh_def[u][df ? 0 : 1], 1); if (!df) sh_all = 0; } else sh_unk = 1;
            vec += nsh_m(0x5348ull + j, sc);   /* C4c-2: additive, so the submit can replace one binding's term */
            if (g_nsh_shapes) { if (r == DR_OK || r == DR_CE) { nsh_shape_words(tyt, w, o->dwords, shp[j]); for (u32 i = 0; i < 8; i++) shpf[j][i] = i < o->dwords ? w[i] : 0; } else if (dsh) nsh_shape_defw(x->b_type[j], shp[j], shpf[j]); else { for (u32 i = 0; i < 8; i++) shp[j][i] = shpf[j][i] = 0; } }
            u32 xslot = 0;
#if NGF_PM4_COMPARE
            xslot = nc_xc_add((u32)nsh_use_of(x->b_type[j]), (u32)st, (r == DR_OK || r == DR_CE) ? w : 0, o->dwords, r == DR_OK ? nsh_dc_maddr(ud, pg, o) : 0, r == DR_CE ? 5u : (u32)o->src);
            if (r == DR_CE && nsh_use_of(x->b_type[j]) == 0) nsh_add(&g_nc_xnr[rg ? (xslot ? 0 : 1) : 2], 1);   /* C4b dev: CE-backed image bindings [linked for the submit replacement, no compare slot, no CE ref] */
#endif
            if (rg) { u32 mh = 0; if (r == DR_CE) for (u32 i = 0; i < o->dwords && i < 8; i++) mh = (mh ^ w[i]) * 0x9E3779B1u; ngf_ce_ref_add(rg, rboff, o->dwords | (xslot << 8), x->b_type[j] | (r == DR_CE && sc ? nsh_shape16(sc) << 16 : 0u), r == DR_CE ? mh | 1u : 0, sc, j | (u32)st << 8 | shm << 16); }
            nsh_add(&g_nsh_dc_stage_bind[st], 1); nsh_add(&g_nsh_dc_src[src][r], 1);
            if (ce & 8) { nsh_add(&g_nsh_dc_tbl, 1); if (ce & 1) nsh_add(&g_nsh_dc_ce[0], 1); else if (ce & 2) nsh_add(&g_nsh_dc_ce[1], 1); if (ce & 4) nsh_add(&g_nsh_dc_ce[2], 1); }
            if (r == DR_OK || r == DR_CE) nsh_dc_class(x->b_type[j], w, o->dwords, r == DR_CE);
            if (g_nsh_bufm && nsh_use_of(x->b_type[j]) == 2) { NshTl *t = nsh_tl(); if (r == DR_OK) nsh_bm_note(t, x->b_bcls[j], x->b_bfl[j], x->b_cext[j], w, o->dwords); else if (r == DR_CE) t->bm[8]++; }
        }
        if (g_nsh_shapes && nb && !sh_unk) { const NshReq *t = (const NshReq *)x->tmpl; u32 base = t ? t->base : 0;
            for (u32 j = 0; j < nb; j++) shb[j] = (u16)(x->b_binding[j] - base);   /* plan binding numbers (the request numbers them from base) */
            svar[st] = nsh_shape_variant(st == 0 ? p->vs_var : p->ps_var, shb, shp, shpf, nb, vec); svec[st] = vec; }
        else if (!nb) { svar[st] = st == 0 ? p->vs_var : p->ps_var; svec[st] = vec; }   /* no bindings: the base variant is the shaped one */
        if (nb) { nsh_set_ins(g_nsh_sh_vset, 1u << 18, vec, &g_nsh_sh_vecs); nsh_set_ins(g_nsh_sh_set, 1u << 20, (vec ^ ((u64)s->nsh.pidx1 << 1 | (u64)st)) * 0x9E3779B97F4A7C15ull, &g_nsh_sh_pairs); }
    }
    nsh_add(&g_nsh_sh_draws[sh_unk ? 2 : sh_all ? 0 : 1], 1);
    if (g_nsh_spipes) {   /* C4c-2: the record-time choice (the submit replaces it when CE words change a shape) */
        u32 sp = 0;
        if (!sh_unk && svar[0] != ~0u && (!p->has_ps || svar[1] != ~0u)) sp = nsh_spipe_get(s->nsh.pidx1 - 1, svec, svar);
        if (sp) { nsh_add(&g_nsh_spd[0], 1); nsh_add(&g_nsh_spd[nsh_sp_class(sp)], 1); } else nsh_add(&g_nsh_spd[5], 1);
        if (!sp && !sh_unk && !sh_all) {   /* w6 W6-5 (audit w6_cache, measurement only): the draw runs on the BASE pipeline, whose SPIR-V was made with
               the default shapes (2D float image, compare func 0 = NEVER, 32_32_32_32 buffer) although a binding's real shape differs:
               [0] such draws, [1] of them: a shaped variant not made (no template / variant table full), [2] shaped pipeline not made (table full) */
            nsh_add(&g_w6_spb[0], 1); nsh_add(&g_w6_spb[(svar[0] == ~0u || (p->has_ps && svar[1] == ~0u)) ? 1 : 2], 1); }
        ngf_sp_set(sp, svec); c5sp = sp;
    }
#if NGF_PROF   /* w47 P53: [5] C5 draw record (c5_end), [6] C5 recorded draws */
    if (cw) { u64 q3_ = __builtin_ia32_rdtsc(); c5_end(cw, s, s->nsh.pidx1, c5sp, kind, count, off, iaddr); if (g_w47_cw) w47_cw_put(cw); else c5_cw_free(cw); __atomic_add_fetch(&g_w47_dp[5], __builtin_ia32_rdtsc() - q3_, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_dp[6], 1, __ATOMIC_RELAXED); }
#else
    if (cw) { c5_end(cw, s, s->nsh.pidx1, c5sp, kind, count, off, iaddr); if (g_w47_cw) w47_cw_put(cw); else c5_cw_free(cw); }   /* w47 CWPOOL */
#endif
}
static void nsh_dc_report(void) {
    nsh_tl_fold(); nsh_bm_report();
    u64 tps = plat_ticks_per_sec(), tk = g_nsh_tsc_per_tick ? g_nsh_tsc_per_tick : 1, mhz = tps / 1000000 ? tps / 1000000 : 1;
    u64 ticks = g_nsh_dc_cyc / tk, ns = ticks * 1000 / mhz, nb = g_nsh_dc_stage_bind[0] + g_nsh_dc_stage_bind[1];
    say("NGF descriptors (C4a, --ngf-desc, measurement only): draws resolved "); say_dec((i64)g_nsh_dc_draws); say(" (skipped: answer not a pipeline "); say_dec((i64)g_nsh_dc_skip_cls); say(", pipeline not ready "); say_dec((i64)g_nsh_dc_skip_pipe);
    say("); bindings "); say_dec((i64)nb); say(" (VS "); say_dec((i64)g_nsh_dc_stage_bind[0]); say(", PS "); say_dec((i64)g_nsh_dc_stage_bind[1]); say(")\n");
    for (u32 s = 1; s < 6; s++) { u64 t = 0, ok = 0; for (u32 r = 0; r < DR_N; r++) t += g_nsh_dc_src[s][r]; if (!t) continue;
        ok = g_nsh_dc_src[s][DR_OK] + g_nsh_dc_src[s][DR_CE];
        say("      origin "); say(g_nsh_dc_srcname[s]); say(": "); say_dec((i64)t); say(" bindings, resolved "); say_dec((i64)ok); say(" ("); feas_pct(ok, t); say(")");
        for (u32 r = 2; r < DR_N; r++) if (g_nsh_dc_src[s][r]) { say(" | "); say(g_nsh_dr_name[r]); say(" "); say_dec((i64)g_nsh_dc_src[s][r]); }
        say("\n"); }
    { u64 te = g_nsh_dc_src[UDR_SRC_EUD][DR_OK] + g_nsh_dc_src[UDR_SRC_EUD][DR_CE] + g_nsh_dc_src[UDR_SRC_TABLE][DR_OK] + g_nsh_dc_src[UDR_SRC_TABLE][DR_CE];
      say("      table addresses computed (EUD + TABLE) "); say_dec((i64)g_nsh_dc_tbl); say(": inside a CE dump destination within 2 flips (would need the CE RAM snapshot) "); say_dec((i64)g_nsh_dc_ce[0]); say(" ("); feas_pct(g_nsh_dc_ce[0], g_nsh_dc_tbl);
      say("), only an older destination page "); say_dec((i64)g_nsh_dc_ce[1]); say(", exactly a dump base "); say_dec((i64)g_nsh_dc_ce[2]); say("; resolved EUD + TABLE bindings read from a CE destination (untrusted) "); say_dec((i64)(g_nsh_dc_src[UDR_SRC_EUD][DR_CE] + g_nsh_dc_src[UDR_SRC_TABLE][DR_CE]));
      say(" of "); say_dec((i64)te); say(" ("); feas_pct(g_nsh_dc_src[UDR_SRC_EUD][DR_CE] + g_nsh_dc_src[UDR_SRC_TABLE][DR_CE], te); say(")\n"); }
    for (int tr = 0; tr < 3; tr++) {
        say(tr == 2 ? "      classes of CE-backed words resolved at the game's SUBMIT from the backing dump's final payload (C4a-3):" : tr ? "      classes of words read from a CE destination (untrusted):" : "      classes of trusted words (user SGPRs, memory outside CE destinations, code):");
        u64 ih = g_nsh_dc_img[tr][NDI_HIT], it = 0; for (u32 k = 0; k < NDI_N; k++) it += g_nsh_dc_img[tr][k];
        say("\n        images "); say_dec((i64)it); say(": zero "); say_dec((i64)g_nsh_dc_img[tr][NDI_ZERO]); say(", T# not decodable "); say_dec((i64)g_nsh_dc_img[tr][NDI_BAD]); say(", not 8 dwords "); say_dec((i64)g_nsh_dc_img[tr][NDI_DWORDS]);
        say(", registry hit "); say_dec((i64)ih); say(" ("); feas_pct(ih, it); say("), miss "); say_dec((i64)g_nsh_dc_img[tr][NDI_MISS]); say(", registry busy (skipped) "); say_dec((i64)g_nsh_dc_img[tr][NDI_BUSY]);
        say("\n        samplers: all zero "); say_dec((i64)g_nsh_dc_smp[tr][0]); say(", set "); say_dec((i64)g_nsh_dc_smp[tr][1]);
        say("\n        buffers: zero "); say_dec((i64)g_nsh_dc_buf[tr][NDB_ZERO]); say(", base or records 0 "); say_dec((i64)g_nsh_dc_buf[tr][NDB_NOREC]); say(", readable game memory "); say_dec((i64)g_nsh_dc_buf[tr][NDB_READ]); say(", unreadable "); say_dec((i64)g_nsh_dc_buf[tr][NDB_UNREAD]);
        say("\n"); }
    { u64 hits = g_nsh_dc_fmt[0] + g_nsh_dc_fmt[1] + g_nsh_dc_fmt[2];
      say("      image hits (both classes): format agrees "); say_dec((i64)g_nsh_dc_fmt[0]); say(", differs "); say_dec((i64)g_nsh_dc_fmt[1]); say(", registered format unknown "); say_dec((i64)g_nsh_dc_fmt[2]);
      say(" of "); say_dec((i64)hits); say("; width / height agree "); say_dec((i64)g_nsh_dc_size[0]); say(", differ "); say_dec((i64)g_nsh_dc_size[1]);
      say("; buffers not checked against registered images "); say_dec((i64)g_nsh_dc_buf_nochk); say("\n"); }
    if (g_nsh_dcache) { u64 tps2 = plat_ticks_per_sec(), tk2 = g_nsh_tsc_per_tick ? g_nsh_tsc_per_tick : 1, mhz2 = tps2 / 1000000 ? tps2 / 1000000 : 1, ns2 = g_nsh_dc_cyc2 / tk2 * 1000 / mhz2;
        say("      C4d descriptor cache (--ngf-desc-cache): lookups "); say_dec((i64)g_nsh_dcs[0]); say(", hits "); say_dec((i64)g_nsh_dcs[1]); say(" ("); say_dec((i64)(g_nsh_dcs[0] ? g_nsh_dcs[1] * 1000 / g_nsh_dcs[0] : 0)); say(" per mille), misses "); say_dec((i64)g_nsh_dcs[2]); say(" (evictions "); say_dec((i64)g_nsh_dcs[11]); say("), stale by registry generation "); say_dec((i64)g_nsh_dcs[3]);
        say("; CPU "); say_dec((i64)(g_nsh_dc_n2 ? ns2 / g_nsh_dc_n2 : 0)); say(" ns per binding, "); say_dec((i64)(g_nsh_flips ? ns2 / 1000 / g_nsh_flips : 0)); say(" us per flip (all threads)");
        for (int k = 0; k < 2; k++) { u64 nk = g_nsh_dc_kc[k] / tk2 * 1000 / mhz2; say(k ? ", buffers (direct, not cached) " : "; images + samplers (cached) "); say_dec((i64)g_nsh_dc_kn[k]); say(" bindings, "); say_dec((i64)(g_nsh_dc_kn[k] ? nk / g_nsh_dc_kn[k] : 0)); say(" ns each, "); say_dec((i64)(g_nsh_flips ? nk / 1000 / g_nsh_flips : 0)); say(" us per flip"); }
        say("\n");
        say("        resolutions: images "); say_dec((i64)g_nsh_dcs[4]); say(" [exact "); say_dec((i64)g_nsh_dc_img_cls[0]); say(", same size other format (view) "); say_dec((i64)g_nsh_dc_img_cls[1]); say(", other size "); say_dec((i64)g_nsh_dc_img_cls[2]); say(", no image "); say_dec((i64)g_nsh_dc_img_cls[3]); say("], view format set "); say_dec((i64)g_nsh_dcs[12]); say(", finer levels not resident "); say_dec((i64)g_nsh_dc_lvlmiss);
        say(", not registered "); say_dec((i64)g_nsh_dcs[5]); say(", T# undecodable "); say_dec((i64)g_nsh_dcs[13]); say("; samplers "); say_dec((i64)g_nsh_dcs[6]); say(" (failed / over the bound "); say_dec((i64)g_nsh_dcs[7]); say(", NGF sampler objects "); say_dec((i64)g_nr_nsmp); say(")");
        say("; buffers "); say_dec((i64)g_nsh_dcs[8]); say(" (zero base "); say_dec((i64)g_nsh_dcs[9]); say(", unreadable "); say_dec((i64)g_nsh_dcs[10]); say(", bytes of resolved ranges "); say_dec((i64)(g_nsh_dc_buf_bytes >> 20)); say(" MB)\n"); }
    if (g_nsh_sh_dc[0]) { static const char *const un[3] = {"images", "samplers", "buffers"};
        say("      C4c descriptor shapes (record-time words; bits that change the SPIR-V): bindings default / other:"); for (int u = 0; u < 3; u++) { say(" "); say(un[u]); say(" "); say_dec((i64)g_nsh_sh_def[u][0]); say(" / "); say_dec((i64)g_nsh_sh_def[u][1]); }
        say("; draws with all shapes = the C3 default "); say_dec((i64)g_nsh_sh_draws[0]); say(", some other "); say_dec((i64)g_nsh_sh_draws[1]); say(", a binding unresolved "); say_dec((i64)g_nsh_sh_draws[2]);
        say("; distinct shape vectors "); say_dec((i64)g_nsh_sh_vecs); say(", distinct (pipeline, stage, vector) "); say_dec((i64)g_nsh_sh_pairs); say(", set full "); say_dec((i64)g_nsh_sh_full);
        if (g_nsh_shapes) { say("; --ngf-shapes: shaped variants requested "); say_dec((i64)g_nsh_sv[0]); say(", ready "); say_dec((i64)g_nsh_sv[1]); say(", failed "); say_dec((i64)g_nsh_sv[2]); say(", no template "); say_dec((i64)g_nsh_sv[6]); say(", table full "); say_dec((i64)g_nsh_sv[7]);
            say(", binding without a shape "); say_dec((i64)g_nsh_sv_noshape); say("; GATE canonical vs full words: checked "); say_dec((i64)g_nsh_sv[3]); say(", SPIR-V identical "); say_dec((i64)g_nsh_sv[4]); say(", DIFFERS "); say_dec((i64)g_nsh_sv[5]); }
        if (g_nsh_spipes) { say("\n      C4c-2 shaped pipelines (--ngf-shape-pipes): created "); say_dec((i64)g_nsh_spk[1]); say(", same SPIR-V as the base (no compile) "); say_dec((i64)g_nsh_spk[2]); say(", compiled "); say_dec((i64)g_nsh_spk[3]); say(", compile failed "); say_dec((i64)g_nsh_spk[4]);
            { static const char *const cn[9] = {"image", "sampler", "buffer scalar", "raw MUBUF", "typed MUBUF", "MTBUF", "vertex fetch", "other buffer", "buffer unknown"};
              for (u32 sg = 0; sg < 2; sg++) { say(sg ? "; PS" : "; shaped variants by the bindings that differ from the default shape: VS"); say(" variants "); say_dec((i64)g_nsh_svc[sg][9]); say(":");
                  for (u32 c = 0; c < 9; c++) if (g_nsh_svc[sg][c]) { say(" "); say(cn[c]); say(" "); say_dec((i64)g_nsh_svc[sg][c]); } } }
            if (g_nsh_shmask) { say(", --ngf-shape-mask: buffer shapes full "); say_dec((i64)g_nsh_shm_n[0]); say(", without format bits "); say_dec((i64)g_nsh_shm_n[1]); say(", none (scalar loads only) "); say_dec((i64)g_nsh_shm_n[2]); }
            if (g_nsh_spvd) { say(", --ngf-spv-dedupe: same SPIR-V as an earlier shaped pipeline (no compile) "); say_dec((i64)g_nsh_sdd[0]); say(", first of their SPIR-V "); say_dec((i64)g_nsh_sdd[1]); say(", table full "); say_dec((i64)g_nsh_sdd[2]); }
            if (g_nsh_lazyb) { say(", --ngf-lazy-base: base pipelines not compiled "); say_dec((i64)g_nsh_lzk[0]); say(", shaped compiled instead of a base alias "); say_dec((i64)g_nsh_lzk[1]); }
            say(", variant failed "); say_dec((i64)g_nsh_spk[6]); say(", binding count differs "); say_dec((i64)g_nsh_spk[7]); say(", table full / no template "); say_dec((i64)g_nsh_spk[5]);
            say("; record-time draws: chosen "); say_dec((i64)g_nsh_spd[0]); say(" (compiled ready "); say_dec((i64)g_nsh_spd[1]); say(", base alias "); say_dec((i64)g_nsh_spd[2]); say(", pending "); say_dec((i64)g_nsh_spd[3]); say(", failed "); say_dec((i64)g_nsh_spd[4]); say("), not chosen "); say_dec((i64)g_nsh_spd[5]); say(" (w6: on the base pipeline with a non-default shape "); say_dec((i64)g_w6_spb[0]); say(": variant not made "); say_dec((i64)g_w6_spb[1]); say(", pipeline not made "); say_dec((i64)g_w6_spb[2]); say(")");
            say("; submit re-choice (CE words changed a shape): draws "); say_dec((i64)g_nsh_sps[0]); say(" (compiled ready "); say_dec((i64)g_nsh_sps[1]); say(", base alias "); say_dec((i64)g_nsh_sps[2]); say(", pending "); say_dec((i64)g_nsh_sps[3]); say(", failed "); say_dec((i64)g_nsh_sps[4]); say(", no draw choice / change list full "); say_dec((i64)g_nsh_sps[5]); say(", record-time variant without shape words (base variant) "); say_dec((i64)g_nsh_sps[6]); say(")"); }
        say("; CE refs: record-time shape = submit-time "); say_dec((i64)g_nsh_sh_ce[0]); say(", differs "); say_dec((i64)g_nsh_sh_ce[1]); say(", record-time unknown "); say_dec((i64)g_nsh_sh_ce[2]); say("\n"); }
    if (g_nsh_fp_n) { say("      N104 format-differs pairs (descriptor UdrFormat -> registered: same size / other size):");
        for (u32 i = 0; i < g_nsh_fp_n; i++) { say(" "); say_dec(g_nsh_fp[i].df); say("->"); say_dec(g_nsh_fp[i].rf); say(" "); say_dec((i64)g_nsh_fp[i].n_same); say("/"); say_dec((i64)g_nsh_fp[i].n_other); }
        say("; other pairs "); say_dec((i64)g_nsh_fp_other); say("\n");
        say("      N105 aliases at the exact address: one matches format + size "); say_dec((i64)g_nsh_al[2]); say(", size only "); say_dec((i64)g_nsh_al[1]); say(", none "); say_dec((i64)g_nsh_al[0]); say(", busy "); say_dec((i64)g_nsh_al[3]);
        say("; surfaces at the address (0 / 1 / 2 / 3 / 4+)"); for (int i = 0; i < 5; i++) { say(" "); say_dec((i64)g_nsh_al_n[i]); }
        say("; family of the first found (init / pool / asset / default / dyn / ui / none)"); for (int i = 0; i < 7; i++) { say(" "); say_dec((i64)g_nsh_al_fam[i]); } say("\n"); }
    ngf_res_miss_report();
    say("      user-data recorder: calls by kind (dword / pointer / V# / S# / region) "); for (int k = 1; k < 6; k++) { say(k > 1 ? " / " : ""); say_dec((i64)g_ngf_dc_kind[k]); }
    say(", region dwords copied "); say_dec((i64)g_ngf_dc_rdw); say(", region copy failures (pointer not readable) "); say_dec((i64)g_ngf_dc_rfail); say(", writes beyond SGPR 15 (not stored) "); say_dec((i64)g_ngf_dc_oor); say("\n");
    say("      CE dumps recorded "); say_dec((i64)g_ngf_ce_calls); say(" (bad arguments "); say_dec((i64)g_ngf_ce_bad); say("); argument check on 1 in 64 calls: "); say_dec((i64)g_ngf_ce_chk); say(" sampled, destination readable "); say_dec((i64)g_ngf_ce_chk_ok); say(", CE offset out of 0..0xbfff "); say_dec((i64)g_ngf_ce_chk_off); say("\n");
    say("      CPU of the resolution (every draw, cycle counter, outside the C3 timer): total "); say_dec((i64)(ticks * 1000 / tps)); say(" ms, "); say_dec((i64)(g_nsh_dc_timed ? ns / g_nsh_dc_timed : 0)); say(" ns per draw ("); say_dec((i64)g_nsh_dc_timed); say(" draws timed), ");
    say_dec((i64)(g_nsh_flips ? ns / 1000 / g_nsh_flips : 0)); say(" us per flip (draws not resolved are timed too)\n");
    ngf_ce_report(g_nsh_flips);
}

/* ---------------------------------------------------------------------------------------------- the per-draw entry (game threads) */
/* the NGF image registry's answer for a render-target base, cached per flip (the registry is changed only by lifecycle events) */
static int ngf_res_rt_cached(u64 base, u32 *fmt, u32 *w, u32 *h, int *msaa) {
    u32 ix = (u32)((base >> 8) * 0x9E3779B97F4A7C15ull >> 40) & (NSH_RT_CACHE - 1); u64 ep = ngf_res_bgen(base) & 0xFFFF;   /* N49: the address's registry generation, not the flip */
    u64 e = __atomic_load_n(&g_nsh_rtc[ix], __ATOMIC_RELAXED);
    if ((e & 0xFFFFFFFFFFull) == (base >> 8) && (e >> 48) == ep && ((e >> 40) & 0xFF)) { *fmt = (u32)((e >> 40) & 0xFF); *w = *h = 0; *msaa = 0; nsh_add(&g_nsh_rt_hit, 1); return 1; }
    nsh_add(&g_nsh_rt_look, 1);
    if (!ngf_res_rt_lookup(base, fmt, w, h, msaa)) return 0;
    if (!*msaa && *fmt < 256) __atomic_store_n(&g_nsh_rtc[ix], (base >> 8) | (u64)*fmt << 40 | ep << 48, __ATOMIC_RELAXED);
    return 1;
}
static NshReq *nsh_make_req(u32 stage, u32 prog, u32 fix_z, u32 early_z, const NgfSt *s, const u8 *fetch, u32 fetch_bytes) {
    NshReq *q = (NshReq *)calloc(1, sizeof *q); if (!q) return 0;
    q->stage = stage; q->prog = prog; q->fix_z = fix_z; q->early_z = early_z;
    if (stage == UDRC_PS) q->early_z |= (u32)(s->sh.ps_cbsl & 0xFE) | (u32)(s->sh.ps_cbsl & 1) << 10;   /* n635: decoded where the PS is translated */
    nsh_req_ty(q, &s->sh, stage);   /* R1-b / R1-d: the typed stage inputs */
    if (fetch_bytes) { q->fetch = (u8 *)malloc(fetch_bytes); if (!q->fetch) { free(q); return 0; } mem_copy(q->fetch, fetch, fetch_bytes); q->fetch_bytes = fetch_bytes; }
    return q;
}
/* what one draw counts as: cls 0 a pipeline (state read now), 1 impossible (imp, and the unsupported slot when slot >= 0), 2 an explicit depth op (slot) */
static void nsh_account(u32 cls, u32 pidx1, u32 imp, int slot) {
    if (cls == 0) {
        const NshPipe *p = &g_nsh_pipe[pidx1 - 1]; u32 st = __atomic_load_n(&p->state, __ATOMIC_RELAXED);
        if (st == NP_READY) nsh_add(&g_nsh_d_ready, 1);
        else if (st == NP_FAILED) nsh_add(&g_nsh_d_imp[p->reason < IM_N ? p->reason : IM_PIPELINE], 1);
        else if (st >= NP_QUEUED) nsh_add(&g_nsh_d_pend_pipe, 1);
        else nsh_add(&g_nsh_d_pend_tr, 1);
    } else if (cls == 1) {
        nsh_add(&g_nsh_d_imp[imp < IM_N ? imp : IM_STATE], 1);
        if (slot >= 0) nsh_add(&g_nsh_uns[slot].n, 1); else if (slot == -1) nsh_add(&g_nsh_uns_over, 1);
    } else { nsh_add(&g_nsh_d_explicit, 1); if (slot >= 0) nsh_add(&g_nsh_exp[slot].n, 1); else nsh_add(&g_nsh_exp_over, 1); }
}
/* the full evaluation of a draw's state (a draw whose state changed since this command buffer's last key, or a new flip) */
static void nsh_slow_a(NgfSt *s, u8 kind, u32 ep, int account) {
    UdrPipelineCreate pc; NshDec dd; u32 imp = IM_N, cls = 0, pidx1 = 0; int slot = -2, freg = -1, cacheable = 0; u64 fa = 0;
    s->nsh.valid = 0;
    if (!s->vs || !s->sh.vs_ok) { cls = 1; imp = IM_NOVS; goto out; }
    u64 tp = __builtin_ia32_rdtsc();
    int dec = nsh_decode_t(s, kind, &pc, &dd);
    { u64 t = __builtin_ia32_rdtsc(); nsh_add(&g_nsh_ph[0], t - tp); tp = t; }
    if (dec) {
        if (dd.explicit_op) { cls = 2; slot = dd.slot; cacheable = 1; goto out; }
        cls = 1; imp = dd.imp; slot = imp == IM_STATE ? dd.slot : -2; cacheable = imp == IM_STATE; goto out;   /* (a registry miss is not cached: the surface may appear) */
    }
    {
        int vp = nsh_prog_get(s->vs, ep), pp = s->ps ? nsh_prog_get(s->ps, ep) : -1; { u64 t = __builtin_ia32_rdtsc(); nsh_add(&g_nsh_ph[1], t - tp); tp = t; }
        if (vp < 0 || (s->ps && (pp < 0 || !s->sh.ps_ok))) { cls = 1; imp = IM_PROG; goto out; }
        u64 fh = 0; u32 fn = 0; freg = g_nsh_prog[vp].fetch_reg; s->nsh.vp = (u32)vp; s->nsh.pp = s->ps ? (u32)pp : ~0u; s->nsh.fh = 0;
        if (freg >= 0) {   /* the fetch shader the vertex program calls: its code from the user-data pointer */
            if (!nsh_fetch_ptr(s, freg, &fa)) { cls = 1; imp = IM_FETCH; goto out; }
            if (!nsh_fetch_hash(fa, ep, &fh, &fn)) { nsh_add(&g_nsh_fetch_bad, 1); cls = 1; imp = IM_FETCH; goto out; }
        }
        { u64 t = __builtin_ia32_rdtsc(); nsh_add(&g_nsh_ph[2], t - tp); tp = t; }
        s->nsh.fh = fh;
        const u32 zo = s->sh.ps_zorder, kill = s->sh.ps_kill, zexp = s->sh.ps_zexp, zw = s->ts.z_write, early = s->ps ? ((zo == 1 || zo == 3) && !zexp && !(kill && zw)) : 0;
        const u64 vbase = NSH_VER + 1000ull * (u64)g2s_native_guard + 100000ull * (u64)g2s_native_loopctl + 10000000ull * (u64)g2s_native_bias + 1000000000ull * (u64)g2s_invpos + 100000000000ull * (u64)g2s_native_spantab + 1000000000000ull * (u64)g2s_native_wext + 10000000000000ull * (u64)g2s_pkrtz + 100000000000000ull * (u64)g2s_native_sofs + 1000000000000000ull * (u64)g2s_native_pcf + 10000000000000000ull * G2S_N234_KEYBITS();   /* n234: gate bits (0 when all OFF) */   /* n232 PCFW */   /* w50 SOFS */   /* w60_248 */   /* w60_218: + invariant position */
        u64 vk = nsh_m(nsh_m(nsh_m(nsh_m(nsh_m(vbase, g_nsh_prog[vp].code_hash), fh), nsh_ty_vsig(&s->sh)), dd.fix_z), NSH_SHAPE_POLICY | 0x5600);
        u64 pre = 0;
        if (s->ps) pre = nsh_ty_pre(&s->sh, vbase, g_nsh_prog[pp].code_hash, early);
        u32 mrt_int = 0;   /* w60_204 (--ngf-mrt-int, dev): integer colour attachments get integer fragment outputs (Vulkan: the output's numeric type must match) */
        if (s->ps && g_ngf_mrt_int) for (u32 rt = 0; rt < pc.ncolor && rt < 8; rt++) { u32 f = pc.color_format[rt];
            u32 k = (f >= UDR_FMT_R8_UINT && f <= UDR_FMT_R16G16B16A16_UINT) || f == UDR_FMT_R32_UINT || f == UDR_FMT_R32G32_UINT || f == UDR_FMT_R32G32B32A32_UINT || f == UDR_FMT_A2B10G10R10_UINT ? 1u
                  : (f >= UDR_FMT_R8_SINT && f <= UDR_FMT_R32G32B32A32_SINT) ? 2u : 0u;
            mrt_int |= k << (2 * rt); }
        if (s->ps && g_ngf_ps_helpers) { pre = nsh_m(nsh_m(pre, 0x48454C50ull), g_ngf_ps_helpers); nsh_add(&g_nsh_ps_helpers_n, 1); }   /* w46_m9_14: its own variants (no SPIR-V cached without the option is reused) */
        if (mrt_int) { pre = nsh_m(nsh_m(pre, 0x4D5254494E54ull), mrt_int); nsh_add(&g_nsh_mrt_int_n, 1); }
        if (s->ps && s->sh.ps_qmask) pre = nsh_m(pre, 0x51554144ull + s->sh.ps_qmask);
        if (s->ps && g_w50_nokill && g_nsh_prog[pp].addr == g_w50_nokill) pre = nsh_m(pre, 0x4E4F4B4Cull);   /* w50 diag nokill */   /* w50 S1: the per-quad pixel mask variant */
        if (s->ps && g_ngf_dbg_ps && g_nsh_prog[pp].addr == g_ngf_dbg_ps) pre = nsh_m(pre, 0xDB6000000ull + g_ngf_dbg_pc + ((u64)g_ngf_dbg_regs << 32));   /* w60_140 dev: its own variant (no cached SPIR-V) */
        u64 pk = nsh_hb(nsh_m(vk, pre), &pc, (u64)((const u8 *)&pc.nbind - (const u8 *)&pc));
        pk = nsh_m(nsh_m(nsh_m(pk, pc.depth_bias), (u64)nsh_bits(pc.bias_constant) | (u64)nsh_bits(pc.bias_slope) << 32), nsh_bits(pc.bias_clamp));
        int ix = nsh_pipe_find_lf(pk); { u64 t = __builtin_ia32_rdtsc(); nsh_add(&g_nsh_ph[3], t - tp); tp = t; }
        if (ix < 0) {
            /* a new pipeline key: the vertex fetch code is copied for the translation request (read again: this is the rare path) */
            u8 fb[NSH_FETCH_MAX]; u32 fn2 = 0;
            if (freg >= 0) { fn2 = nsh_fetch_read(fa, fb); if (!fn2) { cls = 1; imp = IM_FETCH; goto out; } }
            UdrPipelineCreate *np = (UdrPipelineCreate *)malloc(sizeof *np);
            if (!np) { cls = 1; imp = IM_PIPELINE; goto out; }
            mem_copy(np, &pc, sizeof *np); mem_fill(np->bind, 0, sizeof np->bind); np->nbind = 0;
            NshReq *rv = 0, *rp = 0; u32 hs;
            nsh_lock();
            ix = nsh_pipe_find(pk, &hs);
            if (ix >= 0) { free(np); }
            else if (g_nsh_npipe >= NSH_PIPE_N - 1 || hs == ~0u) { g_nsh_pk_over++; free(np); cls = 1; imp = IM_PIPELINE; }
            else {
                u32 vh; int vx = nsh_var_find(vk, &vh); int bad = 0;
                if (vx < 0) {
                    if (g_nsh_nvar >= NSH_VAR_N - 1) { g_nsh_pk_over++; bad = IM_TRANSLATE; }
                    else if (!(rv = nsh_make_req(UDRC_VS, (u32)vp, dd.fix_z, 0, s, fb, fn2))) bad = IM_TRANSLATE;
                    else {
                        vx = (int)g_nsh_nvar++; NshVar *x = &g_nsh_var[vx]; mem_fill(x, 0, sizeof *x); x->key = vk; x->state = NV_QUEUED; x->stage = UDRC_VS; x->prog = (u32)vp; g_nsh_vidx[vh] = (u32)vx + 1;
                        rv->var = (u32)vx; rv->var_key = vk; g_nsh_vars_req[0]++; nsh_enqueue(rv);
                    }
                } else if (g_nsh_var[vx].state == NV_READY || g_nsh_var[vx].state == NV_ONDISK) g_nsh_hit_mem++;
                if (!bad && s->ps) { rp = nsh_make_req(UDRC_PS, (u32)pp, 0, (u32)early | (g_ngf_ps_helpers << 8) | ((u32)s->sh.ps_qmask << 12) | ((g_w50_nokill && g_nsh_prog[pp].addr == g_w50_nokill) ? 1u << 16 : 0u), s, 0, 0); if (!rp) bad = IM_TRANSLATE; else { rp->prog = (u32)pp; rp->mrt_int = mrt_int; } }
                if (bad) { free(np); cls = 1; imp = (u32)bad; }
                else {
                    u32 pix = g_nsh_npipe++; NshPipe *p = &g_nsh_pipe[pix]; mem_fill(p, 0, sizeof *p);
                    p->key = pk; p->vkey = vk; p->pre_ps_key = pre; p->vs_var = (u32)vx; p->ps_prog = (u32)pp; p->has_ps = s->ps ? 1 : 0; p->pc = np; p->ps_req = rp; p->flip = (u32)g_nsh_flips;
                    if (g_nsh_spipes) { p->tpc = (UdrPipelineCreate *)malloc(sizeof *np); if (p->tpc) mem_copy(p->tpc, np, sizeof *np); }
                    p->state = NP_WAIT_VS; g_nsh_var[vx].refs++;
                    if (g_nsh_var[vx].state == NV_ONDISK) { NshReq *q2 = (NshReq *)calloc(1, sizeof *q2); if (q2) { q2->var_key = vk; q2->var = (u32)vx; q2->stage = UDRC_VS; q2->reload = 1; q2->prog = (u32)vp; g_nsh_var[vx].state = NV_QUEUED; nsh_enqueue(q2); g_nsh_words_reload++; } }
                    __atomic_store_n(&g_nsh_pidx[hs], pix + 1, __ATOMIC_RELEASE); g_nsh_wait[g_nsh_nwait++] = pix; g_nsh_pk_seen++; g_nsh_d_new_pipe++;
                    nsh_advance();   /* (the VS may already be ready: memory or earlier translation, or have failed) */
                    if (g_nsh_nwait > g_nsh_pending_hi) g_nsh_pending_hi = g_nsh_nwait;
                    ix = (int)pix;
                }
            }
            nsh_unlock();
            if (imp != IM_N) goto out;
        }
        { u64 t = __builtin_ia32_rdtsc(); nsh_add(&g_nsh_ph[4], t - tp); }
        cls = 0; pidx1 = (u32)ix + 1; cacheable = 1;
    }
out:
    if (cacheable) {
        s->nsh.valid = 1; s->nsh.gen_seen = s->gen; s->nsh.kind_seen = kind; s->nsh.epoch = ep; s->nsh.cls = cls; s->nsh.pidx1 = pidx1; s->nsh.imp = imp; s->nsh.slot = slot;
        s->nsh.fetch_reg = cls == 0 ? freg : -1; s->nsh.fa_seen = fa;
    }
    if (account) nsh_account(cls, pidx1, imp, slot);
}
static void nsh_slow(NgfSt *s, u8 kind, u32 ep) { nsh_slow_a(s, kind, ep, 1); }
static void ngf_shader_draw(NgfCb *c, u8 kind, u32 count, u32 off, u64 iaddr) {
    if (!g_nsh_on) return;
    (void)count; NgfSt *s = &c->st; u32 ep = (u32)g_nsh_flips + 1;
    u64 t0 = __builtin_ia32_rdtsc(); int path = 0;   /* N44: EVERY draw timed with the cycle counter (the x16 sample over-weighted each buffer's first draw); path 0 cache, 1 table, 2 full */
    if (s->nsh.valid && s->nsh.gen_seen == s->gen && s->nsh.kind_seen == kind && s->nsh.epoch == ep) {
        u64 fa = 0; int ok = 1;
        if (s->nsh.fetch_reg >= 0) ok = nsh_fetch_ptr(s, s->nsh.fetch_reg, &fa) && fa == s->nsh.fa_seen;
        if (ok) { nsh_account(s->nsh.cls, s->nsh.pidx1, s->nsh.imp, s->nsh.slot); goto cpu; }   /* O(1): nothing that goes into the key changed */
    }
    {   /* N43 iteration 4: the per-flip result table of this command buffer */
        /* N66: the key hash from per-block hashes; only blocks marked by the setters are re-hashed (no snapshot copy) */
        u32 kdm = s->kdirty;
        if (kdm) {
            static const u32 bo[4] = {NGF_OFS(vs), NGF_OFS(ts), NGF_OFS(sh), NGF_OFS(db_min)};   /* key blocks A B C D (ngf.c layout comment) */
            static const u32 bl[4] = {NGF_KB_A, NGF_KB_B, NGF_KB_C, NGF_KB_D};
            for (int k = 0; k < 4; k++) if (kdm & (1u << k)) s->bh[k] = nsh_hb(0x424c4bull + (u64)k, (const u8 *)s + bo[k], bl[k]);
            s->kdirty = 0;
        }
        u64 hx = nsh_m(nsh_m(nsh_m(nsh_m(nsh_m(0x584d4f4full ^ kind, 0x9E37ull), s->bh[0]), s->bh[1]), s->bh[2]), s->bh[3]);
        u64 h = nsh_m(hx, ep);
        u32 mi = (u32)(h ^ (h >> 29)) & (NGF_NSH_MEMO - 1); u64 tq = NSH_PROF ? __builtin_ia32_rdtsc() : 0;
        if (s->nsh_memo[mi].h == h && s->nsh_memo[mi].ep == ep) {
            u64 fa = 0; int ok = 1;
            if (s->nsh_memo[mi].fetch_reg >= 0) ok = nsh_fetch_ptr(s, s->nsh_memo[mi].fetch_reg, &fa) && fa == s->nsh_memo[mi].fa;
            if (ok) {
                s->nsh.valid = 1; s->nsh.gen_seen = s->gen; s->nsh.kind_seen = kind; s->nsh.epoch = ep; s->nsh.cls = s->nsh_memo[mi].cls; s->nsh.pidx1 = s->nsh_memo[mi].pidx1;
                s->nsh.imp = s->nsh_memo[mi].imp; s->nsh.slot = s->nsh_memo[mi].slot; s->nsh.fetch_reg = s->nsh_memo[mi].fetch_reg; s->nsh.fa_seen = fa;
                nsh_add(&g_nsh_memo_hit, 1); nsh_account(s->nsh.cls, s->nsh.pidx1, s->nsh.imp, s->nsh.slot); path = 1; goto cpu;
            }
        }
        /* N50: the cross-flip table */
        NshXm *xe = g_nsh_xm ? &g_nsh_xm[(u32)(hx ^ (hx >> 31)) & (NSH_XM - 1)] : 0;
        if (xe) {
            u32 q1 = __atomic_load_n(&xe->seq, __ATOMIC_ACQUIRE);
            if (!(q1 & 1) && q1) {
                NshXm v = *xe; __atomic_thread_fence(__ATOMIC_ACQUIRE);
                if (__atomic_load_n(&xe->seq, __ATOMIC_RELAXED) == q1 && v.h == hx) {
                    int ok = 1, fast = 0; u64 fa = 0;
                    if (v.cls == 0 && v.vep == ep) { fast = 1;   /* N54: programs + fetch content already validated this flip (by any thread): pointer + targets only */
                        if (v.fetch_reg >= 0) ok = nsh_fetch_ptr(s, v.fetch_reg, &fa) && fa == v.fa;
                        if (ok) ok = nsh_rtsig(s) == v.rtsig;
                        if (ok) nsh_add(&g_nsh_xm_fast, 1);
                    } else if (v.cls == 0) {
                        u64 ta = NSH_PROF ? __builtin_ia32_rdtsc() : 0;
                        int vp, pp = -1;   /* N53: this cb's last VS / PS address -> slot of this flip (verified on its first use this flip) */
                        if (s->nsh.pg_ep == ep && s->nsh.pg_va == s->vs) vp = (int)s->nsh.pg_vs;
                        else { vp = nsh_prog_get(s->vs, ep); if (vp >= 0) { s->nsh.pg_va = s->vs; s->nsh.pg_vs = (u32)vp; s->nsh.pg_ep = ep; s->nsh.pg_pa = 0; } }
                        if (s->ps) {
                            if (s->nsh.pg_ep == ep && s->nsh.pg_pa == s->ps) pp = (int)s->nsh.pg_ps;
                            else { pp = nsh_prog_get(s->ps, ep); if (pp >= 0 && s->nsh.pg_ep == ep) { s->nsh.pg_pa = s->ps; s->nsh.pg_ps = (u32)pp; } }
                        }
                        u64 tb = NSH_PROF ? __builtin_ia32_rdtsc() : 0;
                        ok = vp >= 0 && (u32)vp == v.vp && (s->ps ? (pp >= 0 && (u32)pp == v.pp) : v.pp == ~0u);
                        if (ok && v.fetch_reg >= 0) { u64 fh = 0; u32 fn = 0; ok = nsh_fetch_ptr(s, v.fetch_reg, &fa) && fa == v.fa && nsh_fetch_hash(fa, ep, &fh, &fn) && fh == v.fh; }
                        u64 tc = NSH_PROF ? __builtin_ia32_rdtsc() : 0;
                        if (ok) ok = nsh_rtsig(s) == v.rtsig;
                        if (ok) xe->vep = ep;
                        if (NSH_PROF) { u64 td = __builtin_ia32_rdtsc(); nsh_add(&g_nsh_xp[1], tb - ta); nsh_add(&g_nsh_xp[2], tc - tb); nsh_add(&g_nsh_xp[3], td - tc); }
                    }
                    if (ok) {
                        s->nsh.valid = 1; s->nsh.gen_seen = s->gen; s->nsh.kind_seen = kind; s->nsh.epoch = ep; s->nsh.cls = v.cls; s->nsh.pidx1 = v.pidx1;
                        s->nsh.imp = v.imp; s->nsh.slot = v.slot; s->nsh.fetch_reg = v.fetch_reg; s->nsh.fa_seen = fa;
                        s->nsh_memo[mi].h = h; s->nsh_memo[mi].ep = ep; s->nsh_memo[mi].cls = v.cls; s->nsh_memo[mi].pidx1 = v.pidx1; s->nsh_memo[mi].imp = v.imp;
                        s->nsh_memo[mi].slot = v.slot; s->nsh_memo[mi].fetch_reg = v.fetch_reg; s->nsh_memo[mi].fa = fa;
                        nsh_add(&g_nsh_xm_hit, 1); nsh_account(v.cls, v.pidx1, v.imp, v.slot); path = fast ? 4 : 3; if (NSH_PROF) { nsh_add(&g_nsh_xp[0], tq - t0); nsh_add(&g_nsh_xp[4], __builtin_ia32_rdtsc() - tq); } goto cpu;
                    }
                    nsh_add(&g_nsh_xm_inval, 1);
                }
            }
        }
        nsh_add(&g_nsh_cache_miss, 1); path = 2;
        nsh_slow(s, kind, ep);
        if (s->nsh.valid && xe) {   /* publish (skip if another thread is writing this entry) */
            u32 q = __atomic_load_n(&xe->seq, __ATOMIC_RELAXED);
            if (!(q & 1) && __atomic_compare_exchange_n(&xe->seq, &q, q + 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                xe->h = hx; xe->cls = s->nsh.cls; xe->pidx1 = s->nsh.pidx1; xe->imp = s->nsh.imp; xe->slot = s->nsh.slot; xe->fetch_reg = s->nsh.fetch_reg;
                xe->fa = s->nsh.fa_seen; xe->vp = s->nsh.cls == 0 ? s->nsh.vp : 0; xe->pp = s->nsh.cls == 0 ? s->nsh.pp : 0; xe->fh = s->nsh.cls == 0 ? s->nsh.fh : 0;
                xe->rtsig = s->nsh.cls == 0 ? nsh_rtsig(s) : 0; xe->vep = ep;
                __atomic_store_n(&xe->seq, q + 2, __ATOMIC_RELEASE);
            } else nsh_add(&g_nsh_xm_busy, 1);
        }
        if (s->nsh.valid) { s->nsh_memo[mi].h = h; s->nsh_memo[mi].ep = ep; s->nsh_memo[mi].cls = s->nsh.cls; s->nsh_memo[mi].pidx1 = s->nsh.pidx1; s->nsh_memo[mi].imp = s->nsh.imp;
                            s->nsh_memo[mi].slot = s->nsh.slot; s->nsh_memo[mi].fetch_reg = s->nsh.fetch_reg; s->nsh_memo[mi].fa = s->nsh.fa_seen; }
    }
cpu:
    /* N69: which cached answers are self-checked: all of them in the first 600 flips (loading, menu transitions, cold compiles), the
       first one after each command-buffer reset, every one for a window after a program-code change or a fetch-shader invalidation,
       else 1 in 64 (reason 0 sample, 1 early, 2 after reset, 3 after an invalidation event) */
    int kcr = -1;
    if (g_ngf_keycheck && path != 2) {
        if (g_nsh_flips < 600) kcr = 1;
        else if (s->kc_force) kcr = 2;
        else if (__atomic_load_n(&g_nsh_kc_evt, __ATOMIC_RELAXED) > 0 && __atomic_sub_fetch(&g_nsh_kc_evt, 1, __ATOMIC_RELAXED) >= 0) kcr = 3;
        else if ((__atomic_add_fetch(&g_nsh_kc_n, 1, __ATOMIC_RELAXED) & 63) == 0) kcr = 0;
        s->kc_force = 0;
    }
    if (kcr >= 0) {
        /* N67 (dev, --ngf-keycheck): one cached answer in 64 is re-evaluated in full (not counted as a draw) and compared:
           a missed setter mark or a stale block hash would show here as a mismatch */
        u32 c0 = s->nsh.cls, p0 = s->nsh.pidx1, i0 = s->nsh.imp; __typeof__(s->nsh) keep = s->nsh;
        nsh_slow_a(s, kind, ep, 0);
        int same = s->nsh.cls == c0 && (c0 != 0 || s->nsh.pidx1 == p0) && (c0 != 1 || s->nsh.imp == i0);
        if (!s->nsh.valid) same = 1;   /* (a non-cacheable answer, e.g. a registry miss right now, is not a key mismatch) */
        nsh_add(&g_nsh_kc_done, 1); nsh_add(&g_nsh_kc_pc[path][0], 1); nsh_add(&g_nsh_kc_rc[kcr][0], 1); if (!same) { nsh_add(&g_nsh_kc_bad, 1); nsh_add(&g_nsh_kc_pc[path][1], 1); nsh_add(&g_nsh_kc_rc[kcr][1], 1); if (g_nsh_kc_nex < 8) { g_nsh_kc_ex[g_nsh_kc_nex][0] = (u64)path; g_nsh_kc_ex[g_nsh_kc_nex][1] = c0 | (u64)p0 << 8; g_nsh_kc_ex[g_nsh_kc_nex][2] = s->nsh.cls | (u64)s->nsh.pidx1 << 8; g_nsh_kc_nex++; } }
        s->nsh = keep;
    }
    { u64 cyc = __builtin_ia32_rdtsc() - t0; nsh_add(&g_nsh_cyc[path], cyc); nsh_add(&g_nsh_cyc_n[path], 1);
      u64 dt = g_nsh_tsc_per_tick ? cyc / g_nsh_tsc_per_tick : 0; nsh_add(&g_nsh_t_cpu, dt); nsh_add(&g_nsh_t_frame_cpu, dt); }
    if (g_ngf_desc) { u64 d0 = __builtin_ia32_rdtsc(); nsh_dc_draw(s, kind, count, off, iaddr); nsh_add(&g_nsh_dc_cyc, __builtin_ia32_rdtsc() - d0); nsh_add(&g_nsh_dc_timed, 1); }   /* C4a: after the C3 timer was closed (not part of it) */
}

/* ---------------------------------------------------------------------------------------------- install, flip, metrics */
static void ngf_shader_install(void) {
    UdrCtx *dev = ngf_res_device();
    if (!dev) { say("  NGF shaders: no NGF device (--ngf-res did not start) - not installed\n"); g_ngf_shaders = 0; return; }
    g_nsh_prog = (NshProg *)calloc(NSH_PROG_N, sizeof(NshProg)); g_nsh_var = (NshVar *)calloc(NSH_VAR_N, sizeof(NshVar)); g_nsh_pipe = (NshPipe *)calloc(NSH_PIPE_N, sizeof(NshPipe));
    g_nsh_disk = (NshDisk *)calloc(NSH_DISK_N, sizeof(NshDisk)); g_nsh_jobq = (u32 *)calloc(NSH_JOBQ, 4);
    g_nsh_pidx = (u32 *)calloc(NSH_PIPE_N, 4); g_nsh_vidx = (u32 *)calloc(NSH_VAR_N, 4); g_nsh_gidx = (u32 *)calloc(NSH_PROG_N, 4); g_nsh_gkey = (u64 *)calloc(NSH_PROG_N, 8); g_nsh_gchk = (volatile u32 *)calloc(NSH_PROG_N, 4); g_nsh_pv = (NshPv *)calloc(NSH_PROG_N, sizeof(NshPv));
    if (!g_nsh_prog || !g_nsh_var || !g_nsh_pipe || !g_nsh_disk || !g_nsh_jobq || !g_nsh_pidx || !g_nsh_vidx || !g_nsh_gidx || !g_nsh_gkey || !g_nsh_gchk || !g_nsh_pv) { say("  NGF shaders: allocation failed - not installed\n"); g_ngf_shaders = 0; return; }
    g_nsh_dev = dev; udr_device_ids(dev, &g_nsh_ids);
    if ((g_ngf_ps_helpers & 2) && !(udr_device_feat(dev) & (1u << 14))) {   /* w46_m9_15: 1 << 14 = UDR_DF_SUBGROUP (basic + ballot + shuffle + quad in fragment and compute shaders) */
        g_ngf_ps_helpers &= 1; g_nsh_ps_helpers_noquad = 1;
        say("  w46 PSHELPERS: this GPU does not offer subgroup quad operations in fragment shaders - quad branches (bit 1) are OFF, mode is now "); say_dec((i64)g_ngf_ps_helpers); say("\n"); }
    if (g_ngf_upb) say("  w47 UPBATCH (--ngf-up-batch, development, default OFF): ON, consecutive buffer uploads share one barrier pair (closing barrier before the next other record)\n");
    g_w47_wbr = g_w47_wbr_opt; g_w47_wbrv = g_w47_wbrv_opt;
    if (g_w47_wbr) say(g_w47_wbrv ? "  w47 WBRENEW (--ngf-mem-wbrenew-verify, development, default OFF): VERIFY ON - full scan kept, entries past the bound checked\n"
        : "  w47 WBRENEW (--ngf-mem-wbrenew, development, default OFF): ACTIVE - the write-back snapshot renewal scans only up to the newest snapshot entry\n");
    if (g_w47_twlazy) say(g_w47_twlv ? "  w47 TWINLAZY (--ngf-c5-twin-lazy-verify, development, default OFF): VERIFY ON - bookkeeping only, every depth-twin copy-back still made at its pass end\n"
        : "  w47 TWINLAZY (--ngf-c5-twin-lazy, development, default OFF): ACTIVE - a depth-twin copy-back is made before the first record that uses the sampled image, else once at the frame end\n");
    if (g_w47_twskip) say("  w47 TWINSKIP (--ngf-c5-twin-skip, development, default OFF): ON, no depth-twin copy-back after a pass in which no draw could write depth or stencil ('w47 TWINSKIP flip' lines)\n");
    if (g_w47_geodump) say(g_ngf_rtdump ? "  w47 GEODUMP (--ngf-geodump, development, default OFF; measurement only): ON, ngf_geodump_F.tsv for every --ngf-rtdump frame (index data, viewport, scissor, raster state, buffer sources)\n" : "  w47 GEODUMP (--ngf-geodump): requested but INACTIVE (no --ngf-rtdump frame list)\n");
    if (g_w47_wbw) say("  w47 WBWATCH (--ngf-wbwatch, development, default OFF; measurement only): ON, written buffer ranges of 4 KB - 1 MB in the game's ordinary memory are hashed in game memory when their dispatch is recorded and at every flip ('w47 WBWATCH flip' lines every 150 flips; nothing is copied, ordered, waited for or written back differently)\n");
    if (g_w47_bufchk) say("  w47 BUFCHK (--ngf-bufchk, development, default OFF; measurement only): ON, every RAM buffer copy keeps a hash; same-flip reuses and submitted ranges are hashed again in game memory ('w47 BUFCHK flip' lines; --ngf-c5-lazyhash shortcut not taken)\n");
    if (g_ngf_c5_ibsz) { say("  w46 IBSIZE START (w46_mc2): ACTIVE - indexed-offset draws reading past setIndexBufferSize: "); say(g_ngf_c5_ibsz == 2 ? "count clamped to the valid indices\n" : "indices past the size read as 0 (PS4 VGT out-of-range index fetch)\n"); }
    if (g_ngf_c5_zclamp) { say("  w46 ZCLAMP START (w46_mc5): ACTIVE - mode "); say_dec((i64)g_ngf_c5_zclamp); say(g_ngf_c5_zclamp == 1 ? " (depth clamp where the game disables Z clipping)\n" : " (every pipeline, diagnostic)\n"); }
    if (g_ngf_c5_tsy) say("  w46 TWINSYNC START (w46_mc5): ACTIVE - depth twin and its R32F / R16 storage alias at one base kept in step (seed twin -> alias before a storage write, forward alias -> twin before the next depth use, sampled reads bind the newer side)\n");
    if (g_ngf_c5_vpsnap) say("  w46 VSPAL START (w46_mc4): ACTIVE - VS read-only buffer bindings <= 64 KB copied from game memory at the draw call (not moved to the execute-time span, no immut / hostimport)\n");
    if (g_ngf_c5_norst) say("  w46 NORESTART START (w46_mc2): ACTIVE - indexed strip pipelines made with primitive restart OFF (the game's reset enable / index are not decoded)\n");
    if (g_ngf_c5_rcvb1) { say("  w46 RCVB START (w46_mc1): ACTIVE - read-only ring buffers of "); say_dec((i64)g_ngf_c5_rcvb0); say(".."); say_dec((i64)g_ngf_c5_rcvb1); say(" bytes copied again at submission\n"); }
    if (g_w47_lazyhash) say("  w47 LAZYHASH (--ngf-c5-lazyhash, development, default OFF): ON, bulk-class ranges hashed only when no same-flip / GPU-written hit exists\n");
    { /* the run's Cache folder */
      Sb a = {g_nsh_cache, 0, NSH_PATH - 40};
      if (g_prep_dir && g_prep_dir[0]) sb_s(&a, g_prep_dir);
      else { int cut = -1, n = 0; for (; g_pcache_path[n] && n < NSH_PATH - 60; n++) if (g_pcache_path[n] == '\\' || g_pcache_path[n] == '/') cut = n;
             if (cut > 0) { for (int i = 0; i < cut; i++) { char t[2] = {g_pcache_path[i], 0}; sb_s(&a, t); } } else sb_s(&a, "Cache"); }
      g_nsh_cache[a.n] = 0;
      Sb b = {g_nsh_dir, 0, NSH_PATH}; sb_s(&b, g_nsh_cache); sb_s(&b, "/ngf_spirv");
      Sb c2 = {g_nsh_idx_path, 0, NSH_PATH}; sb_s(&c2, g_nsh_dir); sb_s(&c2, "/index.txt");
      Sb d = {g_nsh_pc_path, 0, NSH_PATH}; sb_s(&d, g_nsh_cache); sb_s(&d, "/ngf_vulkan_pipelines.bin"); }
    plat_mkdir(g_nsh_cache); plat_mkdir(g_nsh_dir);
    nsh_index_load();
    if (g_nsh_pack) nsh_pack_open();   /* SP-1 (after the index: the journal marks its entries on disk) */
    /* the driver pipeline cache: the file is used only when its header names this GPU and driver build */
    { u64 fsz = 0; void *fdata = plat_read_file(g_nsh_pc_path, &fsz); const u8 *cdata = 0; u64 csz = 0;
      if (fdata) {   /* N60: the NGF wrapper first (magic + version, exact size, checksum); only then the driver's own header check */
          const u64 *hw = (const u64 *)fdata;
          if (fsz >= 24 && hw[0] == ((u64)NSH_PC_MAGIC | (u64)1 << 32) && hw[1] == fsz - 24 && nsh_hb(0x5043ull, (const u8 *)fdata + 24, fsz - 24) == hw[2]) { cdata = (const u8 *)fdata + 24; csz = fsz - 24; }
          else g_nsh_pc_wrap_bad++;
      }
      if (cdata && !nsh_pc_header_ok(cdata, csz, &g_nsh_ids)) { g_nsh_pc_hdr_bad = 1; cdata = 0; csz = 0; }
      g_nsh_pcache = udr_pcache_create(dev, cdata, cdata ? csz : 0); udr_set_ir_pcache(dev, g_nsh_pcache); g_nsh_pc_loaded_bytes = cdata ? csz : 0; if (fdata) plat_free_pages(fdata); }
    { u32 n = plat_ncpu(); n = n > 1 ? n - 1 : 1; u64 ram = plat_commit_avail() / (256ull << 20); if (ram < n) n = ram < 1 ? 1 : (u32)ram; if (n > NSH_THREADS_MAX) n = NSH_THREADS_MAX; g_nsh_pool_n = (int)n; }
    { u64 q0 = plat_ticks(), c0 = __builtin_ia32_rdtsc(), f = plat_ticks_per_sec(), q1;   /* N44: calibrate the cycle counter against QPC (~20 ms, once) */
      do q1 = plat_ticks(); while (q1 - q0 < f / 50);
      u64 c1 = __builtin_ia32_rdtsc(); g_nsh_tsc_per_tick = (c1 - c0) / (q1 - q0 ? q1 - q0 : 1); if (!g_nsh_tsc_per_tick) g_nsh_tsc_per_tick = 1; }
    g_nsh_xm = (NshXm *)calloc(NSH_XM, sizeof(NshXm));   /* N50 (no table = the per-flip paths only) */
    if (g_nsh_prep) { Sb sp_ = {g_nui_shot_path, 0, sizeof g_nui_shot_path}; sb_s(&sp_, g_nsh_cache); sb_s(&sp_, "/prep_screen.bmp"); g_nui_shot_path[sp_.n] = 0; nui_begin(); nsh_prepare(); nsh_ir_prepare(); nui_close(); }   /* SP-1 */
    g_nsh_on = 1;
    if (g_nsh_trwake) g_nsh_trev = CreateEventA(0, 0, 0, 0);   /* n208 TRWAKE (auto-reset; 0 = the old Sleep(2) poll) */
    CreateThread(0, 16u << 20, (void *)nsh_tr_thread, 0, 0, 0);
    CreateThread(0, 1u << 20, (void *)nsh_wr_thread, 0, 0, 0);   /* N57: asynchronous SPIR-V cache writer */
    if (g_ngf_pool_n > 0) g_nsh_pool_n = g_ngf_pool_n > NSH_THREADS_MAX ? NSH_THREADS_MAX : g_ngf_pool_n;
    g_nsh_jsem = CreateSemaphoreA(0, 0, 0x7fffffff, 0);
    for (int i = 0; i < g_nsh_pool_n && !g_ngf_pool_exit; i++) { void *th = CreateThread(0, 1u << 20, (void *)nsh_pool_thread, (void *)(i64)i, 0, 0); if (i < 64) g_nsh_wth[i] = th; }   /* N73: handles kept for the CPU samples */
    say("  NGF shaders (--ngf-shaders, development, C3): gcn2spv native mode on one translation thread, "); say_dec(g_nsh_pool_n); say(" pipeline workers, SPIR-V cache ");
    say(g_nsh_dir); say(" ("); say_dec((i64)g_nsh_ndisk); say(g_nsh_idx_ver_ok ? " entries" : " entries ignored: translator version / shape policy changed"); say("), driver pipeline cache ");
    if (g_nsh_pc_loaded_bytes) { say("loaded "); say_dec((i64)(g_nsh_pc_loaded_bytes >> 20)); say(" MB"); } else say(g_nsh_pc_hdr_bad ? "file is from another GPU or driver - not used" : "none yet");
    say("\n");
    ngf_c5_install();   /* C5 M5-0 (--ngf-c5-frame) */
}
static void nsh_totals(u64 *ready, u64 *pend, u64 *imp, u64 *expl) {   /* the draws counted so far (the per-draw path keeps no separate total) */
    u64 i2 = 0; for (int i = 0; i < IM_N; i++) i2 += g_nsh_d_imp[i];
    *ready = g_nsh_d_ready; *pend = g_nsh_d_pend_tr + g_nsh_d_pend_pipe; *imp = i2; *expl = g_nsh_d_explicit;
}
static void nsh_csv(void) {
    static int hdr;
    if (!hdr++) say("NGFSHADER_CSV_HEADER,flip,programs,variants_ok,variants_failed,disk_hits,pipe_keys,pipe_created,pipe_failed,pipe_pending,draws,draws_ready,draws_pending,draws_impossible,window_ready_pct,compile_ms_total,compile_ms_frame_worst,cpu_ms_total,cpu_ms_frame_worst,disk_mb\n");
    u64 rd, pn, imp, ex; nsh_totals(&rd, &pn, &imp, &ex);
    u64 tot_now = rd + pn + imp + ex, wd = tot_now - g_nsh_last_draws - (ex - g_nsh_last_exp), wr = rd - g_nsh_last_ready; nsh_lock(); u64 pend = g_nsh_pk_seen - g_nsh_pk_created - g_nsh_pk_failed; nsh_unlock();
    say("NGFSHADER_CSV,"); say_dec((i64)g_nsh_flips); say(","); say_dec((i64)g_nsh_progs_seen); say(","); say_dec((i64)(g_nsh_vars_ok[0] + g_nsh_vars_ok[1])); say(","); say_dec((i64)(g_nsh_vars_fail[0] + g_nsh_vars_fail[1]));
    say(","); say_dec((i64)g_nsh_hit_disk); say(","); say_dec((i64)g_nsh_pk_seen); say(","); say_dec((i64)g_nsh_pk_created); say(","); say_dec((i64)g_nsh_pk_failed); say(","); say_dec((i64)pend);
    say(","); say_dec((i64)tot_now); say(","); say_dec((i64)g_nsh_d_ready); say(","); say_dec((i64)(g_nsh_d_pend_tr + g_nsh_d_pend_pipe)); say(","); say_dec((i64)imp);
    say(","); say_dec(wd ? (i64)(wr * 100 / wd) : 0); say(","); say_dec((i64)nsh_ms(g_nsh_t_tr + g_nsh_t_pool)); say(","); say_dec((i64)nsh_ms(g_nsh_frame_worst_comp)); say(","); say_dec((i64)nsh_ms(g_nsh_t_cpu));
    say(","); say_dec((i64)nsh_ms(g_nsh_frame_worst_cpu)); say(","); say_dec((i64)(g_nsh_disk_bytes >> 20)); say("\n");
    g_nsh_last_draws = tot_now; g_nsh_last_ready = rd; g_nsh_last_exp = ex;
}
static void ngf_shader_flip(void) {
    if (!g_nsh_on) return;
    g_nsh_flips++; nsh_bm_flip();
    w47_ww_flip(g_nsh_flips);   /* w47 G2 --ngf-wbwatch (dev, OFF): returns at once when off */
    w47_bc_report(g_nsh_flips, 0);   /* w47 G1 --ngf-bufchk (dev, OFF): returns at once when off */
    if (g_w47_wbr && !(g_nsh_flips % 150)) { static u64 o_[6]; u64 x_[6]; for (int k = 0; k < 6; k++) { x_[k] = g_w47_wbrn[k] - o_[k]; o_[k] = g_w47_wbrn[k]; }
        say("  w47 WBRENEW flip "); say_dec((i64)g_nsh_flips); say(": renew calls "); say_dec((i64)(x_[0] / 150)); say(" / flip, scans skipped whole "); say_dec((i64)(x_[1] / 150));
        say(", entries not scanned "); say_dec((i64)(x_[2] / 150)); say(" / flip (scanned "); say_dec((i64)(x_[3] / 150)); say("); verify: sf entries past the bound "); say_dec((i64)g_w47_wbrn[4]);
        say(" (total, must be 0), entries the bound would skip "); say_dec((i64)(x_[5] / 150)); say(" / flip\n"); }
    if (g_w47_twlazy && !(g_nsh_flips % 150)) { u64 pe_ = g_w47_tl_n[5] ? g_w47_tl_n[5] : 1; say("  w47 TWINLAZY flip "); say_dec((i64)g_nsh_flips); say(": pass-end copy-backs "); say_dec((i64)g_w47_tl_n[5]);
        say(", merged into an owed copy "); say_dec((i64)g_w47_tl_n[0]); say(" ("); say_dec((i64)(g_w47_tl_n[0] * 1000 / pe_)); say(" per mille); owed "); say_dec((i64)g_w47_tl_n[1]);
        say(", made before a user "); say_dec((i64)g_w47_tl_n[3]); say(", at the frame end "); say_dec((i64)g_w47_tl_n[4]); say(", at once "); say_dec((i64)g_w47_tl_n[2]);
        say("; registry writes into an owed image (conflicts) "); say_dec((i64)g_w47_tl_conf); say(g_w47_twlv ? " (VERIFY: all copies made at pass end)\n" : "\n"); }
    if (g_w47_twskip && !(g_nsh_flips % 150)) { say("  w47 TWINSKIP flip "); say_dec((i64)g_nsh_flips); say(": copy-backs skipped (pass could not write depth / stencil) "); say_dec((i64)g_w47_tws_n); say(", made "); say_dec((i64)g_w47_tws_c); say(" (totals)\n"); }   /* w47 S7 */
    u64 tr = __atomic_exchange_n(&g_nsh_t_frame_tr, 0, __ATOMIC_RELAXED) + __atomic_exchange_n(&g_nsh_t_frame_pool, 0, __ATOMIC_RELAXED), cp = __atomic_exchange_n(&g_nsh_t_frame_cpu, 0, __ATOMIC_RELAXED);
    if (tr > g_nsh_frame_worst_comp) g_nsh_frame_worst_comp = tr;
    if (cp > g_nsh_frame_worst_cpu) g_nsh_frame_worst_cpu = cp;
    if (g_nsh_flips % 1200 == 0) {   /* N73: CPU of the pipeline workers so far (their own handles), to see WHEN it accrues */
        extern int __stdcall GetThreadTimes(void *, u64 *, u64 *, u64 *, u64 *); u64 tot = 0; int n = 0;
        for (int i = 0; i < g_nsh_pool_n && i < 64; i++) if (g_nsh_wth[i]) { u64 c, x, k, u; if (GetThreadTimes(g_nsh_wth[i], &c, &x, &k, &u)) { tot += k + u; n++; } }
        say("    NGF pipeline workers CPU at flip "); say_dec((i64)g_nsh_flips); say(": "); say_dec((i64)(tot / 10000)); say(" ms over "); say_dec(n); say(" workers; pipelines created "); say_dec((i64)g_nsh_pk_created);
        say(g_ngf_pool_nobuild ? " (--ngf-pool-nobuild: no driver calls)\n" : "\n"); }
    if (g_nsh_flips - g_nsh_lastcsv >= 600) { g_nsh_lastcsv = g_nsh_flips; nsh_csv(); g_nsh_save_req = 1; }
}
static void ngf_shader_report(void) {
    if (!g_nsh_on) return;
    for (int k = 0; k < 150; k++) { nsh_lock(); int busy = g_nsh_rq_h != 0 || g_nsh_jq_h != g_nsh_jq_t; nsh_unlock(); if (!busy) break; plat_sleep_ms(20); }   /* let the queues drain (3 s at most) */
    { u64 t0 = plat_ticks(), lim = plat_ticks_per_sec();   /* N58: at most 1 s at exit */   /* N58: let the writer finish (bounded wait) so the saved index matches the files */
      for (;;) { nsh_lock(); int idle = !g_nsh_wq_n && !g_nsh_wq_busy; nsh_unlock(); if (idle || plat_ticks() - t0 > lim) break; plat_sleep_ms(5); }
      g_nsh_wq_drain_ms = nsh_ms(plat_ticks() - t0); }
    nsh_index_save(); nsh_pc_save(); nsh_mf_save(); nsh_rc_save();
    say("  n276b recipes: recorded this run "); say_dec((i64)g_nsh_flc[0]); say(", held "); say_dec((i64)g_nsh_rc_n); say(" ("); say_dec((i64)(g_nsh_rc_bytes >> 10)); say(" KB), table "); say(g_nsh_rcx ? "allocated" : "NOT allocated");
    say(", prepare "); say(g_nsh_prep ? "on" : "off"); say(", last save "); say(g_nsh_rcsave >= 2000000 ? "FAILED" : g_nsh_rcsave >= 1000000 ? "written" : "none (nothing new)"); say(" -> "); say(g_nsh_rc_path); say("\n");
    say("  n276c recipe gates: ready "); say_dec((i64)g_nsh_rcdbg[0]); say(", from disk "); say_dec((i64)g_nsh_rcdbg[1]); say(", prepare off "); say_dec((i64)g_nsh_rcdbg[2]); say(", compute "); say_dec((i64)g_nsh_rcdbg[3]); say(" | add called "); say_dec((i64)g_nsh_rcdbg[4]); say(", no table "); say_dec((i64)g_nsh_rcdbg[5]); say(", SPIR-V hash 0 "); say_dec((i64)g_nsh_rcdbg[6]); say(", gate check "); say_dec((i64)g_nsh_rcdbg[7]); say(", too many shapes "); say_dec((i64)g_nsh_rcdbg[8]); say(", push refused "); say_dec((i64)g_nsh_rcdbg[9]); say("\n");
    say("      R1 typed native state (always on): PS input bits not typed "); say_hex(g_ngf_psin_extra); say(", interpolant bits not typed "); say_hex(g_ngf_psena_extra); say("\n");
    if (g_ngf_mrt_int) { say("      w60_204 --ngf-mrt-int: draw evaluations with an integer colour target (integer fragment outputs) "); say_dec((i64)g_nsh_mrt_int_n); say("\n"); }
    if (g_nsh_pack) { i64 jsz = 0; if (g_nsh_pk_jh) GetFileSizeEx(g_nsh_pk_jh, &jsz);
        say("      SP-1 --ngf-pack: "); say_dec((i64)g_nsh_pkn[14]); say(" entries ("); say_dec((i64)g_nsh_pkn[0]); say(" loaded, journal cut "); say_dec((i64)g_nsh_pkn[1]); say(", dropped "); say_dec((i64)g_nsh_pkn[12]); say(", reset "); say_dec((i64)g_nsh_pkn[13]);
        say("); pack "); say_dec((i64)(g_nsh_pk_end >> 20)); say(" MB + journal "); say_dec((i64)(jsz >> 10)); say(" KB; this run: blobs written "); say_dec((i64)g_nsh_pkn[2]); say(" ("); say_dec((i64)(g_nsh_pkn[4] >> 20)); say(" MB -> "); say_dec((i64)(g_nsh_pkn[5] >> 20));
        say(" MB), identical content stored once "); say_dec((i64)g_nsh_pkn[3]); say(", write failures "); say_dec((i64)g_nsh_pkn[11]); say("; reads "); say_dec((i64)g_nsh_pkn[6]); say(" (rejected "); say_dec((i64)g_nsh_pkn[7]); say(", read "); say_dec((i64)nsh_ms(g_nsh_pkn[8])); say(" ms, decode ");
        say_dec((i64)nsh_ms(g_nsh_pkn[9])); say(" ms), legacy file reads "); say_dec((i64)g_nsh_pkn[10]); say("\n"); }
    if (g_nsh_prep) { u64 un = 0; if (g_nsh_pp) for (u32 h = 0; h < NSH_PP_N; h++) if (g_nsh_pp[h].state == 1) un++;
        say("      SP-1 --ngf-prepare: prepared pipelines taken by gameplay "); say_dec((i64)g_nsh_ppc[10]); say(" of "); say_dec((i64)g_nsh_ppc[5]); say(" (unused "); say_dec((i64)un);
        say("), compiled at run time "); say_dec((i64)(g_nsh_pk_created - g_nsh_ppc[10]));
        say(" [why (dev): VS variant known / new shape of a known base / new "); for (int i = 0; i < 3; i++) { say(i ? " / " : ""); say_dec((i64)g_nsh_rtm[i]); }
        say("; PS known / new shape / new / none "); for (int i = 3; i < 7; i++) { say(i > 3 ? " / " : ""); say_dec((i64)g_nsh_rtm[i]); }
        say("; both variants known "); say_dec((i64)g_nsh_rtm[7]); say(", base pipeline prepared "); say_dec((i64)g_nsh_rtm[8]); say("]"); say(" (by content key "); say_dec((i64)g_nsh_ppk[0]); say(" of "); say_dec((i64)g_nsh_ppk[1]); say(" indexed)"); say(", resident variant hits "); say_dec((i64)g_nsh_ppc[9]); say(", words read by a worker "); say_dec((i64)g_nsh_ppc[11]);
        say("; manifest "); say_dec((i64)g_nsh_mf_n0); say(" + "); say_dec((i64)g_nsh_ppc[1]); say(" new = "); say_dec((i64)g_nsh_mf_n); say(" pipelines ("); say_dec((i64)(((u64)g_nsh_mf_n * sizeof(NshMf)) >> 10)); say(" KB)\n"); }
    u64 rd0, pn0, imp, ex0; nsh_totals(&rd0, &pn0, &imp, &ex0); (void)rd0; (void)pn0;
    u64 pend_tr = g_nsh_d_pend_tr, pend_pipe = g_nsh_d_pend_pipe, all = g_nsh_d_ready + pend_tr + pend_pipe + imp + ex0, tot = all - ex0 ? all - ex0 : 1;   /* tot: draws that need a pipeline (explicit depth ops excluded) */
    nsh_lock();
    u64 st[7] = {0}; for (u32 i = 0; i < g_nsh_npipe; i++) st[g_nsh_pipe[i].state]++;
    u64 held = 0, ondisk = 0, vready = 0; for (u32 i = 0; i < g_nsh_nvar; i++) { if (g_nsh_var[i].words) held += 4ull * g_nsh_var[i].nwords; if (g_nsh_var[i].state == NV_ONDISK) ondisk++; if (g_nsh_var[i].state == NV_READY || g_nsh_var[i].state == NV_ONDISK) vready++; }
    NshUns top[10]; u32 nt = 0;
    for (u32 i = 0; i < NSH_UNS_N; i++) if (g_nsh_uns[i].n) { u32 at = nt < 10 ? nt++ : 10; if (at == 10) { u32 mn = 0; for (u32 j = 1; j < 10; j++) if (top[j].n < top[mn].n) mn = j; if (g_nsh_uns[i].n > top[mn].n) top[mn] = g_nsh_uns[i]; } else top[at] = g_nsh_uns[i]; }
    for (u32 i = 0; i < nt; i++) for (u32 j = i + 1; j < nt; j++) if (top[j].n > top[i].n) { NshUns t = top[i]; top[i] = top[j]; top[j] = t; }
    NshReason rs[NSH_REASON_N]; u32 nr = g_nsh_nreason; mem_copy(rs, g_nsh_reason, sizeof rs);
    nsh_unlock();
    say("  n228 RELOAD: reloads translated from the variant template "); say_dec((i64)g_w50_rlf[0]); say(", without a template (as before) "); say_dec((i64)g_w50_rlf[1]); say("\n");
    say("  n232 PCFW: "); say(g2s_native_pcf ? "ON" : "off"); say(" - depth-compare sites translated with filter weights "); say_dec((i64)g2s_pcf_n); say("\n");
    say("  n234 CMPCLASS: "); say(g2s_cmpclass ? "ON" : "off"); say(" - V_CMP_CLASS_F32 sites translated with class decoding "); say_dec((i64)g2s_n234_n[0]); say("\n");   /* n234 (audit w4 S1) */
    say("  n234 BUFOOB: "); say(g2s_bufoob ? "ON" : "off"); say(" - format / byte / short buffer-load sites translated with range check "); say_dec((i64)g2s_n234_n[1]); say("\n");   /* n234 (audit w4 S2) */
    say("  n234 MRTZMASK: "); say(g2s_mrtzmask ? "ON" : "off"); say(" - MRTZ export sites translated by enable bits "); say_dec((i64)g2s_n234_n[2]); say("\n");   /* n234 (audit w4 S3) */
    say("  n234 PSFIXED: "); say(g2s_psfixed ? "ON" : "off"); say(" - PS POS_FIXED_PT / SAMPLE_COVERAGE inputs translated "); say_dec((i64)g2s_n234_n[3]); say("\n");   /* n234 (audit w4 S4) */
    say("  n234 PKRTZ: "); say(g2s_pkrtz ? "ON" : "off"); say(" - V_CVT_PKRTZ sites translated with exact round-toward-zero "); say_dec((i64)g2s_n234_n[4]); say("\n");   /* n234 (audit w4 S5) */
    say("  n234 RTCMP: "); say(g2s_rtcmp ? "ON" : "off"); say(" - depth-compare sites with run-time S# compare func "); say_dec((i64)g2s_n234_n[5]); say("\n");   /* n234 (audit w4 S7) */
    say("  n234 PCFFP: "); say(g2s_native_pcf ? "ON" : "off"); say(" - PCFW sites gathered at the footprint corner "); say_dec((i64)g2s_n234_n[6]); say("\n");   /* n234 (audit w2 PCFFP) */
    say("NGF shaders (C3): flips "); say_dec((i64)g_nsh_flips); say(", translator version "); say_dec(NSH_VER); say(", shape policy "); say_dec(NSH_SHAPE_POLICY);
    say(" (ONE static default shape per binding: image 2D 8_8_8_8 unorm, buffer 32_32_32_32 float - descriptor shapes are known only at C4)\n");
    say("      programs: seen "); say_dec((i64)g_nsh_progs_seen); say(" (distinct code addresses; code hash of the GCN bytes), not readable "); say_dec((i64)g_nsh_prog_unread); say(", code changed at an address "); say_dec((i64)g_nsh_prog_changed);
    say(", code held "); say_dec((i64)(g_nsh_code_held >> 20)); say(" MB; game memory read: code + footer "); say_dec((i64)(g_nsh_code_bytes_read >> 10)); say(" KB, fetch shaders "); say_dec((i64)g_nsh_fetch_n); say(" reads / ");
    say_dec((i64)(g_nsh_fetch_bytes >> 10)); say(" KB (malformed "); say_dec((i64)g_nsh_fetch_bad); say(")\n");
    say("      translator reads (gcn2spv native, memory callback of udr_shaderc.c): served "); say_dec((i64)udr_shaderc_rd_served); say(" ranges / "); say_dec((i64)udr_shaderc_rd_bytes); say(" bytes of the program's own code, REFUSED (outside the code) ");
    say_dec((i64)udr_shaderc_rd_refused); say("\n");
    say("      SPIR-V variants (VS / PS): requested "); say_dec((i64)g_nsh_vars_req[0]); say(" / "); say_dec((i64)g_nsh_vars_req[1]); say(", translated or loaded ok "); say_dec((i64)g_nsh_vars_ok[0]); say(" / "); say_dec((i64)g_nsh_vars_ok[1]);
    say(", failed "); say_dec((i64)g_nsh_vars_fail[0]); say(" / "); say_dec((i64)g_nsh_vars_fail[1]); say("; cache hits: memory (pipeline found its variant ready) "); say_dec((i64)g_nsh_hit_mem); say(", disk "); say_dec((i64)g_nsh_hit_disk);
    say(", disk failure records "); say_dec((i64)g_nsh_hit_dfail); say("; words reloaded from disk "); say_dec((i64)g_nsh_words_reload); say(", freed after use "); say_dec((i64)g_nsh_words_freed);
    say("; ready "); say_dec((i64)vready); say(" (held in memory "); say_dec((i64)(held >> 20)); say(" MB, on disk only "); say_dec((i64)ondisk); say(")\n");
    say("      translation failures by reason:"); for (u32 i = 0; i < nr; i++) if (rs[i].n) { say("\n        "); say_dec((i64)rs[i].n); say("  "); say(rs[i].txt); } say(nr ? "\n" : " none\n");
    if (g_ngf_xfail) {   /* x236 */
        say("      x236 --ngf-xfail: failed translations "); say_dec((i64)g_nsh_nxf); say(" (more, not listed "); say_dec((i64)g_nsh_xf_more); say(")\n");
        for (u32 i = 0; i < g_nsh_nxf; i++) { const NshXf *x = &g_nsh_xf[i];
            say("        "); say(x->stage == UDRC_PS ? "PS" : x->stage == UDRC_VS ? "VS" : "CS"); say(" addr "); say_hex(x->addr); say(" code hash "); say_hex(x->code_hash); say(" var "); say_hex(x->var_key);
            say(" code bytes "); say_dec((i64)x->code_bytes); say(" (footer length "); say_dec((i64)x->sig_bytes); say(", footer at "); say_dec((i64)x->footer); say(") slots "); say_dec((i64)x->nslots);
            say(x->shaped ? " shaped" : ""); say(x->retried ? " (was a failure record)" : ""); say(" file "); say(x->dumped == 1 ? "ngf_xfail_<hash>.bin" : x->dumped == 2 ? "CODE CHANGED (_changed.bin + _held.code)" : x->dumped == 3 ? "not written" : "(same program above)");
            say("\n          step "); say_dec((i64)x->sf); say(": "); say(x->err); say("\n"); }
        u32 np = g_nsh_nxpd > NSH_XP_N ? NSH_XP_N : g_nsh_nxpd;
        say("      x236 --ngf-xfail: C5-window draws skipped for a FAILED pipeline, by pipeline "); say_dec((i64)np); say(" (more "); say_dec((i64)g_nsh_xpd_more); say(")\n");
        for (u32 i = 0; i < np; i++) { say("        pipe key "); say_hex(g_nsh_xpd[i].pkey); say(" VS "); say_hex(g_nsh_xpd[i].vs); say(" PS "); say_hex(g_nsh_xpd[i].ps); say(" draws "); say_dec((i64)g_nsh_xpd[i].n); say("\n"); }
    }
    { u32 nb = 0; u64 now = plat_ticks();   /* N76: builds that never returned (driver call still running at exit) */
      for (u32 i = 0; i < g_nsh_npipe; i++) { NshPipe *q = &g_nsh_pipe[i]; if (q->state != NP_BUILDING) continue; nb++;
        if (nb > 16) continue;
        NshVar *vv = &g_nsh_var[q->vs_var], *pv = q->has_ps ? &g_nsh_var[q->ps_var] : 0;
        say("      STUCK pipeline build "); say_dec((i64)i); say(": key "); say_hex(q->key); say(", building for "); say_dec((i64)nsh_ms(now - q->t_ticks)); say(" ms; VS variant ");
        say_hex(vv->key); say(" ("); say_dec((i64)vv->nwords); say(" words)"); if (pv) { say(", PS variant "); say_hex(pv->key); say(" ("); say_dec((i64)pv->nwords); say(" words)"); }
        if (q->pc) { say(", topology "); say_dec((i64)q->pc->topology); say(", bindings "); say_dec((i64)q->pc->nbind); }
        { char path[NSH_PATH + 48]; Sb b = {path, 0, sizeof path}; sb_s(&b, g_nsh_dir); sb_s(&b, "/stuck_"); char t[24]; fmt_dec(t, i); sb_s(&b, t); u32 base = b.n;
          if (vv->words) { sb_s(&b, "_vs.spv"); path[b.n] = 0; nsh_file_write2(path, vv->words, 4ull * vv->nwords, 0, 0); }
          if (pv && pv->words) { b.n = base; sb_s(&b, "_ps.spv"); path[b.n] = 0; nsh_file_write2(path, pv->words, 4ull * pv->nwords, 0, 0); }
          if (q->pc) { b.n = base; sb_s(&b, "_pc.bin"); path[b.n] = 0; nsh_file_write2(path, q->pc, sizeof *q->pc, 0, 0); } }
        say(" (inputs written to ngf_spirv/stuck_"); say_dec((i64)i); say("_*)\n"); }
      { u64 f = plat_ticks_per_sec() / 1000; if (!f) f = 1; u32 top[20]; u32 nt = 0; u64 b100 = 0, b1k = 0, b10k = 0, all = 0;   /* N78: build durations */
        for (u32 i = 0; i < g_nsh_npipe; i++) { NshPipe *q = &g_nsh_pipe[i]; if (q->state != NP_READY && q->state != NP_FAILED) continue; u64 ms = q->t_ticks / f; all++;
          if (ms >= 100) b100++; if (ms >= 1000) b1k++; if (ms >= 10000) b10k++;
          if (nt < 20) top[nt++] = i; else { u32 mn = 0; for (u32 j = 1; j < 20; j++) if (g_nsh_pipe[top[j]].t_ticks < g_nsh_pipe[top[mn]].t_ticks) mn = j; if (q->t_ticks > g_nsh_pipe[top[mn]].t_ticks) top[mn] = i; } }
        for (u32 i = 0; i < nt; i++) for (u32 j = i + 1; j < nt; j++) if (g_nsh_pipe[top[j]].t_ticks > g_nsh_pipe[top[i]].t_ticks) { u32 t = top[i]; top[i] = top[j]; top[j] = t; }
        say("      completed builds: "); say_dec((i64)all); say(", >= 100 ms "); say_dec((i64)b100); say(", >= 1 s "); say_dec((i64)b1k); say(", >= 10 s "); say_dec((i64)b10k); say("; slowest:");
        for (u32 i = 0; i < nt; i++) { NshPipe *q = &g_nsh_pipe[top[i]]; say(i % 2 ? " | " : "\n        "); say("pipe "); say_dec((i64)top[i]); say(" key "); say_hex(q->key); say(" "); say_dec((i64)(q->t_ticks / f)); say(" ms VS "); say_hex(g_nsh_var[q->vs_var].key); if (q->has_ps) { say(" PS "); say_hex(g_nsh_var[q->ps_var].key); } }
        say("\n"); }
      say("      pipeline builds still inside the driver at exit: "); say_dec((i64)nb); say("\n"); }
    say("      pipeline keys: seen "); say_dec((i64)g_nsh_pk_seen); say(", created "); say_dec((i64)g_nsh_pk_created); say(", failed "); say_dec((i64)g_nsh_pk_failed); say(", pending "); say_dec((i64)(st[NP_NEW] + st[NP_WAIT_VS] + st[NP_WAIT_PS] + st[NP_QUEUED] + st[NP_BUILDING]));
    say(" (waiting on translation "); say_dec((i64)(st[NP_WAIT_VS] + st[NP_WAIT_PS])); say(", queued / building "); say_dec((i64)(st[NP_QUEUED] + st[NP_BUILDING])); say("), table full "); say_dec((i64)g_nsh_pk_over);
    say("; pipeline failures: bad description / internal "); say_dec((i64)g_nsh_pk_vkfail[0]); say(", VkResult error "); say_dec((i64)g_nsh_pk_vkfail[1]); say(", VkResult other "); say_dec((i64)g_nsh_pk_vkfail[2]); if (g_nsh_pk_vkfail[1] || g_nsh_pk_vkfail[2]) { say(" (last "); say_dec((i64)g_nsh_pk_lastvk); say(")"); } say("\n");
    { u64 tps = plat_ticks_per_sec(), tk = g_nsh_tsc_per_tick ? g_nsh_tsc_per_tick : 1;
      say("      SHARED translator lock (gcn2spv g2s_translate_full; dev shadow mode only - E6 translates in the same process): NGF thread ");
      say_dec((i64)g2s_lk_n[0]); say(" translations, waited "); say_dec((i64)(g2s_lk_wait[0] / tk * 1000 / tps)); say(" ms ("); say_dec((i64)g2s_lk_cont[0]);
      say(" contended), held "); say_dec((i64)(g2s_lk_hold[0] / tk * 1000 / tps)); say(" ms | other callers (E6) "); say_dec((i64)g2s_lk_n[1]);
      say(" translations, waited "); say_dec((i64)(g2s_lk_wait[1] / tk * 1000 / tps)); say(" ms ("); say_dec((i64)g2s_lk_cont[1]); say(" contended), held ");
      say_dec((i64)(g2s_lk_hold[1] / tk * 1000 / tps)); say(" ms\n"); }
    if (g_nsh_trev) { say("      n208 TRWAKE: requests signalled "); say_dec((i64)g_nsh_trwn[0]); say(", idle waits "); say_dec((i64)g_nsh_trwn[1]); say(", ended by a request "); say_dec((i64)g_nsh_trwn[2]); say("\n"); }
    say("      translation thread wall time by part (ms): disk probe / load "); say_dec((i64)nsh_ms(g_nsh_tt[0])); say(", translate "); say_dec((i64)nsh_ms(g_nsh_tt[1]));
    say(" (cycle counter "); say_dec((i64)(g_nsh_tsc_per_tick ? nsh_ms(g_nsh_tt[4] / g_nsh_tsc_per_tick) : 0)); say("), disk store "); say_dec((i64)nsh_ms(g_nsh_tt[2]));
    say(" over "); say_dec((i64)g_nsh_tt[3]); say(" stores\n");
    say("      time: translation thread "); say_dec((i64)nsh_ms(g_nsh_t_tr)); say(" ms total (longest "); say_dec((i64)nsh_ms(g_nsh_t_tr_max)); say(" ms); pipeline pool ("); say_dec(g_nsh_pool_n); say(" workers) "); say_dec((i64)nsh_ms(g_nsh_t_pool));
    say(" ms total (longest "); say_dec((i64)nsh_ms(g_nsh_t_pool_max)); say(" ms); worst frame of compile work completed "); say_dec((i64)nsh_ms(g_nsh_frame_worst_comp)); say(" ms; NGF shader work on game threads (CPU) ");
    say_dec((i64)nsh_ms(g_nsh_t_cpu)); say(" ms total, "); say_dec(g_nsh_flips ? (i64)(nsh_ms(g_nsh_t_cpu) * 1000 / g_nsh_flips) : 0); say(" us / flip, worst frame "); say_dec((i64)nsh_ms(g_nsh_frame_worst_cpu)); say(" ms\n");
    if (g_ngf_keycheck) { say("      KEY SELF-CHECK (--ngf-keycheck, dev): cached answers re-evaluated "); say_dec((i64)g_nsh_kc_done); say(", MISMATCHES "); say_dec((i64)g_nsh_kc_bad);
      for (u32 e = 0; e < g_nsh_kc_nex; e++) { say(" | path "); say_dec((i64)g_nsh_kc_ex[e][0]); say(" cached cls/pipe "); say_hex(g_nsh_kc_ex[e][1]); say(" full "); say_hex(g_nsh_kc_ex[e][2]); }
      { static const char *const pn[5] = {"one-entry", "table", "-", "cross-flip validating", "cross-flip validated"}, *const rn[4] = {"1/64 sample", "first 600 flips", "after cb reset", "after invalidation"};
        say("\n        by path (checked / mismatches):"); for (int k = 0; k < 5; k++) if (k != 2) { say(" | "); say(pn[k]); say(" "); say_dec((i64)g_nsh_kc_pc[k][0]); say(" / "); say_dec((i64)g_nsh_kc_pc[k][1]); }
        say("; by trigger:"); for (int k = 0; k < 4; k++) { say(" | "); say(rn[k]); say(" "); say_dec((i64)g_nsh_kc_rc[k][0]); say(" / "); say_dec((i64)g_nsh_kc_rc[k][1]); }
        say("; a clean run is evidence, not proof"); }
      say("\n"); }
    if (g_ngf_pool_exit) { say("      pipeline workers (--ngf-pool-exit): started "); say_dec((i64)g_nsh_spawned); say(", exited when idle "); say_dec((i64)g_nsh_exited); say(", alive at exit "); say_dec((i64)g_nsh_live); say("\n"); }
    say("      SPIR-V cache writer (asynchronous, N57): queued "); say_dec((i64)g_nsh_wq_queued); say(", written "); say_dec((i64)g_nsh_wq_done);
    say(", still queued "); say_dec((i64)g_nsh_wq_n); say(", deepest queue "); say_dec((i64)g_nsh_wq_hi); say(", write time "); say_dec((i64)nsh_ms(g_nsh_wq_ticks)); say(" ms; bound "); say_dec((i64)(NSH_WQ_CAP >> 20)); say(" MB, peak queued bytes "); say_dec((i64)g_nsh_wq_bytes_hi); say(", skipped at the bound (optional, re-translated next launch) "); say_dec((i64)g_nsh_wq_sync); say(", short writes not published "); say_dec((i64)g_nsh_wr_short); say(", files rejected by checksum "); say_dec((i64)g_nsh_disk_sum_bad); say(", index files ignored (unverified) "); say_dec((i64)g_nsh_idx_bad); say(", driver pipeline-cache files rejected by the NGF wrapper "); say_dec((i64)g_nsh_pc_wrap_bad); say(", words released after the write "); say_dec((i64)g_nsh_wq_freed); say(", shutdown drain "); say_dec((i64)g_nsh_wq_drain_ms); say(" ms\n");
    say("      caches on disk: SPIR-V "); say_dec((i64)(g_nsh_disk_bytes >> 20)); say(" MB in "); say_dec((i64)g_nsh_ndisk); say(" entries (write failures "); say_dec((i64)g_nsh_disk_write_fail); say(", unreadable files "); say_dec((i64)g_nsh_disk_read_bad);
    say("); driver pipeline cache "); say_dec((i64)(g_nsh_pc_loaded_bytes >> 20)); say(" MB loaded, "); say_dec((i64)(g_nsh_pk_cache_saved_bytes >> 20)); say(" MB written (saves "); say_dec((i64)g_nsh_pc_saves); say(")\n");
    say("      COVERAGE (per draw: would a pipeline be ready now): draws "); say_dec((i64)all); say(" ("); say_dec((i64)(all - ex0)); say(" need a pipeline; "); say_dec((i64)ex0); say(" are explicit depth ops, see below): ready "); say_dec((i64)g_nsh_d_ready); say(" ("); say_dec((i64)(g_nsh_d_ready * 1000 / tot / 10)); say("."); say_dec((i64)(g_nsh_d_ready * 1000 / tot % 10));
    say(" %), pending "); say_dec((i64)(pend_tr + pend_pipe)); say(" (translation "); say_dec((i64)pend_tr); say(", pipeline compile "); say_dec((i64)pend_pipe); say("), impossible "); say_dec((i64)imp);
    say(" ("); say_dec((i64)(imp * 1000 / tot / 10)); say("."); say_dec((i64)(imp * 1000 / tot % 10)); say(" %); draws that created a new pipeline key "); say_dec((i64)g_nsh_d_new_pipe); say("\n");
    say("      impossible by reason:"); for (int i = 0; i < IM_N; i++) if (g_nsh_d_imp[i]) { say(" | "); say(g_nsh_im_name[i]); say(" "); say_dec((i64)g_nsh_d_imp[i]); } say(imp ? "\n" : " none\n");
    say("      render targets: registry misses per slot"); for (int i = 0; i < 8; i++) { say(" "); say_dec((i64)g_nsh_rt_miss[i]); } say("; cached lookups "); say_dec((i64)g_nsh_rt_hit); say("; depth target in registry "); say_dec((i64)g_nsh_depth_reg_hit); say(", not "); say_dec((i64)g_nsh_depth_reg_miss);
    say("; mapped with approximation (counted, pipeline still made): Z clip disabled "); say_dec((i64)g_nsh_note_zclip); say(", provoking vertex last "); say_dec((i64)g_nsh_note_provoking); say("\n");
    say("      unsupported state (field, value) - top "); say_dec(nt); say(":"); for (u32 i = 0; i < nt; i++) { say("\n        "); say_dec((i64)top[i].n); say("  "); say(g_nsh_uf_name[top[i].field < UF_N ? top[i].field : 0]); say(" = "); say_hex(top[i].value); }
    say(nt ? "" : " none"); if (g_nsh_uns_over) { say("\n        (further distinct values not listed: "); say_dec((i64)g_nsh_uns_over); say(")"); } say("\n");

    say("      explicit depth ops (DB_RENDER_CONTROL clear / copy / resummarize; native operations in C5, not pipelines): "); say_dec((i64)g_nsh_d_explicit); say(" draws");
    for (u32 i = 0; i < NSH_EXP_N; i++) if (g_nsh_exp[i].used && g_nsh_exp[i].n) { const NshExp *x = &g_nsh_exp[i];
        say("\n        "); say_dec((i64)x->n); say("  flags "); say_hex(x->dbrc); say(" ("); say(x->dbrc & 1 ? "depth clear " : ""); say(x->dbrc & 2 ? "stencil clear " : ""); say(x->dbrc & 4 ? "depth copy " : ""); say(x->dbrc & 8 ? "stencil copy " : ""); say(x->dbrc & 16 ? "resummarize" : "");
        say("), depth clear value bits "); say_hex(x->dclear); say(" (x1000 "); say_dec((i64)(nsh_f(x->dclear) * 1000.0f)); say("), stencil clear value "); say_dec((i64)x->sclear); }
    if (g_nsh_exp_over) { say("\n        (more distinct combinations: "); say_dec((i64)g_nsh_exp_over); say(")"); }
    say("\n");
    say("      depth bounds: pipeline keys with the test enabled "); say_dec((i64)g_nsh_db_keys); say(" (min / max are dynamic state, a C5 IR op; setDepthBounds never called before the draw: "); say_dec((i64)g_nsh_db_unset); say(" = values unknown)");
    if (g_nsh_db_max) { say("; bounds seen x1000: "); say_dec((i64)(nsh_f(g_nsh_db_min) * 1000.0f)); say(" .. "); say_dec((i64)(nsh_f(g_nsh_db_max) * 1000.0f)); }
    say("; polygon offset: keys with front values mapped "); say_dec((i64)g_nsh_po_keys); say(" (depth format index disagreed with the target's Z_INFO: "); say_dec((i64)g_nsh_po_zmis); say(")\n");
    say("      per-draw path: draws evaluated in full (state changed since the command buffer's last key, or a new flip) "); say_dec((i64)g_nsh_cache_miss); say(" of "); say_dec((i64)all); say(", the rest answered from the command buffer's cached result; key-setter calls that changed no key field (no regeneration) "); say_dec((i64)g_ngf_key_same); say("; answered from the per-flip result table (a state seen earlier in the flip) "); say_dec((i64)g_nsh_memo_hit); say("; cross-flip table: hits "); say_dec((i64)g_nsh_xm_hit); say(" (already validated this flip "); say_dec((i64)g_nsh_xm_fast); say(")"); say(", rejected by validation "); say_dec((i64)g_nsh_xm_inval); say(", publish skipped (entry busy) "); say_dec((i64)g_nsh_xm_busy);
    { static const char *const pn[5] = {"one-entry cache", "result table", "full evaluation", "cross-flip table (validating)", "cross-flip table (validated this flip)"}; u64 tps = plat_ticks_per_sec();
      say("\n      full evaluation by phase (cycles -> ms): decode + RT lookups, programs, fetch, key + find, new key:"); for (int k = 0; k < 5; k++) { say(" "); say_dec((i64)(g_nsh_tsc_per_tick && tps ? g_nsh_ph[k] / g_nsh_tsc_per_tick * 1000 / tps : 0)); }
      say("\n      cross-flip hit by part (ms, summed over all hits incl. state-only ones for snapshot / rest): snapshot + hash, programs, fetch, RT generations, rest incl. entry copy:"); for (int k = 0; k < 5; k++) { say(" "); say_dec((i64)(g_nsh_tsc_per_tick && tps ? g_nsh_xp[k] / g_nsh_tsc_per_tick * 1000 / tps : 0)); } say("; per-flip program checks (ms): readability "); say_dec((i64)(g_nsh_tsc_per_tick && tps ? g_nsh_vp[0] / g_nsh_tsc_per_tick * 1000 / tps : 0)); say(", code read + hash "); say_dec((i64)(g_nsh_tsc_per_tick && tps ? g_nsh_vp[1] / g_nsh_tsc_per_tick * 1000 / tps : 0)); say(NSH_PROF ? "" : " (timers off: NSH_PROF 0)"); say("; program checks without a readability test (mapping unchanged) "); say_dec((i64)(g_nsh_prog_chk > g_nsh_rd_full ? g_nsh_prog_chk - g_nsh_rd_full : 0)); say(", checks that needed the host test (untracked memory) "); say_dec((i64)g_nsh_rd_host);
      say("; RT registry lookups past the cache "); say_dec((i64)g_nsh_rt_look); say(", registry lock wait ms "); say_dec((i64)(g_nsh_tsc_per_tick && tps ? g_nr_lk_wait / g_nsh_tsc_per_tick * 1000 / tps : 0));
      say("\n      per-draw CPU by path (every draw timed, cycle counter; ns per draw / total ms):");
      for (int k = 0; k < 5; k++) { u64 n = g_nsh_cyc_n[k], c = g_nsh_cyc[k], ns = (n && g_nsh_tsc_per_tick && tps) ? c / g_nsh_tsc_per_tick * 1000000000ull / tps / n : 0;
        say(" | "); say(pn[k]); say(" "); say_dec((i64)n); say(" draws, "); say_dec((i64)ns); say(" ns, "); say_dec((i64)(g_nsh_tsc_per_tick && tps ? c / g_nsh_tsc_per_tick * 1000 / tps : 0)); say(" ms"); } } say("; program code verified (once per flip and program) "); say_dec((i64)g_nsh_prog_chk);
    say("; fetch shader hashes: cached "); say_dec((i64)g_nsh_fc_hit); say(", read "); say_dec((i64)g_nsh_fc_miss); say(", dropped by 0x25220 at the address "); say_dec((i64)g_nsh_fc_inval); say("; CPU time: every draw (cycle counter)\n");
    say("      translator reads refused, by distinct range (offset from the code start; class 0 = straddles the end of the code, 1 = between the code end and the footer, 2 = footer, 3 = beyond the footer, 4 = an address below the placeholder code address): ");
    say_dec((i64)udr_shaderc_rd_refused); say(" refusals in "); say_dec((i64)udr_shaderc_nrefusal); say(" distinct ranges"); say("; programs whose code runs past the footer's length (extended to the decoded end) "); say_dec((i64)g_nsh_len_ext); say(", with no decodable end before the footer "); say_dec((i64)g_nsh_len_noend); say("; ALL refusals by class 0/1/2/3/4: "); for (int c = 0; c < 5; c++) { if (c) say(" / "); say_dec((i64)udr_shaderc_refused_cls[c]); }
    for (u32 i = 0; i < udr_shaderc_nrefusal; i++) { const UdrShadercRefusal *r = &udr_shaderc_refusal[i];
        say("\n        "); say_dec((i64)r->n); say("  class "); say_dec(r->cls); say(" stage "); say(r->stage == 0 ? "VS" : r->stage == 1 ? "PS" : "CS"); say(" offset "); say_dec(r->off); say(" (from the code end "); say_dec(r->rel_end); say(") length "); say_dec((i64)r->len);
        say(" bytes; code "); say_dec((i64)r->code_bytes); say(" bytes, footer at "); say_dec((i64)r->footer_pos); say("; first asked by program "); say_hex(r->tag); }
    if (udr_shaderc_refusal_other) { say("\n        (further distinct ranges: "); say_dec((i64)udr_shaderc_refusal_other); say(")"); }
    say("\n");
    say("      shape-default bindings translated (images / samplers / buffers): "); say_dec((i64)g_nsh_shape_bind[0]); say(" / "); say_dec((i64)g_nsh_shape_bind[1]); say(" / "); say_dec((i64)g_nsh_shape_bind[2]);
    say("; pending-list high water "); say_dec((i64)g_nsh_pending_hi); say("\n");
    if (g_ngf_desc) nsh_dc_report();
    if (g_ngf_ps_helpers) { say("  w46 PSHELPERS (--ngf-ps-helpers, dev, w46_m9_14): ACTIVE - mode "); say_dec((i64)g_ngf_ps_helpers); say(g_nsh_ps_helpers_noquad ? " (bit 0 live-mask EXEC where observable; bit 1 quad branches asked but NOT available on this GPU: fallback); pipeline evaluations with a pixel shader " : " (bit 0 live-mask EXEC where observable, bit 1 quad branches; subgroup quad support checked at run time); pipeline evaluations with a pixel shader "); say_dec((i64)g_nsh_ps_helpers_n); say("\n"); }
    ngf_argc_report();   /* w46_m9_18 */
    ngf_lm_report();   /* w50 stage 0 */
    w50_sx_report();   /* w50 diag */
    ngf_nlib_report();   /* w50 stage 1 */
    w12_report();   /* audit w12 (--ngf-api-census / --ngf-vs-modifier / --ngf-index-offset / --ngf-smrd-lit-dw) */
    if (g_w12_census || udr_res_smrd_lit_dw) { say("  audit w12 SMRDLIT (--ngf-smrd-lit-dw "); say(udr_res_smrd_lit_dw ? "ACTIVE: literal = dwords" : "off: literal / 4"); say("): S_LOAD with a literal offset traced "); say_dec((i64)udr_res_lit_n[0]);
        say(", through a traced pointer "); say_dec((i64)udr_res_lit_n[1]); say(", whose descriptor table dword differs between the two readings "); say_dec((i64)udr_res_lit_n[2]); say(" (0 = no binding depends on it)\n"); }
    if (g_ngf_c5_dimg) { say("  w46 DUMMYIMG (--ngf-c5-dummyimg, dev, w46_m9_18): ACTIVE - missing 2D sampled-image bindings bound to a defined 4x4 zero image "); say_dec((i64)g_c5_dimg_n[0]); say(", missing bindings of another kind (draw rejected as before) "); say_dec((i64)g_c5_dimg_n[1]); say("\n"); }
    nl_report();   /* w46_m9_22 --ngf-life */
    say("  w46 RT-VP (--ngf-c5-rt-vp, dev, w46_m9_23, R30): "); say(g_ngf_c5_rtvp ? "ACTIVE" : "off"); say(" - colour-target lookups that found more than one registered image at the base "); say_dec((i64)g_nr_rtvp_n[0]); say(", resolved by the viewport size to another image than the first "); say_dec((i64)g_nr_rtvp_n[1]); say("\n");
    say("  w46 FRESH-CHAIN (--ngf-c5-fresh-chain N, dev, w46_m9_35, R40): "); say(g_ngf_c5_freshchain ? "ACTIVE" : "off"); say(" - limit MB "); say_dec((i64)g_ngf_c5_freshchain); say(", bindings of mip-chained registry textures above 1 MB bound as a content-keyed image of the game's current texels "); say_dec((i64)g_frc_n); say(" (0 = NOT exercised)\n");
    say("  w46 FRESH-RES (--ngf-c5-fresh-res, dev, w46_m9_34, R39): "); say(g_ngf_c5_freshres ? "ACTIVE" : "off"); say(" - content-keyed (fresh) candidates checked against the registry image "); say_dec((i64)g_frr_n[0]);
    say(", kept with the registry image because the level the binding asks for is not resident in game memory "); say_dec((i64)g_frr_n[1]); say(" (0 = NOT exercised), built fresh "); say_dec((i64)g_frr_n[2]);
    if (g_ngf_c5_freshres == 2) { say("; -up variant (w46_m9_36): not kept because a bound registry level never had an upload "); say_dec((i64)g_frr_n[3]); } say("\n");
    say("  w46 BUF-FWD (--ngf-c5-buf-fwd, dev, w46_m9_28, R29): "); say(g_ngf_c5_buffwd ? "ACTIVE" : "off"); say(" - written buffer bindings of dispatches looked up "); say_dec((i64)g_bfw_n[0]);
    say(", over a registered image of that size "); say_dec((i64)g_bfw_n[1]); say(", forwards emitted (span -> image) "); say_dec((i64)g_bfw_n[2]); say(", refused "); say_dec((i64)g_bfw_n[3]); say("\n");
    say("  w46 RT-FMT (--ngf-c5-rt-fmt, dev, w46_m9_24, R29): "); say(g_ngf_c5_rtfmt ? "ACTIVE" : "off"); say(" - colour-target lookups that found more than one registered image at the base "); say_dec((i64)g_nr_rtvp_n[4]); say(", resolved by viewport size + written format to another image than the first "); say_dec((i64)g_nr_rtvp_n[5]); say(" (with this option the RT-VP counters stay 0)"); say("\n");
    say("  w46 ALIAS-FMT (w46_m9_25, R29, measurement): sampled images with an alias of the size but an incompatible format, first 8 kinds (count x base: alias format -> wanted format, size):");
    for (u32 j = 0; j < 8 && g_c5_calv_h[j][5]; j++) { char t[20]; say(" "); say_dec((i64)g_c5_calv_h[j][5]); say(" x 0x"); nsh_hex16(t, g_c5_calv_h[j][0]); say(t); say(": "); say_dec((i64)g_c5_calv_h[j][1]); say(" -> "); say_dec((i64)g_c5_calv_h[j][2]); say(", "); say_dec((i64)g_c5_calv_h[j][3]); say("x"); say_dec((i64)g_c5_calv_h[j][4]); say(";"); } say("\n");
    say("  w46 DEP-SZ (--ngf-c5-dep-sz, dev, w46_m9_24, R36): "); say(g_ngf_c5_depsz ? "ACTIVE" : "off"); say(" - depth-target lookups that found more than one registered image at the base "); say_dec((i64)g_nr_rtvp_n[2]); say(", resolved by the typed size to another image than the first "); say_dec((i64)g_nr_rtvp_n[3]); say("; typed size differs from the image used (count x typed -> image):");
    for (u32 j = 0; j < 8 && g_c5_dszh[j][4]; j++) { say(" "); say_dec((i64)g_c5_dszh[j][4]); say(" x "); say_dec((i64)g_c5_dszh[j][0]); say("x"); say_dec((i64)g_c5_dszh[j][1]); say(" -> "); say_dec((i64)g_c5_dszh[j][2]); say("x"); say_dec((i64)g_c5_dszh[j][3]); say(";"); } say("\n");
    say("  w46 CLR-TYPED (--ngf-c5-clr-typed, dev, w46_m9_21, R28): "); say(g_ngf_c5_clrtyped ? "ACTIVE" : "off"); say(" - standalone depth / stencil clears whose buffer is not registered "); say_dec((i64)g_c5_clu_n[0]); say(", issued by the typed depth-target size "); say_dec((i64)g_c5_clu_n[1]); say(g_ngf_c5_clrtyped ? "\n" : " (the others are dropped)\n");
    if (g_ngf_c5_vpclear) { say("  w46 VPCLEAR (--ngf-c5-vpclear, dev, w46_m9_19): ACTIVE - depth / stencil clears "); say_dec((i64)g_c5_vpc_n[0]); say(", rectangle made smaller by the viewport "); say_dec((i64)g_c5_vpc_n[1]); say(", empty after it (not issued) "); say_dec((i64)g_c5_vpc_n[2]); say("\n"); }
    if (g_ngf_x_rtfill) { say("  w46 X-RTFILL (--ngf-x-rtfill, EXPERIMENTAL PROOF for R3, not a fix, w46_m9_20): ACTIVE - dispatches with one written buffer "); say_dec((i64)g_c5_xrf_n[0]); say(", of them writing at a registered render target's address "); say_dec((i64)g_c5_xrf_n[1]);
        say(", image cleared to the uniform source pattern "); say_dec((i64)g_c5_xrf_n[2]); say(", source not uniform / not readable "); say_dec((i64)g_c5_xrf_n[3]); say(", target format not handled "); say_dec((i64)g_c5_xrf_n[4]);
        say(" (count x udr format widthxheight:"); for (u32 k = 0; k < 8 && g_c5_xrf_f[k][3]; k++) { say(" "); say_dec((i64)g_c5_xrf_f[k][3]); say(" x f"); say_dec((i64)g_c5_xrf_f[k][0]); say(" "); say_dec((i64)g_c5_xrf_f[k][1]); say("x"); say_dec((i64)g_c5_xrf_f[k][2]); } say(")\n"); }
    if (g_ngf_c5_quadx) { say("  w46 QUADX (--ngf-c5-quadx, dev, w46_m9_18): ACTIVE - indexed quad-list draws converted "); say_dec((i64)g_c5_qx_n[0]); say(", auto quad lists over 4096 quads converted "); say_dec((i64)g_c5_qx_n[1]); say(", not converted "); say_dec((i64)g_c5_qx_n[2]); say(", quads "); say_dec((i64)g_c5_qx_n[3]); say("\n"); }
    if (g_nsh_shunk) { say("  w46 SHAPEUNK (--ngf-shape-unk, dev, w46_m9_18): ACTIVE mode "); say_dec((i64)g_nsh_shunk); say(" - bindings without words given the default shape alone: append counters "); say_dec((i64)g_nsh_shunk_n[0]); say(", others "); say_dec((i64)g_nsh_shunk_n[1]); say("\n"); }
    if (g_ngf_mipseen) { say("  w46 MIPSEEN (--ngf-mipseen, dev, w46_m9_14): ACTIVE - sampled-image bindings marked for the mip statistics report "); say_dec((i64)g_nsh_ms_marks); say(g_ngf_desc ? "\n" : " (--ngf-desc is OFF: nothing is marked)\n"); }
    ngf_c5_report();
}
#else   /* release builds (-DUD_NO_NATIVE): the native shader module is left out entirely */
static void ngf_shader_install(void) { g_ngf_shaders = 0; }
static void ngf_shader_flip(void) {}
static void ngf_shader_report(void) {}
static void ngf_shader_fetch_invalidate(u64 dst) { (void)dst; }
static void ngf_shader_draw(NgfCb *c, u8 kind, u32 count, u32 off, u64 iaddr) { (void)c; (void)kind; (void)count; (void)off; (void)iaddr; }
static void ngf_c5_flip(unsigned long long disp) { (void)disp; }
static void ngf_c5_submit(const NgfDraw *d, u32 n) { (void)d; (void)n; }
static u32 ngf_c5_dispatch(const NgfSt *s, u32 x, u32 y, u32 z) { (void)s; (void)x; (void)y; (void)z; return 0; }
static int w47_rl_dispatch(NgfCb *c, u32 x, u32 y, u32 z) { (void)c; (void)x; (void)y; (void)z; return 0; }
static u32 ngf_c5_cfill(u64 off, u32 value, u32 bytes) { (void)off; (void)value; (void)bytes; return 0; }
static u32 ngf_c5_syncpt(u32 why) { (void)why; return 0; }   /* audit w9 WAITBAR */
static void w9_wd_note(u64 a, u32 nb) { (void)a; (void)nb; }   /* audit w9 WDCHK */
#endif
