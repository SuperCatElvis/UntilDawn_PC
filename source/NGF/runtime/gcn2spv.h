/* gcn2spv.h - GCN gen2 (PS4) -> SPIR-V translator, public interface */
#ifndef GCN2SPV_H
#define GCN2SPV_H
#ifndef G2S_TYPES
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32; typedef unsigned long long u64;
typedef int i32; typedef long long i64;
#endif

enum { G2S_VS = 0, G2S_PS = 1, G2S_CS = 2 };
#define G2S_MAX_TEX 32
/* t196 render scale: G2SIn.diag_salt = G2S_RS_TAG | num << 8 | den (scale num / den > 1); the shader then has 38 push-constant
   words (see "render scale" in gcn2spv.c) */
#define G2S_RS_TAG 0x52540000u
/* w7_prep: salt bit 14 = ratio-generic (--rs-generic): num, den and what is derived from them are not constants of the
   shader but eight more push-constant words (38..45: num, den, RS_E, floor(2^32 / 2num) + 1, floor(2^32 / 2den) + 1, and
   as floats num / den, den / num, the shift) - one SPIR-V module, one driver pipeline for every scale; the salt's num /
   den bits are 0 */
#define G2S_RS_GEN 0x4000u
#define G2S_W30_FPMAX 0x1000u   /* w30_visual --rs-depth-max (with G2S_RS_GEN, compute only): see gcn2spv.c EM.w30_fpmax */
/* w2: the sub-pixel shift of even denominators (see RS_E in gcn2spv.c); salt bit 7 = translated without it (--rs-no-shift) */
static int g2s_opt_rs_noshift;
#define RS_E(d) (g2s_opt_rs_noshift ? 0u : (u32)!((d) & 1u))
static float g2s_rs_shift(unsigned den) { return RS_E(den) ? 0.5f / (float)den : 0.0f; }   /* in physical pixels */
#define G2S_MAX_INST 32768

/* Native binding mode (udshaderc, RENDERER_PLAN stage 2). The SPIR-V does not depend on descriptor values or game
   memory: every resource use gets the Vulkan binding of its origin (renderer/udr_bindplan.c), and the descriptor words
   given here are only shapes (image type and number format, buffer data format and swizzle), never addresses.
   - images: OpTypeImage at the image binding, separate OpTypeSampler at the sampler binding;
   - buffers, constant buffers (s_buffer_load) and pointer tables (s_load): storage buffers bound at the start of the
     range the descriptor or pointer describes; offsets are computed in the shader exactly as on the PS4, and the
     range checks use the descriptor words in SGPRs at run time;
   - user SGPRs come from push constants (as in E6 mode); nothing is folded on the CPU.
   Anything that would need an address outside these bindings (GDS, fetch shaders, tessellation scratch) fails the
   translation with a message. */
enum { G2S_NU_IMAGE = 1, G2S_NU_SAMPLER, G2S_NU_BUFFER, G2S_NU_CBUF, G2S_NU_TABLE };
#define G2S_NAT_USES 1024
#define G2S_NAT_BINDS 64
typedef struct {
    int nuse; struct { u32 pc; u16 use, binding; } use[G2S_NAT_USES];   /* per resource instruction: its binding */
    int nshape; struct { u32 binding; u32 w[8]; } shape[G2S_NAT_BINDS]; /* image / sampler / buffer descriptor shapes */
} G2SNative;

