/* n407 PERF (switch 0x7f1; 0x7f7 = with the 128 MB bulk classes; experimental): early-label split points only after chunks that carry an end-of-pipe label in the game's
   CPU-read label array (RECON frame_time.md: wind, texture copies, decals, light statistics, frame fence). Other label / writeData records
   then complete with the next point or the frame, i.e. never earlier than today. Table of chunk addresses noted at record time. */
enum { PF_LBL_N = 256 }; static unsigned long long g_pf_lbl[PF_LBL_N], g_pf_lbln[4]; static volatile unsigned g_pf_lbllk;   /* n: 0 marks, 1 takes hit, 2 takes miss, 3 table full */
static void pf_lbl_mark(unsigned long long ch) { if (!ch) return; while (__atomic_exchange_n(&g_pf_lbllk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    unsigned h = (unsigned)((ch >> 4) * 2654435761u) & (PF_LBL_N - 1), fr = PF_LBL_N; int have = 0;
    for (unsigned k = 0; k < PF_LBL_N; k++) { unsigned j = (h + k) & (PF_LBL_N - 1); if (g_pf_lbl[j] == ch) { have = 1; break; } if (!g_pf_lbl[j] && fr == PF_LBL_N) fr = j; }
    if (!have) { if (fr < PF_LBL_N) { g_pf_lbl[fr] = ch; g_pf_lbln[0]++; } else g_pf_lbln[3]++; }
    __atomic_store_n(&g_pf_lbllk, 0, __ATOMIC_RELEASE); }
static int pf_lbl_take(unsigned long long ch) { int hit = 0; while (__atomic_exchange_n(&g_pf_lbllk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    for (unsigned j = 0; j < PF_LBL_N; j++) if (g_pf_lbl[j] == ch) { g_pf_lbl[j] = 0; hit = 1; }
    g_pf_lbln[hit ? 1 : 2]++; __atomic_store_n(&g_pf_lbllk, 0, __ATOMIC_RELEASE); return hit; }
/* ngf.c - v0.6.0 stage 2, M-B: NGF (native graphics front end) SHADOW RECORDER. Ours. Development build only.
   Included next to feas.c in e3_loader.c. Off unless --ngf-shadow.

   What it is: entry probes (trap-free stubs, the Phase 1 mechanism) on the 48 P0 Gnm library entries of
   NGF_ENTRY_MAP.md / ngf_entries.tsv. At each call the handler reads the call's ARGUMENTS only (SysV registers saved by
   probe_emit_stub; xmm0-3 are saved too) and records them as typed API-level state per command-buffer object (rdi), plus
   one record per draw call. The original library body then runs unchanged (shadow mode): NGF output is recorded and
   compared (ngf_compare.c), never used to draw.

   Binding rules (NGF_DESIGN.md): this file never reads PM4, never calls into E6, never keeps a register-file image. The
   command-buffer object is touched at +0 only (the begin pointer, used to find a recording from the submit call) .
   Everything stored is an API value (what the call passed) or a value decoded once from a game structure that the call
   handed over (shader code address, render-target base).

   Facts verified against the disassembly of the eboot (extracted\eboot.elf, file offset = VA + 0x4000, capstone):
   - setVsShader 0x12e40 / setPsShader 0x12d20 (and the update variants): rsi = the shader register struct, passed
     unchanged to the driver import; struct dword 0 / 1 = SPI_SHADER_PGM_LO / HI (code address >> 8), the layout of our
     own import shim (e5_gpu.c regs_addr / emit_shader_regs): code = (lo | (hi & 0xff) << 32) << 8.
   - setRenderTarget 0x11120: rdx = RenderTarget*; NULL or dword 0 == 0 disables the slot; dword 0 is copied to the first
     data dword of the CB_COLORn register block (CB_COLORn_BASE, address >> 8): base = rt[0] << 8.
   - setDepthRenderTarget 0x11210: rsi = DepthRenderTarget*; disabled if dwords 2 and 3 are both 0; dword 2 is the
     Z read base (>> 8, register 0x12) : base = rt[2] << 8.
   - setViewport 0x14010: esi = index, xmm0 = minZ, xmm1 = maxZ, rdx = scale[3], rcx = offset[3] (float loads at +0,+4,+8).
   - setScreenScissor 0x141c0: esi = left, edx = top, ecx = right, r8d = bottom.
   - user-data setters 0x13bd0 / 0x13d20 / 0x13dc0 / 0x13e50 / 0x13ed0: esi = stage (index into a u16 table of SH register
     bases), edx = start register, rcx = data (V#/S# struct, 64-bit pointer value, region data, or the dword for 0x13e50). */

enum { NGF_NBASE = 48, NGF_NENT_C3 = 52, NGF_NENT = 91, NGF_NARGC = 28, NGF_ARGC_ROWS = 8, NGF_CB_MAX = 4096, NGF_HASH = 8192, NGF_LIST_MAX = 8192, NGF_LIST_DRAWS = 4096, NGF_MAP = 32768, NGF_AGE_FLIPS = 120, NGF_PEND = 8, NGF_PEND_DW = 16, NGF_UD_SLOTS = 16, NGF_NSTAGE = 8, NGF_SYNC_SEEN = 16 };
enum { R_DI = 8, R_SI = 9, R_DX = 12, R_CX = 13, R_R8 = 7, R_R9 = 6 };   /* index into P + 32 (probe_emit_stub register order) */
/* w50 DEFREC (--ngf-defrec, dev, OFF; user 15 Dec: renderer recording off the game's job threads, staged + reversible): each game thread's
   Gnm probe calls are appended (registers, the command-buffer object's header words and copies of transient by-pointer arguments) to that
   thread's log and replayed IN ORDER by one NGF worker thread per game thread; the game thread returns at once. The game's submit waits
   until every log holds nothing older than the submit (ngf_on_submit). While a worker replays an entry, reads of the cb header (+0 chunk,
   +8 end, +0x10 current) return the values at the call (w50_cbr). Native NGF only; no E6, no PM4. */
enum { W50_DR_TH = 16 };
typedef struct { volatile u32 tid; volatile u32 on; u64 cb, h[3]; u32 hok, pad; } W50DrCur;
static u32 g_w50_dr; static W50DrCur g_w50_drc[W50_DR_TH]; static volatile u32 g_w50_ndrw;
static u64 w50_cbr(u64 cb, u32 off) {   /* the cb object's header word at off (0, 8, 0x10): the value at the call while a DEFREC worker replays it */
    if (g_w50_dr) { u32 t = GetCurrentThreadId(), n = __atomic_load_n(&g_w50_ndrw, __ATOMIC_ACQUIRE);
        for (u32 i = 0; i < n; i++) if (g_w50_drc[i].tid == t) { if (g_w50_drc[i].on && g_w50_drc[i].cb == cb && off < 24) return g_w50_drc[i].h[off >> 3]; break; } }
    return *(const u64 *)(cb + off);
}
static int w50_cbr_ok(u64 cb) {   /* mem_ok(cb, 8) at the call (replay) or now */
    if (g_w50_dr) { u32 t = GetCurrentThreadId(), n = __atomic_load_n(&g_w50_ndrw, __ATOMIC_ACQUIRE);
        for (u32 i = 0; i < n; i++) if (g_w50_drc[i].tid == t) { if (g_w50_drc[i].on && g_w50_drc[i].cb == cb) return (int)g_w50_drc[i].hok; break; } }
    return cb && mem_ok(cb, 8);
}
enum {
    K_INIT, K_CE_DUMP, K_CE_WRITE, K_CBMASK, K_BLEND, K_BLENDCOL, K_STENREF, K_CBCTL, K_DSCTL, K_STENOP, K_DCLEAR, K_SCLEAR,
    K_RT, K_DRT, K_WRITEDATA, K_PRIM, K_BASEIDX, K_DRAW_AUTO, K_DRAW_IDX, K_DRAW_OFF, K_PSINPUT, K_IDXSIZE, K_IDXBASE, K_IDXBUFSZ,
    K_NINST, K_PS, K_VS, K_VGTPARAM, K_STAGES, K_EMBED, K_UD_V, K_UD_S, K_UD_PTR, K_UD_DW, K_UD_REGION, K_VIEWPORT, K_VPSCISSOR,
    K_SCRSCISSOR, K_VTE, K_DBRC, K_CLIP, K_PRIMSETUP, K_EOP, K_WAIT, K_EOS, K_FETCHGEN,
    K_DBOUNDS, K_POCLAMP, K_POZFMT, K_POFFSET,   /* C3 iteration 2 (installed only with --ngf-shaders): depth bounds, polygon offset clamp / depth format / scale + offset */
    K_CS, K_DISPATCH,   /* C5 compute (see below) */
    K_DMA,   /* (see below) */
    K_LS, K_HS,   /* w60_186 (--ngf-c5-tess): setLsShader / setHsShader (typed tessellation state) */
    K_ES, K_GS, K_GSMODE, K_ESGSIS, K_GSVSIS,
    K_AAMASK,   /* w50 S1 (--ngf-aamask, dev, OFF): setAaSampleMask (0x11350) - per-pixel coverage of each 2x2 quad on a single-sample target */
    K_FULLBAR,  /* w46 S2 (--ngf-sync-log only, log only): lib 0x13640 full GPU barrier (the E6 "register waits") */
    /* w60_214 (--ngf-gs): setEsShader / setGsShader / setGsMode / setEsGsRingItemSize / setGsVsRingItemSizes (typed geometry state) */
    K_ARGC   /* w46_m9_18 (--ngf-argcount only, dev diagnostic, counts only, no state, no behaviour): called entries NGF does not handle (inventory R24 / R6) */
    /* K_DMA: w60_160 (--ngf-c5-dmaprobe only, log only): the memory copy / fill entry */
    /* (K_CS / K_DISPATCH:) C5 compute (w60_122; installed only with --ngf-shaders + --ngf-c5-frame): setCsShader, dispatch */
};
/* the entries whose arguments change what a pipeline key contains (ngf_shader.c): a draw whose state generation (NgfSt.gen) did not change since its last key reuses it */
#define NGF_KB(k) (1ull << (k))
#define NGF_KEYMASK (NGF_KB(K_INIT) | NGF_KB(K_CBMASK) | NGF_KB(K_BLEND) | NGF_KB(K_STENREF) | NGF_KB(K_CBCTL) | NGF_KB(K_DSCTL) | NGF_KB(K_STENOP) | NGF_KB(K_DCLEAR) | NGF_KB(K_SCLEAR) | \
    NGF_KB(K_RT) | NGF_KB(K_DRT) | NGF_KB(K_PRIM) | NGF_KB(K_PSINPUT) | NGF_KB(K_PS) | NGF_KB(K_VS) | NGF_KB(K_STAGES) | NGF_KB(K_DBRC) | NGF_KB(K_CLIP) | NGF_KB(K_PRIMSETUP) | \
    NGF_KB(K_DBOUNDS) | NGF_KB(K_POCLAMP) | NGF_KB(K_POZFMT) | NGF_KB(K_POFFSET) | NGF_KB(K_AAMASK))
typedef struct { u32 va; u8 kind; const char *name; } NgfEnt;
static const NgfEnt g_ngf_ent[NGF_NENT] = {
    {0xe0f0, K_INIT, "init"}, {0xe240, K_CE_DUMP, "dumpConstRam"}, {0xe3a0, K_CE_WRITE, "writeConstRam"},
    {0x107b0, K_CBMASK, "setCbTargetMask"}, {0x10870, K_BLEND, "setBlendControl"}, {0x108e0, K_BLENDCOL, "setBlendColor"},
    {0x10970, K_STENREF, "setStencilRefMask"}, {0x10b00, K_CBCTL, "setCbControl"}, {0x10b80, K_DSCTL, "setDepthStencilControl"},
    {0x10be0, K_STENOP, "setStencilOpControl"}, {0x10d70, K_DCLEAR, "setDepthClearValue"}, {0x10dd0, K_SCLEAR, "setStencilClearValue"},
    {0x11120, K_RT, "setRenderTarget"}, {0x11210, K_DRT, "setDepthRenderTarget"}, {0x11560, K_WRITEDATA, "writeData"},
    {0x118a0, K_PRIM, "setPrimitiveType"}, {0x11900, K_BASEIDX, "setBaseIndex"}, {0x11a80, K_DRAW_AUTO, "drawIndexAuto"},
    {0x11c30, K_DRAW_IDX, "drawIndex"}, {0x11cf0, K_DRAW_OFF, "drawIndexOffset"}, {0x128d0, K_PSINPUT, "setPsInputUsage"},
    {0x12ba0, K_IDXSIZE, "setIndexSize"}, {0x12c20, K_IDXBASE, "setIndexBase"}, {0x12c80, K_IDXBUFSZ, "setIndexBufferSize"},
    {0x12cd0, K_NINST, "setNumInstances"}, {0x12d20, K_PS, "setPsShader"}, {0x12de0, K_PS, "updatePsShader"},
    {0x12e40, K_VS, "setVsShader"}, {0x12f20, K_VS, "updateVsShader"}, {0x13390, K_VGTPARAM, "setVgtMultiParam"},
    {0x13a60, K_STAGES, "setVgtShaderStagesEn"}, {0x13af0, K_EMBED, "allocEmbeddedData"}, {0x13bd0, K_UD_V, "setVsharpInUserData"},
    {0x13d20, K_UD_S, "setSsharpInUserData"}, {0x13dc0, K_UD_PTR, "setPointerInUserData"}, {0x13e50, K_UD_DW, "setUserData"},
    {0x13ed0, K_UD_REGION, "setUserDataRegion"}, {0x14010, K_VIEWPORT, "setViewport"}, {0x14100, K_VPSCISSOR, "setViewportScissor"},
    {0x141c0, K_SCRSCISSOR, "setScreenScissor"}, {0x143b0, K_VTE, "setViewportTransformControl"}, {0x14410, K_DBRC, "setDbRenderControl"},
    {0x14560, K_CLIP, "setClipControl"}, {0x14830, K_PRIMSETUP, "setPrimitiveSetup"}, {0x15330, K_EOP, "writeAtEndOfPipe"},
    {0x15570, K_WAIT, "waitOnAddress"}, {0x15da0, K_EOS, "writeAtEndOfShader"}, {0x25220, K_FETCHGEN, "generateFetchShader"},
    {0x10d00, K_DBOUNDS, "setDepthBounds"}, {0x149d0, K_POCLAMP, "setPolygonOffsetClamp"}, {0x14a30, K_POZFMT, "setPolygonOffsetZFormat"}, {0x14aa0, K_POFFSET, "setPolygonOffset"},
    {0x13270, K_CS, "setCsShader"}, {0x12520, K_DISPATCH, "dispatch"}, {0x11720, K_DMA, "dmaData"},
    {0x13200, K_LS, "setLsShader"}, {0x13000, K_HS, "setHsShader"},
    {0x12f90, K_ES, "setEsShader"}, {0x13400, K_GS, "setGsShader"}, {0x130e0, K_GSMODE, "setGsMode"}, {0x134c0, K_ESGSIS, "setEsGsRingItemSize"}, {0x13520, K_GSVSIS, "setGsVsRingItemSizes"},   /* w60_214: ES / GS rsi = the stage register struct (as LS / HS) */   /* w60_186: rsi = the stage register struct; LS edx = shader modifier; HS rdx = the LS / HS config (dword or pointer to it) */   /* C5 compute: rsi = the CS register struct / esi, edx, ecx = groups x, y, z */
    {0x13640, K_FULLBAR, "fullBarrier"},
    {0x12860, K_ARGC, "setInstanceStepRate"}, {0x14c70, K_ARGC, "setAaConfig"}, {0x10c40, K_ARGC, "setDbEqaa"}, {0x14b80, K_ARGC, "setScModeControl"}, {0x11350, K_AAMASK, "setAaSampleMask"}, {0x10e30, K_ARGC, "setHardwareScreenOffset"}, {0x14710, K_ARGC, "setCliprectRule"}, {0x10150, K_ARGC, "setContextRegRaw"}, {0x13980, K_ARGC, "setStreamoutBuffer"}, {0x13a00, K_ARGC, "setStreamoutConfig"}, {0x14890, K_ARGC, "setLineWidth"}, {0x15030, K_ARGC, "clearPredication"},
    /* w50 stage 0 (12 Dec 2026): the 16 command-writing library entries that were in no NGF table (NGF_ENTRY_MAP census classes CACHE, CB_BOOKKEEP,
       CE_SYNC, CTX_HELPER, DMA, STATE, STREAMOUT, SYNC, VIEWPORT): count-only like the 12 above, installed only with --ngf-argcount / --ngf-lib-measure */
    {0x13840, K_ARGC, "surfaceSync"}, {0x15980, K_ARGC, "flushCachesOrDbMeta"}, {0xe460, K_ARGC, "insertNop"}, {0x15e40, K_ARGC, "padNop"},
    {0x15f20, K_ARGC, "insertNop256"}, {0xe150, K_ARGC, "incrementCeCounter"}, {0xe1f0, K_ARGC, "waitOnDeCounterDiff"}, {0x15c50, K_ARGC, "waitOnCeCounter"},
    {0x15ca0, K_ARGC, "incrementDeCounter"}, {0x10050, K_ARGC, "initDefaultHardwareState"}, {0x11810, K_ARGC, "dmaDataToFixedRegister"}, {0x14de0, K_ARGC, "setAaSampleLocations"},
    {0x157c0, K_ARGC, "streamoutBufferUpdate"}, {0x137d0, K_ARGC, "writeEvent"}, {0x15ec0, K_ARGC, "insertWaitFlipDone"}, {0x10eb0, K_ARGC, "setGuardBand"},   /* w46_m9_18: the last NGF_NARGC entries, installed only with --ngf-argcount */   /* w46 S2: installed only with --ngf-sync-log */
};

/* flags: b0 held back (chunk nearly full), b1 attached to the NEW chunk, b2 to the old one, b3 VS last set by updateVsShader, b4 PS by updatePsShader */
typedef struct { u64 idxaddr, vs, ps, rt0, depth, cb, cc, rf; u32 count, offset, ninst, ibsz, flags, ord, cen, nrf; u8 kind, prim; u16 pad;
    u32 sp, xi; u64 sv[2];   /* xi (C5, --ngf-c5-frame): the draw's execution record (index + 1, 0 none) */   /* C4c-2 (--ngf-shape-pipes): the shaped pipeline (index + 1, 0 none) and the VS / PS shape vectors it was chosen by */
#if NGF_PM4_COMPARE
    u64 xc;   /* C4b dev: this draw's descriptor-word entry (ngf_compare.c), 0 = none */
#endif
} NgfDraw;   /* cc / cen (C4a-3, --ngf-desc): the CE chunk of this thread's last dump and the dumps recorded in it before this draw */   /* kind: 0 drawIndexOffset, 1 drawIndex, 2 drawIndexAuto */
typedef struct { u8 st, j; u16 pad; u32 type, dw, w[8]; } NgfShCh;   /* C4c-2: a binding whose shape changed at submit (stage, binding index, final words) */
typedef struct { u32 reg, kind; u64 v0, v1; } NgfUd;   /* kind: 1 dword, 2 pointer, 3 V#, 4 S#, 5 region (v0 = data pointer, v1 = dword count) */
typedef struct { u32 calls, nslots, lost, sgm; NgfUd slot[NGF_UD_SLOTS]; u32 sg[16]; } NgfStageUd;   /* C4a (--ngf-desc): sg = the stage's 16 user SGPRs as the user-data calls wrote them (program order), sgm = bit r set when sg[r] was written (sgm reuses the old pad) */
/* R1-a (R1-d: the only representation; NGF_R1_TYPED_STATE.md): typed NATIVE render state, decoded at the API call. UDR enums, booleans and
   floats only; no register words. Every field is 0 for "never set", matching the old zero words. bad / badv: a value NGF does
   not support, kept ONLY for the unsupported-state report (the draw is not made). */
#include "../renderer/udr_ir.h"
enum { NGF_DOP_DCLEAR = 1, NGF_DOP_SCLEAR = 2, NGF_DOP_DCOPY = 4, NGF_DOP_SCOPY = 8, NGF_DOP_RESUM = 16 };   /* explicit depth operations */
enum { NGF_DK_NONE = 0, NGF_DK_D16 = 1, NGF_DK_BAD = 2, NGF_DK_D32S8 = 3 };   /* depth target format kind */
typedef struct {
    u8 bl_en[8], bl_sc[8], bl_dc[8], bl_oc[8], bl_sa[8], bl_da[8], bl_oa[8], bl_bad[8], wmask[8];   /* blend per RT (UDR_BF / UDR_BO); bad 1 src colour 2 src alpha 3 dst colour 4 dst alpha 5 colour op 6 alpha op */
    u32 bl_badv[8];
    u8 cb_mode, cb_bad, topo, topo_strip, topo_ok, z_test, z_write, z_cmp, z_bounds, st_en, st_back, st_badf, st_cmp[2], st_fail[2], st_zfail[2], st_pass[2],
       st_rmask, st_wmask, dop, sclear, cull_front, cull_back, front_cw, poly_bad, po_front, po_back, provoking_last, clip_01, zclip_off, stages_bad, d_kind, d_stencil;
    u32 cb_badv, topo_badv, st_badv, dclear, poly_badv, stages_badv, d_zv, d_sv;   /* cb_mode 0 off 1 normal 2 unsupported; cb_bad 1 mode 2 raster op; dclear = float bits */
} NgfTs;
static const u8 g_ngf_bf[21] = {UDR_BF_ZERO, UDR_BF_ONE, UDR_BF_SRC_COLOR, UDR_BF_INV_SRC_COLOR, UDR_BF_SRC_ALPHA, UDR_BF_INV_SRC_ALPHA, UDR_BF_DST_ALPHA,
    UDR_BF_INV_DST_ALPHA, UDR_BF_DST_COLOR, UDR_BF_INV_DST_COLOR, UDR_BF_SRC_ALPHA_SAT, 0xFF, 0xFF, UDR_BF_CONST_COLOR, UDR_BF_INV_CONST_COLOR,
    0xFF, 0xFF, 0xFF, 0xFF, UDR_BF_CONST_ALPHA, UDR_BF_INV_CONST_ALPHA};
static const u8 g_ngf_so[10] = {UDR_SO_KEEP, UDR_SO_ZERO, 0xFF, UDR_SO_REPLACE, UDR_SO_REPLACE, UDR_SO_INC_CLAMP, UDR_SO_DEC_CLAMP, UDR_SO_INVERT, UDR_SO_INC_WRAP, UDR_SO_DEC_WRAP};
static const u8 g_ngf_bo[5] = {UDR_BO_ADD, UDR_BO_SUB, UDR_BO_MIN, UDR_BO_MAX, UDR_BO_REV_SUB};
static u8 ngf_ty_bf(u32 v) { return v < 21 ? g_ngf_bf[v] : 0xFF; }
static void ngf_ty_blend(NgfTs *t, u32 rt, u32 b) {   /* setBlendControl(rt, control) */
    u32 en = (b >> 30) & 1, sep = (b >> 29) & 1, cs = b & 0x1F, cd = (b >> 8) & 0x1F, cfn = (b >> 5) & 7, as = sep ? (b >> 16) & 0x1F : cs, ad = sep ? (b >> 24) & 0x1F : cd, afn = sep ? (b >> 21) & 7 : cfn;
    t->bl_en[rt] = (u8)en; t->bl_bad[rt] = 0; t->bl_badv[rt] = 0; t->bl_sc[rt] = t->bl_dc[rt] = t->bl_sa[rt] = t->bl_da[rt] = t->bl_oc[rt] = t->bl_oa[rt] = 0;
    if (!en) return;
    u8 a = ngf_ty_bf(cs), c = ngf_ty_bf(as), d = ngf_ty_bf(cd), e = ngf_ty_bf(ad);
    if (a == 0xFF) { t->bl_bad[rt] = 1; t->bl_badv[rt] = cs; } else if (c == 0xFF) { t->bl_bad[rt] = 2; t->bl_badv[rt] = as; }
    else if (d == 0xFF) { t->bl_bad[rt] = 3; t->bl_badv[rt] = cd; } else if (e == 0xFF) { t->bl_bad[rt] = 4; t->bl_badv[rt] = ad; }
    else if (cfn > 4) { t->bl_bad[rt] = 5; t->bl_badv[rt] = cfn; } else if (afn > 4) { t->bl_bad[rt] = 6; t->bl_badv[rt] = afn; }
    if (t->bl_bad[rt]) return;
    t->bl_sc[rt] = a; t->bl_sa[rt] = c; t->bl_dc[rt] = d; t->bl_da[rt] = e; t->bl_oc[rt] = g_ngf_bo[cfn]; t->bl_oa[rt] = g_ngf_bo[afn];
}
static void ngf_ty_cbctl(NgfTs *t, u32 mode, u32 rop) {   /* setCbControl(mode, raster op) */
    t->cb_mode = (u8)(mode >= 2 ? 2 : mode); t->cb_bad = 0; t->cb_badv = 0;
    if (mode >= 2) { t->cb_bad = 1; t->cb_badv = mode; } else if (mode == 1 && rop && rop != 0xCC) { t->cb_bad = 2; t->cb_badv = rop; }
}
static void ngf_ty_dsctl(NgfTs *t, u32 dc) {   /* setDepthStencilControl */
    t->st_en = dc & 1; t->z_test = (dc >> 1) & 1; t->z_write = (dc >> 2) & 1; t->z_bounds = (dc >> 3) & 1; t->z_cmp = (dc >> 4) & 7;   /* UDR_CMP_* order */
    t->st_back = (dc >> 7) & 1; t->st_cmp[0] = (dc >> 8) & 7; t->st_cmp[1] = (dc >> 20) & 7;
}
static void ngf_ty_stenop(NgfTs *t, u32 v) {   /* setStencilOpControl */
    t->st_badf = 0; t->st_badv = v;
    for (int f = 0; f < 2; f++) { u32 o = f ? 12 : 0, fl = (v >> o) & 15, zp = (v >> (o + 4)) & 15, zf = (v >> (o + 8)) & 15;
        u8 a = fl < 10 ? g_ngf_so[fl] : 0xFF, b = zf < 10 ? g_ngf_so[zf] : 0xFF, c = zp < 10 ? g_ngf_so[zp] : 0xFF;
        if (a == 0xFF || b == 0xFF || c == 0xFF) t->st_badf |= (u8)(1 << f);
        t->st_fail[f] = a == 0xFF ? UDR_SO_KEEP : a; t->st_zfail[f] = b == 0xFF ? UDR_SO_KEEP : b; t->st_pass[f] = c == 0xFF ? UDR_SO_KEEP : c; }
    if (!t->st_badf) t->st_badv = 0;
}
static void ngf_ty_su(NgfTs *t, u32 su) {   /* setPrimitiveSetup */
    t->cull_front = su & 1; t->cull_back = (su >> 1) & 1; t->front_cw = (su >> 2) & 1; t->poly_bad = (su & (3u << 3)) != 0; t->poly_badv = su & (3u << 3);
    t->po_front = (su >> 11) & 1; t->po_back = (su >> 12) & 1; t->provoking_last = (su >> 19) & 1;
}
static void ngf_ty_prim(NgfTs *t, u32 prim) {   /* setPrimitiveType */
    u8 tp = 0, st = 0, ok = 1;
    switch (prim) { case 1: tp = UDR_TOPO_POINTS; break; case 2: tp = UDR_TOPO_LINES; break; case 3: tp = UDR_TOPO_LINESTRIP; st = 1; break; case 4: tp = UDR_TOPO_TRIANGLES; break;
                    case 5: tp = UDR_TOPO_TRIFAN; st = 1; break; case 6: tp = UDR_TOPO_TRISTRIP; st = 1; break; case 19: tp = UDR_TOPO_TRIANGLES; if (g_ngf_c5_quad) ok = 2; break; default: ok = 0; }   /* w60_162: ok 2 = a quad list (--ngf-c5-quad) */
    t->topo = tp; t->topo_strip = st; t->topo_ok = ok; t->topo_badv = ok ? 0 : prim;
}
static void ngf_ty_drt(NgfTs *t, const u32 *rt) {   /* setDepthRenderTarget: the target's format kind and stencil presence */
    u32 z = rt ? rt[0] : 0, sv = rt ? rt[1] : 0; t->d_kind = (u8)(z & 3); t->d_stencil = sv & 1; t->d_zv = t->d_kind == NGF_DK_BAD ? z : 0; t->d_sv = t->d_kind == NGF_DK_NONE && t->d_stencil ? sv : 0;
}
static int ngf_ts_ne(const NgfTs *a, const NgfTs *b) { const u32 *x = (const u32 *)a, *y = (const u32 *)b; u32 d = 0; for (u32 i = 0; i < sizeof(NgfTs) / 4; i++) d |= x[i] ^ y[i]; return d != 0; }
/* R1-b (R1-d: the only representation): typed native SHADER-STAGE state, decoded in the set*Shader / PS-input / polygon-offset handlers. Only what the
   translation and the pipeline use: VGPR counts, vertex-shader input components, user-data counts, the PS interpolant set
   (NGF_PSI_* bits), the PS depth mode (Z order, depth export, kill), per PS input its vertex-output slot and flags, the
   polygon-offset depth format. No register words. */
enum { NGF_PSI_PERSP_SAMPLE = 1, NGF_PSI_PERSP_CENTER = 2, NGF_PSI_PERSP_CENTROID = 4, NGF_PSI_PERSP_PULL = 8, NGF_PSI_LINEAR_SAMPLE = 16,
       NGF_PSI_LINEAR_CENTER = 32, NGF_PSI_LINEAR_CENTROID = 64, NGF_PSI_LINE_STIPPLE = 128, NGF_PSI_POS_X = 256, NGF_PSI_POS_Y = 512,
       NGF_PSI_POS_Z = 1024, NGF_PSI_POS_W = 2048, NGF_PSI_FRONT_FACE = 4096, NGF_PSI_ANCILLARY = 8192, NGF_PSI_SAMPLE_COVERAGE = 16384,
       NGF_PSI_POS_FIXED = 32768 };
enum { NGF_PIF_FLAT = 1, NGF_PIF_DEFAULT = 2 };   /* PS input flags; bits 2-3: which default (0 0001 / 1 0001 1 / 2 1110 / 3 1111 as xyzw) */
enum { NGF_PZ_NONE = 0, NGF_PZ_D16 = 1, NGF_PZ_D32F = 2, NGF_PZ_BAD = 3 };   /* polygon-offset depth format */
typedef struct {
    u8 vs_ok, ps_ok, vs_vcc, vs_nuser, ps_nuser, ps_zorder, ps_zexp, ps_kill;   /* zorder: 0 late, 1 early then late, 2 re-Z, 3 early (re-Z) */
    u16 vs_nvgpr, ps_nvgpr, ps_interp, psin_n;
    u8 po_zk, po_zset, ps_qmask, ps_cbsl; u32 po_zbadv, pad2, pad3;   /* ps_qmask (w50 S1, --ngf-aamask): 4-bit per-quad pixel mask, 0 = every pixel */   /* po_zbadv: an unsupported format value, for the report only */
    u8 psin_loc[32], psin_fl[32];
} NgfSh;
_Static_assert(sizeof(NgfSh) % 8 == 0, "NgfSh size");
static volatile u32 g_ngf_psin_extra, g_ngf_psena_extra;   /* R1 report: PS input / interpolant bits no typed field takes (the translator ignores them too) */
static void ngf_ty_vs(NgfSh *h, const u32 *r) {
    if (!r) { h->vs_ok = 0; h->vs_nvgpr = 0; h->vs_vcc = 0; h->vs_nuser = 0; return; }
    h->vs_ok = 1; h->vs_nvgpr = (u16)(((r[2] & 0x3F) + 1) * 4); h->vs_vcc = (u8)((r[2] >> 24) & 3); h->vs_nuser = (u8)((r[3] >> 1) & 0x1F);
}
static void ngf_ty_ps(NgfSh *h, const u32 *r) {
    if (!r) { h->ps_ok = 0; h->ps_nvgpr = 0; h->ps_nuser = 0; h->ps_interp = 0; h->ps_zorder = h->ps_zexp = h->ps_kill = h->ps_cbsl = 0; return; }
    h->ps_ok = 1; h->ps_nvgpr = (u16)(((r[2] & 0x3F) + 1) * 4); h->ps_nuser = (u8)((r[3] >> 1) & 0x1F); h->ps_interp = (u16)(r[6] & 0xFFFF);
    if (r[6] >> 16) __atomic_or_fetch(&g_ngf_psena_extra, r[6] >> 16, __ATOMIC_RELAXED);
    h->ps_zorder = (u8)((r[10] >> 4) & 3); h->ps_zexp = (u8)(r[10] & 1); h->ps_kill = (u8)((r[10] >> 6) & 1);
    { u32 m = 0; for (u32 s_ = 0; s_ < 8; s_++) if ((r[11] >> (4 * s_)) & 0xF) m |= 1u << s_; h->ps_cbsl = (u8)((m & (m + 1)) ? m : 0); }   /* n635: CB_SHADER_MASK, kept only when it has a hole */
}
static void ngf_ty_psin(NgfSh *h, const u32 *t, u32 n) {
    if (!t) n = 0; h->psin_n = (u16)n; u32 ex = 0;
    for (u32 i = 0; i < 32; i++) { u32 c = i < n ? t[i] : 0;
        h->psin_loc[i] = (u8)(c & 0x1F); h->psin_fl[i] = (u8)(((c >> 10) & 1) | ((c >> 5) & 1) << 1 | ((c >> 8) & 3) << 2);
        ex |= c & ~(0x3Fu | 3u << 8 | 1u << 10); }
    if (ex) __atomic_or_fetch(&g_ngf_psin_extra, ex, __ATOMIC_RELAXED);
}
static int ngf_sh_ne(const NgfSh *a, const NgfSh *b) { const u32 *x = (const u32 *)a, *y = (const u32 *)b; u32 d = 0; for (u32 i = 0; i < sizeof(NgfSh) / 4; i++) d |= x[i] ^ y[i]; return d != 0; }
#define NGF_NSH_MEMO 64
/* C5 T7: typed dynamic state. Vulkan has ONE stencil reference for the compare and for REPLACE; the game's StencilControl has a test
   value and an op value. They are kept apart here; the executor uses st_ref and counts draws where REPLACE is used with a
   different op value (not exactly representable; reported, never hidden). set: b0 blend constants given, b1 stencil values given. */
typedef struct { float blend_const[4]; u8 st_ref, st_opval, set, pad; } NgfDyn;
/* C5 compute (w60_122): typed NATIVE compute-stage state, decoded ONCE at setCsShader from the struct the call hands over (the same
   struct our import shim e5_gpu.c gn_set_cs reads: dwords 0 / 1 code address >> 8, 2 / 3 the program resource words, 4-6 threads per
   group). Only native values are kept: code address, VGPR count, user SGPR count, LDS dwords, thread-id components, work-group-id
   components, thread-group-size SGPR, scratch use, local size. No register word survives the call. */
typedef struct { u64 code; u32 ok, nvgpr, nuser, lds_dw, tidig, tgid, tgsize, scratch, threads[3]; } NgfCs;
static void ngf_ty_cs(NgfCs *k, const u32 *r) {
    if (!r) { mem_fill(k, 0, sizeof *k); return; }
    k->code = ((u64)r[0] | ((u64)(r[1] & 0xff) << 32)) << 8; k->ok = 1;
    k->nvgpr = ((r[2] & 0x3F) + 1) * 4; k->nuser = (r[3] >> 1) & 0x1F; k->scratch = r[3] & 1; k->tgid = (r[3] >> 7) & 7; k->tgsize = (r[3] >> 10) & 1;
    k->tidig = (r[3] >> 11) & 3; k->lds_dw = ((r[3] >> 15) & 0x1FF) * 128;
    for (int i = 0; i < 3; i++) k->threads[i] = r[4 + i] & 0xFFFF;
}
typedef struct {   /* typed API state; reset by init */
    u64 begin, touch;
    u64 vs, ps, rt[8], depth;
    u32 rtfmt[8];   /* w60_135 C5: colour-target format from setRenderTarget (CB INFO word -> UdrFormat; key block A; set only under --ngf-c5-frame) */
    u64 idx_base, psin_ptr;
    u32 idx_size, idx_cache, idx_bufsize, base_index, ninst;
    u32 vp_set, vp_minz, vp_maxz, vp_scale[3], vp_off[3];   /* viewport 0, float bit patterns */
    u32 vpsc[4], scr[4];
    NgfDyn dyn;   /* C5 T7: typed DYNAMIC state (blend constants, stencil reference / op value); applied per draw, never part of a pipeline key */
    u32 dtw, dth, dtm;    /* w46_mc5: dtm = depth tile-mode index (setDepthRenderTarget, --ngf-c5-twinsync pairing only); w60_180 C5: depth-target size from setDepthRenderTarget (depth-size tile counts x 8, typed at the API); not in any key */
    u32 rtw[8], rth[8];   /* w60_130 C5: render-target size from setRenderTarget (pitch x slice / pitch, as the CB block words of the argument); not in any key */
    NgfCs cs;     /* C5 compute: typed compute-stage state (setCsShader); not part of any graphics pipeline key */
    u32 vte, vgt_group, vgt_flag;   /* API values recorded as given; no reader and not part of any pipeline key (outside the key blocks) */
    NgfTs ts;   /* R1-a: typed render state; key block B */
    NgfSh sh;   /* R1-b: typed shader-stage state; key block C */
    struct { u64 ls, hs; u32 stages, ls_lds, ls_nvgpr, hs_nvgpr, ls_nuser, hs_nuser, domain, part, topo, ppt, icp, ocp, oclds, maxl, minl, cfg_ok, cfg_raw; } tess;   /* w60_186 (--ngf-c5-tess): typed at the API (not in any key yet) */
    struct { u64 es, gs; u32 es_nvgpr, es_nuser, gs_nvgpr, gs_nuser, oprim, ninst, mode, esgs, gsvs[5], so, so_size, so_stride, so_off; } gsn;   /* n453 (switch 0x873): stream-out buffer 0 - size / stride (setStreamoutBuffer) and start offset (streamoutBufferUpdate), in dwords */   /* audit w11: so = VGT_STRMOUT_CONFIG (GS stage registers dword 4) */   /* w60_214 (--ngf-gs): typed at the API (not in any key); gsvs = setGsVsRingItemSizes arguments (log only) */
    NgfStageUd ud[NGF_NSTAGE];
    u64 ce_wr_n, ce_wr_b, ce_dump_n, ce_dump_b, emb_n, emb_b;
    NgfDraw pend[NGF_PEND]; u32 npend, pad2;   /* draws recorded while the chunk was nearly full: their chunk is known at the next call */
    u32 ord; u8 vs_upd, ps_upd; u16 pad3;   /* per-cb draw ordinal; VS / PS last set by an update* entry */
    u64 cur_key; u32 cur_list, pad;   /* the draw list the last draw went to (cache; valid while list->key == cur_key) */
    /* C3 iteration 2: depth bounds (0x10d00: min = xmm0, max = xmm1), polygon offset (0x14aa0: front scale = xmm0, offset = xmm1; 0x149d0: clamp = xmm0; 0x14a30: depth format index esi), float bit patterns */
    u32 db_min, db_max, db_set, po_scale, po_off, po_clamp, po_set;   /* key block D (the polygon-offset depth format is typed: sh.po_zk / po_zset) */
    u32 gen;   /* bumped by every entry in NGF_KEYMASK (and by init, which clears all) */
    u64 aamask; u32 aamask_set, aapad;   /* w50 S1: the game's sample mask (4 x 16 bits: pixels X0Y0, X1Y0, X0Y1, X1Y1 of each quad); aamask_set 0 = all pixels */
    struct { u32 valid, gen_seen, kind_seen, epoch, cls, pidx1, imp, slot; int fetch_reg; u64 fa_seen; u32 n; u32 vp, pp; u64 fh; u64 pg_va, pg_pa; u32 pg_vs, pg_ps, pg_ep; } nsh;   /* pg_*: N53 last VS / PS address -> program slot of this flip */   /* vp / pp / fh: N50 cross-flip cache validation */   /* ngf_shader.c: this cb's last pipeline-key result */
    /* N43 iteration 4: results of earlier full evaluations in this flip, by a hash of the key-field snapshot (+ draw kind + flip):
       a command buffer cycles through a few states, so a real state change usually returns to one already evaluated */
    struct { u64 h, fa; u32 ep, cls, pidx1, imp; int slot, fetch_reg; } nsh_memo[NGF_NSH_MEMO];
    u32 kdirty, kc_force; u64 bh[4];   /* kc_force: N69 the next cached answer of this cb is self-checked (--ngf-keycheck) */   /* N66: key blocks changed since their hash was taken (bit b = block A B C D); the hashes (ngf_shader.c) */
} NgfSt;
/* w60_186 (--ngf-c5-tess): census of the draws with extra shader stages, by their typed tessellation state (log only) */
enum { NGF_TC_N = 64, NGF_TP_N = 1024 };
typedef struct { u32 stages, domain, part, topo, ppt, icp, ocp, oclds, ls_lds, cfg_ok; u64 n; } NgfTc;
static NgfTc g_ngf_tc[NGF_TC_N]; static u32 g_ngf_ntc; static u64 g_ngf_tc_over, g_ngf_tsets[NGF_TP_N], g_ngf_tset3[NGF_TP_N][3]; static u32 g_ngf_tcb[NGF_TP_N][2][8], g_ngf_tcbok[NGF_TP_N];   /* w60_189: the tess constant buffer (V# in user SGPRs 8-11) of the HS (stage 5) and the domain VS (stage 2) */ static u32 g_ngf_ntsets; static volatile u32 g_ngf_tc_lk;
enum { NGF_HR_N = 12 }; typedef struct { u64 hs, dx, cx, r8; u32 hr[10], dxw[4], cxw[4], dxok, cxok; } NgfHr; static NgfHr g_ngf_hr[NGF_HR_N]; static u32 g_ngf_nhr;   /* w60_187: raw setHsShader arguments (decode check) */
static void ngf_hs_raw(u64 hs, const u32 *r, u64 dx, u64 cx, u64 r8) { feas_lock(&g_ngf_tc_lk); u32 i = 0; for (; i < g_ngf_nhr; i++) if (g_ngf_hr[i].hs == hs) break;
    if (i == g_ngf_nhr && g_ngf_nhr < NGF_HR_N) { NgfHr *h = &g_ngf_hr[g_ngf_nhr++]; h->hs = hs; h->dx = dx; h->cx = cx; h->r8 = r8; if (r && mem_ok((u64)r, 40)) for (int k = 0; k < 10; k++) h->hr[k] = r[k];
        { u64 sb_, sl_; __asm__ volatile("movq %%gs:0x08, %0" : "=r"(sb_)); __asm__ volatile("movq %%gs:0x10, %0" : "=r"(sl_)); h->dxok = (dx >= sl_ && dx + 16 <= sb_) || (dx > 0x10000 && mem_ok(dx, 16)); } if (h->dxok) for (int k = 0; k < 4; k++) h->dxw[k] = ((const u32 *)dx)[k]; h->cxok = cx > 0x10000 && mem_ok(cx, 16); if (h->cxok) for (int k = 0; k < 4; k++) h->cxw[k] = ((const u32 *)cx)[k]; }
    feas_unlock(&g_ngf_tc_lk); }
static void ngf_tess_census(const NgfSt *s) {
    NgfTc k = {s->tess.stages, s->tess.domain, s->tess.part, s->tess.topo, s->tess.ppt, s->tess.icp, s->tess.ocp, s->tess.oclds, s->tess.ls_lds, s->tess.cfg_ok, 0};
    if (s->tess.stages != 0x45) { NgfTc z = {s->tess.stages, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}; k = z; }   /* not LS + HS + VS: only the stage set */
    feas_lock(&g_ngf_tc_lk); u32 i = 0;
    for (; i < g_ngf_ntc; i++) { const NgfTc *c = &g_ngf_tc[i]; if (c->stages == k.stages && c->domain == k.domain && c->part == k.part && c->topo == k.topo && c->ppt == k.ppt && c->icp == k.icp && c->ocp == k.ocp && c->oclds == k.oclds && c->ls_lds == k.ls_lds && c->cfg_ok == k.cfg_ok) break; }
    if (i == g_ngf_ntc) { if (g_ngf_ntc < NGF_TC_N) g_ngf_tc[g_ngf_ntc++] = k; else { g_ngf_tc_over++; i = NGF_TC_N; } }
    if (i < NGF_TC_N) g_ngf_tc[i].n++;
    if (s->tess.stages == 0x45 && s->tess.hs) { u64 pr = s->tess.ls ^ (s->tess.hs << 1) ^ (s->vs << 2); u32 j = 0; for (; j < g_ngf_ntsets; j++) if (g_ngf_tsets[j] == pr) break; if (j == g_ngf_ntsets && g_ngf_ntsets < NGF_TP_N) { g_ngf_tset3[g_ngf_ntsets][0] = s->tess.ls; g_ngf_tset3[g_ngf_ntsets][1] = s->tess.hs; g_ngf_tset3[g_ngf_ntsets][2] = s->vs; for (int q = 0; q < 2; q++) { const NgfStageUd *u = &s->ud[q ? 2 : 5]; u64 a = (u64)u->sg[8] | ((u64)(u->sg[9] & 0xFFFF) << 32); if (a && mem_ok(a, 32)) { for (int k = 0; k < 8; k++) g_ngf_tcb[g_ngf_ntsets][q][k] = ((const u32 *)a)[k]; g_ngf_tcbok[g_ngf_ntsets] |= 1u << q; } } g_ngf_tsets[g_ngf_ntsets++] = pr; } }
    feas_unlock(&g_ngf_tc_lk);
}
static void ngf_tess_dump_code(u64 a, const char *kind) {   /* w60_188: a program's code up to s_endpgm + 256 bytes (offline LDS / TF-store analysis; local run folder only) */
    if (!a || !mem_ok(a, 4)) return; u32 n = 0; const u32 *w = (const u32 *)a;
    for (; n < 16384 && mem_ok(a + (u64)n * 4, 4); n++) if (w[n] == 0xBF810000u) break;
    if (n == 16384) return; u32 bytes = (n + 1) * 4 + 256; if (!mem_ok(a, bytes)) bytes = (n + 1) * 4;
    char p[600], d[24]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_tess_"); sb_s(&sb, kind); sb_s(&sb, "_"); fmt_hex(d, a); sb_s(&sb, d); sb_s(&sb, ".bin");
    void *f = plat_open_write(p); if (!f) return; plat_write_bin(f, (const void *)a, bytes); plat_close(f);
}
static void ngf_tess_report(void) {
    if (!g_ngf_c5_tess) return;
    for (u32 i = 0; i < g_ngf_ntsets; i++) { say("      tess set "); say_dec((i64)i); say(": LS "); say_hex(g_ngf_tset3[i][0]); say(" HS "); say_hex(g_ngf_tset3[i][1]); say(" DS(VS) "); say_hex(g_ngf_tset3[i][2]); for (int q = 0; q < 2; q++) { say(q ? " | DS cb" : " | HS cb"); if (g_ngf_tcbok[i] >> q & 1) for (int k = 0; k < 8; k++) { say(" "); say_dec((i64)g_ngf_tcb[i][q][k]); } else say(" -"); } say("\n");
        ngf_tess_dump_code(g_ngf_tset3[i][0], "ls"); ngf_tess_dump_code(g_ngf_tset3[i][1], "hs"); ngf_tess_dump_code(g_ngf_tset3[i][2], "ds"); }
    say("    --ngf-c5-tess census (draws with extra shader stages, not made): distinct LS / HS / domain-VS sets "); say_dec((i64)g_ngf_ntsets); say(", configurations "); say_dec((i64)g_ngf_ntc); say(", over the table "); say_dec((i64)g_ngf_tc_over); say("\n");
    for (u32 i = 0; i < g_ngf_ntc; i++) { const NgfTc *c = &g_ngf_tc[i];
        say("      stages "); say_hex(c->stages); say(" draws "); say_dec((i64)c->n);
        if (c->stages == 0x45) { say(" domain "); say(c->domain == 0 ? "isolines" : c->domain == 1 ? "triangles" : c->domain == 2 ? "quads" : "?"); say(" partitioning "); say_dec((i64)c->part); say(" topology "); say_dec((i64)c->topo);
            say(" patches/group "); say_dec((i64)c->ppt); say(" in CP "); say_dec((i64)c->icp); say(" out CP "); say_dec((i64)c->ocp); say(" off-chip LDS "); say_dec((i64)c->oclds); say(" LS LDS bytes "); say_dec((i64)c->ls_lds); say(c->cfg_ok ? "" : " (config not decoded)"); }
        say("\n"); }
    for (u32 i = 0; i < g_ngf_nhr; i++) { const NgfHr *h = &g_ngf_hr[i]; say("      setHsShader raw: rdx "); say_hex(h->dx); say(" rcx "); say_hex(h->cx); say(" r8 "); say_hex(h->r8); say(" | regs");
        for (int k = 0; k < 10; k++) { say(" "); say_hex(h->hr[k]); } say(" | *rdx"); if (h->dxok) for (int k = 0; k < 4; k++) { say(" "); say_hex(h->dxw[k]); } else say(" -"); say(" | *rcx"); if (h->cxok) for (int k = 0; k < 4; k++) { say(" "); say_hex(h->cxw[k]); } else say(" -"); say("\n"); }
}
/* N43 / R1-d: the pipeline-key fields of NgfSt are four contiguous blocks, each hashed separately (ngf_shader.c, bo[] / bl[] in ngf_shader_draw)
   and marked dirty by the entry handler (KA..KD below). Everything that can change a pipeline key lies in exactly one block:
     A  vs, ps, rt[8], depth                                   (NGF_OFS(vs) .. NGF_OFS(idx_base))   shader code / render-target addresses
     B  ts   (NgfTs, typed render state)                       (sizeof NgfTs, handlers marked through TY)
     C  sh   (NgfSh, typed shader-stage state)                 (sizeof NgfSh, handlers marked through TYD)
     D  db_min .. po_set (depth bounds, polygon-offset values) (NGF_OFS(db_min) .. NGF_OFS(gen))
   Not in a block: draw parameters (idx_*, base_index, ninst), viewport / scissors, user data (ud), the shader pointers psin_ptr, dyn (typed dynamic blend constants / stencil values) / vte / vgt_*,
   the constant-engine counters. The blocks need only be contiguous inside themselves, not adjacent to each other. */
#define NGF_OFS(f) __builtin_offsetof(NgfSt, f)
#define NGF_KB_A (NGF_OFS(idx_base) - NGF_OFS(vs))          /* vs, ps, rt[8], depth, rtfmt[8] */
#define NGF_KB_B ((u32)sizeof(NgfTs))                       /* ts */
#define NGF_KB_C ((u32)sizeof(NgfSh))                       /* sh */
#define NGF_KB_D (NGF_OFS(gen) - NGF_OFS(db_min))           /* db_min, db_max, db_set, po_scale, po_off, po_clamp, po_set */
_Static_assert(sizeof(NgfTs) % 4 == 0 && sizeof(NgfSh) % 4 == 0, "key block sizes");
static volatile u64 g_ngf_key_same;   /* key-setter calls that changed nothing (no generation bump) */
typedef struct { u64 key; NgfSt st; } NgfCb;
/* draw lists, one per command-buffer CHUNK (the buffer the cb object pointed at when the draw was recorded = what is submitted as a DCB) */
typedef struct { u64 key, last_flip; NgfDraw *d; u32 n, committed, over, nextfree; } NgfList;
static u32 g_w47_wbr_opt, g_w47_wbrv_opt, g_w47_wbr, g_w47_wbrv, g_w47_sfhi, g_w47_sfany;   /* w47 WBRENEW options (copied into ngf_mem.c at start-up print) */
static u32 g_w47_twlazy, g_w47_twlv; static volatile u32 g_w47_tlr[16], g_w47_tlrn; static volatile u64 g_w47_tl_conf;   /* w47 TWINLAZY (--ngf-c5-twin-lazy[-verify], dev, OFF) */

static NgfCb *g_ngf_cb; static NgfDraw *g_ngf_draws; static NgfList g_ngf_list[NGF_LIST_MAX]; static volatile u32 g_ngf_dlk, g_ngf_lfree, g_ngf_lhigh;
static volatile u64 g_ngf_mk[NGF_MAP]; static u16 g_ngf_mv[NGF_MAP]; static volatile u64 g_ngf_aged_draws, g_ngf_aged_lists, g_ngf_nolist, g_ngf_list_over, g_ngf_pend_n, g_ngf_pend_new, g_ngf_pend_old, g_ngf_pend_full, g_ngf_kind_n[3]; static volatile u32 g_ngf_ncb, g_ngf_lk;
static volatile u64 g_ngf_key[NGF_HASH]; static u16 g_ngf_val[NGF_HASH];
static volatile u64 g_ngf_calls[NGF_NENT], g_ngf_ticks, g_ngf_flips, g_ngf_draws_total, g_ngf_cbfull, g_ngf_badstage, g_ngf_nodraws, g_ngf_ud_lost;
static volatile u64 g_ngf_fetch_n, g_ngf_fetch_last, g_ngf_fetch_distinct;
static u64 g_ngf_fetch_seen[16];
static int g_ngf_ninst, g_ngf_refused, g_ngf_on;
static u8 g_ngf_inst_ok[NGF_NENT];
/* w46_m9_18 --ngf-argcount (dev diagnostic, default OFF, removed before release): how often each unhandled entry is called and with which integer arguments (the first NGF_ARGC_ROWS distinct
   argument sets, then 'other'). Counts only: nothing is stored in renderer state, nothing is decoded, no behaviour changes. */
static int g_ngf_argc; static volatile u8 g_ngf_argc_lk;
static const u8 g_ngf_argc_na[NGF_NARGC] = {2, 2, 1, 2, 9, 2, 1, 2, 3, 3, 1, 0, 3, 3, 1, 1, 0, 0, 1, 0, 0, 0, 9, 9, 3, 1, 2, 0};   /* integer arguments recorded per entry (9 = one 64-bit argument) */
static struct { u64 calls, other; u32 used; struct { u64 a[3], n; } r[NGF_ARGC_ROWS]; } g_ngf_argc_t[NGF_NARGC];
static void ngf_argc_note(u32 e, u64 x, u64 y, u64 z)
{
    u8 na = g_ngf_argc_na[e]; u64 a[3] = {na == 9 ? x : na >= 1 ? (u32)x : 0, na >= 2 && na != 9 ? (u32)y : 0, na >= 3 && na != 9 ? (u32)z : 0};
    while (__atomic_exchange_n(&g_ngf_argc_lk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    g_ngf_argc_t[e].calls++; u32 i, u = g_ngf_argc_t[e].used;
    for (i = 0; i < u; i++) if (g_ngf_argc_t[e].r[i].a[0] == a[0] && g_ngf_argc_t[e].r[i].a[1] == a[1] && g_ngf_argc_t[e].r[i].a[2] == a[2]) break;
    if (i < u) g_ngf_argc_t[e].r[i].n++;
    else if (u < NGF_ARGC_ROWS) { g_ngf_argc_t[e].r[u].a[0] = a[0]; g_ngf_argc_t[e].r[u].a[1] = a[1]; g_ngf_argc_t[e].r[u].a[2] = a[2]; g_ngf_argc_t[e].r[u].n = 1; g_ngf_argc_t[e].used = u + 1; }
    else g_ngf_argc_t[e].other++;
    __atomic_store_n(&g_ngf_argc_lk, 0, __ATOMIC_RELEASE);
}
static void ngf_argc_report(void)
{
    if (!g_ngf_argc) return;
    say("  w46 ARGCOUNT (--ngf-argcount, dev diagnostic, w46_m9_18): ACTIVE - unhandled entries: calls and distinct integer argument sets (count x arguments). No set-predication / query entry exists in this run's interface table to hook.\n");
    for (u32 e = 0; e < NGF_NARGC; e++) { u32 k = NGF_NENT - NGF_NARGC + e; u8 na = g_ngf_argc_na[e];
        say("    ARGC "); say(g_ngf_ent[k].name); say(g_ngf_inst_ok[k] ? ": calls " : ": NOT INSTALLED, calls "); say_dec((i64)g_ngf_argc_t[e].calls);
        for (u32 i = 0; i < g_ngf_argc_t[e].used && na; i++) { say(" | "); say_dec((i64)g_ngf_argc_t[e].r[i].n); say(" x");
            for (u32 j = 0; j < (na == 9 ? 1u : na); j++) { say(" "); say_hex(g_ngf_argc_t[e].r[i].a[j]); } }
        if (g_ngf_argc_t[e].other) { say(" | other "); say_dec((i64)g_ngf_argc_t[e].other); }
        say("\n"); }
}
typedef struct { volatile u32 n; u64 addr[NGF_SYNC_SEEN], val[NGF_SYNC_SEEN]; } NgfSync;
static NgfSync g_ngf_sync[4]; static volatile u32 g_ngf_sync_lk; static const char *const g_ngf_sync_name[4] = {"writeData", "writeAtEndOfPipe", "waitOnAddress", "writeAtEndOfShader"};

/* w50 stage 0 (--ngf-lib-measure, dev diagnostic, default OFF; Step 5 design s6): how many bytes of command space each library entry
   reserves. Per command-buffer object (rdi: +0 begin, +0x10 cursor) the cursor at an entry minus the cursor at the PREVIOUS entry on the same
   object (same chunk) is that previous entry's size; chunk changes are counted, not sized. Read-only: the object and the stream are only
   read; nothing is decoded, nothing changes. Input to the native command-buffer contract (exact space accounting). */
static int g_ngf_lmeas; static volatile u8 g_lm_lk;
static void nsh_hex16(char *t, u64 v);   /* ngf_shader.c */
static int g_ngf_aamask; static volatile u64 g_ngf_aam_n[4];   /* w50 S1: draws with mask 0 (not recorded) / partial / full; mask calls */
enum { LM_T = 8192, LM_D = 8 };
typedef struct { volatile u64 cb; u64 begin, cur; u32 id, a1; } NgfLmS;
static NgfLmS g_lm_s[LM_T];
static struct { u64 n, other, chunk, neg; u32 nd; struct { i64 d; u64 n; u32 lo, hi; } r[LM_D]; } g_lm_t[NGF_NENT];
static void ngf_lm_note(u64 cb, u32 id, u32 a1) {
    if (!cb || (cb & 7) || !mem_ok(cb, 24)) return;
    u64 begin = ((const u64 *)cb)[0], cur = ((const u64 *)cb)[2];
    u32 h = (u32)((cb >> 4) * 2654435761u) & (LM_T - 1); NgfLmS *st = 0;
    for (u32 k = 0; k < 64 && !st; k++) { NgfLmS *q = &g_lm_s[(h + k) & (LM_T - 1)]; u64 v = __atomic_load_n(&q->cb, __ATOMIC_ACQUIRE);
        if (v == cb) st = q; else if (!v) { u64 z = 0; if (__atomic_compare_exchange_n(&q->cb, &z, cb, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) || z == cb) st = q; } }
    if (!st) return;
    if (st->id) { u32 pid = st->id - 1; i64 d = (i64)(cur - st->cur); u32 pa = st->a1;
        while (__atomic_exchange_n(&g_lm_lk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
        g_lm_t[pid].n++;
        if (begin != st->begin) g_lm_t[pid].chunk++;
        else if (d < 0) g_lm_t[pid].neg++;
        else { u32 r, nd = g_lm_t[pid].nd; for (r = 0; r < nd; r++) if (g_lm_t[pid].r[r].d == d) break;
            if (r < nd) { g_lm_t[pid].r[r].n++; if (pa < g_lm_t[pid].r[r].lo) g_lm_t[pid].r[r].lo = pa; if (pa > g_lm_t[pid].r[r].hi) g_lm_t[pid].r[r].hi = pa; }
            else if (nd < LM_D) { g_lm_t[pid].r[nd].d = d; g_lm_t[pid].r[nd].n = 1; g_lm_t[pid].r[nd].lo = g_lm_t[pid].r[nd].hi = pa; g_lm_t[pid].nd = nd + 1; }
            else g_lm_t[pid].other++; }
        __atomic_store_n(&g_lm_lk, 0, __ATOMIC_RELEASE); }
    st->begin = begin; st->cur = cur; st->id = id + 1; st->a1 = a1;
}
static void ngf_lm_report(void) {
    if (g_ngf_aamask) { say("  w50 AAMASK (--ngf-aamask, dev): sample-mask calls "); say_dec((i64)g_ngf_aam_n[3]); say("; draws with no pixel covered (not recorded) "); say_dec((i64)g_ngf_aam_n[0]);
        say(", with a partial quad mask (pixels outside it demoted in the pixel shader) "); say_dec((i64)g_ngf_aam_n[1]); say(", full mask "); say_dec((i64)g_ngf_aam_n[2]); say("\n"); }
    if (!g_ngf_lmeas) return;
    say("  w50 LIB-MEASURE (--ngf-lib-measure, dev, stage 0): bytes of command space per entry (cursor delta to the next entry on the same object; first-argument range per size)\n");
    for (u32 e = 0; e < NGF_NENT; e++) { if (!g_lm_t[e].n && !g_ngf_inst_ok[e]) continue;
        say("    LM "); say(g_ngf_ent[e].name); say(g_ngf_inst_ok[e] ? "" : " (NOT INSTALLED)"); say(": sized "); say_dec((i64)(g_lm_t[e].n - g_lm_t[e].chunk - g_lm_t[e].neg));
        say(", chunk change "); say_dec((i64)g_lm_t[e].chunk); say(", negative "); say_dec((i64)g_lm_t[e].neg);
        for (u32 r = 0; r < g_lm_t[e].nd; r++) { say(" | "); say_dec(g_lm_t[e].r[r].d); say(" B x"); say_dec((i64)g_lm_t[e].r[r].n); say(" a1 "); say_hex(g_lm_t[e].r[r].lo); say(".."); say_hex(g_lm_t[e].r[r].hi); }
        if (g_lm_t[e].other) { say(" | other sizes "); say_dec((i64)g_lm_t[e].other); }
        say("\n"); }
}
/* w50 STAGE 1 (Step 5 design, user approval 12 Dec 18:30; --ngf-native-lib, dev, default OFF): NATIVE library entries. For the entries in
   g_nlib_tab the game's original library body no longer runs: NGF records the call (the same ngf_probe as before) and then keeps the game's
   own command-buffer allocation contract - the same space check, the game's reserve callback at the same moment with the same size, the
   cursor advanced by the same number of dwords (sizes: disassembly callback size, confirmed by the stage-0 measurement n2mj) - and writes
   NOTHING into the reserved space. No PS4 command word is produced; nothing reads the space. */
static int g_ngf_nlib; static volatile u64 g_nlib_n[4];   /* calls, reserve callbacks, callback refused, entries installed */
static const struct { u32 va; u16 ndw; } g_nlib_tab[] = {
    {0xe150, 2}, {0xe1f0, 2}, {0x15c50, 2}, {0x15ca0, 2},   /* CE / DE counters */
    {0x107b0, 3}, {0x10870, 3}, {0x108e0, 6}, {0x10970, 4}, {0x10b00, 3}, {0x10b80, 3}, {0x10be0, 3}, {0x10c40, 3}, {0x10d00, 4}, {0x10d70, 3}, {0x10dd0, 3},
    {0x10e30, 3}, {0x10eb0, 6}, {0x11350, 6}, {0x11720, 7}, {0x11810, 7}, {0x118a0, 3}, {0x11900, 3}, {0x12860, 4}, {0x12ba0, 2}, {0x12c20, 3}, {0x12c80, 2},
    {0x12cd0, 2}, {0x13390, 3}, {0x134c0, 3}, {0x137d0, 2}, {0x13840, 7}, {0x13980, 4}, {0x13a00, 3}, {0x13a60, 3}, {0x13bd0, 8}, {0x13d20, 8}, {0x13dc0, 4},
    {0x13e50, 3}, {0x14010, 12}, {0x14100, 4}, {0x141c0, 4}, {0x143b0, 3}, {0x14410, 3}, {0x14560, 3}, {0x14710, 3}, {0x14830, 3}, {0x14890, 3}, {0x149d0, 3},
    {0x14a30, 3}, {0x14aa0, 4}, {0x14b80, 3}, {0x14c70, 3}, {0x14de0, 22}, {0x15030, 3}, {0x15330, 6}, {0x15570, 7}, {0x15da0, 5},
    /* stage 1b: fixed sizes (disassembly: every path advances exactly this; the draws' second part - an event or filler chosen by the
       sceGnmIsUserPaEnabled import - is always 2 dwords) */
    {0xe240, 5}, {0x11a80, 5}, {0x11c30, 8}, {0x11cf0, 7}, {0x12520, 7}, {0x15f20, 64},
    /* stage 1b: sizes computed from the arguments (NL_* below; ndw field = the formula code) */
    {0xe460, 0x8001}, {0x15e40, 0x8001}, {0x11120, 0x8002}, {0x11210, 0x8003}, {0x128d0, 0x8004}, {0x13ed0, 0x8005}, {0x11560, 0x8006},
    {0xe3a0, 0x8007}, {0x13af0, 0x8008}, {0x15980, 0x8009}, {0x130e0, 0x800a}, {0x10150, 0x800b},
    {0x13520, 17}, {0x13640, 21} };   /* setGsVsRingItemSizes; the full-barrier composite (21 dwords reserved first, its five parts always fit) */
enum { NL_NOP = 1, NL_RT, NL_DRT, NL_PSIN, NL_UDREG, NL_WDATA, NL_CEW, NL_EMB, NL_FLUSH, NL_GSMODE, NL_RAW };
static u16 g_nlib_ndw[NGF_NENT]; static u8 g_nlib_rec[NGF_NENT];   /* rec: NGF records this entry under the current options (as when it is only probed) */
typedef u8 (__attribute__((sysv_abi)) *GnmReserveFn)(u64 cb, u32 ndw, u64 ud);   /* the game's reserve callback (object +0x18; user data +0x20) */
static void ngf_probe(u64 *P, u32 id);
static void ngf_nlib_entry(u64 *P, u32 id) {
    if (id >= NGF_NENT) return;
    if (g_nlib_rec[id]) ngf_probe(P, id);   /* record exactly as the probe did under these options (entries the options leave unprobed: nothing to record) */
    u64 cb = P[32 + R_DI]; u32 n = g_nlib_ndw[id]; u64 *o = (u64 *)cb; u32 f = 0;
    if (n & 0x8000) { f = n & 0x7fff;   /* the library's own size rule for this entry (read from its code), from the call's arguments */
        u32 esi = (u32)P[32 + R_SI], edx = (u32)P[32 + R_DX], ecx = (u32)P[32 + R_CX], r8d = (u32)P[32 + R_R8];
        switch (f) {
        case NL_NOP: n = esi; break;   /* insertNop / padNop: n dwords (0: nothing) */
        case NL_RT: { const u32 *rt = (const u32 *)P[32 + R_DX]; n = (rt && rt[0]) ? 15 : 3; break; }   /* setRenderTarget: target or 'none' */
        case NL_DRT: { const u32 *rt = (const u32 *)P[32 + R_SI]; n = (rt && (rt[2] || rt[3])) ? 24 : 6; break; }   /* setDepthRenderTarget */
        case NL_PSIN: n = edx + 2; break;   /* setPsInputUsage: count + 2 */
        case NL_UDREG: n = r8d + 4; break;   /* setUserDataRegion: count + 4 */
        case NL_WDATA: n = ecx + 4; break;   /* writeData: count + 4 */
        case NL_CEW:   /* writeConstRam: the library's argument checks fail -> returns 0, nothing reserved */
            if ((esi & 0xfffc) != esi || (esi & 0xffff) > 0xbfff || edx > 0x3000 || (u64)(esi & 0xffff) + 4ull * edx > 0xc000) { P[32 + 14] = 0; return; }
            n = edx + 2; break;
        case NL_EMB: {   /* allocEmbeddedData(size, align log2): size dwords + alignment slack + 3 */
            u64 rbx = ((u64)esi + 3) >> 2; i32 r13 = (i32)(1u << (edx & 31)); i32 q = (r13 + (i32)((u32)(r13 >> 31) >> 30)) >> 2;
            n = (u32)rbx + (u32)q + 3; break; }
        case NL_FLUSH: n = 7 + ((edx >> 25) & 2); break;   /* flushCachesOrDbMeta: 7, or 9 with the DB-meta event (bit 26) */
        case NL_GSMODE: n = esi ? 3 : 6; break;   /* setGsMode: 3, or 6 when the GS is off */
        case NL_RAW: o[2] += 12; P[32 + 14] = o[2]; return;   /* setContextRegRaw: 3 dwords, no space check in the library either */
        default: P[32 + 14] = o[2]; return; } }
    u64 cur = o[2];
    if ((u32)((o[1] - cur) >> 2) < n) {   /* as the library: fewer than n dwords left -> the game's callback switches chunks */
        __atomic_add_fetch(&g_nlib_n[1], 1, __ATOMIC_RELAXED);
        if (!((GnmReserveFn)o[3])(cb, n, o[4])) { __atomic_add_fetch(&g_nlib_n[2], 1, __ATOMIC_RELAXED); P[32 + 14] = (f == NL_CEW || f == NL_EMB) ? 0 : cur; return; }   /* refused: nothing reserved */
        cur = o[2]; }
    if (f == NL_EMB) {   /* the returned data pointer: after a 2-dword gap, aligned (the library's arithmetic, incl. its 34-bit mask) */
        u32 al = (u32)P[32 + R_DX] & 31; u64 mask = (u64)(i64)(i32)((1u << al) - 1); u64 rbx = ((u64)(u32)P[32 + R_SI] + 3) >> 2;
        u64 pad = ((((cur + 8 + mask) & (0x3ffffffffull ^ mask)) - (cur + 8)) >> 2) & 0xffffffffull;
        u64 ndw = (u64)(u32)((u32)(rbx + 2) + (u32)pad);
        o[2] = cur + 4 * ndw; P[32 + 14] = cur + 8 + 4 * pad; return; }
    o[2] = cur + 4ull * n;
    P[32 + 14] = f == NL_CEW ? cur + 8 : cur + 4ull * n;   /* writeConstRam: the payload pointer after the 2-dword gap; others: rax as the library leaves it */
}
static void ngf_nlib_report(void) {
    if (!g_ngf_nlib) return;
    say("  w50 NATIVE-LIB (--ngf-native-lib, dev, Step 5 stage 1): entries replaced "); say_dec((i64)g_nlib_n[3]); say(" of "); say_dec((i64)(sizeof g_nlib_tab / sizeof g_nlib_tab[0]));
    say("; reserve callbacks (chunk switches) "); say_dec((i64)g_nlib_n[1]); say(", refused "); say_dec((i64)g_nlib_n[2]);
    say("; PS4 command words written by these entries: 0 (nothing is stored)\n");
}
static NgfCb *ngf_get(u64 cb) {
    if (!cb) return 0;
    u32 h = (u32)(((cb >> 4) * 0x9E3779B97F4A7C15ull) >> 40) & (NGF_HASH - 1);
    for (u32 n = 0; n < NGF_HASH; n++, h = (h + 1) & (NGF_HASH - 1)) {   /* lock-free lookup: a published key's slot is complete */
        u64 k = __atomic_load_n(&g_ngf_key[h], __ATOMIC_ACQUIRE);
        if (k == cb) return &g_ngf_cb[g_ngf_val[h]];
        if (!k) break;
    }
    feas_lock(&g_ngf_lk);
    h = (u32)(((cb >> 4) * 0x9E3779B97F4A7C15ull) >> 40) & (NGF_HASH - 1);
    for (u32 n = 0; n < NGF_HASH; n++, h = (h + 1) & (NGF_HASH - 1)) {
        u64 k = g_ngf_key[h];
        if (k == cb) { NgfCb *r = &g_ngf_cb[g_ngf_val[h]]; feas_unlock(&g_ngf_lk); return r; }
        if (!k) {
            u32 ix = g_ngf_ncb;
            if (ix >= NGF_CB_MAX) { __atomic_add_fetch(&g_ngf_cbfull, 1, __ATOMIC_RELAXED); feas_unlock(&g_ngf_lk); return 0; }
            g_ngf_ncb = ix + 1; g_ngf_val[h] = (u16)ix; g_ngf_cb[ix].key = cb;   /* the cb object pointer (ngf_draw / the submit flush read cb+8, +0x10, +0 through it) */
            __atomic_store_n(&g_ngf_key[h], cb, __ATOMIC_RELEASE);
            feas_unlock(&g_ngf_lk); return &g_ngf_cb[ix];
        }
    }
    __atomic_add_fetch(&g_ngf_cbfull, 1, __ATOMIC_RELAXED); feas_unlock(&g_ngf_lk); return 0;
}

static void ngf_reset(NgfCb *c, u64 begin) {
    mem_fill(&c->st, 0, sizeof c->st); c->st.begin = begin; c->st.kdirty = 0xf; c->st.kc_force = 1;   /* N66: every block must be hashed after a reset */
    if (g_ngf_c5_frame) c->st.ts.cb_mode = 1;   /* C5 (w60_114): the API's default state is colour mode normal, raster op copy (as setCbControl(1, 0xCC)); 0 dropped every colour output of draws that rely on the default */
}
/* ---- C4a (--ngf-desc, measurement only): the user SGPRs and the constant-engine dump destinations ----
   Descriptor words come only from the arguments of the Gnm user-data calls (as the API defines them: a dword, a 64-bit pointer, a 16-byte V# / S# struct,
   a region of n dwords read from the pointer AT THE CALL) and from memory a pointer names. No command-buffer packets are read. */
static volatile u64 g_ngf_dc_oor, g_ngf_dc_rfail, g_ngf_dc_rdw, g_ngf_dc_kind[6];   /* writes beyond SGPR 15, region copies not readable, region dwords copied, calls by kind */
static void ngf_sg_put(NgfStageUd *u, u32 reg, const u32 *w, u32 n) {
    if (reg > 16 || n > 16 - reg) { __atomic_add_fetch(&g_ngf_dc_oor, 1, __ATOMIC_RELAXED); return; }   /* nothing is written when the range does not fit */
    for (u32 i = 0; i < n; i++) u->sg[reg + i] = w[i];
    if (n) u->sgm |= ((1u << n) - 1) << reg;
}
static void ngf_sg_call(NgfStageUd *u, u32 reg, u32 kind, u64 v0, u64 v1) {
    u32 w[16]; if (kind < 6) __atomic_add_fetch(&g_ngf_dc_kind[kind], 1, __ATOMIC_RELAXED);
    if (kind == 1) { w[0] = (u32)v0; ngf_sg_put(u, reg, w, 1); }
    else if (kind == 2) { w[0] = (u32)v0; w[1] = (u32)(v0 >> 32); ngf_sg_put(u, reg, w, 2); }
    else if (kind == 3 || kind == 4) { w[0] = (u32)v0; w[1] = (u32)(v0 >> 32); w[2] = (u32)v1; w[3] = (u32)(v1 >> 32); ngf_sg_put(u, reg, w, 4); }
    else if (kind == 5) {
        u32 n = (u32)v1;
        if (reg > 16 || n > 16 - reg) { __atomic_add_fetch(&g_ngf_dc_oor, 1, __ATOMIC_RELAXED); return; }
        if (!n) return;
        if (v0 && mem_ok(v0, 4ull * n)) { mem_copy(w, (const void *)v0, 4ull * n); ngf_sg_put(u, reg, w, n); __atomic_add_fetch(&g_ngf_dc_rdw, n, __ATOMIC_RELAXED); }
        else __atomic_add_fetch(&g_ngf_dc_rfail, 1, __ATOMIC_RELAXED);
    }
}
/* dumpConstRam (0xe240; rdi = the constant command buffer, rsi = destination address, edx = CE RAM byte offset <= 0xbfff, ecx = dwords <= 0x3000): the
   destination range is entered in the 64-byte line index (below); a descriptor table address is resolved to its dump by ngf_r2_find. ngf_ce_slot: open
   addressing, lock-free insert (key 0 = empty); full = counted. */
enum { NGF_CEP_N = 1 << 16, NGF_CEP_PROBE = 32 };
/* 64-byte lines -> global sequence of the latest dump that touched the line (R2: ngf_r2_find resolves a table address to its dump) */
enum { NGF_CEL_N = 1 << 18, NGF_CEL_MAXL = 64 };
static volatile u64 g_ngf_cel_key[NGF_CEL_N], g_ngf_cel_seq[NGF_CEL_N], g_ngf_ce_gseq, g_ngf_cel_over, g_ngf_cel_long;
static int ngf_cel_slot(u64 k, int ins) {
    u32 h = (u32)(k * 0x9E3779B97F4A7C15ull >> 40) & (NGF_CEL_N - 1);
    for (u32 n = 0; n < NGF_CEP_PROBE; n++, h = (h + 1) & (NGF_CEL_N - 1)) {
        u64 e = __atomic_load_n(&g_ngf_cel_key[h], __ATOMIC_ACQUIRE);
        if (e == k) return (int)h;
        if (!e) { if (!ins) return -1; u64 z = 0; if (__atomic_compare_exchange_n(&g_ngf_cel_key[h], &z, k, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) || z == k) return (int)h; }
    }
    return -1;
}
static volatile u64 g_ngf_ce_calls, g_ngf_ce_bad, g_ngf_ce_chk, g_ngf_ce_chk_ok, g_ngf_ce_chk_off;
static int ngf_ce_slot(volatile u64 *key, u64 k, int ins) {   /* the slot of key k (k != 0): -1 = not there (full when inserting) */
    u32 h = (u32)(k * 0x9E3779B97F4A7C15ull >> 40) & (NGF_CEP_N - 1);
    for (u32 n = 0; n < NGF_CEP_PROBE; n++, h = (h + 1) & (NGF_CEP_N - 1)) {
        u64 e = __atomic_load_n(&key[h], __ATOMIC_ACQUIRE);
        if (e == k) return (int)h;
        if (!e) { if (!ins) return -1; u64 z = 0; if (__atomic_compare_exchange_n(&key[h], &z, k, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) || z == k) return (int)h; }
    }
    return -1;
}
static int ngf_ce_dump(u64 dst, u32 off, u32 dwords, u64 *gs) {   /* returns -1 for bad arguments; *gs = this dump's global sequence */
    __atomic_add_fetch(&g_ngf_ce_calls, 1, __ATOMIC_RELAXED);
    if (!dst || !dwords || dwords > 0x3000) { __atomic_add_fetch(&g_ngf_ce_bad, 1, __ATOMIC_RELAXED); return -1; }
    if ((__atomic_load_n(&g_ngf_ce_calls, __ATOMIC_RELAXED) & 63) == 0) {   /* 1 in 64: do the arguments look like (destination, CE byte offset, dwords)? */
        __atomic_add_fetch(&g_ngf_ce_chk, 1, __ATOMIC_RELAXED);
        if (mem_ok(dst, 4ull * dwords)) __atomic_add_fetch(&g_ngf_ce_chk_ok, 1, __ATOMIC_RELAXED);
        if (off > 0xbfff || off + 4ull * dwords > 0xc000) __atomic_add_fetch(&g_ngf_ce_chk_off, 1, __ATOMIC_RELAXED);
    }
    u64 bytes = 4ull * dwords;
    { u64 q = __atomic_add_fetch(&g_ngf_ce_gseq, 1, __ATOMIC_RELAXED); if (gs) *gs = q;
      u64 l0 = dst >> 6, l1 = (dst + bytes - 1) >> 6; if (l1 - l0 >= NGF_CEL_MAXL) { __atomic_add_fetch(&g_ngf_cel_long, 1, __ATOMIC_RELAXED); l1 = l0 + NGF_CEL_MAXL - 1; }
      for (u64 l = l0; l <= l1; l++) { int h = ngf_cel_slot(l + 1, 1); if (h < 0) { __atomic_add_fetch(&g_ngf_cel_over, 1, __ATOMIC_RELAXED); continue; }
          u64 o = __atomic_load_n(&g_ngf_cel_seq[h], __ATOMIC_RELAXED);
          while (o < q && !__atomic_compare_exchange_n(&g_ngf_cel_seq[h], &o, q, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {} } }
    return 0;
}
static void ngf_ud(NgfCb *c, u32 stage, u32 reg, u32 kind, u64 v0, u64 v1) {
    if (stage >= NGF_NSTAGE) { g_ngf_badstage++; return; }
    NgfStageUd *u = &c->st.ud[stage]; u->calls++;
    if (g_ngf_desc) ngf_sg_call(u, reg, kind, v0, v1);
    for (u32 i = 0; i < u->nslots; i++) if (u->slot[i].reg == reg) { u->slot[i].kind = kind; u->slot[i].v0 = v0; u->slot[i].v1 = v1; return; }
    if (u->nslots >= NGF_UD_SLOTS) { u->lost++; g_ngf_ud_lost++; return; }
    NgfUd *s = &u->slot[u->nslots++]; s->reg = reg; s->kind = kind; s->v0 = v0; s->v1 = v1;
}
#define NGF_MAPHASH(k) ((u32)(((k) >> 4) * 0x9E3779B97F4A7C15ull >> 40) & (NGF_MAP - 1))
/* lists: map key (chunk begin) -> list. Tombstone key 1. All map / free-list changes under g_ngf_dlk. */
static NgfList *ngf_list_find_locked(u64 key, u32 *slot) {
    u32 h = NGF_MAPHASH(key);
    for (u32 n = 0; n < NGF_MAP; n++, h = (h + 1) & (NGF_MAP - 1)) {
        u64 k = g_ngf_mk[h]; if (k == key) { if (slot) *slot = h; return &g_ngf_list[g_ngf_mv[h]]; } if (!k) break;
    }
    return 0;
}
static NgfList *ngf_list_get(u64 key) {
    feas_lock(&g_ngf_dlk);
    NgfList *L = ngf_list_find_locked(key, 0);
    if (!L) {
        u32 ix, h = NGF_MAPHASH(key), at = ~0u;
        for (u32 n = 0; n < NGF_MAP; n++, h = (h + 1) & (NGF_MAP - 1)) { u64 k = g_ngf_mk[h]; if (k == 1 && at == ~0u) at = h; if (!k) { if (at == ~0u) at = h; break; } }
        if (g_ngf_lfree) { ix = g_ngf_lfree - 1; g_ngf_lfree = g_ngf_list[ix].nextfree; }
        else if (g_ngf_lhigh < NGF_LIST_MAX) ix = g_ngf_lhigh++;
        else ix = ~0u;
        if (ix == ~0u || at == ~0u || !g_ngf_draws) { g_ngf_nolist++; feas_unlock(&g_ngf_dlk); return 0; }
        L = &g_ngf_list[ix]; L->key = key; L->n = 0; L->over = 0; L->nextfree = 0; L->d = g_ngf_draws + (u64)ix * NGF_LIST_DRAWS; L->last_flip = g_ngf_flips;
        g_ngf_mv[at] = (u16)ix; g_ngf_mk[at] = key;
    }
    feas_unlock(&g_ngf_dlk); return L;
}
/* submit: take the list out of the map (its key becomes 0, so caches see it as gone); the caller reads it, then ngf_list_free */
static NgfList *ngf_list_detach(u64 key) {
    feas_lock(&g_ngf_dlk);
    u32 h; NgfList *L = ngf_list_find_locked(key, &h);
    if (L) { g_ngf_mk[h] = 1; L->key = 0; }
    feas_unlock(&g_ngf_dlk); return L;
}
static void ngf_list_free(NgfList *L) {
    feas_lock(&g_ngf_dlk); u32 ix = (u32)(L - g_ngf_list); L->n = 0; L->over = 0; L->nextfree = g_ngf_lfree; g_ngf_lfree = ix + 1; feas_unlock(&g_ngf_dlk);
}
static void ngf_age(void) {   /* recorded but never submitted: older than NGF_AGE_FLIPS flips */
    u64 now = g_ngf_flips;
    feas_lock(&g_ngf_dlk);
    for (u32 i = 0; i < g_ngf_lhigh; i++) { NgfList *L = &g_ngf_list[i];
        if (L->key && now > L->last_flip + NGF_AGE_FLIPS) { u32 h; if (ngf_list_find_locked(L->key, &h)) g_ngf_mk[h] = 1;
            g_ngf_aged_draws += L->n; g_ngf_aged_lists++; L->key = 0; L->n = 0; L->over = 0; L->nextfree = g_ngf_lfree; g_ngf_lfree = i + 1; } }
    feas_unlock(&g_ngf_dlk);
}
static int w50_xi_probe(u32 xi); static int w50_probe_on(void);   /* ngf_c5.c */
static void ngf_attach(NgfCb *c, u64 key, const NgfDraw *dr) {
    NgfSt *s = &c->st; NgfList *L = 0;
    if (!c || !dr || !key) { __atomic_add_fetch(&g_ngf_nolist, 1, __ATOMIC_RELAXED); return; }
    if (s->cur_key == key) { L = &g_ngf_list[s->cur_list]; if (L->key != key) L = 0; }
    if (!L) { L = ngf_list_get(key); if (!L) return; s->cur_key = key; s->cur_list = (u32)(L - g_ngf_list); }
    L->last_flip = g_ngf_flips;
    if (L->n >= NGF_LIST_DRAWS) { L->over++; __atomic_add_fetch(&g_ngf_list_over, 1, __ATOMIC_RELAXED); return; }
    if ((u64)(L->n + 1) * sizeof(NgfDraw) > L->committed) {   /* the slice is reserved; commit it 64 KB at a time */
        if (!plat_commit_rw((u8 *)L->d + L->committed, 65536)) { __atomic_add_fetch(&g_ngf_nodraws, 1, __ATOMIC_RELAXED); return; }
        L->committed += 65536;
    }
    L->d[L->n++] = *dr;
    __atomic_add_fetch(&g_ngf_draws_total, 1, __ATOMIC_RELAXED);
    if (dr->xi && w50_xi_probe(dr->xi)) { static volatile u32 s_n; if (w50_probe_on() && __atomic_add_fetch(&s_n, 1, __ATOMIC_RELAXED) <= 160) { char t_[20]; say("  w50 PSCHUNK flip "); say_dec((i64)g_ngf_flips); say(" chunk 0x"); nsh_hex16(t_, key); say(t_ + 4); say(" cb 0x"); nsh_hex16(t_, c->key); say(t_ + 4); say(" draw# "); say_dec(L->n); say(" kind "); say_dec(dr->kind); say(" count "); say_dec(dr->count); say("\n"); } }   /* w50 (dev): where the probed PS's draws are recorded */
}
/* the pending draws of this cb go to the chunk the cb points at NOW (nb) if it changed since they were recorded (the call's own
   reserve swapped the chunk), else to the old one */
static void ngf_pend_flush(NgfCb *c, u64 nb) {
    NgfSt *s = &c->st; u32 n = s->npend; u64 key;
    if (nb != s->begin) { key = nb; __atomic_add_fetch(&g_ngf_pend_new, n, __ATOMIC_RELAXED); } else { key = s->begin; __atomic_add_fetch(&g_ngf_pend_old, n, __ATOMIC_RELAXED); }
    s->npend = 0;
    for (u32 i = 0; i < n; i++) { NgfDraw t = s->pend[i]; t.flags |= 1u | (key == nb && nb != 0 && key != s->begin ? 2u : 4u); ngf_attach(c, key, &t); }
}
/* draw entries reserve at most 8 dwords (draw packet 5..6 + the post-draw event 2: 0x11cf0 7, 0x11c30 8, 0x11a80 5); with fewer than
   NGF_PEND_DW (16 = 8 + margin) dwords left in the chunk the draw may land in the next one */
static void ngf_shader_draw(NgfCb *c, u8 kind, u32 count, u32 off, u64 iaddr); static u32 ngf_xi_take(void);   /* ngf_shader.c (C3; --ngf-shaders) */
static void ngf_shader_fetch_invalidate(u64 dst); static void ngf_ce_draw_tag(u64 *cc, u32 *cen, u64 *rf, u32 *nrf); static void ngf_sp_take(u32 *sp, u64 *sv);
#if NGF_PM4_COMPARE
static u64 nc_xc_take(void);   /* ngf_compare.c */
#endif
static void ngf_rec_put(NgfCb *c, const NgfDraw *dp);
static u32 ngf_c5_dispatch(const NgfSt *s, u32 x, u32 y, u32 z);
static int w47_rl_dispatch(NgfCb *c, u32 x, u32 y, u32 z);   /* w47 R1 (--ngf-mem-reloc, dev, OFF): ngf_c5.c */
/* w47 F1 (--ngf-mem-full, dev, OFF; user 10.57, R19_FULL_SIZE_DESIGN.md): storage buffers are recorded, mapped and written back at the size the game declares
   (no 16 MB cap). Off = the 16 MB path exactly as before (the comparison side, same exe). fu: 0 bindings recorded above 16 MB, 1 their bytes, 2 largest declared,
   3 declared >= 1 GB (left capped, reported), 4 above-16 MB bindings NOT served at submission (the record is dropped as before), 5 largest such size,
   6 served above 16 MB, 7 largest served. */
static u32 g_w50_gsh; static u32 *g_w50_gsl; static volatile u64 g_w50_gsn[6]; static u32 g_w50_gsth;   /* w50 GDSHADOW (--ngf-mem-gdshadow, dev, OFF): on; per kept-region page the newest write-back entry + 1;
   counters 0 uploads kept consistent (shadow + mirror updated), 1 uploads that invalidated (a piece of the page still pending), 2 bytes kept consistent, 3 not on the submit thread (invalidated), 4 outside the kept region */
static u32 g_w47_gda; static u64 g_w47_ga[8];   /* w47 gd3 (--ngf-mem-gdiff-arena, dev, OFF): on; 0 arenas, 1 arena bytes, 2 pages copied (slots), 3 pages not fitting (deferred), 4 not-fitting bytes, 5 bytes needed (upper bound of the passes), 6 last demand peak (pages, GPU counters) */
static u32 g_w47_sp, g_w47_sptag, g_w47_spf; static u64 g_w47_spn, g_w47_spw, g_w47_spt, g_w47_spmax, g_w47_spto, g_w47_spnd, g_w47_spcap;   /* w47 gd3 C3' (--ngf-mem-wbsplit, dev, OFF; user 10.67 / 10.68): on, tag after a split, splits this pass; splits, waits, wait ticks, max wait ticks, wait timeouts (200 ms bound hit), waits without a drain, passes that reached the 32-split cap */
static u64 g_w47_ar_need;   /* w47 gd3 C4: the pass's upper bound (bytes, whole pages) - the arena is sized from it (user 10.68: no fixed size) */
static u32 g_w47_rk;   /* w47 RCACHE --ngf-c5-rcache (dev EXPERIMENT, OFF): per-thread memo of c5_bind's image / sampler resolution (ngf_c5.c) */
static u32 g_w50_robust;   /* n202 ROBUST (--ngf-robust, dev, OFF) */
static u32 g_w47_hi;   /* w47 HOSTIMPORT --ngf-hostimport (dev EXPERIMENT, OFF; user approval 10 Dec: in-place game-memory binding, copy path kept as fallback) */
static u32 g_w47_wks, g_w47_wkv, g_w47_fs;   /* (fs: --ngf-c5-freshskip, dev EXPERIMENT, OFF) */   /* (wkv: --ngf-c5-wwskip-verify, dev, OFF: every skip is also hashed and compared - validation runs only) */ /* w47 WWSKIP --ngf-c5-wwskip (dev EXPERIMENT, OFF): bulk-class C5 copies reuse their earlier copy without hashing when the write-tracking service proves no write since (ngf_c5.c) */
/* w47 WRFILTER (--ngf-c5-wrfilter, dev EXPERIMENT, OFF): g_c5_wr (GPU-written ranges of the window, up to 512) is scanned linearly under c5_lock by
   every read-only copy. A range can only contain a copy that STARTS inside it, so each range marks the 64 KB blocks it covers (generation-stamped
   direct-mapped slots: a collision can only mark more blocks); a copy whose start block is unmarked cannot match any range -> the scan is skipped
   (same answer). Marked -> the original scan, unchanged (first match in list order). The window reset bumps the generation. */
enum { W47_WF_N = 1u << 18 };
static u32 g_w47_wf, g_w47_wfgen = 1, *g_w47_wft; static volatile u64 g_w47_wfc[4];   /* 0 scans skipped, 1 scans run, 2 entries visited, 3 ranges marked */
/* w47 WRINDEX (--ngf-c5-wrindex, dev EXPERIMENT, OFF): g_c5_wr mirrored (under c5_lock, same place the list grows) in an array sorted by
   start with a running maximum end; a lookup bisects to the last start <= base and walks back only while that maximum end > base, then
   picks the containing, aligned range with the LOWEST list index = exactly the linear scan's first match. Rebuilt lazily when the window
   generation (g_w47_wfgen, bumped at both window resets) changes. --ngf-c5-wrcheck runs the linear scan beside it and counts mismatches. */
typedef struct { u64 b, e, mx; u32 i; } W47Wx;
static u32 g_w47_wx, g_w47_wxv, g_w47_wxn, g_w47_wxg; static W47Wx g_w47_wxa[512]; static volatile u64 g_w47_wxc[6];   /* 0 lookups, 1 entries visited, 2 checks, 3 MISMATCHES, 4 index rebuilds, 5 matches */
static u32 g_w47_ico;   /* w47 COPYOUT --ngf-ir-copyout (dev EXPERIMENT, OFF): see ngf_res.c nr_emit */
static u32 g_w47_sb;   /* w47 SB --ngf-barrier-scoped (dev EXPERIMENT, OFF): scoped pass / upload barriers in udr_vk.c (UDR_CFG_SCOPED_BARRIER) */
static u32 g_w47_fx, g_w47_fxv;   /* w47 FRESHIDX --ngf-c5-freshidx (dev EXPERIMENT, OFF): indexed dyntex key lookup + one lock take for the fresh pre-checks (ngf_c5.c); fxv: --ngf-c5-freshidx-verify (every indexed hit re-checked by the linear scan) */
static u32 g_w47_im, g_w47_imk;   /* w47 IMMUT --ngf-c5-immut (dev EXPERIMENT, OFF): read-only buffer ranges classified once, immutable ones bound from ONE pool copy (ngf_c5.c); imk: --ngf-c5-immut-check (dev, OFF: same + every verified bind hashed and compared) */
static u32 g_w47_xr, g_w47_xrc;   /* w47 EXACT --ngf-c5-exact / --ngf-c5-exact-check (dev EXPERIMENT, OFF): exact read reach of read-only buffer bindings (ngf_shader.c w47_xr_*) */
static u32 g_w47_cw;   /* w47 CWPOOL --ngf-c5-cwpool (dev EXPERIMENT, OFF): pooled C5 draw working blocks + fewer per-draw lock takes (ngf_c5.c) */
static u32 g_w47_gc;   /* w47 --ngf-mem-gpuclass (dev, OFF, MEASUREMENT ONLY, route C): write-back bytes by the PS4 protection of the mapping they land in */
static u32 g_w47_rc; static u64 g_w47_psa, g_w47_psb;   /* w47 --ngf-present-shots-win A:B (dev, OFF): present shot of EVERY frame A..B (picture check of a window) */   /* w47 RC (--ngf-mem-cpuread, dev, OFF; diagnostic, user 10.71 route C): count CPU reads / writes of GPU-written pages */
static u32 g_w47_gd; static u8 *g_w47_gm; static u32 g_w47_gdsh; static u64 g_w47_gdn[8];   /* w47 G-DIFF (--ngf-mem-gdiff, dev, OFF): on; CPU mirror of the shadow (kept region size); shadow buffer id;
   counters: 0 pages unchanged, 1 their bytes, 2 pages merged per word, 3 pages written whole, 4 bytes written into game memory, 5 pages released (not written), 6 pages not writable, 7 words kept (the CPU changed them) */
static u32 g_w47_fring = 256; static u64 g_w47_prt, g_w47_bpt, g_w47_bpn;   /* w47 F1c: --ngf-mem-full-ring MB (dev; 256 = user 10.61); time (ticks) in the kept-region pressure path / in write-back back-pressure waits, waits */
typedef struct { u64 vs, ps, big; u32 kind, n, col; } W47Dr; static W47Dr g_w47_dr[48]; static u32 g_w47_ndr, g_w47_drov;   /* w47 F1c: records dropped because a binding found no room, by shader (submit thread) */
static u32 g_w47_full; static u64 g_w47_fu[8], g_w47_fr[4];   /* fr: 0 read-only bindings above 16 MB of GPU-written memory (RAM copy kept at 16 MB, spans at declared size), 1 read-only bindings above 16 MB served from the RAM copy at submission (expected = block-copy sources, copied in full), 2 of those whose record-time copy was the 16 MB one = TRUNCATED */
static u64 g_w47_jcb, g_w47_jsy[128][8]; static u32 g_w47_jix;   /* w47 R3 (diagnostics): the command buffer of the last large block-copy job and its index; per job: 0 data writes, 1 end-of-pipe labels, 2 GPU waits, 3 end-of-shader labels, 4 first end-of-pipe label address, 5 its selector + 1, 6 first wait address, 7 unused */
#define W47_JS(k, a) do { if (g_w47_rl && (u64)(cb) == g_w47_jcb && g_w47_jix < 128) { u64 *w47j_ = g_w47_jsy[g_w47_jix]; w47j_[k]++; if ((k) == 1 && !w47j_[5]) { w47j_[4] = (u64)(a); w47j_[5] = 1 + (u64)(sel_); } if ((k) == 2 && !w47j_[6]) w47j_[6] = (u64)(a); } } while (0)
static u32 g_w47_rlv = 1;   /* w47 L1 (--ngf-mem-reloc-verify 0, dev; user 9 Dec ~15:00): 0 = no source hashing and no destination verification (the expensive part); the job list, parts, release / sync / write-back counters stay */
static u32 g_w47_rl; static u64 g_w47_sy[8], g_w47_emit_over, g_w47_hr;   /* w47 R2: the game's sync calls by kind (counts only); write-back ranges beyond the per-pass list; host write-back ring bytes with the option (0 = unchanged) */
static u32 ngf_c5_cfill(u64 off, u32 value, u32 bytes);   /* w60_163: a counter fill's execution record (index + 1, 0 none) */   /* ngf_c5.c: the dispatch's execution record (index + 1, 0 none) */
static volatile u64 g_ngf_disp_n;
/* C5 compute: a dispatch is a record (kind 4) in the same draw list as the draws, so the submission order holds both. Only with --ngf-c5-frame. */
static void ngf_dispatch(NgfCb *c, u32 x, u32 y, u32 z) {
    NgfSt *s = &c->st; NgfDraw d; mem_fill(&d, 0, sizeof d);
    d.kind = 4; d.count = x; d.offset = y; d.ninst = z; d.vs = s->cs.code; d.cb = c->key; d.ord = ~0u;
    __atomic_add_fetch(&g_ngf_disp_n, 1, __ATOMIC_RELAXED);
    if (w47_rl_dispatch(c, x, y, z)) return;   /* w47 R1 HOOK (one line, --ngf-mem-reloc, dev, OFF): a block copy above 16 MB recorded as parts */
    d.xi = ngf_c5_dispatch(s, x, y, z);
    ngf_rec_put(c, &d);
}
static void ngf_rec_put(NgfCb *c, const NgfDraw *dp);
static void ngf_cfill(NgfCb *c, u64 off, u32 value, u32 bytes) {   /* w60_163: list record kind 5 (C5 only), ordered with the draws */
    NgfDraw d; mem_fill(&d, 0, sizeof d); d.kind = 5; d.count = value; d.offset = (u32)off; d.ninst = bytes; d.cb = c->key; d.ord = ~0u;
    d.xi = ngf_c5_cfill(off, value, bytes); if (d.xi) ngf_rec_put(c, &d);
}
static u32 ngf_c5_syncpt(u32 why);   /* audit w9 WAITBAR: ngf_c5.c */
static void ngf_syncpt(NgfCb *c, u32 why) {   /* audit w9 WAITBAR (--ngf-wait-barrier, dev, OFF): list record kind 6 = a GPU ordering point, ordered with the draws */
    __atomic_add_fetch(&g_w9_wb[0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w9_wb[why == 1 ? 6 : 7], 1, __ATOMIC_RELAXED);
    NgfDraw d; mem_fill(&d, 0, sizeof d); d.kind = 6; d.count = why; d.cb = c->key; d.ord = ~0u;
    d.xi = ngf_c5_syncpt(why); if (d.xi) ngf_rec_put(c, &d); else __atomic_add_fetch(&g_w9_wb[5], 1, __ATOMIC_RELAXED);
}
static int w9_flush_ev(u32 ev) { ev &= 0x3F; return ev == 0x07 || ev == 0x0F || ev == 0x10 || ev == 0x16 || ev == 0x2C || ev == 0x2E || ev == 0x31; }   /* CS / VS / PS partial flush, cache flush + inv, DB / CB meta, CB pixel data (E6's list) */
static int n453_so_ent(u32 va) { return !NGF_SO_OFF(g_ngf_c5_probeps) && (va == 0x13980 || va == 0x157c0); }   /* n453 (agent GROUND, switch 0x873): setStreamoutBuffer, streamoutBufferUpdate recorded as state */
static int w9_syncpt_ent(u32 va) { return va == 0x13640 || va == 0x13840 || va == 0x15980 || va == 0x137d0; }   /* fullBarrier, surfaceSync, flushCachesOrDbMeta, writeEvent */
/* audit w12 (17 Dec): API argument census + two typed-state fixes, dev, all default OFF.
   --ngf-api-census (count only, nothing the game or the GPU sees changes): g_w12_ac[] counts the library-call arguments NGF drops today:
     [0] setVsShader / updateVsShader calls with a shader modifier (edx) != 0, [1] of them whose VGPR_COMP_CNT (modifier bits 24-25, which the
     hardware takes in place of the VS's own RSRC1 bits) differs from the VS's own, [2] of them where it is HIGHER (the fetch shader needs
     instance-id VGPRs the translation never fills), [3] setBaseIndex (0x11900, a 3-dword context-register set = VGT_INDX_OFFSET) calls with a
     non-zero value, [4] C5 draws recorded while that value is non-zero, [5] setPsShader / updatePsShader calls with SPI_PS_INPUT_ENA !=
     SPI_PS_INPUT_ADDR (low 16 bits: the VGPR layout follows ADDR), [6] setRenderTarget with CB_COLOR_VIEW SLICE_START != 0, [7] setRenderTarget
     with SLICE_MAX > SLICE_START, [8] setDepthRenderTarget with DB_DEPTH_VIEW (struct dword 8, assumed) SLICE_START != 0, [9] setViewportScissor
     with a viewport id != 0 (NGF stores it as viewport 0's scissor), [10] setClipControl with user clip planes / CLIP_DISABLE / DX_RASTERIZATION_KILL.
     g_w12_iov[] = the first 8 distinct non-zero setBaseIndex values (0xFFFF / 0xFFFFFFFF would mean a primitive-reset index, not an offset).
   --ngf-vs-modifier (W12-1): the VS's VGPR_COMP_CNT is taken from the shader modifier when one is given (as the hardware register gets it).
   --ngf-index-offset (W12-2): the setBaseIndex value is applied to C5 draws as Vulkan vertexOffset (indexed) / firstVertex (auto). */
static u32 g_w12_census, g_w12_vm, g_w12_io; static volatile u64 g_w12_ac[12]; static u32 g_w12_iov[8]; static volatile u32 g_w12_niov; static u32 g_w12_psea[4][2]; static volatile u32 g_w12_npsea;
static void w12_note_val(u32 *tab, volatile u32 *n, u32 cap, u32 v) { u32 k = __atomic_load_n(n, __ATOMIC_ACQUIRE); if (k > cap) k = cap; for (u32 i = 0; i < k; i++) if (tab[i] == v) return;
    u32 i = __atomic_fetch_add(n, 1, __ATOMIC_ACQ_REL); if (i < cap) tab[i] = v; }   /* diagnostic list: a racing duplicate is acceptable */
static void w12_report(void) {
    if (!g_w12_census && !g_w12_vm && !g_w12_io) return;
    say("  audit w12 API census (--ngf-api-census"); if (g_w12_vm) say(", --ngf-vs-modifier ACTIVE"); if (g_w12_io) say(", --ngf-index-offset ACTIVE");
    say("): VS modifier given "); say_dec((i64)g_w12_ac[0]); say(", its VGPR_COMP_CNT differs from the VS's own "); say_dec((i64)g_w12_ac[1]); say(" (HIGHER: instance-id VGPRs the translation leaves unset without the fix "); say_dec((i64)g_w12_ac[2]);
    say("); setBaseIndex (VGT_INDX_OFFSET) non-zero "); say_dec((i64)g_w12_ac[3]); say(", C5 draws with a non-zero index offset "); say_dec((i64)g_w12_ac[4]); say(" (values:");
    { u32 n = g_w12_niov < 8 ? g_w12_niov : 8; for (u32 i = 0; i < n; i++) { say(" "); say_hex(g_w12_iov[i]); } }
    say("); PS INPUT_ENA != INPUT_ADDR "); say_dec((i64)g_w12_ac[5]); { u32 n = g_w12_npsea < 4 ? g_w12_npsea : 4; for (u32 i = 0; i < n; i++) { say(i ? ", " : " ("); say_hex(g_w12_psea[i][0]); say("/"); say_hex(g_w12_psea[i][1]); } if (n) say(")"); }
    say("; colour target slice start != 0 "); say_dec((i64)g_w12_ac[6]); say(", layered colour views "); say_dec((i64)g_w12_ac[7]); say(", depth target slice start != 0 "); say_dec((i64)g_w12_ac[8]);
    say("; viewport scissor for viewport id != 0 "); say_dec((i64)g_w12_ac[9]); say("; clip control with user planes / clip off / rasterization kill "); say_dec((i64)g_w12_ac[10]);
    say(" (all 0 = nothing dropped by these entries)\n");
}
static volatile u64 g_w47_dp[32];   /* w47 P52 (profile builds only, NGF_PROF): draw entry split, cycles - see ngf_draw / ngf_prof_report */
static u32 g_w50_ddly;   /* w50 DRAWDELAY (--ngf-diag-drawdelay US, dev MEASUREMENT, OFF): a busy wait of US microseconds per draw call (sensitivity of the frame to per-draw recording cost) */
/* n321 CARDREC (diagnostic build only, 23 Dec; user report D8 + Dr Hill book screenshots: old choice text stays under the new one = the dialogue cards are never
   cleared in NGF). A card = a 512x512 RGBA16F colour target that a Scaleform pixel shader (0x10........) draws into. Once seen, EVERY draw call the game makes with
   that memory bound as a colour target is logged here, at the API call, before NGF decides anything: shaders, colour mode, depth-clear flags, write mask, blend. */
static volatile u64 g_n321_cb[8]; static volatile u32 g_n321_ncb, g_n321_cn; static volatile u64 g_n321_cc[6];
static int n321_is_card(u64 base) { u32 n = g_n321_ncb; if (n > 8) n = 8; for (u32 i = 0; i < n; i++) if (g_n321_cb[i] == base) return 1; return 0; }
static void n321_card_draw(const NgfSt *s, u8 kind, u32 count) {
    int card = 0; if (s->rt[0] && n321_is_card(s->rt[0])) card = 1;
    else if (s->rt[0] && s->rtw[0] == 512 && s->rth[0] == 512 && s->rtfmt[0] == UDR_FMT_R16G16B16A16_FLOAT && (s->ps >> 36) == 1) { u32 i = __atomic_fetch_add(&g_n321_ncb, 1, __ATOMIC_RELAXED); if (i < 8) g_n321_cb[i] = s->rt[0]; card = 1; }
    else for (u32 i = 1; i < 4 && !card; i++) if (s->rt[i] && n321_is_card(s->rt[i])) card = 2;
    if (!card) return; const NgfTs *t = &s->ts;
    __atomic_add_fetch(&g_n321_cc[0], 1, __ATOMIC_RELAXED); if ((s->ps >> 36) == 1) __atomic_add_fetch(&g_n321_cc[1], 1, __ATOMIC_RELAXED); else if (t->dop & 0x1F) __atomic_add_fetch(&g_n321_cc[2], 1, __ATOMIC_RELAXED); else __atomic_add_fetch(&g_n321_cc[3], 1, __ATOMIC_RELAXED);
    if (t->cb_mode != 1) __atomic_add_fetch(&g_n321_cc[4], 1, __ATOMIC_RELAXED); if (!s->ps) __atomic_add_fetch(&g_n321_cc[5], 1, __ATOMIC_RELAXED);
    u32 i = __atomic_fetch_add(&g_n321_cn, 1, __ATOMIC_RELAXED); if (i >= 240 && (i % 4000) >= 16) return;
    say("  n321 CARD draw flip "); say_dec((i64)g_ngf_flips); say(card == 2 ? " (card not target 0)" : ""); say(" kind "); say_dec(kind); say(" count "); say_dec(count); say(" vs "); say_hex(s->vs); say(" ps "); say_hex(s->ps);
    say(" rt0 "); say_hex(s->rt[0]); say(" "); say_dec(s->rtw[0]); say("x"); say_dec(s->rth[0]); say(" fmt "); say_dec(s->rtfmt[0]); say(" rt1 "); say_hex(s->rt[1]); say(" depth "); say_hex(s->depth);
    say(" cb_mode "); say_dec(t->cb_mode); say(" cb_bad "); say_dec(t->cb_bad); say(" dop "); say_dec(t->dop); say(" wmask "); say_dec(t->wmask[0]); say(" blend "); say_dec(t->bl_en[0]);
    if (t->bl_en[0]) { say(" "); say_dec(t->bl_sc[0]); say("/"); say_dec(t->bl_dc[0]); say("/"); say_dec(t->bl_oc[0]); say(" a "); say_dec(t->bl_sa[0]); say("/"); say_dec(t->bl_da[0]); say("/"); say_dec(t->bl_oa[0]); }
    say(" ztest "); say_dec(t->z_test); say(" zwrite "); say_dec(t->z_write); say(" stencil "); say_dec(t->st_en); say(" topo "); say_dec(t->topo); say(" topo_ok "); say_dec(t->topo_ok); say(" stages_bad "); say_dec(t->stages_bad); say("\n"); }
static void ngf_draw(NgfCb *c, u8 kind, u32 count, u32 off, u64 iaddr) {
    NgfSt *s = &c->st; NgfDraw d; n321_card_draw(s, kind, count);   /* n321 CARDREC (diagnostic) */
    if (g_w50_ddly) { u64 t0 = plat_ticks(), lim = (u64)g_w50_ddly * plat_ticks_per_sec() / 1000000ull; while (plat_ticks() - t0 < lim) __builtin_ia32_pause(); }
    if (g_ngf_aamask && s->aamask_set) {   /* w50 S1: on a single-sample target the mask selects which pixels of every 2x2 quad are covered */
        u64 m = s->aamask; u32 q = (u32)((m & 0xffff) != 0) | (u32)(((m >> 16) & 0xffff) != 0) << 1 | (u32)(((m >> 32) & 0xffff) != 0) << 2 | (u32)(((m >> 48) & 0xffff) != 0) << 3;
        if (!q) { __atomic_add_fetch(&g_ngf_aam_n[0], 1, __ATOMIC_RELAXED); return; }   /* no pixel covered: the draw writes nothing (no colour, depth, stencil or shader side effect) */
        __atomic_add_fetch(&g_ngf_aam_n[q == 0xF ? 2 : 1], 1, __ATOMIC_RELAXED);
        if (q != 0xF) { static volatile u32 nl; static u64 seen[24]; u64 key = (u64)q << 60 ^ s->rt[0] ^ (s->ps << 20);
            int f = 0; for (u32 i = 0; i < 24 && i < nl; i++) if (seen[i] == key) f = 1;
            if (!f && nl < 24) { u32 i = __atomic_fetch_add(&nl, 1, __ATOMIC_RELAXED); if (i < 24) { seen[i] = key; char t[20];
                say("  w50 AAMASK partial: quad mask 0x"); say_hex(q); say(" colour target 0x"); nsh_hex16(t, s->rt[0]); say(t); say(" depth 0x"); nsh_hex16(t, s->depth); say(t);
                say(" ps 0x"); nsh_hex16(t, s->ps); say(t); say(" game mask 0x"); nsh_hex16(t, s->aamask); say(t); say(" flip "); say_dec((i64)g_ngf_flips); say("\n"); } } } }
#if NGF_PROF   /* w47 P52 (profile builds only): where the draw entry's time goes - [0] shader path (C3 + C4a descriptors), [1] the rest, [2] draws */
    u64 dp0 = __builtin_ia32_rdtsc();
    if (g_ngf_shaders) ngf_shader_draw(c, kind, count, off, iaddr);
    u64 dp1 = __builtin_ia32_rdtsc(); __atomic_add_fetch(&g_w47_dp[0], dp1 - dp0, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_dp[2], 1, __ATOMIC_RELAXED);
#else
    if (g_ngf_shaders) ngf_shader_draw(c, kind, count, off, iaddr);
#endif
    d.kind = kind; d.prim = 0;   /* (R1-d: the raw primitive-type word is gone; the typed topology is in ts.topo; this record field has no reader) */ d.pad = 0; d.count = count; d.offset = off; d.idxaddr = iaddr; d.ninst = s->ninst;
    d.vs = s->vs; d.ps = s->ps; d.rt0 = s->rt[0]; d.depth = s->depth;
    d.cb = c->key; d.ibsz = s->idx_bufsize; d.flags = (s->vs_upd ? 8u : 0u) | (s->ps_upd ? 16u : 0u); d.ord = s->ord++; d.cc = 0; d.cen = 0; d.rf = 0; d.nrf = 0; if (g_ngf_desc) ngf_ce_draw_tag(&d.cc, &d.cen, &d.rf, &d.nrf);
    d.sp = 0; d.xi = 0; d.sv[0] = d.sv[1] = 0; if (g_ngf_c5_frame) d.xi = ngf_xi_take(); if (g_nsh_spipes) ngf_sp_take(&d.sp, d.sv);
#if NGF_PM4_COMPARE
    d.xc = g_ngf_desc ? nc_xc_take() : 0;
#endif
    if (kind < 3) __atomic_add_fetch(&g_ngf_kind_n[kind], 1, __ATOMIC_RELAXED);
    ngf_rec_put(c, &d);
#if NGF_PROF
    __atomic_add_fetch(&g_w47_dp[1], __builtin_ia32_rdtsc() - dp1, __ATOMIC_RELAXED);
#endif
}
/* the record into the current chunk's list (held back while the chunk is nearly full) */
static void ngf_rec_put(NgfCb *c, const NgfDraw *dp) {
    NgfSt *s = &c->st; NgfDraw d = *dp;
    u64 rem = 0, ok = c->key != 0;
    if (ok) { u64 end = w50_cbr(c->key, 8), cur = w50_cbr(c->key, 0x10); rem = end > cur ? (end - cur) >> 2 : 0; }   /* w50 DEFREC: the values at the call */
    if (!ok) __atomic_add_fetch(&g_ngf_nolist, 1, __ATOMIC_RELAXED);   /* unknown cb object: counted, not dereferenced */
    else if (rem < NGF_PEND_DW) {
        if (s->npend < NGF_PEND) { s->pend[s->npend++] = d; __atomic_add_fetch(&g_ngf_pend_n, 1, __ATOMIC_RELAXED); return; }
        __atomic_add_fetch(&g_ngf_pend_full, 1, __ATOMIC_RELAXED);
    }
    ngf_attach(c, s->begin, &d);
}
static u64 ngf_code(const u32 *r) { return r ? ((u64)r[0] | ((u64)(r[1] & 0xff) << 32)) << 8 : 0; }
static void ngf_sync(int w, u64 addr, u64 val) {
    NgfSync *y = &g_ngf_sync[w];
    if (g_ngf_s0) s0_ngf(w, addr);   /* w46_1 S0: w = S0_WDATA / S0_EOP / S0_WAIT / S0_EOS */
    feas_lock(&g_ngf_sync_lk);
    u32 n = y->n; int f = 0;
    for (u32 i = 0; i < n; i++) if (y->addr[i] == addr && y->val[i] == val) { f = 1; break; }
    if (!f && n < NGF_SYNC_SEEN) { y->addr[n] = addr; y->val[n] = val; y->n = n + 1; }
    feas_unlock(&g_ngf_sync_lk);
}

/* N64 recorder profile (dev measurement): cycles per phase, per entry kind and per thread, in per-thread slots (one writer each,
   no shared atomics). Phases: lookup (ngf_get), pending flush, key snapshot before, the entry's own work (incl. the C3 shader path
   for draws, which ngf_shader.c times separately), key snapshot after + compare. */
#ifndef NGF_PROF
#define NGF_PROF 0     /* N64: 1 = per-phase / per-kind / per-thread recorder profile (profile builds only) */
#endif
#ifndef NGF_TIMING
#if defined(UD_NO_E6)
#define NGF_TIMING 0   /* w50 (production): no QPC + global atomic add per library call (6 recording threads hammered g_ngf_ticks); the per-entry call report reads 0 */
#else
#define NGF_TIMING 1   /* N64: 0 = lean build: no QPC timing and no per-entry atomic call counter in the recorder (A/B measurements) */
#endif
#endif
enum { NGF_TP = 64, NGF_KN = 64 };
typedef struct { volatile u32 tid; u32 pad; u64 calls, tot, ph[5], kc[NGF_KN], kn[NGF_KN]; } NgfTp;
static NgfTp g_ngf_tp[NGF_TP]; static u64 g_ngf_tp_over, g_ngf_qpc_ns100;
static NgfTp *ngf_tp(void) {
    u32 t = GetCurrentThreadId(), h = (t * 2654435761u) >> 26;
    for (u32 i = 0; i < NGF_TP; i++, h = (h + 1) & (NGF_TP - 1)) {
        u32 v = __atomic_load_n(&g_ngf_tp[h].tid, __ATOMIC_ACQUIRE);
        if (v == t) return &g_ngf_tp[h];
        if (!v) { u32 z = 0; if (__atomic_compare_exchange_n(&g_ngf_tp[h].tid, &z, t, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) || z == t) return &g_ngf_tp[h]; }
    }
    return 0;
}
/* N68: NGF's own threads register a name, so the exit report can attribute per-thread CPU time (all threads of the process) */
typedef struct { volatile u32 tid; const char *name; u64 iters, sleeps, jobs, busy, cpu_sleep, cpu_job, cpu_rest; } NgfTag;   /* cpu_*: N71 the thread's OWN CPU time (100 ns) charged during the idle sleep / a work item / the rest of the loop */   /* N70: loop wake-ups, idle sleeps, work items, busy cycles (one writer each) */
static NgfTag g_ngf_tag[48]; static volatile u32 g_ngf_ntag;
static u64 g_ngf_cps;   /* (tentative: defined with the profile below) */
static NgfTag g_ngf_tag_sink;
__declspec(dllimport) void *WINAPI GetCurrentThread(void);
static u64 ngf_tcpu(void) { u64 c, x, k, u; extern int __stdcall GetThreadTimes(void *, u64 *, u64 *, u64 *, u64 *); return GetThreadTimes(GetCurrentThread(), &c, &x, &k, &u) ? k + u : 0; }   /* N71 */
static NgfTag *ngf_ttag(const char *name) { u32 i = __atomic_fetch_add(&g_ngf_ntag, 1, __ATOMIC_RELAXED); if (i < 48) { g_ngf_tag[i].name = name; __atomic_store_n(&g_ngf_tag[i].tid, GetCurrentThreadId(), __ATOMIC_RELEASE); return &g_ngf_tag[i]; } return &g_ngf_tag_sink; }
/* N70: contention of NGF's own locks: cycles waited and contended acquisitions (timed only when the first attempt fails) */
static u64 g_ngf_lkw[3], g_ngf_lkc[3];
static void ngf_lock_c(volatile u32 *l, int which) { if (!__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE)) return; u64 t = __builtin_ia32_rdtsc(); while (__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE)) { while (__atomic_load_n(l, __ATOMIC_RELAXED)) __builtin_ia32_pause(); } __atomic_add_fetch(&g_ngf_lkw[which], __builtin_ia32_rdtsc() - t, __ATOMIC_RELAXED); __atomic_add_fetch(&g_ngf_lkc[which], 1, __ATOMIC_RELAXED); }
__declspec(dllimport) int WINAPI GetThreadTimes(void *, u64 *, u64 *, u64 *, u64 *);
typedef struct { u32 size, usage, tid, pid; i32 bpri, dpri; u32 flags; } NgfThEnt;
static void ngf_thread_origin(u32 tid, char *out, u32 cap) {   /* N75: "module+0xoffset" of the thread's start address, "?" if unknown */
    static int (WINAPI *nqit)(void *, int, void *, u32, u32 *); static int (WINAPI *gmhx)(u32, const char *, void **); static u32 (WINAPI *gmfn)(void *, char *, u32); static int looked;
    if (!looked) { looked = 1; void *nt = GetModuleHandleA("ntdll.dll"), *k = GetModuleHandleA("kernel32.dll");
        if (nt) nqit = (int (WINAPI *)(void *, int, void *, u32, u32 *))GetProcAddress(nt, "NtQueryInformationThread");
        if (k) { gmhx = (int (WINAPI *)(u32, const char *, void **))GetProcAddress(k, "GetModuleHandleExA"); gmfn = (u32 (WINAPI *)(void *, char *, u32))GetProcAddress(k, "GetModuleFileNameA"); } }
    out[0] = '?'; out[1] = 0; if (!nqit || !gmhx || !gmfn) return;
    void *h = OpenThread(0x0040 /* THREAD_QUERY_INFORMATION */, 0, tid); if (!h) return;
    u64 start = 0; int st = nqit(h, 9 /* ThreadQuerySetWin32StartAddress */, &start, 8, 0); CloseHandle(h);
    if (st != 0 || !start) return;
    void *mod = 0; char path[300]; u32 k = 0;
    if (gmhx(0x4 | 0x2 /* FROM_ADDRESS | UNCHANGED_REFCOUNT */, (const char *)start, &mod) && mod && gmfn(mod, path, 299)) {
        const char *b = path; for (const char *q = path; *q; q++) if (*q == '\\' || *q == '/') b = q + 1;
        while (*b && k + 20 < cap) out[k++] = *b++;
    } else { const char *m = "(no module)"; while (*m && k + 20 < cap) out[k++] = *m++; mod = 0; }
    u64 off = start - (u64)mod; out[k++] = '+'; out[k++] = '0'; out[k++] = 'x';
    char hx[17]; int n = 0; do { hx[n++] = "0123456789abcdef"[off & 15]; off >>= 4; } while (off && n < 16);
    while (n && k + 1 < cap) out[k++] = hx[--n];
    out[k] = 0;
}
static void ngf_threads_report(u64 flips) {
    enum { MX = 512 }; static u32 tid[MX]; static u64 cpu[MX]; u32 n = 0; u64 all = 0, ngf = 0;
    void *sn = CreateToolhelp32Snapshot(4 /* TH32CS_SNAPTHREAD */, 0); if (!sn || sn == (void *)~0ull) return;
    NgfThEnt e; e.size = sizeof e; u32 me = GetCurrentProcessId();
    for (int ok = Thread32First(sn, &e); ok; e.size = sizeof e, ok = Thread32Next(sn, &e)) {
        if (e.pid != me || n >= MX) continue;
        void *h = OpenThread(0x0800 /* THREAD_QUERY_LIMITED_INFORMATION */, 0, e.tid); if (!h) continue;
        u64 c, x, k, u; if (GetThreadTimes(h, &c, &x, &k, &u)) { tid[n] = e.tid; cpu[n] = (k + u) / 10000; all += cpu[n]; n++; }
        CloseHandle(h);
    }
    CloseHandle(sn);
    for (u32 i = 0; i < n; i++) for (u32 j = i + 1; j < n; j++) if (cpu[j] > cpu[i]) { u64 t = cpu[i]; cpu[i] = cpu[j]; cpu[j] = t; u32 d = tid[i]; tid[i] = tid[j]; tid[j] = d; }
    say("    threads by CPU time (N68; ms user + kernel over the run, "); say_dec((i64)n); say(" threads, all "); say_dec((i64)all); say(" ms; NGF threads tagged):");
    for (u32 i = 0; i < n && i < 28; i++) { const char *nm = 0; for (u32 t = 0; t < g_ngf_ntag && t < 48; t++) if (g_ngf_tag[t].tid == tid[i]) nm = g_ngf_tag[t].name;
        char org[96]; ngf_thread_origin(tid[i], org, sizeof org);
        say(i % 2 ? " | " : "\n      "); say_dec((i64)tid[i]); say(nm ? " NGF:" : " "); say(nm ? nm : ""); say(" "); say_dec((i64)cpu[i]); say(" ["); say(org); say("]"); }
    say("\n      NGF threads (CPU ms / loop wake-ups / idle sleeps / work items / busy ms by cycle counter):");
    for (u32 t = 0; t < g_ngf_ntag && t < 48; t++) { NgfTag *g = &g_ngf_tag[t]; u64 c = 0; for (u32 i = 0; i < n; i++) if (tid[i] == g->tid) c = cpu[i];
        say(t % 3 ? " | " : "\n        "); say(g->name); say(" "); say_dec((i64)c); say(" / "); say_dec((i64)g->iters); say(" / "); say_dec((i64)g->sleeps); say(" / "); say_dec((i64)g->jobs); say(" / "); say_dec((i64)(g_ngf_cps ? g->busy * 1000 / g_ngf_cps : 0));
        say(" [own CPU ms in sleep "); say_dec((i64)(g->cpu_sleep / 10000)); say(", work "); say_dec((i64)(g->cpu_job / 10000)); say(", rest "); say_dec((i64)(g->cpu_rest / 10000)); say("]"); }
    { static const char *const ln[3] = {"NGF shader lock", "resource IR writer lock", "resource registry lock"};
      say("\n      lock contention (contended acquisitions / ms waited):"); for (int k = 0; k < 3; k++) { say(" | "); say(ln[k]); say(" "); say_dec((i64)g_ngf_lkc[k]); say(" / "); say_dec((i64)(g_ngf_cps ? g_ngf_lkw[k] * 1000 / g_ngf_cps : 0)); } }
    for (u32 i = 0; i < n; i++) for (u32 t = 0; t < g_ngf_ntag && t < 48; t++) if (g_ngf_tag[t].tid == tid[i]) ngf += cpu[i];
    say("\n      NGF-tagged threads together "); say_dec((i64)ngf); say(" ms ("); say_dec((i64)(flips ? ngf * 1000 / flips : 0)); say(" us / flip)\n");
}
/* ---- C4a-2 (--ngf-desc, MEASUREMENT ONLY): constant-engine RAM capture from the two Gnm calls (NGF_C4_DESCRIPTORS.md step 3) ----
   writeConstRam (0xe3a0; rdi = the constant command buffer, esi = CE RAM byte offset (4-aligned, <= 0xbfff), edx = dwords (<= 0x3000), offset + 4 * dwords <= 0xc000; from the
   disassembly: the function's own checks, a 2-dword header, and the returned pointer = the payload the CALLER fills; 0 when a check fails or the buffer cannot grow) and
   dumpConstRam (0xe240: rdi = ccb, rsi = destination, edx = offset, ecx = dwords) are the only inputs. No command-buffer packet is read: the payload pointer is the API's return value.
   Return value: the entry replaces the return address (the slot at P + 0x200, as ngf_res.c nr_hijack) with g_ngf_exit; the exit stub's handler reads rax and restores the address.
   The record is written BEFORE the address is replaced, lives in a per-thread table (one writer, no lock, no CAS after the thread's slot is claimed) and is removed only by the exit
   handler of the same slot, so an exit without a record cannot happen; when no record can be made (thread table or the thread's depth full, tail call, no state memory) the call is
   NOT hijacked and counted. One writer per ccb object is assumed (the recording thread); the snapshot table is shared (seqlock per entry). Counters are per thread, summed at report. */
enum { NGF_CE_RAM = 0xc000, NGF_CE_DEPTH = 4, NGF_CE_TH = 64 };
typedef struct { u64 ptr; u32 off, dw; } NgfCeP;
/* log / lh / ln: the game's write calls since this ccb's init (newest at lh - 1); cur_*: the chunk the ccb object pointed at for its latest dump, dumps recorded in it */
typedef struct { u64 cur_chunk; u32 cur_n, cur_pad; NgfCeP *log; u32 lh, ln; } NgfCe;
enum { NGF_R2_LOG = 4096 };
typedef struct { u64 slot, ret; NgfCe *ce; u32 off, dw; } NgfCeRec;
typedef struct {
    volatile u32 tid, depth; u64 *r2b; NgfCeRec rec[NGF_CE_DEPTH]; NgfCe *last_e; u64 dc_cc; u32 dc_fl, dc_pad; u32 nref, ref_over; struct { u64 gseq; u32 boff, dw, type, mh, sc, js; } ref[32]; u64 xc; u32 sp, xi; u64 sv[2];   /* C4a-3: this draw's CE-backed binding refs (collected in nsh_dc_draw) */   /* dc_*: the dump backing this draw's first CE-page table read (C4a-3) */   /* last_e: this thread's latest dumping ccb (C4a-3) */
    u64 cyc, wr_calls, wr_bad, wr_cap, wr_full, wr_tail, wr_nostate, wr_null, wr_stale, wr_unal;   /* from cyc on: only u64 (summed at report; d_max is a maximum) */
    u64 d_calls, d_bad, d_range, d_nostate, d_ok, d_bytes, d_max, d_cov, d_unc, d_unc_dumps, d_unal, ini_calls;
} NgfCeTh;
/* C4a-3 (dev, --ngf-desc): every dump's identity -> where its words come from (runs of the writeConstRam payload addresses
   the game was given). Read at NGF's handling of the game's submit, when the payload is final. Data only. */
enum { NGF_DR_N = 1 << 15, NGF_DS_N = 1 << 18, NGF_RF_N = 1 << 21 };
typedef struct { volatile u64 gseq; u64 dst, seg0; u32 dw, nseg; } NgfDRec;
typedef struct { u64 src; u32 d0, n; } NgfDSeg;   /* dump dwords [d0, d0 + n) come from src (0 = not written since init) */
typedef struct { u64 gseq; u32 boff, dw, type, mh, sc, js; } NgfRef;   /* sc / js (C4c-2): record-time canonical shape, binding index | stage << 8 */   /* a binding's words: dump gseq at byte offset boff; mh = hash of what memory held at record time */
static NgfDRec g_ngf_dr[NGF_DR_N]; static NgfDSeg g_ngf_ds[NGF_DS_N]; static NgfRef *volatile g_ngf_rf; static volatile u64 g_ngf_ds_head, g_ngf_rf_head, g_ngf_dr_long, g_ngf_rf_over, g_ngf_rf_draws;
static NgfCeTh g_ngf_ceth[NGF_CE_TH]; static NgfCeTh g_ngf_ceth_sink; static volatile u64 g_ngf_ce_nothr;
static NgfCe *g_ngf_ces[NGF_CB_MAX]; static u8 *g_ngf_exit;
static NgfCeTh *ngf_ceth(void) {
    u32 t = GetCurrentThreadId(), h = (t * 2654435761u) >> 26;
    for (u32 i = 0; i < NGF_CE_TH; i++, h = (h + 1) & (NGF_CE_TH - 1)) {
        u32 v = __atomic_load_n(&g_ngf_ceth[h].tid, __ATOMIC_ACQUIRE);
        if (v == t) return &g_ngf_ceth[h];
        if (!v) { u32 z = 0; if (__atomic_compare_exchange_n(&g_ngf_ceth[h].tid, &z, t, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) || z == t) return &g_ngf_ceth[h]; }
    }
    return 0;
}
static NgfCe *ngf_ce_state(const NgfCb *c) {   /* the host CE array of this ccb object, allocated on first use (0 = allocation failed) */
    u32 ix = (u32)(c - g_ngf_cb); if (ix >= NGF_CB_MAX) return 0;
    NgfCe *e = __atomic_load_n(&g_ngf_ces[ix], __ATOMIC_ACQUIRE); if (e) return e;
    e = (NgfCe *)malloc(sizeof(NgfCe)); if (!e) return 0;
    mem_fill(e, 0, sizeof(NgfCe)); NgfCe *z = 0;
    if (!__atomic_compare_exchange_n(&g_ngf_ces[ix], &z, e, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) { free(e); return z; }   /* w50 DEFREC: the call and a replay may ask at once */
    return e;
}
/* R2 (NGF_C4_DESCRIPTORS.md "R2"): a dumped table's dwords come from the game's own write calls of this command
   buffer since its init: per dword, the payload of the NEWEST write call covering its offset (a payload not readable at the
   dump supplies nothing). No copy of the data, no constant-RAM image: only the API records. Counters: [0 dumps resolved,
   1 dwords resolved, 2 dwords with no write, 3 log overflow dumps] */
static volatile u64 g_ngf_r2s[4];
static void ngf_r2_log(NgfCe *e, u64 ptr, u32 off, u32 dw) {
    if (!e->log) { e->log = (NgfCeP *)malloc(sizeof(NgfCeP) * NGF_R2_LOG); if (!e->log) return; }
    NgfCeP *q = &e->log[e->lh & (NGF_R2_LOG - 1)]; q->ptr = ptr; q->off = off; q->dw = dw; e->lh++; e->ln++;
}
static u32 ngf_r2_resolve(NgfCe *e, NgfCeTh *th, u32 off, u32 dw, u64 *out) {   /* out[i] = payload address of dump dword i (0: none); returns dwords resolved */
    for (u32 i = 0; i < dw; i++) out[i] = 0;
    u32 need = dw, d0 = off >> 2, n = e->ln < NGF_R2_LOG ? e->ln : NGF_R2_LOG;
    for (u32 k = 0; k < n && need; k++) { const NgfCeP *q = &e->log[(e->lh - 1 - k) & (NGF_R2_LOG - 1)];
        u32 q0 = q->off >> 2, q1 = q0 + q->dw; if (q1 <= d0 || q0 >= d0 + dw || !q->dw) continue;
        if (!mem_ok(q->ptr, 4ull * q->dw)) continue;
        u32 a = q0 > d0 ? q0 : d0, b = q1 < d0 + dw ? q1 : d0 + dw;
        for (u32 d = a; d < b; d++) if (!out[d - d0]) { out[d - d0] = q->ptr + 4ull * (d - q0); need--; } }
    __atomic_add_fetch(&g_ngf_r2s[0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_ngf_r2s[1], dw - need, __ATOMIC_RELAXED); __atomic_add_fetch(&g_ngf_r2s[2], need, __ATOMIC_RELAXED);
    if (need && e->ln > NGF_R2_LOG) __atomic_add_fetch(&g_ngf_r2s[3], 1, __ATOMIC_RELAXED);
    (void)th; return dw - need;
}
static void ngf_ce_init(const NgfCb *c) {   /* init of a command buffer object: forget the write calls recorded so far */
    NgfCe *e = g_ngf_ces[(u32)(c - g_ngf_cb)]; if (!e) return;
    u64 t0 = __builtin_ia32_rdtsc(); NgfCeTh *th = ngf_ceth(); if (!th) th = &g_ngf_ceth_sink;
    th->ini_calls++; e->ln = 0;   /* R2: a command buffer's write calls start again at its init */
    /* (w50 N1: CEFILL earlier-write hook removed) */
    th->cyc += __builtin_ia32_rdtsc() - t0;
}
static void ngf_ce_write(u64 *P, const NgfCb *c, u32 off, u32 dw) {   /* writeConstRam entry */
    u64 t0 = __builtin_ia32_rdtsc(); NgfCeTh *th = ngf_ceth();
    if (!th) { __atomic_add_fetch(&g_ngf_ce_nothr, 1, __ATOMIC_RELAXED); return; }
    th->wr_calls++;
    if (!g_ngf_exit) { th->wr_nostate++; goto out; }   /* no exit stub: never hijack */
    if ((off & 3) || off > 0xbfff || dw > 0x3000 || (u64)off + 4ull * dw > NGF_CE_RAM) { th->wr_bad++; if (off & 3) th->wr_unal++; goto out; }   /* the function's own checks fail: it returns 0 */
    { u64 *slot = (u64 *)((u8 *)P + 0x200);
      if (*slot == (u64)g_ngf_exit) { th->wr_tail++; goto out; }   /* a tail call from a hijacked caller: its own record is still pending */
      u32 d = th->depth;
      if (d >= NGF_CE_DEPTH) {   /* purge records of frames below this one (dead: the stack grows down), then retry once */
          while (d && th->rec[d - 1].slot < (u64)slot) { d--; th->wr_stale++; }
          th->depth = d;
          if (d >= NGF_CE_DEPTH) { th->wr_full++; goto out; } }
      NgfCe *e = ngf_ce_state(c); if (!e) { th->wr_nostate++; goto out; }
      NgfCeRec *r = &th->rec[d]; r->slot = (u64)slot; r->ret = *slot; r->ce = e; r->off = off; r->dw = dw;
      th->depth = d + 1;
      __atomic_store_n(slot, (u64)g_ngf_exit, __ATOMIC_RELEASE);   /* only now: the record is complete */
      th->wr_cap++; }
out:
    th->cyc += __builtin_ia32_rdtsc() - t0;
}
static int w50_dr_r2(NgfCe *e, u64 pl, u32 off, u32 dw);   /* w50 DEFREC */
static void ngf_ce_exit_probe(u64 *P, u32 id) {   /* the exit stub's handler: P[32 + 14] = rax = the payload pointer */
    (void)id; u64 t0 = __builtin_ia32_rdtsc(); u64 *slot = (u64 *)((u8 *)P + 0x200); NgfCeRec r = {0, 0, 0, 0, 0}; int ok = 0;
    NgfCeTh *th = ngf_ceth();
    if (th) for (u32 i = th->depth; i > 0; i--) if (th->rec[i - 1].slot == (u64)slot) { r = th->rec[i - 1]; for (u32 k = i; k < th->depth; k++) th->rec[k - 1] = th->rec[k]; th->depth--; ok = 1; break; }
    if (!ok) for (u32 t = 0; t < NGF_CE_TH && !ok; t++) { NgfCeTh *o = &g_ngf_ceth[t]; for (u32 i = o->depth; i > 0 && i <= NGF_CE_DEPTH; i--) if (o->rec[i - 1].slot == (u64)slot) { r = o->rec[i - 1]; o->rec[i - 1].slot = 0; ok = 1; break; } }   /* (not expected: the thread changed inside the call) */
    if (!ok) { say("\n*** ngf-desc: CE exit stub without a record for return slot "); say_hex((u64)slot); say(" - cannot return safely, stopping\n"); plat_log_flush(0, 2000, 1); plat_exit(23); return; }   /* unreachable by construction */
    *slot = r.ret;
    if (!th) th = &g_ngf_ceth_sink;
    u64 pl = P[32 + 14];
    if (!pl) th->wr_null++;
    else {
        NgfCe *e = r.ce;
        if (!w50_dr_r2(e, pl, r.off, r.dw)) ngf_r2_log(e, pl, r.off, r.dw);   /* R2: the game's write call, as given (w50 DEFREC: in order through the thread's log) */
    /* (w50 N1: CEFILL earlier-write hook removed) */
    }
    th->cyc += __builtin_ia32_rdtsc() - t0;
}
static void ngf_ce_dump_c(const NgfCb *c, u64 dst, u32 off, u32 dw) {   /* dumpConstRam entry (g_ngf_desc) */
    u64 t0 = __builtin_ia32_rdtsc(); NgfCeTh *th = ngf_ceth(); if (!th) th = &g_ngf_ceth_sink;
    th->d_calls++;
    u64 gs = 0; ngf_ce_dump(dst, off, dw, &gs);   /* argument counters + the 64-byte line index */
    if (!dst || !dw || dw > 0x3000) { th->d_bad++; goto out; }
    if (off > 0xbfff || (u64)off + 4ull * dw > NGF_CE_RAM) { th->d_range++; goto out; }   /* the function emits a 0-dword dump here */
    if (off & 3) th->d_unal++;
    { NgfCe *e = ngf_ce_state(c); if (!e) { th->d_nostate++; goto out; }
      u32 bytes = 4 * dw;
      if (!th->r2b) th->r2b = (u64 *)malloc(8ull * 0x3000);
      u64 *r2 = th->r2b; if (!r2) { th->d_nostate++; goto out; }
      u32 cov = ngf_r2_resolve(e, th, off, dw, r2);   /* R2: the sources from the write calls */
      { u64 ch = w50_cbr_ok(c->key) ? w50_cbr(c->key, 0) : 0; if (ch != e->cur_chunk) { e->cur_chunk = ch; e->cur_n = 0; } e->cur_n++; th->last_e = e; }
      th->d_ok++; th->d_bytes += bytes; if (bytes > th->d_max) th->d_max = bytes;
      th->d_cov += 4ull * cov; th->d_unc += 4ull * (dw - cov); if (cov < dw) th->d_unc_dumps++;
    /* (w50 N1: CEFILL earlier-write hook removed) */
      {   /* C4a-3 dump record: runs of source payload addresses over [off, off + 4 dw) */
          const u64 *sr = r2; u32 ns = 0;
          for (u32 i = 0; i < dw; i++) if (!i || sr[i] != (sr[i - 1] ? sr[i - 1] + 4 : 0) || (!sr[i] != !sr[i - 1])) ns++;
          if (ns > 64) __atomic_add_fetch(&g_ngf_dr_long, 1, __ATOMIC_RELAXED);
          else { u64 b = __atomic_fetch_add(&g_ngf_ds_head, ns, __ATOMIC_RELAXED); u32 k = 0;
              for (u32 i = 0; i < dw; i++) { if (!i || sr[i] != (sr[i - 1] ? sr[i - 1] + 4 : 0) || (!sr[i] != !sr[i - 1])) { NgfDSeg *g = &g_ngf_ds[(b + k++) & (NGF_DS_N - 1)]; g->src = sr[i]; g->d0 = i; g->n = 1; } else g_ngf_ds[(b + k - 1) & (NGF_DS_N - 1)].n++; }
              NgfDRec *r = &g_ngf_dr[gs & (NGF_DR_N - 1)]; __atomic_store_n(&r->gseq, 0, __ATOMIC_RELAXED); __atomic_thread_fence(__ATOMIC_RELEASE);
              r->dst = dst; r->seg0 = b; r->dw = dw; r->nseg = ns; __atomic_store_n(&r->gseq, gs, __ATOMIC_RELEASE); } } }
out:
    th->cyc += __builtin_ia32_rdtsc() - t0;
}
static int ngf_r2_find(u64 addr, u64 bytes, u64 *gseq, u64 *base) {   /* R2: the latest dump whose destination holds [addr, addr + bytes) */
    int lh = ngf_cel_slot((addr >> 6) + 1, 0); if (lh < 0) return 0;
    u64 q = __atomic_load_n(&g_ngf_cel_seq[lh], __ATOMIC_ACQUIRE); if (!q) return 0;
    const NgfDRec *r = &g_ngf_dr[q & (NGF_DR_N - 1)]; if (__atomic_load_n(&r->gseq, __ATOMIC_ACQUIRE) != q) return 0;
    u64 rd = r->dst, rb = 4ull * r->dw; if (addr < rd || addr + bytes > rd + rb) return 0;
    *gseq = q; *base = rd; return 1;
}
/* w60_137 (--ngf-c5-cepay): the words of a CE-backed binding as the game supplied them - its writeConstRam payload, found through
   the R2 dump record (dump dwords -> payload addresses). Record time: the destination memory still holds an older dump (the dump
   is written when the GPU runs the list); the payload is the game's own data, given to the API before the draw. No CE model. */
typedef struct { u64 cb, a[5], draws; } NgfDmaP;   /* w60_160 (--ngf-c5-dmaprobe): esi, rdx, ecx, r8, r9 as the game passed them */
static NgfDmaP g_ngf_dmap[64]; static volatile u32 g_ngf_ndmap, g_ngf_ndma_all;
/* n320 DMAHIST (diagnostic build only, 23 Dec; user report D8): every dmaData call of the game by destination kind, and for MEMORY destinations a table by
   (destination address, bytes, source kind): count, first / last flip, last source word. Measurement only - nothing is executed from it. Question: does the
   game clear render-target memory (the dialogue cards at 0x237600000 / 0x237800000) with a GPU memory fill that NGF does not replay? */
typedef struct { u64 dst, src; u32 bytes, dsel, ssel, n, f0, f1; } N320Dma;
static N320Dma g_n320_dma[384]; static volatile u32 g_n320_dman, g_n320_dmalk; static volatile u64 g_n320_dmac[8];
/* n320 RTINFO (diagnostic): the colour-target descriptors the game binds (setRenderTarget's register words: 4 = CB_COLOR_INFO with FAST_CLEAR bit 13, COMPRESSION bit 14,
   BLEND_CLAMP bit 15, BLEND_BYPASS bit 16; 7 = CMASK address >> 8; 11 / 12 = clear words) for the dialogue cards and for every target with one of those bits set. */
typedef struct { u32 w[13], n, f0, f1; } N320Rt; static N320Rt g_n320_rt[192]; static volatile u32 g_n320_rtn, g_n320_rtlk; static volatile u64 g_n320_rtc[4];
static void n320_rt_note(const u32 *rt) {
    if (!rt || !rt[0]) return; u64 base = (u64)rt[0] << 8; u32 bits = (rt[4] >> 13) & 0xF, card = base == 0x237600000ull || base == 0x237800000ull || n321_is_card(base);
    __atomic_add_fetch(&g_n320_rtc[0], 1, __ATOMIC_RELAXED); if (bits & 1) __atomic_add_fetch(&g_n320_rtc[1], 1, __ATOMIC_RELAXED); if (bits & 8) __atomic_add_fetch(&g_n320_rtc[2], 1, __ATOMIC_RELAXED);
    if ((!card && !bits) || !mem_ok((u64)rt, 52)) return; u32 fl = (u32)g_ngf_flips; while (__atomic_exchange_n(&g_n320_rtlk, 1, __ATOMIC_ACQUIRE)) {}
    u32 n = g_n320_rtn, i = 0; for (; i < n; i++) if (g_n320_rt[i].w[0] == rt[0] && g_n320_rt[i].w[4] == rt[4] && g_n320_rt[i].w[7] == rt[7] && g_n320_rt[i].w[1] == rt[1]) break;
    if (i == n && n < 192) { for (u32 k = 0; k < 13; k++) g_n320_rt[n].w[k] = rt[k]; g_n320_rt[n].n = 0; g_n320_rt[n].f0 = fl; g_n320_rtn = n + 1; }
    if (i < 192) { g_n320_rt[i].n++; g_n320_rt[i].f1 = fl; } else __atomic_add_fetch(&g_n320_rtc[3], 1, __ATOMIC_RELAXED);
    __atomic_store_n(&g_n320_rtlk, 0, __ATOMIC_RELEASE); }
static void n320_dma_note(u32 dsel, u64 dst, u32 ssel, u64 src, u32 bytes) {
    u32 dk = dsel & 3, mem = dk == 0 || dk == 3; __atomic_add_fetch(&g_n320_dmac[mem ? 0 : dk == 1 ? 1 : 2], 1, __ATOMIC_RELAXED); if (!mem) return;
    __atomic_add_fetch(&g_n320_dmac[(ssel & 3) == 2 ? 4 : 5], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_n320_dmac[(ssel & 3) == 2 ? 6 : 7], bytes, __ATOMIC_RELAXED);
    u32 fl = (u32)g_ngf_flips; while (__atomic_exchange_n(&g_n320_dmalk, 1, __ATOMIC_ACQUIRE)) {}
    u32 n = g_n320_dman, i = 0; for (; i < n; i++) if (g_n320_dma[i].dst == dst && g_n320_dma[i].bytes == bytes && g_n320_dma[i].ssel == ssel) break;
    if (i == n && n < 384) { g_n320_dma[n].dst = dst; g_n320_dma[n].bytes = bytes; g_n320_dma[n].ssel = ssel; g_n320_dma[n].dsel = dsel; g_n320_dma[n].f0 = fl; g_n320_dma[n].n = 0; g_n320_dman = n + 1; }
    if (i < 384) { g_n320_dma[i].n++; g_n320_dma[i].f1 = fl; g_n320_dma[i].src = src; } else __atomic_add_fetch(&g_n320_dmac[3], 1, __ATOMIC_RELAXED);
    __atomic_store_n(&g_n320_dmalk, 0, __ATOMIC_RELEASE); }
static volatile u64 g_ngf_cep[4];   /* resolved, differ from the destination memory, not resolvable (destination memory used), dump record replaced */
static int ngf_r2_payload(u64 gseq, u32 boff, u32 dw, u32 *w) {
    const NgfDRec *r = &g_ngf_dr[gseq & (NGF_DR_N - 1)];
    if (__atomic_load_n(&r->gseq, __ATOMIC_ACQUIRE) != gseq) return -1;
    u64 seg0 = r->seg0; u32 nseg = r->nseg, rdw = r->dw;
    if (__atomic_load_n(&g_ngf_ds_head, __ATOMIC_RELAXED) - seg0 > NGF_DS_N) return -1;
    u32 v[8], d0 = boff >> 2; if (dw > 8) return 0;
    for (u32 t = 0; t < dw; t++) { u32 dd = d0 + t; if (dd >= rdw) return 0;
        const NgfDSeg *g = 0; for (u32 k = 0; k < nseg; k++) { const NgfDSeg *c = &g_ngf_ds[(seg0 + k) & (NGF_DS_N - 1)]; if (dd >= c->d0 && dd < c->d0 + c->n) { g = c; break; } }
        if (!g || !g->src) return 0; u64 a = g->src + 4ull * (dd - g->d0); if (!mem_ok(a, 4)) return 0; v[t] = *(const u32 *)a; }
    if (__atomic_load_n(&r->gseq, __ATOMIC_ACQUIRE) != gseq) return -1;
    for (u32 t = 0; t < dw; t++) w[t] = v[t];
    return 1;
}
static void ngf_ce_ref_add(u64 gseq, u32 boff, u32 dw, u32 type, u32 mh, u32 sc, u32 js) {   /* C4a-3: called from nsh_dc_draw for a CE-backed binding */
    NgfCeTh *th = ngf_ceth(); if (!th) return;
    if (th->nref >= 32) { th->ref_over++; __atomic_add_fetch(&g_ngf_rf_over, 1, __ATOMIC_RELAXED); return; }
    th->ref[th->nref].gseq = gseq; th->ref[th->nref].boff = boff; th->ref[th->nref].dw = dw; th->ref[th->nref].type = type; th->ref[th->nref].mh = mh; th->ref[th->nref].sc = sc; th->ref[th->nref].js = js; th->nref++;
}
static void ngf_sp_set(u32 sp, const u64 *sv) { NgfCeTh *th = ngf_ceth(); if (!th) return; th->sp = sp; th->sv[0] = sv ? sv[0] : 0; th->sv[1] = sv ? sv[1] : 0; }   /* C4c-2: nsh_dc_draw -> this thread's next draw record */
static void ngf_sp_take(u32 *sp, u64 *sv) { NgfCeTh *th = ngf_ceth(); if (!th) return; *sp = th->sp; sv[0] = th->sv[0]; sv[1] = th->sv[1]; th->sp = 0; }
static void ngf_xi_set(u32 xi) { NgfCeTh *th = ngf_ceth(); if (th) th->xi = xi; }   /* C5: ngf_c5.c (record made in nsh_dc_draw) -> this thread's draw */
static u32 ngf_xi_take(void) { NgfCeTh *th = ngf_ceth(); if (!th) return 0; u32 v = th->xi; th->xi = 0; return v; }
static void ngf_ce_draw_tag(u64 *cc, u32 *cen, u64 *rf, u32 *nrf) { NgfCeTh *th = ngf_ceth(); if (!th) return;
    *cc = th->dc_cc; *cen = th->dc_fl; th->dc_cc = 0;
    if (th->nref) {   /* the draw's refs, contiguous in the global ring (rf = index + 1) */
        if (!g_ngf_rf) { NgfRef *n = (NgfRef *)malloc(sizeof(NgfRef) * NGF_RF_N); if (n) { NgfRef *z = 0; if (!__atomic_compare_exchange_n(&g_ngf_rf, &z, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) free(n); } }
        if (g_ngf_rf) { u64 b = __atomic_fetch_add(&g_ngf_rf_head, th->nref, __ATOMIC_RELAXED);
            for (u32 i = 0; i < th->nref; i++) { NgfRef *q = &g_ngf_rf[(b + i) & (NGF_RF_N - 1)]; q->gseq = th->ref[i].gseq; q->boff = th->ref[i].boff; q->dw = th->ref[i].dw; q->type = th->ref[i].type; q->mh = th->ref[i].mh; q->sc = th->ref[i].sc; q->js = th->ref[i].js; }
            *rf = b + 1; *nrf = th->nref; __atomic_add_fetch(&g_ngf_rf_draws, 1, __ATOMIC_RELAXED); }
        th->nref = 0; }
}   /* N97: the chunk of the dump that backs the draw's table words (by address), its flip */
static void ngf_r2_report(void) {
    const volatile u64 *v = g_ngf_r2s;
    say("      R2 native descriptor tables: dumps resolved from write calls "); say_dec((i64)v[0]); say(", dwords "); say_dec((i64)v[1]); say(" (no write "); say_dec((i64)v[2]); say(", log overflow dumps "); say_dec((i64)v[3]); say(")\n");
}
static void ngf_ce_report(u64 flips) {
    ngf_r2_report();
    NgfCeTh a; u64 *pa = (u64 *)&a.cyc, *pb; mem_fill(&a, 0, sizeof a);
    u32 nf = (u32)((sizeof(NgfCeTh) - __builtin_offsetof(NgfCeTh, cyc)) / 8);
    for (u32 t = 0; t <= NGF_CE_TH; t++) { NgfCeTh *o = t < NGF_CE_TH ? &g_ngf_ceth[t] : &g_ngf_ceth_sink; pb = (u64 *)&o->cyc;
        for (u32 i = 0; i < nf; i++) { if (&pa[i] == &a.d_max) { if (pb[i] > pa[i]) pa[i] = pb[i]; } else pa[i] += pb[i]; } }
    u64 fl = flips ? flips : 1, cps = g_ngf_cps ? g_ngf_cps : 1;
    say("      CE capture (C4a-2, host CE RAM per ccb; measurement): writeConstRam calls "); say_dec((i64)a.wr_calls); say(": payload pointer captured "); say_dec((i64)a.wr_cap);
    say(", not hijacked: arguments fail the function's own checks (it returns 0) "); say_dec((i64)a.wr_bad); say(" (offset not 4-aligned "); say_dec((i64)a.wr_unal);
    say("), thread's record table full "); say_dec((i64)a.wr_full); say(", tail call "); say_dec((i64)a.wr_tail); say(", no CE state memory "); say_dec((i64)a.wr_nostate); say(", no thread slot "); say_dec((i64)g_ngf_ce_nothr);
    say("; hijacked but returned null "); say_dec((i64)a.wr_null); say("; stale records purged "); say_dec((i64)a.wr_stale);
    { u64 ok = a.wr_calls - a.wr_bad; say("; argument sanity (offset 4-aligned and <= 0xbfff, dwords <= 0x3000, offset + 4 dwords <= 0xc000) "); say_dec((i64)ok); say(" of "); say_dec((i64)a.wr_calls); say(" ("); feas_pct(ok, a.wr_calls); say(")\n"); }
    say("      init calls on a ccb with CE state "); say_dec((i64)a.ini_calls); say("\n");
    say("      CE dumps seen "); say_dec((i64)a.d_calls); say(" (bad arguments "); say_dec((i64)a.d_bad); say(", offset out of range "); say_dec((i64)a.d_range); say(", no CE state memory "); say_dec((i64)a.d_nostate); say(", offset not 4-aligned (processed) "); say_dec((i64)a.d_unal);
    say("), captured "); say_dec((i64)a.d_ok); say(": dumped bytes covered by writes since this ccb's init "); say_dec((i64)a.d_cov); say(" ("); feas_pct(a.d_cov, a.d_cov + a.d_unc);
    say("), relying on CE contents from before this command buffer "); say_dec((i64)a.d_unc); say(" ("); feas_pct(a.d_unc, a.d_cov + a.d_unc); say("); dumps with any uncovered byte "); say_dec((i64)a.d_unc_dumps); say(" of "); say_dec((i64)a.d_ok);
    say(" ("); feas_pct(a.d_unc_dumps, a.d_ok); say(")\n");
    say("      dumped bytes per flip "); say_dec((i64)(a.d_bytes / fl)); say(", largest dump "); say_dec((i64)a.d_max); say(" bytes\n");
    say("      line table full "); say_dec((i64)g_ngf_cel_over); say(", dumps > 64 lines (tail not tracked) "); say_dec((i64)g_ngf_cel_long); say("\n");
    say("      CPU of the CE work (cycle counter: writeConstRam entry + exit, dumps): total "); say_dec((i64)(a.cyc * 1000 / cps)); say(" ms, "); say_dec((i64)(a.cyc * 1000000 / cps / fl)); say(" us per flip\n");
}
static void ngf_probe_do(u64 *P, u32 id, u32 drf) {
    u64 r0 = NGF_PROF ? __builtin_ia32_rdtsc() : 0, rp[5] = {0, 0, 0, 0, 0}, rl = r0;
    u64 t0 = NGF_TIMING ? plat_ticks() : 0;
    if (id >= NGF_NENT) return;
    if (NGF_TIMING) __atomic_add_fetch(&g_ngf_calls[id], 1, __ATOMIC_RELAXED);
    u8 kind = g_ngf_ent[id].kind;
    u64 cb = P[32 + R_DI]; u32 a1 = (u32)P[32 + R_SI], a2 = (u32)P[32 + R_DX], a3 = (u32)P[32 + R_CX];
    if (g_ngf_lmeas && kind != K_FETCHGEN) ngf_lm_note(cb, id, a1);   /* w50 stage 0 (dev, read-only) */
    if (kind == K_FETCHGEN) {   /* rdi = destination (embedded data), rsi = info struct: counted; no GCN emission by NGF */
        u64 info = P[32 + R_SI]; g_ngf_fetch_n++; g_ngf_fetch_last = info; if (g_ngf_shaders) ngf_shader_fetch_invalidate(P[32 + R_DI]);
        feas_lock(&g_ngf_sync_lk); { int f = 0; for (u64 i = 0; i < g_ngf_fetch_distinct && i < 16; i++) if (g_ngf_fetch_seen[i] == info) f = 1; if (!f && g_ngf_fetch_distinct < 16) g_ngf_fetch_seen[g_ngf_fetch_distinct++] = info; } feas_unlock(&g_ngf_sync_lk);
        goto done;
    }
    NgfCb *c = ngf_get(cb);
    if (NGF_PROF) { u64 r = __builtin_ia32_rdtsc(); rp[0] = r - rl; rl = r; }
    if (!c || !c->key) { __atomic_add_fetch(&g_ngf_nolist, 1, __ATOMIC_RELAXED); goto done; }
    NgfSt *s = &c->st;
    if (kind == K_INIT) { if (g_ngf_desc) ngf_ce_init(c); if (s->npend) ngf_pend_flush(c, w50_cbr(cb, 0)); ngf_reset(c, P[32 + R_SI]); s->touch = t0; goto done; }
    { u64 nb = w50_cbr(cb, 0); if (s->npend) ngf_pend_flush(c, nb); s->begin = nb; s->touch = t0; }
    if (NGF_PROF) { u64 r = __builtin_ia32_rdtsc(); rp[1] = r - rl; rl = r; }
    /* N66: each key setter compares the fields it writes and marks the key block it changed (A vs / ps / rt / depth, B typed render state ts,
       C typed shader-stage state sh, D depth bounds / polygon offset); the generation goes up
       only on a real change (N43 rule), and the draw path re-hashes only the marked blocks. Replaces the N43 copy + compare of all
       blocks (2 x ~480 bytes per key setter call). */
    int keyk = (int)((NGF_KEYMASK >> kind) & 1); u32 kd = 0;
    #define KSET(f, v, b) do { __typeof__(f) kv_ = (v); if ((f) != kv_) { (f) = kv_; kd |= (b); } } while (0)
    enum { KA = 1, KB = 2, KC = 4, KD = 8 };   /* key blocks (NGF_KB_A..D above): A vs / ps / rt / depth, B ts, C sh, D depth bounds + polygon offset */
    #define TY(call) do { NgfTs t0_ = s->ts; call; if (ngf_ts_ne(&t0_, &s->ts)) kd |= KB; } while (0)   /* R1-a (R1-d: always) */
    #define TYD(call) do { NgfSh h0_ = s->sh; call; if (ngf_sh_ne(&h0_, &s->sh)) kd |= KC; } while (0)   /* R1-b (R1-d: always) */
    switch (kind) {
    case K_CE_DUMP: if (g_ngf_s0) s0_ngf(S0_CEDUMP, P[32 + R_SI]);   /* w46_1 S0 */
        s->ce_dump_n++; s->ce_dump_b += 4ull * (a3 <= 0x3000 ? a3 : 0); if (g_ngf_desc) ngf_ce_dump_c(c, P[32 + R_SI], a2, a3); break;
    case K_CE_WRITE: s->ce_wr_n++; s->ce_wr_b += 4ull * (a2 <= 0x3000 ? a2 : 0); if (g_ngf_desc && !(drf & 1)) ngf_ce_write(P, c, a1, a2); break;   /* w50 DEFREC: drf 1 = the hijack ran at the call (w50_dr_probe) */
    case K_CBMASK: TY(for (int r_ = 0; r_ < 8; r_++) s->ts.wmask[r_] = (u8)((a1 >> (4 * r_)) & 0xF)); break;
    case K_BLEND: if (a1 < 8) TY(ngf_ty_blend(&s->ts, a1, a2)); break;
    case K_BLENDCOL: for (int i = 0; i < 4; i++) { u32 b = (u32)P[2 * i]; mem_copy(&s->dyn.blend_const[i], &b, 4); } s->dyn.set |= 1; break;   /* C5 T7: setBlendColor(r, g, b, a) floats -> typed dynamic state */
    case K_STENREF: TY(s->ts.st_rmask = (u8)(a1 >> 8); s->ts.st_wmask = (u8)(a1 >> 16)); s->dyn.st_ref = (u8)a1; s->dyn.st_opval = (u8)(a1 >> 24); s->dyn.set |= 2; break;   /* C5 T7: StencilControl {test value, mask, write mask, op value}; the masks stay in key block B, the values are dynamic */
    case K_CBCTL: TY(ngf_ty_cbctl(&s->ts, a1, a2)); break;
    case K_DSCTL: TY(ngf_ty_dsctl(&s->ts, a1)); break;
    case K_STENOP: TY(ngf_ty_stenop(&s->ts, a1)); break;
    case K_DCLEAR: TY(s->ts.dclear = (u32)P[0]); break;
    case K_SCLEAR: TY(s->ts.sclear = (u8)a1); break;
    case K_RT: { const u32 *rt = (const u32 *)P[32 + R_DX]; n320_rt_note(rt);   /* n320 RTINFO (diagnostic) */
        if (a1 < 8) { KSET(s->rt[a1], rt && rt[0] ? (u64)rt[0] << 8 : 0, KA);
        u32 tw = 0, th = 0; if (rt && rt[0]) { tw = ((rt[1] & 0x7FF) + 1) * 8; th = (u32)((((u64)(rt[2] & 0x3FFFFF) + 1) * 64) / tw); }   /* w60_130: typed size */
        s->rtw[a1] = tw; s->rth[a1] = th;
        if (g_ngf_c5_frame) KSET(s->rtfmt[a1], rt && rt[0] ? udr_cb_format(rt[4]) : 0, KA);
        if (g_w12_census && rt && rt[0]) { u32 v_ = rt[3], s0_ = v_ & 0x7FF, s1_ = (v_ >> 13) & 0x7FF; if (s0_) __atomic_add_fetch(&g_w12_ac[6], 1, __ATOMIC_RELAXED); if (s1_ > s0_) __atomic_add_fetch(&g_w12_ac[7], 1, __ATOMIC_RELAXED); } } break; }   /* audit w12: CB_COLOR_VIEW slice (target identity is the base only) */
    case K_DRT: { const u32 *rt = (const u32 *)P[32 + R_SI]; KSET(s->depth, rt && (rt[2] || rt[3]) ? (u64)rt[2] << 8 : 0, KA); TY(ngf_ty_drt(&s->ts, rt));
        s->dtw = s->dth = s->dtm = 0; if (rt && (rt[2] || rt[3])) { s->dtw = ((rt[6] & 0x7FF) + 1) * 8; s->dth = (((rt[6] >> 11) & 0x7FF) + 1) * 8; s->dtm = (rt[0] >> 20) & 7;
            if (g_w12_census && mem_ok((u64)rt, 36) && (rt[8] & 0x7FF)) __atomic_add_fetch(&g_w12_ac[8], 1, __ATOMIC_RELAXED); } break; }   /* audit w12: DB_DEPTH_VIEW slice start (struct dword 8, assumed) */   /* w60_180: typed size */
    case K_WRITEDATA: { const u32 *src = (const u32 *)P[32 + R_DX]; ngf_sync(0, P[32 + R_SI], a3 && src ? src[0] : 0); if (g_ngf_sync_log) s2_ngf(S2_DATA, cb, P[32 + R_SI], a3 && src && mem_ok((u64)src, 4) ? src[0] : 0, (u32)P[32 + R_R8] & 3, 0, 0, a3);
        { u32 sel_ = 0; (void)sel_; W47_JS(0, 0); } if (g_w47_rl) __atomic_add_fetch(&g_w47_sy[0], 1, __ATOMIC_RELAXED); if (g_ngf_s4) s4_ngf(S2_DATA, cb, P[32 + R_SI], 0, (u32)P[32 + R_R8] & 3, 0, 0, a3, src); if (g_ngf_w9wd) w9_wd_note(P[32 + R_SI], 4u * (a3 > 4096 ? 4096 : a3)); break; }   /* w46 S2; M11: the a3 dwords are copied from the call's source now */
    case K_PRIM: TY(ngf_ty_prim(&s->ts, a1 & 0x3f)); break;
    case K_BASEIDX: s->base_index = a1; if (a1 && (g_w12_census || g_w12_io)) { __atomic_add_fetch(&g_w12_ac[3], 1, __ATOMIC_RELAXED); w12_note_val(g_w12_iov, &g_w12_niov, 8, a1); } break;   /* audit w12: VGT_INDX_OFFSET (W12-2) */
    case K_AAMASK: { u64 m = P[32 + R_SI]; s->aamask = m; s->aamask_set = 1; __atomic_add_fetch(&g_ngf_aam_n[3], 1, __ATOMIC_RELAXED);   /* w50 S1 */
        if (g_ngf_aamask) { u32 q = (u32)((m & 0xffff) != 0) | (u32)(((m >> 16) & 0xffff) != 0) << 1 | (u32)(((m >> 32) & 0xffff) != 0) << 2 | (u32)(((m >> 48) & 0xffff) != 0) << 3;
            KSET(s->sh.ps_qmask, (u8)(q == 0xF ? 0 : q), KC); }   /* a partial mask is part of the pixel-shader variant (key block C) */
        break; }
    case K_DRAW_AUTO: ngf_draw(c, 2, a1, 0, 0); break;
    case K_DRAW_IDX: ngf_draw(c, 1, a1, 0, P[32 + R_DX] & ~1ull); break;
    case K_DRAW_OFF: ngf_draw(c, 0, a2, a1, s->idx_base); break;
    case K_PSINPUT: { const u32 *t = (const u32 *)P[32 + R_SI]; u32 n = a2 > 32 ? 32 : a2; s->psin_ptr = (u64)t;
        TYD(ngf_ty_psin(&s->sh, t, n)); break; }
    case K_IDXSIZE: s->idx_size = a1; s->idx_cache = a2; break;
    case K_IDXBASE: s->idx_base = P[32 + R_SI]; break;
    case K_IDXBUFSZ: s->idx_bufsize = a1; break;
    case K_NINST: s->ninst = a1; break;
    case K_PS: { const u32 *r = (const u32 *)P[32 + R_SI]; KSET(s->ps, ngf_code(r), KA); if (g_ngf_shlife && s->ps) ngf_shlife_bind(s->ps, 1, (u32)g_ngf_flips);   /* N65 lifecycle probe (log only) */ s->ps_upd = g_ngf_ent[id].va == 0x12de0;
        { u32 ok = r && mem_ok((u64)r, 48); TYD(ngf_ty_ps(&s->sh, ok ? r : 0));
          if (ok && g_w12_census && ((r[6] ^ r[7]) & 0xFFFF)) { __atomic_add_fetch(&g_w12_ac[5], 1, __ATOMIC_RELAXED); u32 k_ = __atomic_fetch_add(&g_w12_npsea, 1, __ATOMIC_ACQ_REL); if (k_ < 4) { g_w12_psea[k_][0] = r[6]; g_w12_psea[k_][1] = r[7]; } } } break; }   /* audit w12: SPI_PS_INPUT_ENA (6) vs SPI_PS_INPUT_ADDR (7) */
    case K_VS: { const u32 *r = (const u32 *)P[32 + R_SI]; KSET(s->vs, ngf_code(r), KA); if (g_ngf_shlife && s->vs) ngf_shlife_bind(s->vs, 0, (u32)g_ngf_flips);   /* N65 lifecycle probe (log only) */ s->vs_upd = g_ngf_ent[id].va == 0x12f20;
        { u32 ok = r && mem_ok((u64)r, 32), vme = ok && a2 ? (((r[2] & 0xfcfffc3fu) | a2) >> 24) & 3 : 0;   /* audit w12 W12-1: the hardware RSRC1 = (own & 0xfcfffc3f) | modifier */
          if (ok && a2 && (g_w12_census || g_w12_vm)) { u32 own_ = (r[2] >> 24) & 3; __atomic_add_fetch(&g_w12_ac[0], 1, __ATOMIC_RELAXED); if (vme != own_) __atomic_add_fetch(&g_w12_ac[1], 1, __ATOMIC_RELAXED); if (vme > own_) __atomic_add_fetch(&g_w12_ac[2], 1, __ATOMIC_RELAXED); }
          TYD(ngf_ty_vs(&s->sh, ok ? r : 0); if (ok && a2 && g_w12_vm) s->sh.vs_vcc = (u8)vme); } break; }
    case K_VGTPARAM: s->vgt_group = a1 & 0xff; s->vgt_flag = a2 & 1; break;
    case K_STAGES: TY(s->ts.stages_bad = a1 != 0; s->ts.stages_badv = a1); s->tess.stages = a1; break;
    case K_LS: { const u32 *r = (const u32 *)P[32 + R_SI]; if (r && mem_ok((u64)r, 16)) { s->tess.ls = ngf_code(r); s->tess.ls_lds = ((r[3] >> 7) & 0x1FF) * 512; s->tess.ls_nvgpr = ((r[2] & 0x3F) + 1) * 4; s->tess.ls_nuser = (r[3] >> 1) & 0x1F; } else s->tess.ls = 0; break; }   /* w60_186: LDS bytes per threadgroup (RSRC2 LDS_SIZE x 512) */
    case K_HS: { const u32 *r = (const u32 *)P[32 + R_SI]; u64 t = P[32 + R_DX]; u32 cfg = 0; { u64 sb_, sl_; __asm__ volatile("movq %%gs:0x08, %0" : "=r"(sb_)); __asm__ volatile("movq %%gs:0x10, %0" : "=r"(sl_));
        if ((t >= sl_ && t + 8 <= sb_) || (t > 0xFFFFFFFFull && mem_ok(t, 4))) cfg = *(const u32 *)t; s->tess.cfg_raw = cfg; }   /* w60_188: rdx points to the tessellation config on the caller's stack (N313), outside the game-memory map mem_ok checks; TEB StackLimit .. StackBase */
        if (r && mem_ok((u64)r, 28)) { s->tess.hs = ngf_code(r); s->tess.hs_nvgpr = ((r[2] & 0x3F) + 1) * 4; s->tess.hs_nuser = (r[3] >> 1) & 0x1F; s->tess.oclds = (r[3] >> 6) & 1;
            s->tess.domain = r[4] & 3; s->tess.part = (r[4] >> 2) & 7; s->tess.topo = (r[4] >> 5) & 7; s->tess.maxl = r[5]; s->tess.minl = r[6]; } else s->tess.hs = 0;   /* domain 0 isolines 1 triangles 2 quads; partitioning 0 integer 1 pow2 2 fractional odd 3 even; topology 0 point 1 line 2 tri cw 3 tri ccw */
        s->tess.ppt = cfg & 0xFF; s->tess.icp = (cfg >> 8) & 0x3F; s->tess.ocp = (cfg >> 14) & 0x3F; s->tess.cfg_ok = s->tess.ppt && s->tess.icp && s->tess.icp <= 32 && s->tess.ocp <= 32; if (g_ngf_c5_tess) ngf_hs_raw(s->tess.hs, r, t, P[32 + R_CX], P[32 + R_R8]); break; }
    case K_ES: case K_GS: { const u32 *r = (const u32 *)P[32 + R_SI]; int g = kind == K_GS;   /* w60_214: code, VGPR / user-SGPR counts (RSRC1 / RSRC2); GS: output primitive, instancing */
        if (r && mem_ok((u64)r, g ? 28 : 16)) { u64 a = ngf_code(r); u32 nv = ((r[2] & 0x3F) + 1) * 4, nu = (r[3] >> 1) & 0x1F;
            if (g) { s->gsn.gs = a; s->gsn.gs_nvgpr = nv; s->gsn.gs_nuser = nu; s->gsn.oprim = r[5] & 0x3F; s->gsn.ninst = r[6]; s->gsn.so = r[4]; } else { s->gsn.es = a; s->gsn.es_nvgpr = nv; s->gsn.es_nuser = nu; } }
        else if (g) s->gsn.gs = 0; else s->gsn.es = 0;
        break; }
    case K_GSMODE: s->gsn.mode = a1; break;
    case K_ESGSIS: s->gsn.esgs = a1; break;
    case K_GSVSIS: s->gsn.gsvs[0] = a1; s->gsn.gsvs[1] = a2; s->gsn.gsvs[2] = a3; s->gsn.gsvs[3] = (u32)P[32 + R_R8]; s->gsn.gsvs[4] = (u32)P[32 + R_R9]; break;
    case K_EMBED: s->emb_n++; s->emb_b += a1; break;
    case K_UD_V: case K_UD_S: { const u64 *q = (const u64 *)P[32 + R_CX]; if (q) ngf_ud(c, a1, a2, kind == K_UD_V ? 3 : 4, q[0], q[1]); break; }
    case K_UD_PTR: ngf_ud(c, a1, a2, 2, P[32 + R_CX], 0); break;
    case K_UD_DW: ngf_ud(c, a1, a2, 1, a3, 0); break;
    case K_UD_REGION: ngf_ud(c, a1, a2, 5, P[32 + R_CX], (u32)P[32 + R_R8]); break;
    case K_VIEWPORT:
        if (a1 == 0) { const u32 *sc = (const u32 *)P[32 + R_DX], *of = (const u32 *)P[32 + R_CX];
            s->vp_set = 1; s->vp_minz = (u32)P[0]; s->vp_maxz = (u32)P[2];
            for (int i = 0; i < 3; i++) { s->vp_scale[i] = sc ? sc[i] : 0; s->vp_off[i] = of ? of[i] : 0; } }
        break;
    case K_VPSCISSOR: if (a1 && g_w12_census) __atomic_add_fetch(&g_w12_ac[9], 1, __ATOMIC_RELAXED);   /* audit w12: a scissor for another viewport id overwrites viewport 0's */
        s->vpsc[0] = a2; s->vpsc[1] = a3; s->vpsc[2] = (u32)P[32 + R_R8]; s->vpsc[3] = (u32)P[32 + R_R9]; break;
    case K_SCRSCISSOR: s->scr[0] = a1; s->scr[1] = a2; s->scr[2] = a3; s->scr[3] = (u32)P[32 + R_R8]; break;
    case K_VTE: s->vte = a1 & 0xf3f; break;
    case K_DBRC: TY(s->ts.dop = (u8)(a1 & 0x1F)); break;   /* NGF_DOP_* */
    case K_CLIP: if (g_w12_census && (a1 & (0x3Fu | 1u << 16 | 1u << 22))) __atomic_add_fetch(&g_w12_ac[10], 1, __ATOMIC_RELAXED);   /* audit w12: UCP_ENA / CLIP_DISABLE / DX_RASTERIZATION_KILL are not modelled */
        TY(s->ts.clip_01 = (a1 >> 19) & 1; s->ts.zclip_off = (a1 & (3u << 26)) != 0); break;
    case K_DBOUNDS: KSET(s->db_min, (u32)P[0], KD); KSET(s->db_max, (u32)P[2], KD); KSET(s->db_set, 1u, KD); break;
    case K_POCLAMP: KSET(s->po_clamp, (u32)P[0], KD); break;
    case K_POZFMT: TYD(s->sh.po_zk = (u8)(a1 == 1 ? NGF_PZ_D16 : a1 == 3 ? NGF_PZ_D32F : NGF_PZ_BAD); s->sh.po_zbadv = s->sh.po_zk == NGF_PZ_BAD ? a1 : 0; s->sh.po_zset = 1); break;
    case K_POFFSET: KSET(s->po_scale, (u32)P[0], KD); KSET(s->po_off, (u32)P[2], KD); KSET(s->po_set, 1u, KD); break;
    case K_PRIMSETUP: TY(ngf_ty_su(&s->ts, a1)); break;
    case K_CS: { const u32 *r = (const u32 *)P[32 + R_SI]; ngf_ty_cs(&s->cs, r && mem_ok((u64)r, 28) ? r : 0); break; }   /* C5 compute: typed at the call */
    case K_ARGC: if (!NGF_SO_OFF(g_ngf_c5_probeps)) { u32 va_ = g_ngf_ent[id].va; if (va_ == 0x13980 && a1 == 0) { s->gsn.so_size = a2; s->gsn.so_stride = a3; } else if (va_ == 0x157c0 && a1 == 0) s->gsn.so_off = a2; }   /* n453: stream-out buffer 0 */
        if (id >= NGF_NENT - NGF_NARGC && (g_ngf_argc || g_ngf_lmeas)) ngf_argc_note(id - (NGF_NENT - NGF_NARGC), P[32 + R_SI], P[32 + R_DX], P[32 + R_CX]);   /* w46_m9_18: counts only */
        if (g_ngf_w9wb && g_ngf_c5_frame) { u32 va_ = g_ngf_ent[id].va; if (va_ == 0x13840) ngf_syncpt(c, 3); else if (va_ == 0x15980) ngf_syncpt(c, 4); else if (va_ == 0x137d0 && w9_flush_ev(a1)) ngf_syncpt(c, 5); }   /* audit w9 WAITBAR */
        break;
    case K_DISPATCH: if (g_ngf_c5_frame) ngf_dispatch(c, a1, a2, a3); break;
    case K_DMA: n320_dma_note(a1, P[32 + R_DX], a3, P[32 + R_R8], (u32)P[32 + R_R9]);   /* n320 DMAHIST (diagnostic) */
        if (g_ngf_s0) s0_ngf_dma(a1, P[32 + R_DX], a3);   /* w46_1 S0: dmaData(cb, dst select, dst, src select, ...) */
        if (g_ngf_c5_append && g_ngf_c5_frame && a1 == 1 && a3 == 2) ngf_cfill(c, P[32 + R_DX], (u32)P[32 + R_R8], (u32)P[32 + R_R9]);   /* w60_163: a fill of counter memory with immediate data (typed args: kind 1 = counters, 2 = immediate) */
        if (g_ngf_c5_dmaprobe && __atomic_load_n(&g_ngf_c5_win, __ATOMIC_ACQUIRE)) { __atomic_add_fetch(&g_ngf_ndma_all, 1, __ATOMIC_RELAXED);   /* w60_160: log only */
        u32 i = __atomic_fetch_add(&g_ngf_ndmap, 1, __ATOMIC_RELAXED); if (i < 64) { NgfDmaP *d = &g_ngf_dmap[i]; d->cb = cb; d->a[0] = P[32 + R_SI]; d->a[1] = P[32 + R_DX]; d->a[2] = P[32 + R_CX]; d->a[3] = P[32 + R_R8]; d->a[4] = P[32 + R_R9]; d->draws = g_ngf_draws_total; } } break;
    case K_EOP: { u32 sel = (u32)P[32 + R_R8] & 7; u64 ea = P[32 + R_CX] & ~7ull, ev = P[32 + R_R9];
        if PF_LBL() { u64 fa_ = w50_fence_arr(); if (fa_ && ea >= fa_ && ea < fa_ + 0x10000 && w50_cbr_ok(cb)) pf_lbl_mark(w50_cbr(cb, 0)); }   /* n407 PERF (switch 0x7f1 / 0x7f7): this chunk carries an end-of-pipe label in the array the CPU reads */
        if (g_ngf_w9la) { u64 ra_ = P[32 + R_CX]; if (sel == 1 && (ra_ & 7) == 4) { ea = ra_ & ~3ull; __atomic_add_fetch(&g_w9_la[0], 1, __ATOMIC_RELAXED); } else if (sel != 1 && (ra_ & 7)) __atomic_add_fetch(&g_w9_la[1], 1, __ATOMIC_RELAXED); }   /* audit w9 LBLALIGN */
        if (g_w50_tl_b) { u64 fa_ = w50_fence_arr(); if (fa_ && ea >= fa_ && ea < fa_ + 0x10000) { u32 nd_ = 0; if (s->cur_key) nd_ = g_ngf_list[s->cur_list].n; w50_ev(29, ((ea - fa_) / 8) | (u64)nd_ << 16 | (ev & 0xFFFFFFFFull) << 32, w50_cbr_ok(cb) ? w50_cbr(cb, 0) : 0); } }   /* a = slot | draws so far << 16 | value << 32, b = the chunk */   /* w50 TIMELINE: a fence-array EOP label at record time (slot | draws of this chunk so far << 16, value) */   /* w46 S2 (disassembly, NOTES 4 Dec): r8 = data selector, r9 = 64-bit immediate (was: r8 logged as the value) */
        ngf_sync(1, ea, sel == 1 ? (u32)ev : sel == 2 ? ev : 0xC10C000000000000ull | sel); if (g_ngf_sync_log) s2_ngf(S2_LABEL_EOP, cb, ea, ev, sel, 0, 0, sel == 1 ? 4 : 8); { u32 sel_ = sel; W47_JS(1, ea); } if (g_w47_rl) { __atomic_add_fetch(&g_w47_sy[1], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_sy[4 + (sel & 3)], 1, __ATOMIC_RELAXED); } if (g_ngf_s4) s4_ngf(S2_LABEL_EOP, cb, ea, ev, sel, 0, 0, sel == 1 ? 4 : 8, 0); break; }   /* w46 M11 */
    case K_WAIT: ngf_sync(2, P[32 + R_SI], (u32)P[32 + R_R8]); if (g_ngf_sync_log) s2_ngf(S2_WAIT, cb, P[32 + R_SI], 0, a3 & 7, a2, (u32)P[32 + R_R8], 4); { u32 sel_ = 0; (void)sel_; W47_JS(2, P[32 + R_SI]); } if (g_w47_rl) __atomic_add_fetch(&g_w47_sy[2], 1, __ATOMIC_RELAXED); if (g_ngf_s4) s4_ngf(S2_WAIT, cb, P[32 + R_SI], 0, a3 & 7, a2, (u32)P[32 + R_R8], 4, 0); if (g_ngf_w9wb && g_ngf_c5_frame) ngf_syncpt(c, 1); break;   /* w46 S2 / M11: mask edx, compare ecx & 7, reference r8d */
    case K_EOS: ngf_sync(3, P[32 + R_DX], a3); if (g_ngf_sync_log) s2_ngf(S2_LABEL_EOS, cb, P[32 + R_DX] & ~3ull, a3, 0, 0, 0, 4); { u32 sel_ = 0; (void)sel_; W47_JS(3, 0); } if (g_w47_rl) __atomic_add_fetch(&g_w47_sy[3], 1, __ATOMIC_RELAXED); if (g_ngf_s4) s4_ngf(S2_LABEL_EOS, cb, P[32 + R_DX] & ~3ull, a3, 0, 0, 0, 4, 0); break;   /* w46 M11 */
    case K_FULLBAR: if (g_ngf_sync_log) s2_ngf(S2_BARRIER, cb, 0, 0, 0, 0, 0, 0); if (g_ngf_w9wb && g_ngf_c5_frame) ngf_syncpt(c, 2); break;   /* w46 S2; audit w9 WAITBAR */
    default: break;
    }
    if (NGF_PROF) { u64 r = __builtin_ia32_rdtsc(); rp[3] = r - rl; rl = r; }
    if (kd) { s->gen++; s->kdirty |= kd; } else if (keyk && NGF_TIMING) __atomic_add_fetch(&g_ngf_key_same, 1, __ATOMIC_RELAXED);
    #undef KSET
    #undef TY
    #undef TYD
    if (NGF_PROF) { u64 r = __builtin_ia32_rdtsc(); rp[4] = r - rl; rl = r; }
done:
    if (NGF_TIMING) __atomic_add_fetch(&g_ngf_ticks, plat_ticks() - t0, __ATOMIC_RELAXED);
    if (NGF_PROF) { NgfTp *tp = ngf_tp(); u64 r = __builtin_ia32_rdtsc();
      if (tp) { tp->calls++; tp->tot += r - r0; for (int k = 0; k < 5; k++) tp->ph[k] += rp[k]; u8 kd = g_ngf_ent[id].kind & (NGF_KN - 1); tp->kc[kd] += r - r0; tp->kn[kd]++; }
      else g_ngf_tp_over++; }
}
/* ---- w50 DEFREC: per game thread log + worker ---- */
enum { W50_DR_RING = 8u << 20, W50_DR_ID_R2 = 0xFFFFFFF0u, W50_DR_ID_WRAP = 0xFFFFFFF1u };
typedef struct { u32 sz, id, drf, nb; u64 cb, t0; u64 h[3]; u32 hok, kind; u64 p[24]; } W50DrE;   /* then nb bytes of argument copies (8-aligned) */
typedef struct { volatile u32 tid; u32 ix; u8 *ring; volatile u64 head, tail; void *ev; volatile u32 sleeping; u64 n, nb, waits, wait_us, sync; } W50DrL;
static W50DrL g_w50_drl[W50_DR_TH]; static volatile u32 g_w50_ndrl; static volatile u32 g_w50_drlk; static volatile u64 g_w50_drn[6];   /* [0] logged, [1] inline (no log slot), [2] sync kinds (own log drained first), [3] submit drains that waited, [4] their us, [5] producer waits (log full) */
static u32 __stdcall w50_dr_worker(void *arg);
static W50DrL *w50_dr_me(int make) {   /* this game thread's log (made on first use) */
    u32 t = GetCurrentThreadId(), n = __atomic_load_n(&g_w50_ndrl, __ATOMIC_ACQUIRE);
    for (u32 i = 0; i < n; i++) if (g_w50_drl[i].tid == t) return &g_w50_drl[i];
    if (!make) return 0;
    while (__atomic_exchange_n(&g_w50_drlk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    n = g_w50_ndrl; W50DrL *L = 0;
    for (u32 i = 0; i < n; i++) if (g_w50_drl[i].tid == t) L = &g_w50_drl[i];
    if (!L && n < W50_DR_TH) { W50DrL *q = &g_w50_drl[n]; q->ring = (u8 *)malloc(W50_DR_RING); q->ev = CreateEventA(0, 0, 0, 0);
        if (q->ring && q->ev) { q->ix = n; q->head = q->tail = 0; q->tid = t; g_w50_drm[n][0] = (u64)q->ring; g_w50_drm[n][1] = (u64)q->ring + W50_DR_RING; __atomic_store_n(&g_w50_drmn, n + 1, __ATOMIC_RELEASE);
            __atomic_store_n(&g_w50_ndrl, n + 1, __ATOMIC_RELEASE); L = q;
            CreateThread(0, 8u << 20, (void *)w50_dr_worker, q, 0x10000u /* STACK_SIZE_PARAM_IS_A_RESERVATION */, 0); } }
    __atomic_store_n(&g_w50_drlk, 0, __ATOMIC_RELEASE);
    return L;
}
static W50DrE *w50_dr_alloc(W50DrL *L, u32 sz) {   /* room for one entry (contiguous); waits while the log is full */
    for (u32 spin = 0;; spin++) {
        u64 h = L->head, t = __atomic_load_n(&L->tail, __ATOMIC_ACQUIRE), pos = h % W50_DR_RING, need = sz, wrap = 0;
        if (pos + sz > W50_DR_RING) { wrap = W50_DR_RING - pos; need = wrap + sz; }
        if (W50_DR_RING - (h - t) >= need + 64) {
            if (wrap) { if (wrap >= sizeof(u32) * 2) { u32 *w = (u32 *)(L->ring + pos); w[0] = (u32)wrap; w[1] = W50_DR_ID_WRAP; } __atomic_store_n(&L->head, h + wrap, __ATOMIC_RELEASE); }   /* (a wrap gap; head published with the next entry) */
            return (W50DrE *)(L->ring + (L->head % W50_DR_RING)); }
        if (!spin) __atomic_add_fetch(&g_w50_drn[5], 1, __ATOMIC_RELAXED);
        if (L->sleeping) SetEvent(L->ev);
        if (spin < 256) __builtin_ia32_pause(); else Sleep(0); }
}
static void w50_dr_push(W50DrL *L, u32 sz) { __atomic_store_n(&L->head, L->head + sz, __ATOMIC_RELEASE); if (__atomic_load_n(&L->sleeping, __ATOMIC_ACQUIRE)) SetEvent(L->ev); }
static int w50_dr_stack(u64 a, u64 n) { u64 sb_, sl_; __asm__ volatile("movq %%gs:0x08, %0" : "=r"(sb_)); __asm__ volatile("movq %%gs:0x10, %0" : "=r"(sl_)); return (a >= sl_ && a + n <= sb_) || (a > 0xFFFFFFFFull && mem_ok(a, n)); }
static void w50_dr_drain_one(W50DrL *L) {   /* wait until everything logged so far is replayed */
    u64 h = __atomic_load_n(&L->head, __ATOMIC_ACQUIRE);
    for (u32 spin = 0; __atomic_load_n(&L->tail, __ATOMIC_ACQUIRE) < h; spin++) { if (L->sleeping) SetEvent(L->ev); if (spin < 4096) __builtin_ia32_pause(); else Sleep(0); }
}
static void w50_dr_drain(void) {   /* ngf_on_submit (the game's submit): no log holds anything older than this submit */
    if (!g_w50_dr) return; u64 t0 = 0; int w = 0; u32 n = __atomic_load_n(&g_w50_ndrl, __ATOMIC_ACQUIRE);
    for (u32 i = 0; i < n; i++) { W50DrL *L = &g_w50_drl[i]; if (__atomic_load_n(&L->tail, __ATOMIC_ACQUIRE) < __atomic_load_n(&L->head, __ATOMIC_ACQUIRE)) { if (!w) { w = 1; t0 = plat_ticks(); } w50_dr_drain_one(L); } }
    if (w) { __atomic_add_fetch(&g_w50_drn[3], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w50_drn[4], (plat_ticks() - t0) * 1000000ull / plat_ticks_per_sec(), __ATOMIC_RELAXED); }
}
static int w50_dr_r2(NgfCe *e, u64 pl, u32 off, u32 dw) {   /* CE exit probe (game thread): the R2 log entry in order with the thread's other calls */
    if (!g_w50_dr) return 0; W50DrL *L = w50_dr_me(0); if (!L) return 0;
    W50DrE *x = w50_dr_alloc(L, sizeof(W50DrE)); x->sz = sizeof(W50DrE); x->id = W50_DR_ID_R2; x->drf = 0; x->nb = 0; x->cb = 0; x->hok = 0;
    x->p[0] = (u64)e; x->p[1] = pl; x->p[2] = off; x->p[3] = dw; w50_dr_push(L, sizeof(W50DrE)); return 1;
}
/* ---- w50 CBREPLAY (--ngf-cbreplay [check], dev, OFF; user approval 15 Dec 11:46): the game builds some command buffers ONCE and submits
   them again every frame without calling the Gnm API again (menus: Scaleform layers; NOLIST n168: 348 of 422 non-empty chunks without a
   draw list were such re-submissions). NGF records draws only from the API calls, so those draws were lost (missing Control Options /
   Sam menu backgrounds, brightness-screen ghosting). Here every probe call is also appended, at the call, to a log of the CHUNK it writes
   (the cb object's +0; registers, the cb header words, copies of the transient by-pointer arguments - the DEFREC entry format).
   Lifetime: a log is OPEN while the game records into the chunk, SEALED when the chunk is submitted with its own draw list; a new
   recording into a sealed chunk resets it (the game re-recorded / reused the memory); a log not used for 16 flips is freed.
   A chunk submitted WITHOUT a draw list whose sealed log matches (same size; with "check" also the same content hash of the chunk's
   bytes, compared as bytes only - never interpreted) is REPLAYED on the submitting thread: each logged call runs through the normal NGF
   handlers against a replay copy of its cb object (own NGF state, header words = the values at the call), so the draws, descriptors,
   memory snapshots and sync labels are made again from the API arguments and the game memory NOW, in the chunk's order, before the
   chunk's records are queued. Not replayable (counted, the chunk is left as before): logs with a tessellation hull-shader call (its
   config lives on the caller's stack), overflowing logs, size / content mismatch. Native NGF only; no PM4 parsing, no E6. */
enum { W50_CR_N = 4096, W50_CR_ARENA = 96u << 20, W50_CR_BLK = 64u << 10, W50_CR_NBLK = W50_CR_ARENA / W50_CR_BLK, W50_CR_FAKE = 4096 };
enum { W50CR_FREE, W50CR_OPEN, W50CR_SEALED, W50CR_BAD };
typedef struct { u64 key, cb, hash, dsz; u32 st, gen, nblk, used, nent, lastfl, nhs; u32 blk[64]; } W50Cr;   /* blocks of W50_CR_BLK; used = bytes in the last block */
typedef struct { volatile u32 tid; u32 pad; u64 cb, key; u32 ix, gen; } W50CrTc;   /* per game thread: the chunk last logged */
static u32 g_w50_cr, g_w50_crchk; static W50Cr *g_w50_crt; static u8 *g_w50_cra; static u32 *g_w50_crfree, g_w50_crnfree; static volatile u32 g_w50_crlk;
static W50CrTc g_w50_crtc[64]; static volatile u32 g_w50_crntc; static u64 g_w50_crn[24];   /* 0 calls logged, 1 logs reset (re-recorded), 2 sealed, 3 replays, 4 calls replayed, 5 draws made by replays, 6 no-log chunks without a log, 7 mismatch size, 8 mismatch content, 9 not replayable (HS / overflow / bad), 10 arena full, 11 logs freed (age), 12 CE writes skipped in replay, 13 table full, 14 fakes used */
static u64 g_w50_crfk[W50_CR_FAKE]; static u32 g_w50_crnfk;   /* original cb -> its replay header (index into the arena's first block) */
static void w50_cr_lock(void) { while (__atomic_exchange_n(&g_w50_crlk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static void w50_cr_unlock(void) { __atomic_store_n(&g_w50_crlk, 0, __ATOMIC_RELEASE); }
static int w50_cr_init(void) {
    if (g_w50_cra) return 1;
    g_w50_cra = (u8 *)malloc(W50_CR_ARENA); g_w50_crt = (W50Cr *)calloc(W50_CR_N, sizeof(W50Cr)); g_w50_crfree = (u32 *)malloc(sizeof(u32) * W50_CR_NBLK);
    if (!g_w50_cra || !g_w50_crt || !g_w50_crfree) { g_w50_cr = 0; return 0; }
    g_w50_crnfree = 0; for (u32 i = W50_CR_NBLK; i-- > 4;) g_w50_crfree[g_w50_crnfree++] = i;   /* blocks 0-3: replay cb headers (64 B each) */
    g_w50_crm[0] = (u64)g_w50_cra; __atomic_store_n(&g_w50_crm[1], (u64)g_w50_cra + W50_CR_ARENA, __ATOMIC_RELEASE);
    return 1; }
static void w50_cr_release_l(W50Cr *r) { for (u32 i = 0; i < r->nblk; i++) g_w50_crfree[g_w50_crnfree++] = r->blk[i]; r->nblk = 0; r->used = 0; r->nent = 0; r->nhs = 0; }   /* under lock */
static W50Cr *w50_cr_find_l(u64 key, int make) {   /* under lock */
    u32 h = (u32)(((key >> 4) * 0x9E3779B97F4A7C15ull) >> 40) & (W50_CR_N - 1), fr = ~0u;
    for (u32 n = 0; n < W50_CR_N; n++, h = (h + 1) & (W50_CR_N - 1)) { W50Cr *r = &g_w50_crt[h];
        if (r->st != W50CR_FREE && r->key == key) return r;
        if (r->st == W50CR_FREE) { if (fr == ~0u) fr = h; if (!r->key) break; } }
    if (!make) return 0;
    if (fr == ~0u) { g_w50_crn[13]++; return 0; }
    W50Cr *r = &g_w50_crt[fr]; r->key = key; r->st = W50CR_OPEN; r->gen++; r->nblk = 0; r->used = 0; r->nent = 0; r->nhs = 0; r->cb = 0; r->dsz = 0; r->hash = 0; r->lastfl = (u32)g_ngf_flips; return r; }
static void w50_cr_age(void) {   /* once per flip (ngf_flip): logs not used (recorded / submitted) for 16 flips are freed */
    if (!g_w50_cr || !g_w50_crt) return; u32 f = (u32)g_ngf_flips; if (f % 8) return;
    w50_cr_lock(); for (u32 i = 0; i < W50_CR_N; i++) { W50Cr *r = &g_w50_crt[i]; if (r->st != W50CR_FREE && f - r->lastfl > 16) { w50_cr_release_l(r); r->st = W50CR_FREE; g_w50_crn[11]++; } } w50_cr_unlock(); }
/* at the call (game thread): append this probe call to its chunk's log */
static void w50_cr_log(const u64 *P, u32 id, u32 kind) {
    u64 cb = P[32 + R_DI]; if (!cb || !mem_ok(cb, 24)) return;
    u64 key = ((const u64 *)cb)[0]; if (!key) return;
    if (!g_w50_cra && !w50_cr_init()) return;
    u32 t = GetCurrentThreadId(), nt = __atomic_load_n(&g_w50_crntc, __ATOMIC_ACQUIRE); W50CrTc *tc = 0;
    for (u32 i = 0; i < nt; i++) if (g_w50_crtc[i].tid == t) { tc = &g_w50_crtc[i]; break; }
    if (!tc) { w50_cr_lock(); nt = g_w50_crntc; if (nt < 64) { tc = &g_w50_crtc[nt]; tc->tid = t; tc->key = 0; __atomic_store_n(&g_w50_crntc, nt + 1, __ATOMIC_RELEASE); } w50_cr_unlock(); if (!tc) return; }
    /* the entry (DEFREC format): transient by-pointer arguments copied as the call path reads them */
    u64 src[2] = {0, 0}; u32 len[2] = {0, 0}; int reg[2] = {-1, -1}, memonly = 0;
    if (kind == K_RT) { reg[0] = R_DX; len[0] = 20; } else if (kind == K_DRT) { reg[0] = R_SI; len[0] = 28; }
    else if (kind == K_UD_V || kind == K_UD_S) { reg[0] = R_CX; len[0] = 16; } else if (kind == K_VIEWPORT) { reg[0] = R_DX; len[0] = 12; reg[1] = R_CX; len[1] = 12; }
    else if (kind == K_UD_REGION) { reg[0] = R_CX; len[0] = 4u * ((u32)P[32 + R_R8] > 16 ? 16u : (u32)P[32 + R_R8]); memonly = 1; }
    else if (kind == K_WRITEDATA) { u32 n_ = (u32)P[32 + R_CX]; reg[0] = R_DX; len[0] = 4u * (n_ > 1024 ? 1024u : n_); memonly = 1; }
    else if (kind == K_PSINPUT) { u32 n_ = (u32)P[32 + R_DX]; reg[0] = R_SI; len[0] = 4u * (n_ > 32 ? 32u : n_); }
    u32 nb = 0; for (int k = 0; k < 2; k++) if (reg[k] >= 0) { src[k] = P[32 + reg[k]]; if (src[k] && src[k] > 0xFFFFull && len[k] && (!memonly || mem_ok(src[k], len[k]))) nb += (len[k] + 7) & ~7u; else len[k] = 0; }
    u32 sz = (u32)sizeof(W50DrE) + nb;
    W50Cr *r = 0; W50DrE *x = 0;
    if (tc->key == key && tc->cb == cb) { W50Cr *q = &g_w50_crt[tc->ix];   /* fast path (no lock): the chunk this thread is recording, room in its block */
        if (q->gen == tc->gen && q->key == key && q->st == W50CR_OPEN && q->nblk && q->used + sz <= W50_CR_BLK) { x = (W50DrE *)(g_w50_cra + (u64)q->blk[q->nblk - 1] * W50_CR_BLK + q->used); q->used += sz; q->nent++; q->lastfl = (u32)g_ngf_flips; if (kind == K_HS) q->nhs++; goto fill; } }
    w50_cr_lock();
    if (tc->key == key && tc->cb == cb) { r = &g_w50_crt[tc->ix]; if (r->gen != tc->gen || r->key != key || r->st == W50CR_FREE) r = 0; }
    if (!r) { r = w50_cr_find_l(key, 1); if (!r) { w50_cr_unlock(); return; } tc->key = key; tc->cb = cb; tc->ix = (u32)(r - g_w50_crt); tc->gen = r->gen; }
    if (r->st == W50CR_SEALED) { w50_cr_release_l(r); r->st = W50CR_OPEN; r->gen++; tc->gen = r->gen; g_w50_crn[1]++; }   /* the game records into a submitted chunk again: a new recording */
    if (r->st == W50CR_BAD) { w50_cr_unlock(); return; }
    r->cb = cb; r->lastfl = (u32)g_ngf_flips; if (kind == K_HS) r->nhs++;
    if (!r->nblk || r->used + sz > W50_CR_BLK) {
        if (r->nblk >= 64 || !g_w50_crnfree) { if (!g_w50_crnfree) g_w50_crn[10]++; w50_cr_release_l(r); r->st = W50CR_BAD; w50_cr_unlock(); return; }
        if (r->nblk && r->used + 4 <= W50_CR_BLK) *(u32 *)(g_w50_cra + (u64)r->blk[r->nblk - 1] * W50_CR_BLK + r->used) = 0;   /* end of the block's entries */
        r->blk[r->nblk++] = g_w50_crfree[--g_w50_crnfree]; r->used = 0; }
    x = (W50DrE *)(g_w50_cra + (u64)r->blk[r->nblk - 1] * W50_CR_BLK + r->used);
    r->used += sz; r->nent++;
    w50_cr_unlock();   /* the entry space is ours (only this thread writes this chunk) */
fill:
    x->sz = sz; x->id = id; x->drf = 0; x->nb = nb; x->cb = cb; x->kind = kind; x->t0 = 0; x->hok = 1;
    x->h[0] = ((const u64 *)cb)[0]; x->h[1] = ((const u64 *)cb)[1]; x->h[2] = ((const u64 *)cb)[2];
    for (int k = 0; k < 8; k++) x->p[k] = P[k];
    for (int k = 0; k < 16; k++) x->p[8 + k] = P[32 + k];
    { u8 *b = (u8 *)(x + 1); for (int k = 0; k < 2; k++) if (len[k]) { mem_copy(b, (const void *)src[k], len[k]); x->p[8 + reg[k]] = 0x8000000000000000ull | (u64)(b - (u8 *)x); b += (len[k] + 7) & ~7u; } }
    __atomic_add_fetch(&g_w50_crn[0], 1, __ATOMIC_RELAXED);
}
static u64 w50_cr_hash(u64 a, u64 n) { u64 h = 1469598103934665603ull; const u64 *q = (const u64 *)a; for (u64 i = 0; i < n / 8; i++) h = (h ^ q[i]) * 1099511628211ull; return h; }
/* ngf_on_submit, per chunk: seal (it has a list) or replay (it has none). 1 = replayed (the caller detaches the list again) */
static void ngf_probe_do(u64 *P, u32 id, u32 drf);
static u64 g_w50_cr_lastfk;   /* the replay header of the last replay (ngf_on_submit flushes its pending draws) */
static int w50_cr_submit(u64 chunk, u32 dwords, int has_list) {
    if (!g_w50_cr || !g_w50_crt) { if (!has_list && g_w50_cr) g_w50_crn[6]++; return 0; }
    w50_cr_lock(); W50Cr *r = w50_cr_find_l(chunk, 0);
    if (has_list || (r && r->st == W50CR_OPEN)) { if (r && r->st == W50CR_OPEN) {   /* the first submission of a recording (with or without draws): seal it */ r->st = W50CR_SEALED; r->dsz = dwords; r->lastfl = (u32)g_ngf_flips; r->hash = g_w50_crchk && mem_ok(chunk, 4ull * dwords) ? w50_cr_hash(chunk, 4ull * dwords) : 0; g_w50_crn[2]++; } w50_cr_unlock(); return 0; }
    if (!r || r->st != W50CR_SEALED) { g_w50_crn[r ? 9 : 6]++;
        if (!r) { g_w50_crn[15] += dwords; int in_ = 0; u64 ik = 0, id = 0;   /* inside a logged chunk (a sub-range of a recorded buffer submitted on its own)? */
            for (u32 i = 0; i < W50_CR_N && !in_; i++) { const W50Cr *q = &g_w50_crt[i]; if (q->st != W50CR_FREE && q->key < chunk && chunk < q->key + 4 * (q->dsz ? q->dsz : 65536)) { in_ = 1; ik = q->key; id = q->dsz; } }
            if (in_) g_w50_crn[16]++;
            if (g_w50_crn[6] <= 24) { char t_[20]; say("  w50 CBREPLAY no log: chunk 0x"); nsh_hex16(t_, chunk); say(t_ + 4); say(" "); say_dec((i64)dwords); say(" dwords, flip "); say_dec((i64)g_ngf_flips);
                if (in_) { say(" - inside logged chunk 0x"); nsh_hex16(t_, ik); say(t_ + 4); say(" (+"); say_dec((i64)(chunk - ik)); say(" bytes, sealed "); say_dec((i64)id); say(" dwords)"); } say("\n"); } }
        w50_cr_unlock(); return 0; }
    if (r->dsz != dwords && !(g_w50_cr >= 2 && dwords < r->dsz)) { g_w50_crn[7]++;
        if (g_w50_crn[7] <= 24) { char t_[20]; say("  w50 CBREPLAY size mismatch: chunk 0x"); nsh_hex16(t_, chunk); say(t_ + 4); say(" sealed "); say_dec((i64)r->dsz); say(" dwords, now "); say_dec((i64)dwords); say(", logged calls "); say_dec(r->nent); say(", flip "); say_dec((i64)g_ngf_flips); say("\n"); }
        w50_cr_unlock(); return 0; }
    if (r->nhs) { g_w50_crn[9]++; w50_cr_unlock(); return 0; }
    if (g_w50_crchk && (!mem_ok(chunk, 4ull * dwords) || w50_cr_hash(chunk, 4ull * dwords) != r->hash)) { g_w50_crn[8]++; w50_cr_unlock(); return 0; }
    r->lastfl = (u32)g_ngf_flips;
    u64 cb = r->cb; u64 *fk = 0;   /* the replay header of this cb object: its own NGF state, header words written per entry */
    for (u32 i = 0; i < g_w50_crnfk; i++) if (g_w50_crfk[i] == cb) { fk = (u64 *)(g_w50_cra + 64ull * i); break; }
    if (!fk && g_w50_crnfk < W50_CR_FAKE) { fk = (u64 *)(g_w50_cra + 64ull * g_w50_crnfk); g_w50_crfk[g_w50_crnfk++] = cb; h_memset(fk, 0, 64); g_w50_crn[14]++; }
    if (!fk) { g_w50_crn[9]++; w50_cr_unlock(); return 0; }
    u32 nblk = r->nblk, used = r->used, blk[64]; for (u32 i = 0; i < nblk; i++) blk[i] = r->blk[i];
    w50_cr_unlock();   /* a sealed log changes only by a new recording of this chunk - which cannot run while the game submits it */
    u64 d0 = g_ngf_draws_total, P2[72];
    for (u32 b = 0; b < nblk; b++) { u8 *base = g_w50_cra + (u64)blk[b] * W50_CR_BLK; u32 lim = b + 1 < nblk ? W50_CR_BLK : used;
        for (u32 o = 0; o + sizeof(u32) <= lim;) { const W50DrE *x = (const W50DrE *)(base + o); if (x->sz < sizeof(W50DrE) || o + x->sz > lim) break; o += x->sz;
            if (x->kind == K_CE_WRITE) { g_w50_crn[12]++; continue; }   /* its return hijack belongs to the call; CE contents of the chunk are not made again */
            for (int k = 0; k < 72; k++) P2[k] = 0;
            for (int k = 0; k < 8; k++) P2[k] = x->p[k];
            for (int k = 0; k < 16; k++) { u64 v = x->p[8 + k]; P2[32 + k] = (v >> 63) ? (u64)((const u8 *)x + (v & 0xFFFFFFFFull)) : v; }
            fk[0] = x->h[0]; fk[1] = x->h[1]; fk[2] = x->h[2]; P2[32 + R_DI] = (u64)fk;
            ngf_probe_do(P2, x->id, 0); g_w50_crn[4]++; } }
    g_w50_crn[3]++; g_w50_crn[5] += g_ngf_draws_total - d0; g_w50_cr_lastfk = (u64)fk;
    return 1;
}
static void w50_cr_report(void) {
    if (!g_w50_cr) return;
    say("  w50 CBREPLAY (--ngf-cbreplay, dev): calls logged "); say_dec((i64)g_w50_crn[0]); say(", logs sealed "); say_dec((i64)g_w50_crn[2]); say(", re-recorded (reset) "); say_dec((i64)g_w50_crn[1]);
    say("; chunks REPLAYED "); say_dec((i64)g_w50_crn[3]); say(" (calls "); say_dec((i64)g_w50_crn[4]); say(", draws "); say_dec((i64)g_w50_crn[5]); say(", CE writes skipped "); say_dec((i64)g_w50_crn[12]);
    say("); not replayed: no log "); say_dec((i64)g_w50_crn[6]); say(" ("); say_dec((i64)(g_w50_crn[15] >> 10)); say(" K dwords; inside a logged chunk "); say_dec((i64)g_w50_crn[16]); say(")"); say(", size mismatch "); say_dec((i64)g_w50_crn[7]); say(", content changed "); say_dec((i64)g_w50_crn[8]); say(", not replayable "); say_dec((i64)g_w50_crn[9]);
    say("; arena full "); say_dec((i64)g_w50_crn[10]); say(", table full "); say_dec((i64)g_w50_crn[13]); say(", logs freed by age "); say_dec((i64)g_w50_crn[11]); say(", replay cb headers "); say_dec((i64)g_w50_crn[14]); say("\n"); }
/* the probe (game thread): log it, or run it here (sync kinds after the thread's own log is replayed) */
static void ngf_probe(u64 *P, u32 id) {
    if (g_w50_cr && id < NGF_NENT && g_ngf_ent[id].kind != K_FETCHGEN) w50_cr_log(P, id, g_ngf_ent[id].kind);   /* w50 CBREPLAY: at the call, before any deferral */
    if (!g_w50_dr || id >= NGF_NENT) { ngf_probe_do(P, id, 0); return; }
    u8 kind = g_ngf_ent[id].kind;
    if (kind == K_FETCHGEN) { ngf_probe_do(P, id, 0); return; }   /* no cb state: at the call */
    W50DrL *L = w50_dr_me(1);
    if (!L) { __atomic_add_fetch(&g_w50_drn[1], 1, __ATOMIC_RELAXED); ngf_probe_do(P, id, 0); return; }
    if (kind == K_HS) { __atomic_add_fetch(&g_w50_drn[2], 1, __ATOMIC_RELAXED); w50_dr_drain_one(L); ngf_probe_do(P, id, 0); return; }   /* its tessellation config is on the caller's stack (TEB bounds): at the call, in order */
    u64 cb = P[32 + R_DI]; u32 drf = 0;
    if (kind == K_CE_WRITE && g_ngf_desc) { NgfCb *c = ngf_get(cb); if (c && c->key) ngf_ce_write(P, c, (u32)P[32 + R_SI], (u32)P[32 + R_DX]); drf = 1; }   /* the hijack of the return must happen at the call */
    u64 src[2] = {0, 0}; u32 len[2] = {0, 0}; int reg[2] = {-1, -1};
    if (kind == K_RT) { reg[0] = R_DX; len[0] = 20; }   /* rt[0..4]: exactly the words the call path reads */
    else if (kind == K_DRT) { reg[0] = R_SI; len[0] = 28; }   /* rt[0..6] */
    else if (kind == K_UD_V || kind == K_UD_S) { reg[0] = R_CX; len[0] = 16; }
    else if (kind == K_VIEWPORT) { reg[0] = R_DX; len[0] = 12; reg[1] = R_CX; len[1] = 12; }
    int memonly = 0;   /* these the call path reads only when they lie in game memory (mem_ok): copied only then, so the replay decides the same */
    if (kind == K_UD_REGION) { reg[0] = R_CX; len[0] = 4u * ((u32)P[32 + R_R8] > 16 ? 16u : (u32)P[32 + R_R8]); memonly = 1; }
    else if (kind == K_WRITEDATA) { u32 n_ = (u32)P[32 + R_CX]; reg[0] = R_DX; len[0] = 4u * (n_ > 1024 ? 1024u : n_); memonly = 1; }
    else if (kind == K_PSINPUT) { u32 n_ = (u32)P[32 + R_DX]; reg[0] = R_SI; len[0] = 4u * (n_ > 32 ? 32u : n_); }   /* (read unconditionally by the call path) */
    u32 nb = 0; for (int k = 0; k < 2; k++) if (reg[k] >= 0) { src[k] = P[32 + reg[k]]; if (src[k] && src[k] > 0xFFFFull && len[k] && (!memonly || mem_ok(src[k], len[k]))) nb += (len[k] + 7) & ~7u; else len[k] = 0; }   /* copied as the call path reads them (unconditionally): the game's stacks need not match the TEB bounds */
    u32 sz = (u32)sizeof(W50DrE) + nb;
    W50DrE *x = w50_dr_alloc(L, sz);
    x->sz = sz; x->id = id; x->drf = drf; x->nb = nb; x->cb = cb; x->kind = kind; x->t0 = 0;
    x->hok = cb && mem_ok(cb, 8); if (cb) { x->h[0] = ((const u64 *)cb)[0]; x->h[1] = ((const u64 *)cb)[1]; x->h[2] = ((const u64 *)cb)[2]; } else x->h[0] = x->h[1] = x->h[2] = 0;   /* (read as the call path reads them: unconditionally) */
    for (int k = 0; k < 8; k++) x->p[k] = P[k];
    for (int k = 0; k < 16; k++) x->p[8 + k] = P[32 + k];
    { u8 *b = (u8 *)(x + 1); for (int k = 0; k < 2; k++) if (len[k]) { mem_copy(b, (const void *)src[k], len[k]); x->p[8 + reg[k]] = 0x8000000000000000ull | (u64)(b - (u8 *)x); b += (len[k] + 7) & ~7u; } }   /* bit 63: the worker points the register at the copy */
    __atomic_add_fetch(&g_w50_drn[0], 1, __ATOMIC_RELAXED);
    w50_dr_push(L, sz);
}
static u32 __stdcall w50_dr_worker(void *arg) {
    W50DrL *L = (W50DrL *)arg; u32 me = L->ix;
    __atomic_store_n(&g_w50_drc[me].tid, GetCurrentThreadId(), __ATOMIC_RELEASE);
    { u32 n; do { n = __atomic_load_n(&g_w50_ndrw, __ATOMIC_ACQUIRE); if (n > me) break; } while (!__atomic_compare_exchange_n(&g_w50_ndrw, &n, me + 1, 1, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)); }
    u64 P[72]; u32 idle = 0;
    for (;;) {
        u64 t = L->tail, h = __atomic_load_n(&L->head, __ATOMIC_ACQUIRE);
        if (t == h) { if (++idle < 2048) { __builtin_ia32_pause(); continue; }
            __atomic_store_n(&L->sleeping, 1, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&L->head, __ATOMIC_SEQ_CST) == t) WaitForSingleObject(L->ev, 2);
            __atomic_store_n(&L->sleeping, 0, __ATOMIC_RELEASE); continue; }
        idle = 0;
        const W50DrE *x = (const W50DrE *)(L->ring + (t % W50_DR_RING));
        if (x->id == W50_DR_ID_WRAP || (W50_DR_RING - (t % W50_DR_RING)) < sizeof(W50DrE)) {   /* wrap gap */
            u64 gap = W50_DR_RING - (t % W50_DR_RING); __atomic_store_n(&L->tail, t + gap, __ATOMIC_RELEASE); continue; }
        if (x->id == W50_DR_ID_R2) ngf_r2_log((NgfCe *)x->p[0], x->p[1], (u32)x->p[2], (u32)x->p[3]);
        else {
            for (int k = 0; k < 72; k++) P[k] = 0;
            for (int k = 0; k < 8; k++) P[k] = x->p[k];
            for (int k = 0; k < 16; k++) { u64 v = x->p[8 + k]; P[32 + k] = (v >> 63) ? (u64)((const u8 *)x + (v & 0xFFFFFFFFull)) : v; }
            W50DrCur *cu = &g_w50_drc[me]; cu->cb = x->cb; cu->h[0] = x->h[0]; cu->h[1] = x->h[1]; cu->h[2] = x->h[2]; cu->hok = x->hok; cu->on = 1;
            ngf_probe_do(P, x->id, x->drf);
            cu->on = 0; }
        L->n++;
        __atomic_store_n(&L->tail, t + x->sz, __ATOMIC_RELEASE); }
    return 0;
}
static void w50_dr_report(void) {
    if (!g_w50_dr) return;
    say("  w50 DEFREC (--ngf-defrec, dev): game threads with a log "); say_dec((i64)g_w50_ndrl); say(", probe calls logged "); say_dec((i64)g_w50_drn[0]); say(", inline (no log slot) "); say_dec((i64)g_w50_drn[1]);
    say(", sync kinds "); say_dec((i64)g_w50_drn[2]); say(", submit drains that waited "); say_dec((i64)g_w50_drn[3]); say(" ("); say_dec((i64)(g_w50_drn[4] / 1000)); say(" ms), log full waits "); say_dec((i64)g_w50_drn[5]); say("\n"); }
/* the cost of one QPC read (the recorder's own timing reads it twice per call), measured once at install: ns x 100 */
static void ngf_qpc_cost(void) { u64 a = __builtin_ia32_rdtsc(); u64 q0 = plat_ticks(), q = 0; for (int i = 0; i < 20000; i++) q += plat_ticks(); u64 c = __builtin_ia32_rdtsc() - a; (void)q0; (void)q;
    u64 f = plat_ticks_per_sec(); u64 t1 = plat_ticks(); u64 c1 = __builtin_ia32_rdtsc(); while (plat_ticks() - t1 < f / 50) { } u64 cps = (__builtin_ia32_rdtsc() - c1) * 50;   /* cycles per second */
    g_ngf_qpc_ns100 = cps ? c * 100000000000ull / cps / 20000 : 0; }
__declspec(dllimport) int WINAPI GetProcessTimes(void *, u64 *, u64 *, u64 *, u64 *);
static u64 g_ngf_cps;   /* cycle counter rate (cycles / s), measured at install */
static void ngf_prof_report(u32 flips) {
    if (!g_ngf_cps) return;
    ngf_threads_report(flips);
    if (!NGF_PROF) { u64 cr, ex, kt, ut; if (GetProcessTimes(GetCurrentProcess(), &cr, &ex, &kt, &ut)) { say("    process CPU time (all threads, for A/B runs): user "); say_dec((i64)(ut / 10000)); say(" ms, kernel "); say_dec((i64)(kt / 10000)); say(" ms" "\n"); } return; }
    u64 fl = flips ? flips : 1, all = 0, ph[5] = {0, 0, 0, 0, 0}, calls = 0, kc[NGF_KN], kn[NGF_KN]; int nt = 0;
    for (int k = 0; k < NGF_KN; k++) kc[k] = kn[k] = 0;
    for (int i = 0; i < NGF_TP; i++) { NgfTp *t = &g_ngf_tp[i]; if (!t->tid) continue; nt++; all += t->tot; calls += t->calls; for (int k = 0; k < 5; k++) ph[k] += t->ph[k]; for (int k = 0; k < NGF_KN; k++) { kc[k] += t->kc[k]; kn[k] += t->kn[k]; } }
    #define NGF_US(c) ((i64)((c) * 1000000ull / g_ngf_cps / fl))
    say("    recorder profile (cycle counter, N64; inside the handlers, the probe stub's register save / restore NOT included): ");
    say_dec(NGF_US(all)); say(" us / flip over "); say_dec((i64)calls); say(" calls on "); say_dec(nt); say(" threads (slots full: "); say_dec((i64)g_ngf_tp_over);
    say(")\n      by phase (us / flip): lookup "); say_dec(NGF_US(ph[0])); say(", pending flush "); say_dec(NGF_US(ph[1])); say(", key snapshot before "); say_dec(NGF_US(ph[2]));
    say(", entry work incl. the C3 shader path "); say_dec(NGF_US(ph[3])); say(", key snapshot after + compare "); say_dec(NGF_US(ph[4]));
    say("; QPC read "); say_dec((i64)g_ngf_qpc_ns100 / 100); say("."); say_dec((i64)g_ngf_qpc_ns100 % 100); say(" ns (2 per call in the old timing = ");
    say_dec((i64)(2 * calls * g_ngf_qpc_ns100 / 100000 / fl)); say(" us / flip of measurement overhead)");
    say("\n      by entry kind (us / flip, calls / flip, ns / call):");
    for (int k = 0; k < NGF_KN; k++) if (kn[k] && NGF_US(kc[k]) >= 5) { const char *nm = "?"; for (u32 e = 0; e < NGF_NENT; e++) if (g_ngf_ent[e].kind == k) { nm = g_ngf_ent[e].name; break; }
        say(" | "); say(nm); say(" "); say_dec(NGF_US(kc[k])); say(" / "); say_dec((i64)(kn[k] / fl)); say(" / "); say_dec((i64)(kc[k] * 1000000000ull / g_ngf_cps / kn[k])); }
    say("\n      w47 P52 draw entry split (us / flip): shader path (C3 + C4a descriptors, ngf_shader_draw) "); say_dec(NGF_US(g_w47_dp[0]));
    say(", record + tags + attach "); say_dec(NGF_US(g_w47_dp[1])); say(", draws "); say_dec((i64)(g_w47_dp[2] / fl)); say(" / flip");
    say("\n      w47 P53 inside the descriptor path (us / flip): descriptor words (nsh_dc_words) "); say_dec(NGF_US(g_w47_dp[3]));
    say(", C5 binding capture (c5_bind) "); say_dec(NGF_US(g_w47_dp[4])); say(", C5 draw record (c5_end) "); say_dec(NGF_US(g_w47_dp[5]));
    say(", C5 recorded draws "); say_dec((i64)(g_w47_dp[6] / fl)); say(" / flip; of bind + record: C5 buffer copies (c5_copy_i) "); say_dec(NGF_US(g_w47_dp[7]));
    say("\n      by thread (us / flip):");
    for (int i = 0; i < NGF_TP; i++) { NgfTp *t = &g_ngf_tp[i]; if (!t->tid || NGF_US(t->tot) < 20) continue; say(" | tid "); say_dec((i64)t->tid); say(" "); say_dec(NGF_US(t->tot)); }
    { u64 cr, ex, kt, ut; if (GetProcessTimes(GetCurrentProcess(), &cr, &ex, &kt, &ut)) { say("\n      process CPU time (all threads, for A/B runs): user "); say_dec((i64)(ut / 10000)); say(" ms, kernel "); say_dec((i64)(kt / 10000)); say(" ms"); } }
    say("\n");
    #undef NGF_US
}

/* a relocatable prefix of at least 5 bytes (the jmp) and at most 8, ending on an instruction boundary; 0 = not supported */
static int ngf_prefix(const u8 *p) {
    int n = 0;
    for (int g = 0; g < 6 && n < 5; g++) {
        if (p[n] == 0x55) n += 1;                                                       /* push rbp */
        else if (p[n] == 0x48 && p[n + 1] == 0x89 && p[n + 2] == 0xe5) n += 3;          /* mov rbp,rsp */
        else if (p[n] == 0x41 && p[n + 1] >= 0x50 && p[n + 1] <= 0x57) n += 2;          /* push r8..r15 */
        else if (p[n] >= 0x50 && p[n] <= 0x57) n += 1;                                  /* push rax..rdi */
        else if (p[n] == 0x48 && p[n + 1] == 0x89 && p[n + 2] == 0x77) n += 4;          /* mov [rdi+disp8],rsi */
        else if (p[n] == 0x48 && p[n + 1] == 0x89 && p[n + 2] == 0x37) n += 3;          /* mov [rdi],rsi */
        else return 0;
    }
    return n >= 5 && n <= 8 ? n : 0;
}
static void ngf_install(Module *m, u8 *limit) {
    { u64 f = plat_ticks_per_sec(), t1 = plat_ticks(), c1 = __builtin_ia32_rdtsc(); while (plat_ticks() - t1 < f / 50) { } g_ngf_cps = (__builtin_ia32_rdtsc() - c1) * 50; ngf_qpc_cost(); }   /* N64 */
    if (g_feas_attr || g_feas_census) { say("  NGF shadow: not installed - mutually exclusive with --feas-attr / --feas-census (both probe the same Gnm entries)\n"); g_ngf_shadow = 0; return; }
    if (!g_stub_w) { say("  NGF shadow: no stub area - not installed\n"); g_ngf_shadow = 0; return; }
    g_ngf_cb = (NgfCb *)plat_reserve_any((u64)NGF_CB_MAX * sizeof(NgfCb));
    if (!g_ngf_cb || !plat_commit_rw(g_ngf_cb, (u64)NGF_CB_MAX * sizeof(NgfCb))) { say("  NGF shadow: state allocation failed - not installed\n"); g_ngf_cb = 0; g_ngf_shadow = 0; return; }
    g_ngf_draws = (NgfDraw *)plat_reserve_any((u64)NGF_LIST_MAX * NGF_LIST_DRAWS * sizeof(NgfDraw));   /* address space only; committed per list on demand */
    if (!g_ngf_draws) say("  NGF shadow: draw-record space could not be reserved - draws will not be recorded\n");
    u8 *w = g_stub_w;
    if (g_ngf_desc && w + 1024 <= limit) {   /* C4a-2: the exit stub of the writeConstRam return hook (as ngf_res.c g_nr_exit): sub rsp,8 re-creates the slot the function's ret popped, the handler restores the return address */
        u8 *retb = w; *w++ = 0xC3; w = (u8 *)(((u64)w + 15) & ~15ull);
        g_ngf_exit = w; w[0] = 0x48; w[1] = 0x83; w[2] = 0xec; w[3] = 0x08;
        w = probe_emit_stub(w + 4, 0, m->base, 0, retb, (void *)&ngf_ce_exit_probe);
    } else if (g_ngf_desc) say("  NGF desc: no stub space for the CE exit stub - writeConstRam payloads will not be captured\n");
    if (g_ngf_nlib) for (u32 t = 0; t < sizeof g_nlib_tab / sizeof g_nlib_tab[0]; t++) for (int k = 0; k < NGF_NENT; k++) if (g_ngf_ent[k].va == g_nlib_tab[t].va) g_nlib_ndw[k] = g_nlib_tab[t].ndw;   /* w50 stage 1 */
    for (int k = 0; k < (g_ngf_shaders ? (g_ngf_c5_frame ? NGF_NENT : NGF_NENT_C3) : NGF_NBASE); k++) {   /* C5 compute entries only with --ngf-c5-frame */
        u32 va = g_ngf_ent[k].va; u8 *p = m->base + va;
        if (g_nlib_ndw[k]) {   /* w50 stage 1: a replacing entry - jmp to a stub that records, keeps the allocation contract and returns to the caller */
            u8 kd = g_ngf_ent[k].kind;
            g_nlib_rec[k] = !((kd == K_DMA && !g_ngf_c5_dmaprobe && !g_ngf_c5_append && !g_ngf_s0) || (kd == K_FULLBAR && !g_ngf_sync_log && !g_ngf_w9wb) || (kd == K_ARGC && !g_ngf_argc && !g_ngf_lmeas && !(g_ngf_w9wb && w9_syncpt_ent(va)) && !n453_so_ent(va))
                              || (kd == K_AAMASK && !g_ngf_aamask && !g_ngf_argc && !g_ngf_lmeas) || ((kd == K_LS || kd == K_HS) && !g_ngf_c5_tess) || (kd >= K_ES && kd <= K_GSVSIS && !g_ngf_gs));
            if (w + 512 > limit || (u64)va + 16 > m->size) { g_ngf_refused++; say("  NGF native lib: entry "); say_hex(va); say(" not installed (no stub space)\n"); continue; }
            u8 *st = w; w = probe_emit_stub(w, (u32)k, p, 0, 0, (void *)&ngf_nlib_entry);
            p[0] = 0xe9; *(i32 *)(p + 1) = (i32)(st - (p + 5));
            g_ngf_inst_ok[k] = 1; g_ngf_ninst++; g_nlib_n[3]++; continue; }
        if (g_ngf_ent[k].kind == K_DMA && !g_ngf_c5_dmaprobe && !g_ngf_c5_append && !g_ngf_s0) continue;   /* w46_1: also for --ngf-s0 */
        if (g_ngf_ent[k].kind == K_FULLBAR && !g_ngf_sync_log && !g_ngf_w9wb) continue;   /* w46 S2; audit w9 WAITBAR */
        if (g_ngf_ent[k].kind == K_ARGC && !g_ngf_argc && !g_ngf_lmeas && !(g_ngf_w9wb && w9_syncpt_ent(va)) && !n453_so_ent(va)) continue;   /* w46_m9_18; w50 stage 0; audit w9 WAITBAR */
        if (g_ngf_ent[k].kind == K_AAMASK && !g_ngf_aamask && !g_ngf_argc && !g_ngf_lmeas) continue;   /* w50 S1 */
        if ((g_ngf_ent[k].kind == K_LS || g_ngf_ent[k].kind == K_HS) && !g_ngf_c5_tess) continue;
        if (g_ngf_ent[k].kind >= K_ES && g_ngf_ent[k].kind <= K_GSVSIS && !g_ngf_gs) continue;   /* w60_214 */   /* w60_186 */   /* w60_163: also for --ngf-c5-append */   /* w60_160: only with --ngf-c5-dmaprobe */
        int n = (u64)va + 16 <= m->size ? ngf_prefix(p) : 0;
        if (!n || w + 512 > limit) { g_ngf_refused++; say("  NGF shadow: entry "); say_hex(va); say(" "); say(g_ngf_ent[k].name); say(" not installed (prologue not supported / no stub space)\n"); continue; }
        u8 *st = w; w = probe_emit_stub(w, (u32)k, p, n, p + n, (void *)&ngf_probe);
        p[0] = 0xe9; *(i32 *)(p + 1) = (i32)(st - (p + 5)); for (int i = 5; i < n; i++) p[i] = 0x90;
        g_ngf_inst_ok[k] = 1; g_ngf_ninst++;
    }
    g_stub_w = w; g_ngf_on = 1;
    say("  NGF shadow (--ngf-shadow, development): "); say_dec(g_ngf_ninst); say(" of 48 P0 Gnm entries probed, not installed "); say_dec(g_ngf_refused); say("\n");
}