typedef struct {
    int stage;
    u64 code_addr;                 /* GPU address of the shader (fetch shader addresses are found via user data) */
    u32 user_data[16]; u32 n_user;
    u32 rsrc1, rsrc2;              /* SPI_SHADER_PGM_RSRC1/2 (VS, PS) or COMPUTE_PGM_RSRC1/2 */
    u32 ps_input_ena, ps_input_addr, ps_in_control, ps_input_cntl[32];
    u32 cs_threads[3];
    u32 tex_binding_base;          /* first texture binding (VS 1, PS 17, CS 1); 0 means 1 */
    int fix_z;                     /* VS: remap GL-style clip z (-w..w) to Vulkan (0..w) */
    u32 sdata_binding;
    int allow_append;
    int no_bounds;                 /* skip buffer range checks */
    int probe;                     /* diagnostic: count block entries / image stores in GDS at G2S_PROBE_OFF */
    int nan_probe;                 /* diagnostic: count, per instruction, the lanes whose first non-finite value it made (GDS at G2S_PROBE_OFF + 4 * 0xA00) */
    int mem_slow_count;            /* diagnostic (E6): count memory accesses that miss the page table (GDS dwords at G2S_SLOW_OFF: loads, loads not found,
                                      stores; the first such address of each kind at G2S_SLOW_OFF + 0x40 + 8 * kind) */
    /* tessellation emulation: LDS traffic goes to a scratch buffer (tess_base + threadgroup * tess_stride)
       tess_mode 1: LS run as a compute shader, one invocation per patch control point (push constants 64..: index buffer lo, hi, type 0 u16 / 1 u32 / 2 none, first index, total control points)
       tess_mode 2: VS in domain-shader mode run as a vertex shader, one vertex per patch corner (u, v) */
    int tess_mode; u32 tess_stride, tess_ppt, tess_cp; u64 tess_base;
    u32 exp_flags;                 /* diagnostic experiment: 1 = atomics off, 2 = memory/image stores off, 4 = texture reads off,
                                      tessellation passes: 8 = LDS reads off (zeros), 16 = S_BARRIER off, 32 = LDS writes off;
                                      64 = scalar loads of GPU-written memory folded anyway (CPU copy; may be stale) */
    int ps_early_z;                /* PS: depth/stencil test before the shader (DB_SHADER_CONTROL Z_ORDER early), needed when the PS writes memory */
    int no_structure;              /* keep the state-machine translation (diagnostic) */
    int no_wave_sync;              /* compute+LDS: do not emulate wave lockstep */              /* translate DS_APPEND / DS_CONSUME (emulated GDS counters) */             /* != 0: scalar loads from addresses known on the CPU read a per-draw buffer at this binding */
    /* != 0 when [addr, addr+4*n) is written by GPU shaders (its values exist only on the GPU: do not fold scalar loads from it) */
    int (*gpu_written)(void *ctx, u64 addr, u32 n);   /* w2: 0 no; 1 held in a VRAM copy (always read by the GPU); 2 a GPU write is in flight and RAM still has the old bytes; 3 in flight, but the CPU reads the new bytes (WRITE_DATA overlay). The memo keeps the class. */
    /* memory reader: returns 1 when [addr, addr+4*n) is readable game memory */
    int (*read)(void *ctx, u64 addr, u32 *out, u32 n);
    void *ctx;
    const G2SNative *native;       /* != 0: native binding mode (above) */
    const u32 *fetch_code; u32 fetch_bytes;   /* native mode: the fetch shader the VS calls (S_SWAPPC_B64), given by the caller */
    /* native mode, tessellation (tess_mode != 0): the scratch buffer holding the LDS blocks, and for the LS pass (mode 1) the
       index buffer (0xFFFF: not indexed); both are storage buffer bindings that the caller lists in native->use with
       pc 0xFFFFFFFF so they get memory helpers */
    u32 nat_tess_binding, nat_index_binding;
    /* native mode, geometry-shader pipeline emulation (the PS4 runs ES -> GS -> copy VS through memory rings):
       1 = ES run as a compute pass, one invocation per input vertex of every primitive (vertex id from the index buffer
           at nat_index_binding or the invocation number; push constants 64..: as tess_mode 1), es2gs offset per 64;
       2 = GS run as a compute pass, one invocation per input primitive; GS_EMIT messages are counted per invocation
           into the buffer at nat_tess_binding (dword per invocation);
       3 = copy VS: vertex t * gs_maxv + e reads GS invocation t's vertex min(e, count - 1) (count from nat_tess_binding).
       Ring layouts: ESGS gs_esgs_itemsize dwords per vertex (64 lanes, swizzled per dword); GSVS as the GS write V#
       (index stride gs_ring_is lanes, element gs_ring_es bytes, record stride gs_ring_stride bytes), gs_wave_bytes per wave. */
    int gs_mode; u32 gs_vpp, gs_esgs_itemsize, gs_maxv, gs_ring_is, gs_ring_es, gs_ring_stride, gs_wave_bytes;
    /* E6 (not native) geometry emulation (STATUS 48): the rings, the emit counts and a header live in the scratch region at
       gs_base (layout G2S_GS_*). Which buffer accesses are ring accesses is decided at run time from the V# used (E6 does
       not know the ring descriptors on the CPU): ES: swizzled / ADD_TID stores (their base is noted in the header); GS:
       swizzled / ADD_TID stores (GSVS; base, words 1 and 3 noted) and loads at the noted ESGS base; copy VS: loads at the
       noted GSVS base. gs_mode 1 / 2 push constants (dwords 16..): index buffer lo, hi, type (0 u16, 1 u32, 2 none),
       first index, total invocations, invocations per instance. gs_mode 3: the copy VS is drawn as a list of the output
       strips' triangles (gs_out_prim 2) or line segments (1), per GS invocation maxv - 2 triangles / maxv - 1 segments;
       those past the emitted count or crossing a cut are degenerate. Each invocation's record (16 bytes at
       G2S_GS_CNT + 16 * invocation): emitted count, then a 64-bit mask of the vertices that start a new strip (cuts). */
    u32 gs_out_prim; u64 gs_base;
    /* native mode, real tessellation (the PS4's subdivision instead of E6's factor 1):
       tess_mode 3 = HS run as a compute pass, one invocation per output control point (tess_ocp per patch) of each
           patch, tess_ppt patches per threadgroup sharing the LS's LDS block; v0 = patch id, v1 = relative patch id |
           control point id << 8; the SGPR after the user data = the threadgroup's offset in the tessellation-factor
           buffer (tess_tf_bytes per patch); push constant 64 + 4 * 20 = the number of patches;
       tess_mode 4 = VS in domain-shader mode over the tessellator's points: vertex i reads u, v (floats) and its patch
           id from dwords 4i .. 4i + 2 of the buffer at nat_index_binding. */
    u32 tess_ocp, tess_tf_bytes;
    /* w60_190 NATIVE Vulkan tessellation stages (native mode only; NGF_TESS_GS_NOTE.md s6). The relative patch id and the LS's
       vertex-in-group index are 0, so every LDS address is local to one patch: control point cp's record = bytes
       [cp * tess_stride, (cp + 1) * tess_stride). Records travel as interface variables (uvec4 x tess_nloc at locations 0..):
       tess_mode 5 = LS as a Vulkan VERTEX shader: each LDS write (address A) -> component A / 4 of its per-vertex output record;
       tess_mode 6 = HS as a TESSELLATION CONTROL shader, OutputVertices tess_ocp (= tess_cp: pass-through, gl_out[i] = gl_in[i]);
           v0 = PrimitiveId, v1 = InvocationId << 8; LDS reads below tess_cp * tess_stride -> gl_in[A / stride]; LDS accesses above
           (its patch-constant area) -> a private array; its 4 BUFFER_STORE_DWORDs (the factor V#) -> gl_TessLevelOuter[0..2] /
           gl_TessLevelInner[0] (triangles), clamped to [tess_minl, tess_maxl] (the HS registers' levels, float bits);
       tess_mode 7 = the domain VS as a TESSELLATION EVALUATION shader: Triangles, spacing from tess_part (0 / 1 integer -> Equal,
           2 FractionalOdd, 3 FractionalEven), winding from tess_topo (2 cw, 3 ccw); v0 = TessCoord.x, v1 = TessCoord.y, v2 = 0,
           v3 = PrimitiveId; LDS reads -> gl_in[A / stride]. */
    u32 tess_nloc, tess_maxl, tess_minl, tess_part, tess_topo;
    /* audit w11 (native tess, all 0 = unchanged): tess_flags bit 0 (--ngf-c5-tess-tfcull) = an outer factor <= 0 or NaN is NOT clamped (the patch is
       culled, as the PS4 tessellator does); bit 1 (--ngf-c5-tess-pc) = the patch-constant LDS area [tess_pcbase, + tess_pcbytes) travels HS -> DS
       as Patch interface variables (uvec4 at locations tess_nloc..), and an HS write into its own control point's record goes to gl_out[InvocationId] */
    u32 tess_flags, tess_pcbase, tess_pcbytes;
    /* E6, tess_mode 3 (STATUS 61): when the LDS block (tess_stride bytes) fits in this many bytes of workgroup memory, the
       HS copies its block from the scratch buffer into workgroup memory at the start and reads it there; its LDS writes go
       to both (the domain shader reads the scratch buffer). 0: every LDS access goes to the scratch buffer. */
    u32 tess_shared_max;
    /* w60_214 NATIVE Vulkan GEOMETRY stage (--ngf-gs; native mode only; NGF_TESS_GS_NOTE.md s4). The ES -> GS and GS -> copy-VS
       hand-offs are resolved at translation time into interface variables (no ring buffers, no PS4 ring layout at run time):
       gsn_mode 1 = ES as a Vulkan VERTEX shader: every MUBUF store (inst offset + soffset = byte A, the SGPR after the user data
           = 0) -> dword A / 4 of its output record (uvec4 x gsn_nloc at locations 0..);
       gsn_mode 2 = GS as a GEOMETRY shader (gsn_vpp input vertices: 1 points, 2 lines, 3 triangles): the vertex handles
           (v0 v1 v3 v4 v5 v6) = 0..5, v2 = PrimitiveId, v7 = InvocationId; a load with offen / glc / slc at byte A reads input
           vertex (A >> 2) & 63, dword A >> 8 (the program's own handle x 4 + dword x 256 arithmetic); every MUBUF store at byte A
           -> private dword A / 4 (component c of output vertex j at c * gsn_maxv + j); EMIT (s_sendmsg GS op 2 / 3, stream 0)
           -> the outputs of vertex <emit count> from gsn_map + EmitVertex; CUT (op 1 / 3) -> EndPrimitive.
       gsn_map: the copy VS's exports, found by g2s_gsn_copymap: [0..3] = Position x y z w, [4 + 4p + i] = parameter p component i;
           each entry = GSVS component (0..gsn_ncomp-1), G2S_GSN_ZERO (0.0), G2S_GSN_ONE (1.0) or G2S_GSN_NONE (not written).
       gsn_oprim: 0 points, 1 line strip, 2 triangle strip. */
    int gsn_mode; u32 gsn_nloc, gsn_vpp, gsn_maxv, gsn_ncomp, gsn_oprim, gsn_ninst, gsn_nparam;
    u32 gsn_flags;   /* audit w11 (--ngf-gs-s0): bit 0 = EMIT / CUT to stream 1-3 are not rasterized (VGT_STRMOUT_CONFIG: no stream-out, rasterized stream 0) -> no-ops */
    u16 gsn_map[4 + 4 * 32];
    /* native mode: GCN rounding of multiply-adds. V_MAD / V_MAC and separate V_MUL + V_ADD round the product, V_FMA does
       not; SPIR-V lets the driver fuse any OpFMul into an add unless it is decorated NoContraction. 1: every OpFMul gets
       it and V_FMA_F32 becomes Fma (STATUS 30c). */
    int nat_no_contract;
    /* native mode, pixel shaders: GCN branches are decided for the whole wave (s_cbranch_execz / vccz / scc0 only when no
       lane has the bit, execnz / vccnz / scc1 when any has), so lanes that are masked off - pixels an alpha test removed,
       helper lanes - keep running the block with EXEC 0 and still provide implicit derivatives. In the one-invocation-
       per-lane model a per-lane branch splits 2x2 quads before implicit-LOD samples (undefined derivatives in Vulkan).
       1: every conditional branch of a PS is decided for its quad (OpGroupNonUniformQuadSwap) (STATUS 30t). */
    int nat_quad_branch;
    /* w46_m9_14 native mode, pixel shaders that can observe helper invocations (atomics / storage writes, GF_LIVE): EXEC starts as
       the covered pixels only and S_WQM_B64 turns helpers on, as on the console (STATUS 52e). 0 = every invocation starts live. */
    int nat_live_exec;
    /* diagnostic (pixel shaders): dbg_pc != 0 -> right after the instruction at byte offset dbg_pc - 1, the VGPRs numbered by
       the four bytes of dbg_regs (byte 0 first) are kept, and the MRT0 export writes them (bits as floats) instead of the
       shader's colour, at every export of the program; no lane is discarded (pixels the shader removes show their values
       too). Lanes that never pass that instruction export -7777.0. The caller gives MRT0 an RGBA32F image without
       blending, so the values arrive unchanged (udr_capconv --dbg-ps). */
    u32 dbg_pc, dbg_regs;
    /* 1: texel offsets of IMAGE_SAMPLE*_O / IMAGE_GATHER4*_O are ignored (the behaviour before STATUS 41; diagnostic).
       0 (default): they are applied as the SPIR-V Offset image operand (ImageGatherExtended). The game's shadow
       filtering is 2x2 comparison gathers at texel offsets (IMAGE_GATHER4_C_O: 853 uses in 275 programs of the corpus). */
    int no_tex_offsets;
    /* STATUS 88 (hardware independence; both off by default, the renderer's --float-controls / --exact-mad):
       fp_ctl: fp32 execution modes to declare, so every GPU rounds the same way (bits: 1 DenormPreserve, 2 DenormFlushToZero,
       4 RoundingModeRTE, 8 RoundingModeRTZ, 16 SignedZeroInfNanPreserve; the renderer sets only what the device supports,
       from the shader's own FLOAT_MODE); exact_mad: V_MAD_F32 is a multiply rounded before the add (NoContraction on the
       multiply) and V_FMA_F32 a fused multiply-add, as on GCN, instead of leaving the choice to the driver. */
    u32 fp_ctl; int exact_mad;
    /* E6 pixel shaders (STATUS 52): EXEC starts as the GCN live mask - helper invocations 0 - and S_WQM_B64 turns the
       helpers on, so a copy of EXEC taken before it (s_mov_b64 s16, exec) is the live mask as on the PS4 and the
       instructions the program restricts to it (atomics, stores) skip the helpers; helpers are never discarded at an
       export. 1: the behaviour before STATUS 52 (every invocation starts with EXEC 1; diagnostic). */
    int ps_helpers_on;
    /* t103 (WIP 0.1.2 AMD report): 1 = every E6 pixel shader decides its conditional branches for the 2x2 quad, as GCN
       decides them for the wave (the quad_br rule that STATUS 52 applies only to shaders with quad swizzles). Without it
       a per-lane branch can split a quad before an implicit-LOD texture sample: undefined derivatives in Vulkan, harmless
       speckles on NVIDIA (STATUS 31c), noise and black 2x2 / 8x8 blocks on AMD RDNA. */
    int quad_branch_all;
    /* t104: the device's maxComputeSharedMemorySize in bytes (0 = not given: the old behaviour). A compute program whose
       LDS plus the 12 bytes of wave-vote slots (wave_sync, 3 x u32) would not fit borrows the last LDS dword for each vote
       instead (saved by local invocation 0, restored after the vote, between workgroup barriers), so its workgroup memory
       is exactly the program's own LDS size. Same results, more barriers per vote; only used where the slots do not fit
       (32 KB-LDS programs on 32 KB devices). */
    u32 max_shared;
    /* t105 (diagnostic modes): zero_regs gives every VGPR / SGPR variable the initial value 0 (a register read before
       any write is then 0 on every GPU instead of an undefined value the driver's compiler may treat as anything);
       diag_salt only changes the translation key, so a renderer diagnostic mode gets its own modules and pipelines */
    int zero_regs; u32 diag_salt;
    /* t106: the PS4 live-mask EXEC (helper invocations start off, STATUS 52) only in pixel shaders where it can be
       observed: memory writes / atomics / append, cross-lane reads (ds_swizzle, readlane, mbcnt) or lane-mask counts.
       Elsewhere the helpers run like covered pixels, as in a normal Vulkan fragment shader; their results only feed
       derivatives, as on the PS4 after S_WQM_B64. (a player's AMD GPU: with the live-mask EXEC in every pixel shader,
       alpha-tested vegetation lost whole 8x8 blocks; t105 mode 2 rendered it correctly.) */
    int helpers_auto;
    /* R1-b (NGF --ngf-typed): typed shader-stage inputs. ty = 1: these decide, and rsrc1 / rsrc2 / ps_input_* are 0 and unused
       (graphics VS / PS only; compute and E6 keep ty = 0). nvgpr = VGPR count, vcc = vertex-shader input components after the
       vertex id (instance ids), interp = interpolant set (bit order of the PS VGPR layout), per PS input: vertex-output slot
       and flags (bit 0 flat, bit 1 constant default, bits 2-3 which default) */
    u32 ty, ty_nvgpr, ty_vcc, ty_interp;
    u8 ty_in_loc[32], ty_in_fl[32];
    /* C5 (NGF compute, w60_122): typed compute inputs, decoded by NGF from the setCsShader argument (ty = 1): LDS dwords per group,
       thread-id components after X (0-2), work-group id components present (bit k = axis k), thread-group size SGPR present */
    u32 ty_cs_lds_dw, ty_cs_tidig, ty_cs_tgid, ty_cs_tgsize;
    /* w60_204 (NGF --ngf-mrt-int, dev): per colour target 0-7 the numeric type of the attachment (0 float / normalised, 1 unsigned
       integer, 2 signed integer). Non-zero: that MRT export is an integer output (raw export bits; a compressed export holds two
       16-bit integers per dword), as the Vulkan attachment's numeric type requires. 0 everywhere = the float outputs as before. */
    u8 ps_mrt_int[8];
    /* n635 (w50 27 Dec): CB_SHADER_MASK with a hole (bit s = colour slot s has a non-zero nibble). The GPU's export k goes to the
       k-th such slot (SPI packs SPI_SHADER_COL_FORMAT, CB_SHADER_MASK stays per slot). 0 = no hole: export k is slot k. */
    u32 ps_cb_slots;
    /* w50 S1 (NGF --ngf-aamask): the game's sample mask on a single-sample target, as a 4-bit pixel mask of each 2x2 quad (bit 0 X0Y0, 1 X1Y0,
       2 X0Y1, 3 X1Y1). 0 or 0xF = every pixel. Otherwise the pixels outside it are demoted to helpers at the start (they still help their
       quad's derivatives, as uncovered pixels do on the GPU, but write nothing). */
    u32 ps_quad_mask;
    u32 vs_bigpos;   /* w50 DIAGNOSTIC (--ngf-diag-bigpos): VS position = vertex-index pattern */
    u32 ps_nokill;   /* w50 DIAGNOSTIC (--ngf-diag-nokill-ps): V_CMPX* do not change EXEC in this PS (alpha / clip tests pass) */
} G2SIn;
u32 g2s_code_extent(const u32 *code, u32 maxdw);
extern int g2s_native_guard, g2s_native_loopctl;
extern int g2s_invpos;   /* w60_218 (--ngf-invpos) */
extern int g2s_native_bias;   /* P1b: byte-bias table at binding G2S_BIAS_BINDING (--ngf-mem) */
int g2s_disasm1(const unsigned int *w, unsigned int avail, const char **name, int *endpgm);   /* n185 (dev): instruction listing */
extern int g2s_native_pcf; extern unsigned long long g2s_pcf_n;   /* n232 PCFW */
extern int g2s_native_sofs;   /* w50 SOFS (--ngf-sample-offsets, dev, OFF) */
/* n234 (audit w4 S1-S5, S7 / w2 PCFFP): translation gates, dev, all OFF. Counters = translation sites where the new path ran:
   [0] CMPCLASS [1] BUFOOB [2] MRTZMASK [3] PSFIXED [4] PKRTZ exact [5] RTCMP [6] PCFFP */
extern int g2s_cmpclass, g2s_bufoob, g2s_mrtzmask, g2s_psfixed, g2s_rtcmp; extern unsigned long long g2s_n234_n[8];
/* n234: key bits of these gates (0 when all OFF = n233 keys). pkrtz / pcf get a bit too: their translation changed in n234 */
extern int udr_res_smrd_lit_dw;   /* audit w12 W12-3 (renderer/udr_shader_res.c): its descriptor origins are part of every variant -> a key bit */
#define G2S_N234_KEYBITS() ((unsigned long long)((g2s_cmpclass ? 1u : 0u) | (g2s_bufoob ? 2u : 0u) | (g2s_mrtzmask ? 4u : 0u) | (g2s_psfixed ? 8u : 0u) \
    | (g2s_rtcmp ? 16u : 0u) | (g2s_pkrtz ? 32u : 0u) | (g2s_native_pcf ? 64u : 0u) | (udr_res_smrd_lit_dw ? 128u : 0u)))
extern int g2s_native_spantab, g2s_native_wext, g2s_pkrtz;   /* w60_248 (--ngf-mem-spantab / --ngf-mem-wext, dev, off): span-table lookup + written-extent atomics */
extern unsigned long long g2s_diag_bigpos[2]; extern volatile unsigned g2s_diag_bigpos_n;   /* w50 BIGPOS (dev) */
#define G2S_SO_BINDING 45   /* n453 (agent GROUND, switch 0x873): the stream-out target of a native geometry stage (gsn_flags bit 1): written storage buffer, 48 bytes per input primitive */
#define G2S_GSN_SO 0x80000000u   /* n453: g2s_gsn_copymap sets this bit in *nparam when the copy VS also stores its position components to the stream-out buffer */
#define G2S_BIAS_BINDING 47   /* N81: native-mode loop guard / loop control experiment modes */
extern volatile unsigned long g2s_lk_tag_tid; extern volatile unsigned long long g2s_lk_wait[2], g2s_lk_hold[2], g2s_lk_n[2], g2s_lk_cont[2];   /* N55: shared translator lock (dev) */   /* N43: program extent by the decoder end rule (0 = none within maxdw) */

typedef struct {
    u32 tsharp[8], ssharp[4];
    int storage;                   /* image_store (storage image) */
    int is_int;                    /* uint/sint numeric format */
} G2STex;

typedef struct {
    u32 *spv; u32 n;               /* SPIR-V words (owned; free with g2s_free) */
    G2STex tex[G2S_MAX_TEX]; int ntex;
    u32 vs_params;                 /* VS: highest param index exported + 1 */
    u32 ps_mrt_mask;               /* PS: MRTs written */
    u32 ps_inputs;                 /* PS: number of interpolated inputs */
    int uses_lds;
    int writes_mem;                /* stores / atomics to buffers or images, or GDS append: later readers need a barrier */
    u64 fetch_addr;
    u32 n_inst;
    int cached;                    /* spv belongs to the translation cache (do not free) */
    int structured;                /* emitted as structured control flow (else: state machine) */
    u64 key;                       /* translation cache key */
    char err[160];
    /* scalar loads folded into the per-draw buffer, in slot order: copy cnt dwords from addr for each */
    u32 nfold, fold_dw; u64 fold_addr[256]; u8 fold_cnt[256];
    /* buffer ranges this shader writes (stores / atomics with known descriptors) */
    u32 nwr; u64 wr_lo[16], wr_hi[16];
    /* buffer ranges this shader reads on the GPU (loads with known descriptors, the fetch shader's vertex buffers, scalar
       buffer loads that are not folded): what E6 may mirror in VRAM (STATUS 55); wr_unknown: stores / atomics through a
       descriptor not known when translating */
    u32 nrd; u64 rd_lo[16], rd_hi[16]; int wr_unknown;
} G2SOut;

/* page table window (see gcn2spv.c): one u64 device address per 64 KB page */
#define G2S_PT_BASE 0x200000000ull
#define G2S_PT_SIZE 0x4B00000000ull   /* covers 8 GB .. 308 GB (38.5 MB of table; t130: was 256 GB / 32 MB - the game's 468 heap slots, 512 MB apart, end at 0x4C80000000) */
#define G2S_GDS_BASE 0x4CF0000000ull   /* emulated GDS (64 KB), inside the page-table window, above the game's heap slots (t130: was 0x3F80000000) */
#define G2S_MIPFB_BASE 0x4CF0100000ull   /* popin: mip statistics feedback table (g2s_mip_fb), 65536 slots of 16 bytes */
#define G2S_MIPFB_SIZE 0x100000ull
extern int g2s_mip_fb; extern int g2s_mip_test;
#define G2S_TESS_BASE 0x4C80000000ull   /* tessellation scratch buffer (inside the page-table window; t130: was 0x3F00000000) */
#define G2S_TESS_SIZE 0x4000000ull
#define G2S_GS_BASE 0x4C90000000ull    /* geometry-shader scratch (E6, STATUS 48): header, emit records, ESGS and GSVS rings (t130: was 0x3F10000000) */
#define G2S_GS_SIZE 0x8000000ull
#define G2S_GS_HDR 0x0u                 /* dwords: ESGS base lo, hi; GSVS base lo, hi; GSVS V# word 1, word 3 */
#define G2S_GS_CNT 0x10000u             /* 16 bytes per GS invocation */
#define G2S_GS_CNT_MAX 0x7F0000u
#define G2S_GS_ESGS 0x800000u
#define G2S_GS_ESGS_MAX 0x2000000u
#define G2S_GS_GSVS 0x2800000u
#define G2S_GS_GSVS_MAX 0x5800000u
#define G2S_SLOW_OFF 0xFF00u   /* mem_slow_count counters inside the emulated GDS */
#define G2S_PROBE_OFF 0x8000u   /* probe counters inside the emulated GDS: [blk] entered, [0x400+blk] entered with EXEC, [0x800+k] image store k with EXEC */   /* emulated GDS (64 KB) as seen by translated shaders */
int g2s_translate(const G2SIn *in, G2SOut *out);
void g2s_free(G2SOut *o);
/* t112: the renderer made a shader module of this translation (key): its SPIR-V words may be freed (at the next flush;
   g2s_keep_spirv = 1 keeps them). A translation returns spv 0 for an entry whose words were freed. */
extern int g2s_keep_spirv;
void g2s_spv_release(u64 key);
void g2s_spv_flush(int force);   /* frees what was released (force: even fewer than 64); call between translations */
void g2s_spv_stats(u64 *released, u64 *released_bytes, u64 *flushes);
/* t114: g2s_spv_compress = 1: a released translation keeps its words compressed; g2s_spv_get gives the words again
   (held or decompressed into a buffer valid until the next call; 0 if none) */
extern int g2s_spv_compress;
extern int g2s_memo_n;   /* w2: memo entries (--memo-entries) */
extern int g2s_spv_compress_lazy;   /* w2: compress at g2s_spv_compress_step instead of inside g2s_spv_release */
int g2s_spv_compress_step(int max_n);
void g2s_spv_lazy_stats(u64 *queued, u64 *peak, u64 *done);
const u32 *g2s_spv_get(u64 key, u32 *n);
extern int g2s_spv_get_prefer_z;   /* test: decompress even while the words are held */
void g2s_spv_zstats(u64 *n, u64 *bytes, u64 *raw, u64 *unpacked);
int g2s_cache_count(void);   /* t107b: SPIR-V modules generated so far (kept in the translation cache) */
int g2s_translate_nomemo(const G2SIn *in, G2SOut *out);   /* t107: no memo lookup or insert */
int g2s_out_diff(const G2SOut *f, const G2SOut *m, char *what, int cap);
#define G2S_FOLD_PC (1ull << 63)   /* t143: a fold slot (2 dwords) that holds this value (the shader's PC for S_GETPC_B64), not memory at it */   /* t138 diagnostic */
extern int g2s_opt_old_posw;   /* t168 */
extern int g2s_opt_smrd_lit_bytes;   /* w4_hill */
extern void (*g2s_smrd_lit_hook)(int stage, u64 code_addr, u32 pc, u32 lit, int cnt, int sbuf, u64 base, int base_known, u32 vs1, u32 vs2);   /* w5_smrd */
/* t181: shader-setup lookups made ahead of time on another thread. g2s_spec_lookup (any thread) finds the memo's result
   for a setup without changing anything shared; everything it depended on is recorded here, and g2s_spec_accept (the
   renderer, at the draw) takes the result only when all of it is still so - otherwise the renderer looks up itself. */
enum { G2S_SPEC_NR = 128, G2S_SPEC_NGW = 64, G2S_SPEC_NB = 6 };
typedef struct { u64 a; u32 n; u8 r; } G2SSpecGw;
typedef struct G2SSpec {
    G2SIn in;                          /* the setup (as the renderer builds it) */
    int kind;                          /* 0 none found (the renderer translates), 1 exact reuse, 2 relocated (same key), 3 relocated (another entry) */
    int slot; u32 gen; u64 ep;         /* the memo entry, its generation, the code epoch */
    u32 nchk, ntries;                  /* entries compared, relocations tried (statistics) */
    int nb; u32 bix[G2S_SPEC_NB]; u8 bk[G2S_SPEC_NB]; u32 bmod[G2S_SPEC_NB];   /* chains walked (bk 1 exact, 2 relocatable) and their change counters */
    u32 nr; u64 ra[G2S_SPEC_NR]; u32 rn[G2S_SPEC_NR]; u8 rof[G2S_SPEC_NR]; u64 rh[G2S_SPEC_NR];   /* memory read (rof: only its readability decided; rh: hash of the bytes read) */
    u64 rlo, rhi; int bad;             /* bounds of the reads; bad: a read could not be recorded / not made (no result) */
    u32 ngw; G2SSpecGw gw[G2S_SPEC_NGW];   /* GPU-written answers assumed (as recorded in the memo) */
    u64 wseq;                          /* the write log's position before the first read */
    int norec, b2;                     /* (reads not recorded: code, checked by the epoch); kind 3: its chain */
    int whynone;                       /* t181c: kind 0 - 1 exact-key entries failed, 2 relocation candidates failed, 3 none at all */
    u32 pord, npred;                   /* w5_perf --gw-pred: the draw's number in its submit (set by the caller); candidates skipped by a predicted GPU-written answer */
    int (*rd)(void *ctx, u64 a, u32 *out, u32 n); void *rctx;   /* the reader of the thread making it */
    G2SOut out;
} G2SSpec;
typedef struct LkX G2SSpecScratch;
G2SSpecScratch *g2s_spec_scratch_new(void);
int g2s_spec_lookup(G2SSpec *S, const G2SIn *in, G2SSpecScratch *X);   /* S->rd / S->rctx set by the caller */
int g2s_spec_accept(G2SSpec *S, const G2SIn *in, G2SOut *out, int *why);   /* renderer thread */
u64 g2s_wlog_pos(void);
int g2s_wlog_since(u64 since, u64 lo, u64 hi, const u64 *ra, const u32 *rn, const u8 *rof, u32 nr);   /* 1 = one of our writes since then over a read; -1 = the log no longer reaches back */
extern u64 g2s_sa_gwdir[2]; extern u64 g2s_sa_cyc[4]; int g2s_out_same(const G2SOut *a, const G2SOut *b); u64 g2s_words_hash(const u32 *p, u32 n); int g2s_wlog_flags(u64 since, const G2SSpec *S, u8 *flag); extern int g2s_wlog_on; extern void (*g2s_yield)(void);
enum { G2S_SA_OK, G2S_SA_NONE, G2S_SA_EPOCH, G2S_SA_INPUT, G2S_SA_MEMO, G2S_SA_GW, G2S_SA_N };
/* t181a: --lookup-stats (diagnostic) */
enum { G2S_LS_LOOKUPS, G2S_LS_EXACT, G2S_LS_RELOC, G2S_LS_FULL, G2S_LS_OTHER, G2S_LS_CYC, G2S_LS_CYC_EXACT, G2S_LS_CYC_RELOC, G2S_LS_CYC_FULL, G2S_LS_CYC_STATS,
       G2S_LS_VS, G2S_LS_PS, G2S_LS_CS, G2S_LS_TESSGS, G2S_LS_RANGES, G2S_LS_DWORDS, G2S_LS_GWTRUE,
       G2S_LS_D_NONE, G2S_LS_D1, G2S_LS_D3, G2S_LS_D15, G2S_LS_D63, G2S_LS_D255, G2S_LS_DMORE, G2S_LS_WRITES, G2S_LS_OVER, G2S_LS_N };
extern int g2s_ls_on; extern u64 g2s_ls[G2S_LS_N]; void g2s_ls_get(u64 o[G2S_LS_N]); void g2s_ls_enable(void);
extern u64 g2s_memo_skip_addr; extern int g2s_cache_bypass; extern u32 g2s_memo_flip; extern int g2s_memo_last_kind; extern u32 g2s_memo_last_born;   /* t138 */
const u32 *g2s_spv_get(u64 key, u32 *n);
void g2s_memo_flush(void);                                 /* t107: forget every memo entry */
extern void (*g2s_memo_wrote_hook)(u64 lo, u64 hi);        /* t107: called by g2s_memo_wrote (translation trace) */
enum { G2S_GSN_ZERO = 0xFFFD, G2S_GSN_ONE = 0xFFFE, G2S_GSN_NONE = 0xFFFF };
/* w60_214: the copy VS's mapping GSVS component -> Position / parameter channel (gsn_map layout above). maxv = the GS's maximum output
   vertices (component c is read at byte c * maxv * 64 + vertex * 4): found from the program's own offsets (*maxv_io in: 0 or a
   value to check / use when only component 0 is read; out: maxv). Returns the number of components (> 0), or 0 when the program
   is not a plain copy shader (then *why says why). nparam = parameters exported. */
int g2s_gsn_copymap(const u32 *code, u32 ndw, u32 *maxv_io, u16 *map, u32 *nparam, const char **why);
u32 g2s_gsn_esdwords(const u32 *code, u32 ndw);   /* w60_214: dwords per ES output record (0 = not mapped) */
int g2s_exports(const u32 *code, u32 ndw);   /* export target kinds, for offline stage classification */
void g2s_memo_stats(u64 *hit, u64 *miss, u64 *checks);
void g2s_mem_stats(u64 *memo_used, u64 *memo_bytes, u64 *spv_n, u64 *spv_bytes, u64 *memo_at);   /* t110: translator memory (memory report) */
void g2s_memo_why(u64 *nokey, u64 *gw, u64 *mem, u64 *evict);   /* why setups were translated in full (counts) */
/* t154: the last key computed by a translation that was not an exact memo reuse: per group of inputs a hash of its own
   (0 stage registers, 1 options, 2 tessellation / geometry, 3 per-draw data slots of scalar loads, 4 instruction words,
   5 texture binding of each instruction, 6 buffer formats, 7 texture kinds, 8 other, 9 pixel-shader input registers,
   10 compute thread counts) and counts (instructions, textures,
   scalar loads read from per-draw data); g2s_kp_fresh is set to 1 each time (the caller clears it) */
enum { G2S_KP_N = 11 };
extern int g2s_gs_fc, g2s_gs_hoist;   /* t154 experiments (see gcn2spv.c) */
extern int g2s_gs_notes_all;
extern int g2s_rd_code;   /* t160: 1 while the translator reads shader code (program, fetch shader) through G2SIn.read */   /* t158: every ES / GS ring store notes its V# (as before t158) */
extern int g2s_ld_cache;   /* w6_gpu: 1 = an invocation's loads from the page of its last page-table hit skip the table (see gcn2spv.c) */
extern int g2s_ld_group;   /* t196: 1 = the dwords of one load instruction share a page-table lookup (see gcn2spv.c) */
extern int g2s_movrel_sel;   /* t156: 1 = V_MOVREL* as select chains over the registers (as before) */
extern u64 g2s_kp[G2S_KP_N], g2s_kp_key; extern u32 g2s_kp_cnt[4]; extern int g2s_kp_fresh;
void g2s_memo_path_stats(u64 o[8]);   /* t155: exact-input entries found / with other memory / relocated from them; relocation attempts from other inputs / reused */
extern unsigned long long g2s_mtm_ntr, g2s_mtm_nunk, g2s_mtm_nfull, g2s_mtm_unk_addr[32];   /* w20_mem (diagnostic counters) */
extern int g2s_memo_nodups, g2s_memo_nokc;   /* t155 test: 1 = repeated memo read ranges read again (as before t155) */
u64 g2s_memo_full(void);   /* t154: setups translated in full (neither an exact nor a relocated reuse) */
void g2s_memo_nokeep(u64 out6[6]);   /* t154: full translations not kept for reuse: failed, translation cache full, recorder out of memory, memory not re-readable, code hash failed, no memory to pack */
void g2s_memo_epoch(void);                  /* a new game submit: recorded code ranges are hashed again at their next use */
void g2s_memo_wrote(u64 lo, u64 hi);        /* our side wrote [lo, hi) of game memory (ends the epoch if it holds recorded code) */
void g2s_memo_code_stats(u64 *skips, u64 *ep_writes, u64 *ep);
void g2s_memo_verify_stats(u64 *verified, u64 *bad);
extern int g2s_rd_dups; extern int g2s_reloc_any; extern int g2s_gw_pred; void g2s_gwp_note(u64 a, u32 n, u32 ord, int r); extern int g2s_memo_verify;   /* != 0: every reused result is compared with a fresh translation */
/* STATUS 78: the relocatable memo */
extern int g2s_memo_reloc;
extern void (*g2s_memo_bad_hook)(const char *what, u64 code_addr);
void g2s_memo_reloc_stats(u64 *hit, u64 *none, u64 *read, u64 *content, u64 *gw, u64 *eval, u64 *code, u64 *noreloc, u64 *relocatable);
void g2s_memo_reloc_stats2(u64 *desc, u64 *tex, u64 *tries, u64 *dup);   /* t107b: relocation v2 refusals and attempts */
u64 g2s_memo_noreloc_why_get(int k);
void g2s_memo_verify_stats2(u64 *verified, u64 *bad, u64 *bad_reloc);
u64 g2s_memo_verify_racy(void);
#endif
