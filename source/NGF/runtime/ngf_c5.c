/* ngf_c5.c - NGF C5 (v0.6.0, Ours): one frame rendered ENTIRELY by NGF (--ngf-c5-frame N; development, default off).
   Included by ngf_shader.c just before nsh_dc_draw (it uses the descriptor resolution, the pipeline table and the NGF device).
   Design: bench/agents/w36_feas/NGF_C5_RENDER.md s2-4 (milestone M5-0).
   - Record side (game threads, the draws recorded between flips N-1 and N): nsh_dc_draw calls c5_* for every ready draw. A
     native EXECUTION RECORD (NgfX) is made: the pipeline, the pass (NGF image ids of the render targets), viewport / scissor
     (floats / ints from the typed API state), typed dynamic state (blend constants, stencil reference), the user data as push
     constants, and every binding resolved to NGF objects. Buffer bindings and index data are COPIED from game memory into
     NGF's own frame ring buffer (stage A, NGF_C5_BUFFERS.md: correctness first, capped and counted).
   - Submit side: the records of the submitted draw lists are put in submission order (ngf_on_submit).
   - Execute side (flip N): the records become IR on NGF's device (passes, pipeline binds, bindings, push constants, dynamic
     state, draws), executed by NGF's single backend thread (ngf_res.c nr_thread, which owns udr_execute). The display buffer's
     NGF image is read back and saved as Logs\captures\ngf_frame_<N>.bmp.
   E6 contributes nothing to this frame: no E6 image, buffer, pipeline, command or memory model is used. Nothing here reads a
   command buffer, a register or PM4. A draw that cannot be recorded is COUNTED by reason and left out (never handed to E6). */

enum { C5_X_N = 1 << 16, C5_B_N = 1 << 19, C5_DD_N = 1 << 18, C5_REG_N = 8192, C5_LB = 2 * NSH_MAXB };
enum { C5_REG_NP = NSH_PIPE_N > C5_REG_N ? NSH_PIPE_N : C5_REG_N };   /* P1c-R R16 (--ngf-p1cr): every NshPipe can be registered (C5_REG_N stays the limit without the option) */
enum { C5_PERM = 128u << 20, C5_CIRC0 = (768u << 20) - C5_PERM, C5_BULK_DEF = 384u << 20, C5_BK_MIN = 64u << 10, C5_BK_CLS = 16 /* n407: was 13; classes above 16 MB are used only with switch 0x7f6 / 0x7f7 */, C5_BK_N = 32768, C5_BK_MAX = 16u << 20 };   /* w60_183: classes from g_c5_bkmin (4 .. 64 KB) up to 16 MB */   /* w60_176 (--ngf-c5-bulk): [C5_PERM, C5_PERM + C5_BULK) bulk cache, the circular part after it (same 768 MB ring) */   /* w60_127: [256, C5_PERM) GPU-written ranges (kept); [C5_PERM, end) per-flip copies, recycled */
static u64 g_c5_bulk_sz = C5_BULK_DEF;   /* w50 BULKMB (--ngf-c5-bulk-mb MB, dev, OFF = 384): size of the content-checked bulk cache inside the C5 ring (the ring grows by the same amount) */
#define C5_BULK g_c5_bulk_sz
static u32 g_w50_ramvs; static volatile u64 g_w50_rvn; static u32 g_w50_dfbk, g_dfb_vrid, g_dfb_vdep, g_dfb_dirty, g_dfb_wpass; static u64 g_w50_dfbk_n[6]; static u32 g_dfb_pass, g_dfb_cpass;   /* DFBK 2: pass serial / pass of the current copy */   /* w50 DFBK (--ngf-c5-dfbk): 0 depth copies, 1 bindings rebound, 2 not resolved */
/* w60_259 B (--ngf-mem-budget 128|192|256|auto; dev, OFF = 128 MB exactly as before; user 6 Dec ~08:10: measurement only, no default change):
   the kept region C5_PERMR (runtime) and the host write-back ring NM_HRING (= half the kept region: 64 / 96 / 128 MB) scale together; the
   C5 ring grows by the extra kept bytes (bulk + circular part unchanged); the capfix STOP rule keeps its ratio (120 / 128 = 15 / 16).
   Decided once, at the ring creation (c5_budget_decide). Arrays are sized for C5_PERM_MAX; loops use the runtime size. */
enum { C5_PERM_MAX = 768u << 20 };
/* n615 GROWTH: g_nm_kcom = bytes of the kept region that have memory (0 = the whole region, not sparse); g_nm_kmax = the most it may
   become. The region's addresses are fixed; only the memory behind them is added, within the VRAM budget. */
static u64 g_nm_kcom, g_nm_kmax, g_nm_kexp, g_nm_kgrown; static u32 g_nm_growoff;
#define C5_KLIM (g_nm_kcom ? g_nm_kcom : (u64)C5_PERMR)
static void w47_gd_setup(void);   /* w47 G-DIFF (ngf_geo.c) */   /* w47 F1: arrays for the kept region of --ngf-mem-full (768 MB); every other mode uses 128 - 256 MB of them as before */
static void c5_budget_decide(void);
static u64 g_c5_permr = C5_PERM, g_nm_hring = UDR_HOST_RING_BYTES; static int g_ngf_mem_budget;   /* 0 off, 128 / 192 / 256 MB, -1 auto */
/* w60_263 (--ngf-mem-tier off|low|full|auto; dev, OFF = today's sizes): g_c5_circ0 = bulk cache + circular part at run time (default
   C5_CIRC0 = 640 MB = 384 + 256); the ring = kept region + g_c5_circ0. Pool high-water / demand for the per-pool report (NMSOAK + exit). */
#define NM_HAVE_C5POOL 1   /* w60_263: ngf_mem.c prints the circular / bulk pools (absent in the w45 host harness) */
static u64 g_c5_circ0 = C5_CIRC0, g_c5_cpeak, g_c5_cdem; static int g_ngf_mem_tier, g_c5_tier_on; static void c5_tier_decide(void);
static int g_n295_lvopt = -1, g_n295_lv, g_n295_ringsys, g_n295_nomf, g_n297_nogd;   /* n297: --ngf-lowvram-nogdiff = the n295/n296 profile (G-DIFF off); default keeps G-DIFF with its shadow in system memory */ static u64 g_n295_impool = 512ull << 20;   /* n295 LOWVRAM (dev): --ngf-mem-lowvram auto|on|off (auto = device-local budget or heaps under 6 GB), --ngf-lowvram-ringsys (C5 ring + IMMUT pool in system memory), --udr-no-memfall */
static u32 g_ngf_mem_tier_circ;   /* w60_264 (--ngf-mem-tier-circ MB, dev): the circular part of the chosen tier (0 = the table); device limits still apply */
#define C5_PERMR g_c5_permr
#define NM_HRING g_nm_hring
enum { C5_RING_BYTES = 768u << 20, C5_BUF_CAP = 16u << 20, C5_UBO_CAP = 65536, C5_TBL_BYTES = 4096, C5_ALIGN = 256 };
enum { C5_TAG_TDEP = 0x4E356000, C5_TDEP_N = 16 };   /* w60_190d (--ngf-c5-tess-diag): depth before (even) / after (odd) a run of tessellated draws */
enum { C5_TAG_HSHOT = 0x4E358000 };
enum { C5_TAG_PSHOT = 0x4E359000 };   /* w46 P3 M7 (--ngf-present-win + --ngf-present-shots / --shot / --shots): what reached the development window, tag + slot (256) */   /* w46_4 (--ngf-c5-hshot): history display readbacks, tag + slot (256) */
enum { C5_TAG_DISP = 0x4E354631, C5_TAG_LAST = 0x4E354632, C5_TAG_SRC = 0x4E354640, C5_TAG_PASS = 0x4E370000, C5_PRB_N = 400, C5_TAG_SOLO = 0x4E355000, C5_TAG_SOLOT = 0x4E355100, C5_TAG_SOLOM = 0x4E355200 };   /* w60_153: SOLOM + 8i + c: solo draw i's colour target c (1..7) after the draw */   /* w60_136: SOLO + 2i (+1): solo draw i's colour target 0 before (after) the draw; SOLOT + 16i + j: its sampled texture j */   /* PASS + k: colour target 0 of pass k, read back at its end (w60_120 timeline) */   /* SRC + i: image i sampled by the last draw writing the display buffer */
typedef struct {
    u32 pipe, nb, b0, kind;                     /* NshPipe index of the pipeline that has the VkPipeline; bindings [b0, b0 + nb) of g_c5_b */
    u32 ncol, col[8], dep, pw, ph;              /* the pass: colour image ids (0 = empty slot), depth image id (0 none), size */
    u32 count, ninst, idx32, ce; u64 ioff;      /* draw parameters; index data at ioff in the ring (kind 0 / 1); ce = CE-backed words used at record time */
    UdrViewport vp; UdrScissor sc; NgfDyn dyn;
    u32 push[32];                               /* user SGPRs: VS at dword 0, PS at dword 16 (gcn2spv push-constant layout) */
    u32 dg, ep;                                 /* its diagnostic row (index + 1); ep = the flip (epoch) its ring copies were made in (w60_127) */
    u64 ibase; u32 ibytes;                      /* w60_134: index data source (re-copied at submit) */
    u64 vs, ps;                                 /* w60_136: the shader code addresses (solo dump) */
    u32 dbx; float dbn, dbm;                    /* w60_172 (--ngf-c5-dbounds): depth-bounds range set before the draw */
    u32 dcl, dcs; float dcz;                    /* w60_164 (--ngf-c5-clrcol): depth (1) / stencil (2) clear run in the draw's pass right before it */
    u32 nsd, sds[2], sdd[2], sdw[2], sdh[2], sdt;    /* sdt (w46_mc5 twinsync): bit i = sds[i] is a depth twin (copied through the staging buffer); w60_161 (--ngf-c5-stor-seed): image copies src -> dst (w x h) before the dispatch */
    u32 gxyz[3];                                /* kind 4 (C5 compute, w60_122): work groups x / y / z; pipe = the NGF backend pipeline id */
    u32 ncpb, cpb0[4], cpbn[4];                 /* w60_193 (--ngf-mem): consolidation copy batches (ngf_mem.c) run before this record */
    u32 nmd;                                    /* w60_194 (--ngf-mem): dropped at submission (a written span binding had no room): not executed */
    u32 irp;                                    /* w60_190 (--ngf-c5-tess-draw): pipe is an NGF backend pipeline id made through the IR (native tessellation), not an NshPipe index */
    u32 nzs;                                    /* w50 DFBK: 1 = no depth write and no stencil write (stencil test with KEEP ops / write mask 0 counts as no write) */
    u32 nzw;                                    /* w47 S7 (--ngf-c5-twin-skip): 1 = this draw cannot write depth or stencil (depth write off, stencil test off); 0 = may write / unknown */
    u32 twf;                                    /* w60_208 (--ngf-c5-twin-fwd): image copied into the depth twin X->dep before this record's pass (0 none) */
    u32 bf;                                     /* w46_m9_28 (--ngf-c5-buf-fwd): 1 + index of the span -> image forward emitted after this dispatch (0 none) */
    u32 xf_img; float xf_col[4];                /* w46_m9_20 (--ngf-x-rtfill, EXPERIMENTAL PROOF): after this dispatch, clear this image to this colour (0 none) */
    u64 n324_cs;                                /* n324 (diagnostic): kind 4 - the compute shader's code address */
    u64 xf_mb[3]; u32 xf_mi[3], xf_mn;          /* n326 COVERED IMAGES: other rendered-to images whose memory lies inside a zero fill (bases, registry ids at record time, count) - cleared with it */
    u64 n325_ck; u32 n325_sk, n325_li;          /* n325 UIORD (diagnostic): the submitted chunk this record came from, submit call serial << 8 | chunk index in the call, index in the chunk's list */
    u64 xf_base; u32 xf_fmt, xf_zero;           /* n322 FILL IDENTITY: the memory this dispatch fills with a uniform pattern (0 none), the format the colour was made for, 1 = the pattern is all zero */
    u32 rep;                                    /* w60_254 R30 (--ngf-c5-ringfix): epoch + 1 this record holds open in the circular part (0 none; ngf_mem.c nm_rf_*) */
    u32 w47ib;                                  /* w47 IMMUT (--ngf-c5-immut): index data at ioff in this buffer (the IMMUT pool) instead of the ring (0 = ring) */
    u32 w12vo;                                  /* audit w12 W12-2 (--ngf-index-offset): VGT_INDX_OFFSET of the draw (setBaseIndex), added to every vertex index */
} NgfX;
/* one row of ngf_frame_N_draws.tsv per draw seen in the window (recorded or not): why, the targets and what the registry holds */
typedef struct { u32 reason, xi, pipe, kind, count, ncol, pass, order, dwant, dhave, pw, ph; int dst, st[4]; u32 want[4], have[4]; u64 rt[8], dep; float vp[4]; u32 cid[2], did, fbk; u32 rid[3]; u64 miss; int mst; u32 rtw, rth; u64 vsa, psa; u32 zs; } C5Dg;   /* w60_158: shader code addresses (VS / PS, or CS) */   /* w60_125: rid = registry image ids of rt0..2 (also for rejected draws); miss = the T# base not on NGF */   /* cid / did: NGF image ids (w60_118); fbk: feedback copies before it */
typedef struct { u32 bad, nb, ce, nsd; u32 sds[2], sdd[2], sdw[2], sdh[2], sdt, cs; u64 miss, ps; u32 alt[C5_LB]; u64 bb[C5_LB]; UdrBinding b[C5_LB]; u64 src[C5_LB]; u32 srcn[C5_LB]; u32 sn[C5_LB]; u16 bz[C5_LB]; u64 na[C5_LB]; u32 nl[C5_LB]; u32 ncpb, cpb0[4], cpbn[4], cpdone; u32 rep; u32 njs; } NgfC5W;   /* src / srcn: w60_134, the game memory of a read-only buffer binding (re-copied at submit) */   /* one draw being recorded (the game thread's stack) */
typedef struct { u64 base, bytes, off, ep, hash; u32 bk, pad; } C5Dd;   /* w60_176: hash of the bytes copied, bk = bulk block index + 1 (0: circular / kept copy) */   /* w60_124: ep = the flip the copy was made in (copies are shared within one flip only) */
typedef struct { u32 id; const UdrPipe *pipe; const UdrPipelineCreate *pc; } C5Reg;
enum { C5RF_BIND, C5RF_IDX, C5RF_TUD, C5RF_SUB };   /* w60_254 R30: who asked the circular part (ngf_mem.c nm_rf_fail) */
static int nm_rf_on(void); static void nm_rf_open_l(u32 *rep); static void nm_rf_close_l(u32 *rep, u32 tag); static int nm_rf_fail(u32 site, u64 b4, u64 circ, int win); static void nm_rf_res(u32 site, int ok, int win);

enum { C5R_WINDOW, C5R_CLS, C5R_PIPE, C5R_REC, C5R_NOVK, C5R_NOXPC, C5R_UNRES, C5R_IMG, C5R_BUFRD, C5R_CAP, C5R_RING, C5R_TBL,
       C5R_RT, C5R_RTFMT, C5R_RTGAP, C5R_DEP, C5R_DEPFMT, C5R_VTE, C5R_IDX, C5R_CE, C5R_OPVAL, C5R_XFULL, C5R_BFULL, C5R_SUB,
       C5R_SUBOUT, C5R_EXEC, C5R_PASS, C5R_REGN, C5R_REGF, C5R_BYTES, C5R_DEDUP, C5R_GPUW, C5R_ZERO, C5R_NOSIZE, C5R_TWIN, C5R_NOATT, C5R_CLR, C5R_XOP, C5R_DISP, C5R_TWFULL, C5R_NOREC, C5R_TWBACK, C5R_TWNOBK, C5R_FBK, C5R_FBNO, C5R_FLUSH,
       C5R_CSALL, C5R_CSW, C5R_CSPROG, C5R_CSSCR, C5R_CSPEND, C5R_CSFAIL, C5R_CSNB, C5R_CSREC, C5R_CSEXEC, C5R_CSPIPE, C5R_CSNOREC, C5R_GPUWR, C5R_STALE, C5R_CAL, C5R_CALS, C5R_CALV, C5R_RECOPY, C5R_DYNT, C5R_DYNTF, C5R_GAPOK, C5R_STOR, C5R_FRESH, C5R_LASTW, C5R_TWSAMP, C5R_SEED, C5R_SDNO, C5R_SEEDX, C5R_QUAD, C5R_QUADF, C5R_APPB, C5R_CFILL, C5R_CFEXEC, C5R_CFBAD, C5R_DCLIN, C5R_DCLNO, C5R_DCLX, C5R_LWXA, C5R_LWXR, C5R_VOLW, C5R_VOLS, C5R_LWXD, C5R_DBND, C5R_FRESHRT, C5R_RTAL, C5R_DISPC, C5R_BKHIT, C5R_BKSAVE, C5R_BKNEW, C5R_BKCHG, C5R_BKFULL, C5R_BKEVI, C5R_DSIZE, C5R_DSZOK, C5R_DSZNO, C5R_ONEAL, C5R_FRESHDT, C5R_CIRCB, C5R_CIRCSM, C5R_SMREP, C5R_TWFWD, C5R_TWFWDX, C5R_XRECY, C5R_RECYW, C5R_ARRV,
       C5R_P1REGSKIP, C5R_P1ORDF, C5R_P1DTRW, C5R_P1DTBUSY, C5R_P1DTFULL, C5R_P1DTEVI, C5R_P1CAF, C5R_P1CAEVI, C5R_P1TWEVI, C5R_P1TWRID, C5R_P1TWFMT,
       C5R_P1CPF, C5R_P1TPF, C5R_P1PWT, C5R_P1DQ, C5R_P1DQF, C5R_P1RNG, C5R_P1LWF, C5R_P1PURGE, C5R_P1IMF, C5R_P1IMEVI, C5R_P1BKRC, C5R_P1BKRCF,
       C5R_P1TUD, C5R_P1VRAM, C5R_P1DDRE, C5R_P1IDRACE, C5R_N };
static const char *const g_c5_rn[C5R_N] = {"draws recorded in the window", "not a ready pipeline class (implicit / unsupported / explicit op)",
    "pipeline not ready", "draws recorded", "no VkPipeline (lazy base or shaped pipeline pending)", "no create info kept", "binding words unresolved",
    "image / sampler not on NGF", "buffer range unreadable", "buffer copy capped", "frame ring full", "pointer table size assumed",
    "render target not on NGF", "render target format differs", "colour slot gap", "depth target not on NGF", "depth format differs",
    "viewport transform disabled", "index data unreadable", "CE-backed words taken at record time", "stencil REPLACE with a different op value",
    "record table full", "binding table full", "records submitted in the frame (flip N-1 .. N)", "records submitted with another frame", "draws executed",
    "passes", "pipelines registered", "pipeline registrations failed", "bytes copied into the ring", "copies shared (same range)",
    "GPU-written buffer bindings (not written back)", "zero-size buffer bindings", "buffer of unknown size",
    "depth twin used (registered image is not that depth format)", "draws without attachments (pass size from the viewport)",
    "explicit depth / stencil clears recorded", "explicit depth ops not handled (copy / resummarize / no size)", "executed draws writing the display buffer",
    "depth twin table full", "draws submitted in the frame without a record",
    "depth twin copied back to the sampled image (after its pass)", "depth twin not copied back (no compatible sampled image / too large)",
    "feedback copies (draw samples a colour target of its pass: pass split, target copied)", "feedback not resolved (other mip / unknown image)", "backend submits inside the frame (descriptor pool)",
    "compute: dispatches seen (whole run)", "compute: dispatches in the window", "compute: no / unreadable CS program", "compute: CS uses scratch (not supported)",
    "compute: CS translation pending", "compute: CS translation failed", "compute: too many bindings", "compute: dispatches recorded", "compute: dispatches executed",
    "compute: CS pipelines created on NGF's device", "compute: dispatches submitted in the frame without a record", "reads of GPU-written buffer ranges (shared in the ring)",
    "records older than the ring keeps (copies recycled: not executed)",
    "colour targets rendered into a C5 alias image (registry image of another size / format, or none)", "sampled images read from a C5 alias image (same base and size)",
    "sampled images with an alias of the size but an incompatible format (not substituted)",
    "bytes copied again at submit (read-only buffers / indices: the game memory as the GPU would read it)",
    "sampled images made from the game's memory at record time (--ngf-c5-dyntex: T# with no NGF image; new images)",
    "sampled images with no NGF image not made (--ngf-c5-dyntex: too large / unreadable / table full)",
    "empty colour slots kept without an attachment (--ngf-c5-gaps)",
    "storage-image bindings sent to a C5 image with storage usage (--ngf-c5-storage)",
    "small registry textures taken from the game's current memory (--ngf-c5-fresh)",
    "sampled reads that skipped an alias because a registry target wrote the base later (--ngf-c5-storage)",
    "sampled reads of a depth surface bound to its depth twin (--ngf-c5-twinsamp)",
    "storage aliases seeded from the image that last wrote their memory (--ngf-c5-stor-seed, recorded)", "storage aliases not seeded (last writer of another format / smaller / unknown)",
    "seed copies executed before dispatches (--ngf-c5-stor-seed)",
    "quad-list draws drawn as indexed triangle pairs (--ngf-c5-quad)", "quad-list draws left as triangles (more than 4096 quads / index copy failed)",
    "append-counter bindings bound to NGF's counter buffer (--ngf-c5-append)", "counter fills recorded (the game's fill call, decoded at the API)", "counter fills executed", "counter fills not recorded (unaligned / outside the counter buffer)",
    "clrcol depth / stencil clears carried in the colour draw's record", "clrcol clears not carried (no depth target / other DB ops)", "clrcol carried clears executed",
    "sampled reads switched to the alias (its last writer in submission order, --ngf-c5-lwexec)", "sampled reads switched to the registry image (a registry target wrote the base last, --ngf-c5-lwexec)",
    "volume storage writes bound to a C5 3D image (--ngf-c5-vol)", "volume sampled reads bound to the C5 3D image of their base (--ngf-c5-vol)",
    "lwexec alternatives dropped (read bound to a depth twin or a C5 volume)", "draws with the depth-bounds test: range set as dynamic state (--ngf-c5-dbounds)",
    "fresh skipped: the base is a C5 render / storage target (GPU data, --ngf-c5-fresh)",
    "colour targets moved to a C5 alias (registry image without colour usage, --ngf-c5-rtalias)", "frames whose display image got the game's display draw (alias copied / blitted, --ngf-c5-disp)",
    "bulk cache: read-only ranges reused from an earlier flip, bytes unchanged (--ngf-c5-bulk)", "bulk cache: bytes not copied again (--ngf-c5-bulk)",
    "bulk cache: blocks filled (first copy of a range)", "bulk cache: ranges whose bytes changed since the earlier flip (copied again)",
    "bulk cache: no free block (copied into the circular part instead)", "bulk cache: blocks reused after their last use left the window (LRU eviction)",
    "depth / stencil twins sized by the typed depth-target size, else the viewport (buffer not registered, --ngf-c5-dsize)",
    "typed depth-target size matches the registered depth image (check, --ngf-c5-dsize)", "typed depth-target size differs from the registered depth image (check, --ngf-c5-dsize)",
    "sub-viewport draws kept in the target's existing alias (--ngf-c5-onealias)", "fresh skipped: the base is a depth / stencil target in the window (GPU data)",
    "ring: bytes into the circular part (per-flip copies)", "ring: of them ranges below the bulk minimum (--ngf-c5-bulk-min)", "ring: bytes of ranges outside the bulk sizes copied again in a later flip",
    "w60_208 depth twin filled from the image that last wrote its base (before the pass)", "w60_208 depth twin forward copy impossible (format / size)",
    "w60_215 records submitted after their slot was reused (not executed, --ngf-c5-recycle)", "w60_215 table floors advanced after a history frame (--ngf-c5-recycle)",
    "w60_227 sampled bindings viewed as an array (T# type is an array; --ngf-c5-arrview)",
    "P1c-R R16 records skipped at execution: pipeline not registered on NGF (--ngf-p1cr)",
    "P1c-R R23 GATE records submitted while the order list was full (NOT executed, --ngf-p1cr)",
    "P1c-R R12 dynamic textures rewritten into a pool image no longer used by the window",
    "P1c-R R12 dynamic textures not made: every pool image of the key still used by the window",
    "P1c-R R12 dynamic textures not made: key table full, no key unused by the window",
    "P1c-R R12 dynamic-texture keys evicted (LRU / registry destroy; images destroyed)",
    "P1c-R R14 aliases not made: table full, no alias unused by the window",
    "P1c-R R14 aliases evicted (LRU / registry destroy; image destroyed)",
    "P1c-R R14 depth twins evicted (LRU / registry destroy; image destroyed)",
    "P1c-R R19 depth twin copy-backs whose sampled image changed since the twin was made (re-resolved)",
    "P1c-R R19 twin sampled reads refused: T# format is not the twin's sampled view",
    "P1c-R R15 compute pipelines not made: cache full (refused, nothing created)",
    "P1c-R R15 tessellation / GS pipelines not made: cache full (refused, nothing created)",
    "P1c-R R15 pipeline cache waits for another thread timed out",
    "P1c-R R17 registry image destroys deferred until no executable record binds them",
    "P1c-R R17 GATE deferral queue full (destroy emitted at once / purge skipped)",
    "P1c-R R18 registry surfaces destroyed in the window (base tables purged)",
    "P1c-R R18 last-writer / depth-base tables full: entry not noted",
    "P1c-R R18 base / image-table entries purged (registry destroy, eviction or LRU)",
    "P1c-R R18 image table full: entry not noted",
    "P1c-R R18 image-table entries aged out (feedback copies destroyed)",
    "P1c-R R20 bulk cache re-carves (free blocks merged / split for another size)",
    "P1c-R R20 bulk re-carve: no free run of blocks large enough",
    "P1c-R R24 per-draw tess / GS user-data copies made without dedupe",
    "P1c-R R21 bytes of C5-owned images created (counted in the NGF VRAM estimate)",
    "P1c-R R13 dedupe slots reused (entry older than the window, no bulk block)",
    "P1c-R R14 image ids taken by a creation race (another thread made the same image)"};

static volatile u32 g_c5_tsf; static u32 g_c5_tdef;   /* w60_190e (--ngf-c5-frame-tess): tessellated draws since the last flip; flips the window was deferred */
static volatile u32 g_c5_cap, g_c5_sub, g_c5_lk, g_c5_done; static u64 g_c5_ep, g_c5_fl; static u32 g_c5_fin = 1;   /* w60_124: ep / fl = flip count; fin = 0 while a history frame executes */ static volatile u64 g_c5_n[C5R_N];
static NgfX *g_c5_x; static UdrBinding *g_c5_b; static u32 *g_c5_ord; static u32 g_c5_nx, g_c5_nb, g_c5_nord;
static C5Dd *g_c5_dd; static u32 *g_c5_pid; static C5Reg g_c5_reg[C5_REG_NP]; static volatile u32 g_c5_nreg, g_c5_reg_done;
static C5Dg *g_c5_dg; static u32 g_c5_ndg; /* g_c5_cap: recording open (flip N - C5_LEAD .. N); g_c5_sub: submits belong to the frame (flip N - 1 .. N) */
typedef struct { u32 dw, type; u64 base, bytes; u32 w[28]; u64 h; u32 hn, pad; } C5Sn;   /* (n247 DRAWSUB: h = hash of the first hn <= 64 KB of the binding's memory AT THE DRAW CALL) */
static u32 g_w50_dsb; static volatile u64 g_w50_dsbn[8]; static u32 g_w50_dsbl;
static u32 g_w50_dgx; static u64 *g_w50_dgxa; static volatile u64 g_w50_dgxn;   /* n251 (--ngf-mem-rmir-dgen-exact, dev, OFF): learn the exact (address, size) of a changed RMIR binding (not its 64 KB spans); key table 64K entries: base | size in the top 24 bits */
static u32 g_w50_dggfx;
static u32 g_w50_dgfr; static volatile u64 g_w50_dgfn[2];   /* n256 FRESH (--ngf-mem-rmir-dgen-fresh, dev, OFF): learned-range copies bypass the same-flip (address, size) shortcuts (TC2 / TCHUNK / lazyhash / SFDEDUP) and reuse a same-flip copy only when its bytes match; [0] learned copies, [1] fresh copies made because the bytes changed within the flip */
static u32 g_w50_dglate, g_w50_dglt; static u64 *g_w50_dgsl; static volatile u64 g_w50_dgln[6];   /* n254 LATE (--ngf-mem-rmir-dgen-late, dev, OFF): learned ranges keep the draw-call copy, unless the draw-call bytes still equal the range's bytes at its previous submit and changed by this submit (the game filled it after recording the draw: late update) -> the copy is refreshed with the submit bytes; [0] learned-copy bindings checked, [1] unchanged, [2] changed: draw-call kept, [3] changed: late update -> refreshed, [4] first sight */
static volatile u64 g_w50_dgfx[9]; static u32 g_w50_dgfxl;   /* n262 FATE (diag, with -merge): learned draw-call copies at submission: [0] no span candidate [1] candidate address != copy source [2] CONTAIN bias [3] unaligned [4] storage binding >= 47 (legacy contiguous) [5] uniform (R6) [6] other type [7] written [8] merge path */
static u32 g_w50_dgmrg, g_w50_mfast; static volatile u64 g_w50_dgmn[6];   /* n261 MFAST (--ngf-mem-rmir-dgen-mfast, dev, OFF; implies -merge): a learned range whose bytes are UNCHANGED between its draw call and its submission (draw-call hash of the whole range = RAM hash at submission) needs no merged version - the span path serves the same bytes; [5] = such ranges */
   /* n259 MERGE (--ngf-mem-rmir-dgen-merge, dev, OFF): a learned range that overlaps GPU-written memory is served by its own merged version: the draw-call snapshot (CPU-owned bytes) overlaid, in GPU order just before the record, with the GPU-owned intervals copied from their spans. [0] merged [1] no GPU part (snapshot) [2] not served (room) [3] GPU pieces copied [4] slice / copy-batch failure (record dropped) */
static u32 g_w50_dgraw; static volatile u64 g_w50_dgrn[6];   /* n258 RAW (--ngf-mem-rmir-dgen-raw, dev, OFF): a learned range (rewritten between draw call and submit) is a VERSIONED resource - its draw-call snapshot never comes from an address-keyed cache (HOSTIMPORT in place, IMMUT pool copy, CONTAIN containing copy, same-flip shortcuts): a fresh content-checked copy. [0] learned binds via HOSTIMPORT [1] IMMUT [2] CONTAIN [3] copy [4] bypassed by RAW */
static u32 g_w50_dgnogw;   /* n257 (--ngf-mem-rmir-dgen-nogw, dev, OFF): ranges overlapping NGF GPU-written memory are never learned (their bytes are the GPU's, served by the span path; a RAM change there is NGF's own write-back) */
static u32 g_w50_dgnoce, g_w50_dgll; static volatile u64 g_w50_dgce[4];   /* n253: [0] learned in a CE dump destination, [1] not, [2] skipped (-noce); learned-range log (first 256) */   /* n250 (--ngf-mem-rmir-dgen-gfx, dev, OFF): learned spans take draw-call copies for graphics bindings only */
static u32 g_w50_dgen; static u64 *g_w50_dgk; static volatile u64 g_w50_dgn[4], g_w50_dgh[2][26];   /* n248 RMIR-DGEN (--ngf-mem-rmir-dgen, dev, OFF): an RMIR binding whose bytes changed between its draw call and its submit -> its spans take the draw-call copy (draw-call bytes) for the rest of the run; [0] changed, [1] spans learned, [2] bindings copied at the draw call for learned spans; dgh = checked / changed by log2(bytes) */   /* n247 DRAWSUB (--ngf-diag-drawsub, dev, OFF): buffer bindings hashed at the draw call and again at submission (before resolution); [0..1] RMIR-served checked / changed, [2..3] draw-call copies, [4..5] other, [6] not readable */   /* w60_136 (--ngf-c5-solo): a binding's descriptor words (images: T# + S#) or V# + the first bytes of its memory, taken at record time */
enum { C5_SN_N = 1 << 17 };
static C5Sn *g_c5_sn; static volatile u32 g_c5_nsn; static u32 *g_c5_bsn; static NgfSh *g_c5_xsh;   /* per binding: snapshot index + 1; per record: the typed shader state (PS inputs) */
typedef struct { u64 base; u32 ali, vf; UdrBinding reg; u32 tw, th, tf, ex; } C5Alt;   /* w60_168 (--ngf-c5-lwexec): a sampled read with both an alias and a registry image; n319: + the read's level size, format and exact-size flag */
/* n319 LAST-WRITER IDENTITY (dev candidate, 23 Dec; user reports D8 / D9 / D10, E6 history t135). The interface draws each small widget into a
   SHARED scratch target (one memory address, many sizes), then a game shader copies it into a card. On the PS4 the bytes at the address are the
   truth: a read sees whatever was written there last. NGF keeps one alias image per (address, format, size), so several aliases live at one
   address; a sampled read took the NEWEST-CREATED alias that is at least as large and less than 64 texels larger - not the one written last -
   and the execution-time rule (lwexec) only chose between that one alias and the registry image. Rules now: (1) at execution a sampled read
   binds the alias that wrote its address LAST in submission order whenever that alias fits the read (same size rule, same format class);
   (2) a read of an address that has ever been a colour-target address gets this check even when no alias fitted at record time (command
   buffers are recorded out of order); (3) a colour target whose viewport is larger than the registry image at its address is another surface
   of a shared address and gets an alias of its own size. No draw is skipped; only which of OUR images stands for the address changes. */
static u64 g_n319_tb[4096]; static volatile u64 g_n319_c[8];
/* REGRESSION GUARD D8: bright ring, stacked text on choices. Cause: the fill that clears an image through its memory was not recognised. Fixed: n323. Check book before changing this (guards.py). */
/* REGRESSION GUARD D10: RS / button prompts flicker. Cause: read bound to another image at the same address. Fixed: n319. Check ep6 before changing this (guards.py). */
static void n319_tgt_add(u64 base) { u32 h = (u32)((base >> 8) * 0x9E3779B1u) >> 20; for (u32 k = 0; k < 8; k++) { u32 i = (h + k) & 4095; u64 v = __atomic_load_n(&g_n319_tb[i], __ATOMIC_RELAXED); if (v == base) return; if (!v) { __atomic_store_n(&g_n319_tb[i], base, __ATOMIC_RELAXED); return; } } }
static u64 g_n323_fb[32]; static volatile u32 g_n323_nfb;   /* fb: memory of images that received a fill (who draws into / samples them is logged) */
/* REGRESSION GUARD D8: bright ring, stacked text on choices. Cause: the fill that clears an image through its memory was not recognised. Fixed: n323. Check book before changing this (guards.py). */
static int n323_fb_has(u64 base) { u32 n = g_n323_nfb; if (n > 32) n = 32; for (u32 i = 0; i < n; i++) if (g_n323_fb[i] == base) return 1; return 0; }
/* REGRESSION GUARD D8: bright ring, stacked text on choices. Cause: the fill that clears an image through its memory was not recognised. Fixed: n323. Check book before changing this (guards.py). */
static void n323_fb_add(u64 base) { if (n323_fb_has(base)) return; u32 i = __atomic_fetch_add(&g_n323_nfb, 1, __ATOMIC_RELAXED); if (i < 32) g_n323_fb[i] = base; }
/* REGRESSION GUARD D8: bright ring, stacked text on choices. Cause: the fill that clears an image through its memory was not recognised. Fixed: n323. Check book before changing this (guards.py). */
static void n323_who(u64 base, u64 ps, u64 vs, u32 role, u32 kind, u32 blend) {   /* role 0 draws into it, 1 samples it; one line per (memory, shader, role) */
    static u64 s_k[96][3]; static volatile u32 s_n; u32 n = s_n; if (n > 96) n = 96; for (u32 i = 0; i < n; i++) if (s_k[i][0] == base && s_k[i][1] == ps && s_k[i][2] == role) return;
    u32 i = __atomic_fetch_add(&s_n, 1, __ATOMIC_RELAXED); if (i >= 96) return; s_k[i][0] = base; s_k[i][1] = ps; s_k[i][2] = role;
    say("  n323 FILLED IMAGE "); say_hex(base); say(role ? " is sampled by ps " : " is drawn into by ps "); say_hex(ps); say(" vs "); say_hex(vs); say(" kind "); say_dec(kind); if (!role) { say(" blend "); say_dec(blend); } say(" flip "); say_dec((i64)g_c5_ep); say("\n"); }
/* n324 (diagnostic + rule refinement, 23 Dec): (a) ORDER - for memory an image owns that a one-written-buffer dispatch writes, two flips of the records that touch
   it in SUBMISSION order (the dispatch, the draws into the image, the reads of it): is the dispatch a clear before the draws or a pass after them?
   (b) the code signature of such dispatches: length in dwords up to the end-of-program word and an FNV-1a hash of the code bytes (reference: the three kernels
   named in the E6 history - copy 12 dwords, value fill 27 dwords, pattern fill 18 dwords - by the same measure). Information only: rules act on binding shape. */
typedef struct { u64 base, lo; u32 img, f0, n, wn[4]; } N324W;   /* n325: wn = lines per window (0 = the two flips after the first sight; 1..3 = flips 3000, 6000, 8700 - inside the scene, the first sight is usually the loading screen) */ static N324W g_n324_w[8]; static volatile u32 g_n324_nw;
static void n324_watch2(u64 base, u32 img, u64 lo) { u32 n = g_n324_nw; if (n > 8) n = 8; for (u32 i = 0; i < n; i++) if (g_n324_w[i].base == base) return; u32 i = __atomic_fetch_add(&g_n324_nw, 1, __ATOMIC_RELAXED); if (i < 8) { g_n324_w[i].base = base; g_n324_w[i].lo = lo; g_n324_w[i].img = img; g_n324_w[i].f0 = (u32)g_c5_ep; g_n324_w[i].n = 0; for (u32 q = 0; q < 4; q++) g_n324_w[i].wn[q] = 0; } }   /* n326: lo = the start of the buffer that reaches this image (0 = the buffer starts at the image) */
static void n324_watch(u64 base, u32 img) { n324_watch2(base, img, 0); }
static int n324_sig(u64 code, u32 *nd, u64 *hh);
static volatile u64 g_n321_f0; static int n321_win(u32 ep, u32 n) { u64 f = g_n321_f0; return f && ep >= f + 40 && ep < f + 40 + n; }   /* n321 (diagnostic): the interface log window = flips +40.. after the first draw into a dialogue card */
/* REGRESSION GUARD D10: RS / button prompts flicker. Cause: read bound to another image at the same address. Fixed: n319. Check ep6 before changing this (guards.py). */
static int n319_tgt_has(u64 base) { u32 h = (u32)((base >> 8) * 0x9E3779B1u) >> 20; for (u32 k = 0; k < 8; k++) { u64 v = __atomic_load_n(&g_n319_tb[(h + k) & 4095], __ATOMIC_RELAXED); if (v == base) return 1; if (!v) return 0; } return 0; }
enum { C5_ALT_N = 65536, C5_XLW_N = 1024 };
static C5Alt *g_c5_alt; static u32 g_c5_nalt, *g_c5_balt; static u64 *g_c5_bbase;   /* per binding: alt index + 1; the T# base of a storage image */
/* w60_215 (--ngf-c5-recycle, dev): over a long window (--ngf-c5-frames K) the record, binding, diag and alt tables were append-only, so
   they filled after ~19 cave / ~18 lodge frames and every later draw was refused (N377 review: 'binding table full' 547716; the
   rest of the window executed 21 records per frame). With the option the tables are rings: a slot is reused only once every
   record made in its epoch has executed (floor = the epoch snapshot of min(flip - C5_LEAD - 3, oldest record still queued)).
   xi carries a 15-bit generation; a record submitted after its slot was reused is counted and skipped (never silent). */
static u32 g_c5_xseq, g_c5_bseq, g_c5_dseq, g_c5_aseq, g_c5_xfl, g_c5_bfl, g_c5_dfl, g_c5_afl, g_c5_snp[64][4]; static u64 g_c5_fle; static u16 *g_c5_xgen;
static u32 c5_x_take(u32 *gen) {   /* under c5_lock: a record slot, ~0u = table full */
    *gen = 0; if (!g_ngf_c5_recyc || !g_c5_xgen) return g_c5_nx < C5_X_N ? g_c5_nx++ : ~0u;
    u32 s = g_c5_xseq; if (s - g_c5_xfl >= C5_X_N || (s >= 0x7FFF0000u && !g_ngf_p1cr)) return ~0u;
    g_c5_xseq = s + 1; *gen = (s >> 16) & 0x7FFF; g_c5_xgen[s & (C5_X_N - 1)] = (u16)*gen; return s & (C5_X_N - 1); }
static u32 c5_b_take(u32 n) {   /* under c5_lock: n contiguous binding slots, ~0u = table full */
    if (!g_ngf_c5_recyc || !g_c5_xgen) { if (g_c5_nb + n > C5_B_N) return ~0u; u32 b = g_c5_nb; g_c5_nb += n; return b; }
    u32 s = g_c5_bseq; if ((s & (C5_B_N - 1)) + n > C5_B_N) s = (s | (C5_B_N - 1)) + 1;
    if (s + n - g_c5_bfl > C5_B_N || (s >= 0xF0000000u && !g_ngf_p1cr)) return ~0u;   /* P1c-R R22: every use is a wrap-safe distance (s - floor), so no cap */ g_c5_bseq = s + n; return s & (C5_B_N - 1); }
static u32 c5_a_take(void) {   /* under c5_lock: an alt slot, ~0u = full */
    if (!g_ngf_c5_recyc || !g_c5_xgen) return g_c5_nalt < C5_ALT_N ? g_c5_nalt++ : ~0u;
    if (g_c5_aseq - g_c5_afl >= C5_ALT_N) return ~0u; return g_c5_aseq++ & (C5_ALT_N - 1); }
static struct { u64 base; u32 id; } g_c5_xlw[C5_XLW_N]; static u32 g_c5_nxlw;   /* last writer per base in EXECUTION (submission) order */
static u64 *g_c5_bsrc; static u32 *g_c5_bsrn;   /* w60_134: per binding of g_c5_b: the game memory of a read-only buffer (0 none) and its size */
static u64 g_c5_perm, g_c5_vh, g_c5_vt, g_c5_eps[64], g_c5_fep, g_c5_ring_peak;   /* w60_127: kept region top; circular head / tail (virtual); head at each flip's start; records with ep < fep are stale */
static u32 g_c5_ring, g_c5_stage, g_c5_ctr;   /* g_c5_ctr: w60_163 the append counters (NGF storage buffer) */
#define C5_CTR_BYTES (g_w50_vspos ? 9437184u : 65536u)   /* w50 VSPOS (dev): + the capture area from byte 1 MB */
static u64 g_c5_ring_used; static u64 g_c5_rb_stats[2][4];
/* w50 PLUM (--ngf-diag-passluma A:B, dev, OFF; measurement only): in flips [A, B) every pass's colour target 0 is read back at the
   pass end (sync readback: drains) and its luminance summarised (float HDR / 8-bit targets >= 480 wide): one line per pass. For the
   one-frame white flash: which pass of the flash flip first carries the exploding values. */
static u32 g_w50_plum_a, g_w50_plum_b, g_w50_plum_pi; static u64 g_w50_plum_pf, g_w50_plum_lps, g_w50_plum_lvs, g_w50_plum_ps_[4096], g_w50_plum_vs_[4096];
#define W50_PLUM_TAG 0x4E3F0000u   /* (0x4E3A0000 = RTRB_TAG: collided in n77) */
#define W50_PLUM_N 4096u
#define W50_PLUMD_TAG 0x4E3F4000u   /* w50 PLUMD: + PLUM slot (4096) */
static u32 g_w50_plumd; static u64 g_w50_probe_from;
static int w50_434(void) { return g_w50_probe_from >= 883 && g_w50_probe_from <= 885; }   /* n436 */
/* w50 EARLYLBL (--ngf-early-label [2], dev, OFF; user approval 15 Dec 11:46): a chunk that carries a label / writeData record ends a split
   point; at execution, before the first record after it, the open pass is closed, a full barrier and an early marker (UDR_OP_MARKER, tag bit
   31) are emitted - the backend ends the GPU submission there - and S4 completes those chunks' labels with the early tag (its submission's
   timeline value) instead of the frame's marker. Level 1 (default): only while no record before the split wrote game memory that is
   written back to the CPU (P1 written span bindings, compute included) - those bytes reach the game only with the frame's write-back;
   level 2: measurement (the rule is counted, not enforced). The frame's other labels, flips and memory tags are unchanged. */
enum { W50_EL_N = 32 };   /* n185: table of 32; n188: points used = g_w50_elcap (default 8: N77r A/B - 8 points 52-55 ms, 32 points 57-60 ms (more GPU submissions), base 76-79) */
static u32 g_w50_elcap = 8;
static u32 g_w50_elo[W50_EL_N], g_w50_els[W50_EL_N], g_w50_eln, g_w50_etag, g_w50_elfw = ~0u; static u64 g_w50_eln_[8];   /* 0 split points noted, 1 splits emitted, 2 refused (write before), 3 skipped (at the frame end), 4 frames with a split, 5 points over the table */
static int w50_probe_on(void) { return g_c5_ep >= g_w50_probe_from; }
static struct { u32 fl, nd, id; u64 ps, vs; } g_n434_m[2048]; static u32 g_n434_k, g_n434_dumps; static u64 g_n434_fl; static void n434_check(void);
extern void *volatile udr_fring_map; extern unsigned udr_fring_info[2048][3];
static int w50_xi_probe(u32 xi) { if (!g_ngf_c5_probeps || !xi) return 0; const NgfX *X = &g_c5_x[(xi - 1) & (C5_X_N - 1)]; return X->kind <= 2 && X->ps == g_ngf_c5_probeps; }   /* w50 PSCHUNK (dev) */
static void w50_shot_report(void); static void w50_sw_parse(const char *q); static u32 g_w50_camcb; static void w50_camcb_x(const NgfX *X); static void w50_shot_cut(u32 shot, u32 flip);   /* w50 SHOT (w50_shot.c) */
static volatile u32 g_w50_ellk;   /* w50 EARLYLBL-FIX (n182): the split-point table and the first-written position are shared by the submit thread (notes) and the
   execution thread (snapshot at the start of an execution, rebase after the order shift) - one small spin lock, never held across other locks */
/* REGRESSION GUARD EL: garbage colour targets, early labels. Cause: early-label table full: only the serial of its last point replaced. Fixed: n182. Check lodge_cut before changing this (guards.py). */
static void w50_el_lk(void) { while (__atomic_exchange_n(&g_w50_ellk, 1, __ATOMIC_ACQUIRE)) { while (__atomic_load_n(&g_w50_ellk, __ATOMIC_RELAXED)) __builtin_ia32_pause(); } }
/* REGRESSION GUARD EL: garbage colour targets, early labels. Cause: early-label table full: only the serial of its last point replaced. Fixed: n182. Check lodge_cut before changing this (guards.py). */
static void w50_el_ulk(void) { __atomic_store_n(&g_w50_ellk, 0, __ATOMIC_RELEASE); }
/* a split point: position in g_c5_ord after the chunk's records + its serial. A full table moves its LAST point to the new position (n182 fix:
   n171-n181 moved only the serial - labels of chunks after that position were completed at it, BEFORE their records were executed) */
/* REGRESSION GUARD EL: garbage colour targets, early labels. Cause: early-label table full: only the serial of its last point replaced. Fixed: n182. Check lodge_cut before changing this (guards.py). */
static void w50_el_note(u32 ser) { w50_el_lk(); u32 e = g_w50_eln, cap_ = g_w50_elcap >= 1 && g_w50_elcap <= W50_EL_N ? g_w50_elcap : 8; if (e < cap_) { g_w50_elo[e] = g_c5_nord; g_w50_els[e] = ser; g_w50_eln = e + 1; g_w50_eln_[0]++; } else { g_w50_elo[cap_ - 1] = g_c5_nord; g_w50_els[cap_ - 1] = ser; g_w50_eln_[5]++; } w50_el_ulk(); }   /* submit thread */
/* REGRESSION GUARD EL: garbage colour targets, early labels. Cause: early-label table full: only the serial of its last point replaced. Fixed: n182. Check lodge_cut before changing this (guards.py). */
static void w50_el_fwset(u32 k) { w50_el_lk(); if (k < g_w50_elfw) g_w50_elfw = k; w50_el_ulk(); }   /* submit thread (nm_submit): first record with a written span binding */
/* after an execution of n records (order shifted by n): points of later chunks (noted during the execution) keep their place, rebased; a
   first-written position inside the executed part says nothing about the later records - conservatively 0 (level 3 then writes back at every split) */
static void w50_el_rebase_l(u32 n) { u32 m = 0; for (u32 i = 0; i < g_w50_eln && i < W50_EL_N; i++) if (g_w50_elo[i] > n) { g_w50_elo[m] = g_w50_elo[i] - n; g_w50_els[m++] = g_w50_els[i]; }
    g_w50_eln = m; g_w50_elfw = g_w50_elfw == ~0u ? ~0u : g_w50_elfw >= n ? g_w50_elfw - n : 0; }   /* caller holds g_w50_ellk */
/* w50 XC2 (--ngf-diag-xc2 A:B[:G[:mask]], dev, OFF; measurement only): in flips [A, B) EVERY colour target (mask bit 0; else target 0 only)
   and the depth target (mask bit 1) of every pass is read back at the pass end and written by w50_xc2.c (per-channel G x G grid, detail
   image inside --ngf-diag-xc2-detail A:B[:W]). Sync readbacks (drains): development timing only. */
#define W50_XC2_TAG 0x4E480000u
static int w1d_on(void); static int w1d_draw_on(void); static void w1d_pass(const UdrBeginPass *p, u32 ndraw); static void w1d_draw(const NgfX *X, u32 k, const UdrBeginPass *cur); static void w1d_report(void);   /* w1 DIAG (w1_diag.c, dev, OFF) */
#define W50_XC2_N 16384u
_Static_assert(UDR_FMT_D32_FLOAT_S8_UINT == XF_D32FS8 && UDR_FMT_R11G11B10_FLOAT == XF_R11G11B10F && UDR_FMT_R16G16B16A16_FLOAT == XF_RGBA16F, "XC2 format codes = UdrFormat");
static u64 g_w50_xc2ps; static u32 g_w50_xc2k0, g_w50_xc2k1; static u32 g_w50_xc2_a, g_w50_xc2_b, g_w50_xc2_m = 3, g_w50_xc2_pi, g_w50_xc2_k; static u64 g_w50_xc2_pf = ~0ull;
static volatile u8 g_w50_xc2_bz[W50_XC2_N]; static u64 g_w50_xc2_busy;   /* w1 F4: metadata slot in flight (emitted, not delivered): never overwritten */
static u32 g_w50_xc2_fl[W50_XC2_N], g_w50_xc2_ps[W50_XC2_N], g_w50_xc2_nd[W50_XC2_N], g_w50_xc2_id[W50_XC2_N]; static u8 g_w50_xc2_sl[W50_XC2_N]; static u64 g_w50_xc2_lp[W50_XC2_N];
static u32 g_w50_plum_fl[W50_PLUM_N], g_w50_plum_ps[W50_PLUM_N], g_w50_plum_nd[W50_PLUM_N], g_w50_plum_id[W50_PLUM_N], g_w50_plum_k, g_w50_plum_dp[W50_PLUM_N], g_w50_plum_dl[W50_PLUM_N];
static volatile u32 g_c5_sq, g_c5_tsq;   /* g_c5_tsq: w50 TFAST - changes of the last-writer / depth-base / image tables only (odd while one is changed; under c5_lock) */
#define C5_TSQ_B() do { __atomic_store_n(&g_c5_tsq, g_c5_tsq + 1, __ATOMIC_RELAXED); __atomic_thread_fence(__ATOMIC_RELEASE); } while (0)
#define C5_TSQ_E() __atomic_store_n(&g_c5_tsq, g_c5_tsq + 1, __ATOMIC_RELEASE)
/* */   /* w50 TFAST: c5_lock sequence (odd while the lock is held) - lock-free readers detect any change made under the lock */
#if NGF_PROF   /* w50 P71 LOCKPROF (profile builds only): c5_lock hold / wait time by caller (return address), per 250-flip window */
enum { W50_LKP_N = 512 };
static struct { u64 ra, hold, wait, n; } g_w50_lkp[W50_LKP_N]; static u64 g_w50_lkp_t, g_w50_lkp_ra; static volatile u64 g_w50_lkw_pend[64];
__attribute__((noinline)) static void c5_lock(void) { u64 t0 = __builtin_ia32_rdtsc(); u64 ra = (u64)__builtin_return_address(0);
    while (__atomic_exchange_n(&g_c5_lk, 1, __ATOMIC_ACQUIRE)) { while (__atomic_load_n(&g_c5_lk, __ATOMIC_RELAXED)) __builtin_ia32_pause(); }
    __atomic_store_n(&g_c5_sq, g_c5_sq + 1, __ATOMIC_RELAXED); __atomic_thread_fence(__ATOMIC_RELEASE);
    u64 t1 = __builtin_ia32_rdtsc(); g_w50_lkp_t = t1; g_w50_lkp_ra = ra;
    u32 h = (u32)((ra * 0x9E3779B97F4A7C15ull) >> 55) & (W50_LKP_N - 1); for (u32 n = 0; n < W50_LKP_N; n++, h = (h + 1) & (W50_LKP_N - 1)) { if (!g_w50_lkp[h].ra) g_w50_lkp[h].ra = ra; if (g_w50_lkp[h].ra == ra) { g_w50_lkp[h].wait += t1 - t0; g_w50_lkp[h].n++; break; } }
    __atomic_add_fetch(&g_w47_dp[29], t1 - t0, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_dp[30], 1, __ATOMIC_RELAXED); }
__attribute__((noinline)) static void c5_unlock(void) { u64 ra = g_w50_lkp_ra, d = __builtin_ia32_rdtsc() - g_w50_lkp_t;
    u32 h = (u32)((ra * 0x9E3779B97F4A7C15ull) >> 55) & (W50_LKP_N - 1); for (u32 n = 0; n < W50_LKP_N; n++, h = (h + 1) & (W50_LKP_N - 1)) { if (g_w50_lkp[h].ra == ra) { g_w50_lkp[h].hold += d; break; } if (!g_w50_lkp[h].ra) break; }
    __atomic_add_fetch(&g_w47_dp[31], d, __ATOMIC_RELAXED);
    __atomic_store_n(&g_c5_sq, g_c5_sq + 1, __ATOMIC_RELEASE); feas_unlock(&g_c5_lk); }
#else
static void c5_lock(void) { while (__atomic_exchange_n(&g_c5_lk, 1, __ATOMIC_ACQUIRE)) { while (__atomic_load_n(&g_c5_lk, __ATOMIC_RELAXED)) __builtin_ia32_pause(); }
    __atomic_store_n(&g_c5_sq, g_c5_sq + 1, __ATOMIC_RELAXED); __atomic_thread_fence(__ATOMIC_RELEASE); }   /* w50: test-and-test-and-set (no cache-line ping-pong while waiting) */   /* not counted in the NGF lock-contention report */
static void c5_unlock(void) { __atomic_store_n(&g_c5_sq, g_c5_sq + 1, __ATOMIC_RELEASE); feas_unlock(&g_c5_lk); }
#endif
/* w60_259 F5 (crash / fatal path ONLY, default on): e3_fatal_summary sets g_c5_fatal before its report. A thread that crashed or was
   stopped while holding the C5 lock made the report spin forever in c5_lock (w46 Q16). The report now tries the lock for at most
   100 ms and skips the C5 / P1 sections if it stays held. Normal runs never set the flag: c5_lock and every other path are unchanged. */
/* (g_c5_fatal is defined in ngf_mem.c, included below; this function does not use it) */
static int c5_lock_try_ms(u32 ms) { u64 t0 = plat_ticks(), lim = plat_ticks_per_sec() * ms / 1000;
    for (;;) { if (!__atomic_exchange_n(&g_c5_lk, 1, __ATOMIC_ACQUIRE)) return 1; if (plat_ticks() - t0 >= lim) return 0; plat_sleep_ms(1); } }
static volatile u32 g_w47_rk_rec; static void w47_rk_cnt(u32 r, u64 v);   /* w47 RCACHE: threads recording the counters of a memoised resolution */
#include "ngf_lim.c"   /* n363: limits ledger (user 25 Dec 16:21) */
static void c5_cnt(u32 r, u64 v) { __atomic_add_fetch(&g_c5_n[r], v, __ATOMIC_RELAXED); if (g_w47_rk_rec) w47_rk_cnt(r, v); }
/* ---- P1c-R (--ngf-p1cr, dev, off; bench/agents/w36_feas/P1CR_PLAN.md s2b, R12-R24): C5's own tables and images over a long window.
   Epoch rule (the one the ring and the bulk cache use): a record made in epoch e executes only while e >= g_c5_fep, so an object whose
   LAST USE (stamped whenever a record takes it) is older than g_c5_fep is bound by no record that can still execute: it may be rewritten,
   evicted or destroyed. One deferral queue (own spin lock; inside it only the IR writer's lock is ever taken) holds: 1 registry image
   destroys while the window runs (R17), 2 registry surfaces destroyed (R18: base tables purged), 3 C5-owned images taken out of their
   tables (destroyed). It is drained on the flip thread (c5_p1_sweep, before the flip's execution), entries 1 / 2 once their epoch is
   older than the window; the flip thread is the one that executes records, so the execution-side tables change only there. */
typedef struct { u64 a, b, n, tag; u32 kind, id; } C5Dq;   /* kind 1: registry id; 2: ranges [a, a + n) / [b, b + n); 3: C5 image id (n = its bytes) */
enum { C5_DQ_N = 16384 };
static C5Dq g_c5_dq[C5_DQ_N]; static u32 g_c5_dqh, g_c5_dqt; static volatile u32 g_c5_dqlk;
/* the registry ids of pending kind-1 entries (open addressing, backward-shift deletion; under g_c5_dqlk): a destroyed registry id that a
   C5 base table still holds (last writer) must not be handed to a NEW record (it would execute after the deferred destroy) */
enum { C5_DS_N = 32768 };
static u32 g_c5_ds[C5_DS_N];
static u32 c5_ds_h(u32 id) { return (id * 0x9E3779B1u) >> 17; }
static void c5_ds_add(u32 id) { u32 i = c5_ds_h(id); while (g_c5_ds[i]) i = (i + 1) & (C5_DS_N - 1); g_c5_ds[i] = id; }
static void c5_ds_del(u32 id) {
    u32 i = c5_ds_h(id); while (g_c5_ds[i] && g_c5_ds[i] != id) i = (i + 1) & (C5_DS_N - 1);
    if (!g_c5_ds[i]) return;
    for (u32 j = i; ; ) { j = (j + 1) & (C5_DS_N - 1); if (!g_c5_ds[j]) break; u32 k = c5_ds_h(g_c5_ds[j]);
        if (j > i ? (k <= i || k > j) : (k <= i && k > j)) { g_c5_ds[i] = g_c5_ds[j]; i = j; } }
    g_c5_ds[i] = 0;
}
static int c5_dq_push(u32 kind, u32 id, u64 a, u64 b, u64 n, u64 tag) {
    while (__atomic_exchange_n(&g_c5_dqlk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    int ok = g_c5_dqt - g_c5_dqh < C5_DQ_N;
    if (ok) { C5Dq *q = &g_c5_dq[g_c5_dqt++ & (C5_DQ_N - 1)]; q->kind = kind; q->id = id; q->a = a; q->b = b; q->n = n; q->tag = tag; if (kind == 1) c5_ds_add(id); }
    __atomic_store_n(&g_c5_dqlk, 0, __ATOMIC_RELEASE);
    if (!ok) c5_cnt(C5R_P1DQF, 1);
    return ok;
}
static int c5_p1_dead(u32 id) {   /* 1 = a registry id whose destroy is pending */
    if (!id) return 0;
    while (__atomic_exchange_n(&g_c5_dqlk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    u32 i = c5_ds_h(id); while (g_c5_ds[i] && g_c5_ds[i] != id) i = (i + 1) & (C5_DS_N - 1); int r = g_c5_ds[i] == id;
    __atomic_store_n(&g_c5_dqlk, 0, __ATOMIC_RELEASE);
    return r;
}
static u64 c5_p1_ibytes(u32 fmt, u32 w, u32 h, u32 d) {   /* R21: an image's size estimate (one level) */
    u64 b = udr_format_bytes(fmt); if (!b) b = 4; if (!d) d = 1;
    if ((fmt >= UDR_FMT_BC1_UNORM && fmt <= UDR_FMT_BC7_SRGB) || (fmt >= UDR_FMT_BC4_SNORM && fmt <= UDR_FMT_BC6H_SFLOAT)) return (u64)((w + 3) / 4) * ((h + 3) / 4) * d * b;
    return (u64)w * h * d * b;
}
static void c5_p1_vram(u64 b, int add) {   /* R21: C5-owned images in NGF's VRAM estimate (takes the registry lock: never called under c5_lock) */
    if (!b) return;
    nr_lock();
    if (add) { g_nr_vram_est += b; if (g_nr_vram_est > g_nr_vram_peak) g_nr_vram_peak = g_nr_vram_est; } else g_nr_vram_est = g_nr_vram_est >= b ? g_nr_vram_est - b : 0;
    nr_unlock();
    if (add) c5_cnt(C5R_P1VRAM, b);
}
static void c5_p1_retire(u32 id, u64 bytes) {   /* a C5 image left its table (its last use is older than the window): destroyed by the sweep. No lock held */
    if (!id || c5_dq_push(3, id, 0, 0, bytes, 0)) return;
    UdrDestroy dd = {id}; nr_emit(UDR_OP_DESTROY, &dd, sizeof dd, 0, 0); c5_p1_vram(bytes, 0);   /* queue full (counted): destroyed at once */
}
static int c5_p1_dfhook(u32 id) {   /* R17 (ngf_res.c, registry lock held): a registry image destroy while records may still bind the id */
    if (__atomic_load_n(&g_c5_cap, __ATOMIC_ACQUIRE) != 1 || g_c5_done) return 0;
    if (!c5_dq_push(1, id, 0, 0, 0, g_c5_ep)) return 0;   /* queue full (counted): destroyed at once */
    c5_cnt(C5R_P1DQ, 1); return 1;
}
static void c5_p1_rghook(u64 mem, u64 tb, u64 size) {   /* R18 (registry lock held): a surface left the registry */
    if (__atomic_load_n(&g_c5_cap, __ATOMIC_ACQUIRE) != 1 || g_c5_done || !size) return;
    if (c5_dq_push(2, 0, mem, tb, size, g_c5_ep)) c5_cnt(C5R_P1RNG, 1);
}
static void c5_p1_touch_locked(u32 id); static u32 c5_twin_find_f(u64 base, u32 tw, u32 th, u32 tf); static void c5_p1_report(void);

/* w60_122: buffer ranges a recorded draw / dispatch WRITES (storage, by the shader's access) and where they live in the ring. A later
   binding inside such a range binds the same ring bytes (offset kept 256-aligned: the largest minimum offset alignment Vulkan allows),
   so it reads what the GPU wrote in this frame instead of a CPU copy. */
typedef struct { u64 base, bytes, off; } C5Wr;
enum { C5_WR_N = 512 };
static C5Wr g_c5_wr[C5_WR_N]; static u32 g_c5_nwr;
/* w60_191f --ngf-c5-gwmap (dev, default off, log only; v0.6.0 P1 measurement + hair): every buffer binding in the window that touches a
   range the GPU writes, classified BEFORE c5_copy: 1 write, new range seeded from game memory (RAM); 2 write into an existing GPU range
   (shared); 3 write that only OVERLAPS an existing GPU range (a second copy, seeded from RAM - two copies of one memory); 4 read of a GPU
   range (shared); 5 read that only OVERLAPS a GPU range (partial / misaligned: gets a RAM copy, not the GPU data). */
static int g_ngf_c5_gwmap;
typedef struct { u64 base, bytes, prog; u32 ep, rec, kind, stage; } C5Gw;
enum { C5_GW_N = 8192 };
static C5Gw *g_c5_gw; static volatile u32 g_c5_ngw; static u64 g_c5_gwk[8];
/* P1 (audit D1) measurement, same flag: a READ binding NGF copies from game memory, checked against E6: 6 = a page of it is held by
   E6's GPU coherence (VRAM copy newer, RAM stale); 7 = it overlaps one of E6's last 1024 GPU-write log entries (RAM content made by E6:
   GPU write-back, DMA, fill, label). These are the reads NGF still gets from E6; they must reach 0 before E6 can go (P2). */
static u64 g_c5_d1b[2];   /* bytes of kinds 6 / 7 */
static u32 c5_d1_class(u64 base, u64 bytes) {
#ifdef UD_NO_E6
    (void)base; (void)bytes; return 0;   /* w50 N1: no E6 in the production build - nothing of E6's to class against */
#else
    u64 np = ((base + bytes + 4095) >> 12) - (base >> 12); if (np > 256) np = 256;
    for (u64 q = 0; q < np; q++) if (coh_stale4k(((base >> 12) + q) << 12)) return 6;
    u64 seq = g_gw_seq, from = seq > 1024 ? seq - 1024 : 0;
    for (u64 k = from; k < seq; k++) { u64 i = k % GW_N; if (g_gw[i].lo < base + bytes && base < g_gw[i].hi) return 7; }
    return 0;
#endif
}
static u32 c5_gw_class(u64 base, u64 bytes, int w) {   /* under no lock: a diagnostic read of the range list */
    int ovl = 0;
    for (u32 i = 0; i < g_c5_nwr; i++) { const C5Wr *r = &g_c5_wr[i];
        if (base >= r->base && base + bytes <= r->base + r->bytes && ((r->off + (base - r->base)) & (C5_ALIGN - 1)) == 0) return w ? 2 : 4;
        if (base < r->base + r->bytes && r->base < base + bytes) ovl = 1; }
    return ovl ? (w ? 3 : 5) : (w ? 1 : 0);
}
static void c5_gw_note(u32 kind, u64 base, u64 bytes, const NshVar *x, u32 rec) {
    if (!kind) return;
    __atomic_add_fetch(&g_c5_gwk[kind], 1, __ATOMIC_RELAXED);
    if (!g_c5_gw) return;
    u32 i = __atomic_fetch_add(&g_c5_ngw, 1, __ATOMIC_RELAXED); if (i >= C5_GW_N) return;
    C5Gw *e = &g_c5_gw[i]; e->base = base; e->bytes = bytes; e->prog = x->prog < NSH_PROG_N ? g_nsh_prog[x->prog].addr : 0; e->ep = (u32)g_c5_ep; e->rec = rec; e->kind = kind; e->stage = x->stage;
}
static u64 g_n432_n;   /* n432: last-writer notes for colour targets 4-7 */
static void c5_gw_report(void) {
    if (!g_ngf_c5_gwmap) return;
    static const char *const kn[8] = {"", "write, new range seeded from game memory", "write into an existing GPU range", "write OVERLAPPING a GPU range (second copy, seeded from game memory)",
                                      "read of a GPU range (shared)", "read OVERLAPPING a GPU range (gets a game-memory copy, not the GPU data)",
                                      "P1/D1: read of game memory E6 holds in VRAM (RAM stale)", "P1/D1: read of game memory E6 wrote (GPU write / DMA / write-back)"};
    say("      GPU-written buffer map (--ngf-c5-gwmap, dev, log only):");
    for (u32 k = 1; k < 8; k++) { say(" "); say(kn[k]); say(" "); say_dec((i64)g_c5_gwk[k]); say(";"); }
    say(" bytes of kind 6 "); say_dec((i64)g_c5_d1b[0]); say(", kind 7 "); say_dec((i64)g_c5_d1b[1]); say("\n");
    u32 n = g_c5_ngw < C5_GW_N ? g_c5_ngw : C5_GW_N, shown = 0;
    for (int pass = 0; pass < 3; pass++)   /* every overlap case (3 / 5), every seeded write (1), then the E6-dependent reads (6 / 7) */
        for (u32 i = 0; i < n && shown < (pass == 2 ? 240u : 160u); i++) { const C5Gw *e = &g_c5_gw[i];
            if (pass == 0 ? !(e->kind == 3 || e->kind == 5) : pass == 1 ? e->kind != 1 : !(e->kind == 6 || e->kind == 7)) continue;
            char t[20]; say("        "); say(e->kind == 1 ? "seed " : e->kind == 3 ? "W-OVL" : e->kind == 5 ? "R-OVL" : e->kind == 6 ? "D1-VRAM" : "D1-E6WR"); say(" flip "); say_dec((i64)e->ep); say(" rec "); say_dec((i64)e->rec);
            say(" stage "); say_dec((i64)e->stage); nsh_hex16(t, e->prog); say(" code 0x"); say(t); nsh_hex16(t, e->base); say(" base 0x"); say(t); say(" bytes "); say_dec((i64)e->bytes);
            if (e->kind == 3 || e->kind == 5) for (u32 r = 0; r < g_c5_nwr; r++) { const C5Wr *w = &g_c5_wr[r]; if (e->base < w->base + w->bytes && w->base < e->base + e->bytes) { nsh_hex16(t, w->base); say(" | GPU range 0x"); say(t); say(" +"); say_dec((i64)w->bytes); break; } }
            say("\n"); shown++; }
    if (n >= C5_GW_N) say("        (event table full: later events counted only)\n");
}
static int w47_wf_hit(u64 base) {   /* (under c5_lock) 1 = the start block is marked in this window -> run the scan */
    u32 s = (u32)(((base >> 16) * 0x9E3779B97F4A7C15ull) >> 46) & (W47_WF_N - 1); return g_w47_wft[s] == g_w47_wfgen; }
static int w47_wf_skip(u64 base) {   /* (under c5_lock) 1 = no GPU-written range can contain a copy starting at base: skip the scan (counted) */
    if (!g_w47_wf || !g_w47_wft) return 0;
    if (w47_wf_hit(base)) { __atomic_add_fetch(&g_w47_wfc[1], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_wfc[2], g_c5_nwr, __ATOMIC_RELAXED); return 0; }
    __atomic_add_fetch(&g_w47_wfc[0], 1, __ATOMIC_RELAXED); return 1; }
static void w47_wf_line(void) {   /* periodic (C5 frame hook, every 250 flips; run totals) */
    static u64 n_; if (!g_w47_wf || ++n_ % 250) return;
    u64 a = g_w47_wfc[0], b = g_w47_wfc[1], t = a + b;
    say("  w47 WRFILTER: GPU-written range scans skipped "); say_dec((i64)a); say(" = "); say_dec(t ? (i64)(a * 1000 / t) : 0); say(" per mille of copy-path scans; scans run (start block marked) ");
    say_dec((i64)b); say(", entries visited by them "); say_dec((i64)g_w47_wfc[2]); say("; ranges marked "); say_dec((i64)g_w47_wfc[3]); say(" (flips "); say_dec((i64)n_); say(")\n");
}
static int w47_wr_lin(u64 base, u64 bytes, u64 *off) {   /* (under c5_lock) the original linear scan: first match in list order */
    for (u32 i = 0; i < g_c5_nwr; i++) { const C5Wr *r = &g_c5_wr[i];
        if (base >= r->base && base + bytes <= r->base + r->bytes && ((r->off + (base - r->base)) & (C5_ALIGN - 1)) == 0) { *off = r->off + (base - r->base); return 1; } }
    return 0; }
static void w47_wx_sync(void) {   /* (under c5_lock) bring the sorted mirror up to g_c5_wr (append-only within a window) */
    if (g_w47_wxg != g_w47_wfgen || g_w47_wxn > g_c5_nwr) { g_w47_wxg = g_w47_wfgen; g_w47_wxn = 0; __atomic_add_fetch(&g_w47_wxc[4], 1, __ATOMIC_RELAXED); }
    while (g_w47_wxn < g_c5_nwr && g_w47_wxn < 512) { const C5Wr *r = &g_c5_wr[g_w47_wxn]; u32 k = g_w47_wxn;
        while (k && g_w47_wxa[k - 1].b > r->base) { g_w47_wxa[k] = g_w47_wxa[k - 1]; k--; }
        g_w47_wxa[k].b = r->base; g_w47_wxa[k].e = r->base + r->bytes; g_w47_wxa[k].i = g_w47_wxn; g_w47_wxn++;
        for (u32 j = k; j < g_w47_wxn; j++) { u64 m = j ? g_w47_wxa[j - 1].mx : 0; g_w47_wxa[j].mx = g_w47_wxa[j].e > m ? g_w47_wxa[j].e : m; } } }
static int w47_wx_find(u64 base, u64 bytes, u64 *off) {   /* (under c5_lock) same answer as w47_wr_lin */
    w47_wx_sync(); u32 lo = 0, hi = g_w47_wxn, best = ~0u, vis = 0;
    while (lo < hi) { u32 m = (lo + hi) / 2; if (g_w47_wxa[m].b <= base) lo = m + 1; else hi = m; }   /* lo = first start > base */
    for (u32 k = lo; k-- > 0 && g_w47_wxa[k].mx > base; ) { const W47Wx *x = &g_w47_wxa[k]; vis++;
        if (x->i < best && base + bytes <= x->e && x->e > base) { const C5Wr *r = &g_c5_wr[x->i];
            if (((r->off + (base - r->base)) & (C5_ALIGN - 1)) == 0) best = x->i; } }
    __atomic_add_fetch(&g_w47_wxc[0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_wxc[1], vis, __ATOMIC_RELAXED);
    if (best == ~0u) return 0;
    __atomic_add_fetch(&g_w47_wxc[5], 1, __ATOMIC_RELAXED); *off = g_c5_wr[best].off + (base - g_c5_wr[best].base); return 1; }
static int w47_wr_find(u64 base, u64 bytes, u64 *off) {   /* (under c5_lock) GPU-written range lookup of a C5 read copy; all options OFF = w47_wr_lin */
    if (g_ngf_p1cr) return 0;   /* w60_242 R6: GPU-written reads resolved at submission */
    if (!g_w47_wf && !g_w47_wx) return w47_wr_lin(base, bytes, off);
    int f; u64 o = 0;
    if (w47_wf_skip(base)) f = 0; else if (g_w47_wx && g_c5_nwr <= 512) f = w47_wx_find(base, bytes, &o); else f = w47_wr_lin(base, bytes, &o);
    if (g_w47_wxv) { u64 o2 = 0; int f2 = w47_wr_lin(base, bytes, &o2); __atomic_add_fetch(&g_w47_wxc[2], 1, __ATOMIC_RELAXED);
        if (f2 != f || (f && o2 != o)) { __atomic_add_fetch(&g_w47_wxc[3], 1, __ATOMIC_RELAXED); f = f2; o = o2; } }   /* a mismatch takes the linear answer */
    if (f) *off = o; return f; }
static void w47_wx_line(void) {   /* periodic (C5 frame hook, every 250 flips; run totals) */
    static u64 n_; if ((!g_w47_wx && !g_w47_wxv) || ++n_ % 250) return;
    u64 q = g_w47_wxc[0];
    say("  w47 WRINDEX: index lookups "); say_dec((i64)q); say(", entries visited per lookup x100 "); say_dec(q ? (i64)(g_w47_wxc[1] * 100 / q) : 0);
    say(", matches "); say_dec((i64)g_w47_wxc[5]); say(", rebuilds "); say_dec((i64)g_w47_wxc[4]); say("; WRCHECK checks "); say_dec((i64)g_w47_wxc[2]);
    say(" MISMATCHES "); say_dec((i64)g_w47_wxc[3]); say(" (flips "); say_dec((i64)n_); say(")\n");
}
static void w47_im_wrmark(u64 base, u64 bytes);   /* w47 IMMUT (below the ngf_mem.c include) */
static void c5_wr_note(u64 base, u64 bytes, u64 off) {
    if (g_ngf_p1cr) return;   /* w60_242 R6: the span map + interval list are the one record of GPU-written memory */
    c5_lock(); u32 i = 0; for (; i < g_c5_nwr; i++) if (g_c5_wr[i].base == base && g_c5_wr[i].bytes == bytes) break;
    if (g_w47_im) w47_im_wrmark(base, bytes);   /* w47 IMMUT HOOK (one line, --ngf-c5-immut, dev, OFF): under c5_lock, together with the list growth below */
    if (i == g_c5_nwr && g_c5_nwr < C5_WR_N) { g_c5_wr[g_c5_nwr].base = base; g_c5_wr[g_c5_nwr].bytes = bytes; g_c5_wr[g_c5_nwr].off = off; g_c5_nwr++;
        if (g_w47_wf) { if (!g_w47_wft) g_w47_wft = (u32 *)calloc(W47_WF_N, sizeof(u32));   /* w47 WRFILTER: mark the blocks the range covers */
            if (g_w47_wft) { for (u64 b = base >> 16, e = (base + (bytes ? bytes : 1) - 1) >> 16; b <= e; b++) g_w47_wft[(u32)((b * 0x9E3779B97F4A7C15ull) >> 46) & (W47_WF_N - 1)] = g_w47_wfgen;
                __atomic_add_fetch(&g_w47_wfc[3], 1, __ATOMIC_RELAXED); } } }
    c5_unlock();
}
/* w60_176 (--ngf-c5-bulk): a 4-lane hash of a read-only range (outside every lock; ~4x the single-chain nr_hash64) */
static u64 c5_hash(const u8 *p, u64 n) {
    u64 a = 0x9E3779B97F4A7C15ull ^ n, b = 0xC2B2AE3D27D4EB4Full, c = 0x165667B19E3779F9ull, d = 0x27D4EB2F165667C5ull, i = 0;
    for (; i + 32 <= n; i += 32) { u64 v[4]; __builtin_memcpy(v, p + i, 32);   /* w50: fixed-size builtin (plain loads; same bytes, same hash) */
        a = (a ^ v[0]) * 0xff51afd7ed558ccdull; a ^= a >> 29; b = (b ^ v[1]) * 0xff51afd7ed558ccdull; b ^= b >> 29;
        c = (c ^ v[2]) * 0xff51afd7ed558ccdull; c ^= c >> 29; d = (d ^ v[3]) * 0xff51afd7ed558ccdull; d ^= d >> 29; }
    for (; i < n; i++) a = (a ^ p[i]) * 0x100000001b3ull;
    u64 h = a ^ (b * 0x9E3779B97F4A7C15ull) ^ (c * 0xC2B2AE3D27D4EB4Full) ^ (d * 0x165667B19E3779F9ull); h ^= h >> 31; return h * 0xff51afd7ed558ccdull;
}
/* w60_176: the bulk cache. Power-of-two blocks (64 KB .. 16 MB) bump-allocated in [C5_PERM, C5_PERM + C5_BULK); a block may take a
   new range once its last use (the flip of the newest record that binds it) is older than g_c5_fep: no executable record binds it
   then (the same rule as the circular part). Reuse within the size class, least recently used first. Same 768 MB ring: no extra VRAM. */
typedef struct { u64 off; u32 cls, dd, last, pad; } C5Bk;   /* dd = owning g_c5_dd slot + 1 (0 = detached: superseded content) */
static C5Bk g_c5_bk[C5_BK_N]; static u32 g_c5_nbk; static u64 g_c5_bktop, g_c5_bkpeak;
static u64 g_c5_bkmin = C5_BK_MIN;   /* w60_183: --ngf-c5-bulk-min */
static u32 g_c5_bkh[C5_BK_CLS], g_c5_bkt[C5_BK_CLS], g_c5_bkc[C5_BK_CLS], g_c5_bkn[C5_BK_CLS];   /* w60_183: per-class block lists (pad = next + 1), clock cursor, count */
/* n407 PERF (switch 0x7f6; 0x7f7 = with the label points of 0x7f1; experimental): the bulk cache also takes read-only ranges of 16 .. 128 MB. Today such a
   range goes to the circular part and is uploaded whole at every flip that binds it (Chapter 1: one range of 88 MB, every frame). In a bulk block it is
   kept across flips under the existing rules: bound again without a new upload only when the write watch saw no write since the copy (WWSKIP) or its
   bytes hash to the same value; a changed range gets a new copy, as every bulk-class range does. */
static u64 pf_bkmax(void) { return PF_BULK() ? (u64)(128u << 20) : (u64)C5_BK_MAX; }
static u32 c5_bk_cls(u64 b4) { if (b4 > pf_bkmax() || b4 < g_c5_bkmin) return ~0u; u32 c = 0; while ((g_c5_bkmin << c) < b4) c++; return c < C5_BK_CLS ? c : ~0u; }
/* P1c-R R20 (--ngf-p1cr): the bulk classes are re-carved. Blocks tile [C5_PERMR, C5_PERMR + bktop) without gaps; a granule map (granule =
   g_c5_bkmin) holds each block's index + 1 at its first granule, so the blocks can be walked in address order. When a class has neither
   bump space nor a free block (last use < g_c5_fep), the shortest run of adjacent free blocks that covers the request is detached and carved
   again: the requested block at the run's start, the rest as power-of-two blocks (free at once). At most one attempt per class per flip.
   Same 768 MB ring: no VRAM added. */
static u32 *g_c5_bkg, *g_c5_bkdl, g_c5_nbkdl; static u64 g_c5_bkrc[C5_BK_CLS];   /* granule map; unused block entries (index + 1); last attempt (epoch + 1) */
static u32 c5_bk_ent(void) { if (g_c5_nbkdl) return g_c5_bkdl[--g_c5_nbkdl]; return g_c5_nbk < C5_BK_N ? ++g_c5_nbk : 0; }   /* under c5_lock: an unused entry (index + 1), 0 none */
static void c5_bk_link(u32 id) {   /* under c5_lock: block id appended to its class list */
    C5Bk *k = &g_c5_bk[id - 1]; u32 cls = k->cls; k->pad = 0;
    if (g_c5_bkt[cls]) g_c5_bk[g_c5_bkt[cls] - 1].pad = id; else g_c5_bkh[cls] = id;
    g_c5_bkt[cls] = id; g_c5_bkn[cls]++;
}
static u32 c5_bk_put(u64 off, u32 cls, u32 last) {   /* under c5_lock: a block at off (the caller checked that an entry is available) */
    u32 id = c5_bk_ent(); C5Bk *k = &g_c5_bk[id - 1]; k->off = off; k->cls = cls; k->dd = 0; k->last = last; k->pad = 0;
    g_c5_bkg[(off - C5_PERMR) / g_c5_bkmin] = id; return id;
}
static void c5_bk_drop(u32 id) {   /* under c5_lock: block id leaves its owner and becomes an unused entry */
    C5Bk *k = &g_c5_bk[id - 1];
    if (k->dd) { C5Dd *e = &g_c5_dd[k->dd - 1]; if (e->bk == id) { e->bk = 0; e->ep = 0; } }
    g_c5_bkg[(k->off - C5_PERMR) / g_c5_bkmin] = 0; k->dd = 0; k->cls = ~0u; k->pad = 0; g_c5_bkdl[g_c5_nbkdl++] = id;
}
static u32 c5_bk_maxcls(void) { u32 c = C5_BK_CLS - 1; while (c && (g_c5_bkmin << c) > pf_bkmax()) c--; return c; }
static u32 c5_bk_pieces(u64 g) { u32 n = 0; for (u32 c = c5_bk_maxcls() + 1; c-- > 0 && g; ) while (g >= (1ull << c)) { g -= 1ull << c; n++; } return n; }   /* blocks that tile g granules */
static u32 c5_bk_recarve(u32 cls) {   /* under c5_lock: a block of class cls made from a run of free blocks (index + 1), 0 none */
    if (g_c5_bkrc[cls] == g_c5_ep + 1) return 0;
    g_c5_bkrc[cls] = g_c5_ep + 1;
    u64 gn = g_c5_bktop / g_c5_bkmin, need = 1ull << cls, bs = 0, be = 0, bt = ~0ull, s = 0, sum = 0;
    for (u64 p = 0; p < gn; ) {
        u32 id = g_c5_bkg[p]; if (!id) { c5_cnt(C5R_P1BKRCF, 1); return 0; }   /* (the tiling is broken: never expected) */
        const C5Bk *k = &g_c5_bk[id - 1]; u64 sz = 1ull << k->cls;
        p += sz;
        if ((u64)k->last >= g_c5_fep) { s = p; sum = 0; continue; }
        sum += sz;
        while (sum - (1ull << g_c5_bk[g_c5_bkg[s] - 1].cls) >= need) { u64 f = 1ull << g_c5_bk[g_c5_bkg[s] - 1].cls; sum -= f; s += f; }   /* the shortest run ending here */
        if (sum >= need && sum < bt) { bt = sum; bs = s; be = p; if (sum == need) break; }
    }
    if (bt == ~0ull) { c5_cnt(C5R_P1BKRCF, 1); return 0; }
    u32 nrun = 0; for (u64 p = bs; p < be; p += 1ull << g_c5_bk[g_c5_bkg[p] - 1].cls) nrun++;
    if (1 + c5_bk_pieces(bt - need) > nrun + g_c5_nbkdl + (C5_BK_N - g_c5_nbk)) { c5_cnt(C5R_P1BKRCF, 1); return 0; }
    for (u64 p = bs; p < be; ) { u32 id = g_c5_bkg[p]; p += 1ull << g_c5_bk[id - 1].cls; c5_bk_drop(id); }
    u32 r0 = c5_bk_put(C5_PERMR + bs * g_c5_bkmin, cls, 0);
    u64 q = bs + need, g = bt - need;
    for (u32 c = c5_bk_maxcls() + 1; c-- > 0 && g; ) while (g >= (1ull << c)) { c5_bk_put(C5_PERMR + q * g_c5_bkmin, c, 0); q += 1ull << c; g -= 1ull << c; }
    h_memset(g_c5_bkh, 0, sizeof g_c5_bkh); h_memset(g_c5_bkt, 0, sizeof g_c5_bkt); h_memset(g_c5_bkc, 0, sizeof g_c5_bkc); h_memset(g_c5_bkn, 0, sizeof g_c5_bkn);
    for (u32 i = 0; i < g_c5_nbk; i++) if (g_c5_bk[i].cls < C5_BK_CLS) c5_bk_link(i + 1);   /* class lists rebuilt (the run's entries left them) */
    c5_cnt(C5R_P1BKRC, 1);
    return r0;
}
static u32 c5_bk_alloc_p1(u32 cls) {   /* under c5_lock: c5_bk_alloc with the granule map, entry reuse and the re-carve */
    u64 sz = g_c5_bkmin << cls;
    if (g_c5_bktop + sz <= C5_BULK && (g_c5_nbkdl || g_c5_nbk < C5_BK_N)) { u32 id = c5_bk_put(C5_PERMR + g_c5_bktop, cls, 0); g_c5_bktop += sz; if (g_c5_bktop > g_c5_bkpeak) g_c5_bkpeak = g_c5_bktop; c5_bk_link(id); return id; }
    u32 best = 0, c = g_c5_bkc[cls] ? g_c5_bkc[cls] : g_c5_bkh[cls];   /* the clock over the class list, as c5_bk_alloc */
    for (u32 n = 0, lim = g_c5_bkn[cls] < 4096 ? g_c5_bkn[cls] : 4096; c && n < lim; n++) { const C5Bk *k = &g_c5_bk[c - 1]; u32 nx = k->pad ? k->pad : g_c5_bkh[cls];
        if ((u64)k->last < g_c5_fep) { best = c; g_c5_bkc[cls] = nx; break; } c = nx; }
    if (!best) g_c5_bkc[cls] = c;
    if (best) { C5Bk *k = &g_c5_bk[best - 1]; if (k->dd) { C5Dd *e = &g_c5_dd[k->dd - 1]; if (e->bk == best) { e->bk = 0; e->ep = 0; } } k->dd = 0; c5_cnt(C5R_BKEVI, 1); return best; }
    return c5_bk_recarve(cls);
}
static u32 c5_bk_alloc(u32 cls) {   /* under c5_lock: a block index + 1, or 0 */
    if (g_ngf_p1cr && g_c5_bkg) return c5_bk_alloc_p1(cls);   /* P1c-R R20 */
    u64 sz = g_c5_bkmin << cls;
    if (g_c5_bktop + sz <= C5_BULK && g_c5_nbk < C5_BK_N) { C5Bk *k = &g_c5_bk[g_c5_nbk]; k->off = C5_PERMR + g_c5_bktop; k->cls = cls; k->dd = 0; k->last = 0; k->pad = 0; g_c5_bktop += sz; if (g_c5_bktop > g_c5_bkpeak) g_c5_bkpeak = g_c5_bktop;
        u32 id = ++g_c5_nbk; if (g_c5_bkt[cls]) g_c5_bk[g_c5_bkt[cls] - 1].pad = id; else g_c5_bkh[cls] = id; g_c5_bkt[cls] = id; g_c5_bkn[cls]++; return id; }
    u32 best = 0, c = g_c5_bkc[cls] ? g_c5_bkc[cls] : g_c5_bkh[cls];   /* w60_183: clock over the class list (was a scan of every block) */
    for (u32 n = 0, lim = g_c5_bkn[cls] < 4096 ? g_c5_bkn[cls] : 4096; c && n < lim; n++) { const C5Bk *k = &g_c5_bk[c - 1]; u32 nx = k->pad ? k->pad : g_c5_bkh[cls];
        if ((u64)k->last < g_c5_fep) { best = c; g_c5_bkc[cls] = nx; break; } c = nx; }
    if (!best) g_c5_bkc[cls] = c;
    if (best) { C5Bk *k = &g_c5_bk[best - 1]; if (k->dd) { C5Dd *e = &g_c5_dd[k->dd - 1]; if (e->bk == best) { e->bk = 0; e->ep = 0; } } k->dd = 0; c5_cnt(C5R_BKEVI, 1); }
    return best;
}
/* a range of game memory into the ring (deduplicated within the frame; with --ngf-c5-bulk, read-only ranges >= 64 KB also across
   flips while their bytes are unchanged): its ring offset, or ~0 (reason counted) */
/* w47 S2 (--ngf-c5-lazyhash, dev, OFF): the two lookups of c5_copy_i that return WITHOUT using the content hash (a GPU-written range,
   a copy made earlier in this flip), done first under the same lock with the same effects (epoch hold, bulk last-use, counters). A miss
   returns ~0 and c5_copy_i continues exactly as before (hash outside the lock, then the full lookup again under the lock). */
static u32 g_w47_lazyhash;   /* --ngf-c5-lazyhash (w47 S2, dev, default OFF) */
/* w47 G1 (ngf_geo.c; dev, default OFF, measurement only): --ngf-geodump (a geometry table beside each --ngf-rtdump frame) and --ngf-bufchk (hash checks of the RAM copies: same-flip reuse, record -> submission) */
static u32 g_w47_geodump, g_w47_bufchk;
enum { W47_BC_N = 32 };
typedef struct { u32 kind, fl, pipe, bind; u64 base, bytes, h0, h1; } W47Bc;   /* kind 1 same-flip reuse with other bytes, 2 binding changed after it was recorded, 3 index data likewise */
static W47Bc g_w47_bcc[W47_BC_N]; static u32 g_w47_bcn; static u64 g_w47_bc[10];   /* counters: see w47_bc_report (ngf_geo.c) */
static void w47_bc_case(u32 kind, u32 fl, u32 pipe, u32 bind, u64 base, u64 bytes, u64 h0, u64 h1) {
    u32 i = __atomic_fetch_add(&g_w47_bcn, 1, __ATOMIC_RELAXED); if (i >= W47_BC_N) return;
    W47Bc *c = &g_w47_bcc[i]; c->kind = kind; c->fl = fl; c->pipe = pipe; c->bind = bind; c->base = base; c->bytes = bytes; c->h0 = h0; c->h1 = h1;
}
static void w47_bc_submit(u32 k0, u32 k1);
static u64 c5_lh_pre(u64 base, u64 bytes, u32 *rep) {
    c5_lock(); nm_rf_open_l(rep);
    { u64 o_; if (w47_wr_find(base, bytes, &o_)) { c5_unlock(); c5_cnt(C5R_GPUWR, 1); return o_; } }   /* GPU-written range lookup (w47 WRFILTER / WRINDEX) */
    u32 h = (u32)(((base ^ bytes * 0x9E3779B97F4A7C15ull) * 0xC2B2AE3D27D4EB4Full) >> 48) & (C5_DD_N - 1);
    for (u32 n = 0; n < 64; n++, h = (h + 1) & (C5_DD_N - 1)) { C5Dd *e = &g_c5_dd[h];
        if (e->bytes == bytes && e->base == base) { if (e->ep == g_c5_ep) { u64 off = e->off; if (e->bk) g_c5_bk[e->bk - 1].last = (u32)g_c5_ep; c5_unlock(); c5_cnt(C5R_DEDUP, 1); return off; } break; }
        if (!e->bytes) break; }
    c5_unlock(); return ~0ull;
}
/* w47 CWPOOL (--ngf-c5-cwpool, dev EXPERIMENT, default OFF; the pool itself is below the ngf_mem.c include). Counters (cumulative):
   0 blocks taken from the pool, 1 calloc (pool empty), 2 calloc (--ngf-cefill: pool off), 3 calloc (no thread slot), 4 blocks returned
   to the pool, 5 blocks freed (pool full / no slot), 6 bytes scrubbed on return, 7 c5_lock takes avoided (diag slot inside the record
   commit), 8 IR writer lock takes avoided (room check read without the lock), 9 room checks that took the lock (stream looked full). */
static u64 g_w47_cwc[10];
static int w47_cw_room_ok(u64 bytes) {   /* nr_room_wait's own test, read without g_nr_wl (the locked read is as stale once the lock drops) */
    u64 n = __atomic_load_n(&g_nr_w.n, __ATOMIC_RELAXED); return n + bytes <= nr_ir_limit() || !n;
}
/* w47 WWSKIP (--ngf-c5-wwskip, dev EXPERIMENT, OFF; reuse review row 2). A bulk-class read-only range (the only ranges c5_copy_i hashes)
   whose earlier copy still sits in its bulk block is bound again WITHOUT hashing when the write-tracking service (--ngf-wts) proves that
   no CPU write reached any of its pages since that copy captured them. Exact by construction:
   - capture: a slot's copy (a new bulk block, or a hash-verified bulk hit) is tied to the service's reset number read BEFORE the hash and
     the upload, and only when no reset was in progress; from then on every write either still has its OS watch bit, or a later reset
     harvested it and stamped its 64 KB block with a larger number (e3_platform.h, observer only);
   - arming (once per executed frame, flip thread; the OS is never asked under c5_lock): a client-0 resetting query of the range through
     the service (WWSKIP is the only client-0 user under --ngf-only; any other client-0 reset is detected and stops WWSKIP) returns NO
     page and no block of the range carries a stamp newer than the capture -> memory now = memory at capture = the block's bytes; the
     slot is armed with this reset's number;
   - hit: OS watch bits of the range clear (non-resetting GetWriteWatch, no lock), no block stamp newer than the arming reset, and no
     reset began or was in progress during the check -> no write since arming. The slot, its block (not evicted, same offset) and its
     capture generation are then re-checked under c5_lock and the existing bulk-hit effects are applied (block last use, slot flip).
   Anything else (no write watch, written, not yet armed, block reclaimed, GPU-written range, a reset in progress, another client-0
   user, below 32 KB) -> the normal hash path, unchanged. Small ranges are never hashed (nothing to skip). */
typedef struct { u64 base, bytes, off, cap, arm; u32 bk, gen, fails, skip, q, pad; } W47Wk;
enum { W47_WK_Q = 4096, W47_WK_MIN = 32u << 10 };
static W47Wk *g_w47_wkd; static u32 g_w47_wkq[W47_WK_Q], g_w47_wknq; static int g_w47_wkact; static volatile u64 g_w47_wkc[24];
static int w47_wk_gpuw_l(u64 a, u64 n);   /* (ngf_mem.c) */
static void w47_wk_n(u32 k, u64 v) { __atomic_add_fetch(&g_w47_wkc[k], v, __ATOMIC_RELAXED); }
static u64 w47_wk_snap(void) {   /* the service's reset number now, ~0 when a reset is in progress */
    u64 b = __atomic_load_n(&g_w47_wksb, __ATOMIC_SEQ_CST);
    return (__atomic_load_n(&g_w47_wkse, __ATOMIC_SEQ_CST) == b && b < 0xF0000000ull) ? b : ~0ull;   /* (stamps are 32-bit) */
}
static int w47_wk_stamped(u64 lo, u64 hi, u64 s) {   /* a block of [lo, hi) harvested by a reset after s */
    for (u64 b = lo >> 16; b <= (hi - 1) >> 16; b++) if ((u64)__atomic_load_n(&g_w47_wkst[b & (W47_WK_STN - 1)], __ATOMIC_RELAXED) > s) return 1;
    return 0;
}
static int w47_wk_clean(u64 lo, u64 hi, u64 arm) {   /* 1 no write since reset arm; 0 written; -1 no write watch; -2 a reset in progress */
#ifdef _WIN32
    u64 b = __atomic_load_n(&g_w47_wksb, __ATOMIC_SEQ_CST); if (__atomic_load_n(&g_w47_wkse, __ATOMIC_SEQ_CST) != b) return -2;
    if (g_wts_safe && b >= 0xF0000000ull) return -2;   /* n268 WTSSAFE: 32-bit stamps would wrap (written ranges would look clean) */
    void *pg[1]; u64 cnt = 1; u32 gran = 0;
    if (GetWriteWatch(0, (void *)lo, hi - lo, pg, &cnt, &gran)) return -1;
    if (cnt) return 0;
    int r = w47_wk_stamped(lo, hi, arm) ? 0 : 1;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (__atomic_load_n(&g_w47_wksb, __ATOMIC_SEQ_CST) != b) return -2;
    return r;
#else
    (void)lo; (void)hi; (void)arm; return -1;
#endif
}
static void w47_wk_cap_l(C5Dd *e, u64 cap) {   /* under c5_lock: slot e now holds a copy whose bytes = memory at reset number cap */
    W47Wk *w = &g_w47_wkd[e - g_c5_dd]; w->gen++; w->arm = 0;
    if (!e->bk || e->bytes < W47_WK_MIN) { w->base = 0; w->bytes = 0; return; }
    w->base = e->base; w->bytes = e->bytes; w->off = e->off; w->bk = e->bk; w->cap = cap;
    if (cap == ~0ull || w->q) return;
    if (w->skip) { w->skip--; return; }   /* (back-off for ranges written every flip: fewer arming queries, never a skip) */
    if (g_w47_wknq >= W47_WK_Q) { w47_wk_n(17, 1); return; }
    w->q = 1; g_w47_wkq[g_w47_wknq++] = (u32)(e - g_c5_dd);
}
/* REGRESSION GUARD UI3: stale letters in prompts. Cause: glyph sheet above the re-read limit (1 MB). Fixed: w60_178. Check ep6 before changing this (guards.py). */
static u64 w47_wk_pre(u64 base, u64 bytes, u32 *rep) {   /* ring offset of the earlier copy, or ~0 = the normal path */
    w47_wk_n(0, 1);
    if (bytes < W47_WK_MIN) { w47_wk_n(10, 1); return ~0ull; }
    if (g_w47_wkfor) { w47_wk_n(12, 1); return ~0ull; }
    u64 lo = base & ~4095ull, hi = (base + bytes + 4095) & ~4095ull, off;
    c5_lock(); nm_rf_open_l(rep);
    if (w47_wr_find(base, bytes, &off)) { c5_unlock(); c5_cnt(C5R_GPUWR, 1); w47_wk_n(11, 1); return off; }   /* (as c5_copy_i; w47 WRFILTER / WRINDEX) */
    u32 h = (u32)(((base ^ bytes * 0x9E3779B97F4A7C15ull) * 0xC2B2AE3D27D4EB4Full) >> 48) & (C5_DD_N - 1); C5Dd *e = 0;
    for (u32 n = 0; n < 64; n++, h = (h + 1) & (C5_DD_N - 1)) { C5Dd *x = &g_c5_dd[h]; if (x->bytes == bytes && x->base == base) { e = x; break; } if (!x->bytes) break; }
    if (!e) { c5_unlock(); w47_wk_n(5, 1); return ~0ull; }
    if (e->ep == g_c5_ep) { off = e->off; if (e->bk) g_c5_bk[e->bk - 1].last = (u32)g_c5_ep; c5_unlock(); c5_cnt(C5R_DEDUP, 1); w47_wk_n(11, 1); return off; }   /* (as c5_copy_i) */
    if (w47_wk_gpuw_l(lo, hi - lo)) { c5_unlock(); w47_wk_n(7, 1); return ~0ull; }
    W47Wk *w = &g_w47_wkd[e - g_c5_dd];
    if (!e->bk || w->base != base || w->bytes != bytes || w->bk != e->bk || w->off != e->off) { c5_unlock(); w47_wk_n(6, 1); return ~0ull; }
    if (!w->arm) { c5_unlock(); w47_wk_n(8, 1); return ~0ull; }
    u64 arm = w->arm; u32 gen = w->gen, bk = e->bk; off = e->off;
    c5_unlock();
    u64 t0 = plat_ticks(); int r = w47_wk_clean(lo, hi, arm); w47_wk_n(19, plat_ticks() - t0);
    if (r != 1) { w47_wk_n(r == 0 ? 4 : r == -1 ? 3 : 9, 1); return ~0ull; }
    u64 hv = g_w47_wkv ? c5_hash((const u8 *)base, bytes) : 0;   /* (--ngf-c5-wwskip-verify only) */
    c5_lock();
    if (e->base != base || e->bytes != bytes || e->bk != bk || e->off != off || w->gen != gen || w->arm != arm) { c5_unlock(); w47_wk_n(6, 1); return ~0ull; }   /* (changed meanwhile) */
    if (g_w47_wkv) { w47_wk_n(22, 1); if (e->hash != hv) { w->arm = 0; c5_unlock(); w47_wk_n(21, 1); return ~0ull; } }   /* VERIFY: a skip whose bytes differ from the copy's hash = a detection failure (must stay 0) */
    g_c5_bk[bk - 1].last = (u32)g_c5_ep; e->ep = g_c5_ep;   /* = the bulk hit of c5_copy_i */
    c5_unlock(); c5_cnt(C5R_BKHIT, 1); c5_cnt(C5R_BKSAVE, bytes); w47_wk_n(1, 1); w47_wk_n(2, bytes);
    return off;
}
enum { W47_FS_N = 8192, W47_FS_MIN = 16u << 10 };
typedef struct { u64 base, src, dk, hv, cap, arm; u32 q, fails, skip, pad; } W47Fs;   /* w47 FRESHSKIP (defined below c5_dyntex_p1) */
static void w47_fs_frame(void); static void w47_fs_line(void); static W47Fs *g_w47_fsd;
static void w47_wk_setup(void) {   /* once, when the C5 ring is created: the STARTUP confirmation line */
    if (g_w47_wkact) return;
    const char *why = !g_wts_on ? "needs --ngf-wts" : !g_ngf_only ? "needs --ngf-only (E6 would share write-tracking client 0)" : !g_ngf_c5_bulk ? "needs --ngf-c5-bulk (only bulk-class ranges are hashed)"
                    : g_w47_bufchk ? "not with --ngf-bufchk" : g_hw_on ? "not with the heap watch (it is a write-tracking client-0 user)" : g_opt_zero_decommit ? "not with --zero-decommit (decommitted pages read zero without a write)" : 0;
    if (!why) { g_w47_wkd = (W47Wk *)calloc(C5_DD_N, sizeof(W47Wk)); g_w47_wkst = (u32 *)calloc(W47_WK_STN, 4); if (!g_w47_wkd || !g_w47_wkst) why = "allocation failed"; }
    if (why) { say("w47 WWSKIP (--ngf-c5-wwskip, dev EXPERIMENT): NOT ACTIVE - "); say(why); say(" -> every bulk-class range is hashed as before\n"); if (g_w47_fs) say("w47 FRESHSKIP (--ngf-c5-freshskip, dev EXPERIMENT): NOT ACTIVE - needs an active --ngf-c5-wwskip\n"); return; }
    wts_lock(); g_w47_wkon = 1; wts_unlock();   /* (no reset in progress when the observer starts) */
    g_w47_wkact = 1;
    say("w47 WWSKIP (--ngf-c5-wwskip, dev EXPERIMENT): ACTIVE - bulk-class C5 copies of >= "); say_dec(W47_WK_MIN >> 10);
    say(" KB bind their earlier bulk block WITHOUT hashing when the write-tracking service proves no CPU write since that copy (client-0 arming query once per executed frame, lock-free OS check per hit); any doubt -> hash path");
    say(g_w47_wkv ? "; VERIFY ON (--ngf-c5-wwskip-verify: every skip is hashed and compared, no time saved)\n" : "\n");
    if (g_w47_fs) { g_w47_fsd = (W47Fs *)calloc(W47_FS_N, sizeof(W47Fs)); say(g_w47_fsd ? "w47 FRESHSKIP (--ngf-c5-freshskip, dev EXPERIMENT): ACTIVE - fresh registry-texture ranges of >= 16 KB reuse their last content hash WITHOUT hashing when the WWSKIP write-tracking service proves no CPU write since it; any doubt -> hashed\n" : "w47 FRESHSKIP (--ngf-c5-freshskip, dev EXPERIMENT): NOT ACTIVE - allocation failed\n"); }
}
static void w47_wk_frame(void) {   /* flip thread, once per executed frame: arming queries for the slots captured since the last one */
    if (!g_w47_wkact) return;
    static u32 sl[W47_WK_Q], sg[W47_WK_Q]; static u64 sb[W47_WK_Q], sn[W47_WK_Q], sc[W47_WK_Q], ok[W47_WK_Q]; static void *pg[4096];
    u64 t0 = plat_ticks();
    c5_lock(); u32 n = g_w47_wknq; g_w47_wknq = 0;
    for (u32 i = 0; i < n; i++) { u32 s = g_w47_wkq[i]; W47Wk *w = &g_w47_wkd[s]; w->q = 0; sl[i] = s; sg[i] = w->gen; sb[i] = w->base; sn[i] = w->bytes; sc[i] = w->cap;
        if (sn[i] && w47_wk_gpuw_l(sb[i] & ~4095ull, ((sb[i] + sn[i] + 4095) & ~4095ull) - (sb[i] & ~4095ull))) { sc[i] = ~0ull; w47_wk_n(7, 1); } }
    c5_unlock();
    for (u32 i = 0; i < n; i++) { ok[i] = 0;
        if (g_w47_wkfor || !sn[i] || sc[i] == ~0ull) { w47_wk_n(20, 1); continue; }
        u64 lo = sb[i] & ~4095ull, hi = (sb[i] + sn[i] + 4095) & ~4095ull; i64 r, d = 0; int nw = 0;
        w47_wk_n(13, 1);
        wts_lock(); g_w47_wkself = 1;
        do { r = wts_reset_locked(0, (void *)lo, hi - lo, pg, 4096); if (r < 0) { nw = 1; break; } d += r; } while (r == 4096);
        g_w47_wkself = 0; u64 s = g_w47_wkse; wts_unlock();
        if (nw) { w47_wk_n(16, 1); continue; }
        if (d || w47_wk_stamped(lo, hi, sc[i])) { w47_wk_n(15, 1); continue; }
        ok[i] = s; }
    c5_lock();
    for (u32 i = 0; i < n; i++) { W47Wk *w = &g_w47_wkd[sl[i]]; if (w->gen != sg[i] || !sn[i]) continue;
        if (ok[i]) { w->arm = ok[i]; w->fails = 0; w47_wk_n(14, 1); }
        else if (sc[i] != ~0ull && ++w->fails >= 2) w->skip = 1u << (w->fails - 1 < 5 ? w->fails - 1 : 5); }
    c5_unlock();
    if (g_w47_fsd) w47_fs_frame();   /* w47 FRESHSKIP */
    w47_wk_n(18, plat_ticks() - t0);
}
static void w47_wk_line(void) {   /* periodic (ngf_geo.c, next to w47_hi_line), cumulative */
    if (!g_w47_wks) return;
    const volatile u64 *c = g_w47_wkc; u64 tu = plat_ticks_per_sec() / 1000000; if (!tu) tu = 1;
    say("\n  w47 WWSKIP: hash skipped "); say_dec((i64)c[1]); say(" = "); say_dec(c[0] ? (i64)(c[1] * 1000 / c[0]) : 0); say(" per mille of bulk-class copies attempted (");
    say_dec((i64)c[0]); say("), "); say_dec((i64)(c[2] >> 20)); say(" MB not hashed"); if (!g_w47_wkact) say(" [NOT ACTIVE]");
    say("; hash path: below 32 KB "); say_dec((i64)c[10]); say(", no write watch "); say_dec((i64)c[3]); say(", written since the copy "); say_dec((i64)c[4]);
    say(", no previous copy "); say_dec((i64)c[5]); say(", previous copy reclaimed / not in a bulk block "); say_dec((i64)c[6]); say(", GPU-written "); say_dec((i64)c[7]);
    say(", not (yet) verified clean "); say_dec((i64)c[8]); say(", reset in progress "); say_dec((i64)c[9]); say(", another client-0 user "); say_dec((i64)c[12]);
    say("; answered as before (same-flip / GPU range) "); say_dec((i64)c[11]);
    say("; arming queries "); say_dec((i64)c[13]); say(" (armed "); say_dec((i64)c[14]); say(", written "); say_dec((i64)c[15]); say(", no write watch "); say_dec((i64)c[16]);
    say(", not checked "); say_dec((i64)c[20]); say(", queue full "); say_dec((i64)c[17]); say("), arming "); say_dec((i64)(c[18] / tu)); say(" us, hit checks "); say_dec((i64)(c[19] / tu)); say(" us (run totals)");
    if (g_w47_wkv) { say("; VERIFY (--ngf-c5-wwskip-verify): skips hashed "); say_dec((i64)c[22]); say(", MISMATCHES "); say_dec((i64)c[21]); say(" (must be 0)"); }
    if (g_w47_wkfor) { say("; FOREIGN client-0 resets "); say_dec((i64)g_w47_wkfor); say(" -> stopped"); }
    w47_fs_line();   /* w47 FRESHSKIP */
}
static u32 g_w50_sfd; static u64 g_w50_sfdn[2];
static u32 g_w50_tfast, g_w50_tfast2; static volatile u64 g_w50_tfn[16];   /* w50 TFAST: [0/1] lw fast / slow, [2/3] dw, [4/5] im */
static u32 g_w50_nobk; static u64 g_w50_nobkn;   /* w50 NOBACK (--ngf-c5-noback, dev measurement, OFF) */
static u32 g_w50_rauto;   /* w50 RINGAUTO */
static u32 g_w50_ndl;   /* w50 NDL (--ngf-c5-nodiaglk, dev, OFF) */
static u32 g_w50_twfx; static u64 g_w50_twfx_n[3];   /* w50 TWFX: forwards made, refused (not the last writer), depth writes noted */
static u64 g_w50_lc_ps[16]; static u32 g_w50_lc_nps, g_w50_lc_a, g_w50_lc_b; static u32 g_w50_lcnd;   /* w50 ALLCMP v3: size of the binding being noted (ngf_pt.c) */
static void w50_lc_note(const NgfX *X, u32 i, u64 a, u32 ns, const u64 *so);   /* w50 LIGHTCMP span pieces (ngf_pt.c caller) */
static u32 g_w50_wtnb, g_w50_wtf, g_w50_dfnf, g_w50_cpw, g_w50_cpwd; static u64 g_w50_cpwn, g_w50_cpwdn, g_w50_cpwdb; static u64 g_w50_wtnbn;   /* w50 WTNOBASE (dev, OFF) */
static u32 g_w50_rok; static u64 g_w50_rokn[2];   /* w50 ROKEEP (--ngf-mem-rokeep, dev, OFF): read-only span candidates <= 64 KB keep their RECORD-time copy unless the GPU-written registry holds their range: [0] kept, [1] GPU-written (span as before) */
static u32 g_w50_upv; static volatile u64 g_w50_upvn[6]; static u32 g_w50_upvl;   /* n245 UPVER (--ngf-mem-upver 1|2, dev, OFF): span-path same-epoch RAM uploads (nm_bind_i dup) verified by the hash of the bytes the game holds at THIS submission vs the bytes uploaded first; 2 = re-upload in submission order (versioned) */
static u32 g_w50_sfv; static u64 g_w50_sfvn[4];   /* w50 SFVERIFY (--ngf-c5-sfverify, dev, OFF): same-flip (base, bytes) hits must match the hash of the bytes NOW; [0] hits verified, [1] MISMATCHES (game rewrote the range within the flip), [2] bytes of mismatches, [3] small ranges hashed */
/* w50 CONTAIN (--ngf-c5-contain, dev, OFF): interleaved vertex streams bind the same buffer once per attribute at base + c (c < stride), each
   V# covering records x stride bytes -> nearly identical ranges were copied (and hashed) once per attribute (~100 MB / flip in the lodge). A
   read-only storage binding is copied with 256 bytes of padding; a later read-only storage binding of the same flip that lies inside such a
   copy, starting less than 256 bytes after it, binds that copy with the byte offset in the binding's bias header word (P1b, read by every
   native buffer access; --ngf-mem-spantab tables). Its re-copy source is the containing copy's (identical bytes). */
static u32 g_w50_ctn; static u64 g_w50_ctnn[4]; static u16 *g_c5_bbz;
typedef struct { u64 base, cb, off, ep; } C5Ct;
enum { C5_CT_N = 1 << 16 };
static u32 g_w50_ctv; static u64 *g_w50_cth; static volatile u64 g_w50_ctvn[4];   /* w50 CTNVERIFY (--ngf-diag-ctnv 1|2, dev, OFF): CONTAIN hits checked against the hash of the padded copy taken at its registration: [0] checked, [1] RAM changed since the copy (stale reuse), [2] entry replaced (not checked), [3] refused (mode 2: copied again) */
static C5Ct *g_c5_ct; static volatile u32 g_c5_ctsq;   /* w50 TFAST: CONTAIN table sequence (odd while an entry is written; under c5_lock) */   /* w50 SFDEDUP (dev, OFF): same-flip binds without hashing [count, bytes not hashed] */
static u64 g_w50_cpl_t[256];   /* w50 COPYLOG: bytes emitted at the ring-copy site, by thread id & 255 (no TLS in this build) */
#define g_w50_cpl_tl g_w50_cpl_t[GetCurrentThreadId() & 255]
static void c5_dec(Sb *b, i64 v);
/* w50 TCHUNK (--ngf-c5-tchunk, dev, OFF): small read-only copies (outside the bulk sizes, <= 64 KB) without c5_lock. Each recording
   thread takes a 256 KB piece of the circular part under the lock (same wrap / tail rules as one copy) and places its copies in it; the
   piece belongs to the flip it was taken in (a new flip -> a new piece; the unused tail ages out with that flip, as any copy). Same-flip
   reuse of (address, size) is kept per thread (P1c-R resolves GPU-written ranges at submission, so the locked GPU-written lookup is a no-op
   there; the option is P1c-R only). The record's epoch hold is opened under the lock once per record, as before. */
enum { W50_TC_N = 64, W50_TC_CH = 256u << 10, W50_TC_MAX = 64u << 10, W50_TC_DN = 256 };
typedef struct { volatile u32 tid; u32 gen; u64 ep, off, used, size; u64 db[W50_TC_DN], dn[W50_TC_DN], dofs[W50_TC_DN]; } W50Tc;
static u32 g_w50_tc, g_w50_tcgen; static W50Tc *g_w50_tcs; static volatile u64 g_w50_tcn[8];   /* [0] copies placed, [1] same-flip reuses, [2] pieces taken, [3] piece refused (old path), [4] no thread slot, [5] bytes */
static W50Tc *w50_tc_me(void) {
    if (!g_w50_tcs) return 0;
    u32 t = GetCurrentThreadId(), h = (t * 2654435761u) >> 26;
    for (u32 i = 0; i < W50_TC_N; i++, h = (h + 1) & (W50_TC_N - 1)) { u32 v = __atomic_load_n(&g_w50_tcs[h].tid, __ATOMIC_ACQUIRE);
        if (v == t) return &g_w50_tcs[h];
        if (!v) { u32 z = 0; if (__atomic_compare_exchange_n(&g_w50_tcs[h].tid, &z, t, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return &g_w50_tcs[h]; if (z == t) return &g_w50_tcs[h]; } }
    return 0;
}
static u64 c5_copy_i0(u64 base, u64 bytes, u32 *why, int wr, u32 *rep, u64 *ask);
/* w50 DEFCOPY (--ngf-c5-defcopy N, dev, OFF; user 15 Dec: renderer work off the game's job threads, staged + reversible): the ring offset of a
   small read-only copy is decided on the game thread (TCHUNK), the byte copy into the IR stream (nr_emit: read of game memory + memcpy) is done by
   N NGF worker threads. Every queued copy is emitted before the submission that executes the records (ngf_on_submit drains the queue and helps);
   the bytes are therefore read between the draw call and the submission (the PS4 GPU reads them even later). Queue full -> the copy is made
   inline as before. Bounded MPMC queue (sequence per cell). */
enum { W50_DC_N = 1u << 16 };
typedef struct { volatile u64 seq; u64 base, bytes, off, b4; } W50Dc;
static u32 g_w50_dc; static W50Dc *g_w50_dcq; static volatile u64 g_w50_dch, g_w50_dct, g_w50_dcp; static volatile u64 g_w50_dcn[6];   /* [0] queued [1] inline (full) [2] by workers [3] by the submit thread [4] submit drains that waited [5] wait us */
static void w50_dc_emit(u64 base, u64 bytes, u64 off, u64 b4) {
    for (u64 done = 0; done < b4; ) {
        u64 n = b4 - done > (4u << 20) ? (4u << 20) : b4 - done, src = n > bytes - done ? bytes - done : n;
        if (!g_w47_cw) nr_room_wait(n + 64);
        else if (w47_cw_room_ok(n + 64)) __atomic_add_fetch(&g_w47_cwc[8], 1, __ATOMIC_RELAXED);
        else { __atomic_add_fetch(&g_w47_cwc[9], 1, __ATOMIC_RELAXED); nr_room_wait(n + 64); }
        UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = off + done; bw.bytes = n; if (g_w50_fup) bw.pad = UDR_BW_FRESH;   /* w50 FRESHUP: a TCHUNK piece range of this flip */
        __atomic_add_fetch(&g_w50_bws[0], (u64)(src), __ATOMIC_RELAXED); nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, (const void *)(base + done), src);
        done += n; }
}
static int w50_dc_push(u64 base, u64 bytes, u64 off, u64 b4) {
    u64 h = __atomic_load_n(&g_w50_dch, __ATOMIC_RELAXED);
    for (;;) { W50Dc *c = &g_w50_dcq[h & (W50_DC_N - 1)]; u64 sq = __atomic_load_n(&c->seq, __ATOMIC_ACQUIRE); i64 d = (i64)sq - (i64)h;
        if (d == 0) { if (__atomic_compare_exchange_n(&g_w50_dch, &h, h + 1, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
                __atomic_add_fetch(&g_w50_dcp, 1, __ATOMIC_ACQ_REL); c->base = base; c->bytes = bytes; c->off = off; c->b4 = b4; __atomic_store_n(&c->seq, h + 1, __ATOMIC_RELEASE); return 1; } }
        else if (d < 0) return 0;   /* full */
        else h = __atomic_load_n(&g_w50_dch, __ATOMIC_RELAXED); }
}
static int w50_dc_pop1(void) {   /* 1 = one copy emitted */
    u64 t = __atomic_load_n(&g_w50_dct, __ATOMIC_RELAXED);
    for (;;) { W50Dc *c = &g_w50_dcq[t & (W50_DC_N - 1)]; u64 sq = __atomic_load_n(&c->seq, __ATOMIC_ACQUIRE); i64 d = (i64)sq - (i64)(t + 1);
        if (d == 0) { if (__atomic_compare_exchange_n(&g_w50_dct, &t, t + 1, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
                u64 b = c->base, n = c->bytes, o = c->off, b4 = c->b4; __atomic_store_n(&c->seq, t + W50_DC_N, __ATOMIC_RELEASE);
                w50_dc_emit(b, n, o, b4); __atomic_sub_fetch(&g_w50_dcp, 1, __ATOMIC_ACQ_REL); return 1; } }
        else if (d < 0) return 0;   /* empty */
        else t = __atomic_load_n(&g_w50_dct, __ATOMIC_RELAXED); }
}
static u32 __stdcall w50_dc_worker(void *arg) { (void)arg; u32 idle = 0;
    for (;;) { if (w50_dc_pop1()) { __atomic_add_fetch(&g_w50_dcn[2], 1, __ATOMIC_RELAXED); idle = 0; continue; }
        if (++idle < 64) __builtin_ia32_pause(); else if (idle < 256) Sleep(0); else { Sleep(1); idle = 256; } }
    return 0; }
static void w50_dc_drain(void) {   /* the submit thread: every queued copy emitted before the records execute */
    if (!g_w50_dcq || !__atomic_load_n(&g_w50_dcp, __ATOMIC_ACQUIRE)) return;
    u64 t0 = plat_ticks(); __atomic_add_fetch(&g_w50_dcn[4], 1, __ATOMIC_RELAXED);
    while (__atomic_load_n(&g_w50_dcp, __ATOMIC_ACQUIRE)) { if (w50_dc_pop1()) __atomic_add_fetch(&g_w50_dcn[3], 1, __ATOMIC_RELAXED); else __builtin_ia32_pause(); }
    __atomic_add_fetch(&g_w50_dcn[5], (plat_ticks() - t0) * 1000000ull / plat_ticks_per_sec(), __ATOMIC_RELAXED);
}
static void w50_dc_start(u32 n) {   /* n workers (0 = by core count: 1 below 8 logical CPUs, 2 below 16, else 3) */
    if (g_w50_dcq) return;
    if (!n) { u32 nc = plat_ncpu(); n = nc < 8 ? 1 : nc < 16 ? 2 : 3; } if (n > 8) n = 8;
    g_w50_dcq = (W50Dc *)calloc(W50_DC_N, sizeof(W50Dc)); if (!g_w50_dcq) { g_w50_dc = 0; return; }
    for (u64 i = 0; i < W50_DC_N; i++) g_w50_dcq[i].seq = i;
    for (u32 i = 0; i < n; i++) CreateThread(0, 1u << 20, (void *)w50_dc_worker, 0, 0, 0);
    g_w50_dc = n; g_w50_dc_flush_fn = w50_dc_drain;
}
static u32 g_w50_tc2; static volatile u64 g_w50_tc2n[3];   /* w50 TCHUNK2 (--ngf-c5-tchunk2, dev, OFF): [0] bulk-class same-flip reuses from the thread's table, [1] entries noted, [2] misses */
/* w50 TCHUNK2: a bulk-class range this thread already bound in THIS flip is bound again from the thread's table (same ring offset the
   shared dedupe returns: within a flip an entry keeps its copy, and its block's last use is already this flip), without c5_lock and
   without hashing. The record's epoch hold is opened under the lock once per record, as before. */
static u64 c5_copy_i(u64 base, u64 bytes, u32 *why, int wr, u32 *rep, u64 *ask) {
    int t2 = g_w50_tc2 && g_w50_tc && g_ngf_p1cr && !wr && bytes && !g_w47_bufchk && !g_w50_sfv && *why != 0x57A57Au && *why != 0x5FE5u && g_ngf_c5_bulk && c5_bk_cls((bytes + 3) & ~3ull) != ~0u;
    W50Tc *t = 0; u32 dh = 0; u64 ep = 0;
    if (t2 && (t = w50_tc_me()) != 0) {
        ep = __atomic_load_n(&g_c5_ep, __ATOMIC_ACQUIRE); u32 gen = __atomic_load_n(&g_w50_tcgen, __ATOMIC_ACQUIRE);
        if (t->ep != ep || t->gen != gen) { t->ep = ep; t->gen = gen; t->used = t->size; h_memset(t->db, 0, sizeof t->db); }
        dh = (u32)(((base ^ bytes * 0x9E3779B97F4A7C15ull) * 0xC2B2AE3D27D4EB4Full) >> 56) & (W50_TC_DN - 1);
        if (t->db[dh] == base && t->dn[dh] == bytes) {
            if (rep && !*rep && nm_rf_on()) { c5_lock(); nm_rf_open_l(rep); c5_unlock(); }
            *why = 0; __atomic_add_fetch(&g_w50_tc2n[0], 1, __ATOMIC_RELAXED); c5_cnt(C5R_DEDUP, 1); return t->dofs[dh]; }
        __atomic_add_fetch(&g_w50_tc2n[2], 1, __ATOMIC_RELAXED); }
    u64 off = c5_copy_i0(base, bytes, why, wr, rep, ask);
    if (t && off != ~0ull && t->ep == ep && __atomic_load_n(&g_c5_ep, __ATOMIC_ACQUIRE) == ep) { t->db[dh] = base; t->dn[dh] = bytes; t->dofs[dh] = off; __atomic_add_fetch(&g_w50_tc2n[1], 1, __ATOMIC_RELAXED); }
    return off;
}
static u64 c5_copy_i0(u64 base, u64 bytes, u32 *why, int wr, u32 *rep, u64 *ask) {   /* w60_254 R30: rep = the record's epoch hold, *ask = bytes the circular part refused */
    if (!bytes) return 0;   /* the zero region at the ring's start */
    if (wr && g_ngf_p1cr) { *why = C5R_RING; __atomic_add_fetch(&g_p1cr_wrnc, 1, __ATOMIC_RELAXED); return ~0ull; }   /* w60_242 R2: no permanent written copy (spans serve every written binding) */
    if (!nsh_rd_ok(base, bytes)) { *why = C5R_BUFRD; return ~0ull; }
    u64 b4 = (bytes + 3) & ~3ull, off, hv = 0;
    u32 cls = (g_ngf_c5_bulk && !wr) ? c5_bk_cls(b4) : ~0u;
    if (g_w50_tc && g_ngf_p1cr && !wr && cls == ~0u && b4 <= W50_TC_MAX && !g_w47_bufchk && !g_w50_sfv && *why != 0x57A57Au && *why != 0x5FE5u) {   /* w50 TCHUNK */
        W50Tc *t = w50_tc_me();
        if (!t) __atomic_add_fetch(&g_w50_tcn[4], 1, __ATOMIC_RELAXED);
        else {
            u64 ep = __atomic_load_n(&g_c5_ep, __ATOMIC_ACQUIRE);
            u32 gen = __atomic_load_n(&g_w50_tcgen, __ATOMIC_ACQUIRE);
            if (t->ep != ep || t->gen != gen) { t->ep = ep; t->gen = gen; t->used = t->size; h_memset(t->db, 0, sizeof t->db); }   /* a new flip (or a new C5 window): no reuse of the old flip's copies, a new piece */
            u32 dh = (u32)(((base ^ bytes * 0x9E3779B97F4A7C15ull) * 0xC2B2AE3D27D4EB4Full) >> 56) & (W50_TC_DN - 1);
            if (t->db[dh] == base && t->dn[dh] == bytes) {
                if (rep && !*rep && nm_rf_on()) { c5_lock(); nm_rf_open_l(rep); c5_unlock(); }
                __atomic_add_fetch(&g_w50_tcn[1], 1, __ATOMIC_RELAXED); c5_cnt(C5R_DEDUP, 1); *why = 0; return t->dofs[dh]; }
            u64 b4a = (b4 + C5_ALIGN - 1) & ~(u64)(C5_ALIGN - 1); int ok = 1;
            if (t->used + b4a > t->size || (rep && !*rep && nm_rf_on())) {
                const u64 circ = g_ngf_c5_bulk ? g_c5_circ0 - C5_BULK : g_c5_circ0, cb = g_ngf_c5_bulk ? C5_PERMR + C5_BULK : C5_PERMR;
                c5_lock(); nm_rf_open_l(rep);
                if (g_c5_ep != t->ep || g_w50_tcgen != t->gen) { t->ep = g_c5_ep; t->gen = g_w50_tcgen; t->used = t->size; h_memset(t->db, 0, sizeof t->db); }
                if (t->used + b4a > t->size) {
                    u64 v = (g_c5_vh + C5_ALIGN - 1) & ~(u64)(C5_ALIGN - 1), p = v % circ;
                    if (p + W50_TC_CH > circ) { v += circ - p; p = 0; }
                    if (W50_TC_CH > circ || v + W50_TC_CH - g_c5_vt > circ) ok = 0;
                    else { g_c5_vh = v + W50_TC_CH; t->off = cb + p; t->used = 0; t->size = W50_TC_CH; c5_cnt(C5R_CIRCB, W50_TC_CH);
                        g_c5_ring_used = g_c5_perm + g_c5_bktop + (g_c5_vh - g_c5_vt); if (g_c5_ring_used > g_c5_ring_peak) g_c5_ring_peak = g_c5_ring_used; if (g_c5_vh - g_c5_vt > g_c5_cpeak) g_c5_cpeak = g_c5_vh - g_c5_vt;
                        __atomic_add_fetch(&g_w50_tcn[2], 1, __ATOMIC_RELAXED); } }
                c5_unlock(); }
            if (!ok) __atomic_add_fetch(&g_w50_tcn[3], 1, __ATOMIC_RELAXED);   /* the old path decides (refusal / demand accounting unchanged) */
            else {
                u64 off = t->off + t->used; t->used += b4a; *why = 0;
                t->db[dh] = base; t->dn[dh] = bytes; t->dofs[dh] = off;
                if (b4 < g_c5_bkmin) c5_cnt(C5R_CIRCSM, b4);
                if (g_w50_tl_b) __atomic_add_fetch(&g_w50_c5b[1], b4, __ATOMIC_RELAXED);
                if (g_w50_dc && w50_dc_push(base, bytes, off, b4)) { __atomic_add_fetch(&g_w50_dcn[0], 1, __ATOMIC_RELAXED); g_w50_cpl_tl += bytes; }
                else { if (g_w50_dc) __atomic_add_fetch(&g_w50_dcn[1], 1, __ATOMIC_RELAXED);
                for (u64 done = 0; done < b4; ) {
                    u64 n = b4 - done > (4u << 20) ? (4u << 20) : b4 - done, src = n > bytes - done ? bytes - done : n;
                    if (!g_w47_cw) nr_room_wait(n + 64);
                    else if (w47_cw_room_ok(n + 64)) __atomic_add_fetch(&g_w47_cwc[8], 1, __ATOMIC_RELAXED);
                    else { __atomic_add_fetch(&g_w47_cwc[9], 1, __ATOMIC_RELAXED); nr_room_wait(n + 64); }
                    UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = off + done; bw.bytes = n; if (g_w50_fup) bw.pad = UDR_BW_FRESH;   /* w50 FRESHUP: a TCHUNK piece range of this flip */
                    __atomic_add_fetch(&g_w50_bws[0], (u64)(src), __ATOMIC_RELAXED); g_w50_cpl_tl += src; nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, (const void *)(base + done), src);
                    done += n; } }
                __atomic_add_fetch(&g_w50_tcn[0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w50_tcn[5], bytes, __ATOMIC_RELAXED);
                c5_cnt(C5R_BYTES, bytes);
                return off; } } }
    if (cls != ~0u && g_w47_lazyhash && !g_w47_bufchk && !g_w50_sfv && *why != 0x5FE5u) { u64 o_ = c5_lh_pre(base, bytes, rep); if (o_ != ~0ull) return o_; }   /* w47 S2 (--ngf-c5-lazyhash, dev, OFF) */
    u64 wwc = ~0ull; if (cls != ~0u && g_w47_wkact) { wwc = w47_wk_snap(); if (*why != 0x5FE5u) { u64 o_ = w47_wk_pre(base, bytes, rep); if (o_ != ~0ull) return o_; } }   /* n258: a learned range is never answered from the write-watch skip */   /* w47 WWSKIP (--ngf-c5-wwskip, dev, OFF): capture number BEFORE the hash / upload */
    if (g_w50_sfd && !g_w50_sfv && cls != ~0u && !g_w47_bufchk && *why != 0x57A57Au && *why != 0x5FE5u) {   /* w50 SFDEDUP (--ngf-c5-sfdedup, dev, OFF): a range already copied in THIS flip is bound again without hashing
           its bytes first (the same-flip answer never depended on the hash); GPU-written resolution keeps its order (checked first, as below) */
        c5_lock(); nm_rf_open_l(rep);
        u64 o2 = 0; if (w47_wr_find(base, bytes, &o2)) { c5_unlock(); c5_cnt(C5R_GPUWR, 1); return o2; }
        u32 h2 = (u32)(((base ^ bytes * 0x9E3779B97F4A7C15ull) * 0xC2B2AE3D27D4EB4Full) >> 48) & (C5_DD_N - 1);
        for (u32 n2 = 0; n2 < 64; n2++, h2 = (h2 + 1) & (C5_DD_N - 1)) { C5Dd *e = &g_c5_dd[h2];
            if (e->bytes == bytes && e->base == base) { if (e->ep == g_c5_ep) { u64 o3 = e->off; if (e->bk) g_c5_bk[e->bk - 1].last = (u32)g_c5_ep; c5_unlock(); c5_cnt(C5R_DEDUP, 1); g_w50_sfdn[0]++; g_w50_sfdn[1] += bytes; return o3; } break; }
            if (!e->bytes) break; }
        c5_unlock(); }
    if (cls != ~0u || g_w47_bufchk || ((g_w50_sfv || *why == 0x5FE5u) && !wr)) { hv = c5_hash((const u8 *)base, bytes); if (cls == ~0u && g_w50_sfv) __atomic_add_fetch(&g_w50_sfvn[3], 1, __ATOMIC_RELAXED); }   /* w47 G1 (--ngf-bufchk, dev, OFF): then every copy keeps the hash of its bytes */
    const u64 circ = g_ngf_c5_bulk ? g_c5_circ0 - C5_BULK : g_c5_circ0, cb = g_ngf_c5_bulk ? C5_PERMR + C5_BULK : C5_PERMR;
#if NGF_PROF   /* w47 P61: [8] c5_lock wait on the copy path */
    { u64 l0_ = __builtin_ia32_rdtsc(); c5_lock(); __atomic_add_fetch(&g_w47_dp[8], __builtin_ia32_rdtsc() - l0_, __ATOMIC_RELAXED); }
#else
    c5_lock();
#endif
    nm_rf_open_l(rep);   /* w60_254 R30 (--ngf-c5-ringfix): the record holds this epoch until it is resolved */
#if NGF_PROF   /* w47 P63: [16] GPU-written scan, [17] rest of the locked section, [18] entries visited */
    u64 s0_ = __builtin_ia32_rdtsc(); u32 sn_ = g_ngf_p1cr || (g_w47_wf && g_w47_wft && !w47_wf_hit(base)) ? 0u : g_c5_nwr; __atomic_add_fetch(&g_w47_dp[18], sn_, __ATOMIC_RELAXED);
#endif
    int w50raw = *why == 0x57A57Au; int lrn_ = *why == 0x5FE5u; *why = 0;   /* n256: lrn_ = a learned DGEN range (rewritten within flips): same-flip reuse only with the same bytes */   /* w50 RAWVS (diag): a fresh RAM copy - no GPU-written resolution */
    if (!w50raw && w47_wr_find(base, bytes, &off)) { c5_unlock(); c5_cnt(C5R_GPUWR, 1); return off; }   /* w60_242 R6: GPU-written reads resolved at submission (w47 WRFILTER / WRINDEX) */
#if NGF_PROF
    u64 s1_ = __builtin_ia32_rdtsc(); __atomic_add_fetch(&g_w47_dp[16], s1_ - s0_, __ATOMIC_RELAXED);
#endif
    u32 h = (u32)(((base ^ bytes * 0x9E3779B97F4A7C15ull) * 0xC2B2AE3D27D4EB4Full) >> 48) & (C5_DD_N - 1);
    C5Dd *sl = 0;
    C5Dd *fr = 0;   /* P1c-R R13 (--ngf-p1cr): the first slot older than the window without a bulk block (reusable) */
    for (u32 n = 0; n < 64; n++, h = (h + 1) & (C5_DD_N - 1)) {
        C5Dd *e = &g_c5_dd[h];
        if (e->bytes == bytes && e->base == base) {
            if (g_w47_bufchk && e->ep == g_c5_ep && e->hash && hv) { __atomic_add_fetch(&g_w47_bc[0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_bc[1], bytes, __ATOMIC_RELAXED);   /* w47 G1 (--ngf-bufchk): inventory R18 measured */
                if (e->hash != hv) { __atomic_add_fetch(&g_w47_bc[2], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_bc[3], bytes, __ATOMIC_RELAXED); w47_bc_case(1, (u32)g_c5_ep, ~0u, ~0u, base, bytes, e->hash, hv); } }
            if (e->ep == g_c5_ep && (g_w50_sfv || lrn_) && !wr && hv && e->hash && e->hash != hv) { if (lrn_) g_w50_dgfn[1]++; g_w50_sfvn[1]++; g_w50_sfvn[2] += bytes; sl = e; break; }   /* w50 SFVERIFY: rewritten within the flip -> a new copy (the slot follows the new bytes) */
            if (e->ep == g_c5_ep && g_w50_sfv) g_w50_sfvn[0]++;
            if (e->ep == g_c5_ep) { off = e->off; if (e->bk) g_c5_bk[e->bk - 1].last = (u32)g_c5_ep; c5_unlock(); c5_cnt(C5R_DEDUP, 1); return off; }
            if (cls != ~0u && e->bk && e->hash == hv) {   /* w60_176: the same bytes as the earlier flip's copy -> bind that copy again */
                g_c5_bk[e->bk - 1].last = (u32)g_c5_ep; e->ep = g_c5_ep; off = e->off; if (g_w47_wkact) w47_wk_cap_l(e, wwc); c5_unlock(); c5_cnt(C5R_BKHIT, 1); c5_cnt(C5R_BKSAVE, bytes); return off; }
            if (cls != ~0u && e->bk) c5_cnt(C5R_BKCHG, 1);
            if (cls == ~0u && !wr && e->ep != g_c5_ep) c5_cnt(C5R_SMREP, bytes);   /* w60_183: a range outside the bulk sizes copied again in a later flip */
            sl = e; break; }   /* same range, older flip: a new copy replaces it */
        if (!e->bytes) { if (fr) { sl = fr; c5_cnt(C5R_P1DDRE, 1); } else sl = e; break; }
        if (g_ngf_p1cr && !fr && (u64)e->ep < g_c5_fep && !e->bk) fr = e;
        if (fr && n == 63) { sl = fr; c5_cnt(C5R_P1DDRE, 1); }
    }
    u32 bk = 0;
    if (wr) {   /* w60_127: a range the GPU writes stays for the whole window (later frames read it) */
        off = (g_c5_perm + C5_ALIGN - 1) & ~(u64)(C5_ALIGN - 1);
        if (off + b4 > C5_KLIM) { c5_unlock(); *why = C5R_RING; return ~0ull; }
        g_c5_perm = off + b4;
    } else if (cls != ~0u && sl && (bk = c5_bk_alloc(cls)) != 0) {   /* w60_176: a bulk block */
        C5Bk *k = &g_c5_bk[bk - 1]; k->dd = (u32)(sl - g_c5_dd) + 1; k->last = (u32)g_c5_ep; off = k->off; c5_cnt(C5R_BKNEW, 1);
    } else {   /* the circular part: freed C5_LEAD + 1 flips after the flip that made it */
        if (cls != ~0u) c5_cnt(C5R_BKFULL, 1);
        u64 v = (g_c5_vh + C5_ALIGN - 1) & ~(u64)(C5_ALIGN - 1), p = v % circ;
        if (p + b4 > circ) { v += circ - p; p = 0; }
        if (b4 > circ || v + b4 - g_c5_vt > circ) { if (g_c5_vh - g_c5_vt + b4 > g_c5_cdem) g_c5_cdem = g_c5_vh - g_c5_vt + b4; c5_unlock();   /* w60_263: circular demand */ *why = C5R_RING; *ask = b4; return ~0ull; }
        g_c5_vh = v + b4; off = cb + p; c5_cnt(C5R_CIRCB, b4); if (cls == ~0u && b4 < g_c5_bkmin) c5_cnt(C5R_CIRCSM, b4);
    }
    if (g_w50_tl_b) __atomic_add_fetch(&g_w50_c5b[wr ? 2 : bk ? 0 : 1], b4, __ATOMIC_RELAXED);   /* w50 TIMELINE (dev) */
    g_c5_ring_used = g_c5_perm + g_c5_bktop + (g_c5_vh - g_c5_vt); if (g_c5_ring_used > g_c5_ring_peak) g_c5_ring_peak = g_c5_ring_used; if (g_c5_vh - g_c5_vt > g_c5_cpeak) g_c5_cpeak = g_c5_vh - g_c5_vt;   /* w60_263 */
    if (sl) { if (sl->bk && sl->bk != bk) g_c5_bk[sl->bk - 1].dd = 0;   /* the slot's earlier block is detached and ages out */
        sl->base = base; sl->bytes = bytes; sl->off = off; sl->ep = g_c5_ep; sl->hash = hv; sl->bk = bk; }
    if (sl && g_w47_wkact) w47_wk_cap_l(sl, wwc);   /* w47 WWSKIP: the slot's new copy (untracked unless a bulk block) */
#if NGF_PROF
    __atomic_add_fetch(&g_w47_dp[17], __builtin_ia32_rdtsc() - s1_, __ATOMIC_RELAXED);
#endif
    c5_unlock();
#if NGF_PROF   /* w47 P61: [9] emit loop (room wait + nr_emit), [10] bytes, [15] copies */
    u64 m0_ = __builtin_ia32_rdtsc();
#endif
    for (u64 done = 0; done < b4; ) {   /* in pieces of at most 4 MB (backpressure before each, outside every lock) */
        u64 n = b4 - done > (4u << 20) ? (4u << 20) : b4 - done, src = n > bytes - done ? bytes - done : n;
        if (!g_w47_cw) nr_room_wait(n + 64);
        else if (w47_cw_room_ok(n + 64)) __atomic_add_fetch(&g_w47_cwc[8], 1, __ATOMIC_RELAXED);   /* w47 CWPOOL: room seen without the lock */
        else { __atomic_add_fetch(&g_w47_cwc[9], 1, __ATOMIC_RELAXED); nr_room_wait(n + 64); }   /* looks full: the original locked wait */
        UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = off + done; bw.bytes = n; if (g_n271_fr && g_w50_fup) bw.pad = UDR_BW_FRESH;   /* n271 FRESH2: a range allocated just above for this copy - nothing earlier in the submission uses it */
        __atomic_add_fetch(&g_w50_bws[0], (u64)(src), __ATOMIC_RELAXED); g_w50_cpl_tl += src; nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, (const void *)(base + done), src);   /* nr_emit pads the data to 4 bytes with zeros (n = src rounded up) */
        done += n;
    }
#if NGF_PROF
    __atomic_add_fetch(&g_w47_dp[9], __builtin_ia32_rdtsc() - m0_, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_dp[10], bytes, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_dp[15], 1, __ATOMIC_RELAXED);
#endif
    c5_cnt(C5R_BYTES, bytes);
    return off;
}
static u64 c5_circ_sz(void) { return g_ngf_c5_bulk ? g_c5_circ0 - C5_BULK : g_c5_circ0; }
static u64 c5_copy_s(u64 base, u64 bytes, u32 *why, int wr, u32 *rep, u32 site); static u64 c5_copy_s2(u64 base, u64 bytes, u32 *why, int wr, u32 *rep, u32 site);
/* w46_m9_18 (--ngf-c5-quadx, dev, default OFF): quad lists NGF drew as plain triangle lists - INDEXED quad lists (the game's indices, four per
   quad, become six per quad) and non-indexed lists of more than 4096 quads. The converted indices live in a per-flip arena: the ring copy
   reuses a same-flip copy by (address, size), so every conversion of a flip needs its own address. Reads the draw's index address, index
   size and count as decoded from the game's draw call; no other source. */
enum { C5_QX_BYTES = 16u << 20 };
static u8 *g_c5_qx; static u64 g_c5_qx_off, g_c5_qx_ep;
static void *c5_qx_take(u64 bytes) { void *p = 0; bytes = (bytes + 15) & ~15ull; c5_lock(); if (!g_c5_qx) g_c5_qx = (u8 *)malloc(C5_QX_BYTES);
    if (g_c5_qx_ep != (u64)g_c5_ep) { g_c5_qx_ep = (u64)g_c5_ep; g_c5_qx_off = 0; }
    if (g_c5_qx && g_c5_qx_off + bytes <= C5_QX_BYTES) { p = g_c5_qx + g_c5_qx_off; g_c5_qx_off += bytes; } c5_unlock(); return p; }
static int w7_lc_qx(u64 a) { return g_c5_qx && a >= (u64)g_c5_qx && a < (u64)g_c5_qx + C5_QX_BYTES; }   /* audit w7 LATECHK */
/* w50 COPYLOG (--ngf-diag-copylog FLIP, dev, OFF): every C5 copy request of one flip (base, bytes, written, site, bytes actually emitted) -> captures/w50_copylog.txt */
static u32 g_w50_cplf; static void *g_w50_cplh; static volatile u32 g_w50_cpll; static u64 g_w50_cpln;
static void w50_cpl(u64 base, u64 bytes, int wr, u32 site, u64 em, u64 off) {
    while (__atomic_exchange_n(&g_w50_cpll, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    if (!g_w50_cplh) { char p[300]; u32 m = 0; for (const char *q = g_cap_dir; *q && m < 250; q++) p[m++] = *q; for (const char *q = "/w50_copylog.txt"; *q; q++) p[m++] = *q; p[m] = 0; g_w50_cplh = plat_open_write(p); }
    if (g_w50_cplh && g_w50_cpln < 200000) { char L[160]; Sb x = {L, 0, sizeof L - 1}; g_w50_cpln++;
        sb_s(&x, "C "); c5_dec(&x, (i64)g_c5_fl); sb_s(&x, " "); c5_dec(&x, (i64)base); sb_s(&x, " "); c5_dec(&x, (i64)bytes); sb_s(&x, " "); c5_dec(&x, wr); sb_s(&x, " "); c5_dec(&x, site); sb_s(&x, " "); c5_dec(&x, (i64)em); sb_s(&x, " "); c5_dec(&x, off == ~0ull ? -1 : (i64)off); sb_s(&x, "\n"); L[x.n] = 0; plat_write(g_w50_cplh, L); }
    __atomic_store_n(&g_w50_cpll, 0, __ATOMIC_RELEASE);
}
static u64 c5_copy_s(u64 base, u64 bytes, u32 *why, int wr, u32 *rep, u32 site) {   /* w60_254 R30: c5_copy + the circular-full instrument / --ngf-c5-ringfix retry */
    if (g_w50_cplf && ((u32)g_c5_fl == g_w50_cplf || (u32)g_c5_fl == g_w50_cplf + 1)) { u64 e0 = g_w50_cpl_tl; u64 o_ = c5_copy_s2(base, bytes, why, wr, rep, site); w50_cpl(base, bytes, wr, site, g_w50_cpl_tl - e0, o_); return o_; }
    return c5_copy_s2(base, bytes, why, wr, rep, site);
}
static u64 c5_copy_s2(u64 base, u64 bytes, u32 *why, int wr, u32 *rep, u32 site) {
#if NGF_PROF   /* w47 P53 (profile builds only): [7] C5 buffer copies (hash + dedupe + copy, c5_copy_i) */
    u64 q0_ = __builtin_ia32_rdtsc(); u64 ask = 0, off = c5_copy_i(base, bytes, why, wr, rep, &ask); __atomic_add_fetch(&g_w47_dp[7], __builtin_ia32_rdtsc() - q0_, __ATOMIC_RELAXED);
#else
    u64 ask = 0, off = c5_copy_i(base, bytes, why, wr, rep, &ask);
#endif
    if (off != ~0ull || !ask) return off;
    int win = __atomic_load_n(&g_c5_sub, __ATOMIC_ACQUIRE) != 0;
    if (nm_rf_fail(site, ask, c5_circ_sz(), win)) { ask = 0; off = c5_copy_i(base, bytes, why, wr, rep, &ask); }
    nm_rf_res(site, off != ~0ull, win);
    return off;
}
static u64 c5_copy(u64 base, u64 bytes, u32 *why, int wr) { return c5_copy_s(base, bytes, why, wr, 0, C5RF_BIND); }

/* w60_243 (review M1): a private circular slice for a submit-time GPU -> GPU copy (no dedupe entry, no RAM upload, so no other
   binding shares it); freed like every circular copy C5_LEAD + 1 flips after this flip. Outside c5_lock; ~0 = ring full. */
static u64 c5_circ_take_i(u64 b4) {
    const u64 circ = g_ngf_c5_bulk ? g_c5_circ0 - C5_BULK : g_c5_circ0, cb = g_ngf_c5_bulk ? C5_PERMR + C5_BULK : C5_PERMR;
    c5_lock(); u64 v = (g_c5_vh + C5_ALIGN - 1) & ~(u64)(C5_ALIGN - 1), p = v % circ;
    if (p + b4 > circ) { v += circ - p; p = 0; }
    if (b4 > circ || v + b4 - g_c5_vt > circ) { if (g_c5_vh - g_c5_vt + b4 > g_c5_cdem) g_c5_cdem = g_c5_vh - g_c5_vt + b4; c5_unlock();   /* w60_263: circular demand */ return ~0ull; }
    g_c5_vh = v + b4; g_c5_ring_used = g_c5_perm + g_c5_bktop + (g_c5_vh - g_c5_vt); if (g_c5_ring_used > g_c5_ring_peak) g_c5_ring_peak = g_c5_ring_used; if (g_c5_vh - g_c5_vt > g_c5_cpeak) g_c5_cpeak = g_c5_vh - g_c5_vt;   /* w60_263 */
    c5_unlock(); c5_cnt(C5R_CIRCB, b4); return cb + p;
}
static u64 c5_circ_take(u64 b4) {   /* w60_254 R30: submit-time takes counted / retried like record-time copies */
    u64 o = c5_circ_take_i(b4); if (o != ~0ull) return o;
    if (nm_rf_fail(C5RF_SUB, b4, c5_circ_sz(), 1)) o = c5_circ_take_i(b4);
    nm_rf_res(C5RF_SUB, o != ~0ull, 1); return o;
}
/* P1c-R R24 (--ngf-p1cr): a ring copy that is never shared. The tess / GS per-draw user-data slots (g_c5_tud) are reused after C5_TUD_N
   draws; within one flip c5_copy's dedupe (same address and size) returned the slot's EARLIER copy. The bytes are emitted at once. */
static u64 c5_copy_nd_i(u64 base, u64 bytes, u32 *why, u32 *rep) {
    if (!bytes) return 0;
    u64 b4 = (bytes + 3) & ~3ull, off;
    const u64 circ = g_ngf_c5_bulk ? g_c5_circ0 - C5_BULK : g_c5_circ0, cb = g_ngf_c5_bulk ? C5_PERMR + C5_BULK : C5_PERMR;
    c5_lock(); nm_rf_open_l(rep);   /* w60_254 R30 */
    u64 v = (g_c5_vh + C5_ALIGN - 1) & ~(u64)(C5_ALIGN - 1), p = v % circ;
    if (p + b4 > circ) { v += circ - p; p = 0; }
    if (b4 > circ || v + b4 - g_c5_vt > circ) { if (g_c5_vh - g_c5_vt + b4 > g_c5_cdem) g_c5_cdem = g_c5_vh - g_c5_vt + b4; c5_unlock();   /* w60_263: circular demand */ *why = C5R_RING; return ~0ull; }
    g_c5_vh = v + b4; off = cb + p;
    g_c5_ring_used = g_c5_perm + g_c5_bktop + (g_c5_vh - g_c5_vt); if (g_c5_ring_used > g_c5_ring_peak) g_c5_ring_peak = g_c5_ring_used; if (g_c5_vh - g_c5_vt > g_c5_cpeak) g_c5_cpeak = g_c5_vh - g_c5_vt;   /* w60_263 */
    c5_unlock();
    c5_cnt(C5R_CIRCB, b4); c5_cnt(C5R_P1TUD, 1);
    nr_room_wait(b4 + 64);
    UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = off; bw.bytes = b4;
    __atomic_add_fetch(&g_w50_bws[1], (u64)(bytes), __ATOMIC_RELAXED); nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, (const void *)base, bytes);
    c5_cnt(C5R_BYTES, bytes);
    return off;
}
static u64 c5_copy_nd(u64 base, u64 bytes, u32 *why, u32 *rep) {   /* w60_254 R30: + the circular-full instrument / ringfix retry (site: tess / GS user data) */
    u64 off = c5_copy_nd_i(base, bytes, why, rep); if (off != ~0ull) return off;
    int win = __atomic_load_n(&g_c5_sub, __ATOMIC_ACQUIRE) != 0;
    if (nm_rf_fail(C5RF_TUD, (bytes + 3) & ~3ull, c5_circ_sz(), win)) off = c5_copy_nd_i(base, bytes, why, rep);
    nm_rf_res(C5RF_TUD, off != ~0ull, win); return off;
}
/* w46_m9_28 R29 (--ngf-c5-buf-fwd): forwards noted at submission (ngf_pt.c), emitted after their dispatch (below) */
#define BFW_N 16
#define BFW_SP 64
typedef struct { u32 img, w, h, tb; u64 a; u64 so[BFW_SP]; } C5Bfw;
static C5Bfw g_bfw[BFW_N]; static u32 g_bfw_i;
#include "ngf_mem.c"   /* P1a / P1b (--ngf-mem, dev, default off) */
/* ---- w47 IMMUT (--ngf-c5-immut, dev EXPERIMENT, OFF; --ngf-c5-immut-check = the same + a hash comparison per verified bind; user direction
   10 Dec). Buffer memory is classified ONCE per range instead of being hashed / copied per draw. Key = (base, bytes) of a read-only UBO /
   SSBO binding (c5_bind) or of a draw's index data (c5 draw record). The game has no buffer-creation call for plain buffers (descriptors
   point at memory; the mapping calls carry no buffer boundaries), so a range is "created" when it is first bound.
   Classes: IMMUTABLE (read-only binding, CPU-clean since its copy, no GPU-written range of the window covers it) -> ONE copy in IMMUT's own
   device-local pool buffer, bound again without hashing or copying. CPU-written / GPU-written / no write watch -> RETIRED: the old path
   (c5_copy_s, unchanged) is used again; after a back-off (2, 4 .. 256 flips; never for memory without write watch) the range is captured anew.
   - first sighting: old path, only the key is kept. A sighting in a LATER flip = capture: the write-tracking reset number (WWSKIP's observer,
     e3_platform.h) is read BEFORE the copy, the copy goes into a pool block (it IS this binding's copy: no extra upload), queued for arming.
   - arming (flip thread, once per executed frame, never under c5_lock): a client-0 resetting query of the page-rounded range (WWSKIP's
     protocol: g_w47_wkself, wts_lock) returns no page and no PAGE stamp (g_w47_imps, set by every reset of the service) is newer than the
     capture -> memory now = memory at capture = the pool copy; armed with that reset's number. GPU-written memory (ngf_mem intervals) fails.
   - first binding of an armed range in a flip: non-resetting GetWriteWatch of its pages, no page stamp newer than the arming reset, no reset
     in progress / begun meanwhile, and no GPU-written range of the window (g_c5_wr: 64 KB block stamps set under c5_lock in c5_wr_note; a
     stamped block runs w47_wr_find, the old path's own first lookup) -> bind the pool copy. Later bindings in the SAME flip take it without
     a check, exactly like the old path's same-flip dedupe (which never re-reads memory either).
   - pool blocks: power-of-two classes 256 B .. 16 MB (256-aligned); a block is taken again only when its last binding epoch + 2 is older
     than g_c5_fep (the bulk / circular rule plus a 2-flip margin for a draw recorded across a flip boundary). The window reset clears all.
   Anything else (reset in progress, not yet armed, pool / table full, another client-0 user, unreadable) -> the old path, counted.
   The record's epoch hold (nm_rf_open_l) is taken exactly as the old path takes it; span candidates (cw->na) are unchanged, so submission
   still moves a binding of GPU-written memory to its span. */
enum { W47_IM_N = 1 << 17, W47_IM_PR = 32, W47_IM_CLS = 17, W47_IM_BKN = 1 << 18, W47_IM_Q = 65536, W47_IM_AQ = 2048, W47_IM_WT = 1 << 20 };
#define W47_IM_POOL g_n295_impool   /* n295: 512 MB; 256 MB in the low-VRAM profile (pool full -> the old copy path, counted) */
#define W47_IM_MAXB (16ull << 20)
enum { W47_IMS_FREE, W47_IMS_SEEN, W47_IMS_PEND, W47_IMS_ARMED, W47_IMS_RET };
typedef struct { u64 base, bytes, off, cap, arm, h0; u32 st, bk, last, touch, vep, wrs, busy, fails, until, gen, q, pad; } W47Im;
typedef struct { u64 off; u32 cls, last, next, pad; } W47ImBk;
static W47Im *g_w47_imt; static W47ImBk *g_w47_imb; static u32 *g_w47_imwt, *g_w47_imq; static u32 g_w47_imnq, g_w47_imnb, g_w47_imfh[W47_IM_CLS], g_w47_imft[W47_IM_CLS], g_w47_imfn;
static u64 g_w47_imtop; static volatile u32 g_w47_iml, g_w47_imwc; static u32 g_w47_imbuf; static int g_w47_imact; static volatile u64 g_w47_imcn[40];
/* counters (cumulative): 0 eligible, 1 pool binds, 2 same-flip reuses, 3 verified binds, 4 their bytes, 5 captures, 6 their bytes, 7 first seen,
   8 not yet armed, 9 retired (back-off), 10 written since arming, 11 GPU-written, 12 no write watch, 13 reset in progress, 14 pool full,
   15 table full, 16 size, 17 busy-wait timeouts, 19 another client-0 user, 20 arming queries, 21 armed, 22 arming: written, 23 arming: no
   write watch, 24 arming queue full, 25 arming ticks, 26 verify ticks, 27 CHECK compared, 28 CHECK MISMATCHES, 29 index ranges bound from the
   pool, 30 blocks reused, 31 unreadable, 32 GPU-range full lookups, 33 captures abandoned (reset in progress), 34 blocks aged out */
static void w47_im_lock(void) { while (__atomic_exchange_n(&g_w47_iml, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static void w47_im_unlock(void) { __atomic_store_n(&g_w47_iml, 0, __ATOMIC_RELEASE); }
static void w47_im_n(u32 k, u64 v) { __atomic_add_fetch(&g_w47_imcn[k], v, __ATOMIC_RELAXED); }
static u32 w47_im_wslot(u64 b) { return (u32)((b * 0x9E3779B97F4A7C15ull) >> 44) & (W47_IM_WT - 1); }
static void w47_im_wrmark(u64 base, u64 bytes) {   /* (c5_wr_note, under c5_lock) a GPU-written range of the window: its 64 KB blocks get a new stamp */
    if (!g_w47_imact) return;
    u32 s = __atomic_add_fetch(&g_w47_imwc, 1, __ATOMIC_ACQ_REL);
    for (u64 b = base >> 16, e = (base + (bytes ? bytes : 1) - 1) >> 16; b <= e; b++) __atomic_store_n(&g_w47_imwt[w47_im_wslot(b)], s, __ATOMIC_RELEASE);   /* (stamps only grow: one writer at a time, c5_lock) */
}
static int w47_im_wrok(u64 base, u64 bytes, u32 wrs) {   /* 1 = no GPU-written range of the window was noted over [base, base + bytes) after stamp wrs */
    for (u64 b = base >> 16, e = (base + bytes - 1) >> 16; b <= e; b++) if (__atomic_load_n(&g_w47_imwt[w47_im_wslot(b)], __ATOMIC_ACQUIRE) > wrs) return 0;
    return 1;
}
static int w47_im_stamped(u64 lo, u64 hi, u64 s) {   /* a page of [lo, hi) harvested by a reset of the service after reset number s */
    for (u64 p = lo >> 12; p < hi >> 12; p++) if ((u64)__atomic_load_n(&g_w47_imps[p & (W47_IM_PSN - 1)], __ATOMIC_RELAXED) > s) return 1;
    return 0;
}
static int w47_im_clean(u64 lo, u64 hi, u64 arm) {   /* 1 no write since reset arm; 0 written; -1 no write watch; -2 a reset in progress (as w47_wk_clean, per page) */
#ifdef _WIN32
    u64 b = __atomic_load_n(&g_w47_wksb, __ATOMIC_SEQ_CST); if (__atomic_load_n(&g_w47_wkse, __ATOMIC_SEQ_CST) != b) return -2;
    if (g_wts_safe && b >= 0xF0000000ull) return -2;   /* n268 WTSSAFE: 32-bit stamps would wrap (written ranges would look clean) */
    void *pg[1]; u64 cnt = 1; u32 gran = 0;
    if (GetWriteWatch(0, (void *)lo, hi - lo, pg, &cnt, &gran)) return -1;
    if (cnt) return 0;
    int r = w47_im_stamped(lo, hi, arm) ? 0 : 1;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (__atomic_load_n(&g_w47_wksb, __ATOMIC_SEQ_CST) != b) return -2;
    return r;
#else
    (void)lo; (void)hi; (void)arm; return -1;
#endif
}
static u32 w47_im_cls(u64 b4) { u32 c = 0; while ((256ull << c) < b4) c++; return c; }   /* (b4 <= 16 MB: c <= 16) */
static u32 w47_im_balloc(u32 c) {   /* under g_w47_iml: a pool block (index + 1) of class c, 0 none */
    u32 h = g_w47_imfh[c];
    if (h && (u64)g_w47_imb[h - 1].last < __atomic_load_n(&g_c5_fep, __ATOMIC_ACQUIRE)) { W47ImBk *k = &g_w47_imb[h - 1]; g_w47_imfh[c] = k->next; if (!k->next) g_w47_imft[c] = 0; k->next = 0; g_w47_imfn--; w47_im_n(30, 1); return h; }
    u64 sz = 256ull << c;
    if (g_w47_imtop + sz > W47_IM_POOL || g_w47_imnb >= W47_IM_BKN) return 0;
    W47ImBk *k = &g_w47_imb[g_w47_imnb]; k->off = g_w47_imtop; k->cls = c; k->last = 0; k->next = 0; g_w47_imtop += sz; return ++g_w47_imnb;
}
static void w47_im_bfree(u32 id, u32 last) {   /* under g_w47_iml: block id is taken again once epoch 'last' is older than g_c5_fep (FIFO per class) */
    W47ImBk *k = &g_w47_imb[id - 1]; u32 c = k->cls; k->last = last; k->next = 0;
    if (g_w47_imft[c]) g_w47_imb[g_w47_imft[c] - 1].next = id; else g_w47_imfh[c] = id;
    g_w47_imft[c] = id; g_w47_imfn++;
}
static void w47_im_drop_l(W47Im *e, u32 E, int perm) {   /* under g_w47_iml: retired -> the old path; captured again after the back-off */
    if (e->bk) { w47_im_bfree(e->bk, e->last); e->bk = 0; }
    if (e->fails < 31) e->fails++;
    e->st = W47_IMS_RET; e->vep = 0; e->arm = 0; e->until = perm ? ~0u : E + (e->fails < 8 ? (1u << e->fails) : 256u);
}
static W47Im *w47_im_get_l(u64 base, u64 bytes, u32 E) {   /* under g_w47_iml: the entry of (base, bytes) (made as SEEN if new), 0 = table full */
    u32 h = (u32)(((base ^ bytes * 0x9E3779B97F4A7C15ull) * 0xC2B2AE3D27D4EB4Full) >> 40) & (W47_IM_N - 1); W47Im *fr = 0;
    for (u32 n = 0; n < W47_IM_PR; n++, h = (h + 1) & (W47_IM_N - 1)) { W47Im *e = &g_w47_imt[h];
        if (e->st == W47_IMS_FREE) { if (!fr) fr = e; break; }   /* (slots never become FREE again: the end of the chain) */
        if (e->base == base && e->bytes == bytes) return e;
        if (!fr && !e->busy && !e->q && e->touch + 600 < E) fr = e; }   /* an entry not bound for 600 flips is reused */
    if (!fr) return 0;
    if (fr->bk) w47_im_bfree(fr->bk, fr->last);
    h_memset(fr, 0, sizeof *fr); fr->base = base; fr->bytes = bytes; fr->st = W47_IMS_SEEN; fr->touch = E; fr->vep = ~0u; return fr;
}
static void w47_im_rep(u32 *rep) {   /* the record's epoch hold, as every old-path copy takes it (once per record; only with --ngf-c5-ringfix) */
    if (rep && !*rep && nm_rf_on()) { c5_lock(); nm_rf_open_l(rep); c5_unlock(); }
}
static int w47_im_bind(u64 base, u64 bytes, u32 *rep, u64 *poff, int idx) {   /* 1 = bind the pool copy at *poff; 0 = the old path (reason counted) */
    w47_im_n(0, 1);
    if (!bytes || bytes > W47_IM_MAXB) { w47_im_n(16, 1); return 0; }
    if (__atomic_load_n(&g_w47_wkfor, __ATOMIC_RELAXED)) { w47_im_n(19, 1); return 0; }
    if (!nsh_rd_ok(base, bytes)) { w47_im_n(31, 1); return 0; }   /* (the old path reports it) */
    u64 b4 = (bytes + 3) & ~3ull, lo = base & ~4095ull, hi = (base + bytes + 4095) & ~4095ull, tw = 0;
    for (;;) {
        u32 E = (u32)__atomic_load_n(&g_c5_ep, __ATOMIC_ACQUIRE);
        w47_im_lock();
        W47Im *e = w47_im_get_l(base, bytes, E);
        if (!e) { w47_im_unlock(); w47_im_n(15, 1); return 0; }
        if (e->busy) {   /* another thread captures / verifies this range right now: wait for its answer (bounded) */
            w47_im_unlock(); u64 t = plat_ticks(); if (!tw) tw = t; else if (t - tw > plat_ticks_per_sec() / 50) { w47_im_n(17, 1); return 0; }
            for (int k = 0; k < 64; k++) __builtin_ia32_pause(); continue; }
        u32 st = e->st;
        if ((st == W47_IMS_ARMED || st == W47_IMS_PEND) && e->vep == E && w47_im_wrok(base, bytes, e->wrs)) {   /* same flip: = the old path's same-flip dedupe */
            if (e->last < E + 2) e->last = E + 2; e->touch = E; *poff = e->off; w47_im_unlock(); w47_im_rep(rep);
            w47_im_n(1, 1); w47_im_n(2, 1); if (idx) w47_im_n(29, 1); return 1; }
        if (st == W47_IMS_SEEN && e->touch == E) { w47_im_unlock(); w47_im_n(7, 1); return 0; }   /* not yet seen in an earlier flip */
        if (st == W47_IMS_RET && E < e->until) { e->touch = E; w47_im_unlock(); w47_im_n(9, 1); return 0; }
        if (st == W47_IMS_PEND) {   /* captured in an earlier flip, arming not done yet (or the arming queue was full: retired) */
            e->touch = E; if (!e->q) { w47_im_drop_l(e, E, 0); w47_im_unlock(); w47_im_n(24, 1); return 0; }
            w47_im_unlock(); w47_im_n(8, 1); return 0; }
        if (st == W47_IMS_ARMED) {   /* the first binding in this flip: verify (outside every lock; others wait for the answer) */
            e->busy = 1; e->touch = E; u64 arm = e->arm, off = e->off, h0 = e->h0; u32 wrs = e->wrs, nwrs = wrs; w47_im_unlock();
            u64 t0 = plat_ticks(); int bad = 0;   /* 1 written, 2 GPU-written range, 3 no write watch, 4 reset in progress, 5 CHECK mismatch */
            if (!w47_im_wrok(base, bytes, wrs)) { u64 o_; c5_lock(); nwrs = __atomic_load_n(&g_w47_imwc, __ATOMIC_ACQUIRE); if (w47_wr_find(base, bytes, &o_)) bad = 2; c5_unlock(); w47_im_n(32, 1); }
            if (!bad) { int r = w47_im_clean(lo, hi, arm); bad = r == 1 ? 0 : r == 0 ? 1 : r == -1 ? 3 : 4; }
            if (!bad && g_w47_imk) { w47_im_n(27, 1); if (c5_hash((const u8 *)base, bytes) != h0) { w47_im_n(28, 1); bad = 5; } }
            w47_im_n(26, plat_ticks() - t0);
            if (!bad) w47_im_rep(rep);
            w47_im_lock(); e->busy = 0;
            if (!bad) { e->vep = E; e->wrs = nwrs; if (e->last < E + 2) e->last = E + 2; e->fails = 0; *poff = off; w47_im_unlock();
                w47_im_n(1, 1); w47_im_n(3, 1); w47_im_n(4, bytes); if (idx) w47_im_n(29, 1); return 1; }
            if (bad == 4) { w47_im_unlock(); w47_im_n(13, 1); return 0; }   /* (stays armed) */
            w47_im_drop_l(e, E, bad == 3); w47_im_unlock(); if (bad != 5) w47_im_n(bad == 1 ? 10 : bad == 2 ? 11 : 12, 1); return 0; }
        /* SEEN in an earlier flip, or RET after its back-off: capture */
        u32 bk = w47_im_balloc(w47_im_cls(b4));
        if (!bk) { e->touch = E; w47_im_unlock(); w47_im_n(14, 1); return 0; }
        if (e->bk) w47_im_bfree(e->bk, e->last);
        e->busy = 1; e->touch = E; e->gen++; e->bk = bk; e->off = g_w47_imb[bk - 1].off; e->last = E + 2; u64 off = e->off; w47_im_unlock();
        u64 o_; int gw; u32 wrs;
        c5_lock(); nm_rf_open_l(rep); wrs = __atomic_load_n(&g_w47_imwc, __ATOMIC_ACQUIRE); int wr = w47_wr_find(base, bytes, &o_); gw = w47_wk_gpuw_l(lo, hi - lo); c5_unlock();   /* (as the old path's first lookup) */
        u64 cap = (wr || gw) ? ~0ull : w47_wk_snap();   /* the capture number BEFORE the copy */
        if (cap == ~0ull) { w47_im_lock(); e->busy = 0;
            if (wr || gw) { w47_im_drop_l(e, E, 0); w47_im_unlock(); w47_im_n(11, 1); return 0; }
            w47_im_bfree(e->bk, e->last); e->bk = 0; e->st = W47_IMS_SEEN; w47_im_unlock(); w47_im_n(33, 1); return 0; }   /* (a reset in progress: next flip) */
        u64 h0 = g_w47_imk ? c5_hash((const u8 *)base, bytes) : 0;
        for (u64 done = 0; done < b4; ) {   /* in pieces of at most 4 MB, as c5_copy_i (this binding's copy, made once) */
            u64 n = b4 - done > (4u << 20) ? (4u << 20) : b4 - done, src = n > bytes - done ? bytes - done : n;
            nr_room_wait(n + 64);
            UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_w47_imbuf; bw.offset = off + done; bw.bytes = n;
            __atomic_add_fetch(&g_w50_bws[2], (u64)(src), __ATOMIC_RELAXED); nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, (const void *)(base + done), src);   /* (nr_emit pads to 4 bytes with zeros, as the ring copy) */
            done += n; }
        c5_cnt(C5R_BYTES, bytes);
        w47_im_lock(); e->busy = 0; e->st = W47_IMS_PEND; e->cap = cap; e->h0 = h0; e->wrs = wrs; e->vep = E; e->arm = 0;
        if (g_w47_imnq < W47_IM_Q) { e->q = 1; g_w47_imq[g_w47_imnq++] = (u32)(e - g_w47_imt); } else e->q = 0;   /* (not queued: retired at its next binding in a later flip) */
        *poff = off; w47_im_unlock();
        w47_im_n(1, 1); w47_im_n(5, 1); w47_im_n(6, bytes); if (idx) w47_im_n(29, 1); return 1;
    }
}
static u32 c5_new_id(void); static void c5_emit_rec(u32 op, const void *p, u32 n);
static void w47_im_setup(void) {   /* once, when the C5 ring is created (w47_gd_setup): the pool buffer + the STARTUP confirmation line */
    if (g_w47_imact) return;
    const char *why = !g_wts_on ? "needs --ngf-wts" : !g_ngf_only ? "needs --ngf-only (E6 would share write-tracking client 0)" : g_hw_on ? "not with the heap watch (it is a write-tracking client-0 user)"
                    : g_opt_zero_decommit ? "not with --zero-decommit (decommitted pages read zero without a write)" : g_ngf_c5_recopy ? "not with --ngf-c5-recopy (it rewrites ring offsets at submit)" : g_w47_bufchk ? "not with --ngf-bufchk" : 0;
    if (!why) { g_w47_imt = (W47Im *)calloc(W47_IM_N, sizeof(W47Im)); g_w47_imb = (W47ImBk *)calloc(W47_IM_BKN, sizeof(W47ImBk)); g_w47_imwt = (u32 *)calloc(W47_IM_WT, 4); g_w47_imq = (u32 *)calloc(W47_IM_Q, 4);
        if (!g_w47_wkst) g_w47_wkst = (u32 *)calloc(W47_WK_STN, 4);
        u32 *ps = (u32 *)calloc(W47_IM_PSN, 4);
        if (!g_w47_imt || !g_w47_imb || !g_w47_imwt || !g_w47_imq || !g_w47_wkst || !ps) why = "allocation failed";
        else { wts_lock(); g_w47_imps = ps; wts_unlock(); } }
    if (!why) { g_w47_imbuf = c5_new_id(); if (!g_w47_imbuf) why = "no resource id for the pool buffer"; }
    if (why) { say("w47 IMMUT (--ngf-c5-immut, dev EXPERIMENT): NOT ACTIVE - "); say(why); say(" -> every read-only binding / index range takes the old copy path\n"); return; }
    UdrBufferCreate pc = {g_w47_imbuf, UDR_BUF_STORAGE | UDR_BUF_UNIFORM | UDR_BUF_INDEX | UDR_BUF_TRANSFER | (g_n295_lv && g_n295_ringsys ? UDR_BUF_SYSPREF : 0), W47_IM_POOL}; c5_emit_rec(UDR_OP_BUFFER_CREATE, &pc, sizeof pc);
    wts_lock(); g_w47_wkon = 1; wts_unlock();   /* (the observer; no reset in progress when it starts) */
    g_w47_imact = 1;
    say("w47 IMMUT (--ngf-c5-immut, dev EXPERIMENT): ACTIVE - read-only UBO / SSBO bindings and index ranges bound again in a later flip get ONE copy in a ");
    say_dec((i64)(W47_IM_POOL >> 20)); say(" MB device-local pool and are bound from it without hashing or copying while the write-tracking service proves no CPU write since the copy and no GPU-written range covers them (arming once per executed frame, one GetWriteWatch per range per flip); CPU-written / GPU-written / no write watch -> old path");
    say(g_w47_imk ? "; CHECK ON (--ngf-c5-immut-check: every verified bind is hashed and compared with its copy, mismatch -> old path, no time saved)\n" : "\n");
}
/* REGRESSION GUARD D1b: no dust motes in light shafts. Cause: 61-79 MB pool copy cut at the 16 MB copy size. Fixed: n308. Check lodge_cut before changing this (guards.py). */
/* REGRESSION GUARD D1c: one-frame flash of foreign texture cards. Cause: texture read at its new pool address before the GPU copy arrived. Fixed: n337. Check lodge_cut before changing this (guards.py). */
/* REGRESSION GUARD TX1: texture upload torn by a concurrent game write. Cause: content hashed once only. Fixed: n229. Check lodge_cut before changing this (guards.py). */
static void w47_im_reset(void) {   /* the window reset (ring and C5 tables reset, recording not open): every entry and pool block forgotten */
    if (!g_w47_imact) return;
    w47_im_lock(); h_memset(g_w47_imt, 0, (u64)W47_IM_N * sizeof(W47Im)); g_w47_imnb = 0; g_w47_imtop = 0; g_w47_imfn = 0; g_w47_imnq = 0;
    h_memset(g_w47_imfh, 0, sizeof g_w47_imfh); h_memset(g_w47_imft, 0, sizeof g_w47_imft); h_memset(g_w47_imwt, 0, (u64)W47_IM_WT * 4); __atomic_store_n(&g_w47_imwc, 0, __ATOMIC_RELEASE); w47_im_unlock();
}
static void w47_im_frame(void);
static u32 g_w50_fov; static volatile u64 g_w50_fovn;   /* n229 FRESHOVL (--ngf-diag-freshovl, dev): fresh (RAM-snapshot) texture binds over NGF GPU-written ranges */
static volatile u64 g_w50_fttn;   /* n229 FRESHTOCTOU: fresh uploads whose source bytes changed between the hash and the upload */
/* n316 MOVE-FOLLOW (dev candidate, 23 Dec; evidence n314d q23u2 / q23u3). The engine moves streamed textures inside its video-memory pool with
   GPU block copies (CS 0x24f245300, same-index copy src -> dst) and binds the texture at its NEW address in the same frame; on the PS4 nothing
   ever reads the pool from the CPU. Our fresh-texture path snapshots GAME MEMORY at the bound address: between the moment the copy is RECORDED
   and the moment it is SUBMITTED (nm_ovl still 0) game memory at the new address still holds the previous occupant -> a foreign texture for
   exactly one frame (the "paper card" flash: q23u2 flip 4204 stale hash, 4205 correct hash; 6 of 6 logged moves). Rule: the content follows the
   GPU copy - while a block copy INTO [a, a+n) is recorded but not yet submitted, the bytes are read at the copy's SOURCE address (chain of at
   most 4 copies, towards older copies only). Nothing is skipped, no draw is changed, no wait is added. Game bytes + our own records only. */
typedef struct { u64 src, dst, n, fl; } N316Mv; enum { N316_N = 1024 };
static N316Mv g_n316_mv[N316_N]; static u32 g_n316_i; static const void *g_n316_cw; static u64 g_n316_rb, g_n316_rn, g_n316_wb, g_n316_wn; static volatile u64 g_n316_c[8];
static volatile u64 g_n318_c[8];   /* n318 counters (declared here: the report above the helpers prints them) */
static volatile u64 g_n428_c[2]; static volatile u64 g_n337_c[8]; static int w10_gpuw(u64 base);   /* n337 counters; the GPU-written test (defined below) */
/* REGRESSION GUARD D1c: one-frame flash of foreign texture cards in a run whose direct memory is laid out differently. Cause: the pool block-copy
   kernel was named by its address (0x24f245300); g103a had every shader 0x5E600000 higher, so no copy was recorded (0 of 15249) and the
   move-follow, the > 16 MB cap exception and the RMIR exclusion were all off. Fixed: n444 (kernel named by its code). */
/* n444 (27 Dec 2026, agent GROUND): 1 = the code at this address is the 12-dword block copy (same code hash as n324_sig type 1). The address of the
   normal layout stays accepted (--ngf-c5-probe-from 886 drops it: validation that the code test alone finds the kernel). */
static int n444_cpy(u64 code) {
    static u64 s_k[64]; static u8 s_v[64]; u32 h = (u32)((code >> 8) * 0x9E3779B1u) >> 26; u64 e = __atomic_load_n(&s_k[h], __ATOMIC_ACQUIRE); int v;
    if (e == code) v = s_v[h];
    else { v = 0; if (code && nsh_rd_ok(code, 48)) { const u32 *d = (const u32 *)code; if (d[11] == 0xBF810000u) { const u8 *c = (const u8 *)code; u64 x = 0xcbf29ce484222325ull; for (u32 i = 0; i < 48; i++) x = (x ^ c[i]) * 0x100000001b3ull; v = x == 0x9e7c4b6c7eda7041ull; } }
        s_v[h] = (u8)v; __atomic_store_n(&s_k[h], code, __ATOMIC_RELEASE);
        if (v || code == 0x24f245300ull) { static u32 s_n; if (__atomic_add_fetch(&s_n, 1, __ATOMIC_RELAXED) <= 8) { u32 nd = 0; u64 hh = 0; n324_sig(code, &nd, &hh); say("  n444 COPYKERNEL at "); say_hex(code); say(v ? " found by its code" : " NOT the expected code"); say(": "); say_dec(nd); say(" dwords, hash "); say_hex(hh); say("\n"); } } }
    return v || (code == 0x24f245300ull && g_w50_probe_from != 886);
}
/* REGRESSION GUARD D1c: one-frame flash of foreign texture cards. Cause: texture read at its new pool address before the GPU copy arrived. Fixed: n337. Check lodge_cut before changing this (guards.py). */
static void n437_cpy(const void *cw, const void *m, u32 k, u64 rn, u64 wn);   /* n437 (below) */
static void n316_copy_bind(const void *cw, u64 base, u64 n, int wr) {   /* the two buffer bindings of one block-copy dispatch, at record time */
    N316Mv lm = {0, 0, 0, 0}; u32 lk = 0;
    c5_lock();
    if (g_n316_cw != cw) { g_n316_cw = cw; g_n316_rb = g_n316_rn = g_n316_wb = g_n316_wn = 0; }
    if (wr) { g_n316_wb = base; g_n316_wn = n; } else { g_n316_rb = base; g_n316_rn = n; }
    if (g_n316_rb && g_n316_wb) { N316Mv *m = &g_n316_mv[g_n316_i++ & (N316_N - 1)]; m->src = g_n316_rb; m->dst = g_n316_wb; m->n = g_n316_rn < g_n316_wn ? g_n316_rn : g_n316_wn; m->fl = g_ngf_flips; g_n316_cw = 0; g_n316_c[0]++; lm = *m; lk = g_n316_i - 1; }
    c5_unlock();
    n437_cpy(cw, &lm, lk, g_n316_rn, g_n316_wn);
}
static u64 n316_src(u64 a, u64 n, u32 *hops, int gate) {   /* the address whose game memory holds what the recorded, not yet submitted copies will put at [a, a+n); a itself when none */
    u32 lim = ~0u; *hops = 0;
    for (int h = 0; h < 4; h++) { u64 na = 0, fl = g_ngf_flips; u32 at = 0; int part = 0;
        c5_lock(); u32 top = g_n316_i; if (lim == ~0u) lim = top;
        for (u32 k = lim; k-- > 0 && top - k <= N316_N; ) { const N316Mv *m = &g_n316_mv[k & (N316_N - 1)];
            if (!m->n) continue; if (fl - m->fl > 2) break;   /* older copies have been submitted long ago */
            if (a >= m->dst && a + n <= m->dst + m->n) { na = m->src + (a - m->dst); at = k; break; }
            if (a < m->dst + m->n && m->dst < a + n) part = 1; }
        c5_unlock();
        if (!na) { if (part && gate) { u64 q_ = __atomic_add_fetch(&g_n316_c[4], 1, __ATOMIC_RELAXED); if (q_ <= 8) { say("  n318 partial overlap (not followed): texture at "); say_hex(a); say(" bytes "); say_dec((i64)n); say(" flip "); say_dec((i64)fl); say("\n"); } } break; }
        if (gate && nm_ovl(a, n)) { __atomic_add_fetch(&g_n316_c[2], 1, __ATOMIC_RELAXED); break; }   /* submitted: game memory at a is (being made) current again */
        if (!mem_ok(na, n)) { __atomic_add_fetch(&g_n316_c[3], 1, __ATOMIC_RELAXED); break; }
        a = na; lim = at; (*hops)++; }
    return a;
}
/* n226 LATECAP state (w50_lc_exec below) */
static u32 g_w50_lc, g_w50_lcser = 1, *g_w50_lcs; static volatile u64 g_w50_lkn[8];   /* 0 batches, 1 spans queried, 2 dirty pages, 3 pages copied again, 4 batches with copies, 5 dirty pages not VALID, 6 query failures, 7 bytes */
/* audit w7 LATECHK (--ngf-c5-latechk 1|2, dev, OFF; --ngf-c5-latechk-kb K: only ranges <= K KB, 0 = all). Read-only buffer bindings and
   index data are copied from game memory at the DRAW CALL (record time: TCHUNK / bulk / IMMUT pool / CONTAIN / volatile RMIR spans).
   The PS4 GPU reads them when the draw EXECUTES - after the game's submit and after any waitOnAddress on a CPU-written label (S4 gates
   execution on those, but the copies were already taken). Here the record keeps a hash of the bytes it bound (taken at the end of the
   draw call); right before the batch executes (after the S4 gate, where LATECAP runs) the game memory is hashed again:
   1 = count the bindings / index ranges whose memory changed after the draw call; 2 = also copy them again from RAM into a fresh
   circular slice (c5_circ_take, the R6 copy rule: reclaimed only after the frame that executes them completed) and point the
   binding / index data at it. A binding re-pointed at submission (span / RMIR / R6 / CEFILL: id or offset differs from the
   record) is left alone. Same-flip dedupe staleness (a range rewritten between two draw calls of one flip) is NOT covered: that
   stays with --ngf-c5-sfverify. Native: game memory + NGF's own ring only. */
static u32 g_w7_lc, g_w7_lckb; static u64 *g_w7_bh, *g_w7_bo; static u32 *g_w7_bid; static u64 *g_w7_ih, *g_w7_io; static u32 *g_w7_iw;
static volatile u64 g_w7_lcn[12];   /* [0] bindings checked [1] changed [2] changed bytes [3] re-copied [4] no ring (kept) [5] re-pointed at submission (skipped) [6] index ranges checked [7] index changed [8] index re-copied [9] batches with a change [10] records with a change [11] unreadable now */
static int w7_lc_alloc(void) {   /* once (c5 window setup / first use) */
    if (g_w7_bh) return 1;
    g_w7_bo = (u64 *)calloc(C5_B_N, 8); g_w7_bid = (u32 *)calloc(C5_B_N, 4); g_w7_ih = (u64 *)calloc(C5_X_N, 8); g_w7_io = (u64 *)calloc(C5_X_N, 8); g_w7_iw = (u32 *)calloc(C5_X_N, 4);
    u64 *bh = (u64 *)calloc(C5_B_N, 8);
    if (!bh || !g_w7_bo || !g_w7_bid || !g_w7_ih || !g_w7_io || !g_w7_iw) { g_w7_lc = 0; say("  audit w7 LATECHK: no memory - option OFF\n"); return 0; }
    __atomic_store_n(&g_w7_bh, bh, __ATOMIC_RELEASE); return 1;
}
static int w7_lc_sz(u64 n) { return n && n != 0xFFFFFFFFull && (!g_w7_lckb || n <= ((u64)g_w7_lckb << 10)); }
static int w7_lc_qx(u64 a);   /* (below c5_qx_take: NGF's own index arena, never game memory) */
static void w7_lc_hash(const NgfC5W *cw, const NgfX *X, u64 *h, u64 *ih) {   /* record time, outside every lock: hash of the bytes each read-only binding / the index data took */
    *ih = 0; for (u32 j = 0; j < cw->nb; j++) { u64 s_ = cw->src[j]; u32 n_ = cw->srcn[j]; h[j] = (s_ && w7_lc_sz(n_) && nsh_rd_ok(s_, n_)) ? (c5_hash((const u8 *)s_, n_) | 1) : 0; }
    if (X && X->ibase && w7_lc_sz(X->ibytes) && !w7_lc_qx(X->ibase) && nsh_rd_ok(X->ibase, X->ibytes)) *ih = c5_hash((const u8 *)X->ibase, X->ibytes) | 1;
}
static void w7_lc_put_l(const NgfC5W *cw, const u64 *h, u32 bs, u32 xs, const NgfX *X, u64 ih) {   /* under c5_lock, at the record's commit */
    for (u32 j = 0; j < cw->nb; j++) { g_w7_bh[bs + j] = h[j]; g_w7_bo[bs + j] = cw->b[j].offset; g_w7_bid[bs + j] = (u32)cw->b[j].id; }
    g_w7_ih[xs] = ih; g_w7_io[xs] = X->ioff; g_w7_iw[xs] = X->w47ib;
}
static u64 w7_lc_copy(u64 src, u64 n) {   /* RAM -> a fresh circular slice (emitted now, IR order before the batch's barrier); ~0 = no room */
    u64 b4 = (n + 3) & ~3ull, off = c5_circ_take(b4); if (off == ~0ull) return off;
    for (u64 done = 0; done < b4; ) { u64 m = b4 - done > (4u << 20) ? (4u << 20) : b4 - done, sn = m > n - done ? n - done : m;
        nr_room_wait(m + 64); UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = off + done; bw.bytes = m;
        nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, (const void *)(src + done), sn); done += m; }
    c5_cnt(C5R_BYTES, n); return off;
}
enum { W7_DN = 4096 };
static void w7_lc_exec(u32 k0, u32 n) {   /* c5_execute_b, before the batch's first barrier (after the S4 gate and LATECAP) */
    if (!g_w7_lc || !__atomic_load_n(&g_w7_bh, __ATOMIC_ACQUIRE) || k0 >= n) return;
    static u64 dk[W7_DN], dn[W7_DN], dh[W7_DN], dv[W7_DN]; static u32 dg[W7_DN], gen; gen++; if (!gen) { h_memset(dg, 0, sizeof dg); gen = 1; }   /* this batch's re-copies, by (address, bytes, hash) */
    int any = 0;
    for (u32 k = k0; k < n; k++) { u32 xs = g_c5_ord[k] - 1; NgfX *X = &g_c5_x[xs]; int rc = 0;
        if (X->nmd || (u64)X->ep < g_c5_fep) continue;
        for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j; u64 h0 = g_w7_bh[i]; if (!h0) continue;
            UdrBinding *b = &g_c5_b[i]; u64 s_ = g_c5_bsrc[i]; u32 n_ = g_c5_bsrn[i];
            if (!s_ || !w7_lc_sz(n_) || b->offset != g_w7_bo[i] || (u32)b->id != g_w7_bid[i]) { g_w7_lcn[5]++; continue; }
            g_w7_lcn[0]++;
            if (!nsh_rd_ok(s_, n_)) { g_w7_lcn[11]++; continue; }
            u64 h = c5_hash((const u8 *)s_, n_) | 1; if (h == h0) continue;
            g_w7_lcn[1]++; g_w7_lcn[2] += n_; rc = 1;
            if (g_w7_lc < 2) continue;
            u32 q = (u32)(((s_ ^ (u64)n_ * 0x9E3779B97F4A7C15ull ^ h) * 0xC2B2AE3D27D4EB4Full) >> 52) & (W7_DN - 1); u64 off;
            if (dg[q] == gen && dk[q] == s_ && dn[q] == n_ && dh[q] == h) off = dv[q];
            else { off = w7_lc_copy(s_, n_); if (off != ~0ull) { dg[q] = gen; dk[q] = s_; dn[q] = n_; dh[q] = h; dv[q] = off; } }
            if (off == ~0ull) { g_w7_lcn[4]++; continue; }
            b->id = g_c5_ring; b->offset = off; g_w7_bo[i] = off; g_w7_bid[i] = (u32)g_c5_ring; g_w7_bh[i] = h; g_w7_lcn[3]++; }
        if (X->kind <= 2 && g_w7_ih[xs] && X->ibase && X->ioff == g_w7_io[xs] && X->w47ib == g_w7_iw[xs]) { g_w7_lcn[6]++;
            if (nsh_rd_ok(X->ibase, X->ibytes)) { u64 h = c5_hash((const u8 *)X->ibase, X->ibytes) | 1;
                if (h != g_w7_ih[xs]) { g_w7_lcn[7]++; rc = 1;
                    if (g_w7_lc >= 2) { u64 off = w7_lc_copy(X->ibase, X->ibytes);
                        if (off == ~0ull) g_w7_lcn[4]++; else { X->ioff = off; X->w47ib = 0; g_w7_io[xs] = off; g_w7_iw[xs] = 0; g_w7_ih[xs] = h; g_w7_lcn[8]++; } } } } }
        if (rc) { g_w7_lcn[10]++; any = 1; } }
    if (any) g_w7_lcn[9]++;
}
static void w7_lc_report(void) {
    if (!g_w7_lc && !g_w7_bh) return;
    say("  audit w7 LATECHK (--ngf-c5-latechk "); say_dec((i64)g_w7_lc); say(", ranges <= "); if (g_w7_lckb) { say_dec((i64)g_w7_lckb); say(" KB"); } else say("any size");
    say("): read-only bindings checked at execution "); say_dec((i64)g_w7_lcn[0]); say(", memory CHANGED after the draw call "); say_dec((i64)g_w7_lcn[1]); say(" ("); say_dec((i64)(g_w7_lcn[2] >> 10)); say(" KB), copied again "); say_dec((i64)g_w7_lcn[3]);
    say("; index ranges checked "); say_dec((i64)g_w7_lcn[6]); say(", CHANGED "); say_dec((i64)g_w7_lcn[7]); say(", copied again "); say_dec((i64)g_w7_lcn[8]);
    say("; records with a change "); say_dec((i64)g_w7_lcn[10]); say(" in batches "); say_dec((i64)g_w7_lcn[9]); say("; no ring (old copy kept) "); say_dec((i64)g_w7_lcn[4]); say(", re-pointed at submission (skipped) "); say_dec((i64)g_w7_lcn[5]); say(", unreadable now "); say_dec((i64)g_w7_lcn[11]); say("\n");
}
static u32 g_w50_imat; static void *g_w50_imev; static volatile u64 g_w50_imatn[3];   /* n205 IMAT: [0] kicks [1] passes [2] kicks while a pass ran */
static volatile u32 g_w50_imbusy;
static u32 __stdcall w50_imat_thr(void *arg) { (void)arg; for (;;) { WaitForSingleObject(g_w50_imev, 0xFFFFFFFFu); __atomic_store_n(&g_w50_imbusy, 1, __ATOMIC_RELEASE); w47_im_frame(); g_w50_imatn[1]++; __atomic_store_n(&g_w50_imbusy, 0, __ATOMIC_RELEASE); } return 0; }
static void w50_imat_kick(void) {   /* flip thread: wake the arming thread (an auto-reset event: kicks during a pass make one more pass) */
    if (!g_w50_imev) { g_w50_imev = CreateEventA(0, 0, 0, 0); if (!g_w50_imev || !CreateThread(0, 1u << 20, (void *)w50_imat_thr, 0, 0, 0)) { g_w50_imat = 0; w47_im_frame(); return; } }
    g_w50_imatn[0]++; if (__atomic_load_n(&g_w50_imbusy, __ATOMIC_ACQUIRE)) g_w50_imatn[2]++; SetEvent(g_w50_imev);
}
/* REGRESSION GUARD D1c: one-frame flash of foreign texture cards. Cause: texture read at its new pool address before the GPU copy arrived. Fixed: n337. Check lodge_cut before changing this (guards.py). */
/* REGRESSION GUARD D10: RS / button prompts flicker. Cause: read bound to another image at the same address. Fixed: n319. Check ep6 before changing this (guards.py). */
/* REGRESSION GUARD TX1: texture upload torn by a concurrent game write. Cause: content hashed once only. Fixed: n229. Check lodge_cut before changing this (guards.py). */
static void w47_im_frame(void) {   /* flip thread, once per executed frame: arming queries for the ranges captured since, then the periodic line */
    if (!g_w47_imact) return;
    static u32 sl[W47_IM_AQ], sg[W47_IM_AQ], sr[W47_IM_AQ]; static u64 sb[W47_IM_AQ], sn[W47_IM_AQ], sc[W47_IM_AQ], ok[W47_IM_AQ]; static void *pg[4096];
    u64 t0 = plat_ticks(); u32 E = (u32)__atomic_load_n(&g_c5_ep, __ATOMIC_ACQUIRE);
    w47_im_lock(); u32 n = g_w47_imnq < W47_IM_AQ ? g_w47_imnq : W47_IM_AQ;
    for (u32 i = 0; i < n; i++) { const W47Im *e = &g_w47_imt[g_w47_imq[i]]; sl[i] = g_w47_imq[i]; sg[i] = e->gen; sb[i] = e->base; sn[i] = e->bytes; sc[i] = e->cap; }
    for (u32 i = n; i < g_w47_imnq; i++) g_w47_imq[i - n] = g_w47_imq[i]; g_w47_imnq -= n;
    w47_im_unlock();
    c5_lock(); for (u32 i = 0; i < n; i++) { u64 lo = sb[i] & ~4095ull, hi = (sb[i] + sn[i] + 4095) & ~4095ull; sr[i] = w47_wk_gpuw_l(lo, hi - lo) ? 2 : 0; } c5_unlock();   /* GPU-written memory (ngf_mem) */
    for (u32 i = 0; i < n; i++) { ok[i] = 0;
        if (sr[i]) continue;
        if (g_w47_wkfor) { sr[i] = 4; continue; }
        u64 lo = sb[i] & ~4095ull, hi = (sb[i] + sn[i] + 4095) & ~4095ull; i64 r, d = 0; int nw = 0;
        w47_im_n(20, 1);
        wts_lock(); g_w47_wkself = 1;
        do { r = wts_reset_locked(0, (void *)lo, hi - lo, pg, 4096); if (r < 0) { nw = 1; break; } d += r; } while (r == 4096);
        g_w47_wkself = 0; u64 s = g_w47_wkse; wts_unlock();
        if (nw) { sr[i] = 3; continue; }
        if (d || w47_im_stamped(lo, hi, sc[i])) { sr[i] = 1; continue; }
        ok[i] = s; }
    w47_im_lock();
    for (u32 i = 0; i < n; i++) { W47Im *e = &g_w47_imt[sl[i]]; if (e->gen != sg[i] || e->st != W47_IMS_PEND || !e->q) continue;
        e->q = 0;
        if (ok[i]) { e->st = W47_IMS_ARMED; e->arm = ok[i]; w47_im_n(21, 1); }
        else { w47_im_drop_l(e, E, sr[i] == 3); w47_im_n(sr[i] == 1 ? 22 : sr[i] == 3 ? 23 : sr[i] == 2 ? 11 : 19, 1); } }
    static u32 cur_;   /* aging: 4096 slots per frame; a range not bound for 300 flips gives its pool block back (key kept as seen: a later binding captures again) */
    for (u32 k = 0; k < 4096; k++, cur_ = (cur_ + 1) & (W47_IM_N - 1)) { W47Im *e = &g_w47_imt[cur_];
        if (!e->bk || e->busy || e->q || e->touch + 300 >= E) continue;
        w47_im_bfree(e->bk, e->last); e->bk = 0; e->st = W47_IMS_SEEN; e->vep = ~0u; e->arm = 0; w47_im_n(34, 1); }
    w47_im_unlock();
    w47_im_n(25, plat_ticks() - t0);
    static u64 nf_; if (++nf_ % 250) return;
    const volatile u64 *c = g_w47_imcn; u64 tu = plat_ticks_per_sec() / 1000000; if (!tu) tu = 1;
    say("  w47 IMMUT: pool binds "); say_dec((i64)c[1]); say(" = "); say_dec(c[0] ? (i64)(c[1] * 1000 / c[0]) : 0); say(" per mille of eligible read-only bindings / index ranges ("); say_dec((i64)c[0]);
    say("), of them index ranges "); say_dec((i64)c[29]); say("; verified first binds "); say_dec((i64)c[3]); say(" ("); say_dec((i64)(c[4] >> 20)); say(" MB neither hashed nor copied), same-flip reuses "); say_dec((i64)c[2]);
    say(", captures "); say_dec((i64)c[5]); say(" ("); say_dec((i64)(c[6] >> 20)); say(" MB)");
    say("; old path: first seen "); say_dec((i64)c[7]); say(", not yet armed "); say_dec((i64)c[8]); say(", retired / back-off "); say_dec((i64)c[9]); say(", written since arming "); say_dec((i64)c[10]);
    say(", GPU-written "); say_dec((i64)c[11]); say(", no write watch "); say_dec((i64)c[12]); say(", reset in progress "); say_dec((i64)(c[13] + c[33])); say(", pool full "); say_dec((i64)c[14]);
    say(", table full "); say_dec((i64)c[15]); say(", size "); say_dec((i64)c[16]); say(", unreadable "); say_dec((i64)c[31]); say(", wait timeout "); say_dec((i64)c[17]); say(", another client-0 user "); say_dec((i64)c[19]);
    say("; arming queries "); say_dec((i64)c[20]); say(" (armed "); say_dec((i64)c[21]); say(", written "); say_dec((i64)c[22]); say(", no write watch "); say_dec((i64)c[23]); say(", queue full "); say_dec((i64)c[24]);
    say("), arming "); say_dec((i64)(c[25] / tu)); say(" us, verify "); say_dec((i64)(c[26] / tu)); say(" us, GPU-range lookups "); say_dec((i64)c[32]);
    say("; pool "); say_dec((i64)(g_w47_imtop >> 20)); say(" of "); say_dec((i64)(W47_IM_POOL >> 20)); say(" MB carved, blocks "); say_dec((i64)g_w47_imnb); say(" (free "); say_dec((i64)g_w47_imfn); say(", reused "); say_dec((i64)c[30]); say(", aged out "); say_dec((i64)c[34]); say(")");
    if (g_w47_imk) { say("; CHECK (--ngf-c5-immut-check): compared "); say_dec((i64)c[27]); say(", MISMATCHES "); say_dec((i64)c[28]); say(" (must be 0)"); }
    say(" (flips "); say_dec((i64)nf_); say(", run totals)\n");
    if (g_w50_fov) { say("  n229 FRESHOVL: fresh texture binds over GPU-written memory "); say_dec((i64)g_w50_fovn); say("\n"); }
    say("  n319 LAST-WRITER IDENTITY: sampled reads switched to the alias written last "); say_dec((i64)g_n319_c[0]); say(", last-written alias did not fit the read "); say_dec((i64)g_n319_c[1]); say(", targets larger than the registry image given their own alias "); say_dec((i64)g_n319_c[2]); say(", reads checked at execution without a record-time alias "); say_dec((i64)g_n319_c[3]); say("\n");
    say("  n318 MOVE-FOLLOW v2: images moved with their copy "); say_dec((i64)g_n318_c[0]); say(", binds answered from a pin "); say_dec((i64)g_n318_c[2]); say(", pins ended: copy landed "); say_dec((i64)g_n318_c[3]); say(", after 8 flips without landing "); say_dec((i64)g_n318_c[4]); say(", image gone "); say_dec((i64)g_n318_c[5]); say("\n");
    say("  n428 COPY FOLLOWED ONCE"); say(g_ngf_c5_probeps == 0x880 ? " (OFF, 0x880: counted only)" : ""); say(": lookups that found a copy already followed "); say_dec((i64)g_n428_c[0]); say(", of them with an older image left at the old address (bound for 8 flips before n428) "); say_dec((i64)g_n428_c[1]); say("\n");
    say("  n337 MOVE-FOLLOW v3: steps back "); say_dec((i64)g_n337_c[0]); say(", image moved at step 1 "); say_dec((i64)g_n337_c[1]); say(", at a later step "); say_dec((i64)g_n337_c[2]); say(", already landed "); say_dec((i64)g_n337_c[3]); say(", bytes read one copy back (CPU memory) "); say_dec((i64)g_n337_c[4]);
    say(", NOT read: chain longer than one copy "); say_dec((i64)g_n337_c[5]); say(", source GPU-written or write pending "); say_dec((i64)g_n337_c[6]); say(", old key without a usable image "); say_dec((i64)g_n337_c[7]); say("\n");
    say("  n316 MOVE-FOLLOW: block copies recorded "); say_dec((i64)g_n316_c[0]); say(", hops followed (fresh reads redirected to the copy source) "); say_dec((i64)g_n316_c[1]); say(", new fresh contents created from a redirected read "); say_dec((i64)g_n316_c[5]); say(", copy already submitted (no redirect) "); say_dec((i64)g_n316_c[2]); say(", source unreadable "); say_dec((i64)g_n316_c[3]); say(", partial overlap (no redirect) "); say_dec((i64)g_n316_c[4]); say("\n");
    say("  n229 FRESHTOCTOU: fresh texture uploads whose bytes changed between the key hash and the upload (stored without a key) "); say_dec((i64)g_w50_fttn); say("\n");
    w7_lc_report();   /* audit w7 LATECHK */
    if (g_w50_lc) { say("  n226 LATECAP: batches "); say_dec((i64)g_w50_lkn[0]); say(" (with late copies "); say_dec((i64)g_w50_lkn[4]); say("), spans queried "); say_dec((i64)g_w50_lkn[1]); say(", written pages "); say_dec((i64)g_w50_lkn[2]); say(" (VALID -> copied again "); say_dec((i64)g_w50_lkn[3]); say(", not VALID "); say_dec((i64)g_w50_lkn[5]); say("), query failures "); say_dec((i64)g_w50_lkn[6]); say(", MB "); say_dec((i64)(g_w50_lkn[7] >> 20)); say("\n"); }
    if (g_w50_imat) { say("  n205 IMAT arming thread: kicks "); say_dec((i64)g_w50_imatn[0]); say(", passes "); say_dec((i64)g_w50_imatn[1]); say(", kicks during a pass "); say_dec((i64)g_w50_imatn[2]); say("\n"); }
}
/* w47 CWPOOL (--ngf-c5-cwpool, dev EXPERIMENT, default OFF). nsh_dc_draw took a fresh calloc'd NgfC5W (~12 KB, every byte zeroed) per
   draw and freed it after c5_end. With the option each game thread keeps up to W47_CW_K blocks; a block is taken at the draw's start and
   returned at its end, inside ONE call of our own code (no game code, so no fiber switch, runs in between: the block is owned by that
   draw alone; a take and a return use the slot of the thread that runs them). Exactness: c5_cw_free's releases run unchanged first;
   then only what a draw may have written is zeroed. Every writer of the per-binding arrays writes at index cw->nb (then nb++, or the
   draw is marked bad and nb stays), so entries [0, nb] are the only dirty ones; the header and the tail fields are zeroed whole. b[] is
   not zeroed: every reader reads b[0, nb) and every writer assigns b[nb] whole before nb++, so no b[] byte is read before written.
   --ngf-cefill keys its pending notes by the block address: with it the pool is off (calloc as before, counted). */
enum { W47_CW_T = 256, W47_CW_K = 2 };
static volatile u32 g_w47_cwtid[W47_CW_T]; static NgfC5W *g_w47_cwblk[W47_CW_T][W47_CW_K]; static u32 g_w47_cwn[W47_CW_T];   /* [slot]: owner thread id, its free blocks (owner thread only) */
static int w47_cw_slot(void) {   /* this thread's slot (claimed on first use), -1 none */
    u32 tid; __asm__ volatile("movl %%gs:0x48, %0" : "=r"(tid));   /* TEB ClientId.UniqueThread (x64), as nsh_tl */
    u32 h = (tid * 2654435761u) >> 24;
    for (u32 n = 0; n < W47_CW_T; n++, h = (h + 1) & (W47_CW_T - 1)) {
        u32 v = __atomic_load_n(&g_w47_cwtid[h], __ATOMIC_ACQUIRE);
        if (v == tid) return (int)h;
        if (!v) { u32 z = 0; if (__atomic_compare_exchange_n(&g_w47_cwtid[h], &z, tid, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) || z == tid) return (int)h; }
    }
    return -1;
}
static void w47_cw_cfdrop(NgfC5W *cw);   /* hi4: defined after ngf_cefill.c (ngf_rtrb.c) */
static NgfC5W *w47_cw_get(void) {
    int h = w47_cw_slot();
    if (h >= 0 && g_w47_cwn[h]) { __atomic_add_fetch(&g_w47_cwc[0], 1, __ATOMIC_RELAXED); return g_w47_cwblk[h][--g_w47_cwn[h]]; }
    __atomic_add_fetch(&g_w47_cwc[h < 0 ? 3 : 1], 1, __ATOMIC_RELAXED); return (NgfC5W *)calloc(1, sizeof(NgfC5W));
}
static void w47_cw_put(NgfC5W *cw) {   /* c5_cw_free with the block kept for this thread's next draw */
    if (!cw) return;
    if (cw->rep) { c5_lock(); nm_rf_close_l(&cw->rep, 0); c5_unlock(); }   /* (c5_cw_free's releases, unchanged) */
    if (cw->ncpb && !cw->cpdone) { c5_lock(); for (u32 i = 0; i < cw->ncpb; i++) if (g_nm_norph < NM_ORPH_N) { g_nm_orph0[g_nm_norph] = cw->cpb0[i]; g_nm_orphn[g_nm_norph] = cw->cpbn[i]; g_nm_norph++; } c5_unlock(); nm_cnt(NM_ORPH, cw->ncpb); }
    w47_cw_cfdrop(cw);
    int h = w47_cw_slot();
    if (h < 0 || g_w47_cwn[h] >= W47_CW_K) { __atomic_add_fetch(&g_w47_cwc[5], 1, __ATOMIC_RELAXED); free(cw); return; }
    u64 k = cw->nb < C5_LB ? cw->nb + 1 : C5_LB, ho = __builtin_offsetof(NgfC5W, alt), to = __builtin_offsetof(NgfC5W, ncpb);
    h_memset(cw, 0, ho); h_memset((u8 *)cw + to, 0, sizeof(NgfC5W) - to);
    h_memset(cw->alt, 0, k * sizeof cw->alt[0]); h_memset(cw->bb, 0, k * sizeof cw->bb[0]); h_memset(cw->src, 0, k * sizeof cw->src[0]); h_memset(cw->srcn, 0, k * sizeof cw->srcn[0]);
    h_memset(cw->sn, 0, k * sizeof cw->sn[0]); h_memset(cw->bz, 0, k * sizeof cw->bz[0]); h_memset(cw->na, 0, k * sizeof cw->na[0]); h_memset(cw->nl, 0, k * sizeof cw->nl[0]);
    __atomic_add_fetch(&g_w47_cwc[6], ho + (sizeof(NgfC5W) - to) + k * 42, __ATOMIC_RELAXED);   /* (42 = the zeroed bytes of one binding entry) */
    g_w47_cwblk[h][g_w47_cwn[h]++] = cw; __atomic_add_fetch(&g_w47_cwc[4], 1, __ATOMIC_RELAXED);
}
static u32 c5_diag_l(const C5Dg *d) { u32 i = 0;   /* c5_diag under a c5_lock the caller holds (w47 CWPOOL: the record commit's) */
    if (g_c5_dg && (!g_ngf_c5_recyc || !g_c5_xgen)) { if (g_c5_ndg < C5_X_N) { g_c5_dg[g_c5_ndg] = *d; i = ++g_c5_ndg; } }
    else if (g_c5_dg && g_c5_dseq - g_c5_dfl < C5_X_N) { u32 s = g_c5_dseq++ & (C5_X_N - 1); g_c5_dg[s] = *d; i = s + 1; if (g_c5_ndg < C5_X_N) g_c5_ndg++; }
    return i; }
static void w47_cw_setup(void) {   /* nr_vk_start: the STARTUP confirmation line */
    say("w47 CWPOOL (--ngf-c5-cwpool, dev EXPERIMENT): ACTIVE - C5 draw working blocks (NgfC5W, "); say_dec((i64)sizeof(NgfC5W)); say(" bytes) from a per-thread pool (up to ");
    say_dec((i64)W47_CW_K); say(" per game thread, only the written part zeroed) instead of calloc + free per draw");
    say(g_ngf_cefill ? " [--ngf-cefill on: a returned block's pending CEFILL notes are dropped (counted)]" : ""); say("; the diag slot taken inside the record commit lock (one c5_lock less per recorded draw)");
    say("; the IR room check before each C5 ring copy read without the IR writer lock (locked wait only when the stream looks full)\n");
}
#if NGF_PROF
static void w47_dp_line(void) {   /* w47 P61 (profile builds only): per-flip means over the last 250 flips (gameplay window split) */
    static u64 last[32], fl0, n_; if (++n_ % 250) return;
    u64 cur[32]; for (int i = 0; i < 32; i++) cur[i] = __atomic_load_n(&g_w47_dp[i], __ATOMIC_RELAXED);
    u64 f = n_ - fl0; fl0 = n_; u64 d[32]; for (int i = 0; i < 32; i++) { d[i] = cur[i] - last[i]; last[i] = cur[i]; }
    #define W47US(c) say_dec((i64)((c) * 1000000ull / g_ngf_cps / f))
    say("  w47 P61 window (us / flip, flips "); say_dec((i64)(n_ - f)); say("-"); say_dec((i64)n_); say("): shader path "); W47US(d[0]);
    say(", draws "); say_dec((i64)(d[2] / f)); say(", c5_bind "); W47US(d[4]); say(", c5_end "); W47US(d[5]); say(", C5 copies (c5_copy_i) "); W47US(d[7]);
    say(" [copy-path c5_lock wait "); W47US(d[8]); say(", locked: GPU-written scan "); W47US(d[16]); say(" ("); say_dec((i64)(d[18] / f)); say(" entries), dedupe + ring "); W47US(d[17]); say(", emit loop "); W47US(d[9]); say(", copies "); say_dec((i64)(d[15] / f)); say(", MB "); say_dec((i64)(d[10] / f >> 20));
    say("]; IR writer lock: wait "); W47US(d[11]); say(", held (reserve + copy-in) "); W47US(d[12]); say(", MB in "); say_dec((i64)(d[13] / f >> 20)); say(", emits "); say_dec((i64)(d[14] / f));
    say("; record + tags "); W47US(d[1]);
    say(" | w50 P70: bind image lookups "); W47US(d[21]); say(", fresh path "); W47US(d[22]); say("; end: bias + diag + pipe "); W47US(d[23]); say(", targets / depth "); W47US(d[24]); say(", index data "); W47US(d[25]); say(", state + commit "); W47US(d[26]);
    { static u64 pn0, pu0; u64 pn = __atomic_load_n(&g_c5_pw_n, __ATOMIC_RELAXED), pu = __atomic_load_n(&g_c5_pw_us, __ATOMIC_RELAXED);
      say(" | pipewait chain "); W47US(d[27]); say(" (waits "); say_dec((i64)(pn - pn0)); say(", ms "); say_dec((i64)((pu - pu0) / 1000)); say(" in the window)"); pn0 = pn; pu0 = pu; }
    say(", depth part of targets "); W47US(d[28]); say("\n");
    say("  w50 P71 c5_lock (us / flip): takes "); say_dec((i64)(d[30] / f)); say(", wait "); W47US(d[29]); say(", held "); W47US(d[31]); say(" | top callers by held+wait (exe offset: takes / held us / wait us per flip):");
    { u64 ib = (u64)GetModuleHandleA(0); c5_lock(); static u32 top[16]; u32 nt = 0;
      for (u32 k = 0; k < 16; k++) { u32 b = ~0u; u64 bv = 0; for (u32 i = 0; i < W50_LKP_N; i++) { if (!g_w50_lkp[i].ra) continue; int used = 0; for (u32 q = 0; q < nt; q++) if (top[q] == i) used = 1; if (used) continue; u64 v = g_w50_lkp[i].hold + g_w50_lkp[i].wait; if (v > bv) { bv = v; b = i; } } if (b == ~0u) break; top[nt++] = b; }
      for (u32 q = 0; q < nt; q++) { char t[20]; say(" | 0x"); nsh_hex16(t, g_w50_lkp[top[q]].ra - ib); say(t + 8); say(": "); say_dec((i64)(g_w50_lkp[top[q]].n / f)); say(" / "); W47US(g_w50_lkp[top[q]].hold); say(" / "); W47US(g_w50_lkp[top[q]].wait); }
      for (u32 i = 0; i < W50_LKP_N; i++) { g_w50_lkp[i].hold = g_w50_lkp[i].wait = g_w50_lkp[i].n = 0; }
      c5_unlock(); }
    say("\n");
    #undef W47US
}
#endif
static void w47_cw_line(void) {   /* periodic (submit thread, after a frame's execution; one line per 25 flips): since the last line, per flip; then run totals */
    if (!g_w47_cw) return;
    static u64 lc[10], lf; static u32 started; u64 f = g_c5_ep, d[10], fl = f > lf ? f - lf : 1;
    if (!started) { started = 1; lf = f; for (u32 k = 0; k < 10; k++) lc[k] = g_w47_cwc[k]; return; }
    if (f - lf < 25) return; for (u32 k = 0; k < 10; k++) { d[k] = g_w47_cwc[k] - lc[k]; lc[k] = g_w47_cwc[k]; } lf = f;
    u64 tk = d[0] + d[1] + d[2] + d[3], tt = g_w47_cwc[0] + g_w47_cwc[1] + g_w47_cwc[2] + g_w47_cwc[3], rw = d[8] + d[9];
    say("  w47 CWPOOL: flips to "); say_dec((i64)f); say(", per flip: blocks pooled "); say_dec((i64)(d[0] / fl)); say(" = "); say_dec(tk ? (i64)(d[0] * 1000 / tk) : 0); say(" per mille of draw blocks; calloc fallbacks: pool empty ");
    say_dec((i64)(d[1] / fl)); say(", CEFILL notes dropped "); say_dec((i64)(d[2] / fl)); say(", no thread slot "); say_dec((i64)(d[3] / fl)); say("; returned "); say_dec((i64)(d[4] / fl)); say(", freed "); say_dec((i64)(d[5] / fl));
    say("; zeroed per returned block avg "); say_dec(d[4] ? (i64)(d[6] / d[4]) : 0); say(" of "); say_dec((i64)sizeof(NgfC5W)); say(" bytes");
    say(" | c5_lock takes avoided "); say_dec((i64)(d[7] / fl)); say(" | IR writer lock takes avoided "); say_dec((i64)(d[8] / fl)); say(" = "); say_dec(rw ? (i64)(d[8] * 1000 / rw) : 0); say(" per mille of ring-copy room checks, locked (stream looked full) ");
    say_dec((i64)(d[9] / fl)); say(" | run totals: pooled "); say_dec((i64)g_w47_cwc[0]); say(" of "); say_dec((i64)tt); say(", c5_lock avoided "); say_dec((i64)g_w47_cwc[7]); say(", IR lock avoided "); say_dec((i64)g_w47_cwc[8]); say("\n");
}
/* w46_3 (P2 S1, --ngf-async only): fence-gated reclaim. g_c5_aser[ep & 63] = marker serial of the history frame executed in epoch ep.
   With asynchronous submission the circular tail may only move once that work has completed on the GPU (udr_marker_done). */
static u32 g_c5_aser[64]; static u64 g_c5_agw, g_c5_agw_ms, g_c5_agto, g_c5_agok;
static u64 g_c5_adv, g_c5_prem; static u32 g_c5_hs_fl[256], g_c5_nhs;
static u32 g_c5_hs_nd[256], g_c5_hs_na[256], g_c5_dlw; static u64 g_c5_dlw_fl; static int g_c5_fbad;   /* w46_4d: final frame not NGF-rendered */   /* w46_4c: per shot NGF draws into the display image / its copied alias; alias copied in flip dlw_fl */
static void c5_prov(u32 id, u32 n, u32 *nd, u32 *na) {   /* this flip's executed records (order list [0, n)) drawing into the display image or its alias */
    *nd = *na = 0; for (u32 q = 0; q < n && q < g_c5_nord; q++) { u32 o = g_c5_ord[q]; if (!o) continue; const NgfX *X = &g_c5_x[o - 1];
        if (id && X->col[0] == id) (*nd)++; else if (g_c5_dlw && g_c5_dlw_fl == g_c5_fl && X->col[0] == g_c5_dlw) (*na)++; }
}   /* w46_4: gate audit (tail advances, premature), history shot flips */
static void c5_async_mark(void) {   /* after a history frame's FLUSH (nm_frame_done emitted the marker when --ngf-mem is on) */
    if (g_ngf_mem != 1) { c5_lock(); u32 s = ++g_nm_xser; c5_unlock(); UdrMarker m = {s}; c5_emit_rec(UDR_OP_MARKER, &m, sizeof m); }
    g_c5_aser[g_c5_ep & 63] = __atomic_load_n(&g_nm_xser, __ATOMIC_ACQUIRE);
}
/* REGRESSION GUARD D10: RS / button prompts flicker. Cause: read bound to another image at the same address. Fixed: n319. Check ep6 before changing this (guards.py). */
/* REGRESSION GUARD UI3: stale letters in prompts. Cause: glyph sheet above the re-read limit (1 MB). Fixed: w60_178. Check ep6 before changing this (guards.py). */
static int c5_async_ok(void) {   /* 1: the previous epoch's executed work has completed on the GPU (bounded wait, Option A) */
    u32 s = g_c5_aser[(g_c5_ep - 1) & 63]; if (!s) return 1;
    if ((int)(udr_marker_done(g_nr_vk) - s) >= 0) { g_c5_agok++; return 1; }
    u64 t0 = plat_ticks(), lim = plat_ticks_per_sec() * 2; g_c5_agw++;
    while ((int)(udr_marker_done(g_nr_vk) - s) < 0) { if (plat_ticks() - t0 > lim) { if (g_c5_agto++ < 5) say("  NGF C5 (--ngf-async): reclaim gate TIMEOUT (2 s) - ring tail kept\n"); return 0; } plat_sleep_ms(1); }
    g_c5_agw_ms += (plat_ticks() - t0) * 1000 / plat_ticks_per_sec(); return 1;
}
static void w50_rd_note(u64 base, u32 rf, u32 af, u32 aw, u32 ah, u32 rw, u32 rh); static u32 g_c5_nca; static void c5_ca_diag(u64 base, u32 tw, u32 th, u32 tf, u32 got); static void c5_lw_note(u64 base, u32 id); static int c5_lw_has(u64 base); static int c5_dw_has(u64 base); static u32 c5_seed_src(u64 base, u32 a, u32 fmt, u32 w, u32 h); static u32 c5_twin_find(u64 base, u32 tw, u32 th); static u32 c5_calias_find(u64 base, u32 tw, u32 th, u32 tf, u32 *vf); static u32 c5_calias_vol(u64 base, u32 w, u32 h, u32 dd, u32 fmt); static u32 c5_calias_d(u64 base, u32 fmt, u32 w, u32 h, u32 dd); static u32 c5_calias_find2(u64 base, u32 tw, u32 th, u32 tf, u32 *vf, int nolw); static u32 c5_calias(u64 base, u32 fmt, u32 w, u32 h);
/* REGRESSION GUARD N1 (n622, agent GROUND): lit window wall for one frame. Cause: the depth twin / storage-alias pick was made in RECORD order only, so a light pass recorded
   before this frame's depth prepass sampled the alias with the previous frame's depth. Fixed: the execution-time alternative (n233 TWINX) is ON by default. Check pro_lodge_long flips 2775-2870. */
int g_w50_twx = 1; static u64 g_w50_twxn[2];   /* n233 TWINX (--ngf-twin-exec, dev OFF): audit w5 F4 - twin vs storage alias decided at execution (lwexec alternative), not in record order; [0] alternatives made, [1] no free alternative slot */
static u32 w46_tsy_seed(u64 base, u32 a, u32 fmt, u32 sw, u32 sh, u32 tm, u32 pitch); static void w46_tsy_mark(u32 a, int uns); static u32 w46_tsy_newer(u64 base, u32 tw, u32 th, u32 tf); static u32 w46_tsy_pair(u64 base, u32 tw, u32 th, u32 tf);   /* w46_mc5 TWINSYNC */
static u32 c5_new_id(void);
/* w60_144 (--ngf-c5-dyntex, dev, default off): a sampled T# that has no NGF image - not a registered surface, e.g. a small texture the
   game writes with the CPU into its per-frame memory (N199: the SSAO draw's 128x1 linear RGBA8 at a new address every frame, so the draw
   was dropped and the blur after it read zeros -> NaN). The image is made from the game's own memory when the draw is recorded:
   game-data conversion only (detile + upload, as for any texture); no GPU or command model. One image per (base, description,
   content hash); images are kept for the run (bounded table). */
enum { C5_DT_N = 1024, C5_DT_MAX = 4u << 20 };
static struct { u64 base, key; u32 id; } g_c5_dt[C5_DT_N]; static u32 g_c5_dtn;
/* P1c-R R12 (--ngf-p1cr): dynamic textures keyed by (base, description); the content hash selects an image of the key's pool (at most
   C5_DTP_N = C5_LEAD + 2 images). New content goes into a pool image whose last use is older than the window (rewritten in place), else a
   new pool image; a key whose images are all unused by the window is evicted (LRU) when the table is full, its images destroyed. A slot
   being written is marked busy (no other thread takes or reads it). Same conversion as c5_dyntex (detile + upload of the game's bytes). */
enum { C5_DTP_N = 16 };   /* n366: was 5; the interface glyph sheet (1024x512, 0x10075d4900) was refused 22 times in one run because it changed more than 5 times inside the window. Images are made only when needed; ledger site LIM_DYN_FULL */
typedef struct { u64 base, dkey, vb, hash[C5_DTP_N]; u32 id[C5_DTP_N], last[C5_DTP_N]; u8 busy[C5_DTP_N], pad[3]; u32 n, use; } C5Dtp;
static C5Dtp *g_c5_dtp; static u32 g_c5_ndtk;
/* w47 FRESHSKIP (--ngf-c5-freshskip, dev EXPERIMENT, OFF; needs an ACTIVE --ngf-c5-wwskip). P74 (stack, gameplay flips 2750-3000):
   the c5_bind image path = 102 of 160 ms / flip; there every "fresh" binding (699k in the run) re-hashes up to 1 MB of the registry
   texture's bytes (c5_dyntex_p1) to find its content-keyed image. Here a texture range (>= 16 KB) keeps its last hash; the next binding
   uses it WITHOUT hashing only when the WWSKIP write-tracking service proves no CPU write since that hash (same arming query once per
   executed frame, same lock-free OS check per hit, same stamps; GPU-written ranges excluded). Any doubt -> hashed as before.
   --ngf-c5-wwskip-verify also hashes every skip and counts MISMATCHES (must stay 0). */

static u32 g_w47_fsq[W47_WK_Q], g_w47_fsnq; static volatile u64 g_w47_fsc[16];
static void w47_fs_n(u32 k, u64 v) { __atomic_add_fetch(&g_w47_fsc[k], v, __ATOMIC_RELAXED); }
static u64 w47_fs_hash0(u64 base, u64 src, u64 dk) {
    if (!g_w47_fsd || g_w47_wkfor) return c5_hash((const u8 *)base, src);
    w47_fs_n(0, 1); w47_fs_n(1, src);
    if (src < W47_FS_MIN) { w47_fs_n(4, 1); return c5_hash((const u8 *)base, src); }
    u64 lo = base & ~4095ull, hi = (base + src + 4095) & ~4095ull;
    W47Fs *e = &g_w47_fsd[(u32)(((base ^ src * 0x9E3779B97F4A7C15ull ^ dk) * 0xC2B2AE3D27D4EB4Full) >> 40) & (W47_FS_N - 1)];
    c5_lock(); int m = e->base == base && e->src == src && e->dk == dk; u64 hv0 = e->hv, arm = e->arm; int gw = w47_wk_gpuw_l(lo, hi - lo); c5_unlock();
    if (gw) { w47_fs_n(5, 1); return c5_hash((const u8 *)base, src); }
    if (m && arm) { int r = w47_wk_clean(lo, hi, arm);
        if (r == 1) { if (!g_w47_wkv) { w47_fs_n(2, 1); w47_fs_n(3, src); return hv0; }
            u64 hv = c5_hash((const u8 *)base, src); w47_fs_n(10, 1);
            if (hv == hv0) { w47_fs_n(2, 1); w47_fs_n(3, src); return hv0; }
            w47_fs_n(11, 1); }   /* VERIFY mismatch: a detection failure -> stored fresh below */
        else w47_fs_n(r == 0 ? 6 : 7, 1); }
    else w47_fs_n(m ? 8 : 9, 1);
    u64 cap = w47_wk_snap(), hv = c5_hash((const u8 *)base, src);   /* capture number BEFORE the hash */
    c5_lock();
    if (!(e->base == base && e->src == src && e->dk == dk)) { e->fails = 0; e->skip = 0; }
    e->base = base; e->src = src; e->dk = dk; e->hv = hv; e->cap = cap; e->arm = 0;
    if (cap != ~0ull && !e->q) { if (e->skip) e->skip--; else if (g_w47_fsnq < W47_WK_Q) { e->q = 1; g_w47_fsq[g_w47_fsnq++] = (u32)(e - g_w47_fsd); } else w47_fs_n(12, 1); }
    c5_unlock();
    return hv;
}
/* n361 (experiment, 24 Dec): feed T of the resource-version map (shadow; ngf_vmap.c). The pages of the texture are brought up to
   date in the map first, then the existing mechanism runs unchanged and its answer is what the caller gets. */
static u64 w47_fs_hash(u64 base, u64 src, u64 dk) {
    if (!g_vm_h || g_vm_off || (g_ngf_c5_probeps != 0x7e1 && g_ngf_c5_probeps != 0x7e2)) return w47_fs_hash0(base, src, dk);   /* n676: the texture shadow feed only with its switches */
    int fail = 0; u64 st = vmap_tex_stamp(base, src, &fail);
    /* n362 (experiment, 24 Dec; --ngf-c5-probe-ps 7e1, with 7e2 every such answer is also hashed and compared): the map decides.
       When no page of the texture has had a write since the hash the map holds, that hash is the answer and the bytes are not read.
       Ranges the GPU writes go the old way, as before. Everything else (first sight, a write seen, not watchable) too. */
    if ((g_ngf_c5_probeps == 0x7e1 || g_ngf_c5_probeps == 0x7e2) && !fail) { u64 mh = 0, lo_ = base & ~4095ull, hi_ = (base + src + 4095) & ~4095ull;
        c5_lock(); int gw = w47_wk_gpuw_l(lo_, hi_ - lo_); c5_unlock();
        if (!gw && vmap_tex_take(base, src, dk, st, &mh)) {
            if (g_ngf_c5_probeps == 0x7e2) { u64 th = c5_hash((const u8 *)base, src); if (th != mh) { vmap_tex_bad(base, src, dk, mh, th, g_ngf_flips); return th; } }
            return mh; } }
    u64 s0 = __atomic_load_n(&g_w47_fsc[2], __ATOMIC_RELAXED);
    u64 hv = w47_fs_hash0(base, src, dk);
    int sk = __atomic_load_n(&g_w47_fsc[2], __ATOMIC_RELAXED) != s0, ver = 0; u64 tv = hv;
    if (sk && !fail && vmap_tex_clean(base, src, dk, st) == 0) { g_vt_c[20]++; tv = c5_hash((const u8 *)base, src); ver = 1; }
    vmap_tex(base, src, dk, hv, tv, sk, ver, st, fail, g_ngf_flips);
    return hv;
}
static void w47_fs_frame(void) {   /* flip thread, from w47_wk_frame: arming queries for the texture ranges hashed since the last one */
    static u32 sl[W47_WK_Q]; static u64 sb[W47_WK_Q], sn[W47_WK_Q], sc[W47_WK_Q], sd[W47_WK_Q], ok[W47_WK_Q]; static void *pg[4096];
    c5_lock(); u32 n = g_w47_fsnq; g_w47_fsnq = 0;
    for (u32 i = 0; i < n; i++) { W47Fs *w = &g_w47_fsd[g_w47_fsq[i]]; w->q = 0; sl[i] = g_w47_fsq[i]; sb[i] = w->base; sn[i] = w->src; sc[i] = w->cap; sd[i] = w->hv; }
    c5_unlock();
    for (u32 i = 0; i < n; i++) { ok[i] = 0;
        if (g_w47_wkfor || !sn[i] || sc[i] == ~0ull) continue;
        u64 lo = sb[i] & ~4095ull, hi = (sb[i] + sn[i] + 4095) & ~4095ull; i64 r, d = 0; int nw = 0;
        w47_fs_n(13, 1);
        wts_lock(); g_w47_wkself = 1;
        do { r = wts_reset_locked(0, (void *)lo, hi - lo, pg, 4096); if (r < 0) { nw = 1; break; } d += r; } while (r == 4096);
        g_w47_wkself = 0; u64 s = g_w47_wkse; wts_unlock();
        if (nw || d || w47_wk_stamped(lo, hi, sc[i])) continue;
        ok[i] = s; }
    c5_lock();
    for (u32 i = 0; i < n; i++) { W47Fs *w = &g_w47_fsd[sl[i]]; if (w->base != sb[i] || w->src != sn[i] || w->cap != sc[i] || w->hv != sd[i]) continue;
        if (ok[i]) { w->arm = ok[i]; w->fails = 0; w47_fs_n(14, 1); }
        else if (++w->fails >= 2) { w->skip = 1u << (w->fails - 1 < 5 ? w->fails - 1 : 5); w47_fs_n(15, 1); } }   /* (back-off for textures written every flip) */
    c5_unlock();
}
static void w47_fs_line(void) {   /* with the WWSKIP line, cumulative */
    if (!g_w47_fs) return;
    const volatile u64 *c = g_w47_fsc;
    say("\n  w47 FRESHSKIP: hash skipped "); say_dec((i64)c[2]); say(" = "); say_dec(c[0] ? (i64)(c[2] * 1000 / c[0]) : 0); say(" per mille of fresh texture hashes ("); say_dec((i64)c[0]);
    say(", "); say_dec((i64)(c[1] >> 20)); say(" MB), "); say_dec((i64)(c[3] >> 20)); say(" MB not hashed"); if (!g_w47_fsd) say(" [NOT ACTIVE]");
    say("; hashed: below 16 KB "); say_dec((i64)c[4]); say(", GPU-written "); say_dec((i64)c[5]); say(", written since "); say_dec((i64)c[6]); say(", no write watch / reset "); say_dec((i64)c[7]);
    say(", not yet armed "); say_dec((i64)c[8]); say(", new / evicted "); say_dec((i64)c[9]); say(", queue full "); say_dec((i64)c[12]);
    say("; arming queries "); say_dec((i64)c[13]); say(" (armed "); say_dec((i64)c[14]); say(", back-offs "); say_dec((i64)c[15]); say(")");
    if (g_w47_wkv) { say("; VERIFY: skips hashed "); say_dec((i64)c[10]); say(", MISMATCHES "); say_dec((i64)c[11]); say(" (must be 0)"); }
}
/* w47 FRESHIDX (--ngf-c5-freshidx, dev EXPERIMENT, OFF). P74 (stack, gameplay): the c5_bind image path is 102 of 160 ms / flip; 699k fresh
   registry-texture bindings in the run each find their key (base, description) by a linear scan of all 1024 dyntex keys (the table is
   full: 1024/1024; each 120-byte key read at two cache lines) while holding the global C5 spin lock that every recording thread needs.
   Here a direct-mapped index (4096 slots, key -> table position + 1) is tried first and validated against the table entry under the same
   lock (n != 0, same base, same description key). Keys are unique in the table (a key is only created after a full scan found none), so
   a validated slot is exactly the entry the linear scan finds. Empty / stale / colliding slot -> the linear scan as before, which
   refreshes the slot. --ngf-c5-freshidx-verify: every indexed hit is also scanned; a different answer is counted and the scan wins. */
enum { W47_FX_N = 4096 };
static u32 *g_w47_fxh; static u64 g_w47_fxc[8];   /* (under c5_lock) 0 lookups, 1 index hits, 2 linear scans, 3 verify checks, 4 MISMATCHES, 5 keys created, 6 pre-check lock takes saved */
static u32 w47_fx_slot(u64 base, u64 dk) { return (u32)(((base * 0x9E3779B97F4A7C15ull) ^ dk) * 0xC2B2AE3D27D4EB4Full >> 52) & (W47_FX_N - 1); }
static u32 w47_fx_scan_l(u64 base, u64 dk) { for (u32 i = 0; i < C5_DT_N; i++) { const C5Dtp *e = &g_c5_dtp[i]; if (e->n && e->base == base && e->dkey == dk) return i; } return ~0u; }
static u32 w47_fx_find_l(u64 base, u64 dk) {   /* under c5_lock: same answer as the linear scan */
    if (!g_w47_fxh) { g_w47_fxh = (u32 *)calloc(W47_FX_N, 4); if (!g_w47_fxh) return w47_fx_scan_l(base, dk); }
    g_w47_fxc[0]++; u32 h = w47_fx_slot(base, dk), c = g_w47_fxh[h];
    if (c && c <= C5_DT_N) { const C5Dtp *e = &g_c5_dtp[c - 1];
        if (e->n && e->base == base && e->dkey == dk) { g_w47_fxc[1]++;
            if (g_w47_fxv) { u32 s = w47_fx_scan_l(base, dk); g_w47_fxc[3]++; if (s != c - 1) { g_w47_fxc[4]++; if (s != ~0u) g_w47_fxh[h] = s + 1; return s; } }
            return c - 1; } }
    g_w47_fxc[2]++; u32 s = w47_fx_scan_l(base, dk); if (s != ~0u) g_w47_fxh[h] = s + 1; return s;
}
static void w47_fx_new_l(u64 base, u64 dk, u32 ei) { if (g_w47_fxh) { g_w47_fxh[w47_fx_slot(base, dk)] = ei + 1; g_w47_fxc[5]++; } }   /* under c5_lock: a key was created at ei */
static void w47_fx_line(void) {   /* C5 frame hook, every 250 flips, cumulative */
    static u64 n_; if (!g_w47_fx || ++n_ % 250) return;
    u64 c[8]; c5_lock(); for (int i = 0; i < 8; i++) c[i] = g_w47_fxc[i]; c5_unlock();
    say("  w47 FRESHIDX: index hits "); say_dec((i64)c[1]); say(" = "); say_dec(c[0] ? (i64)(c[1] * 1000 / c[0]) : 0); say(" per mille of "); say_dec((i64)c[0]);
    say(" dyntex key lookups (linear scans "); say_dec((i64)c[2]); say(", keys created "); say_dec((i64)c[5]); say("); pre-check lock takes saved "); say_dec((i64)c[6]);
    if (g_w47_fxv) { say("; VERIFY: checks "); say_dec((i64)c[3]); say(", MISMATCHES "); say_dec((i64)c[4]); say(" (must be 0)"); }
    say(" (flips "); say_dec((i64)n_); say(")\n");
}
/* n318 MOVE-FOLLOW v2 (dev candidate, 23 Dec; evidence n316 q23m2: at flip 4203 the redirect read the right bytes at the source, at 4204 the
   source address had been overwritten while the new address was already right -> a second, wrong upload = the flash at 4205). The decision no
   longer rests on game memory at the source: (1) when the texture was bound at its OLD address, its image simply moves with the copy (the slot
   is handed from the old key to the new key - no bytes are read); (2) only a texture never bound at its old address is read at the copy source
   (n316 rule); (3) after either, the new key is PINNED to that content until game memory at the new address shows the same hash (the copy has
   landed) or 8 flips have passed. Nothing is skipped, no draw is changed, no wait is added. */
typedef struct { u64 base, dk, h, fl; } N318Pin; enum { N318_PINS = 64 };
static N318Pin g_n318_pin[N318_PINS]; static u32 g_n318_pi;
/* REGRESSION GUARD D1c: one-frame flash of foreign texture cards. Cause: texture read at its new pool address before the GPU copy arrived. Fixed: n337. Check lodge_cut before changing this (guards.py). */
static u32 n318_find_l(u64 base, u64 dk) { if (g_w47_fx) return w47_fx_find_l(base, dk); for (u32 i = 0; i < C5_DT_N; i++) { const C5Dtp *e = &g_c5_dtp[i]; if (e->n && e->base == base && e->dkey == dk) return i; } return ~0u; }
static int n318_pin_get(u64 base, u64 dk, u64 hD, u64 *h) {   /* 1 = pinned to *h (and a slot with that hash exists); 0 = not pinned (a pin whose copy has landed or that is too old is removed) */
    int r = 0; u64 fl = g_ngf_flips; c5_lock();
    for (u32 i = 0; i < N318_PINS; i++) { N318Pin *p = &g_n318_pin[i]; if (!p->h || p->base != base || p->dk != dk) continue;
        if (p->h == hD) { p->h = 0; g_n318_c[3]++; break; }   /* landed */
        if (fl - p->fl > 8) { p->h = 0; g_n318_c[4]++; break; }   /* never matched: game memory is taken as it is */
        u32 ei = n318_find_l(base, dk); int have = 0; if (ei != ~0u) { const C5Dtp *e = &g_c5_dtp[ei]; for (u32 j = 0; j < e->n; j++) if (!e->busy[j] && e->id[j] && e->hash[j] == p->h) have = 1; }
        if (!have) { p->h = 0; g_n318_c[5]++; break; }
        *h = p->h; r = 1; g_n318_c[2]++; break; }
    c5_unlock(); return r;
}
static void n318_pin_set(u64 base, u64 dk, u64 h) { if (!h) return; c5_lock(); u32 k = ~0u; for (u32 i = 0; i < N318_PINS; i++) if (g_n318_pin[i].base == base && g_n318_pin[i].dk == dk) k = i;
    if (k == ~0u) k = g_n318_pi++ & (N318_PINS - 1); g_n318_pin[k].base = base; g_n318_pin[k].dk = dk; g_n318_pin[k].h = h; g_n318_pin[k].fl = g_ngf_flips; c5_unlock(); }
/* REGRESSION GUARD WALK: black / exploding vegetation frames while walking. Cause: one pool copy followed twice. Fixed: n428. Check ch1_path + --stick and lodge_cut before changing this (guards.py). */
/* n428 (25 Dec 2026, GROUND session 9; D-WALK: black frames / exploding vegetation while walking in Chapter 1). One copy moves a texture ONCE. n318 / n337
   followed the same copy a second time: flip F = the image goes from the old key to the new key and is pinned; flip F + 1 = the copy has landed, the pin ends,
   but the copy is still in the list (2 flips) -> the rule looked at the old address again. The right image had left that key, so the newest image LEFT there -
   an OLDER texture of the same size that once lived at that address - was moved and pinned for 8 flips. Vegetation reads vertex positions from such textures
   (image_sample in the vertex shader): a foreign one stretches the trees over the whole view -> black exposure. Now the copy a key has followed is
   remembered (index in the copy list); the same or an older copy is not followed again for that key: game memory at the new address is right from then on.
   A newer copy into the address is followed as before. Switch 0x880 = the old behaviour (control runs only). */
typedef struct { u64 base, dk; u32 k, used; } N428Mv; enum { N428_N = 512 };
static N428Mv g_n428[N428_N]; static u32 g_n428_i;   /* g_n428_c (declared with g_n337_c): 0 copies not followed a second time, 1 of them with another image left at the old address (= wrong pictures before) */
static void n428_set(u64 base, u64 dk, u32 k) { c5_lock(); u32 q = ~0u; for (u32 i = 0; i < N428_N && q == ~0u; i++) if (g_n428[i].used && g_n428[i].base == base && g_n428[i].dk == dk) q = i;
    if (q == ~0u) q = g_n428_i++ & (N428_N - 1); g_n428[q].base = base; g_n428[q].dk = dk; g_n428[q].k = k; g_n428[q].used = 1; c5_unlock(); }
static int n428_done(u64 S, u64 base, u64 dk, u32 k) {   /* 1 = the texture (base, dk) has followed copy k (or a newer one) already */
    int r = 0; c5_lock(); for (u32 i = 0; i < N428_N; i++) if (g_n428[i].used && g_n428[i].base == base && g_n428[i].dk == dk) { r = (int)(g_n428[i].k - k) >= 0; break; }
    if (r) { g_n428_c[0]++; u32 es = n318_find_l(S, dk); if (es != ~0u) { const C5Dtp *e = &g_c5_dtp[es]; for (u32 j = 0; j < e->n; j++) if (!e->busy[j] && e->id[j] && e->hash[j]) { g_n428_c[1]++; break; } } }
    c5_unlock(); return r && g_ngf_c5_probeps != 0x880; }
/* n337 (23 Dec; evidence n335 q25m2, flips 3600-3605): n335 made the rule run, and showed its weak half. n316_src returns the END of a copy
   chain; the texture had been bound at the FIRST source (its old pool address), so the "image moves with its copy" step never matched
   (moved 0 in both runs) and the fallback read bytes at the chain end - at flip 3600 a staging address two copies back whose bytes were
   no longer the texture's: a foreign content was then PINNED for several flips (cards in 5 frames instead of 1). Now: one copy back at a
   time, and at each step the image the texture had there moves with it; bytes at a source are read only one copy back and only when that
   memory is the game's own (not GPU-written, no GPU write pending); otherwise nothing is pinned and the binding is taken as before. */
/* g_n337_c (declared with g_n318_c): 0 steps back, 1 moved at step 1, 2 moved at a later step, 3 already landed, 4 source read (one copy back, CPU memory), 5 not read: chain longer than one copy, 6 not read: source GPU-written / write pending, 7 old key present but no usable image */
static u64 n337_hop(u64 a, u64 n, u32 *lim) {   /* one copy back: the source of the newest recorded copy (older than *lim, at most 2 flips old) whose destination holds [a, a+n); a itself when none */
    u64 na = a, fl = g_ngf_flips; c5_lock(); u32 top = g_n316_i; if (*lim == ~0u) *lim = top;
    for (u32 k = *lim; k-- > 0 && top - k <= N316_N; ) { const N316Mv *m = &g_n316_mv[k & (N316_N - 1)];
        if (!m->n) continue; if (fl - m->fl > 2) break;
        if (a >= m->dst && a + n <= m->dst + m->n) { na = m->src + (a - m->dst); *lim = k; break; } }
    c5_unlock(); return na; }
/* REGRESSION GUARD D1d: white menu flash. Cause: a moved texture that straddles two of the pool's 4 MB copy chunks was not followed (one copy had to
   contain it whole) and was read from game memory before the copies ran. Candidate fix: n438 (validation pending). Check beth_cut_s (particle texture) and lodge_cut before changing this. */
/* n438 (26 Dec 2026, agent GROUND; zy1049 g89: MISS with two OV rows, both 4 MB). The engine compacts its texture pool in 4 MB chunks through one
   staging buffer (old -> staging, staging -> new, chunk by chunk). What [a, a+n) will hold after the recorded copies is their COMPOSITION: per byte,
   the newest copy that covers it, its source taken as of the copies recorded before that one. n438_one applies one copy step to a piece and splits it
   at copy boundaries; bytes no copy covers stay where they are. Pure function of the record list: no sizes, addresses or scenes. */
typedef struct { u64 off, len, src; u32 lim, fin; } N438P; enum { N438_N = 32 };
static int n438_one(N438P *o, u32 *no, u64 off, u64 x, u64 len, u32 lim, u32 *kmax, u32 *age, u32 *hop) {   /* 0 = too many pieces */
    u64 fl = g_ngf_flips, lo = 0, hi = 0, from = 0; u32 at = 0; int hit = 0;
    c5_lock(); u32 top = g_n316_i;
    for (u32 k = lim; k-- > 0 && top - k <= N316_N; ) { const N316Mv *m = &g_n316_mv[k & (N316_N - 1)];
        if (!m->n) continue; if (fl - m->fl > 2) break;
        if (x < m->dst + m->n && m->dst < x + len) { lo = x > m->dst ? x : m->dst; hi = x + len < m->dst + m->n ? x + len : m->dst + m->n; from = m->src + (lo - m->dst); at = k; hit = 1; if ((u32)(fl - m->fl) > *age) *age = (u32)(fl - m->fl); break; } }
    c5_unlock();
    if (!hit) { if (*no >= N438_N) return 0; o[*no].off = off; o[*no].len = len; o[*no].src = x; o[*no].lim = 0; o[*no].fin = 1; (*no)++; return 1; }
    if (!*hop || at > *kmax) *kmax = at; (*hop)++;
    if (lo > x && !n438_one(o, no, off, x, lo - x, at, kmax, age, hop)) return 0;
    if (*no >= N438_N) return 0; o[*no].off = off + (lo - x); o[*no].len = hi - lo; o[*no].src = from; o[*no].lim = at; o[*no].fin = 0; (*no)++;
    if (x + len > hi && !n438_one(o, no, off + (hi - x), hi, x + len - hi, at, kmax, age, hop)) return 0;
    return 1;
}
static void n438_free(u8 **p) { free(*p); }
static volatile u64 g_n438_c[6];   /* 0 followed with >= 2 pieces, 1 composed reads, 2 composed read refused (source GPU-written / pending / old copy), 3 too many pieces */
static int n318_move(u64 S, u64 D, u64 dk, u64 hD, u64 out, u64 *oh) {   /* 1 = the old key's newest image now belongs to the new key (*oh = its content hash); 2 = game memory at D already holds a content known at S (landed); 0 = the texture was never bound at S */
    int r = 0; c5_lock();
    u32 es = n318_find_l(S, dk);
    if (es != ~0u) { C5Dtp *e = &g_c5_dtp[es]; u32 bj = ~0u;
        for (u32 j = 0; j < e->n && r == 0; j++) if (!e->busy[j] && e->id[j] && e->hash[j]) { if (e->hash[j] == hD) r = 2; else if (bj == ~0u || e->last[j] > e->last[bj]) bj = j; }
        if (r == 0 && bj == ~0u) { u64 q_ = __atomic_add_fetch(&g_n337_c[7], 1, __ATOMIC_RELAXED); if (q_ <= 12) { say("  n337 MOVE: old key at "); say_hex(S); say(" has no usable image: slots "); say_dec(e->n); for (u32 j = 0; j < e->n; j++) { say(" [id "); say_hex(e->id[j]); say(" hash "); say_hex(e->hash[j]); say(e->busy[j] ? " BUSY]" : "]"); } say("\n"); } }
        if (r == 0 && bj != ~0u) { u32 ed = n318_find_l(D, dk);
            if (ed == ~0u) { for (u32 i = 0; i < C5_DT_N && ed == ~0u; i++) if (!g_c5_dtp[i].n) ed = i;
                if (ed != ~0u) { C5Dtp *q = &g_c5_dtp[ed]; h_memset(q, 0, sizeof *q); q->base = D; q->dkey = dk; q->vb = out; g_c5_ndtk++; if (g_w47_fx) w47_fx_new_l(D, dk, ed); } }
            if (ed != ~0u) { C5Dtp *t = &g_c5_dtp[ed]; u32 k = ~0u;
                for (u32 j = 0; j < t->n && k == ~0u; j++) if (!t->busy[j] && !t->id[j]) k = j;
                if (k == ~0u && t->n < C5_DTP_N) k = t->n++;
                if (k != ~0u) { t->id[k] = e->id[bj]; t->hash[k] = e->hash[bj]; t->last[k] = (u32)g_c5_ep; t->busy[k] = 0; t->use = (u32)g_c5_ep; e->id[bj] = 0; e->hash[bj] = 0; *oh = t->hash[k]; r = 1; } } } }
    c5_unlock(); return r;
}
static void ow_tex(u64 base, u64 src) {   /* a content-keyed texture lookup reads game memory [base, base + src) */
    if (!ow_on()) return;
    __atomic_add_fetch(&g_ow_t[42], 1, __ATOMIC_RELAXED);
    if (nm_ovl(base, src)) ow_path(4, src);
    if (w10_gpuw(base)) ow_path(5, src);
    { u64 fl = g_ngf_flips, cov = 0, one = 0; u32 np = 0; c5_lock(); u32 top = g_n316_i;
      for (u32 k = top; k-- > 0 && top - k <= N316_N; ) { const N316Mv *m = &g_n316_mv[k & (N316_N - 1)]; if (!m->n) continue; if (m->fl != fl) break;
          u64 lo = m->dst > base ? m->dst : base, hi = m->dst + m->n < base + src ? m->dst + m->n : base + src; if (lo >= hi) continue;
          np++; cov += hi - lo; if (hi - lo == src) one = 1; }
      c5_unlock();
      if (np) { u32 cls = one ? 0 : cov >= src ? 1 : 2; __atomic_add_fetch(&g_ow_t[43 + cls], 1, __ATOMIC_RELAXED); if (np > 2) __atomic_add_fetch(&g_ow_t[46], 1, __ATOMIC_RELAXED); } }
}
static void n437_miss(const UdrTexDesc *d, u64 src);   /* n437 (below) */
/* REGRESSION GUARD UI1: missing Sam menu and controls backgrounds. Cause: compressed textures counted 16 times too large against the 16 MB limit. Fixed: n197. Check menu_sam before changing this (guards.py). */
/* REGRESSION GUARD UI3: stale letters in prompts. Cause: glyph sheet above the re-read limit (1 MB). Fixed: w60_178. Check ep6 before changing this (guards.py). */
/* REGRESSION GUARD TX1: texture upload torn by a concurrent game write. Cause: content hashed once only. Fixed: n229. Check lodge_cut before changing this (guards.py). */
static u32 c5_dyntex_p1(const UdrTexDesc *d) {
    UdrMipLevel L[16]; u32 nl = d->nlev > 16 ? 16 : d->nlev; if (!nl) nl = 1;
    udr_mip_chain(d->tile_mode, d->bpe, (int)d->bc, d->w, d->h, d->bc ? (d->pitch + 3) / 4 : d->pitch, d->depth_or_layers, d->is3d, (int)d->pow2pad, nl, L);
    u64 src = 0; for (u32 i = 0; i < nl; i++) if (L[i].offset + L[i].size > src) src = L[i].offset + L[i].size;
    if (!src || src > (g_ngf_c5_freshmax > 4 ? (u64)g_ngf_c5_freshmax << 20 : (u64)C5_DT_MAX) || !mem_ok(d->base, src)) { lim_note(src > (g_ngf_c5_freshmax > 4 ? (u64)g_ngf_c5_freshmax << 20 : (u64)C5_DT_MAX) ? LIM_DYN_BIG : LIM_DYN_RD, d->base, src, g_ngf_c5_freshmax > 4 ? (u64)g_ngf_c5_freshmax << 20 : (u64)C5_DT_MAX); c5_cnt(C5R_DYNTF, 1); return 0; }
    u64 dk = ((u64)d->w * 0x9E3779B97F4A7C15ull) ^ ((u64)d->h << 20) ^ ((u64)d->fmt << 40) ^ ((u64)nl << 50) ^ ((u64)d->tile_mode << 56) ^ ((u64)d->depth_or_layers << 8)
           ^ ((u64)d->pitch * 0xC2B2AE3D27D4EB4Full) ^ ((u64)d->img_type << 36) ^ ((u64)d->bpe << 44);
    u64 out = 0; for (u32 i = 0; i < nl; i++) out += (u64)L[i].ew * L[i].eh * L[i].slices * d->bpe / 8;
    u32 n316h = 0; u64 rb = d->base, hv; int n318m = 0;
    __attribute__((cleanup(n438_free))) u8 *cbuf_ = 0;   /* n438: composed source bytes */
    ow_tex(d->base, src);   /* n480 */
    /* n335 (23 Dec; evidence n332 q25f, flips 3600 to 3602): since n318 the MOVE-FOLLOW rule sat in the branch WITHOUT --ngf-c5-freshskip, and the
       accepted configuration runs WITH it - so the rule never ran (every run since: "images moved with their copy 0") and the one-frame foreign
       texture stayed. The hash of game memory at the bound address comes from FRESHSKIP when it is on (same value, cached while it proves the
       bytes unchanged; GPU-written ranges are always hashed), and the rule runs in both configurations. */
    { u64 hD = g_w47_fs ? w47_fs_hash(d->base, src, dk) : c5_hash((const u8 *)d->base, src), ph = 0; hv = hD;   /* n318 MOVE-FOLLOW v2 */
        if (n318_pin_get(d->base, dk, hD, &ph)) { hv = ph; n318m = 1; }   /* the copy has not landed yet: the pinned content stays */
        else if (g_w50_probe_from != 885) {   /* n438: one copy step at a time over every piece (885 = control: the n337 rule) */
            N438P pa[N438_N], pb[N438_N]; u32 np = 1, k1_ = 0, age_ = 0, st_ = 0; int done_ = 0, ovf_ = 0;
            pa[0].off = 0; pa[0].len = src; pa[0].src = d->base; pa[0].lim = g_n316_i; pa[0].fin = 0;
            for (; st_ < 4 && !done_; ) { u32 no = 0, km = 0, hop = 0;
                for (u32 i = 0; i < np && !ovf_; i++) { if (pa[i].fin) { if (no < N438_N) pb[no++] = pa[i]; else ovf_ = 1; }
                    else if (!n438_one(pb, &no, pa[i].off, pa[i].src, pa[i].len, pa[i].lim, &km, &age_, &hop)) ovf_ = 1; }
                if (ovf_) { __atomic_add_fetch(&g_n438_c[3], 1, __ATOMIC_RELAXED); lim_note(LIM_DYN_RD, d->base, src, N438_N); break; }
                if (!hop) break;
                np = no; for (u32 i = 0; i < np; i++) pa[i] = pb[i];
                u64 S = pa[0].src; int one = 1; for (u32 i = 1; i < np; i++) if (pa[i].src - pa[i].off != S) one = 0;
                if (!st_++) { k1_ = km; if (n428_done(S, d->base, dk, k1_)) { st_ = 0; break; } }
                __atomic_add_fetch(&g_n337_c[0], 1, __ATOMIC_RELAXED);
                if (!one || S == d->base) continue;
                u64 oh = 0; int mv = n318_move(S, d->base, dk, hD, out, &oh);
                if (mv == 1) { hv = oh; n318m = 2; n318_pin_set(d->base, dk, oh); n428_set(d->base, dk, k1_); done_ = 1; __atomic_add_fetch(&g_n337_c[st_ > 1 ? 2 : 1], 1, __ATOMIC_RELAXED);
                    if (np > 1) __atomic_add_fetch(&g_n438_c[0], 1, __ATOMIC_RELAXED);
                    { u64 q_ = __atomic_add_fetch(&g_n318_c[0], 1, __ATOMIC_RELAXED); if (q_ <= 60 || (np > 1 && g_n438_c[0] <= 200)) { say("  n318 MOVE: texture at "); say_hex(d->base); say(" "); say_dec(d->w); say("x"); say_dec(d->h); say(" keeps the image it had at "); say_hex(S); say(" (step "); say_dec(st_); say(", pieces "); say_dec(np); say(", hash "); say_hex(oh); say("; game memory at the new address now "); say_hex(hD); say(", flip "); say_dec((i64)g_ngf_flips); say(")\n"); } } }
                else if (mv == 2) { done_ = 1; __atomic_add_fetch(&g_n337_c[3], 1, __ATOMIC_RELAXED); } }
            if (!done_ && !ovf_ && st_) {   /* the texture was never bound at any source: read what the copies will deliver */
                int ok = 1; for (u32 i = 0; i < np; i++) if (w10_gpuw(pa[i].src) || nm_ovl(pa[i].src, pa[i].len) || !mem_ok(pa[i].src, pa[i].len)) ok = 0;
                if (ok && !nm_ovl(d->base, src)) {
                    if (st_ == 1 && np == 1) { rb = pa[0].src; n318m = 3; }   /* n337: one copy, one piece */
                    else if (age_ <= 1 && (cbuf_ = (u8 *)malloc((size_t)src)) != 0) { for (u32 i = 0; i < np; i++) mem_copy(cbuf_ + pa[i].off, (const void *)pa[i].src, pa[i].len); rb = (u64)cbuf_; n318m = 4; __atomic_add_fetch(&g_n438_c[1], 1, __ATOMIC_RELAXED); }
                    if (n318m) { hv = c5_hash((const u8 *)rb, src); n316h = 1; n318_pin_set(d->base, dk, hv); n428_set(d->base, dk, k1_); __atomic_add_fetch(&g_n337_c[4], 1, __ATOMIC_RELAXED); } }
                if (!n318m) { __atomic_add_fetch(&g_n438_c[2], 1, __ATOMIC_RELAXED); static u32 s_r; if (__atomic_add_fetch(&s_r, 1, __ATOMIC_RELAXED) <= 40) { say("  n438 NOT-FOLLOWED: texture at "); say_hex(d->base); say(" "); say_dec(d->w); say("x"); say_dec(d->h); say(" pieces "); say_dec(np); say(" steps "); say_dec(st_); say(" age "); say_dec(age_); say(" sources ok "); say_dec(ok); say(", flip "); say_dec((i64)g_ngf_flips); say("\n"); } } } }
        else { u64 a_ = d->base; u32 lim_ = ~0u, st_ = 0, k1_ = 0; int done_ = 0;   /* n337: one copy back at a time */
            for (; st_ < 4 && !done_; st_++) { u64 s1_ = n337_hop(a_, src, &lim_); if (s1_ == a_) break;
                if (!st_) { k1_ = lim_; if (n428_done(s1_, d->base, dk, k1_)) break; }   /* n428: this copy has been followed: the texture is the one in game memory now */
                __atomic_add_fetch(&g_n337_c[0], 1, __ATOMIC_RELAXED);
                u64 oh = 0; int mv = n318_move(s1_, d->base, dk, hD, out, &oh);
                if (mv == 1) { hv = oh; n318m = 2; n318_pin_set(d->base, dk, oh); n428_set(d->base, dk, k1_); done_ = 1; __atomic_add_fetch(&g_n337_c[st_ ? 2 : 1], 1, __ATOMIC_RELAXED);
                    { u64 q_ = __atomic_add_fetch(&g_n318_c[0], 1, __ATOMIC_RELAXED); if (q_ <= 60) { say("  n318 MOVE: texture at "); say_hex(d->base); say(" "); say_dec(d->w); say("x"); say_dec(d->h); say(" keeps the image it had at "); say_hex(s1_); say(" (step "); say_dec(st_ + 1); say(", hash "); say_hex(oh); say("; game memory at the new address now "); say_hex(hD); say(", flip "); say_dec((i64)g_ngf_flips); say(")\n"); } } }
                else if (mv == 2) { done_ = 1; __atomic_add_fetch(&g_n337_c[3], 1, __ATOMIC_RELAXED); }   /* game memory at the new address already holds a content known at the source */
                a_ = s1_; }
            if (!done_ && st_) {   /* never bound at any source of the chain */
                if (st_ > 1) __atomic_add_fetch(&g_n337_c[5], 1, __ATOMIC_RELAXED);
                else if (w10_gpuw(a_) || nm_ovl(a_, src) || !mem_ok(a_, src)) __atomic_add_fetch(&g_n337_c[6], 1, __ATOMIC_RELAXED);
                else if (!nm_ovl(d->base, src)) { rb = a_; hv = c5_hash((const u8 *)rb, src); n318m = 3; n316h = 1; n318_pin_set(d->base, dk, hv); n428_set(d->base, dk, k1_); __atomic_add_fetch(&g_n337_c[4], 1, __ATOMIC_RELAXED); } } } }
    if (n318m && w50_434() && g_c5_fl >= 245 && g_c5_fl < 300) { static u32 s_mv; if (__atomic_add_fetch(&s_mv, 1, __ATOMIC_RELAXED) <= 1500) { char t[20]; say("  n436 MV flip "); say_dec((i64)g_c5_fl); say(" base "); nsh_hex16(t, d->base); say(t + 4); say(" "); say_dec(d->w); say("x"); say_dec(d->h); say(" mode "); say_dec(n318m); say(" used "); nsh_hex16(t, hv); say(t); say(" newaddr "); nsh_hex16(t, c5_hash((const u8 *)d->base, src)); say(t); say("\n"); } }   /* n436: 1 pinned, 2 image moved with its copy, 3 read at the copy source */
    u32 id = 0, ei = ~0u, sj = ~0u, mk = 0, vid[C5_DTP_N], nv = 0; u64 vb = 0;
    c5_lock();
    u32 ep = (u32)g_c5_ep; u64 fep = g_c5_fep;
    if (g_w47_fx) ei = w47_fx_find_l(d->base, dk);   /* w47 FRESHIDX HOOK (--ngf-c5-freshidx, dev, OFF): same answer, indexed */
    else for (u32 i = 0; i < C5_DT_N; i++) { const C5Dtp *e = &g_c5_dtp[i]; if (e->n && e->base == d->base && e->dkey == dk) { ei = i; break; } }
    if (ei != ~0u) { C5Dtp *e = &g_c5_dtp[ei];
        for (u32 j = 0; j < e->n; j++) if (!e->busy[j] && e->id[j] && e->hash[j] == hv) { id = e->id[j]; e->last[j] = ep; e->use = ep; break; }
        if (!id) {
            for (u32 j = 0; j < e->n && sj == ~0u; j++) if (!e->busy[j] && !e->id[j]) { sj = j; mk = 1; }   /* (a slot whose image could not be made) */
            if (sj == ~0u && e->n < C5_DTP_N) { sj = e->n++; mk = 1; }
            if (sj == ~0u) for (u32 j = 0; j < e->n; j++) if (!e->busy[j] && (u64)e->last[j] < fep && (sj == ~0u || e->last[j] < e->last[sj])) sj = j; } }
    else {
        for (u32 i = 0; i < C5_DT_N && ei == ~0u; i++) if (!g_c5_dtp[i].n) ei = i;
        if (ei == ~0u) { u32 b = ~0u;   /* table full: the least recently used key no record of the window uses */
            for (u32 i = 0; i < C5_DT_N; i++) { const C5Dtp *e = &g_c5_dtp[i]; int bz = 0; for (u32 j = 0; j < e->n; j++) bz |= e->busy[j];
                if (bz || (u64)e->use >= fep) continue; if (b == ~0u || e->use < g_c5_dtp[b].use) b = i; }
            if (b != ~0u) { C5Dtp *e = &g_c5_dtp[b]; for (u32 j = 0; j < e->n; j++) if (e->id[j]) vid[nv++] = e->id[j]; vb = e->vb; e->n = 0; g_c5_ndtk--; ei = b; } }
        if (ei != ~0u) { C5Dtp *e = &g_c5_dtp[ei]; h_memset(e, 0, sizeof *e); e->base = d->base; e->dkey = dk; e->vb = out; e->n = 1; sj = 0; mk = 1; g_c5_ndtk++; if (g_w47_fx) w47_fx_new_l(d->base, dk, ei); } }
    if (!id && sj != ~0u) { C5Dtp *e = &g_c5_dtp[ei]; e->busy[sj] = 1; e->last[sj] = ep; e->use = ep; }
    c5_unlock();
    for (u32 k = 0; k < nv; k++) c5_p1_retire(vid[k], vb);
    if (nv) c5_cnt(C5R_P1DTEVI, 1);
    if (id) return id;
    if (sj == ~0u) { lim_note(LIM_DYN_FULL, d->base, src, C5_DT_N); c5_cnt(ei == ~0u ? C5R_P1DTFULL : C5R_P1DTBUSY, 1); c5_cnt(C5R_DYNTF, 1); return 0; }
    C5Dtp *e = &g_c5_dtp[ei];   /* slot sj is busy: only this thread touches it, and the key is not evicted while it is */
    u32 nid = mk ? c5_new_id() : e->id[sj];
    u8 *tmp = nid ? (u8 *)malloc((size_t)(out ? out : 1)) : 0;
    if (!tmp) { c5_lock(); e->busy[sj] = 0; if (mk) { e->id[sj] = 0; e->hash[sj] = 0; } c5_unlock(); c5_cnt(C5R_DYNTF, 1); return 0; }
    u64 h0_ = c5_hash((const u8 *)rb, src);   /* n229 FRESHTOCTOU: content hash right before the upload reads it */
    if (rb != d->base) { u64 q_ = __atomic_add_fetch(&g_n316_c[5], 1, __ATOMIC_RELAXED); if (q_ <= 60) { say("  n316 MOVE-FOLLOW: fresh texture at "); say_hex(d->base); say(" "); say_dec(d->w); say("x"); say_dec(d->h); say(" bytes "); say_dec((i64)src); say(" read at the copy source "); say_hex(rb); say(" (hops "); say_dec(n316h); say(", flip "); say_dec((i64)g_ngf_flips); say(") hash "); say_hex(hv); say(" | hash of game memory at the new address now "); say_hex(c5_hash((const u8 *)d->base, src)); say("\n"); } }
    if (mk && !n318m) n437_miss(d, src);   /* n437 */
    nr_room_wait(out + 4096);
    if (mk) { UdrImageCreate c; h_memset(&c, 0, sizeof c); c.id = nid; c.type = d->img_type; c.format = d->fmt; c.width = d->w; c.height = d->h; c.depth_or_layers = d->depth_or_layers; c.mips = nl;
        c.usage = UDR_USE_SAMPLED | UDR_USE_TRANSFER; nr_emit(UDR_OP_IMAGE_CREATE, &c, sizeof c, 0, 0); }
    for (u32 i = 0; i < nl; i++) {
        u64 lb = (u64)L[i].ew * L[i].eh * L[i].slices * d->bpe / 8, sb = (u64)L[i].ew * L[i].eh * d->bpe / 8; u32 row = (u32)((u64)L[i].ew * d->bpe / 8);
        udr_detile_level((const void *)(rb + L[i].offset), L[i].size, tmp, &L[i]);
        u32 lw = d->w >> i, lh = d->h >> i; if (!lw) lw = 1; if (!lh) lh = 1;
        if (d->is3d) { UdrImageWrite iw = {nid, i, 0, 0, 0, 0, lw, lh, L[i].slices, row, lb}; nr_emit(UDR_OP_IMAGE_WRITE, &iw, sizeof iw, tmp, lb); }
        else for (u32 z = 0; z < L[i].slices; z++) { UdrImageWrite iw = {nid, i, z, 0, 0, 0, lw, lh, 1, row, sb}; nr_emit(UDR_OP_IMAGE_WRITE, &iw, sizeof iw, tmp + sb * z, sb); } }
    free(tmp);
    int torn_ = c5_hash((const u8 *)rb, src) != h0_ || (!g_w47_fs && h0_ != hv);   /* n229 FRESHTOCTOU: content changed while it was detiled / uploaded */
    if (torn_) g_w50_fttn++;
    c5_lock(); e->id[sj] = nid; e->hash[sj] = torn_ ? 0 : hv; e->last[sj] = (u32)g_c5_ep; if (e->use < e->last[sj]) e->use = e->last[sj]; e->busy[sj] = 0; c5_unlock();   /* n229: a torn upload is never found again by its old key (hash 0 = no match) */
    if (mk) { c5_p1_vram(out, 1); c5_cnt(C5R_DYNT, 1); } else c5_cnt(C5R_P1DTRW, 1);
    return nid;
}
/* REGRESSION GUARD UI1: missing Sam menu and controls backgrounds. Cause: compressed textures counted 16 times too large against the 16 MB limit. Fixed: n197. Check menu_sam before changing this (guards.py). */
/* REGRESSION GUARD UI3: stale letters in prompts. Cause: glyph sheet above the re-read limit (1 MB). Fixed: w60_178. Check ep6 before changing this (guards.py). */
static u64 c5_fr_bytes(const UdrTexDesc *d);
/* n436 TEXLOG (agent GROUND, dev; only with --ngf-c5-probe-from 883 / 884, flips 245..299): every time the image answering a texture (base, size,
   format) changes, or is seen first, one line with the content hash of game memory at that moment. Record-time only. */
static u32 n436_tex(const UdrTexDesc *d, u32 id) {
    if (!w50_434() || g_c5_fl < 245 || g_c5_fl >= 300) return id;
    static struct { u64 base, k; u32 id; } s_t[4096]; static u32 s_lines;
    u64 k = ((u64)d->w << 40) ^ ((u64)d->h << 24) ^ (u64)d->fmt ^ 0x8000000000000000ull; u32 q = (u32)(((d->base >> 8) * 0x9E3779B97F4A7C15ull ^ k) >> 52), old = 0; int say_ = 0;
    c5_lock(); for (u32 i = 0; i < 16; i++) { u32 z = (q + i) & 4095; if (!s_t[z].k) { s_t[z].base = d->base; s_t[z].k = k; s_t[z].id = id; say_ = 1; break; }
        if (s_t[z].base == d->base && s_t[z].k == k) { if (s_t[z].id != id) { old = s_t[z].id; s_t[z].id = id; say_ = 1; } break; } }
    if (say_ && s_lines < 4000) s_lines++; else say_ = 0; c5_unlock();
    if (say_) { u64 n = c5_fr_bytes(d); char t[20]; say("  n436 TEX flip "); say_dec((i64)g_c5_fl); say(" base "); nsh_hex16(t, d->base); say(t + 4); say(" "); say_dec(d->w); say("x"); say_dec(d->h); say(" fmt "); say_dec(d->fmt); say(" lv "); say_dec(d->nlev);
        say(" id "); say_dec(id); say(" was "); say_dec(old); if (n && n <= (16u << 20) && mem_ok(d->base, n)) { say(" game "); nsh_hex16(t, c5_hash((const u8 *)d->base, n)); say(t); } say("\n"); }
    return id;
}
/* n437 (agent GROUND, dev; only with --ngf-c5-probe-from 883 / 884; record-time log, no GPU or game-state change): every recorded pool block copy of
   flips 265..299, and for every NOT-followed new upload of a texture >= 256 wide the recorded copies of the last 2 flips that touch its bytes. */
static void n437_hx(const char *k, u64 v) { char t[20]; nsh_hex16(t, v); say(k); say(t + 4); }
static void n437_cpy(const void *cw, const void *mv, u32 k, u64 rn, u64 wn) { const N316Mv *m = (const N316Mv *)mv; (void)cw;
    if (!m->n || !w50_434() || g_c5_fl < 265 || g_c5_fl >= 300) return; static u32 s_l; if (__atomic_add_fetch(&s_l, 1, __ATOMIC_RELAXED) > 3000) return;
    say("  n437 CPY flip "); say_dec((i64)g_c5_fl); say(" k "); say_dec(k); n437_hx(" src ", m->src); n437_hx(" dst ", m->dst); say(" n "); say_dec((i64)m->n); say(" rn "); say_dec((i64)rn); say(" wn "); say_dec((i64)wn); say("\n"); }
static void n437_miss(const UdrTexDesc *d, u64 src) {
    if (!w50_434() || g_c5_fl < 265 || g_c5_fl >= 300 || d->w < 256) return; static u32 s_l; if (__atomic_add_fetch(&s_l, 1, __ATOMIC_RELAXED) > 300) return;
    N316Mv ov[24]; u32 ok[24], no = 0, tot = 0; u64 fl = g_ngf_flips, a = d->base;
    c5_lock(); u32 top = g_n316_i; for (u32 k = top; k-- > 0 && top - k <= N316_N; ) { const N316Mv *m = &g_n316_mv[k & (N316_N - 1)]; if (!m->n) continue; if (fl - m->fl > 2) break;
        if (a < m->dst + m->n && m->dst < a + src) { tot++; if (no < 24) { ov[no] = *m; ok[no] = k; no++; } } } c5_unlock();
    say("  n437 MISS flip "); say_dec((i64)g_c5_fl); n437_hx(" base ", a); say(" "); say_dec(d->w); say("x"); say_dec(d->h); say(" fmt "); say_dec(d->fmt); say(" bytes "); say_dec((i64)src); say(" top "); say_dec(top); say(" overlapping "); say_dec(tot); say(" dstpend "); say_dec(nm_ovl(a, src)); say(" dstgpuw "); say_dec(w10_gpuw(a)); say("\n");
    for (u32 i = 0; i < no; i++) { const N316Mv *m = &ov[i]; say("  n437 OV k "); say_dec(ok[i]); say(" age "); say_dec((i64)(fl - m->fl)); n437_hx(" src ", m->src); n437_hx(" dst ", m->dst); say(" n "); say_dec((i64)m->n);
        say(" contains "); say_dec(a >= m->dst && a + src <= m->dst + m->n); say(" srcpend "); say_dec(nm_ovl(m->src, m->n)); say(" srcgpuw "); say_dec(w10_gpuw(m->src)); say("\n"); } }
static u32 c5_dyntex(const UdrTexDesc *d) {
    if (g_ngf_p1cr && g_c5_dtp) return n436_tex(d, c5_dyntex_p1(d));   /* P1c-R R12 */
    UdrMipLevel L[16]; u32 nl = d->nlev > 16 ? 16 : d->nlev; if (!nl) nl = 1;
    udr_mip_chain(d->tile_mode, d->bpe, (int)d->bc, d->w, d->h, d->bc ? (d->pitch + 3) / 4 : d->pitch, d->depth_or_layers, d->is3d, (int)d->pow2pad, nl, L);
    u64 src = 0; for (u32 i = 0; i < nl; i++) if (L[i].offset + L[i].size > src) src = L[i].offset + L[i].size;
    if (!src || src > (g_ngf_c5_freshmax > 4 ? (u64)g_ngf_c5_freshmax << 20 : (u64)C5_DT_MAX) || !mem_ok(d->base, src)) { lim_note(src > (g_ngf_c5_freshmax > 4 ? (u64)g_ngf_c5_freshmax << 20 : (u64)C5_DT_MAX) ? LIM_DYN_BIG : LIM_DYN_RD, d->base, src, g_ngf_c5_freshmax > 4 ? (u64)g_ngf_c5_freshmax << 20 : (u64)C5_DT_MAX); c5_cnt(C5R_DYNTF, 1); return 0; }
    u64 key = c5_hash((const u8 *)d->base, src) ^ ((u64)d->w * 0x9E3779B97F4A7C15ull) ^ ((u64)d->h << 20) ^ ((u64)d->fmt << 40) ^ ((u64)nl << 50) ^ ((u64)d->tile_mode << 56) ^ ((u64)d->depth_or_layers << 8);
    u32 id = 0;
    c5_lock(); for (u32 i = 0; i < g_c5_dtn; i++) if (g_c5_dt[i].base == d->base && g_c5_dt[i].key == key) { id = g_c5_dt[i].id; break; } c5_unlock();
    if (id) return id;
    if (g_c5_dtn >= C5_DT_N) { c5_cnt(C5R_DYNTF, 1); return 0; }
    u32 nid = c5_new_id(); if (!nid) { c5_cnt(C5R_DYNTF, 1); return 0; }
    u64 out = 0; for (u32 i = 0; i < nl; i++) out += (u64)L[i].ew * L[i].eh * L[i].slices * d->bpe / 8;
    u8 *tmp = (u8 *)malloc((size_t)(out ? out : 1)); if (!tmp) { c5_cnt(C5R_DYNTF, 1); return 0; }
    nr_room_wait(out + 4096);
    UdrImageCreate c; h_memset(&c, 0, sizeof c); c.id = nid; c.type = d->img_type; c.format = d->fmt; c.width = d->w; c.height = d->h; c.depth_or_layers = d->depth_or_layers; c.mips = nl;
    c.usage = UDR_USE_SAMPLED | UDR_USE_TRANSFER; nr_emit(UDR_OP_IMAGE_CREATE, &c, sizeof c, 0, 0);
    for (u32 i = 0; i < nl; i++) {
        u64 lb = (u64)L[i].ew * L[i].eh * L[i].slices * d->bpe / 8, sb = (u64)L[i].ew * L[i].eh * d->bpe / 8; u32 row = (u32)((u64)L[i].ew * d->bpe / 8);
        udr_detile_level((const void *)(d->base + L[i].offset), L[i].size, tmp, &L[i]);
        u32 lw = d->w >> i, lh = d->h >> i; if (!lw) lw = 1; if (!lh) lh = 1;
        if (d->is3d) { UdrImageWrite iw = {nid, i, 0, 0, 0, 0, lw, lh, L[i].slices, row, lb}; nr_emit(UDR_OP_IMAGE_WRITE, &iw, sizeof iw, tmp, lb); }
        else for (u32 z = 0; z < L[i].slices; z++) { UdrImageWrite iw = {nid, i, z, 0, 0, 0, lw, lh, 1, row, sb}; nr_emit(UDR_OP_IMAGE_WRITE, &iw, sizeof iw, tmp + sb * z, sb); } }
    free(tmp);
    c5_lock(); if (g_c5_dtn < C5_DT_N) { g_c5_dt[g_c5_dtn].base = d->base; g_c5_dt[g_c5_dtn].key = key; g_c5_dt[g_c5_dtn].id = nid; g_c5_dtn++; } c5_unlock();
    c5_cnt(C5R_DYNT, 1);
    return nid;
}   /* w60_130: colour aliases (below) */
/* one binding of the draw being recorded (from nsh_dc_draw's loop: r = nsh_dc_words's result for the words w) */
/* w47 G2 (--ngf-wbwatch, dev, default OFF; measurement only: it reads game memory and changes nothing - no copy, order, wait, completion signal or write-back is touched).
   Why (coordinator 8 Dec, SESSION_START_v060 10.38): compute dispatches write ranges of the game's ordinary memory that no draw or dispatch of the frame reads; their reader can only be the game's CPU.
   When do the new bytes become visible in game memory? Each written buffer range of 4 KB - 1 MB below the GPU-area addresses is hashed in game memory when its dispatch is recorded and again at every flip;
   the flip at which the bytes first differ is counted by its distance from the dispatch. Limits: one check per flip; a change may also be a write by the game itself; an output equal to the old bytes shows no change. */
static u32 g_w47_wbw, g_w47_wwl;
/* w47 G5 --ngf-c5-append-count N (development, default OFF; MEASUREMENT ONLY: nothing executed, bound or written to game memory changes).
   (a) every N-th executed NGF frame, after the frame's work: the first 256 bytes of NGF's append-counter buffer (--ngf-c5-append) are read
       back -> captures/ngf_appcnt.tsv (frame, non-zero counter words) + run maximum + frames whose largest counter is above 1,048,576 /
       2,097,152 (= 16 MB of 16-byte / 8-byte elements, the size C5_BUF_CAP leaves of a larger buffer);
   (b) every DISTINCT buffer binding whose declared size is above its cap (inventory R19): address, declared bytes, element stride,
       read / written, how often, first flip -> one log line each. Answers which sizes the game declares and whether a frame's append
       count passes what NGF binds. Code: this block, three one-line hooks (c5_bind, c5 frame end, ngf_c5_readback), functions in ngf_geo.c. */
enum { W47_AC_TAG = 0x4E3D0000, W47_AC_SL = 256, W47_AC_N = 256, W47_AC_W = 64 };
typedef struct { u64 base, dbytes, n, code, chash; u32 stride, type, wr, fl, bnd, pad; } W47Ac;   /* G5b: + shader code address / hash, binding number */
static u32 g_w47_ac, g_w47_acl, g_w47_acn, g_w47_acfull; static W47Ac g_w47_acc[W47_AC_N];
enum { W47_FU_N = 256 }; typedef struct { u64 base, bytes, n; u32 wr, stride, fl, said; } W47Fu; static W47Fu g_w47_fub[W47_FU_N]; static u32 g_w47_fun, g_w47_ful, g_w47_fuov;   /* w47 F1: distinct bindings above 16 MB */
static void w47_fu_seen(u64 base, u64 bytes, int wr, u32 stride) {   /* record time */
    while (__atomic_exchange_n(&g_w47_ful, 1, __ATOMIC_ACQUIRE)) { }
    u32 i = 0; while (i < g_w47_fun && !(g_w47_fub[i].base == base && g_w47_fub[i].bytes == bytes && g_w47_fub[i].wr == (u32)wr)) i++;
    if (i < g_w47_fun) g_w47_fub[i].n++; else if (g_w47_fun < W47_FU_N) { W47Fu *e = &g_w47_fub[g_w47_fun]; e->base = base; e->bytes = bytes; e->n = 1; e->wr = (u32)wr; e->stride = stride; e->fl = (u32)g_c5_ep; e->said = 0; __atomic_store_n(&g_w47_fun, g_w47_fun + 1, __ATOMIC_RELEASE); } else g_w47_fuov++;
    __atomic_store_n(&g_w47_ful, 0, __ATOMIC_RELEASE);
}
static u32 g_w47_rl; static void w47_rl_seen(u64 base, u64 bytes, int wr);   /* w47 R1 (--ngf-mem-reloc, dev, OFF): block below, before ngf_c5_dispatch */
static void w47_ac_cap(u64 base, u64 dbytes, u32 stride, u32 type, int wr, u64 code, u64 chash, u32 bnd) {   /* record time (any recording thread): a binding above its cap */
    while (__atomic_exchange_n(&g_w47_acl, 1, __ATOMIC_ACQUIRE)) { }
    u32 i = 0; while (i < g_w47_acn && !(g_w47_acc[i].base == base && g_w47_acc[i].dbytes == dbytes && g_w47_acc[i].wr == (u32)wr)) i++;
    if (i < g_w47_acn) g_w47_acc[i].n++;
    else if (g_w47_acn < W47_AC_N) { W47Ac *e = &g_w47_acc[g_w47_acn++]; e->base = base; e->dbytes = dbytes; e->n = 1; e->stride = stride; e->type = type; e->wr = (u32)wr; e->fl = (u32)g_c5_ep; e->code = code; e->chash = chash; e->bnd = bnd; }
    else g_w47_acfull++;
    __atomic_store_n(&g_w47_acl, 0, __ATOMIC_RELEASE);
}
static void w47_ac_frame(void); static int w47_ac_rb(u32 tag, const void *px, u64 bytes);
enum { W47_WW_N = 24, W47_WC_N = 48 };
typedef struct { u64 base, bytes, hd, n[8]; u32 fd, pend; } W47Ww;   /* n: dispatches | changed after 0, 1, 2, 3, 4+ flips | not changed before the next dispatch | longest distance */
typedef struct { u64 base, bytes; u32 fd, fs; } W47Wc;   /* a case: changed 2 or more flips after the dispatch, or (fs 0) not changed before the next dispatch */
static W47Ww g_w47_ww[W47_WW_N]; static W47Wc g_w47_wc[W47_WC_N]; static u32 g_w47_wwn, g_w47_wcn, g_w47_wwfull, g_w47_wwev;
static void w47_ww_case(u64 base, u64 bytes, u32 fd, u32 fs) { if (g_w47_wcn < W47_WC_N) { W47Wc *c = &g_w47_wc[g_w47_wcn++]; c->base = base; c->bytes = bytes; c->fd = fd; c->fs = fs; } }
static void w47_ww_note(u64 base, u64 bytes) {   /* record time of a written buffer binding (any recording thread) */
    if (base >= 0x1000000000ull || bytes < 4096 || bytes > (1u << 20) || !nsh_rd_ok(base, bytes)) return;
    u64 h = c5_hash((const u8 *)base, bytes);
    while (__atomic_exchange_n(&g_w47_wwl, 1, __ATOMIC_ACQUIRE)) { }
    W47Ww *e = 0; for (u32 i = 0; i < g_w47_wwn; i++) if (g_w47_ww[i].base == base) { e = &g_w47_ww[i]; break; }
    if (!e) { if (g_w47_wwn < W47_WW_N) { e = &g_w47_ww[g_w47_wwn++]; h_memset(e, 0, sizeof *e); e->base = base; }
        else {   /* w47 G2b: the table is full. A range written once or twice and not dispatched for 8 flips gives its place to the new one (run p24c: one-shot ranges of the first 150 flips filled all 24 places; the ranges written every flip later were never watched) */
            u32 fl = (u32)g_nsh_flips; W47Ww *o = 0; for (u32 i = 0; i < g_w47_wwn; i++) { W47Ww *q = &g_w47_ww[i]; if (q->n[0] <= 2 && q->fd + 8 < fl && (!o || q->fd < o->fd)) o = q; }
            if (o) { e = o; h_memset(e, 0, sizeof *e); e->base = base; g_w47_wwev++; } else g_w47_wwfull++; } }
    if (e) { if (e->pend) { e->n[6]++; w47_ww_case(e->base, e->bytes, e->fd, 0); }
        e->bytes = bytes; e->hd = h; e->fd = (u32)g_nsh_flips; e->pend = 1; e->n[0]++; }
    __atomic_store_n(&g_w47_wwl, 0, __ATOMIC_RELEASE);
}
/* w46_m9_34 R39 --ngf-c5-fresh-res (development, default OFF; T21, source reading by w47 9 Dec 02:10). The content-keyed "fresh" image of a
   registry texture is built by c5_dyntex from the texture's base address with ALL its levels from level 0. A streamed texture whose finest
   level is not resident has no texels at level 0 (the registry knows: its image starts at the first resident level), so the fresh image's
   level 0 holds whatever lies at that address, and a shader that samples level 0 explicitly reads it (the tree vertex shaders that move the
   position by a 256x512 pivot texture: one flat surface over the whole view, flips 2625 - 2775). With the option, a fresh candidate whose
   bound level the registry image does not hold stays with the registry image (which presents its first resident level for it).
   Reads: the texture description the game binds and NGF's own registry. No E6 symbol, no PS4 register or command word. */
static u32 g_w50_pca, g_w50_pcb; static u64 g_w50_pcf = ~0ull; static u64 g_w50_pcp[512]; static u32 g_w50_pcn[512], g_w50_pcv[512], g_w50_pcu;   /* n201 PSCOUNT */
static void w50_pscount_flush(void) {
    if (g_w50_pcf == ~0ull || !g_w50_pcu) return; char t[20];
    say("  w50 PSCOUNT C5 flip "); say_dec((i64)g_w50_pcf); say(" shaders "); say_dec(g_w50_pcu); say(":");
    for (u32 i = 0; i < g_w50_pcu; i++) { say(" "); nsh_hex16(t, g_w50_pcp[i]); say(t + 6); say("x"); say_dec(g_w50_pcn[i]); say("/"); say_dec(g_w50_pcv[i]); }
    say("\n"); g_w50_pcu = 0; }
/* REGRESSION GUARD UI1: missing Sam menu and controls backgrounds. Cause: compressed textures counted 16 times too large against the 16 MB limit. Fixed: n197. Check menu_sam before changing this (guards.py). */
static void w50_pscount(u64 ps, u32 cnt) {   /* draws (and vertices / indices) per pixel shader in each executed C5 frame of the window */
    u64 f = g_c5_fl; if (f < g_w50_pca || f >= g_w50_pcb) return;
    if (f != g_w50_pcf) { w50_pscount_flush(); g_w50_pcf = f; }
    for (u32 i = 0; i < g_w50_pcu; i++) if (g_w50_pcp[i] == ps) { g_w50_pcn[i]++; g_w50_pcv[i] += cnt; return; }
    if (g_w50_pcu < 512) { g_w50_pcp[g_w50_pcu] = ps; g_w50_pcn[g_w50_pcu] = 1; g_w50_pcv[g_w50_pcu] = cnt; g_w50_pcu++; } }
static u64 g_w50_sps[32]; static u32 g_w50_spn; static u64 g_w50_spc;   /* n198 SPLITPS (dev): PS list, 0xFFFFFFFF = every draw */
static u32 g_w50_fbc; static u64 g_w50_fbcn;   /* n197 FRESHBCSIZE (--ngf-c5-fresh-bcsize, dev, OFF): the fresh rule's size limit counted a block-compressed
   texture as w x h ELEMENTS of bpe bits (bpe is per 4x4 block for BC): 16 x its real size. Scaleform's 1134x1247 BC3 menu background (1.4 MB) counted
   as 22 MB > the 16 MB limit and stayed the never-uploaded registry image (empty: the missing Sam menu / Controls backgrounds, N78g SFTEX). */
/* REGRESSION GUARD UI1: missing Sam menu and controls backgrounds. Cause: compressed textures counted 16 times too large against the 16 MB limit. Fixed: n197. Check menu_sam before changing this (guards.py). */
static u64 c5_fr_bytes(const UdrTexDesc *d) {
    u64 L = d->depth_or_layers ? d->depth_or_layers : 1;
    if (g_w50_fbc && d->bc) { u64 b = (u64)((d->w + 3) / 4) * ((d->h + 3) / 4) * L * d->bpe / 8, o = (u64)d->w * d->h * L * d->bpe / 8;
        if (g_w50_fbc == 1 && o > (1ull << 20) && ngf_res_base_fam(d->base) != NR_F_UI) return o;   /* n199: default = Scaleform (UI family) images only; "all" = every BC texture (N78i qBC4: 600 k lodge asset bindings went fresh, +7 ms) */
        if (o > (16ull << 20) && b <= (16ull << 20)) __atomic_add_fetch(&g_w50_fbcn, 1, __ATOMIC_RELAXED); return b; }
    return (u64)d->w * d->h * L * d->bpe / 8; }
static int c5_fresh_res(const UdrTexDesc *d) {
    NgfImgBind ib; nsh_add(&g_frr_n[0], 1);
    if (ngf_res_img_bind(d, &ib) && ib.id && ib.lvl_missing) { if (g_ngf_c5_freshres == 2 && (ib.lvl_empty || !ib.mip_count)) { nsh_add(&g_frr_n[3], 1); nsh_add(&g_frr_n[2], 1); return 0; }   /* w46_m9_36 --ngf-c5-fresh-res-up: a registry image with a bound level never uploaded is not kept */
        nsh_add(&g_frr_n[1], 1); return 1; }
    nsh_add(&g_frr_n[2], 1); return 0;
}
/* w47 RCACHE (--ngf-c5-rcache, dev EXPERIMENT, default OFF; reuse review row 3). The first part of c5_bind's image / sampler path - the
   registry lookup (nsh_dc_resolve), the colour-alias / lwexec / volume / depth-twin lookups and the pre-checks of the fresh rule - is a
   function of the binding's descriptor words and of tables that change at known places. It is memoised PER GAME THREAD (no lock, no
   shared write on the hit path), keyed by the exact words + dword count + type, and valid only while all of these are unchanged:
   the registry generation of the T# base (ngf_res_bgen, the C4d rule), the C5 base-table version of the base (bumped after every change
   of an alias / twin / last-writer / depth-base entry at that base), a global C5 version (table resets), the alias-table / alt-table
   presence and - when C5 holds or held an entry at that base - the registry identity sequence and the C5 epoch (those lookups stamp the
   entry's last use once per epoch). Not memoised (still run per binding): the fresh content hash + upload (c5_dyntex) and its
   fresh-res check, storage-image aliases, dynamic textures, the zero image, arrview, snapshots. A binding whose lookups took an lwexec
   alternative slot is never stored. The C5 counters the memoised lookups add are recorded on the miss and replayed on a hit.
   Bypassed entirely with --ngf-res-own / --ngf-res-pull / --ngf-res-recheck (their registry lookup changes the registry). */
enum { W47RK_N = 4096, W47RK_W = 16, W47RK_PC = 8, W47RK_C = 16, W47RK_BK = 65536 };
typedef struct { u32 w[W47RK_W]; u32 dw, type, ok, fp, bg, cv, gv, ps, ep, fl, reg, npc; u16 pc[W47RK_PC]; UdrBinding b; UdrTexDesc d; } W47RkE;
typedef struct { W47RkE *e; u32 rec, npc, ovf, nc; u16 pc[W47RK_PC]; volatile u64 n[W47RK_C]; } W47RkT;
/* n: 0 lookups, 1 hits, 2 hits whose fresh content step still ran, 3 misses (empty slot), 4 misses (slot held another binding), 5 stale:
   registry generation, 6 stale: C5 base-table / global version, 7 stale: epoch / identity sequence / table presence, 8 stored,
   9 not stored: lwexec alternative taken, 10 not stored: counter list full, 11 bypass: dword count, 12 bypass: alias probe diag,
   13 bypass: identity log (--ngf-res-life) with C5 entries at the base */
static W47RkT *volatile g_w47_rkt[256]; static volatile u32 g_w47_rkid[256], g_w47_rkv[W47RK_BK], g_w47_rkg; static volatile u64 g_w47_rkx; static int g_w47_rk_on;
static u32 w47_rk_bk(u64 base) { return (u32)(((base >> 8) * 0x9E3779B97F4A7C15ull) >> 48) & (W47RK_BK - 1); }
static void w47_rk_bump(u64 base) { if (g_w47_rk && base) __atomic_add_fetch(&g_w47_rkv[w47_rk_bk(base)], 1, __ATOMIC_RELEASE); }   /* after the change (under c5_lock) */
static void w47_rk_gbump(void) { if (g_w47_rk) __atomic_add_fetch(&g_w47_rkg, 1, __ATOMIC_RELEASE); }
static W47RkT *w47_rk_tl(int mk) {   /* this thread's table (TEB thread id; no CRT TLS in this exe) */
    u32 tid; __asm__ volatile("movl %%gs:0x48, %0" : "=r"(tid));
    u32 h = (tid * 2654435761u) >> 24;
    for (u32 n = 0; n < 256; n++, h = (h + 1) & 255) {
        u32 v = __atomic_load_n(&g_w47_rkid[h], __ATOMIC_ACQUIRE);
        if (v == tid) return __atomic_load_n(&g_w47_rkt[h], __ATOMIC_ACQUIRE);
        if (!v) { if (!mk) return 0; u32 z = 0;
            if (__atomic_compare_exchange_n(&g_w47_rkid[h], &z, tid, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                W47RkT *t = (W47RkT *)calloc(1, sizeof *t); if (t) { t->e = (W47RkE *)calloc(W47RK_N, sizeof(W47RkE)); if (!t->e) { free(t); t = 0; } }
                __atomic_store_n(&g_w47_rkt[h], t, __ATOMIC_RELEASE); return t; }
            if (z == tid) return __atomic_load_n(&g_w47_rkt[h], __ATOMIC_ACQUIRE); }
    }
    return 0;
}
static void w47_rk_n(W47RkT *t, u32 k) { __atomic_store_n(&t->n[k], t->n[k] + 1, __ATOMIC_RELAXED); }   /* single writer (the owning thread) */
static void w47_rk_stop(W47RkT *t) { if (t->rec) { t->rec = 0; __atomic_sub_fetch(&g_w47_rk_rec, 1, __ATOMIC_ACQ_REL); } }
static void w47_rk_cnt(u32 r, u64 v) {   /* from c5_cnt while some thread records: this thread's memoised lookups added a counter */
    W47RkT *t = w47_rk_tl(0); if (!t || !t->rec) return;
    if (v != 1 || r > 0xFFFF || t->npc >= W47RK_PC) t->ovf = 1; else t->pc[t->npc++] = (u16)r;
}
/* -1 not memoised (original path), 0 miss (original path, recorded and stored by w47_rk_put), 1 hit (*pe holds the result) */
static int w47_rk_get(const NgfC5W *cw, u32 type, const u32 *w, u32 dw, W47RkT **pt, W47RkE **pe) {
    W47RkT *t = w47_rk_tl(1); if (!t) { __atomic_add_fetch(&g_w47_rkx, 1, __ATOMIC_RELAXED); return -1; }
    w47_rk_n(t, 0);
    if (!dw || dw > W47RK_W) { w47_rk_n(t, 11); return -1; }
    if (g_ngf_c5_probeps && cw->ps == g_ngf_c5_probeps) { w47_rk_n(t, 12); return -1; }
    u64 base = (type != UDR_BIND_SAMPLER && dw >= 2) ? (((u64)w[0] << 8) | ((u64)(w[1] & 0x3F) << 40)) : 0;   /* = udr_tsharp_decode's base */
    u32 bg = base ? ngf_res_bgen(base) : 0, cv = base ? __atomic_load_n(&g_w47_rkv[w47_rk_bk(base)], __ATOMIC_ACQUIRE) : 0, gv = __atomic_load_n(&g_w47_rkg, __ATOMIC_ACQUIRE);
    u32 ps = cv ? ngf_res_pseq() : 0, ep = cv ? (u32)__atomic_load_n(&g_c5_ep, __ATOMIC_ACQUIRE) : 0, fl = (g_c5_nca ? 1u : 0u) | (g_c5_alt ? 2u : 0u);
    u64 k = 1469598103934665603ull ^ type ^ ((u64)dw << 40); for (u32 i = 0; i < dw; i++) k = (k ^ w[i]) * 1099511628211ull;
    W47RkE *e = &t->e[(u32)(k >> 29) & (W47RK_N - 1)];
    int same = e->dw == dw && e->type == type; for (u32 i = 0; same && i < dw; i++) same = e->w[i] == w[i];
    if (same && e->ok) {
        if (e->bg == bg && e->cv == cv && e->gv == gv && e->ps == ps && e->ep == ep && e->fl == fl) { w47_rk_n(t, 1); if (e->fp) w47_rk_n(t, 2);
            for (u32 i = 0; i < e->npc; i++) c5_cnt(e->pc[i], 1);   /* the counters the skipped lookups would have added */
            *pt = t; *pe = e; return 1; }
        w47_rk_n(t, e->bg != bg ? 5 : (e->cv != cv || e->gv != gv) ? 6 : 7);
    } else w47_rk_n(t, e->dw ? 4 : 3);
    if (cv && g_nr_life_on) { w47_rk_n(t, 13); return -1; }   /* c5_live's sequence refresh would be skipped by hits */
    e->ok = 0; e->fp = 0; e->dw = dw; e->type = type; for (u32 i = 0; i < dw; i++) e->w[i] = w[i];
    e->bg = bg; e->cv = cv; e->gv = gv; e->ps = ps; e->ep = ep; e->fl = fl; e->npc = 0;
    t->npc = 0; t->ovf = 0; t->nc = 0; t->rec = 1; __atomic_add_fetch(&g_w47_rk_rec, 1, __ATOMIC_ACQ_REL);
    *pt = t; *pe = e; return 0;
}
static int w47_rk_fpre(W47RkT *t, W47RkE *e, const UdrTexDesc *d) { e->fp = 1; e->d = *d; w47_rk_stop(t); return 1; }   /* the fresh pre-checks passed: the rest runs live */
static void w47_rk_put(W47RkT *t, W47RkE *e) {
    w47_rk_stop(t);
    if (t->nc) { w47_rk_n(t, 9); return; }
    if (t->ovf) { w47_rk_n(t, 10); return; }
    e->npc = t->npc; for (u32 i = 0; i < t->npc; i++) e->pc[i] = t->pc[i];
    e->ok = 1; w47_rk_n(t, 8);
}
static void w47_rk_setup(void) {   /* nr_vk_start: the STARTUP confirmation line */
    if (g_nr_own || g_nr_pull || g_nr_rck) { say("w47 RCACHE (--ngf-c5-rcache, dev EXPERIMENT): INACTIVE - --ngf-res-own / --ngf-res-pull / --ngf-res-recheck change the registry inside the lookup; every binding resolves as before\n"); return; }
    g_w47_rk_on = 1;
    say("w47 RCACHE (--ngf-c5-rcache, dev EXPERIMENT): ACTIVE - c5_bind image / sampler resolution memoised per game thread ("); say_dec(W47RK_N);
    say(" entries each; key = descriptor words + type; valid while the registry generation of the base, the C5 base-table version and, for bases with C5 entries, the epoch are unchanged); fresh content hashing, storage aliases and dynamic textures still run per binding\n");
}
static void w47_rk_line(void) {   /* periodic (ngf_geo.c), cumulative */
    if (!g_w47_rk || !g_w47_rk_on) return;
    u64 n[W47RK_C]; u32 th = 0; h_memset(n, 0, sizeof n);
    for (u32 i = 0; i < 256; i++) { const W47RkT *t = __atomic_load_n(&g_w47_rkt[i], __ATOMIC_ACQUIRE); if (!t) continue; th++; for (u32 k = 0; k < W47RK_C; k++) n[k] += __atomic_load_n(&t->n[k], __ATOMIC_RELAXED); }
    if (!g_w47_hi) say("\n");
    say("  w47 RCACHE: lookups "); say_dec((i64)n[0]); say(", hits "); say_dec((i64)n[1]); say(" = "); say_dec(n[0] ? (i64)(n[1] * 1000 / n[0]) : 0);
    say(" per mille of image / sampler bindings (fresh content step still run on "); say_dec((i64)n[2]); say("); misses: empty "); say_dec((i64)n[3]); say(", slot replaced "); say_dec((i64)n[4]);
    say(", stale registry gen "); say_dec((i64)n[5]); say(", stale C5 tables "); say_dec((i64)n[6]); say(", stale epoch / identity / presence "); say_dec((i64)n[7]);
    say("; stored "); say_dec((i64)n[8]); say(", not stored: lwexec alternative "); say_dec((i64)n[9]); say(", counter list full "); say_dec((i64)n[10]);
    say("; bypassed: dwords "); say_dec((i64)n[11]); say(", probe diag "); say_dec((i64)n[12]); say(", identity log "); say_dec((i64)n[13]); say(", no thread table "); say_dec((i64)g_w47_rkx);
    say("; threads "); say_dec((i64)th); say("\n");
}
static int w47_fx_lwdw(u64 base);   /* w47 FRESHIDX (below c5_lw_has) */
static void rtrb_bind_note(const u32 *w, u32 dw, u32 type);   /* ngf_rtrb.c (w50 X1, dev diagnostic) */
/* w50 diag (measurement only): storage-image writes whose base is a registered render target of ANOTHER format - they go to a separate
   C5 alias, so later passes that use the render target do not see them (hair strands: strand CS writes the R11G11B10F scene) */
static struct { u64 base, n; u32 rf, sf, w, h, rw, rh, cs; } g_w50_sx[16]; static volatile u32 g_w50_sxn; static volatile u8 g_w50_sxl;
static u64 g_w50_nck; static volatile u64 g_w50_opval_n[2]; static volatile u64 g_w50_rf[4]; enum { W50_RB_N = 8192 }; static u64 g_w50_rbb[W50_RB_N]; static u32 g_w50_rbi[W50_RB_N];   /* RTFWD: registry colour image id -> its memory base (set when c5_target picks it) */
static void w50_rb_set(u32 id, u64 base) { u32 h = (id * 2654435761u) & (W50_RB_N - 1); for (u32 k = 0; k < 64; k++) { u32 j = (h + k) & (W50_RB_N - 1); if (g_w50_rbi[j] == id) { g_w50_rbb[j] = base; return; } if (!g_w50_rbi[j]) { g_w50_rbb[j] = base; g_w50_rbi[j] = id; return; } } }
/* REGRESSION GUARD DRK: dark / old picture for a frame. Cause: depth forward decided in record order put an old image into the depth twin. Fixed: TWFX (n124). Check lodge_cut before changing this (guards.py). */
static u64 w50_rb_get(u32 id) { u32 h = (id * 2654435761u) & (W50_RB_N - 1); for (u32 k = 0; k < 64; k++) { u32 j = (h + k) & (W50_RB_N - 1); if (g_w50_rbi[j] == id) return g_w50_rbb[j]; if (!g_w50_rbi[j]) return 0; } return 0; }   /* w50 RTFWD: copied, other format, alias smaller than the pass, no alias entry */
static int c5_is_alias(u32 id);
/* audit w8 STORRT (--ngf-c5-stor-rtview, dev, OFF): a 2D level-0 storage-image write whose base is a registered POOL colour target of the
   same size and the same texel size is bound to THAT image (a view of the T#'s format when it differs), never to a separate C5 alias.
   On the PS4 both are one piece of memory; with the alias the colour-target passes after the dispatch drew into an image that never got
   the compute writes (the hair resolve CS writing the R11G11B10F scene, see the w50 diag above), and the sampled reads after those passes
   followed the registry image (lwexec last writer) -> the compute output was lost. The backend keeps storage usage on such images
   (udr_set_stor_ext: VK_IMAGE_CREATE_EXTENDED_USAGE_BIT when the image's own format has no storage support). Counters: [0] bound to the
   registry image with its own format, [1] through another view format, [2] not taken (size / format class / family / re-based). */
static int g_w8_storrt; static volatile u64 g_w8_storrt_n[3];
/* audit w13 HAIRDEPTH (--ngf-c5-depth-alias-fwd, dev, OFF; --ngf-c5-depth-alias-fwd-measure = bookkeeping + counters only). On the PS4 the
   R32F (R16) storage view of a depth surface IS the depth memory: the hair resolve CS (0x24f363400, Hannah / Beth) writes the hair's depth
   into the 1920x1080 depth buffer through an R32 storage T#, then the game re-exports the depth and depth-tests fog / light-shaft sprites
   against it. NGF writes that T# into a C5 storage alias; the depth attachment is a depth twin (the registry never holds a depth format).
   The only alias -> twin path (c5_twf / c5_twin_fwd) is decided in RECORD order and TWFX can only veto it. This keeps the pair in step in
   EXECUTION order: seed (twin depth -> alias) before a dispatch writes the alias when the twin is newer; forward (alias -> twin depth
   aspect) before the twin's next use (attachment or sampled) when the alias is newer. g_w13_n: [0] forwards, [1] main-size (>= 1280),
   [2] seeds, [3] refused: format / layout / size, [4] refused: staging size, [5] refused: alias not seeded, [6] record-order twin-fwd from a
   tracked alias superseded, [7] TWINSYNC seeds skipped (alias already current), [8] twin uses after an alias write with no forward (missed),
   [9] of them main-size, [10] forwards made by the record-order path from a tracked alias, [11] seeds made by TWINSYNC for a tracked alias.
   g_w13_tw (always counted): record-order forwards [0] decided into a main-size twin, [1] made, [2] vetoed by TWFX, [3] (all sizes) decided
   on a record that did not open a pass (never run). */
static u64 g_n461_st; static u32 g_w13_daf; static u64 g_w13_n[12]; static volatile u64 g_w13_tw[4];
static void w13_al_note(u32 a, u32 tm, u32 pitch);
/* audit w8 GEOCNT (always counted, no behaviour): [0] drawIndexOffset draws reading past setIndexBufferSize while --ngf-c5-ibsize is off,
   [1] indices read past the size, [2] indexed quad-list draws drawn as plain triangle lists while --ngf-c5-quadx is off */
static volatile u64 g_w8_geo_n[3];
/* audit w8 DFBKDCL (--ngf-c5-dfbk-dcl, dev, OFF): a clrcol draw's carried depth / stencil clear (X->dcl, CLEAR_ATTACHMENTS) changes the depth
   target, but the draw is nzs (its pipeline has depth / stencil writes off) so the DFBK snapshot of that target stayed "clean" and later
   draws sampling the depth got the pre-clear copy. [0] carried clears into the snapshot's target while it was clean, [1] of them marked dirty */
static u32 g_w8_dcl; static u64 g_w8_dcl_n[2];
static int w8_srgb(u32 f) { return f == UDR_FMT_R8G8B8A8_SRGB || f == UDR_FMT_B8G8R8A8_SRGB; }
static u32 w8_storrt_pick(u64 base, u32 vf, u32 sw, u32 sh, u32 *rfo) {
    u32 rid = 0, rf = 0, rw = 0, rh = 0; int rst = -1;
    if (!ngf_res_rt_image(base, &rid, &rf, &rw, &rh, &rst) || !rid) return 0;   /* no registered colour target at the base: the alias path */
    if (rst != 3 + 8 * NR_F_POOL || rw != sw || rh != sh || !nsh_fmt_color_ok(rf) || !nsh_fmt_color_ok(vf) || w8_srgb(vf)
        || !udr_format_bytes(rf) || udr_format_bytes(rf) != udr_format_bytes(vf)) { __atomic_add_fetch(&g_w8_storrt_n[2], 1, __ATOMIC_RELAXED); return 0; }
    __atomic_add_fetch(&g_w8_storrt_n[rf == vf ? 0 : 1], 1, __ATOMIC_RELAXED); *rfo = rf; return rid;
}
static void w50_sx_note(u64 base, u32 rf, u32 sf, u32 w, u32 h, u32 rw, u32 rh, u32 cs) {
    while (__atomic_exchange_n(&g_w50_sxl, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    u32 i = 0; for (; i < g_w50_sxn; i++) if (g_w50_sx[i].base == base && g_w50_sx[i].sf == sf && g_w50_sx[i].rf == rf) { g_w50_sx[i].n++; break; }
    if (i == g_w50_sxn && i < 16) { g_w50_sx[i].base = base; g_w50_sx[i].rf = rf; g_w50_sx[i].sf = sf; g_w50_sx[i].w = w; g_w50_sx[i].h = h; g_w50_sx[i].rw = rw; g_w50_sx[i].rh = rh; g_w50_sx[i].cs = cs; g_w50_sx[i].n = 1; g_w50_sxn = i + 1; }
    __atomic_store_n(&g_w50_sxl, 0, __ATOMIC_RELEASE);
}
static struct { u64 base, n; u32 rf, af, aw, ah, rw, rh; } g_w50_rd[16]; static volatile u32 g_w50_rdn; static volatile u64 g_w50_rdt;
static void w50_rd_note(u64 base, u32 rf, u32 af, u32 aw, u32 ah, u32 rw, u32 rh) {
    __atomic_add_fetch(&g_w50_rdt, 1, __ATOMIC_RELAXED);
    while (__atomic_exchange_n(&g_w50_sxl, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    u32 i = 0; for (; i < g_w50_rdn; i++) if (g_w50_rd[i].base == base && g_w50_rd[i].af == af && g_w50_rd[i].aw == aw) { g_w50_rd[i].n++; break; }
    if (i == g_w50_rdn && i < 16) { g_w50_rd[i].base = base; g_w50_rd[i].rf = rf; g_w50_rd[i].af = af; g_w50_rd[i].aw = aw; g_w50_rd[i].ah = ah; g_w50_rd[i].rw = rw; g_w50_rd[i].rh = rh; g_w50_rd[i].n = 1; g_w50_rdn = i + 1; }
    __atomic_store_n(&g_w50_sxl, 0, __ATOMIC_RELEASE);
}
static void w50_sx_report(void) {
    w50_tl_dump();
    if (g_w50_ramvs) { say("  w50 RAWVS: probed VS buffer bindings copied fresh from RAM "); say_dec((i64)g_w50_rvn); say("\n"); }
    w50_wbgo_say();
    if (udr_gpucat) { static const char *const gk[8] = {"other / barriers", "in passes", "uploads", "GPU copies", "clears / fills", "dispatches outside passes", "read-backs / present", "image copies"};
        u64 tot = 0; for (int q = 0; q < 8; q++) tot += udr_gpc_ns[q];
        say("  w50 GPUCAT (--udr-gpucat, dev): GPU ms in the timeline window by kind (command buffers "); say_dec((i64)udr_gpc_cbs); say(", marks lost "); say_dec((i64)udr_gpc_full); say("): total "); say_dec((i64)(tot / 1000000));
        for (int q = 0; q < 8; q++) { say(" | "); say(gk[q]); say(" "); say_dec((i64)(udr_gpc_ns[q] / 1000000)); } say("\n");
        { static const char *const ck[6] = {"image copy colour", "image copy depth", "image->buffer depth", "buffer->image depth", "image->buffer colour", "buffer->image colour"}; static const char *const cz[4] = {">=4M", "1080p", "540p", "small"};
          say("  n409 PERF image copies by kind in the window (kind size: ops, GPU us):"); for (int q = 0; q < 24; q++) if (udr_pfc_n[q]) { say(" | "); say(ck[q / 4]); say(" "); say(cz[q & 3]); say(": "); say_dec((i64)udr_pfc_n[q]); say(", "); say_dec((i64)(udr_pfc_ns[q] / 1000)); } say("\n"); } }
    if (g_w50_ctv) { say("  w50 CTNVERIFY (--ngf-diag-ctnv, dev): CONTAIN hits checked "); say_dec((i64)g_w50_ctvn[0]); say(", RAM changed since the padded copy (stale reuse) "); say_dec((i64)g_w50_ctvn[1]); say(", not checked (entry replaced) "); say_dec((i64)g_w50_ctvn[2]); say(", refused and copied again (mode 2) "); say_dec((i64)g_w50_ctvn[3]); say("\n"); }
    if (g_w50_ctn) { say("  w50 CONTAIN (--ngf-c5-contain, dev): read-only storage bindings bound inside an earlier padded copy of the flip "); say_dec((i64)g_w50_ctnn[0]); say(" ("); say_dec((i64)(g_w50_ctnn[1] >> 20)); say(" MB not copied / hashed), padded copies registered "); say_dec((i64)g_w50_ctnn[2]); say(g_c5_ct ? "\n" : " - NOT ACTIVE (needs the C5 window tables)\n"); }
    if ((g_w50_sp || g_w50_spwb) && g_w50_spt[7]) {   /* n222: also after the SUBPROF window closed */ static const char *const nm[15] = {"tbsync", "pend flush", "list detach", "rf_resolve", "pair class", "ngf_c5_submit", "s2/s4 submit + free", "-", "  of which nm_submit: unmap + wb drain", "wt check", "gc / compact", "span tables per record", "  wt: ranges + dirty query", "wt: sort", "wt: candidates + cuts"}; u64 tus = plat_ticks_per_sec() ? 0 : 0; (void)tus;
        say("  w50 SUBPROF (--ngf-diag-subprof, dev): ngf_on_submit calls "); say_dec((i64)g_w50_spt[7]); say(" (window "); say_dec(g_w50_spwa); say(":"); say_dec(g_w50_spwb); say("); n221 partial executions "); say_dec((i64)g_w50_spt[30]); say(", kcycles per call "); say_dec((i64)(g_w50_spt[28] / g_w50_spt[7] / 1000)); say(" (exlk wait "); say_dec((i64)(g_w50_spt[29] / g_w50_spt[7] / 1000)); say(")"); say("; IR-room sleeps (run) "); say_dec((i64)g_nr_room_waits); say(", in window kcycles per call "); say_dec((i64)(g_w50_spt[31] / g_w50_spt[7] / 1000)); say("; Mcycles per call:"); for (int k = 0; k < 15; k++) { if (k == 7) continue; say(" | "); say(nm[k]); say(" "); say_dec((i64)(g_w50_spt[k] / g_w50_spt[7] / 1000)); say("k"); } say("\n");
        if (g_w50_spt[24]) { static const char *const pn[7] = {"other (loop, counters, uniform / legacy paths)", "rokeep find", "span count", "nm_bind_pt", "pt_tab_put", "index path", "table get + drop"};
            if (g_w50_rmsf) { say("  n224 SPANFAST: spans served whole "); say_dec((i64)g_w50_rmsfn); say("\n"); }
            { say("  n223 BPPROF nm_bind_pt kcycles per on_submit call: c5_lock wait "); static const char *const bn[6] = {"lock wait", "iv lookup + checks", "room / alloc", "RMIR pages", "RMIR emit", "copy path"}; for (int k = 0; k < 6; k++) { say(" | "); say(bn[k]); say(" "); say_dec((i64)(g_w50_bpt[k] / g_w50_spt[7] / 1000)); say("k"); } say(" | calls past PTFAST "); say_dec((i64)g_w50_bpt[6]); say(", RMIR "); say_dec((i64)g_w50_bpt[7]); say(", copy path "); say_dec((i64)g_w50_bpt[8]); say("\n"); }
            say("  w50 PTPROF: nm_pt_rec records "); say_dec((i64)g_w50_spt[24]); say(", bindings "); say_dec((i64)g_w50_spt[25]); say(", served by spans "); say_dec((i64)g_w50_spt[26]); say("; kcycles per on_submit call:");
            for (int k = 0; k < 7; k++) { say(" | "); say(pn[k]); say(" "); say_dec((i64)(g_w50_spt[16 + k] / g_w50_spt[7] / 1000)); say("k"); } say("; cycles per record "); say_dec((i64)((g_w50_spt[16] + g_w50_spt[17] + g_w50_spt[18] + g_w50_spt[19] + g_w50_spt[20] + g_w50_spt[21] + g_w50_spt[22]) / g_w50_spt[24])); say("\n"); } }
    if (g_w50_uni) { say("  w50 UNIFIED (--ngf-mem-unified, dev): buffer bindings in place: read "); say_dec((i64)g_w50_unin[0]); say(", written "); say_dec((i64)g_w50_unin[1]); say(" ("); say_dec((i64)(g_w50_unib >> 20)); say(" MB); copy path: not imported "); say_dec((i64)g_w50_unin[2]); say(", crosses a piece "); say_dec((i64)g_w50_unin[3]); say(", bias / alignment "); say_dec((i64)g_w50_unin[4]); say("; large read-only kept device-local "); say_dec((i64)g_w50_unin[6]); say("; pre-device ranges imported "); say_dec((i64)g_w50_unin[5]); say("\n"); }
    if (g_w50_cpwd) { say("  w50 CPUWORDS (--ngf-mem-wt-cpuwords, dev): pieces with CPU-changed words cut word-exact "); say_dec((i64)g_w50_cpwdn); say(", bytes "); say_dec((i64)g_w50_cpwdb); say(", shadow pages seeded "); say_dec((i64)g_w50_shseed); say(" of "); say_dec((i64)g_w50_shn); say("\n"); }
    if (g_w50_wtp) { say("  w50 WTPAR (--ngf-mem-wtpar, dev): workers "); say_dec((i64)g_w50_wtp); say(", checks "); say_dec((i64)g_w50_wpn[0]); say(", pieces hashed "); say_dec((i64)g_w50_wpn[1]); say(" (by workers "); say_dec((i64)g_w50_wpn[2]); say("), submit-thread wait "); say_dec((i64)(g_w50_wpn[3] / 1000)); say(" ms, over cap "); say_dec((i64)(g_w50_wpn[4] & 0xFFFFFFFFu)); say(", walk mismatches "); say_dec((i64)(g_w50_wpn[4] >> 32)); say("\n"); }
    if (g_w50_dc) { say("  w50 DEFCOPY (--ngf-c5-defcopy, dev): workers "); say_dec((i64)g_w50_dc); say(", copies queued "); say_dec((i64)g_w50_dcn[0]); say(", inline (queue full) "); say_dec((i64)g_w50_dcn[1]); say(", emitted by workers "); say_dec((i64)g_w50_dcn[2]); say(", by the submit thread "); say_dec((i64)g_w50_dcn[3]); say(", submit drains "); say_dec((i64)g_w50_dcn[4]); say(" ("); say_dec((i64)(g_w50_dcn[5] / 1000)); say(" ms)\n"); }
    if (g_w50_ar2) { say("  w50 ARENA3 (--ngf-mem-gdiff-arena2, dev): arenas holding the remaining worst case "); say_dec((i64)g_w50_ar2n[0]); say(", capped at max(prediction, half the free ring) "); say_dec((i64)g_w50_ar2n[1]); say("\n"); }
    if (g_w50_spn) { say("  w50 SPLITPS (--ngf-c5-split-ps, dev): pass splits before listed draws "); say_dec((i64)g_w50_spc); say("\n"); }
    if (g_w50_fbc) { say("  w50 FRESHBCSIZE (--ngf-c5-fresh-bcsize, dev): BC bindings now within the fresh limit that the old count refused "); say_dec((i64)g_w50_fbcn); say("\n"); }
    if (g_w50_ptc) { say("  w50 PTCACHE (--ngf-mem-ptcache, dev): span ranges answered from the cache "); say_dec((i64)g_w50_ptcn[0]); say(", stored "); say_dec((i64)g_w50_ptcn[1]); say(", looked up and missed "); say_dec((i64)g_w50_ptcn[2]); say(g_w50_ptct ? "\n" : " (NO MEMORY - inactive)\n"); }
    if (g_w50_ptf) { say("  w50 PTFAST (--ngf-mem-ptfast, dev): read-only span-table bindings answered without c5_lock "); say_dec((i64)g_w50_ptfn[0]); say(", overlap -> locked path "); say_dec((i64)g_w50_ptfn[1]); say(", lock busy / changed -> locked path "); say_dec((i64)g_w50_ptfn[2]); say("\n"); }
    if (g_w50_tc2) { say("  w50 TCHUNK2 (--ngf-c5-tchunk2, dev): bulk-class same-flip reuses from the thread table "); say_dec((i64)g_w50_tc2n[0]); say(", noted "); say_dec((i64)g_w50_tc2n[1]); say(", misses "); say_dec((i64)g_w50_tc2n[2]); say("\n"); }
    if (g_w50_tc) { say("  w50 TCHUNK (--ngf-c5-tchunk, dev): small copies placed without c5_lock "); say_dec((i64)g_w50_tcn[0]); say(" ("); say_dec((i64)(g_w50_tcn[5] >> 20)); say(" MB), same-flip reuses (per thread) "); say_dec((i64)g_w50_tcn[1]); say(", pieces taken "); say_dec((i64)g_w50_tcn[2]); say(", piece refused (old path) "); say_dec((i64)g_w50_tcn[3]); say(", no thread slot "); say_dec((i64)g_w50_tcn[4]); say(g_w50_tcs ? "\n" : " - NOT ACTIVE (allocation failed)\n"); }
    if (g_w50_tfast || g_w50_tfast2) { say("  w50 TFAST (--ngf-c5-tfast, dev): lock-free no-op notes skipped / locked - last-writer "); say_dec((i64)g_w50_tfn[0]); say(" / "); say_dec((i64)g_w50_tfn[1]); say(", depth bases "); say_dec((i64)g_w50_tfn[2]); say(" / "); say_dec((i64)g_w50_tfn[3]); say(", images "); say_dec((i64)g_w50_tfn[4]); say(" / "); say_dec((i64)g_w50_tfn[5]); say(", fresh lw/dw tests "); say_dec((i64)g_w50_tfn[6]); say(" / "); say_dec((i64)g_w50_tfn[7]); say(", contain lookups "); say_dec((i64)g_w50_tfn[8]); say(" / "); say_dec((i64)g_w50_tfn[9]); say(", tess pipeline lookups "); say_dec((i64)g_w50_tfn[10]); say(" / "); say_dec((i64)g_w50_tfn[11]); say(", alias lookups "); say_dec((i64)g_w50_tfn[12]); say(" / "); say_dec((i64)g_w50_tfn[13]); say(", depth twins "); say_dec((i64)g_w50_tfn[14]); say(" / "); say_dec((i64)g_w50_tfn[15]); say("\n"); }
    if (g_w50_nobk) { say("  w50 NOBACK (--ngf-c5-noback, dev MEASUREMENT, graphically wrong): depth-twin copy-backs skipped "); say_dec((i64)g_w50_nobkn); say("\n"); }
    if (g_w50_twfx) { say("  w50 TWFX (--ngf-c5-twf-exec, dev): depth-twin forwards made "); say_dec((i64)g_w50_twfx_n[0]); say(", refused (source not the last writer in execution order) "); say_dec((i64)g_w50_twfx_n[1]); say(", depth writes noted as last writer "); say_dec((i64)g_w50_twfx_n[2]); say("\n"); }
    if (g_w50_cpw) { say("  w50 CPUWINS (--ngf-mem-wt-cpuwins, dev): CPU-changed pieces cut although NGF wrote the range "); say_dec((i64)g_w50_cpwn); say("\n"); }
    if (g_w50_wtnb) { say("  w50 WTNOBASE (--ngf-mem-wt-nobase, dev): dirty pieces without a baseline handled as changed "); say_dec((i64)g_w50_wtnbn); say("\n"); }
    if (g_w50_rok) { say("  w50 ROKEEP (--ngf-mem-rokeep, dev): read-only span candidates kept as record-time copies "); say_dec((i64)g_w50_rokn[0]); say(", GPU-written (spans) "); say_dec((i64)g_w50_rokn[1]); say("\n"); }
    if (g_w50_ngfw) { say("  n264 own stores (nm_own_write) "); say_dec((i64)g_w50_owiv[2]); say(", of them overlapping GPU-written memory "); say_dec((i64)g_w50_owiv[0]); say(" ("); say_dec((i64)g_w50_owiv[1]); say(" bytes)\n"); }
    if (g_w50_ngfw) { say("  n263 NGFW: NGF stores into game memory noted "); say_dec((i64)g_w50_njn[0]); say(", learned ranges with an NGF store after their draw call "); say_dec((i64)g_w50_njn[1]); say(", pieces taken from RAM at submission "); say_dec((i64)g_w50_njn[2]); say(" ("); say_dec((i64)(g_w50_njn[4] >> 10)); say(" KB), journal overruns "); say_dec((i64)g_w50_njn[3]); say(", piece cap hits "); say_dec((i64)g_w50_njn[5]); say("\n"); }
    { say("  n265 game submit calls "); say_dec((i64)g_w50_nsubc); say(" (with >1 chunk "); say_dec((i64)g_w50_nsubm); say("), flips "); say_dec((i64)g_ngf_flips); say(", EXECSUB "); say(g_w50_xsub ? "ON executed parts " : "off"); if (g_w50_xsub) say_dec((i64)g_w50_xsubn); say("\n"); }
    if (g_w50_lsub) { say("  n267 LASTSUB: learned references at submission "); say_dec((i64)g_w50_lun[0]); say(", last references served at submission "); say_dec((i64)g_w50_lun[1]); say(", table collisions "); say_dec((i64)g_w50_lun[2]); say("\n"); }
    if (g_w50_dgmrg) { say("  n262 FATE learned copies at submission: no candidate "); say_dec((i64)g_w50_dgfx[0]); say(", address differs "); say_dec((i64)g_w50_dgfx[1]); say(", CONTAIN bias "); say_dec((i64)g_w50_dgfx[2]); say(", unaligned "); say_dec((i64)g_w50_dgfx[3]); say(", storage >= 47 "); say_dec((i64)g_w50_dgfx[4]); say(", uniform "); say_dec((i64)g_w50_dgfx[5]); say(", other "); say_dec((i64)g_w50_dgfx[6]); say(", written "); say_dec((i64)g_w50_dgfx[7]); say(", merge path "); say_dec((i64)g_w50_dgfx[8]); say("\n"); }
    if (g_n269_ce >= 2) { say("  n273 L2SAFE: ring advances "); say_dec((i64)g_n273_adv[0]); say(", clamped to an executed record epoch "); say_dec((i64)g_n273_adv[1]); say("\n"); }
    if (g_n275_ns) { say("  n275 NOSNAP: draw-call snapshots skipped "); say_dec((i64)g_n275_nsn[0]); say(" ("); say_dec((i64)(g_n275_nsn[1] >> 20)); say(" MB); at submission: span-bound "); say_dec((i64)g_n275_nsn[2]); say(", CPU part from RAM (merge) "); say_dec((i64)g_n275_nsn[3]); say(", no GPU part (RAM upload) "); say_dec((i64)g_n275_nsn[4]); say("\n"); }
    if (g_n274_msk) { say("  n274 MSKIP: merges skipped (wholly GPU-owned -> span binding) "); say_dec((i64)g_n274_mskn[0]); say(" ("); say_dec((i64)(g_n274_mskn[1] >> 20)); say(" MB), merges kept (CPU-owned part) "); say_dec((i64)g_n274_mskn[2]); say("\n"); }
    if (g_w50_dgmrg) { say("  n272 MERGESTAT: merged learned-range bytes MB "); say_dec((i64)(g_n272_mb[0] >> 20)); say(", of them GPU-owned pieces MB "); say_dec((i64)(g_n272_mb[1] >> 20)); say(" (the draw-call snapshot bytes of those pieces are uploaded and then not used)\n"); }
    if (g_w50_dgmrg) { say("  n259 MERGE: learned ranges served by a merged version "); say_dec((i64)g_w50_dgmn[0]); say(", snapshot only (no GPU-written part) "); say_dec((i64)g_w50_dgmn[1]); say(", overlap not served "); say_dec((i64)g_w50_dgmn[2]); say(", GPU pieces copied "); say_dec((i64)g_w50_dgmn[3]); say(", failures (record dropped) "); say_dec((i64)g_w50_dgmn[4]); if (g_w50_mfast) { say(", MFAST unchanged since the draw call (span path) "); say_dec((i64)g_w50_dgmn[5]); } say("\n"); }
    if (g_w50_dgen) { say("  n258 learned-range binds by branch: HOSTIMPORT "); say_dec((i64)g_w50_dgrn[0]); say(", IMMUT "); say_dec((i64)g_w50_dgrn[1]); say(", CONTAIN "); say_dec((i64)g_w50_dgrn[2]); say(", copy "); say_dec((i64)g_w50_dgrn[3]); say(g_w50_dgraw ? " | RAW ON: caches bypassed " : " | RAW off"); if (g_w50_dgraw) say_dec((i64)g_w50_dgrn[4]); say("\n"); }
    if (g_w50_dgfr || g_w50_dgraw) { say("  n256 FRESH: learned-range copies "); say_dec((i64)g_w50_dgfn[0]); say(", same-flip reuses refused (bytes changed within the flip) -> fresh copies "); say_dec((i64)g_w50_dgfn[1]); say("\n"); }
    if (g_w50_dglate) { say("  n254 LATE: learned-copy bindings checked "); say_dec((i64)g_w50_dgln[0]); say(", unchanged "); say_dec((i64)g_w50_dgln[1]); say(", changed with new draw-call bytes (draw-call kept) "); say_dec((i64)g_w50_dgln[2]); say(", late updates refreshed with submit bytes "); say_dec((i64)g_w50_dgln[3]); say(", first sight "); say_dec((i64)g_w50_dgln[4]); say("\n"); }
    if (g_w50_dgen) { say("  n253 DGEN learned in CE dump destinations "); say_dec((i64)g_w50_dgce[0]); say(", in RAM ranges "); say_dec((i64)g_w50_dgce[1]); say(", CE ranges not learned (-noce) "); say_dec((i64)g_w50_dgce[2]); say(", overlapping GPU-written memory "); say_dec((i64)g_w50_dgce[3]); say(g_w50_dgnogw ? " (not learned: -nogw)" : ""); say("\n"); }
    if (g_w50_dgen) { say("  n248 RMIR-DGEN (--ngf-mem-rmir-dgen, dev): RMIR bindings changed between draw call and submit "); say_dec((i64)g_w50_dgn[0]); say(", spans learned (draw-call copies from then on) "); say_dec((i64)g_w50_dgn[1]); say(", learned-span hits: graphics bindings "); say_dec((i64)g_w50_dgn[2]); say(", compute bindings "); say_dec((i64)g_w50_dgn[3]); say(g_w50_dggfx ? " (compute kept on the submission read: -gfx)" : " (all copied at the draw call)"); say("\n  n248 RMIR size classes (log2 bytes: checked/changed):");
        for (u32 b_ = 0; b_ < 26; b_++) if (g_w50_dgh[0][b_]) { say(" "); say_dec(b_); say(":"); say_dec((i64)g_w50_dgh[0][b_]); say("/"); say_dec((i64)g_w50_dgh[1][b_]); } say("\n"); }
    if (g_w50_dsb) { say("  n247 DRAWSUB (--ngf-diag-drawsub, dev): bindings whose game bytes CHANGED between the draw call and the submit: RMIR-served (GPU reads the submit bytes) "); say_dec((i64)g_w50_dsbn[1]); say(" of "); say_dec((i64)g_w50_dsbn[0]); say(", draw-call copies (GPU reads the draw-call bytes) "); say_dec((i64)g_w50_dsbn[3]); say(" of "); say_dec((i64)g_w50_dsbn[2]); say(", other "); say_dec((i64)g_w50_dsbn[5]); say(" of "); say_dec((i64)g_w50_dsbn[4]); say(", not readable "); say_dec((i64)g_w50_dsbn[6]); say("\n"); }
    if (g_w50_upv) { say("  n245 UPVER (--ngf-mem-upver "); say_dec(g_w50_upv); say(", dev): span same-epoch hits checked "); say_dec((i64)g_w50_upvn[0]); say(", MISMATCHES (game rewrote the range after the epoch's first upload) "); say_dec((i64)g_w50_upvn[1]); say(" ("); say_dec((i64)(g_w50_upvn[2] >> 10)); say(" KB), re-uploaded "); say_dec((i64)g_w50_upvn[3]); say(", bytes hashed "); say_dec((i64)(g_w50_upvn[4] >> 20)); say(" MB\n"); }
    if (g_w50_sfv) { say("  w50 SFVERIFY (--ngf-c5-sfverify, dev): same-flip hits verified "); say_dec((i64)g_w50_sfvn[0]); say(", MISMATCHES (rewritten within the flip, copied again) "); say_dec((i64)g_w50_sfvn[1]); say(" ("); say_dec((i64)(g_w50_sfvn[2] >> 10)); say(" KB), small ranges hashed "); say_dec((i64)g_w50_sfvn[3]); say("\n"); }
    if (g_w50_sfd) { say("  w50 SFDEDUP (--ngf-c5-sfdedup, dev): same-flip copies bound again without hashing "); say_dec((i64)g_w50_sfdn[0]); say(", MB not hashed "); say_dec((i64)(g_w50_sfdn[1] >> 20)); say("\n"); }
    { say("  w50 BWSITE: BUFFER_WRITE MB by site - c5 ring copy "); for (int q = 0; q < 8; q++) { static const char *const nm_[8] = {"", ", c5 circ-table ", ", immut ", ", c5 other ", ", span complement ", ", pt span ", ", tables ", ", cefill "}; say(nm_[q]); say_dec((i64)(g_w50_bws[q] >> 20)); } say("\n"); }
    if (g2s_diag_bigpos[0]) { say("  w50 BIGPOS (--ngf-diag-bigpos, dev): VS translations given vertex-index positions "); say_dec((i64)g2s_diag_bigpos_n); say("\n"); }
    if (g_w50_dfbk) { say("  w50 DFBK (--ngf-c5-dfbk): draws sampling their own pass's depth twin: depth copies "); say_dec((i64)g_w50_dfbk_n[0]); say(", bindings rebound to the copy "); say_dec((i64)g_w50_dfbk_n[1]); say(", not resolved "); say_dec((i64)g_w50_dfbk_n[2]); say(", reused (no depth write since the copy) "); say_dec((i64)g_w50_dfbk_n[3]); say("; read-only samplers: pass splits "); say_dec((i64)g_w50_dfbk_n[4]); say(", no split needed "); say_dec((i64)g_w50_dfbk_n[5]); say("\n"); }
    say("  w50 OPVAL: stencil REPLACE draws with test value != op value: exact (op value used as the reference) "); say_dec((i64)g_w50_opval_n[0]); say(", left with the test value (both values used) "); say_dec((i64)g_w50_opval_n[1]); say(g_w50_opval ? " (--ngf-c5-stencil-opval ON)\n" : " (option OFF: counted only)\n");
    w50_dr_report();
    w50_rm_report();
    w50_shot_report();   /* w50 SHOT (dev) */
    w1d_report();   /* w1 DIAG (dev): prints nothing when off */
    if (N420_REC()) {   /* n465 (agent GROUND): light statistics feedback, kept in memory during the run */
        say("  n465 LSSUM: flip calls recorded "); say_dec((i64)g_n465_n); say(", statistics label writes "); say_dec((i64)g_n465_lbl); say(", of those with NO new statistics landing since the previous label write (stale) "); say_dec((i64)g_n465_stale);
        say("; new-tag landings by the early path "); say_dec((i64)g_n465_new[0]); say(", by the frame path "); say_dec((i64)g_n465_new[1]); say("; stale at flips:"); for (u32 i = 0; i < g_n465_stale && i < N465_S; i++) { say(" "); say_dec((i64)g_n465_sf[i]); } say("\n");
        for (u32 i = 0; i < g_n465_n; i++) { const N465R *r = &g_n465_r[i];
            say("n465 R "); say_dec((i64)r->flip); say(" "); say_dec((i64)r->lights); say(" "); say_dec((i64)r->kept); say(" "); say_dec((i64)r->expect); say(" "); say_dec((i64)r->nz); say(" "); say_dec((i64)r->pixsum); say(" "); say_dec((i64)r->cut);
            say(" "); say_dec((i64)r->mxtag); say(" "); say_dec((i64)r->stale); say(" "); say_dec((i64)r->lbl); say(" "); say_dec((i64)r->lh); say(" "); say_dec((i64)r->us); { const u32 *p_ = g_n465_p[r->flip & (N465_N - 1)]; say(" P "); say_dec((i64)p_[0]); say(" "); say_dec((i64)p_[1]); say(" "); say_dec((i64)p_[2]); } say("\n"); } }
    if (g_w50_el) { u64 en_ = 0, es_ = 0; if (g_nr_vk) udr_early_stats(g_nr_vk, &en_, &es_);   /* w50 EARLYLBL */
        say("  w50 EARLYLBL (--ngf-early-label, dev, level "); say_dec(g_w50_el); say("): split points noted "); say_dec((i64)g_w50_eln_[0]); say(", splits emitted "); say_dec((i64)g_w50_eln_[1]);
        say(" (frames with a split "); say_dec((i64)g_w50_eln_[4]); say("), refused - game memory written before the point "); say_dec((i64)g_w50_eln_[2]); say(", at the frame end "); say_dec((i64)g_w50_eln_[3]);
        say(", table overflow "); say_dec((i64)g_w50_eln_[5]); say("; level 3 split-point write-backs "); say_dec((i64)g_w50_eln_[6]); say(" (refused - a piece deferred "); say_dec((i64)g_w50_eln_[7]); say(")"); say("; backend early tags "); say_dec((i64)en_); say(" (submissions ended early "); say_dec((i64)es_); say(")");
        if (g_ngf_s4) { u64 ec_[4]; s4_el_counts(ec_); say("; S4 records marked early "); say_dec((i64)ec_[0]); say(", written early "); say_dec((i64)ec_[1]); say(", early steps held behind an older frame "); say_dec((i64)ec_[2]); say(", waits for the split-point write-back "); say_dec((i64)ec_[3]); }
        say("\n"); }
    say("  n233 TWINX: "); say(g_w50_twx ? "ON" : "off"); say(" - twin / storage-alias reads decided at execution: alternatives made "); say_dec((i64)g_w50_twxn[0]); say(", no free slot "); say_dec((i64)g_w50_twxn[1]); say("\n");
    say("  n234 D16STG: "); say(g_ngf_c5_d16stg ? "ON" : "off"); say(" - D16 twin copies let through by the 2-byte staging size "); say_dec((i64)g_n234_d16stg_n); say("\n");   /* n234 (audit w2 D16STG) */
    say("  n231 VIEWDEFER: image views evicted while possibly in use, destroyed after their submission completed "); say_dec((i64)udr_view_deferred); say("\n");
    { static const char *const nm_[8] = {"fresh (pre-command buffer)", "buffer writes in order", "image writes", "GPU buffer copies", "in-order <=4 KB", "<=64 KB", "<=1 MB", ">1 MB"};
      say("  n269 UPSTAT upload paths (MB / ops):"); for (u32 k = 0; k < 8; k++) { say(" "); say(nm_[k]); say(" "); say_dec((i64)(udr_upb[k] >> 20)); say(" / "); say_dec((i64)udr_upn[k]); say(k < 7 ? ";" : "\n"); } }
    if (g_w50_fup) { say("  w50 FRESHUP (--ngf-up-fresh, dev): small fresh-ring uploads at the start of their submission "); say_dec((i64)udr_fup_n); say(", submissions carrying them "); say_dec((i64)udr_fup_sub); say(", bytes "); say_dec((i64)udr_fup_bytes); say("\n");
        say("  n269 COPYENG: level "); say_dec((i64)udr_ce_on); say(", transfer family "); say_dec((i64)udr_ce_fam); say(", copy-engine submissions "); say_dec((i64)udr_ce_subs); say(", fallback "); say_dec((i64)udr_ce_fallback); say("\n"); }
    if PF_LBL() { say("  n407 PERF label points (0x7f1 / 0x7f7): chunks with a CPU-read label noted "); say_dec((i64)g_pf_lbln[0]); say(", label chunks given a point "); say_dec((i64)g_pf_lbln[1]); say(", label chunks without (no point) "); say_dec((i64)g_pf_lbln[2]); say(", table full "); say_dec((i64)g_pf_lbln[3]); say("\n"); }
    if PF_BULK() say("  n407 PERF bulk classes up to 128 MB (0x7f6 / 0x7f7): ON\n");
    if (g_ngf_c5_probeps == 0x7fa || g_ngf_c5_probeps == 0x7fb || N420_DZ()) { say(g_ngf_c5_probeps != 0x7fb ? "  n411 PERF depth-copy route (0x7fa): pairs through the full-screen pass " : "  n411 PERF depth-copy route VERIFY (0x7fb, old route kept): pairs through the pass (always 0 here) "); say_dec((i64)udr_dz_n[0]);
        say(", depth image->buffer without a partner in the batch (old route) "); say_dec((i64)udr_dz_n[1]); say(", format pair not covered (old route) "); say_dec((i64)udr_dz_n[2]); say(", mip / usage / size not covered (old route) "); say_dec((i64)udr_dz_n[3]);
        say(", pass not possible (old route) "); say_dec((i64)udr_dz_n[4]); say("\n");
        if (g_ngf_c5_probeps == 0x7fb) { say("  n411 PERF VERIFY: D32F->R32F compares "); say_dec((i64)udr_dz_n[5]); say(" (texels "); say_dec((i64)udr_dz_n[8]); say(") MISMATCHED TEXELS "); say_dec((i64)udr_dz_mis(0));
            say(" | D16->R16 compares "); say_dec((i64)udr_dz_n[6]); say(" (texels "); say_dec((i64)udr_dz_n[9]); say(") MISMATCHED TEXELS "); say_dec((i64)udr_dz_mis(1)); say(" | pairs not compared "); say_dec((i64)udr_dz_n[7]);
            say(" | control (pass result against a constant image; must be near its texels): R32F "); say_dec((i64)udr_dz_mis(2)); say(" of "); say_dec((i64)udr_dz_n[10]); say(", R16 "); say_dec((i64)udr_dz_mis(3)); say(" of "); say_dec((i64)udr_dz_n[11]); say("\n"); } }
    if (g_ngf_c5_probeps == 0x7f8 || g_ngf_c5_probeps == 0x7f9) { say(g_ngf_c5_probeps == 0x7f8 ? "  n408 PERF write-back skip (0x7f8): passes using the rule " : "  n408 PERF write-back skip VERIFY (0x7f9, nothing skipped): passes using the rule "); say_dec((i64)g_pf_wb[10]); say(", rule dropped (old pieces) "); say_dec((i64)g_pf_wb[11]);
        say(", ranges left out "); say_dec((i64)g_pf_wb[0]); say(" ("); say_dec((i64)(g_pf_wb[1] >> 20)); say(" MB), pieces placed "); say_dec((i64)g_pf_wb[8]); say(", pieces marked skippable "); say_dec((i64)g_pf_wb[2]); say(" ("); say_dec((i64)(g_pf_wb[3] >> 20));
        say(" MB), marked pages drained "); say_dec((i64)g_pf_wb[4]); say(", flagged changed by the GPU compare "); say_dec((i64)g_pf_wb[5]); say(", not fitting the arena "); say_dec((i64)g_pf_wb[9]); say(", MISMATCHES (marked pages that changed game memory) "); say_dec((i64)g_pf_wb[6]); say(" ("); say_dec((i64)g_pf_wb[7]); say(" bytes)\n"); }
    if (udr_async_readback) { say("  w50 ARB (--ngf-async-readback): image read-backs without a GPU drain "); say_dec((i64)udr_async_rb_n); say("\n"); }
    say("  n286 TILEPITCH (E6 t143 port: the game's own pitch for linear-aligned level-0 surfaces): surfaces whose pitch was kept "); say_dec((i64)udr_tile_given_n); say(udr_tile_given_pitch ? " (on)\n" : " (OFF: --ngf-tile-roundpitch)\n");
    say("  n280 MKSPLIT (marker after records that followed a FLUSH): markers "); say_dec((i64)udr_mk_stat[0]); say(", found a command buffer recording "); say_dec((i64)udr_mk_stat[1]); say(", split submits "); say_dec((i64)udr_mk_stat[2]); say(", deferred to a pass end "); say_dec((i64)udr_mk_stat[3]); say(udr_mk_split ? " (fix ON)" : " (fix OFF: --ngf-mk-nosplit)"); if (g_n280_inj) { say("; TEST --ngf-mk-inject barriers "); say_dec((i64)g_n280_injn); } say("\n");
    if (udr_opprof_on || g_w50_opw) { u64 tot = 0; for (int i = 0; i < 128; i++) tot += udr_opprof_t[i]; u64 cps = g_ngf_cps ? g_ngf_cps : 1; say("  w50 UDR-OPPROF: backend ms by IR op (whole run; op: ms, records):");
        for (int r = 0; r < 40; r++) { int b = -1; for (int i = 0; i < 128; i++) if (udr_opprof_t[i] && (b < 0 || udr_opprof_t[i] > udr_opprof_t[b])) b = i; if (b < 0) break;
            say(" | op "); say_dec(b); say(": "); say_dec((i64)(udr_opprof_t[b] * 1000 / cps)); say(" ms, "); say_dec((i64)udr_opprof_n[b]); udr_opprof_t[b] = 0; }
        say(" | total "); say_dec((i64)(tot * 1000 / cps)); say(" ms\n"); }
    if (g_w50_dcbx) { say("  w50 DCBX (--ngf-s3-dcbx): draw buffers executed at their own submit position "); say_dec((i64)g_w50_dcbx_n); say("\n"); }
    if (g_w50_ys) { say("  w50 YIELD-SITES (--ngf-yield-sites): sched_yield calls on 'main' "); say_dec((i64)g_w50_ysmain); say(", by call site (return address):");
        for (int r = 0; r < 12; r++) { int b = -1; for (int j = 0; j < 64; j++) if (g_w50_ysn[j] && (b < 0 || g_w50_ysn[j] > g_w50_ysn[b])) b = j; if (b < 0) break;
            u64 a = g_w50_ysa[b]; say(" | "); if (a >= (u64)g_eboot.base && a < (u64)g_eboot.base + g_eboot.size) { say("eboot+"); say_hex(a - (u64)g_eboot.base); } else say_hex(a);
            say(" "); say_dec((i64)g_w50_ysn[b]); g_w50_ysn[b] = 0; }
        say("\n"); }
    if (g_ngf_c5_chunk) { say("  w50 CHUNK (--ngf-c5-chunk "); say_dec((i64)g_ngf_c5_chunk); say("): extra GPU submissions at pass boundaries "); say_dec((i64)g_w50_nck); say("\n"); }
    if (g_ngf_c5_rtfwd) { say("  w50 RTFWD (--ngf-c5-rtfwd): alias -> registry colour target copies before a pass "); say_dec((i64)g_w50_rf[0]); say(", not copied: alias smaller than the pass ");
        say_dec((i64)g_w50_rf[2]); say(", other format "); say_dec((i64)g_w50_rf[1]); say(", alias entry gone "); say_dec((i64)g_w50_rf[3]); say("\n"); }
    say("  w8 GEOCNT: draws reading past the index buffer size with --ngf-c5-ibsize off (PS4 reads 0) "); say_dec((i64)g_w8_geo_n[0]); say(" ("); say_dec((i64)g_w8_geo_n[1]); say(" indices); indexed quad lists drawn as plain triangle lists (--ngf-c5-quadx off) "); say_dec((i64)g_w8_geo_n[2]); say("; auto quad lists left as triangles "); say_dec((i64)g_c5_n[C5R_QUADF]); say("\n");   /* audit w8 GEOCNT */
    say("  w8 BLENDFMT: colour attachments built with blending asked on a format without blend support "); say_dec((i64)udr_blendfmt_n[0]); say(", built with blending off (--ngf-blend-fmt) "); say_dec((i64)udr_blendfmt_n[1]); say("\n");   /* audit w8 BLENDFMT */
    if (g_w50_dfbk) { say("  w8 DFBKDCL: carried depth / stencil clears into the DFBK snapshot target while it was clean "); say_dec((i64)g_w8_dcl_n[0]); say(", marked dirty (--ngf-c5-dfbk-dcl) "); say_dec((i64)g_w8_dcl_n[1]); say("\n"); }   /* audit w8 DFBKDCL */
    if (g_ngf_c5_probeps == 0x87b || N468_ON()) { say("  n461 LWX-STORAGE (0x87b / combined): storage bindings left on their alias "); say_dec((i64)g_n461_st); say("\n"); }
    say("  n432 MRT-LASTWRITER (0x882 = off: "); say(g_ngf_c5_probeps == 0x882 ? "off" : "ON"); say("): notes for colour targets 4-7 "); say_dec((i64)g_n432_n); say("\n");
    say("  w13 HAIRDEPTH: "); say(g_w13_daf == 1 ? "ON" : g_w13_daf == 2 ? "measure" : "off"); say(" - alias->depth forwards "); say_dec((i64)g_w13_n[0]); say(" (main-size "); say_dec((i64)g_w13_n[1]);
    say("), seeds "); say_dec((i64)g_w13_n[2]); say(", refused "); say_dec((i64)(g_w13_n[3] + g_w13_n[4] + g_w13_n[5])); say(" (format / layout / size "); say_dec((i64)g_w13_n[3]); say(", staging "); say_dec((i64)g_w13_n[4]);
    say(", alias not seeded "); say_dec((i64)g_w13_n[5]); say("); record-order forwards superseded "); say_dec((i64)g_w13_n[6]); say(", TWINSYNC seeds skipped (alias current) "); say_dec((i64)g_w13_n[7]);
    say("; twin uses after an alias write with no forward "); say_dec((i64)g_w13_n[8]); say(" (main-size "); say_dec((i64)g_w13_n[9]); say("), forwards from a tracked alias by the record-order path "); say_dec((i64)g_w13_n[10]);
    say(", TWINSYNC seeds of a tracked alias "); say_dec((i64)g_w13_n[11]); say(" | record-order twin-fwd into main-size twins: decided "); say_dec((i64)g_w13_tw[0]); say(", made "); say_dec((i64)g_w13_tw[1]);
    say(", vetoed by TWFX "); say_dec((i64)g_w13_tw[2]); say("; twin-fwd on a record that opened no pass (never run, all sizes) "); say_dec((i64)g_w13_tw[3]); say("\n");   /* audit w13 HAIRDEPTH */
    if (g_w8_storrt) { say("  w8 STORRT (--ngf-c5-stor-rtview, dev): storage writes bound to the registered colour target itself: same format "); say_dec((i64)g_w8_storrt_n[0]); say(", through a view of the T# format "); say_dec((i64)g_w8_storrt_n[1]); say("; left to the alias path (size / format class / family) "); say_dec((i64)g_w8_storrt_n[2]); say("; backend images given storage usage through a compatible format "); say_dec((i64)udr_stor_ext_n[0]); say(", views with a narrowed usage "); say_dec((i64)udr_stor_ext_n[1]); say("\n"); }   /* audit w8 STORRT */
    if (g_w50_rdn) { say("  w50 RT-AFTER-ALIAS (measurement): colour-target uses of the registry image while the last writer of the memory was an alias, total ");
        say_dec((i64)g_w50_rdt); say(" (count x base: registry fmt w x h <- alias fmt w x h):");
        for (u32 i = 0; i < g_w50_rdn; i++) { char t[20]; say(" | "); say_dec((i64)g_w50_rd[i].n); say(" x 0x"); nsh_hex16(t, g_w50_rd[i].base); say(t); say(": "); say_dec(g_w50_rd[i].rf); say(" "); say_dec(g_w50_rd[i].rw); say("x"); say_dec(g_w50_rd[i].rh);
            say(" <- "); say_dec(g_w50_rd[i].af); say(" "); say_dec(g_w50_rd[i].aw); say("x"); say_dec(g_w50_rd[i].ah); }
        say("\n"); }
    if (!g_w50_sxn) return;
    say("  w50 STORAGE-OVER-RT (measurement): storage writes at a registered render target (count x base: target fmt -> storage fmt, storage w x h / target w x h, cs):");
    for (u32 i = 0; i < g_w50_sxn; i++) { char t[20]; say(" | "); say_dec((i64)g_w50_sx[i].n); say(" x 0x"); nsh_hex16(t, g_w50_sx[i].base); say(t); say(": "); say_dec(g_w50_sx[i].rf); say(" -> "); say_dec(g_w50_sx[i].sf);
        say(", "); say_dec(g_w50_sx[i].w); say("x"); say_dec(g_w50_sx[i].h); say(" / "); say_dec(g_w50_sx[i].rw); say("x"); say_dec(g_w50_sx[i].rh); say(g_w50_sx[i].cs ? " cs" : " draw"); }
    say("\n");
}
/* w50 VSDUMP (--ngf-diag-vsdump SKIP, dev, OFF; with --ngf-c5-probe-ps): for the probed PS's draws number SKIP+1 .. SKIP+3, every buffer
   binding of the VS and the PS (stage, origin, V# and up to 16 KB of the bytes at record time) -> captures/w50_vsdump.txt, for an offline
   model of the VS (are the strands' clip positions degenerate?). Measurement only. */
static u32 g_w50_vsd, g_w50_vsdn, g_w50_vsdst = ~0u; static void *g_w50_vsdh; static volatile u32 g_w50_vsdl;
static void w50_vsd_hex(char *t, u32 v) { for (int i = 7; i >= 0; i--) { t[i] = "0123456789abcdef"[v & 15]; v >>= 4; } t[8] = 0; }
static void w50_vsd_bind(const NgfC5W *cw, const NshVar *x, u32 j, const u32 *w, u32 dw) {
    if (g_w50_vspos && (u32)g_c5_fl != g_w50_vsparm) return;   /* w50 VSPOS: dump the armed frame's draws (same records the GPU capture sees) */
    while (__atomic_exchange_n(&g_w50_vsdl, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    (void)cw; if (x->stage == UDRC_VS && g_w50_vsdst != UDRC_VS) g_w50_vsdn++; g_w50_vsdst = x->stage;
    if (g_w50_vsdn <= g_w50_vsd - 1 || g_w50_vsdn > g_w50_vsd + 2) { __atomic_store_n(&g_w50_vsdl, 0, __ATOMIC_RELEASE); return; }
    if (!g_w50_vsdh) { char p[300]; u32 m = 0; for (const char *q = g_cap_dir; *q && m < 250; q++) p[m++] = *q; for (const char *q = "/w50_vsdump.txt"; *q; q++) p[m++] = *q; p[m] = 0; g_w50_vsdh = plat_open_write(p); }
    if (g_w50_vsdh) { char L[200], t[12]; u32 k = 0; const NshOrg *o = &x->org[j];
        u64 ba = (u64)w[0] | ((u64)(w[1] & 0xFFF) << 32); u32 stride = dw >= 4 ? (w[1] >> 16) & 0x3FFF : 0; u64 bytes = dw >= 4 ? (stride ? (u64)stride * w[2] : w[2]) : 256; if (dw < 4) ba = ((u64)w[0] | (u64)w[1] << 32) & 0xFFFFFFFFFFFFull; if (bytes > 16384) bytes = 16384;
        u32 v[12] = {g_w50_vsdn, x->stage, j, x->b_type[j], o->src, o->kind, o->reg, o->dwords, o->table_dword, x->prog < NSH_PROG_N ? (u32)g_nsh_prog[x->prog].addr : 0, (u32)bytes, x->b_binding[j]};
        const char *nm[12] = {"D ", " stage ", " b ", " type ", " src ", " kind ", " reg ", " dwords ", " tdw ", " code ", " bytes ", " vkb "};
        for (int i = 0; i < 12; i++) { for (const char *q = nm[i]; *q; q++) L[k++] = *q; w50_vsd_hex(t, v[i]); for (int c = 0; c < 8; c++) L[k++] = t[c]; }
        for (const char *q = " V#"; *q; q++) L[k++] = *q; for (u32 i = 0; i < 4; i++) { L[k++] = ' '; w50_vsd_hex(t, w[i]); for (int c = 0; c < 8; c++) L[k++] = t[c]; }
        L[k++] = '\n'; L[k] = 0; plat_write(g_w50_vsdh, L);
        { u64 fb = stride ? (u64)stride * w[2] : w[2];   /* w50: a full-screen per-pixel buffer (1920 x 1080 dwords, e.g. the hair list heads): non-default words and where */
          if (fb == 1920ull * 1080 * 4 && mem_ok(ba, fb)) { const u32 *m = (const u32 *)ba; u32 d0 = m[0], n = 0, x0 = ~0u, x1 = 0, y0 = ~0u, y1 = 0, ns = 0; char R[200];
            for (u32 i = 0; i < 1920u * 1080; i++) if (m[i] != d0) { u32 x = i % 1920, y = i / 1920; n++; if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y;
                if (ns < 24 && (n % 16) == 1) { u32 rk = 0; const char *q = " @"; while (*q) R[rk++] = *q++; w50_vsd_hex(t, i); for (int c = 0; c < 8; c++) R[rk++] = t[c]; R[rk++] = '='; w50_vsd_hex(t, m[i]); for (int c = 0; c < 8; c++) R[rk++] = t[c]; R[rk] = 0; plat_write(g_w50_vsdh, R); ns++; } }
            u32 v2[6] = {d0, n, x0, x1, y0, y1}; const char *nm2[6] = {"\nFULLSCREEN default ", " differing ", " x ", "..", " y ", ".."}; u32 rk = 0;
            for (int i = 0; i < 6; i++) { for (const char *q = nm2[i]; *q; q++) R[rk++] = *q; w50_vsd_hex(t, v2[i]); for (int c = 0; c < 8; c++) R[rk++] = t[c]; } R[rk++] = '\n'; R[rk] = 0; plat_write(g_w50_vsdh, R); } }
        if (ba && bytes >= 4 && mem_ok(ba, bytes)) { const u32 *m = (const u32 *)ba; char R[8 * 9 + 2]; for (u32 i = 0; i < bytes / 4; i += 8) { u32 rk = 0; for (u32 c = 0; c < 8 && i + c < bytes / 4; c++) { w50_vsd_hex(t, m[i + c]); for (int q = 0; q < 8; q++) R[rk++] = t[q]; R[rk++] = ' '; } R[rk++] = '\n'; R[rk] = 0; plat_write(g_w50_vsdh, R); } }
        else plat_write(g_w50_vsdh, "(not readable)\n");
        if (g_w50_vsdn == g_w50_vsd + 2 && j + 1 >= x->nbind && x->stage == UDRC_PS) { plat_close(g_w50_vsdh); g_w50_vsdh = 0; g_w50_vsd = 0; say("  w50 VSDUMP: captures/w50_vsdump.txt written\n"); } }
    __atomic_store_n(&g_w50_vsdl, 0, __ATOMIC_RELEASE);
}
/* w50 IDXDUMP (--ngf-diag-idxdump SKIP, dev, OFF; with --ngf-c5-probe-ps): the index data of the probed PS's draws SKIP+1 .. SKIP+3 as the
   game holds it at record time, with the path NGF takes (IMMUT pool copy or ring copy) -> captures/w50_idxdump.txt. Measurement only. */
static u32 g_w50_idd, g_w50_iddn; static volatile u32 g_w50_iddl;
static void w50_idx_dump(u64 a, u32 count, u32 isz, int immut, u64 off, u32 kind) {
    while (__atomic_exchange_n(&g_w50_iddl, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    u32 n = ++g_w50_iddn;
    if (n >= g_w50_idd && n <= g_w50_idd + 2) {
        char p[300]; u32 m = 0; for (const char *q = g_cap_dir; *q && m < 250; q++) p[m++] = *q; for (const char *q = "/w50_idxdump.txt"; *q; q++) p[m++] = *q; p[m] = 0;
        static void *h; if (!h) h = plat_open_write(p);
        if (h) { char L[160], t[12]; u32 k = 0; u32 v[6] = {n, count, isz, (u32)immut, (u32)off, kind}; const char *nm[6] = {"I ", " count ", " isz ", " immut ", " off ", " kind "};
            for (int i = 0; i < 6; i++) { for (const char *q = nm[i]; *q; q++) L[k++] = *q; w50_vsd_hex(t, v[i]); for (int c = 0; c < 8; c++) L[k++] = t[c]; }
            for (const char *q = " addr "; *q; q++) L[k++] = *q; w50_vsd_hex(t, (u32)(a >> 32)); for (int c = 0; c < 8; c++) L[k++] = t[c]; w50_vsd_hex(t, (u32)a); for (int c = 0; c < 8; c++) L[k++] = t[c];
            L[k++] = '\n'; L[k] = 0; plat_write(h, L);
            u32 nb = count * isz; if (nb > 32768) nb = 32768;
            if (a && nb && mem_ok(a, nb)) { const u32 *mm = (const u32 *)a; char R[8 * 9 + 2]; for (u32 i = 0; i < nb / 4; i += 8) { u32 rk = 0; for (u32 c = 0; c < 8 && i + c < nb / 4; c++) { w50_vsd_hex(t, mm[i + c]); for (int q = 0; q < 8; q++) R[rk++] = t[q]; R[rk++] = ' '; } R[rk++] = '\n'; R[rk] = 0; plat_write(h, R); } }
            else plat_write(h, "(not readable)\n");
            if (n == g_w50_idd + 2) { plat_close(h); h = 0; say("  w50 IDXDUMP: captures/w50_idxdump.txt written\n"); } } }
    __atomic_store_n(&g_w50_iddl, 0, __ATOMIC_RELEASE);
}
/* w50 VSPOS (dev): record-time CB words (first 256 bytes) of the captured VS's draws in the frames around the armed one -> captures/w50_vscb.txt */
static void *g_w50_vscbh; static volatile u32 g_w50_vscbl; static u32 g_w50_vscbn;
static void w50_vscb(const NshVar *x, u32 j, const u32 *w) {
    u32 fl = (u32)g_c5_fl; if (!g_w50_vsparm || fl + 1 < g_w50_vsparm || fl > g_w50_vsparm + 1 || g_w50_vscbn > 400) return;
    if (x->stage != UDRC_VS || x->prog >= NSH_PROG_N || g_nsh_prog[x->prog].addr != g2s_diag_bigpos[0] || x->org[j].kind != 2) return;
    u64 ba = (u64)w[0] | ((u64)(w[1] & 0xFFF) << 32); if (!mem_ok(ba, 256)) return;
    while (__atomic_exchange_n(&g_w50_vscbl, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    if (!g_w50_vscbh) { char p[300]; u32 m = 0; for (const char *q = g_cap_dir; *q && m < 250; q++) p[m++] = *q; for (const char *q = "/w50_vscb.txt"; *q; q++) p[m++] = *q; p[m] = 0; g_w50_vscbh = plat_open_write(p); }
    if (g_w50_vscbh) { char L[64 * 9 + 64], t[12]; u32 k = 0; const u32 *m = (const u32 *)ba; g_w50_vscbn++;
        for (const char *q = "C "; *q; q++) L[k++] = *q; w50_vsd_hex(t, fl); for (int c = 0; c < 8; c++) L[k++] = t[c]; L[k++] = ' ';
        w50_vsd_hex(t, w[0]); for (int c = 0; c < 8; c++) L[k++] = t[c];
        for (u32 i = 0; i < 64; i++) { L[k++] = ' '; w50_vsd_hex(t, m[i]); for (int c = 0; c < 8; c++) L[k++] = t[c]; }
        L[k++] = '\n'; L[k] = 0; plat_write(g_w50_vscbh, L); }
    __atomic_store_n(&g_w50_vscbl, 0, __ATOMIC_RELEASE);
}
static u64 g_w50_tua[8]; static u32 g_w50_tun; static u32 g_w50_sft_a, g_w50_sft_b;   /* w50 TEXUSE (--ngf-diag-texuse A,B,..., dev, OFF): which shaders sample these texture addresses */
static int w10_gpuw(u64 base); static int w10_view_compat(u32 a, u32 b);   /* audit w10 BIND (below c5_fmt_view_ok) */
/* REGRESSION GUARD D1a: square dust / wrong streamed textures. Cause: GPU-written read source above 16 MB marked and the whole pool copy refused. Fixed: n307/n309. Check lodge_cut before changing this (guards.py). */
/* REGRESSION GUARD D1b: no dust motes in light shafts. Cause: 61-79 MB pool copy cut at the 16 MB copy size. Fixed: n308. Check lodge_cut before changing this (guards.py). */
/* REGRESSION GUARD C: hair goes dark / dissolves. Cause: hair lists bound at 16 MB instead of 166 / 83 MB; re-opened by n313. Fixed: n489 (0x8d1). Check beth_cut before changing this (guards.py). */
/* REGRESSION GUARD HD: Hannah see-through hair. Cause: depth forward of the hair merge refused by a missing type check. Fixed: n420 (0x87b). Check beth_cut before changing this (guards.py). */
/* REGRESSION GUARD H1: hair of Dr Hill / Sam as spikes. Cause: draws fell back to a pipeline with the wrong vertex formats (append counter unresolved). Fixed: n64 (--ngf-shape-unk 1). Check hill_cut before changing this (guards.py). */
/* REGRESSION GUARD TX1: texture upload torn by a concurrent game write. Cause: content hashed once only. Fixed: n229. Check lodge_cut before changing this (guards.py). */
static void c5_bind(NgfC5W *cw, const NshVar *x, u32 j, int r, const u32 *w, u32 dw) {
    if (cw->bad) return;
    if (g_w50_tun && w && dw >= 8 && nsh_use_of(x->b_type[j]) != 2) { u64 tb = ((u64)w[0] | ((u64)(w[1] & 0xFF) << 32)) << 8;
        for (u32 q = 0; q < g_w50_tun; q++) if (tb == g_w50_tua[q]) { static volatile u32 s_tu; if (__atomic_add_fetch(&s_tu, 1, __ATOMIC_RELAXED) <= 120) { char t[20];
            say("  w50 TEXUSE 0x"); nsh_hex16(t, tb); say(t + 4); say(" ps 0x"); nsh_hex16(t, cw->ps); say(t + 6); say(" binding "); say_dec(j); say(" C5 flip "); say_dec((i64)g_c5_fl); say("\n"); } } }
    if (g_w50_vspos && w && dw >= 4) w50_vscb(x, j, w);   /* w50 VSPOS (dev) */
    if (g_w50_vsd && g_ngf_c5_probeps && cw->ps == g_ngf_c5_probeps && w && dw >= 2 && nsh_use_of(x->b_type[j]) == 2) w50_vsd_bind(cw, x, j, w, dw);   /* w50 VSDUMP (dev) */
    if (g_ngf_rtrb && w && dw >= 4) rtrb_bind_note(w, dw, x->b_type[j]);   /* w50 X1: does a later pass read the read-back targets' memory? */
    if (g_ngf_c5_probeps && cw->ps == g_ngf_c5_probeps && w && dw >= 4 && nsh_use_of(x->b_type[j]) == 2) { static volatile u32 s_nb; if (__atomic_add_fetch(&s_nb, 1, __ATOMIC_RELAXED) <= 200) {   /* w50 PSPROBE buffers */
        char t[20]; u64 ba = (u64)w[0] | ((u64)(w[1] & 0xFFF) << 32); u32 stride = (w[1] >> 16) & 0x3FFF;
        say("  w50 PSPROBE-BUF binding "); say_dec(j); say(" type "); say_dec(x->b_type[j]); say(" r "); say_dec(r); say(" src "); say_dec(x->org[j].src); say(" V#"); for (u32 q = 0; q < 4; q++) { say(" "); nsh_hex16(t, w[q]); say(t + 8); }
        say(" | base 0x"); nsh_hex16(t, ba); say(t); say(" stride "); say_dec(stride); say(" records "); say_dec(w[2]);
        { u32 nd = (stride == 16 && w[2] >= 100 && w[2] <= 512) ? 48 : 8;   /* a bone palette (174 x 16 B): its first 4 matrices */
          if (ba && mem_ok(ba, nd * 4)) { say(" | mem"); for (u32 q = 0; q < nd; q++) { say(q % 12 ? " " : " / "); nsh_hex16(t, ((const u32 *)ba)[q]); say(t + 8); } } }
        say("\n"); } }
    if (r == DR_NA && g_ngf_c5_append && x->org[j].src == UDR_SRC_GDS && g_c5_ctr && cw->nb < C5_LB) {   /* w60_163: an append site -> NGF's counter buffer */
        UdrBinding b; h_memset(&b, 0, sizeof b); b.type = x->b_type[j]; b.id = g_c5_ctr; b.offset = 0; b.range = C5_CTR_BYTES; b.binding = x->b_binding[j];
        cw->src[cw->nb] = 0; cw->srcn[cw->nb] = 0; cw->sn[cw->nb] = 0; cw->b[cw->nb++] = b; c5_cnt(C5R_APPB, 1); return; }
    if (r != DR_OK && r != DR_CE) { cw->bad = C5R_UNRES; cw->miss = 0xDC0000000000ull | (u64)(u32)r << 24 | (u64)j << 16 | (u64)(x->b_type[j] & 0xFF) << 8 | (u64)(nsh_use_of(x->b_type[j]) & 0xFF);
        static volatile u32 s_nu; if (__atomic_add_fetch(&s_nu, 1, __ATOMIC_RELAXED) <= 12) { char t[20]; say("  NGF C5 unresolved binding: code 0x"); nsh_hex16(t, x->prog < NSH_PROG_N ? g_nsh_prog[x->prog].addr : 0); say(t);
            say(" binding "); say_dec((i64)j); say(" of "); say_dec((i64)x->nbind); say(" result "); say_dec((i64)r); say(" src "); say_dec((i64)x->org[j].src); say(" reg "); say_dec((i64)x->org[j].reg);
            say(" table dword "); say_dec((i64)x->org[j].table_dword); say(" dwords "); say_dec((i64)x->org[j].dwords); say(" type "); say_dec((i64)x->b_type[j]); say("\n"); }   /* w60_155 */
        return; }   /* w60_154 diag: miss = 0xDC | result code | binding | type | use */
    if (r == DR_CE) cw->ce = 1;
    if (cw->nb >= C5_LB) { cw->bad = C5R_BFULL; return; }
    u32 type = x->b_type[j]; UdrBinding b; h_memset(&b, 0, sizeof b);
    if (nsh_use_of(type) != 2) {
#if NGF_PROF   /* w50 P70: [21] image binding lookups (resolve + aliases + twins), [22] fresh path */
        u64 p70a_ = __builtin_ia32_rdtsc();
#endif
        NshDc e; u32 reg; W47RkT *rkt = 0; W47RkE *rke = 0; int w47rk = g_w47_rk_on ? w47_rk_get(cw, type, w, dw, &rkt, &rke) : -1;   /* w47 RCACHE (--ngf-c5-rcache, dev, OFF) */
        if (w47rk == 1) { e.b = rke->b; reg = rke->reg; } else {   /* w47 RCACHE hit: the memoised result of the lookups below */
        nsh_dc_resolve(type, w, dw, &e); reg = e.b.id;
        if (e.b.id && (type == UDR_BIND_SAMPLED_IMAGE || type == UDR_BIND_COMBINED)) {   /* audit w10 VIEWCHK: counted always, dropped with --ngf-c5-viewchk */
            int inc_ = e.b.view_format && e.ifmt && !w10_view_compat(e.ifmt, e.b.view_format);
            if (inc_) __atomic_add_fetch(&g_w10_bn[0], 1, __ATOMIC_RELAXED); if (e.cls == 2) __atomic_add_fetch(&g_w10_bn[1], 1, __ATOMIC_RELAXED);
            if (inc_ && g_w10_viewchk) { e.b.id = 0; e.b.view_format = 0; reg = 0; __atomic_add_fetch(&g_w10_bn[2], 1, __ATOMIC_RELAXED); } }
        if (g_ngf_c5_probeps && cw->ps == g_ngf_c5_probeps && type != UDR_BIND_SAMPLER && g_c5_ep >= g_w50_probe_from) { static volatile u32 s_n; if (__atomic_add_fetch(&s_n, 1, __ATOMIC_RELAXED) <= 60) {   /* w50 diag: the probed PS's resources */
            char t[20]; UdrTexDesc d; h_memset(&d, 0, sizeof d); int bad = dw >= 8 ? udr_tsharp_decode(w, &d) : -1;
            say("  w50 PSPROBE type "); say_dec(type); say(" dw "); say_dec(dw); say(" words"); for (u32 q = 0; q < dw && q < 8; q++) { say(" "); nsh_hex16(t, w[q]); say(t + 8); }
            if (!bad) { say(" | T# base 0x"); nsh_hex16(t, d.base); say(t); say(" "); say_dec(d.w); say("x"); say_dec(d.h); say(" dfmt "); say_dec(d.dfmt); say(" nfmt "); say_dec(d.nfmt); say(" fmt "); say_dec(d.fmt);
                say(" levels "); say_dec(d.nlev); say(" base "); say_dec(d.base_level); say(" minlod "); say_dec(d.min_lod_level); say(" tile "); say_dec(d.tile_mode); }
            say(" -> id 0x"); nsh_hex16(t, e.b.id); say(t + 8); say(" mips "); say_dec(e.b.base_mip); say("+"); say_dec(e.b.mip_count); say(" swz 0x"); nsh_hex16(t, e.b.swizzle); say(t + 12); say(" vf "); say_dec(e.b.view_format);
            say(" range "); say_dec((i64)e.b.range);
            if (!bad) { NgfImgBind ib; h_memset(&ib, 0, sizeof ib); if (ngf_res_img_bind(&d, &ib)) { say(" | res: lvl_missing "); say_dec(ib.lvl_missing); say(" lvl_empty "); say_dec(ib.lvl_empty); say(" cls "); say_dec(ib.cls); }
                u64 sf = 0, mm = 0, tb = 0; u32 v[8]; h_memset(v, 0, sizeof v); if (ngf_res_img_info(e.b.id, &sf, &mm, &tb, v)) { say(" fam "); say_dec(v[0]); say(" first "); say_dec(v[1]); say(" levels "); say_dec(v[2]); say(" upmask 0x"); nsh_hex16(t, v[3]); say(t + 12); say(" streamed "); say_dec(v[7]); } }
            say("\n"); } }
        if (type != UDR_BIND_SAMPLER && dw >= 8 && g_c5_nca) { UdrTexDesc d;   /* w60_130: an alias written at this base with this size */
            if (!udr_tsharp_decode(w, &d) && d.base && d.fmt && !d.is3d && d.nlev <= 1 + d.base_level) {
                u32 mk_ = g_w10_mipalias && d.base_level ? 2u : 0u, qw_ = d.w, qh_ = d.h;   /* audit w10 MIPALIAS: the level's size, as the storage write keyed it */
                if (mk_) { qw_ = d.w >> d.base_level; qh_ = d.h >> d.base_level; if (!qw_) qw_ = 1; if (!qh_) qh_ = 1; }
                u32 vf = 0, a = mk_ ? c5_calias_find2(d.base, qw_, qh_, d.fmt, &vf, (int)mk_) : c5_calias_find(d.base, d.w, d.h, d.fmt, &vf);
                if (a && d.base_level) __atomic_add_fetch(&g_w10_bn[mk_ ? 5 : 4], 1, __ATOMIC_RELAXED);
                if (g_ngf_c5_probeps && cw->ps == g_ngf_c5_probeps) c5_ca_diag(d.base, d.w, d.h, d.fmt, a);   /* w60_167 */
                if (g_n323_nfb && n323_fb_has(d.base)) n323_who(d.base, cw->ps, 0, 1, cw->cs ? 4u : 0u, 0);   /* n323: who samples a filled image */
                if (g_ngf_c5_lwexec && g_c5_alt && e.b.id && cw->nb < C5_LB) { u32 v2 = 0, a2 = c5_calias_find2(d.base, qw_, qh_, d.fmt, &v2, 1 | (int)mk_);   /* w60_168 (audit w10 MIPALIAS: same key) */
                    if ((a2 && a2 != e.b.id) || (!a2 && n319_tgt_has(d.base))) { if (rkt) rkt->nc = 1; u32 ix = 0; c5_lock(); { u32 sa = c5_a_take(); if (sa != ~0u) { C5Alt *t = &g_c5_alt[sa]; t->base = d.base; t->ali = a2; t->vf = v2; t->reg = e.b; t->tw = qw_; t->th = qh_; t->tf = d.fmt; t->ex = (mk_ & 2) ? 1 : 0; ix = sa + 1; } } c5_unlock(); cw->alt[cw->nb] = ix; if (!a2) __atomic_add_fetch(&g_n319_c[3], 1, __ATOMIC_RELAXED); } }   /* n319: also a read with no fitting alias yet, at an address that has been a colour target */
                if (a) { e.b.id = a; e.b.view_format = vf; e.b.base_mip = 0; e.b.mip_count = 1; e.b.base_layer = 0; e.b.layer_count = 1; c5_cnt(C5R_CALS, 1);
                    u32 sz_ = (w[3] & 0xFFF) == 0xFAC ? 0 : (w[3] & 0xFFF); if (sz_ && e.b.swizzle != sz_) { __atomic_add_fetch(&g_w10_bn[8], 1, __ATOMIC_RELAXED); if (g_w10_aliasswz) e.b.swizzle = sz_; } } } }   /* audit w10 ALIASSWZ */
        if (g_ngf_c5_vol && g_c5_nca && dw >= 8 && type != UDR_BIND_SAMPLER && type != UDR_BIND_STORAGE_IMAGE) { UdrTexDesc d;   /* w60_169: a volume written by a dispatch */
            if (!udr_tsharp_decode(w, &d) && d.base && d.fmt && d.is3d && d.depth_or_layers > 1) { u32 a = c5_calias_vol(d.base, d.w, d.h, d.depth_or_layers, d.fmt);
                if (a) { e.b.id = a; e.b.view_format = 0; e.b.base_mip = 0; e.b.mip_count = 1; e.b.base_layer = 0; e.b.layer_count = 0; reg = 0; c5_cnt(C5R_VOLS, 1); if (cw->alt[cw->nb]) { cw->alt[cw->nb] = 0; c5_cnt(C5R_LWXD, 1); } } } }   /* w60_171: the lwexec alternative must not undo it */
        if (g_ngf_c5_twinsamp && dw >= 8 && (type == UDR_BIND_SAMPLED_IMAGE || type == UDR_BIND_COMBINED)) { UdrTexDesc d;   /* w60_156 */
            if (!udr_tsharp_decode(w, &d) && d.base && (d.fmt == UDR_FMT_R32_FLOAT || d.fmt == UDR_FMT_R16_UNORM) && !d.is3d) { u32 a = g_ngf_p1cr ? c5_twin_find_f(d.base, d.w, d.h, d.fmt) : c5_twin_find(d.base, d.w, d.h);   /* P1c-R R19 */
                u32 tw0_ = a;   /* audit w5 F4: the twin found (before the record-order TWINSYNC choice) */
                if (a && g_ngf_c5_tsy) { u32 al = w46_tsy_newer(d.base, d.w, d.h, d.fmt); if (al) a = al; }   /* w46_mc5 TWINSYNC: the storage alias wrote this surface after the twin -> bind the alias (newer side) */
                if (a) { e.b.id = a; e.b.view_format = 0; e.b.base_mip = 0; e.b.mip_count = 1; e.b.base_layer = 0; e.b.layer_count = 1; e.b.swizzle = 0; reg = 0; c5_cnt(C5R_TWSAMP, 1);
                    { u32 sz_ = (w[3] & 0xFFF) == 0xFAC ? 0 : (w[3] & 0xFFF); if (sz_) { __atomic_add_fetch(&g_w10_bn[9], 1, __ATOMIC_RELAXED); if (g_w10_aliasswz) e.b.swizzle = sz_; } }   /* audit w10 ALIASSWZ */ if (cw->alt[cw->nb]) { cw->alt[cw->nb] = 0; c5_cnt(C5R_LWXD, 1); } }   /* w60_171: lwexec "registry wrote last" restored the pre-twin R32F colour view (zero) -> lights skipped */
                if (!a && c5_dw_has(d.base)) __atomic_add_fetch(&g_w10_bn[10], 1, __ATOMIC_RELAXED);   /* audit w10 TWMISS: depth-format read of a depth base without its twin */
                if (a && tw0_ && g_w50_twx && g_ngf_c5_tsy && g_w50_twfx && g_ngf_c5_lwexec && g_c5_alt && cw->nb < C5_LB) { u32 pa_ = w46_tsy_pair(d.base, d.w, d.h, d.fmt);   /* audit w5 F4: twin vs paired storage alias
                       decided in EXECUTION order (c5_lwx_apply: last writer of the base - TWFX notes depth writes into the twin, dispatches note the alias), not by
                       the record-order last-writer table: recording threads record a frame's command buffers in any order, so the record-time pick can be the stale side */
                    if (pa_) { UdrBinding tb_ = e.b; tb_.id = tw0_; u32 ix_ = 0; if (rkt) rkt->nc = 1;
                        c5_lock(); { u32 sa = c5_a_take(); if (sa != ~0u) { C5Alt *t = &g_c5_alt[sa]; t->base = d.base; t->ali = pa_; t->vf = 0; t->reg = tb_; ix_ = sa + 1; } } c5_unlock(); cw->alt[cw->nb] = ix_; __atomic_fetch_add(&g_w50_twxn[ix_ ? 0 : 1], 1, __ATOMIC_RELAXED); } }
            } }
        }   /* w47 RCACHE: end of the memoised lookups */
#if NGF_PROF
        u64 p70b_ = __builtin_ia32_rdtsc(); __atomic_add_fetch(&g_w47_dp[21], p70b_ - p70a_, __ATOMIC_RELAXED);
#endif
        if (w47rk == 0) { rke->b = e.b; rke->reg = reg; }   /* w47 RCACHE miss: the result before the fresh step */
        if (w47rk == 1 ? (int)rke->fp : (reg && e.b.id == reg && g_ngf_c5_fresh && g_ngf_c5_dyntex && dw >= 8 && (type == UDR_BIND_SAMPLED_IMAGE || type == UDR_BIND_COMBINED))) { UdrTexDesc d;   /* w47 RCACHE: hit -> the memoised pre-checks */   /* w60_150: a registry image whose bytes the CPU wrote after its upload (N213) - same conversion as dyntex, keyed by content */
            if ((w47rk == 1 ? (d = rke->d, 1) : (!udr_tsharp_decode(w, &d) && d.base && d.fmt && !d.msaa && (!d.bc || g_ngf_c5_freshbc) && c5_fr_bytes(&d) <= ((g_ngf_c5_vol && d.is3d) ? (4u << 20) : (g_ngf_c5_freshmax ? (u64)g_ngf_c5_freshmax << 20 : (1u << 20)))   /* w60_181: --ngf-c5-fresh-max; w60_178: 1 MB (N290: Scaleform's 1024x512 R8 glyph cache, CPU-written after registration, read 0) */
                && !(g_w47_fx ? w47_fx_lwdw(d.base) : ((c5_lw_has(d.base) && (c5_cnt(C5R_FRESHRT, 1), 1)) || (c5_dw_has(d.base) && (c5_cnt(C5R_FRESHDT, 1), 1))))   /* w47 FRESHIDX: one lock take, same answer */
                && (d.nlev <= 1 || c5_fr_bytes(&d) <= (g_ngf_c5_freshchain ? (u64)g_ngf_c5_freshchain << 20 : (u64)(1u << 20)) || (d.is3d && g_ngf_c5_vol))   /* w46_m9_35 R40 (--ngf-c5-fresh-chain N, dev, OFF): the mip-chain limit, default 1 MB */
                  /* w60_182: > 1 MB only single-level (CPU-updated: video, UI, glyphs); mip-chained assets stay with the registry */
                && (w47rk != 0 || w47_rk_fpre(rkt, rke, &d))))   /* w47 RCACHE miss: pre-checks passed (recorded; the rest runs live) */
                && !(g_ngf_c5_freshres && c5_fresh_res(&d))   /* w46_m9_34 R39 (--ngf-c5-fresh-res, dev, OFF): the registry image stays when the level asked for is not resident */) { if (g_ngf_stale) w46_stl_tex(&d, cw->ps, 2); if (g_w50_fov && nm_ovl(d.base, c5_fr_bytes(&d))) { u64 k_ = __atomic_fetch_add(&g_w50_fovn, 1, __ATOMIC_RELAXED); if (k_ < 16) { say("  n229 FRESHOVL texture over GPU-written memory: base "); say_hex(d.base); say(" "); say_dec(d.w); say("x"); say_dec(d.h); say(" fmt "); say_dec(d.fmt); say(" ps "); say_hex(cw->ps); say("\n"); } } u32 a = c5_dyntex(&d);   /* w46_m9_4d HOOK (--ngf-stale, dev, OFF; measurement only) */   /* w60_173: not a base C5 renders to (N274: the 240x135 bloom target was re-read from zero game memory) */   /* w60_170: volumes up to 4 MB (--ngf-c5-vol; streamed LUT assets) */
                if (a) { u32 bl = d.base_level < d.nlev ? d.base_level : 0; e.b.id = a; e.b.view_format = 0; e.b.base_mip = bl; e.b.mip_count = d.nlev - bl; c5_cnt(C5R_FRESH, 1); if (g_ngf_c5_freshchain && d.nlev > 1 && (u64)d.w * d.h * (d.depth_or_layers ? d.depth_or_layers : 1) * d.bpe / 8 > (1u << 20)) nsh_add(&g_frc_n, 1);   /* w46_m9_35 */
                    if (cw->alt[cw->nb]) { c5_lock(); g_c5_alt[cw->alt[cw->nb] - 1].reg = e.b; c5_unlock(); } } } }   /* w60_171: lwexec's registry side = the fresh image */
#if NGF_PROF
        __atomic_add_fetch(&g_w47_dp[22], __builtin_ia32_rdtsc() - p70b_, __ATOMIC_RELAXED);
#endif
        if (w47rk == 0) w47_rk_put(rkt, rke);   /* w47 RCACHE miss: store (unless an lwexec alternative was taken) */
        if (g_ngf_c5_probeps && cw->ps == g_ngf_c5_probeps && type != UDR_BIND_SAMPLER && dw >= 8 && g_c5_ep >= g_w50_probe_from) { static volatile u32 s_n2; if (__atomic_add_fetch(&s_n2, 1, __ATOMIC_RELAXED) <= 60) {   /* w50 diag PSPROBE2: the binding AFTER the fresh step + the texture bytes in game memory */
            char t[20]; UdrTexDesc d; if (!udr_tsharp_decode(w, &d) && d.base) { UdrMipLevel L[16]; u32 nl = d.nlev ? (d.nlev > 16 ? 16 : d.nlev) : 1;
                udr_mip_chain(d.tile_mode, d.bpe, (int)d.bc, d.w, d.h, d.bc ? (d.pitch + 3) / 4 : d.pitch, d.depth_or_layers, d.is3d, (int)d.pow2pad, nl, L);
                u64 src = L[0].offset + L[0].size; u64 nz = 0; int rd = src && src <= (64u << 20) && mem_ok(d.base, src); if (rd) for (u64 q = 0; q < src; q++) nz += ((const u8 *)d.base)[q] != 0;
                say("  w50 PSPROBE2 T# 0x"); nsh_hex16(t, d.base); say(t); say(" reg 0x"); nsh_hex16(t, reg); say(t + 8); say(" final 0x"); nsh_hex16(t, e.b.id); say(t + 8);
                say(e.b.id == reg ? " (registry)" : " (replaced)"); say(" bc "); say_dec(d.bc); say(" lw "); say_dec(c5_lw_has(d.base)); say(" dw "); say_dec(c5_dw_has(d.base));
                say(" bytes "); say_dec((i64)src); say(rd ? " readable nonzero " : " UNREADABLE "); say_dec((i64)nz); say(" flip "); say_dec((i64)g_c5_ep); say("\n"); } } }
        if (g_w50_sft_b && g_c5_fl >= g_w50_sft_a && g_c5_fl < g_w50_sft_b && type != UDR_BIND_SAMPLER && dw >= 8 && x->prog < NSH_PROG_N && (g_nsh_prog[x->prog].addr >> 32) == 0x10) {   /* n196 SFTEX (--ngf-diag-sftex A:B, dev, OFF): Scaleform shaders' texture bindings */
            static volatile u32 s_sf; if (__atomic_add_fetch(&s_sf, 1, __ATOMIC_RELAXED) <= 600) { char t[20]; UdrTexDesc d; h_memset(&d, 0, sizeof d);
                if (!udr_tsharp_decode(w, &d) && d.base) { UdrMipLevel L[16]; u32 nl = d.nlev ? (d.nlev > 16 ? 16 : d.nlev) : 1;
                    udr_mip_chain(d.tile_mode, d.bpe, (int)d.bc, d.w, d.h, d.bc ? (d.pitch + 3) / 4 : d.pitch, d.depth_or_layers, d.is3d, (int)d.pow2pad, nl, L);
                    u64 src = L[0].offset + L[0].size, nz = 0; int rd = src && src <= (64u << 20) && mem_ok(d.base, src); if (rd) for (u64 q = 0; q < src; q += 64) nz += ((const u8 *)d.base)[q] != 0;
                    u64 sf = 0, mm = 0, tb = 0; u32 v[8]; h_memset(v, 0, sizeof v); int inf = ngf_res_img_info(e.b.id, &sf, &mm, &tb, v);
                    say("  w50 SFTEX flip "); say_dec((i64)g_c5_fl); say(" code 0x"); nsh_hex16(t, g_nsh_prog[x->prog].addr); say(t + 6); say(" b "); say_dec(j); say(" T# 0x"); nsh_hex16(t, d.base); say(t + 4);
                    say(" "); say_dec(d.w); say("x"); say_dec(d.h); say(" fmt "); say_dec(d.fmt); say(" lv "); say_dec(d.nlev); say(" tile "); say_dec(d.tile_mode); say(" bc "); say_dec(d.bc);
                    say(" reg 0x"); nsh_hex16(t, reg); say(t + 8); say(" final 0x"); nsh_hex16(t, e.b.id); say(t + 8); say(e.b.id == reg ? (reg ? " registry" : " NONE") : " replaced");
                    if (inf) { say(" fam "); say_dec(v[0]); say(" first "); say_dec(v[1]); say(" levels "); say_dec(v[2]); say(" upmask 0x"); nsh_hex16(t, v[3]); say(t + 12); }
                    say(" bytes "); say_dec((i64)src); say(rd ? " nz64 " : " UNREADABLE "); say_dec((i64)nz); say("\n"); } } }
        if (type == UDR_BIND_STORAGE_IMAGE && g_ngf_c5_storage && g_ngf_c5_vol && dw >= 8) { UdrTexDesc d;   /* w60_169: a volume storage write -> C5's native 3D image for (base, format, size, depth) */
            if (!udr_tsharp_decode(w, &d) && d.base && d.fmt && d.is3d && d.depth_or_layers > 1 && !d.base_level) { u32 a = c5_calias_d(d.base, d.fmt, d.w, d.h, d.depth_or_layers);
                if (a) { c5_lw_note(d.base, a); e.b.id = a; e.b.view_format = 0; e.b.base_mip = 0; e.b.mip_count = 1; e.b.base_layer = 0; e.b.layer_count = 0; e.b.swizzle = 0; c5_cnt(C5R_VOLW, 1); } } }
        if (type == UDR_BIND_STORAGE_IMAGE && g_ngf_c5_storage && dw >= 8) { UdrTexDesc d;   /* w60_148: a C5 image with storage usage at this base (later sampled reads find it as an alias) */
            if (!udr_tsharp_decode(w, &d) && d.base && d.fmt && !d.is3d && d.depth_or_layers == 1) { u32 bl = d.base_level, sw = d.w >> bl, sh = d.h >> bl; if (!sw) sw = 1; if (!sh) sh = 1;
                if (g_ngf_c5_lwexec && cw->nb < C5_LB) cw->bb[cw->nb] = d.base;   /* w60_168 */
                u32 w8rf = 0, w8rid = g_w8_storrt && !bl ? w8_storrt_pick(d.base, d.fmt, sw, sh, &w8rf) : 0;   /* audit w8 STORRT (--ngf-c5-stor-rtview, dev, OFF) */
                if (w8rid) { c5_lw_note(d.base, w8rid); e.b.id = w8rid; e.b.view_format = w8rf != d.fmt ? d.fmt : 0; e.b.base_mip = 0; e.b.mip_count = 1; e.b.base_layer = 0; e.b.layer_count = 1; e.b.swizzle = 0; }   /* the registry image itself, through a view of the T#'s format */
                u32 a = w8rid ? 0 : c5_calias(d.base, d.fmt, sw, sh);
                if (a && g_w13_daf && !bl && (d.fmt == UDR_FMT_R32_FLOAT || d.fmt == UDR_FMT_R16_UNORM)) w13_al_note(a, d.tile_mode, d.pitch);   /* audit w13 HAIRDEPTH: the storage T#'s layout (paired with a depth twin in execution order) */
                { u32 rid = 0, rf = 0, rw = 0, rh = 0; int rst = -1; if (ngf_res_rt_image(d.base, &rid, &rf, &rw, &rh, &rst) && rid) w50_sx_note(d.base, rf, d.fmt, sw, sh, rw, rh, cw->cs != 0); }   /* w50 diag: storage write over a render target of another format */
                if (a && g_ngf_c5_tsy && !bl) { u32 st = w46_tsy_seed(d.base, a, d.fmt, sw, sh, d.tile_mode, d.pitch);   /* w46_mc5 TWINSYNC: the twin wrote last -> twin depth -> alias before this write */
                    if (st) { int dup = 0; for (u32 i = 0; i < cw->nsd; i++) if (cw->sdd[i] == a) dup = 1;
                        if (!dup && cw->cs && cw->nsd < 2) { cw->sdt |= 1u << cw->nsd; cw->sds[cw->nsd] = st; cw->sdd[cw->nsd] = a; cw->sdw[cw->nsd] = sw; cw->sdh[cw->nsd] = sh; cw->nsd++; __atomic_add_fetch(&g_w46_tsy_n[0], 1, __ATOMIC_RELAXED); w46_tsy_mark(a, 0); }
                        else if (!dup) w46_tsy_mark(a, 1); } }   /* not seeded (draw / no room): the alias holds only this write -> no forward from it */
                if (a && g_ngf_c5_storseed) { u32 sr = c5_seed_src(d.base, a, d.fmt, sw, sh); int dup = 0; for (u32 i = 0; i < cw->nsd; i++) if (cw->sdd[i] == a) dup = 1;   /* w60_161 */
                    if (sr && !dup && cw->nsd < 2) { cw->sds[cw->nsd] = sr; cw->sdd[cw->nsd] = a; cw->sdw[cw->nsd] = sw; cw->sdh[cw->nsd] = sh; cw->nsd++; } }
                if (a) { c5_lw_note(d.base, a); e.b.id = a; e.b.view_format = 0; e.b.base_mip = 0; e.b.mip_count = 1; e.b.base_layer = 0; e.b.layer_count = 1; e.b.swizzle = 0; c5_cnt(C5R_STOR, 1); } } }
        if (!e.b.id && g_ngf_c5_dyntex && dw >= 8 && (type == UDR_BIND_SAMPLED_IMAGE || type == UDR_BIND_COMBINED)) { UdrTexDesc d;   /* w60_144 */
            if (!udr_tsharp_decode(w, &d) && d.base && d.fmt && !d.msaa) { if (g_ngf_stale) w46_stl_tex(&d, cw->ps, 1);   /* w46_m9_4d HOOK (--ngf-stale, dev, OFF; measurement only) */
                int gw_ = w10_gpuw(d.base); if (gw_) { __atomic_add_fetch(&g_w10_bn[6], 1, __ATOMIC_RELAXED); if (g_w10_dtgpuw) __atomic_add_fetch(&g_w10_bn[7], 1, __ATOMIC_RELAXED); }   /* audit w10 DTGPUW */
                u32 a = gw_ && g_w10_dtgpuw ? 0 : c5_dyntex(&d);
                if (a) { u32 bl = d.base_level < d.nlev ? d.base_level : 0; e.b.id = a; e.b.view_format = 0; e.b.base_mip = bl; e.b.mip_count = d.nlev - bl; e.b.base_layer = 0; e.b.layer_count = 0;
                    e.b.swizzle = (w[3] & 0xFFF) == 0xFAC ? 0 : (w[3] & 0xFFF);
                    if (type == UDR_BIND_COMBINED && !e.b.sampler && dw >= 12) e.b.sampler = ngf_res_sampler(w + 8); } } }
        if (!e.b.id && g_ngf_c5_dimg) {   /* w46_m9_18 (dev, default OFF): a sampled 2D image binding that resolves to no image no longer rejects the whole draw - it reads a defined zero image */
            if (g_c5_dimg && dw >= 8 && (w[3] >> 28) == 9 && (type == UDR_BIND_SAMPLED_IMAGE || (type == UDR_BIND_COMBINED && e.b.sampler))) { e.b.id = g_c5_dimg; e.b.view_format = 0; e.b.base_mip = 0; e.b.mip_count = 1; e.b.base_layer = 0; e.b.layer_count = 0; nsh_add(&g_c5_dimg_n[0], 1); }
            else nsh_add(&g_c5_dimg_n[1], 1); }
        if (!e.b.id || (type == UDR_BIND_COMBINED && !e.b.sampler)) { cw->bad = C5R_IMG; if (dw >= 8) { UdrTexDesc d; if (!udr_tsharp_decode(w, &d)) cw->miss = d.base; } return; }   /* w60_125 diag: the T# base */
        b = e.b;
        if (g_ngf_c5_arrview && dw >= 8 && (type == UDR_BIND_SAMPLED_IMAGE || type == UDR_BIND_COMBINED)) { u32 tt = w[3] >> 28;   /* w60_227: as tsharp_dim */
            if (tt == 11 || tt == 12 || tt == 13 || tt == 15) { b.swizzle |= UDR_SWZ_VIEW_ARRAY; c5_cnt(C5R_ARRV, 1); } }
    } else {
        u64 base = 0, bytes = 0;
        if (dw >= 4) { u64 stride = (w[1] >> 16) & 0x3FFF; base = (u64)w[0] | ((u64)(w[1] & 0xFFF) << 32); bytes = stride ? stride * (u64)w[2] : (u64)w[2]; }
        else if (dw == 2) { base = ((u64)w[0] | (u64)w[1] << 32) & 0xFFFFFFFFFFFFull; bytes = C5_TBL_BYTES; c5_cnt(C5R_TBL, 1);
            while (bytes > 256 && !nsh_rd_ok(base, bytes)) bytes >>= 1; }   /* a pointer table: the shader's reach is not in the plan yet (T1) */
        else { cw->bad = C5R_NOSIZE; return; }
        if (g_w47_xr && base && bytes && !(x->b_access[j] & (UDR_ACCESS_WRITE | UDR_ACCESS_ATOMIC))) bytes = w47_xr_narrow(x, j, type, bytes, dw == 2);   /* w47 EXACT HOOK (one line, --ngf-c5-exact, dev, OFF): never larger than before */
        if (g_ngf_cefill && dw == 2 && base && bytes) w46_cf_note(cw, cw->nb, base, bytes); /* w46_m9_9 HOOK (one line, --ngf-cefill, dev, OFF) */
        if (!base || !bytes) { c5_cnt(C5R_ZERO, 1); bytes = 0; }
        u64 cap = type == UDR_BIND_UNIFORM_BUFFER ? C5_UBO_CAP : C5_BUF_CAP, dbytes = bytes;
        if (cw->cs && type == UDR_BIND_STORAGE_BUFFER && base && bytes && n444_cpy(cw->ps)) n316_copy_bind(cw, base, bytes, (x->b_access[j] & (UDR_ACCESS_WRITE | UDR_ACCESS_ATOMIC)) != 0);   /* n316 MOVE-FOLLOW: source and destination of the pool block copy, at record time */
        if (w50_434() && cw->cs && cw->ps != 0x24f245300ull && base >= 0x10a0000000ull && base < 0x10c0000000ull && bytes && (x->b_access[j] & (UDR_ACCESS_WRITE | UDR_ACCESS_ATOMIC)) && g_c5_fl >= 265 && g_c5_fl < 300) { static u32 s_w; if (__atomic_add_fetch(&s_w, 1, __ATOMIC_RELAXED) <= 300) { char t[20]; say("  n437 WR flip "); say_dec((i64)g_c5_fl); nsh_hex16(t, cw->ps); say(" cs "); say(t + 6); nsh_hex16(t, base); say(" base "); say(t + 4); say(" n "); say_dec((i64)bytes); say("\n"); } }   /* n437 */
        int w47ro = 0;   /* F1: a read-only binding above 16 MB of memory the GPU has written: served from the spans at declared size; its RAM copy (not used then) stays 16 MB */
        if (g_w47_full && type == UDR_BIND_STORAGE_BUFFER && bytes > cap) {   /* w47 F1 (--ngf-mem-full, dev, OFF): the declared size is recorded - RAM copy, span mapping and write-back all use it */
            if (dbytes < (1ull << 30)) { cap = dbytes; __atomic_add_fetch(&g_w47_fu[0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_fu[1], dbytes, __ATOMIC_RELAXED); if (dbytes > g_w47_fu[2]) g_w47_fu[2] = dbytes; w47_fu_seen(base, dbytes, (x->b_access[j] & (UDR_ACCESS_WRITE | UDR_ACCESS_ATOMIC)) != 0, dw >= 4 ? (w[1] >> 16) & 0x3FFF : 0); }
            else __atomic_add_fetch(&g_w47_fu[3], 1, __ATOMIC_RELAXED);
            if (cap == dbytes && !(x->b_access[j] & (UDR_ACCESS_WRITE | UDR_ACCESS_ATOMIC)) && nm_ovl(base, dbytes)) { w47ro = 1; if (!(cw->cs && n444_cpy(cw->ps))) cap = C5_BUF_CAP;   /* n308 FIX (dev candidate, 22 Dec): the game's pool block-copy shader keeps the FULL RAM copy of a > 16 MB GPU-written source - parts already written back to game memory at submission are completed from it (capped at 16 MB they were lost: the second compaction burst zeroed every streamed texture it moved, e.g. the light-shaft dust texture) */ __atomic_add_fetch(&g_w47_fr[0], 1, __ATOMIC_RELAXED); } }   /* 1 GB or more: the 31-bit size field cannot hold it - left at 16 MB and REPORTED */
        if (bytes > cap) { bytes = cap; if (!w47ro) { c5_cnt(C5R_CAP, 1); lim_note_p(type == UDR_BIND_UNIFORM_BUFFER ? LIM_UBO : LIM_BUFCUT, base, dbytes, cap, cw->ps); } }
        if (ow_on() && type == UDR_BIND_STORAGE_BUFFER && dbytes > C5_BUF_CAP && !(x->b_access[j] & (UDR_ACCESS_WRITE | UDR_ACCESS_ATOMIC))) ow_big(base, dbytes, w47ro ? dbytes : bytes, cw->ps, cw->cs != 0, w47ro);   /* n491 LIMITS */
        u64 nbytes = (g_pt_wx && type == UDR_BIND_STORAGE_BUFFER && dbytes > bytes && dbytes < (1ull << 30)) ? dbytes : bytes;   /* w60_248 wext: the span candidate keeps the declared size (mapped by measurement at submission); the RAM copy stays capped */
        if (w47ro) nbytes = dbytes;   /* F1: the span candidate keeps the declared size */
        if (g_ngf_c5_gwmap && bytes) { if (!g_c5_gw) g_c5_gw = (C5Gw *)calloc(C5_GW_N, sizeof(C5Gw)); int wq = (x->b_access[j] & (UDR_ACCESS_WRITE | UDR_ACCESS_ATOMIC)) != 0; u32 gk = c5_gw_class(base, bytes, wq);
            c5_gw_note(gk, base, bytes, x, (u32)g_c5_n[C5R_REC]);
            if (!wq && !gk) { u32 dk = c5_d1_class(base, bytes); if (dk) { c5_gw_note(dk, base, bytes, x, (u32)g_c5_n[C5R_REC]); __atomic_add_fetch(&g_c5_d1b[dk - 6], bytes, __ATOMIC_RELAXED); } } }   /* w60_191f */
        int wq1 = (x->b_access[j] & (UDR_ACCESS_WRITE | UDR_ACCESS_ATOMIC)) != 0; u64 nmo = 0, nmr = 0; u32 nmb = 0;
        if (g_w47_wbw && wq1 && bytes) w47_ww_note(base, bytes);   /* w47 G2 (--ngf-wbwatch, dev, OFF; hashes game memory only) */
        if (g_w47_ac && dbytes > cap) w47_ac_cap(base, dbytes, dw >= 4 ? (w[1] >> 16) & 0x3FFF : 0, type, wq1, x->prog < NSH_PROG_N ? g_nsh_prog[x->prog].addr : 0, x->prog < NSH_PROG_N ? g_nsh_prog[x->prog].code_hash : 0, x->b_binding[j]);   /* w47 G5 HOOK (one line, --ngf-c5-append-count, dev, OFF; notes only) */
        if (g_w47_rl && dbytes) w47_rl_seen(base, dbytes, wq1);   /* w47 R1 HOOK (one line, --ngf-mem-reloc, dev, OFF; counts only): a record binds a destination that is not yet complete in game memory */
        (void)nmo; (void)nmr; (void)nmb;
        int w50u = 0; u32 w50hid = 0; u64 w50ho = 0, w50bz = 0, w50rb = 0;   /* w50 UNIFIED (--ngf-mem-unified, dev, OFF): read AND written buffer bindings inside imported game memory bound in place (CPU and GPU share the bytes) */
        if (g_w50_uni && g_w47_hi_on && bytes && (type == UDR_BIND_UNIFORM_BUFFER || type == UDR_BIND_STORAGE_BUFFER) && !(g_ngf_cefill && dw == 2)) {
            u64 ub = type == UDR_BIND_STORAGE_BUFFER && dbytes > bytes && dbytes < (1ull << 30) ? dbytes : bytes; w50rb = (ub + 3) & ~3ull;
            int biasok = type == UDR_BIND_STORAGE_BUFFER && g_pt_on && g_c5_bbz && x->b_binding[j] < G2S_BIAS_BINDING;
            int want = wq1 || (g_w50_unikb && w50rb <= (g_w50_unikb << 10)) || w50_uw_ovl(base, base + w50rb);   /* v3: reads in place only where the GPU writes in place (host memory is slow for per-pixel reads) */   /* written, small (shared CPU / GPU tables) or memory the GPU writes in place */
            if (!want) __atomic_add_fetch(&g_w50_unin[6], 1, __ATOMIC_RELAXED);
            else w50u = w50_uni_find(base, w50rb, type == UDR_BIND_UNIFORM_BUFFER, biasok, &w50hid, &w50ho, &w50bz);
            if (w50u && wq1) w50_uw_add(base, base + w50rb); }
        if (w50u) { b.type = type; b.id = w50hid; b.offset = w50ho; b.range = w50bz + w50rb; cw->src[cw->nb] = 0; cw->srcn[cw->nb] = 0; cw->bz[cw->nb] = (u16)w50bz; cw->na[cw->nb] = 0; cw->nl[cw->nb] = 0;
            __atomic_add_fetch(&g_w50_unin[wq1 ? 1 : 0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w50_unib, w50rb, __ATOMIC_RELAXED); }
        else         if (bytes && wq1 && nm_cand(base, bytes, type)) {   /* w60_194 P1a: a written span candidate, resolved at submission (nm_submit); placeholder = the ring's zero region */
            c5_cnt(C5R_GPUW, 1); b.type = type; b.id = g_c5_ring; b.offset = 0; b.range = C5_ALIGN; cw->src[cw->nb] = 0; cw->srcn[cw->nb] = 0;
            cw->na[cw->nb] = base; cw->nl[cw->nb] = (u32)nbytes | 0x80000000u;
        } else if (bytes && !wq1 && type == UDR_BIND_STORAGE_BUFFER && g_pt_on && x->b_binding[j] < G2S_BIAS_BINDING && !(g_ngf_cefill && dw == 2) && !(g_ngf_c5_vpsnap && x->stage == UDRC_VS && bytes <= 65536)
                   && !(g_w50_ramvs && g_ngf_c5_probeps && cw->ps == g_ngf_c5_probeps) && !(w47ro && cw->cs && n444_cpy(cw->ps)) /* n313: ONLY the pool block-copy shader's > 16 MB GPU-written source is kept out of RMIR (n307 kept ALL such bindings out - 14 k per run incl. the hair list buffers of the RMIR trio - and lost 3.5 FPS of n303's gain in Chapter 1: 21.2 vs 24.7) */ && w50_rm_want(base, bytes, x->stage == UDRC_CS) && nm_cand(base, bytes, type)) {   /* w50 RMIR: served from the read mirror at submission (no copy, no hash now) */   /* n307 FIX (dev candidate, 22 Dec): a read-only binding above 16 MB of GPU-written memory (w47 F1 'w47ro': RAM copy capped at 16 MB, spans at the declared size - the source of the game's pool defrag block copies) is NEVER RMIR-marked: marked, it was not served at submission and the whole record was DROPPED (ngf_pt.c 'rmb && !sv'): n303 lost 5-6 defrag copies per run -> stale texture memory (cards), n299 (compute not RMIR) lost none */
            b.type = type; b.id = g_c5_ring; b.offset = 0; b.range = C5_ALIGN; cw->src[cw->nb] = 0; cw->srcn[cw->nb] = 0xFFFFFFFFu;
            cw->na[cw->nb] = base; cw->nl[cw->nb] = (u32)((OW_DS() && w47ro) ? nbytes : bytes); if (cw->nl[cw->nb] < dbytes) lim_note_p(LIM_BUFMARK, base, dbytes, cw->nl[cw->nb], cw->ps); if (w47ro && OW_CAP()) __atomic_add_fetch(&g_ow_cc[9], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w50_rmn[0], 1, __ATOMIC_RELAXED);   /* (the bytes the copy would hold, not the declared size) */
        } else {
        int w46ps = g_ngf_c5_vpsnap && bytes && !wq1 && bytes <= 65536 && x->stage == UDRC_VS && (type == UDR_BIND_UNIFORM_BUFFER || type == UDR_BIND_STORAGE_BUFFER);   /* w46_mc4 --ngf-c5-vspal-snap (dev, OFF) */
        if (w46ps) { int sp = nm_cand(base, bytes, type) != 0; u64 nn = __atomic_add_fetch(&g_w46ps_n[0], 1, __ATOMIC_RELAXED); if (sp) __atomic_add_fetch(&g_w46ps_n[1], 1, __ATOMIC_RELAXED);
            if (nn == 1 || nn == 10 || nn == 100 || nn == 1000 || nn == 10000 || nn == 100000 || nn == 1000000) { say("  w46 VSPAL USE: VS read-only buffer bindings <= 64 KB copied at the draw call "); say_dec((i64)nn); say(", of them span candidates (previously read at execute time) "); say_dec((i64)g_w46ps_n[1]); say("\n"); } }
        int w50rv = g_w50_ramvs && g_ngf_c5_probeps && cw->ps == g_ngf_c5_probeps && x->stage == UDRC_VS && bytes && !wq1; if (w50rv) w46ps = 1;   /* w50 RAWVS (--ngf-diag-ramvs, dev): the probed draws' VS buffers = RAM bytes at the draw call */
        if (bytes && !wq1 && !w46ps && nm_cand(base, bytes, type)) { cw->na[cw->nb] = base; cw->nl[cw->nb] = (u32)nbytes; }   /* w60_194: RAM copy now; moved to the span at submission if it overlaps GPU-written memory */
        u32 hid = 0; u64 hoff = 0;
        int lrnb = 0; if (g_w50_dgxa && !wq1 && bytes) { u64 k_ = base | ((bytes & 0xFFFFFFull) << 40), hh_ = ((base >> 4) ^ bytes * 0x9E37u) & 65535; lrnb = __atomic_load_n(&g_w50_dgxa[hh_], __ATOMIC_RELAXED) == k_; }   /* n258: a learned (versioned) range */
        if (lrnb && g_w50_dgraw) __atomic_add_fetch(&g_w50_dgrn[4], 1, __ATOMIC_RELAXED);
        int w47cf = g_ngf_cefill && dw == 2;   /* hi3c: a pointer table CEFILL noted is filled into its private copy at submit (needs cw->src): never in place */
        if (g_w47_hi_on && w47ro && !wq1) __atomic_add_fetch(&g_w47_hic[11], 1, __ATOMIC_RELAXED);
        else if (g_w47_hi_on && w47cf && bytes && !wq1) __atomic_add_fetch(&g_w47_hic[12], 1, __ATOMIC_RELAXED);
        if (!(lrnb && g_w50_dgraw) && !w46ps && g_w47_hi_on && bytes && !wq1 && !w47ro && !w47cf && (type == UDR_BIND_UNIFORM_BUFFER || type == UDR_BIND_STORAGE_BUFFER) &&
            w47_hi_find(base, (bytes + 3) & ~3ull, type == UDR_BIND_UNIFORM_BUFFER, &hid, &hoff)) {   /* w47 HOSTIMPORT (--ngf-hostimport, dev, OFF): read in place, no per-draw copy */
            if (lrnb) __atomic_add_fetch(&g_w50_dgrn[0], 1, __ATOMIC_RELAXED);
            b.type = type; b.id = hid; b.offset = hoff; b.range = (bytes + 3) & ~3ull; cw->src[cw->nb] = 0; cw->srcn[cw->nb] = 0;   /* (span candidate kept: GPU-written memory still moves to its span) */
        } else if (!(lrnb && g_w50_dgraw) && !w46ps && g_w47_imact && bytes && !wq1 && !w47ro && !w47cf && (type == UDR_BIND_UNIFORM_BUFFER || type == UDR_BIND_STORAGE_BUFFER) && w47_im_bind(base, bytes, &cw->rep, &hoff, 0)) {   /* w47 IMMUT (--ngf-c5-immut, dev, OFF): the range's one pool copy, no hash / copy */
            if (lrnb) __atomic_add_fetch(&g_w50_dgrn[1], 1, __ATOMIC_RELAXED);
            b.type = type; b.id = g_w47_imbuf; b.offset = hoff; b.range = (bytes + 3) & ~3ull; cw->src[cw->nb] = base; cw->srcn[cw->nb] = (u32)bytes;   /* (as the old path: span candidate kept, src = the game memory) */
        } else {
        int ctn = !(lrnb && g_w50_dgraw) && g_c5_ct && g_pt_on && type == UDR_BIND_STORAGE_BUFFER && !wq1 && !w46ps && !w50rv && !w47cf && dw >= 4 && bytes >= 1024 && bytes <= C5_BUF_CAP && x->b_binding[j] < G2S_BIAS_BINDING;   /* w50 CONTAIN */
        if (ctn) { u64 o2 = 0; int hit = 0, dec = 0; C5Ct ce;
            if (g_w50_tfast && g_ngf_p1cr) {   /* w50 TFAST: the CONTAIN lookup without the lock (P1c-R: no GPU-written lookup at record time) */
                u32 q1 = __atomic_load_n(&g_c5_ctsq, __ATOMIC_ACQUIRE);
                if (!(q1 & 1)) { u64 ep = __atomic_load_n(&g_c5_ep, __ATOMIC_RELAXED);
                    for (int q = 0; q < 2 && !hit; q++) { C5Ct *e = &g_c5_ct[((base >> 8) - (u64)q) & (C5_CT_N - 1)];
                        C5Ct v; v.base = __atomic_load_n(&e->base, __ATOMIC_RELAXED); v.cb = __atomic_load_n(&e->cb, __ATOMIC_RELAXED); v.off = __atomic_load_n(&e->off, __ATOMIC_RELAXED); v.ep = __atomic_load_n(&e->ep, __ATOMIC_RELAXED);
                        if (v.ep == ep && v.cb && v.base <= base && base - v.base < 256 && v.base + v.cb >= base + bytes) { ce = v; hit = 1; } }
                    __atomic_thread_fence(__ATOMIC_ACQUIRE);
                    if (__atomic_load_n(&g_c5_ctsq, __ATOMIC_RELAXED) == q1) dec = 1; else hit = 0; }
                __atomic_add_fetch(&g_w50_tfn[dec ? 8 : 9], 1, __ATOMIC_RELAXED);
                if (dec && hit && !cw->rep && nm_rf_on()) { c5_lock(); nm_rf_open_l(&cw->rep); c5_unlock(); } }
            if (!dec) {
            c5_lock();
            if (!w47_wr_find(base, bytes, &o2)) for (int q = 0; q < 2 && !hit; q++) { C5Ct *e = &g_c5_ct[((base >> 8) - (u64)q) & (C5_CT_N - 1)];
                if (e->ep == g_c5_ep && e->cb && e->base <= base && base - e->base < 256 && e->base + e->cb >= base + bytes) { ce = *e; hit = 1; } }
            if (hit) nm_rf_open_l(&cw->rep);   /* the record holds the epoch, as a copy would */
            c5_unlock(); }
            if (hit && g_w50_ctv && g_w50_cth) { u64 *hv = &g_w50_cth[((ce.base >> 8) & (C5_CT_N - 1)) * 2]; u64 sb = __atomic_load_n(&hv[0], __ATOMIC_ACQUIRE), sh = __atomic_load_n(&hv[1], __ATOMIC_ACQUIRE);
                if (sb != ce.base || !sh) __atomic_add_fetch(&g_w50_ctvn[2], 1, __ATOMIC_RELAXED);
                else { __atomic_add_fetch(&g_w50_ctvn[0], 1, __ATOMIC_RELAXED);
                    if ((c5_hash((const u8 *)ce.base, ce.cb) | 1) != sh) { __atomic_add_fetch(&g_w50_ctvn[1], 1, __ATOMIC_RELAXED); if (g_w50_ctv == 2) { hit = 0; __atomic_add_fetch(&g_w50_ctvn[3], 1, __ATOMIC_RELAXED); } } } }
            if (hit) { u32 bias = (u32)(base - ce.base); b.type = type; b.id = g_c5_ring; b.offset = ce.off; b.range = ((u64)bias + bytes + 3) & ~3ull;
                cw->src[cw->nb] = ce.base; cw->srcn[cw->nb] = (u32)ce.cb; cw->bz[cw->nb] = (u16)bias;
                if (lrnb) __atomic_add_fetch(&g_w50_dgrn[2], 1, __ATOMIC_RELAXED);
                g_w50_ctnn[0]++; g_w50_ctnn[1] += bytes; goto w50_ctn_done; } }
        { u64 cbytes = bytes; if (ctn && nsh_rd_ok(base, bytes + 256)) cbytes = bytes + 256;
        u32 why = w50rv ? 0x57A57Au : 0;
        if (lrnb) __atomic_add_fetch(&g_w50_dgrn[3], 1, __ATOMIC_RELAXED);
        if (lrnb && g_w50_ngfw) cw->njs = __atomic_load_n(&g_w50_njh, __ATOMIC_ACQUIRE);   /* n263 NGFW: the journal position BEFORE the draw-call copy */
        if (!why && lrnb && g_w50_dgraw) { why = 0x5FE5u; __atomic_add_fetch(&g_w50_dgfn[0], 1, __ATOMIC_RELAXED); }   /* n258 RAW: the FRESH copy (content-checked same-flip reuse only) */
        if (!why && g_w50_dgfr && g_w50_dgxa && !wq1 && bytes) { u64 k_ = base | ((bytes & 0xFFFFFFull) << 40), hh_ = ((base >> 4) ^ bytes * 0x9E37u) & 65535; if (__atomic_load_n(&g_w50_dgxa[hh_], __ATOMIC_RELAXED) == k_) { why = 0x5FE5u; __atomic_add_fetch(&g_w50_dgfn[0], 1, __ATOMIC_RELAXED); } }   /* n256 FRESH: a learned range is copied with a content check (no same-flip shortcut) */
        u64 off; if (why == 0x5FE5u && g_n275_ns && g_n274_msk && g_w50_dgmrg && !wq1 && bytes && !(base & 3) && n275_cov(base, base + ((bytes + 3) & ~3ull))) {   /* n275 NOSNAP: wholly GPU-owned at the draw call - the snapshot would never be used (n272/n274) */
            off = N275_SENT; cbytes = bytes; __atomic_add_fetch(&g_n275_nsn[0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_n275_nsn[1], bytes, __ATOMIC_RELAXED); }
        else off = c5_copy_s(base, cbytes, &why, wq1, &cw->rep, C5RF_BIND); if (w50rv) __atomic_add_fetch(&g_w50_rvn, 1, __ATOMIC_RELAXED);
        if (off == ~0ull) { cw->bad = why; return; }
        if (wq1) { c5_cnt(C5R_GPUW, 1); if (bytes) c5_wr_note(base, bytes, off); }
        b.type = type; b.id = g_c5_ring; b.offset = off; b.range = bytes ? (bytes + 3) & ~3ull : 256;
        cw->src[cw->nb] = wq1 || !bytes ? 0 : base; cw->srcn[cw->nb] = (u32)cbytes;
        if (ctn && cbytes > bytes && g_w50_ctv && g_w50_cth) { u64 *hv = &g_w50_cth[((base >> 8) & (C5_CT_N - 1)) * 2]; u64 h_ = c5_hash((const u8 *)base, cbytes) | 1; c5_lock(); __atomic_store_n(&hv[0], base, __ATOMIC_RELEASE); __atomic_store_n(&hv[1], h_, __ATOMIC_RELEASE); c5_unlock(); }   /* w50 CTNVERIFY: hash of the padded bytes (taken just after the copy) */
        if (ctn && cbytes > bytes) { c5_lock(); C5Ct *e = &g_c5_ct[(base >> 8) & (C5_CT_N - 1)]; __atomic_store_n(&g_c5_ctsq, g_c5_ctsq + 1, __ATOMIC_RELAXED); __atomic_thread_fence(__ATOMIC_RELEASE);
            e->base = base; e->cb = cbytes; e->off = off; e->ep = g_c5_ep; __atomic_store_n(&g_c5_ctsq, g_c5_ctsq + 1, __ATOMIC_RELEASE); c5_unlock(); g_w50_ctnn[2]++; } }
        w50_ctn_done:;
        }
        }
    }
    b.binding = x->b_binding[j];
    cw->sn[cw->nb] = 0;
    if (cw->njs) { if (g_c5_bsn && !g_c5_sn) cw->sn[cw->nb] = cw->njs; cw->njs = 0; }   /* n263 NGFW: kept per binding (g_c5_bsn) */
    if (g_w50_dglate && !g_c5_sn && g_c5_bsn && cw->src[cw->nb] && cw->srcn[cw->nb] && cw->srcn[cw->nb] != 0xFFFFFFFFu) { u64 a_ = cw->src[cw->nb], n_ = cw->srcn[cw->nb] < 65536u ? cw->srcn[cw->nb] : 65536u; if (nsh_rd_ok(a_, n_)) cw->sn[cw->nb] = (u32)c5_hash((const u8 *)a_, n_) | 1u; }   /* n254: draw-call hash of a learned-range copy */
    if (g_w50_mfast && !g_w50_ngfw && !g_c5_sn && g_c5_bsn && g_w50_dgxa && cw->src[cw->nb] && cw->srcn[cw->nb] && cw->srcn[cw->nb] != 0xFFFFFFFFu && cw->src[cw->nb] == cw->na[cw->nb]) { u64 a_ = cw->src[cw->nb], n_ = cw->srcn[cw->nb], k_ = a_ | ((n_ & 0xFFFFFFull) << 40), hh_ = ((a_ >> 4) ^ n_ * 0x9E37u) & 65535;   /* n261 MFAST: the draw-call hash of a learned range (whole range, 1 MB cap) */
        if (__atomic_load_n(&g_w50_dgxa[hh_], __ATOMIC_RELAXED) == k_) { u64 hn_ = n_ < (1u << 20) ? n_ : (1u << 20); if (nsh_rd_ok(a_, hn_)) cw->sn[cw->nb] = (u32)c5_hash((const u8 *)a_, hn_) | 1u; } }
    if (OW_ORA() && !g_c5_sn && g_c5_bsn && cw->srcn[cw->nb] == 0xFFFFFFFFu && cw->na[cw->nb] && cw->nl[cw->nb] && cw->nl[cw->nb] <= C5_BUF_CAP) { u64 a_ = cw->na[cw->nb], n_ = cw->nl[cw->nb]; if (nsh_rd_ok(a_, n_)) cw->sn[cw->nb] = ow_hsamp(a_, n_); }   /* n491: whole binding / samples */
    else if ((g_w50_dgen || OW_ORA()) && !g_c5_sn && g_c5_bsn && cw->srcn[cw->nb] == 0xFFFFFFFFu && cw->na[cw->nb] && cw->nl[cw->nb]) { u64 a_ = cw->na[cw->nb], n_ = cw->nl[cw->nb] < 65536u ? cw->nl[cw->nb] : 65536u; if (nsh_rd_ok(a_, n_)) cw->sn[cw->nb] = (u32)c5_hash((const u8 *)a_, n_) | 1u; }   /* n249 DGEN compact: the draw-call hash of an RMIR binding */
    if (g_c5_sn) { u32 si = __atomic_fetch_add(&g_c5_nsn, 1, __ATOMIC_RELAXED) % C5_SN_N; C5Sn *q = &g_c5_sn[si]; h_memset(q, 0, sizeof *q); q->dw = dw; q->type = type;
        if (nsh_use_of(type) != 2) { for (u32 i = 0; i < dw && i < 28; i++) q->w[i] = w[i]; }
        else { for (u32 i = 0; i < dw && i < 4; i++) q->w[i] = w[i];
            u64 base = 0, bytes = 0; if (dw >= 4) { u64 stride = (w[1] >> 16) & 0x3FFF; base = (u64)w[0] | ((u64)(w[1] & 0xFFF) << 32); bytes = stride ? stride * (u64)w[2] : (u64)w[2]; } else if (dw == 2) { base = ((u64)w[0] | (u64)w[1] << 32) & 0xFFFFFFFFFFFFull; bytes = 96; }
            q->base = base; q->bytes = bytes; u64 nb = bytes < 96 ? bytes : 96; if (base && nb && nsh_rd_ok(base, nb)) mem_copy(&q->w[4], (const void *)base, nb);
            if ((g_w50_dsb || g_w50_dgen) && base && bytes) { u64 hn = bytes < 65536 ? bytes : 65536; if (nsh_rd_ok(base, hn)) { q->h = c5_hash((const u8 *)base, hn) | 1; q->hn = (u32)hn; } } }   /* n247 DRAWSUB */
        cw->sn[cw->nb] = si + 1; }
    cw->b[cw->nb++] = b;
}
/* w60_235: bounded wait (C5 window only, --ngf-c5-pipewait). The translation threads and the pipeline pool move a pipeline /
   variant to READY or FAILED on their own (nothing here holds a lock they take). Up to 10 s per wait; after 3 timeouts the window
   stops waiting (a stuck build must not stall the game for minutes) - every draw still skipped stays counted ('pipeline not
   ready' / 'no VkPipeline' / 'CS translation pending'), and coverage_check FAILS any of them. */
static u32 g_w50_pws;   /* w50 PWSPIN (--ngf-c5-pipewait-spin, dev, OFF) */
static int c5_pw_pending_p(u32 i) { u32 st = __atomic_load_n(&g_nsh_pipe[i].state, __ATOMIC_ACQUIRE); return st != NP_READY && st != NP_FAILED; }
static int c5_pw_pending_v(u32 v) { return __atomic_load_n(&g_nsh_var[v].state, __ATOMIC_ACQUIRE) == NV_QUEUED; }
static void c5_pw_wait(int is_var, u32 i) {
    if (!g_ngf_c5_pipewait || g_c5_pw_giveup >= 3) return;
    if (is_var ? !c5_pw_pending_v(i) : !c5_pw_pending_p(i)) return;
    u64 t0 = plat_ticks(), f = plat_ticks_per_sec(), lim = f * 10;
    if (g_w50_pws) { u64 sp = f / 500;   /* w50 PWSPIN (--ngf-c5-pipewait-spin, dev, OFF): the first 2 ms of a wait yield the core instead of sleeping (a build from the
                                            pipeline cache often finishes well inside one Sleep(1) tick), then Sleep(1) as before */
        while ((is_var ? c5_pw_pending_v(i) : c5_pw_pending_p(i)) && plat_ticks() - t0 < sp) Sleep(0); }
    while ((is_var ? c5_pw_pending_v(i) : c5_pw_pending_p(i)) && plat_ticks() - t0 < lim) Sleep(1);
    u64 us = (plat_ticks() - t0) * 1000000 / f;
    __atomic_add_fetch(&g_c5_pw_n, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_c5_pw_us, us, __ATOMIC_RELAXED); if (us > g_c5_pw_max_us) g_c5_pw_max_us = us;
    if (is_var ? c5_pw_pending_v(i) : c5_pw_pending_p(i)) { __atomic_add_fetch(&g_c5_pw_to, 1, __ATOMIC_RELAXED); g_c5_pw_giveup++; }
}
static void c5_pw_wait_chain(u32 i) {   /* a pipeline and the base / dedupe target its VkPipeline comes from (as c5_pipe_resolve walks) */
    for (int hop = 0; hop < 4 && i < NSH_PIPE_N; hop++) {
        c5_pw_wait(0, i); const NshPipe *p = &g_nsh_pipe[i];
        if (__atomic_load_n(&p->state, __ATOMIC_ACQUIRE) != NP_READY || p->pipe) return;
        if (p->alias == 1 && p->base1) i = p->base1 - 1; else if (p->alias == 2 && p->pad) i = p->pad - 1; else return;
    }
}
static int c5_pipe_resolve(u32 i) {   /* the pipeline (index) whose VkPipeline a ready pipeline uses; -1 none */
    for (int hop = 0; hop < 4 && i < NSH_PIPE_N; hop++) {
        const NshPipe *p = &g_nsh_pipe[i];
        if (__atomic_load_n(&p->state, __ATOMIC_ACQUIRE) != NP_READY) return -1;
        if (p->pipe) return (int)i;
        if (p->alias == 1 && p->base1) i = p->base1 - 1; else if (p->alias == 2 && p->pad) i = p->pad - 1; else return -1;
    }
    return -1;
}
static void c5_im_note(u32 id, u32 fmt, u32 w, u32 h);
/* w60_130: colour ALIASES. The game reuses render-target memory for targets of other sizes / formats within a frame (menu: one
   1920x1080 RGBA8 range is also a 240x135 / 480x270 / 960x540 target). The registry knows one image per range, so those draws
   landed in the big image (N173). A target whose typed size (setRenderTarget) or format differs from the registry image is
   rendered into a C5-owned image per (base, format, size), kept for the run; a sampled T# at that base with that size reads it. */
static u32 c5_new_id(void);
typedef struct { u64 base; u32 fmt, w, h, id, d, seq; } C5Ca;   /* seq: w46_m9_16 identity (ngf_res_same) */
static int c5_live(u64 base, u32 *seq) { return ngf_res_same(base, seq); }   /* w46_m9_16: 0 = the entry was made for a surface that has since left / been replaced at this address */
//   /* d: w60_169 depth of a 3D alias (0 = 2D) */
enum { C5_CA_N = 1024 };
static C5Ca g_c5_ca[C5_CA_N]; static u32 g_c5_nca;
/* w60_150: the image that last wrote each base, in recording order (colour targets, storage images). N213: a compute dispatch after
   the lighting writes a storage alias at the G-buffer normals' memory; the next frame's lighting found that alias instead of the
   target the G-buffer draws had just written. A sampled read takes an alias only if no registry target wrote the base after it. */
enum { C5_LW_N = 1024 };
static struct { u64 base; u32 id, seq; } g_c5_lw[C5_LW_N]; static u32 g_c5_nlw;
enum { C5_DW_N = 512 }; static u64 g_c5_dw[C5_DW_N]; static u32 g_c5_ndw;   /* w60_182: bases used as depth / stencil targets in the window */
/* P1c-R R18 (--ngf-p1cr): the base tables carry the epoch of their last note. Full: the least recently noted entry (not this flip) is
   replaced, else the note is dropped and counted. Entries of a destroyed registry surface or of an evicted C5 image are purged. */
static u32 g_c5_lwe[C5_LW_N], g_c5_dwe[C5_DW_N];
static void c5_lw_drop_id(u32 id) {   /* under c5_lock */
    for (u32 i = 0; i < g_c5_nlw; ) if (g_c5_lw[i].id == id) { C5_TSQ_B(); u64 ob = g_c5_lw[i].base; g_c5_nlw--; g_c5_lw[i] = g_c5_lw[g_c5_nlw]; g_c5_lwe[i] = g_c5_lwe[g_c5_nlw]; w47_rk_bump(ob); c5_cnt(C5R_P1PURGE, 1); C5_TSQ_E(); } else i++;
}
/* w50 TFAST (--ngf-c5-tfast, dev, OFF): the per-draw notes of a target that is already recorded with this flip's stamp are no-ops;
   a lock-free check (thread's last slot, c5_lock sequence unchanged and even across the reads) skips them. Exactly the same tables. */
static u32 g_w50_tfh[3][64][16];   /* w50 TFAST: per-thread slot hints, 16 per table keyed by the target (thread id hashed; a collision only costs a locked call - every hit is verified) */
static u32 *w50_tfh(u32 k, u64 key) { return &g_w50_tfh[k][(GetCurrentThreadId() * 2654435761u) >> 26][(u32)((key * 0x9E3779B97F4A7C15ull) >> 60)]; }
#define t_w50_lwh (*w50_tfh(0, base))
#define t_w50_dwh (*w50_tfh(1, base))
#define t_w50_imh (*w50_tfh(2, id))
static void c5_lw_note_p1(u64 base, u32 id) {
    if (g_w50_tfast) { u32 s1 = __atomic_load_n(&g_c5_tsq, __ATOMIC_ACQUIRE), i = t_w50_lwh;
        if (!(s1 & 1) && i < C5_LW_N) { int hit = __atomic_load_n(&g_c5_lw[i].base, __ATOMIC_RELAXED) == base && __atomic_load_n(&g_c5_lw[i].id, __ATOMIC_RELAXED) == id
                && __atomic_load_n(&g_c5_lw[i].seq, __ATOMIC_RELAXED) == ngf_res_pseq() && __atomic_load_n(&g_c5_lwe[i], __ATOMIC_RELAXED) == (u32)__atomic_load_n(&g_c5_ep, __ATOMIC_RELAXED) && i < __atomic_load_n(&g_c5_nlw, __ATOMIC_RELAXED);
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (hit && __atomic_load_n(&g_c5_tsq, __ATOMIC_RELAXED) == s1) { __atomic_add_fetch(&g_w50_tfn[0], 1, __ATOMIC_RELAXED); return; } }
        __atomic_add_fetch(&g_w50_tfn[1], 1, __ATOMIC_RELAXED); }
    c5_lock(); u32 ep = (u32)g_c5_ep, i = 0; for (; i < g_c5_nlw; i++) if (g_c5_lw[i].base == base) break;
    t_w50_lwh = i;
    if (i == C5_LW_N) { u32 b = 0; for (u32 k = 1; k < C5_LW_N; k++) if (g_c5_lwe[k] < g_c5_lwe[b]) b = k; if (g_c5_lwe[b] < ep) { i = b; c5_cnt(C5R_P1PURGE, 1); } }
    if (i < C5_LW_N) { u64 ob = i < g_c5_nlw ? g_c5_lw[i].base : 0; int rkc = g_w47_rk && (i >= g_c5_nlw || ob != base || g_c5_lw[i].id != id || g_c5_lw[i].seq != ngf_res_pseq());   /* w47 RCACHE */
        int chg = i >= g_c5_nlw || ob != base || g_c5_lw[i].id != id || g_c5_lw[i].seq != ngf_res_pseq() || g_c5_lwe[i] != ep; if (chg) C5_TSQ_B();   /* w50 TFAST */
        g_c5_lw[i].base = base; g_c5_lw[i].id = id; g_c5_lw[i].seq = ngf_res_pseq(); g_c5_lwe[i] = ep; if (i == g_c5_nlw) g_c5_nlw++; if (rkc) { w47_rk_bump(base); if (ob != base) w47_rk_bump(ob); } if (chg) C5_TSQ_E(); } else c5_cnt(C5R_P1LWF, 1);
    c5_unlock();
}
static void c5_dw_note_p1(u64 base) {
    if (g_w50_tfast) { u32 s1 = __atomic_load_n(&g_c5_tsq, __ATOMIC_ACQUIRE), i = t_w50_dwh;
        if (!(s1 & 1) && i < C5_DW_N) { int hit = __atomic_load_n(&g_c5_dw[i], __ATOMIC_RELAXED) == base && __atomic_load_n(&g_c5_dwe[i], __ATOMIC_RELAXED) == (u32)__atomic_load_n(&g_c5_ep, __ATOMIC_RELAXED)
                && i < __atomic_load_n(&g_c5_ndw, __ATOMIC_RELAXED);
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (hit && __atomic_load_n(&g_c5_tsq, __ATOMIC_RELAXED) == s1) { __atomic_add_fetch(&g_w50_tfn[2], 1, __ATOMIC_RELAXED); return; } }
        __atomic_add_fetch(&g_w50_tfn[3], 1, __ATOMIC_RELAXED); }
    c5_lock(); u32 ep = (u32)g_c5_ep, i = 0; for (; i < g_c5_ndw; i++) if (g_c5_dw[i] == base) break;
    t_w50_dwh = i;
    if (i == C5_DW_N) { u32 b = 0; for (u32 k = 1; k < C5_DW_N; k++) if (g_c5_dwe[k] < g_c5_dwe[b]) b = k; if (g_c5_dwe[b] < ep) { i = b; c5_cnt(C5R_P1PURGE, 1); } }
    if (i < C5_DW_N) { u64 ob = i < g_c5_ndw ? g_c5_dw[i] : 0; int chg = i >= g_c5_ndw || ob != base || g_c5_dwe[i] != ep; if (chg) C5_TSQ_B();   /* w50 TFAST */
        g_c5_dw[i] = base; g_c5_dwe[i] = ep; if (i == g_c5_ndw) g_c5_ndw++; if (ob != base) { w47_rk_bump(base); w47_rk_bump(ob); } if (chg) C5_TSQ_E(); } else c5_cnt(C5R_P1LWF, 1);
    c5_unlock();
}
static void c5_dw_note(u64 base) { if (!base) return; if (g_ngf_p1cr) { c5_dw_note_p1(base); return; } c5_lock(); u32 i = 0; for (; i < g_c5_ndw; i++) if (g_c5_dw[i] == base) break; if (i == g_c5_ndw && g_c5_ndw < C5_DW_N) { C5_TSQ_B(); g_c5_dw[g_c5_ndw++] = base; w47_rk_bump(base); C5_TSQ_E(); } c5_unlock(); }
static int c5_dw_has(u64 base) { int r = 0; c5_lock(); for (u32 i = 0; i < g_c5_ndw; i++) if (g_c5_dw[i] == base) { r = 1; break; } c5_unlock(); return r; }
static int c5_lw_has(u64 base) { int r = 0; c5_lock(); for (u32 i = 0; i < g_c5_nlw; i++) if (g_c5_lw[i].base == base && c5_live(base, &g_c5_lw[i].seq)) { r = 1; break; } c5_unlock(); return r; }   /* w60_173: C5 renders / stores to this base (GPU data, never in game memory) */
static int w47_fx_lwdw(u64 base) {   /* w47 FRESHIDX: c5_lw_has || c5_dw_has under ONE c5_lock take (same tests, same counters) */
    if (g_w50_tfast) {   /* w50 TFAST: the same two read-only scans without the lock (table sequence even and unchanged; the registry-identity memo
                            of a live entry is not written back here - the locked path updates it) */
        u32 q1 = __atomic_load_n(&g_c5_tsq, __ATOMIC_ACQUIRE);
        if (!(q1 & 1)) { int r = 0; u32 nl = __atomic_load_n(&g_c5_nlw, __ATOMIC_RELAXED), nd = __atomic_load_n(&g_c5_ndw, __ATOMIC_RELAXED); if (nl > C5_LW_N) nl = C5_LW_N; if (nd > C5_DW_N) nd = C5_DW_N;
            int memo = 0;   /* a live entry whose registry-identity memo must move forward (c5_live writes it): the locked path does that */
            for (u32 i = 0; i < nl; i++) if (__atomic_load_n(&g_c5_lw[i].base, __ATOMIC_RELAXED) == base) { u32 sq0 = __atomic_load_n(&g_c5_lw[i].seq, __ATOMIC_RELAXED), sq = sq0; if (c5_live(base, &sq)) { r = 1; if (sq != sq0) memo = 1; break; } }
            if (!r) for (u32 i = 0; i < nd; i++) if (__atomic_load_n(&g_c5_dw[i], __ATOMIC_RELAXED) == base) { r = 2; break; }
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (!memo && __atomic_load_n(&g_c5_tsq, __ATOMIC_RELAXED) == q1) {
                if (r != 1) __atomic_add_fetch(&g_w47_fxc[6], 1, __ATOMIC_RELAXED);
                if (r == 1) c5_cnt(C5R_FRESHRT, 1); else if (r == 2) c5_cnt(C5R_FRESHDT, 1);
                __atomic_add_fetch(&g_w50_tfn[6], 1, __ATOMIC_RELAXED); return r != 0; } }
        __atomic_add_fetch(&g_w50_tfn[7], 1, __ATOMIC_RELAXED); }
    int r = 0; c5_lock();
    for (u32 i = 0; i < g_c5_nlw; i++) if (g_c5_lw[i].base == base && c5_live(base, &g_c5_lw[i].seq)) { r = 1; break; }
    if (!r) for (u32 i = 0; i < g_c5_ndw; i++) if (g_c5_dw[i] == base) { r = 2; break; }
    if (r != 1) g_w47_fxc[6]++;   /* (the old path took the lock twice when the first test failed) */
    c5_unlock();
    if (r == 1) c5_cnt(C5R_FRESHRT, 1); else if (r == 2) c5_cnt(C5R_FRESHDT, 1);
    return r != 0;
}
static void c5_lw_note(u64 base, u32 id) {
    if (!base || !id) return;
    if (g_ngf_p1cr) { c5_lw_note_p1(base, id); return; }   /* P1c-R R18 */
    c5_lock(); u32 i = 0; for (; i < g_c5_nlw; i++) if (g_c5_lw[i].base == base) break;
    if (i < C5_LW_N) { int rkc = g_w47_rk && (i >= g_c5_nlw || g_c5_lw[i].id != id || g_c5_lw[i].seq != ngf_res_pseq());   /* w47 RCACHE */
        C5_TSQ_B(); g_c5_lw[i].base = base; g_c5_lw[i].id = id; g_c5_lw[i].seq = ngf_res_pseq(); if (i == g_c5_nlw) g_c5_nlw++; if (rkc) w47_rk_bump(base); C5_TSQ_E(); }
    c5_unlock();
}
/* P1c-R R14 / R21 (--ngf-p1cr): aliases carry their last use (stamped by every lookup that hands the id to a record). Room is checked
   BEFORE an id is taken; a full table evicts the least recently used alias no record of the window uses (its image destroyed by the
   sweep, its base-table entries purged). Removal keeps the creation order (c5_calias_find2 prefers the newest alias). */
static u32 g_c5_cal[C5_CA_N];
static void c5_ca_del(u32 i) { C5_TSQ_B(); u64 ob = g_c5_ca[i].base; for (u32 k = i + 1; k < g_c5_nca; k++) { g_c5_ca[k - 1] = g_c5_ca[k]; g_c5_cal[k - 1] = g_c5_cal[k]; } g_c5_nca--; w47_rk_bump(ob); C5_TSQ_E(); }   /* under c5_lock */
static u32 c5_ca_lru(void) { u32 b = 0; for (u32 i = 0; i < g_c5_nca; i++) if ((u64)g_c5_cal[i] < g_c5_fep && (!b || g_c5_cal[i] < g_c5_cal[b - 1])) b = i + 1; return b; }   /* under c5_lock: index + 1, 0 none */
static u32 c5_ca_hit(u64 base, u32 fmt, u32 w, u32 h, u32 dd) {   /* under c5_lock: the alias of the key (stamped), 0 none */
    for (u32 i = 0; i < g_c5_nca; i++) if (g_c5_ca[i].base == base && g_c5_ca[i].fmt == fmt && g_c5_ca[i].w == w && g_c5_ca[i].h == h && g_c5_ca[i].d == dd && c5_live(base, &g_c5_ca[i].seq)) { g_c5_cal[i] = (u32)g_c5_ep; return g_c5_ca[i].id; }
    return 0;
}
static u32 c5_calias_d_p1(u64 base, u32 fmt, u32 w, u32 h, u32 dd) {
    c5_lock(); u32 id = c5_ca_hit(base, fmt, w, h, dd), room = id || g_c5_nca < C5_CA_N || c5_ca_lru(); c5_unlock();
    if (id) return id;
    if (!room) { c5_cnt(C5R_P1CAF, 1); return 0; }
    u32 nid = c5_new_id(); if (!nid) return 0;
    u32 vid = 0; u64 vb = 0; int make = 0;
    c5_lock();
    id = c5_ca_hit(base, fmt, w, h, dd);
    if (!id) {
        if (g_c5_nca >= C5_CA_N) { u32 v = c5_ca_lru(); if (v) { const C5Ca *a = &g_c5_ca[v - 1]; vid = a->id; vb = c5_p1_ibytes(a->fmt, a->w, a->h, a->d); c5_lw_drop_id(vid); c5_ca_del(v - 1); } }
        if (g_c5_nca < C5_CA_N) { C5_TSQ_B(); C5Ca *a = &g_c5_ca[g_c5_nca]; a->base = base; a->fmt = fmt; a->w = w; a->h = h; a->d = dd; a->seq = ngf_res_pseq(); a->id = id = nid; g_c5_cal[g_c5_nca] = (u32)g_c5_ep; g_c5_nca++; C5_TSQ_E(); w47_rk_bump(base); make = 1; } }
    c5_unlock();
    if (vid) { c5_cnt(C5R_P1CAEVI, 1); c5_p1_retire(vid, vb); }
    if (!make) { c5_cnt(id ? C5R_P1IDRACE : C5R_P1CAF, 1); return id; }
    UdrImageCreate c; h_memset(&c, 0, sizeof c); c.id = nid; c.type = dd ? UDR_IMG_3D : UDR_IMG_2D; c.format = fmt; c.width = w; c.height = h; c.depth_or_layers = dd ? dd : 1; c.mips = 1;
    c.usage = (dd ? 0 : UDR_USE_COLOR) | UDR_USE_SAMPLED | UDR_USE_TRANSFER | (g_ngf_c5_storage ? UDR_USE_STORAGE : 0); nr_emit(UDR_OP_IMAGE_CREATE, &c, sizeof c, 0, 0);
    c5_p1_vram(c5_p1_ibytes(fmt, w, h, dd), 1);
    return id;
}
static u32 c5_calias_d(u64 base, u32 fmt, u32 w, u32 h, u32 dd);
static u32 c5_calias(u64 base, u32 fmt, u32 w, u32 h) { n319_tgt_add(base); return c5_calias_d(base, fmt, w, h, 0); }
static u32 c5_calias_d(u64 base, u32 fmt, u32 w, u32 h, u32 dd) {   /* dd: w60_169 depth of a 3D alias (0 = 2D) */
    if (g_ngf_p1cr) return c5_calias_d_p1(base, fmt, w, h, dd);   /* P1c-R R14 */
    u32 id = 0;
    c5_lock(); for (u32 i = 0; i < g_c5_nca; i++) if (g_c5_ca[i].base == base && g_c5_ca[i].fmt == fmt && g_c5_ca[i].w == w && g_c5_ca[i].h == h && g_c5_ca[i].d == dd) { id = g_c5_ca[i].id; break; } c5_unlock();
    if (id) return id;
    u32 nid = c5_new_id(); if (!nid) return 0;
    int make = 0;
    c5_lock();
    for (u32 i = 0; i < g_c5_nca; i++) if (g_c5_ca[i].base == base && g_c5_ca[i].fmt == fmt && g_c5_ca[i].w == w && g_c5_ca[i].h == h && g_c5_ca[i].d == dd) { id = g_c5_ca[i].id; break; }
    if (!id && g_c5_nca < C5_CA_N) { C5_TSQ_B(); C5Ca *a = &g_c5_ca[g_c5_nca]; a->base = base; a->fmt = fmt; a->w = w; a->h = h; a->d = dd; a->seq = ngf_res_pseq(); a->id = id = nid; g_c5_nca++; C5_TSQ_E(); w47_rk_bump(base); make = 1; }
    c5_unlock();
    if (make) { UdrImageCreate c; h_memset(&c, 0, sizeof c); c.id = nid; c.type = dd ? UDR_IMG_3D : UDR_IMG_2D; c.format = fmt; c.width = w; c.height = h; c.depth_or_layers = dd ? dd : 1; c.mips = 1;
        c.usage = (dd ? 0 : UDR_USE_COLOR) | UDR_USE_SAMPLED | UDR_USE_TRANSFER | (g_ngf_c5_storage ? UDR_USE_STORAGE : 0);   /* w60_169: a 3D alias is never a colour target */ nr_emit(UDR_OP_IMAGE_CREATE, &c, sizeof c, 0, 0); }   /* w60_148: + storage (the backend keeps the usages the format supports) */
    return id;
}
static int c5_fmt_view_ok(u32 a, u32 b) {   /* same format, or the sRGB / UNORM pair of one RGBA8 layout */
    if (a == b) return 1;
    if ((a == UDR_FMT_R8G8B8A8_UNORM && b == UDR_FMT_R8G8B8A8_SRGB) || (b == UDR_FMT_R8G8B8A8_UNORM && a == UDR_FMT_R8G8B8A8_SRGB)) return 1;
    if ((a == UDR_FMT_B8G8R8A8_UNORM && b == UDR_FMT_B8G8R8A8_SRGB) || (b == UDR_FMT_B8G8R8A8_UNORM && a == UDR_FMT_B8G8R8A8_SRGB)) return 1;
    if (g_w10_viewsz && w10_view_compat(a, b)) { __atomic_add_fetch(&g_w10_bn[3], 1, __ATOMIC_RELAXED); return 1; }   /* audit w10 VIEWSZ */
    return 0;
}
/* audit w10: Vulkan view compatibility of two IR formats (every NGF image is MUTABLE_FORMAT): uncompressed colour formats of one texel size;
   a block-compressed format only with its own class (UNORM / SRGB, UNORM / SNORM, UFLOAT / SFLOAT pairs); depth / stencil formats only with themselves */
static u32 w10_bc_cls(u32 f) {
    switch (f) { case UDR_FMT_BC1_UNORM: case UDR_FMT_BC1_SRGB: return 1; case UDR_FMT_BC2_UNORM: case UDR_FMT_BC2_SRGB: return 2; case UDR_FMT_BC3_UNORM: case UDR_FMT_BC3_SRGB: return 3;
                 case UDR_FMT_BC4_UNORM: case UDR_FMT_BC4_SNORM: return 4; case UDR_FMT_BC5_UNORM: case UDR_FMT_BC5_SNORM: return 5; case UDR_FMT_BC6H_UFLOAT: case UDR_FMT_BC6H_SFLOAT: return 6;
                 case UDR_FMT_BC7_UNORM: case UDR_FMT_BC7_SRGB: return 7; }
    return 0; }
static int w10_is_ds(u32 f) { return f == UDR_FMT_D16_UNORM || f == UDR_FMT_D32_FLOAT || f == UDR_FMT_D32_FLOAT_S8_UINT || f == UDR_FMT_D16_UNORM_S8_UINT; }
static int w10_view_compat(u32 a, u32 b) {
    if (a == b) return 1;
    if (!a || !b || w10_is_ds(a) || w10_is_ds(b)) return 0;
    u32 ca = w10_bc_cls(a), cb = w10_bc_cls(b);
    if (ca || cb) return ca == cb;
    u32 ba = udr_format_bytes(a); return ba && ba == udr_format_bytes(b); }
static int w10_gpuw(u64 base) {   /* 1 = C5 renders / stores to this base in the window (a live last-writer entry, or a depth / stencil base): one lock take */
    int r = 0; c5_lock();
    for (u32 i = 0; i < g_c5_nlw; i++) if (g_c5_lw[i].base == base && c5_live(base, &g_c5_lw[i].seq)) { r = 1; break; }
    if (!r) for (u32 i = 0; i < g_c5_ndw; i++) if (g_c5_dw[i] == base) { r = 1; break; }
    c5_unlock(); return r; }
/* a sampled T# (base, size, format) -> the alias image written at that base with that size (0 none); *vf = the view format */
static void c5_ca_diag(u64 base, u32 tw, u32 th, u32 tf, u32 got) {   /* w60_167 diag (--ngf-c5-probe-ps): why a sampled read did / did not take an alias */
    static volatile u32 s_n; if (__atomic_add_fetch(&s_n, 1, __ATOMIC_RELAXED) > 48) return;
    char t[20]; nsh_hex16(t, base); say("  NGF C5 alias diag: T# base 0x"); say(t); say(" "); say_dec((i64)tw); say("x"); say_dec((i64)th); say(" fmt "); say_dec((i64)tf);
    say(" -> alias 0x"); nsh_hex16(t, got); say(t + 8);
    c5_lock(); u32 lw = 0; for (u32 i = 0; i < g_c5_nlw; i++) if (g_c5_lw[i].base == base) { lw = g_c5_lw[i].id; break; }
    say("; last writer 0x"); nsh_hex16(t, lw); say(t + 8); say("; aliases at the base:");
    for (u32 i = 0; i < g_c5_nca; i++) { const C5Ca *a = &g_c5_ca[i]; if (a->base != base) continue; say(" [0x"); nsh_hex16(t, a->id); say(t + 8); say(" "); say_dec((i64)a->w); say("x"); say_dec((i64)a->h); say(" fmt "); say_dec((i64)a->fmt); say("]"); }
    c5_unlock(); say("\n");
}
static u32 c5_calias_find(u64 base, u32 tw, u32 th, u32 tf, u32 *vf) { return c5_calias_find2(base, tw, th, tf, vf, 0); }
/* w46_m9_25 (diagnostic, with --ngf-life-frames): the images C5 made itself, which the registry table does not hold: aliases (colour / storage
   targets at a game base in a format or size no registered image has) and last writers per base. Read without the C5 lock (called inside nr_emit). */
static void c5_dump_alias(u32 fl) {
    char p[300]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_alias_"); sb_d(&sb, (i64)fl); sb_s(&sb, ".tsv");
    void *fh = plat_open_write(p); if (!fh) return;
    plat_write(fh, "kind\tid\tbase\tfmt\tw\th\tdepth\n");
    for (u32 i = 0; i < g_c5_nca; i++) { const C5Ca *a = &g_c5_ca[i]; char L[200]; Sb x = {L, 0, sizeof L - 1};
        sb_s(&x, "alias\t"); sb_x(&x, a->id); sb_s(&x, "\t"); sb_x(&x, a->base); sb_s(&x, "\t"); sb_d(&x, a->fmt); sb_s(&x, "\t"); sb_d(&x, a->w); sb_s(&x, "\t"); sb_d(&x, a->h); sb_s(&x, "\t"); sb_d(&x, a->d); sb_s(&x, "\n"); L[x.n] = 0; plat_write(fh, L); }
    for (u32 i = 0; i < g_c5_nlw; i++) { char L[200]; Sb x = {L, 0, sizeof L - 1};
        sb_s(&x, "last_writer\t"); sb_x(&x, g_c5_lw[i].id); sb_s(&x, "\t"); sb_x(&x, g_c5_lw[i].base); sb_s(&x, "\t0\t0\t0\t0\n"); L[x.n] = 0; plat_write(fh, L); }
    plat_close(fh);
}
static u32 c5_calias_vol(u64 base, u32 w, u32 h, u32 dd, u32 fmt) {   /* w60_169: the 3D alias a storage write made at this base (exact size / depth / format) */
    u32 id = 0; c5_lock(); for (u32 i = 0; i < g_c5_nca; i++) { C5Ca *a = &g_c5_ca[i]; if (a->base == base && a->d == dd && a->w == w && a->h == h && a->fmt == fmt && c5_live(base, &a->seq)) { id = a->id; if (g_ngf_p1cr) g_c5_cal[i] = (u32)g_c5_ep; break; } } c5_unlock(); return id; }
static u32 c5_calias_find2(u64 base, u32 tw, u32 th, u32 tf, u32 *vf, int nolw) {   /* nolw (w60_168): no last-writer rule (decided at execution) */
    u32 id = 0, inc = 0; *vf = 0;
    if (g_w50_tfast2 && g_ngf_p1cr) {   /* w50 TFAST2 (--ngf-c5-tfast2, dev, OFF): the lookup without the lock when it has no side effect (the alias already stamped this flip, no
                                          registry-identity memo to move, no format-view histogram entry); else the locked path below */
        u32 q1 = __atomic_load_n(&g_c5_tsq, __ATOMIC_ACQUIRE);
        if (!(q1 & 1)) { u32 ep = (u32)__atomic_load_n(&g_c5_ep, __ATOMIC_RELAXED), nca = __atomic_load_n(&g_c5_nca, __ATOMIC_RELAXED), fid = 0, fvf = 0; int ok = 1; if (nca > C5_CA_N) nca = C5_CA_N;
            for (u32 i = nca; i-- > 0; ) { C5Ca *a = &g_c5_ca[i]; if (__atomic_load_n(&a->base, __ATOMIC_RELAXED) != base || __atomic_load_n(&a->d, __ATOMIC_RELAXED)) continue;
                u32 aw = __atomic_load_n(&a->w, __ATOMIC_RELAXED), ah = __atomic_load_n(&a->h, __ATOMIC_RELAXED); if (aw < tw || ah < th || aw - tw >= 64 || ah - th >= 64 || ((nolw & 2) && (aw != tw || ah != th))) continue;
                u32 sq0 = __atomic_load_n(&a->seq, __ATOMIC_RELAXED), sq = sq0; if (!c5_live(base, &sq)) continue; if (sq != sq0) { ok = 0; break; }
                u32 af = __atomic_load_n(&a->fmt, __ATOMIC_RELAXED); if (!c5_fmt_view_ok(af, tf)) { ok = 0; break; }
                fid = __atomic_load_n(&a->id, __ATOMIC_RELAXED); fvf = af == tf ? 0 : tf; if (__atomic_load_n(&g_c5_cal[i], __ATOMIC_RELAXED) != ep) ok = 0; break; }
            int lastw = 0;
            if (ok && fid && g_ngf_c5_storage && !(nolw & 1)) { u32 lw = 0, nl = __atomic_load_n(&g_c5_nlw, __ATOMIC_RELAXED); if (nl > C5_LW_N) nl = C5_LW_N;
                for (u32 i = 0; i < nl; i++) if (__atomic_load_n(&g_c5_lw[i].base, __ATOMIC_RELAXED) == base) { u32 sq0 = __atomic_load_n(&g_c5_lw[i].seq, __ATOMIC_RELAXED), sq = sq0; if (c5_live(base, &sq)) { if (sq != sq0) ok = 0; lw = __atomic_load_n(&g_c5_lw[i].id, __ATOMIC_RELAXED); break; } }
                int al = 0; for (u32 i = 0; i < nca; i++) if (__atomic_load_n(&g_c5_ca[i].id, __ATOMIC_RELAXED) == lw) { al = 1; break; }
                if (lw && lw != fid && !al) lastw = 1; }
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (ok && __atomic_load_n(&g_c5_tsq, __ATOMIC_RELAXED) == q1) { __atomic_add_fetch(&g_w50_tfn[12], 1, __ATOMIC_RELAXED);
                if (lastw) { c5_cnt(C5R_LASTW, 1); return 0; }
                *vf = fvf; return fid; } }
        __atomic_add_fetch(&g_w50_tfn[13], 1, __ATOMIC_RELAXED); }
    c5_lock();
    for (u32 i = g_c5_nca; i-- > 0; ) { C5Ca *a = &g_c5_ca[i]; if (a->base != base || a->d) continue;
        if (a->w < tw || a->h < th || a->w - tw >= 64 || a->h - th >= 64) continue;
        if ((nolw & 2) && (a->w != tw || a->h != th)) continue;   /* audit w10 MIPALIAS: exact level size */
        if (!c5_live(base, &a->seq)) continue;   /* w46_m9_16 */
        if (!c5_fmt_view_ok(a->fmt, tf)) { inc = 1;   /* w46_m9_25: which base / formats (under the C5 lock) */
            for (u32 j = 0; j < 8; j++) { u64 *q = g_c5_calv_h[j]; if (q[5] && q[0] == base && q[1] == a->fmt && q[2] == tf && q[3] == a->w && q[4] == a->h) { q[5]++; break; } if (!q[5]) { q[0] = base; q[1] = a->fmt; q[2] = tf; q[3] = a->w; q[4] = a->h; q[5] = 1; break; } }
            continue; }
        id = a->id; *vf = a->fmt == tf ? 0 : tf; if (g_ngf_p1cr) g_c5_cal[i] = (u32)g_c5_ep; break; }
    if (id && g_ngf_c5_storage && !(nolw & 1)) { u32 lw = 0; for (u32 i = 0; i < g_c5_nlw; i++) if (g_c5_lw[i].base == base && c5_live(base, &g_c5_lw[i].seq)) { lw = g_c5_lw[i].id; break; }
        int al = 0; for (u32 i = 0; i < g_c5_nca; i++) if (g_c5_ca[i].id == lw) { al = 1; break; }
        if (lw && lw != id && !al) { id = 0; *vf = 0; c5_unlock(); c5_cnt(C5R_LASTW, 1); return 0; } }   /* w60_150 */
    c5_unlock();
    if (!id && inc) c5_cnt(C5R_CALV, 1);
    return id;
}
static u32 c5_n636_lw(u64 base, u32 want, u32 cur, u32 vx, u32 vy, u32 tw, u32 th, u32 lim, u32 *w, u32 *h);
static int c5_target(u64 base, u32 want, u32 *id, u32 *pw, u32 *ph, u32 miss, u32 fmtr, u32 *bad, u32 *have, int *st, u32 tw, u32 th, u32 vx, u32 vy) {
    u32 fmt = 0, w = 0, h = 0; *st = -1;
    int ok = base && ((g_ngf_c5_rtvp || g_ngf_c5_rtfmt) && vx && vy ? ngf_res_rt_image_vp(base, vx, vy, g_ngf_c5_rtfmt ? want : 0, id, &fmt, &w, &h, st) : ngf_res_rt_image(base, id, &fmt, &w, &h, st)); *have = fmt;   /* w46_m9_23 R30 */
    /* w60_133: tw x th is the PADDED size (pitch x slice / pitch); the registry image fits it -> the registry image. Otherwise an alias
       of the real size: the viewport's extent when it lies inside the padded size (240 x 135 in 256 x 192), else the padded size */
    u32 lim = g_ngf_c5_lwexec ? 129 : 128;   /* w60_168: 2048 typed for 1920 (padding exactly 128) fits */
    int fits = ok && fmt == want && w <= tw && tw - w < lim && h <= th && th - h < lim;   /* w60_141: 128 (N193: 1920x1152 typed for a 1920x1080 surface) */
    int fromlw = 0;
    if (base && tw && th && want && vx && vy && (!fits || w != vx || h != vy)) {   /* n636 / n639c (w50 27 Dec): the registry gives no image of the viewport's size (or none that
                                                       fits). The game keeps 1856 and 1888 wide targets at one address: a draw (vp 1847) then went to the 1888 image - the first in the
                                                       hash chain, or the largest alias - while the frame's scene and the later read were in the 1856 one. Take the image that last wrote
                                                       this address when it holds the format and the viewport. */
        u32 lww = 0, lwh = 0, lw = c5_n636_lw(base, want, fits ? *id : 0, vx, vy, tw, th, lim, &lww, &lwh);
        if (lw && (!fits || lww != w || lwh != h)) { static volatile u32 s_n; if (__atomic_fetch_add(&s_n, 1, __ATOMIC_RELAXED) < 40) { say("  n636 RT LASTWRITE: base 0x"); char t_[20]; nsh_hex16(t_, base); say(t_); say(" vp "); say_dec(vx); say(" registry "); say_dec(ok ? w : 0); say(fits ? " fits" : " nofit"); say(" -> "); say_dec(lww); say(" flip "); say_dec((i64)g_c5_fl); say("\n"); }
            *id = lw; w = lww; h = lwh; fmt = want; ok = 1; fits = 1; fromlw = 1; } }
    int rtal = 0; if (fits && !fromlw && g_ngf_c5_rtalias && *st >= 3 && ((u32)(*st - 3) >> 3) != 1u) { fits = 0; rtal = 1; c5_cnt(C5R_RTAL, 1); }   /* w60_174: not the pool family -> no colour usage (BEGIN_PASS "not a color image") -> alias */
    if (base && tw && th && want && !fits) {
        u32 aw = tw, ah = th; if (rtal && vx && vy && (vx > w || vy > h)) { rtal = 0; __atomic_add_fetch(&g_n319_c[2], 1, __ATOMIC_RELAXED); }   /* n319: the draw is larger than the registry image at this address - not that surface */
        if (rtal) { aw = w; ah = h; }
        else if (g_ngf_c5_onealias && vx && vy) { u32 bw = 0, bh = 0; c5_lock(); for (u32 i = 0; i < g_c5_nca; i++) { const C5Ca *a = &g_c5_ca[i];   /* w60_181: the target's existing alias */
                if (a->base == base && a->fmt == want && !a->d && a->w >= vx && a->h >= vy && a->w <= tw && a->h <= th && (u64)a->w * a->h > (u64)bw * bh) { bw = a->w; bh = a->h; } } c5_unlock();
            if (bw) { aw = bw; ah = bh; vx = vy = 0; c5_cnt(C5R_ONEAL, 1); } }   /* w60_177: a moved registry target keeps the registry image's size (N284: 0x10089b8000 got 2624x1216 AND 2624x1214 aliases; T#s sample 2624x1216) */
        if (!rtal && vx && vy && vx <= tw && vy <= th && tw - vx < lim && th - vy < lim) { aw = vx; ah = vy; }   /* w60_181: separate if (onealias clears vx) */
        u32 a = c5_calias(base, want, aw, ah); tw = aw; th = ah;
        if (a) { *id = a; c5_im_note(a, want, tw, th); c5_lw_note(base, a); c5_cnt(C5R_CAL, 1); if (tw < *pw) *pw = tw; if (th < *ph) *ph = th; return 1; }
    }
    if (!ok) { *bad = miss; return 0; }
    if (fmt != want) { *bad = fmtr; return 0; }
    { u32 lw = 0, isal = 0, aw = 0, ah = 0, af = 0; if (!g_w50_ndl) { c5_lock(); for (u32 i = 0; i < g_c5_nlw; i++) if (g_c5_lw[i].base == base) { lw = g_c5_lw[i].id; break; }   /* w50 diag: registry target after an alias write */
        if (lw && lw != *id) for (u32 i = 0; i < g_c5_nca; i++) if (g_c5_ca[i].id == lw) { isal = 1; aw = g_c5_ca[i].w; ah = g_c5_ca[i].h; af = g_c5_ca[i].fmt; break; } c5_unlock(); }   /* w50 NDL: this measurement (RT-AFTER-ALIAS report only) skipped */
        if (isal) w50_rd_note(base, fmt, af, aw, ah, w, h);
        if (g_ngf_c5_rtfwd || g_c5_trb) { c5_lock(); w50_rb_set(*id, base); c5_unlock(); } }
    c5_im_note(*id, fmt, w, h); c5_lw_note(base, *id);
    if (w < *pw) *pw = w; if (h < *ph) *ph = h;
    return 1;
}
static u32 c5_new_id(void) { return ngf_res_new_id(); }
/* w60_118: what C5 knows of each colour-target image (id -> format, size) and its feedback copy (fb: an NGF-owned SAMPLED | TRANSFER
   image of the same format / size, made on first use). A draw that samples a colour target of its own pass (the game does this on
   PS4; in Vulkan it is an undefined feedback loop and the backend refuses the draw) gets the target's contents copied to fb with
   the pass split around the copy, and samples fb. Core Vulkan only. */
typedef struct { u32 id, fmt, w, h, fb, pad; } C5Im;
enum { C5_IM_N = 4096 };
static C5Im g_c5_im[C5_IM_N]; static u32 g_c5_nim;
static u32 g_c5_ime[C5_IM_N];   /* P1c-R R18 (--ngf-p1cr): epoch of each entry's last note (the sweep ages entries out) */
static void c5_im_note_p1(u32 id, u32 fmt, u32 w, u32 h) {
    if (g_w50_tfast) { u32 s1 = __atomic_load_n(&g_c5_tsq, __ATOMIC_ACQUIRE), i = t_w50_imh;
        if (!(s1 & 1) && i < C5_IM_N) { int hit = __atomic_load_n(&g_c5_im[i].id, __ATOMIC_RELAXED) == id && __atomic_load_n(&g_c5_ime[i], __ATOMIC_RELAXED) == (u32)__atomic_load_n(&g_c5_ep, __ATOMIC_RELAXED)
                && i < __atomic_load_n(&g_c5_nim, __ATOMIC_RELAXED);
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (hit && __atomic_load_n(&g_c5_tsq, __ATOMIC_RELAXED) == s1) { __atomic_add_fetch(&g_w50_tfn[4], 1, __ATOMIC_RELAXED); return; } }
        __atomic_add_fetch(&g_w50_tfn[5], 1, __ATOMIC_RELAXED); }
    c5_lock(); u32 i = 0; for (; i < g_c5_nim; i++) if (g_c5_im[i].id == id) break;
    t_w50_imh = i;
    C5_TSQ_B();   /* w50 TFAST */
    if (i == g_c5_nim) { if (g_c5_nim < C5_IM_N) { C5Im *m = &g_c5_im[g_c5_nim++]; m->id = id; m->fmt = fmt; m->w = w; m->h = h; m->fb = 0; } else { i = ~0u; c5_cnt(C5R_P1IMF, 1); } }
    if (i != ~0u) g_c5_ime[i] = (u32)g_c5_ep;
    C5_TSQ_E();
    c5_unlock();
}
static void c5_im_note(u32 id, u32 fmt, u32 w, u32 h) {
    if (!id) return;
    if (g_ngf_p1cr) { c5_im_note_p1(id, fmt, w, h); return; }   /* P1c-R R18 */
    c5_lock(); u32 i = 0; for (; i < g_c5_nim; i++) if (g_c5_im[i].id == id) break;
    if (i == g_c5_nim && g_c5_nim < C5_IM_N) { C5_TSQ_B(); C5Im *m = &g_c5_im[g_c5_nim++]; m->id = id; m->fmt = fmt; m->w = w; m->h = h; m->fb = 0; C5_TSQ_E(); }
    c5_unlock();
}
static C5Im *c5_im_get(u32 id) { for (u32 i = 0; i < g_c5_nim; i++) if (g_c5_im[i].id == id) return &g_c5_im[i]; return 0; }
/* n636: the image that last wrote base, when it is not cur, holds format want and covers vx x vy inside the padded size */
static u32 c5_n636_lw(u64 base, u32 want, u32 cur, u32 vx, u32 vy, u32 tw, u32 th, u32 lim, u32 *w, u32 *h) {
    u32 lw = 0; c5_lock();
    for (u32 i = 0; i < g_c5_nlw; i++) if (g_c5_lw[i].base == base) { if (c5_live(base, &g_c5_lw[i].seq)) lw = g_c5_lw[i].id; break; }
    if (lw && lw != cur) { const C5Im *q = c5_im_get(lw); if (q && q->fmt == want && q->w >= vx && q->h >= vy && q->w <= tw && tw - q->w < lim && q->h <= th && th - q->h < lim) { *w = q->w; *h = q->h; } else lw = 0; }
    else lw = 0;
    c5_unlock(); return lw;
}
static u32 c5_seed_src_p1(u64 base, u32 a, u32 fmt, u32 w, u32 h) {   /* P1c-R: c5_seed_src with the image table read under the lock; the source's last use stamped */
    u32 lw = 0; int ok = 0; C5Im m; h_memset(&m, 0, sizeof m);
    c5_lock(); for (u32 i = 0; i < g_c5_nlw; i++) if (g_c5_lw[i].base == base) { lw = g_c5_lw[i].id; break; }
    if (lw && lw != a) { const C5Im *q = c5_im_get(lw); if (q) { m = *q; ok = 1; } c5_p1_touch_locked(lw); }
    c5_unlock();
    if (!lw || lw == a) return 0;
    if (c5_p1_dead(lw)) { c5_cnt(C5R_SDNO, 1); return 0; }   /* R17: a registry image whose destroy is pending */
    if (!ok || m.fmt != fmt || m.w < w || m.h < h) { c5_cnt(C5R_SDNO, 1); return 0; }
    c5_cnt(C5R_SEED, 1); return lw;
}
/* w60_161: the image that last wrote base (registry target or alias), when it is not alias a and holds the same format at >= w x h */
/* REGRESSION GUARD SH1: shadow atlas not copied back. Cause: staging size assumed 4 bytes per texel for 2-byte depth. Fixed: n234. Check lodge_cut before changing this (guards.py). */
static u32 c5_seed_src(u64 base, u32 a, u32 fmt, u32 w, u32 h) {
    if (g_ngf_p1cr) return c5_seed_src_p1(base, a, fmt, w, h);   /* P1c-R R18 */
    u32 lw = 0; c5_lock(); for (u32 i = 0; i < g_c5_nlw; i++) if (g_c5_lw[i].base == base) { lw = g_c5_lw[i].id; break; } c5_unlock();
    if (!lw || lw == a) return 0;
    const C5Im *m = c5_im_get(lw); if (!m || m->fmt != fmt || m->w < w || m->h < h) { c5_cnt(C5R_SDNO, 1); return 0; }
    c5_cnt(C5R_SEED, 1); return lw;
}
#define C5_STAGE_BYTES (32ull << 20)   /* depth copy-back staging (2048 x 4096 x 4 bytes) */
typedef struct { u64 base; u32 fmt, id, w, h, rid, rfmt, rw, rh, seq; } C5Tw;   /* rid / rfmt / rw / rh: the registered (sampled) image */
static C5Tw g_c5_tw[512]; static u32 g_c5_ntw;
/* P1c-R R14 / R19 / R21 (--ngf-p1cr): twins carry their last use; room is checked before an id is taken; a full table evicts the least
   recently used twin no record of the window uses (free slots are reused: readers that keep a pointer hold a twin just stamped). */
static u32 g_c5_twl[512];
static void c5_p1_touch_locked(u32 id) {   /* under c5_lock: the last use of a C5 alias / twin handed to a record by another path (seed / twin-fwd source) */
    u32 ep = (u32)g_c5_ep;
    for (u32 i = 0; i < g_c5_nca; i++) if (g_c5_ca[i].id == id) { g_c5_cal[i] = ep; return; }
    for (u32 i = 0; i < g_c5_ntw; i++) if (g_c5_tw[i].id == id) { g_c5_twl[i] = ep; return; }
}
static u32 c5_tw_lru(void) { u32 b = 0; for (u32 i = 0; i < g_c5_ntw; i++) if (g_c5_tw[i].id && (u64)g_c5_twl[i] < g_c5_fep && (!b || g_c5_twl[i] < g_c5_twl[b - 1])) b = i + 1; return b; }   /* under c5_lock */
static u32 c5_tw_free(void) { for (u32 i = 0; i < g_c5_ntw; i++) if (!g_c5_tw[i].id) return i + 1; return g_c5_ntw < 512 ? g_c5_ntw + 1 : 0; }   /* under c5_lock: index + 1 */
static u32 c5_tw_hit(u64 base, u32 fmt, u32 w, u32 h) {   /* under c5_lock */
    int dead_ = 0;
    for (u32 i = 0; i < g_c5_ntw; i++) if (g_c5_tw[i].id && g_c5_tw[i].base == base && g_c5_tw[i].fmt == fmt && g_c5_tw[i].w == w && g_c5_tw[i].h == h) { if (c5_live(base, &g_c5_tw[i].seq)) { g_c5_twl[i] = (u32)g_c5_ep; return g_c5_tw[i].id; } dead_ = 1; }
    if (dead_) __atomic_add_fetch(&g_w10_bn[11], 1, __ATOMIC_RELAXED);   /* audit w10 TWDEAD: the exact twin exists but the base's registry identity moved */
    return 0;
}
static u32 c5_twin_p1(u64 base, u32 fmt, u32 w, u32 h, u32 rid, u32 rfmt, u32 rw, u32 rh) {
    if (g_w50_tfast2) {   /* w50 TFAST2: a twin already stamped this flip, found without the lock (no memo / stamp to write) */
        u32 q1 = __atomic_load_n(&g_c5_tsq, __ATOMIC_ACQUIRE);
        if (!(q1 & 1)) { u32 n = __atomic_load_n(&g_c5_ntw, __ATOMIC_RELAXED), ep = (u32)__atomic_load_n(&g_c5_ep, __ATOMIC_RELAXED), fid = 0; int ok = 0; if (n > 512) n = 512;
            for (u32 i = 0; i < n; i++) { C5Tw *t = &g_c5_tw[i]; u32 tid = __atomic_load_n(&t->id, __ATOMIC_RELAXED);
                if (!tid || __atomic_load_n(&t->base, __ATOMIC_RELAXED) != base || __atomic_load_n(&t->fmt, __ATOMIC_RELAXED) != fmt || __atomic_load_n(&t->w, __ATOMIC_RELAXED) != w || __atomic_load_n(&t->h, __ATOMIC_RELAXED) != h) continue;
                u32 sq0 = __atomic_load_n(&t->seq, __ATOMIC_RELAXED), sq = sq0; if (!c5_live(base, &sq)) continue;
                if (sq == sq0 && __atomic_load_n(&g_c5_twl[i], __ATOMIC_RELAXED) == ep) { fid = tid; ok = 1; } break; }
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (ok && __atomic_load_n(&g_c5_tsq, __ATOMIC_RELAXED) == q1) { __atomic_add_fetch(&g_w50_tfn[14], 1, __ATOMIC_RELAXED); return fid; } }
        __atomic_add_fetch(&g_w50_tfn[15], 1, __ATOMIC_RELAXED); }
    c5_lock(); u32 id = c5_tw_hit(base, fmt, w, h), room = id || c5_tw_free() || c5_tw_lru(); c5_unlock();
    if (id) return id;
    if (!room) { c5_cnt(C5R_TWFULL, 1); return 0; }
    u32 nid = c5_new_id(); if (!nid) return 0;
    u32 vid = 0; u64 vb = 0; int make = 0;
    c5_lock();
    id = c5_tw_hit(base, fmt, w, h);
    if (!id) { u32 sl = c5_tw_free();
        if (!sl && (sl = c5_tw_lru()) != 0) { C5Tw *v = &g_c5_tw[sl - 1]; vid = v->id; vb = c5_p1_ibytes(v->fmt, v->w, v->h, 1); c5_lw_drop_id(vid); }
        if (sl) { C5_TSQ_B(); u64 ob = sl - 1 < g_c5_ntw ? g_c5_tw[sl - 1].base : 0; if (sl - 1 == g_c5_ntw) g_c5_ntw++; C5Tw *t = &g_c5_tw[sl - 1]; t->base = base; t->fmt = fmt; t->id = id = nid; t->w = w; t->h = h; t->rid = rid; t->rfmt = rfmt; t->rw = rw; t->rh = rh; t->seq = ngf_res_pseq(); g_c5_twl[sl - 1] = (u32)g_c5_ep; make = 1; w47_rk_bump(base); if (ob != base) w47_rk_bump(ob); C5_TSQ_E(); } }
    c5_unlock();
    if (vid) { c5_cnt(C5R_P1TWEVI, 1); c5_p1_retire(vid, vb); }
    if (!make) { c5_cnt(id ? C5R_P1IDRACE : C5R_TWFULL, 1); return id; }
    UdrImageCreate c; h_memset(&c, 0, sizeof c); c.id = nid; c.type = UDR_IMG_2D; c.format = fmt; c.width = w; c.height = h; c.depth_or_layers = 1; c.mips = 1;
    c.usage = UDR_USE_DEPTH | UDR_USE_SAMPLED | UDR_USE_TRANSFER; nr_emit(UDR_OP_IMAGE_CREATE, &c, sizeof c, 0, 0);
    c5_p1_vram(c5_p1_ibytes(fmt, w, h, 1), 1);
    return id;
}
static u32 c5_twin_find_f(u64 base, u32 tw, u32 th, u32 tf) {   /* R19: c5_twin_find + the T# format must be the twin's sampled view (R16_UNORM for D16 / D16S8, else R32_FLOAT) */
    u32 id = 0, bad = 0; c5_lock();
    for (u32 i = 0; i < g_c5_ntw; i++) { C5Tw *t = &g_c5_tw[i]; if (!t->id || t->base != base) continue;
        if (t->w < tw || t->h < th || t->w - tw >= 128 || t->h - th >= 128) continue;
        if (!c5_live(base, &t->seq)) continue;   /* w46_m9_16 */
        int d16 = t->fmt == UDR_FMT_D16_UNORM || t->fmt == UDR_FMT_D16_UNORM_S8_UINT;
        if (tf != (d16 ? (u32)UDR_FMT_R16_UNORM : (u32)UDR_FMT_R32_FLOAT)) { bad = 1; continue; }
        id = t->id; g_c5_twl[i] = (u32)g_c5_ep; break; }
    c5_unlock();
    if (!id && bad) c5_cnt(C5R_P1TWFMT, 1);
    return id;
}
/* C5 M5-0: a depth target whose registered NGF image is not that depth format (the surface is registered from its TEXTURE
   view, e.g. R32_FLOAT for a D32 + stencil target) is rendered into an NGF-owned depth image of the right format (one per base +
   format + size, kept for the run). Shaders that sample the depth later read the registered image (not updated yet: limitation). */
static u32 c5_twin(u64 base, u32 fmt, u32 w, u32 h, u32 rid, u32 rfmt, u32 rw, u32 rh) {
    if (g_ngf_p1cr) return c5_twin_p1(base, fmt, w, h, rid, rfmt, rw, rh);   /* P1c-R R14 */
    u32 id = 0;
    c5_lock(); for (u32 i = 0; i < g_c5_ntw; i++) if (g_c5_tw[i].base == base && g_c5_tw[i].fmt == fmt && g_c5_tw[i].w == w && g_c5_tw[i].h == h) { id = g_c5_tw[i].id; break; } c5_unlock();
    if (id) return id;
    u32 nid = c5_new_id(); if (!nid) return 0;
    c5_lock();
    for (u32 i = 0; i < g_c5_ntw; i++) if (g_c5_tw[i].base == base && g_c5_tw[i].fmt == fmt && g_c5_tw[i].w == w && g_c5_tw[i].h == h) { id = g_c5_tw[i].id; break; }
    int make = 0; if (!id && g_c5_ntw < 512) { C5_TSQ_B(); C5Tw *t = &g_c5_tw[g_c5_ntw++]; t->base = base; t->fmt = fmt; t->id = id = nid; t->w = w; t->h = h; t->rid = rid; t->rfmt = rfmt; t->rw = rw; t->rh = rh; t->seq = ngf_res_pseq(); make = 1; w47_rk_bump(base);  C5_TSQ_E(); }
    c5_unlock();
    if (!id) { c5_cnt(C5R_TWFULL, 1); return 0; }
    if (make) { UdrImageCreate c; h_memset(&c, 0, sizeof c); c.id = nid; c.type = UDR_IMG_2D; c.format = fmt; c.width = w; c.height = h; c.depth_or_layers = 1; c.mips = 1;
        c.usage = UDR_USE_DEPTH | UDR_USE_SAMPLED | UDR_USE_TRANSFER; nr_emit(UDR_OP_IMAGE_CREATE, &c, sizeof c, 0, 0); }
    return id;
}
/* w60_156: the depth twin at this base (it holds the depth the game rendered this frame) */
/* REGRESSION GUARD DRK: dark / old picture for a frame. Cause: depth forward decided in record order put an old image into the depth twin. Fixed: TWFX (n124). Check lodge_cut before changing this (guards.py). */
static u32 c5_twin_find(u64 base, u32 tw, u32 th) {
    u32 id = 0; c5_lock();
    for (u32 i = 0; i < g_c5_ntw; i++) { const C5Tw *t = &g_c5_tw[i]; if (t->base != base) continue;   /* w60_157: also when a registered RT image exists (its sampled T# may not resolve to it: N226) */
        if (t->w < tw || t->h < th || t->w - tw >= 128 || t->h - th >= 128) continue; id = t->id; break; }
    c5_unlock(); return id;
}
/* w46_mc5 TWINSYNC (--ngf-c5-twinsync 1, dev, OFF). On PS4 the R32F (R16) storage view of a depth surface IS the depth memory; NGF keeps
   the depth twin and the storage alias as two images. The base's last-writer entry is the write generation: the side that wrote last is
   newer. Seed (twin newer, before a dispatch writes the alias): twin depth aspect -> staging buffer -> alias (core Vulkan). Forward (alias
   newer, before the twin's next depth use): the existing c5_twf / c5_twin_fwd path. Pairs only at the same base, size, tile-mode index
   and pitch (depth target vs storage T#); pairs left apart are counted and never forwarded from. */
static int c5_img_info(u32 id, u32 *fmt, u32 *w, u32 *h);
typedef struct { u64 base; u32 tm, pitch; } W46Dl; static W46Dl g_w46_dl[64]; static u32 g_w46_dl_n; static u32 g_w46_uns[32]; static u32 g_w46_tsy_lg;
static void w46_tsy_dlay(u64 base, u32 tm, u32 pitch) {   /* record side: the depth target's layout at this base */
    if ((!g_ngf_c5_tsy && !g_w13_daf) || !base) return; c5_lock();   /* audit w13 HAIRDEPTH: also its layout source */ u32 i = 0; for (; i < g_w46_dl_n; i++) if (g_w46_dl[i].base == base) break;
    if (i == g_w46_dl_n) { if (g_w46_dl_n < 64) g_w46_dl_n++; else i = (u32)(base >> 8) & 63; }
    g_w46_dl[i].base = base; g_w46_dl[i].tm = tm; g_w46_dl[i].pitch = pitch; c5_unlock(); }
static void w46_tsy_mark(u32 a, int uns) {   /* uns = 1: alias a was written without a seed (holds only that write) */
    c5_lock(); int f = -1; for (u32 i = 0; i < 32; i++) { if (g_w46_uns[i] == a) { if (!uns) g_w46_uns[i] = 0; c5_unlock(); return; } if (f < 0 && !g_w46_uns[i]) f = (int)i; }
    if (uns) g_w46_uns[f >= 0 ? (u32)f : (a & 31)] = a; c5_unlock(); if (uns && f < 0) lim_note(LIM_UNS, a, 33, 32); }
static int w46_tsy_unsynced(u32 a) { int r = 0; c5_lock(); for (u32 i = 0; i < 32; i++) if (g_w46_uns[i] == a) { r = 1; break; } c5_unlock(); return r; }
/* n234 D16STG (audit w2 D16STG; --ngf-c5-d16stg, dev, OFF): the staging-size test of the twin copies assumed 4 bytes per texel; a D16 /
   D16S8 twin copies 2 (op_image_to_buffer), so the 4096x3072 D16 shadow atlas (24 MiB) fits. 1 = too big (refused). Counter: copies let
   through only by the 2-byte size (g_n234_d16stg_n, ngf_shader.c). */
/* REGRESSION GUARD SH1: shadow atlas not copied back. Cause: staging size assumed 4 bytes per texel for 2-byte depth. Fixed: n234. Check lodge_cut before changing this (guards.py). */
static int c5_stg_over(u64 texels, int d16) {
    if (texels * 4 <= C5_STAGE_BYTES) return 0;
    if (g_ngf_c5_d16stg && d16 && texels * 2 <= C5_STAGE_BYTES) { __atomic_add_fetch(&g_n234_d16stg_n, 1, __ATOMIC_RELAXED); return 0; }
    return 1; }
/* REGRESSION GUARD SH1: shadow atlas not copied back. Cause: staging size assumed 4 bytes per texel for 2-byte depth. Fixed: n234. Check lodge_cut before changing this (guards.py). */
static u32 w46_tsy_seed(u64 base, u32 a, u32 fmt, u32 sw, u32 sh, u32 tm, u32 pitch) {   /* twin id to seed alias a from, 0 = none */
    u32 lw = 0, tid = 0, tf = 0, tw = 0, th = 0, dtm = ~0u, dp = 0; int dl = 0;
    c5_lock();
    for (u32 i = 0; i < g_c5_nlw; i++) if (g_c5_lw[i].base == base) { lw = g_c5_lw[i].id; break; }
    if (lw && lw != a) for (u32 i = 0; i < g_c5_ntw; i++) if (g_c5_tw[i].id == lw && g_c5_tw[i].base == base) { tid = lw; tf = g_c5_tw[i].fmt; tw = g_c5_tw[i].w; th = g_c5_tw[i].h; break; }
    if (tid) { for (u32 i = 0; i < g_w46_dl_n; i++) if (g_w46_dl[i].base == base) { dtm = g_w46_dl[i].tm; dp = g_w46_dl[i].pitch; dl = 1; break; } if (g_ngf_p1cr) c5_p1_touch_locked(tid); }
    c5_unlock();
    if (!tid) return 0;   /* the alias (or nothing that is a twin) wrote last: the alias is current */
    int d16 = tf == UDR_FMT_D16_UNORM || tf == UDR_FMT_D16_UNORM_S8_UINT;
    int fok = fmt == (u32)(d16 ? UDR_FMT_R16_UNORM : UDR_FMT_R32_FLOAT), sok = tw >= sw && th >= sh && tw - sw < 128 && th - sh < 128, lok = dl && dtm == tm && dp == pitch;
    if (!fok || !sok || !lok || c5_stg_over((u64)sw * sh, d16)) { __atomic_add_fetch(&g_w46_tsy_n[4], 1, __ATOMIC_RELAXED);
        if (__atomic_add_fetch(&g_w46_tsy_lg, 1, __ATOMIC_RELAXED) <= 8) { say("  w46 TWINSYNC pair left apart: twin "); say_dec((i64)tid); say(" fmt "); say_dec((i64)tf); say(" "); say_dec((i64)tw); say("x"); say_dec((i64)th);
            say(" tm "); say_dec(dl ? (i64)dtm : -1); say(" pitch "); say_dec((i64)dp); say(" / alias "); say_dec((i64)a); say(" fmt "); say_dec((i64)fmt); say(" "); say_dec((i64)sw); say("x"); say_dec((i64)sh); say(" tm "); say_dec((i64)tm); say(" pitch "); say_dec((i64)pitch); say("\n"); }
        return 0; }
    __atomic_add_fetch(&g_w46_tsy_n[3], 1, __ATOMIC_RELAXED); return tid;
}
static u32 w46_tsy_pair(u64 base, u32 tw, u32 th, u32 tf) {   /* audit w5 F4: the storage alias at base with the T#'s format / size (newest first; live, seeded), 0 none */
    u32 id = 0; c5_lock(); for (u32 i = g_c5_nca; i-- > 0; ) { C5Ca *c = &g_c5_ca[i]; if (c->base == base && !c->d && c->fmt == tf && c->w == tw && c->h == th && c5_live(base, &c->seq)) { id = c->id; break; } } c5_unlock();
    if (id && w46_tsy_unsynced(id)) return 0;   /* (as w46_tsy_newer: an alias written without a seed holds only that write) */
    return id;
}
static u32 w46_tsy_newer(u64 base, u32 tw, u32 th, u32 tf) {   /* the storage alias that wrote base last (newer than the twin), 0 = the twin is current */
    u32 lw = 0, istw = 0; c5_lock(); for (u32 i = 0; i < g_c5_nlw; i++) if (g_c5_lw[i].base == base) { lw = g_c5_lw[i].id; break; }
    if (lw) for (u32 i = 0; i < g_c5_ntw; i++) if (g_c5_tw[i].id == lw) { istw = 1; break; } c5_unlock();
    if (!lw || istw || w46_tsy_unsynced(lw)) return 0;
    u32 mf = 0, mw = 0, mh = 0; if (!c5_img_info(lw, &mf, &mw, &mh) || mf != tf || mw != tw || mh != th) return 0;
    __atomic_add_fetch(&g_w46_tsy_n[5], 1, __ATOMIC_RELAXED); return lw;
}
static void w46_tsy_use(u32 fl) {
    say("w46 TWINSYNC USE: seeds "); say_dec((i64)g_w46_tsy_n[0]); say(" (copies made "); say_dec((i64)g_w46_tsy_n[1]); say("), main-size forwards "); say_dec((i64)g_w46_tsy_n[2]);
    say(", pairs "); say_dec((i64)g_w46_tsy_n[3]); say(", pairs left apart "); say_dec((i64)g_w46_tsy_n[4]); say(", sampled binds of the newer alias "); say_dec((i64)g_w46_tsy_n[5]);
    say(", forwards refused (alias not seeded) "); say_dec((i64)g_w46_tsy_n[6]); say(", reuse-in-flip refusals not applied "); say_dec((i64)g_w46_tsy_n[7]); say(", at flip "); say_dec((i64)fl); say("\n"); }
/* after a pass that rendered into a depth twin: depth aspect -> staging buffer -> the registered image the game samples (R32_FLOAT for
   D32 / D32 + S8, R16_UNORM for D16), so later passes read this frame's depth. Core Vulkan copies only (cross-vendor). Emitted
   between END_PASS and the pass-change barrier. */
static void c5_emit_rec(u32 op, const void *p, u32 n);
static u32 g_w46_twdbg, g_w46_twd_on, g_w46_twd_f0, g_w46_twd_f1, g_w46_twd_said; static u64 g_w46_twd_n[6]; static u32 g_w46_twd_pfl, g_w46_twd_pc, g_w46_twd_lfl, g_w46_twd_ln;
static u32 g_w46_twa_id[1024], g_w46_twa_ep[1024];   /* w46_m10_20: twin id -> epoch of its last use as an attachment (record time) */
static void w46_twd_parse(const char *q) {   /* e3_loader.c: M | M:F0:F1 */
    u64 v[3] = {0, 0, 0}; u32 k = 0; for (; *q && k < 3; q++) { if (*q == ':') { k++; continue; } if (*q >= '0' && *q <= '9') v[k] = v[k] * 10 + (u64)(*q - '0'); }
    g_w46_twdbg = (u32)v[0] & 3; g_w46_twd_f0 = (u32)v[1]; g_w46_twd_f1 = (u32)v[2]; g_w46_twd_on = 1; }
static int w46_twd_win(u64 f) { return g_w46_twd_on && f >= g_w46_twd_f0 && f <= g_w46_twd_f1; }
static int w46_twd_lim(u32 f) { if (f != g_w46_twd_lfl) { g_w46_twd_lfl = f; g_w46_twd_ln = 0; } return ++g_w46_twd_ln <= 48; }
static void w46_twd_start(void) { if (g_w46_twd_said) return; g_w46_twd_said = 1;
    say("w46 TWDBG START (--ngf-c5-twdbg, dev, w46_m10_20): ACTIVE - mask "); say_dec((i64)g_w46_twdbg); say(" (1 = no twin-fwd from a writer noted in an earlier flip, 2 = no twin-fwd into a twin already used earlier in the flip), log flips "); say_dec((i64)g_w46_twd_f0); say("-"); say_dec((i64)g_w46_twd_f1); say("\n"); }
static void w46_twd_use(u32 fl) {   /* every 25 flips (execution side) */
    say("w46 TWDBG USE: twin-fwd decisions on main-size twins "); say_dec((i64)g_w46_twd_n[0]); say(" (refused stale writer "); say_dec((i64)g_w46_twd_n[1]); say(", refused reuse in flip "); say_dec((i64)g_w46_twd_n[2]);
    say("), twin-fwd copies into them "); say_dec((i64)g_w46_twd_n[3]); say(", copy-backs from them "); say_dec((i64)g_w46_twd_n[4]); say(", at flip "); say_dec((i64)fl); say("\n"); }
static void w46_twd_pe(void) {   /* c5_pass_rb: one pass ended (execution side) */
    u32 fl = (u32)g_c5_fl; if (fl != g_w46_twd_pfl) { g_w46_twd_pfl = fl; g_w46_twd_pc = 0; if (g_w46_twd_on && fl % 25 == 0) w46_twd_use(fl); if (g_ngf_c5_tsy && fl % 25 == 0) w46_tsy_use(fl); } g_w46_twd_pc++; }
static u32 w46_twd_pass(void) { return (u32)g_c5_fl == g_w46_twd_pfl ? g_w46_twd_pc + 1 : 1; }
/* REGRESSION GUARD SH1: shadow atlas not copied back. Cause: staging size assumed 4 bytes per texel for 2-byte depth. Fixed: n234. Check lodge_cut before changing this (guards.py). */
static void c5_twin_back_p1(u32 dep) {   /* P1c-R R19: c5_twin_back with the sampled image resolved from the registry at copy time (not frozen at creation) */
    C5Tw t; h_memset(&t, 0, sizeof t); int got = 0;
    c5_lock(); for (u32 i = 0; i < g_c5_ntw; i++) if (g_c5_tw[i].id == dep) { t = g_c5_tw[i]; got = 1; break; } c5_unlock();
    if (!got) return;   /* the registered image itself was the attachment */
    u32 rid = 0, rfmt = 0, rw = 0, rh = 0; int st = 0;
    if (!ngf_res_rt_image(t.base, &rid, &rfmt, &rw, &rh, &st)) rid = 0; else if (rid != t.rid) c5_cnt(C5R_P1TWRID, 1);
    int d16 = t.fmt == UDR_FMT_D16_UNORM || t.fmt == UDR_FMT_D16_UNORM_S8_UINT;
    int okf = rid && (d16 ? rfmt == UDR_FMT_R16_UNORM : rfmt == UDR_FMT_R32_FLOAT);
    u32 w = t.w < rw ? t.w : rw, h = t.h < rh ? t.h : rh;
    if (!okf || !w || !h || c5_stg_over((u64)w * h, d16)) { lim_note(!rid ? LIM_TWB_NOIMG : !okf ? LIM_TWB_FMT : LIM_TWB_BIG, t.base, !rid ? 0 : !okf ? rfmt : (u64)w * h * (d16 ? 2 : 4), C5_STAGE_BYTES); c5_cnt(C5R_TWNOBK, 1); return; }   /* n234 D16STG (audit w2 D16STG) */
    UdrImageToBuffer a; h_memset(&a, 0, sizeof a); a.image = dep; a.buffer = g_c5_stage; a.w = w; a.h = h; a.row_texels = w;
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    c5_emit_rec(UDR_OP_IMAGE_TO_BUFFER, &a, sizeof a);
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    a.image = rid; c5_emit_rec(UDR_OP_BUFFER_TO_IMAGE, &a, sizeof a);
    if (g_w46_twd_on && t.w >= 1280) { g_w46_twd_n[4]++; u32 fl = (u32)g_c5_fl; if (w46_twd_win(fl) && w46_twd_lim(fl + 0x40000000u)) { say("w46 TWDBG exe flip "); say_dec((i64)fl); say(" pass "); say_dec((i64)w46_twd_pass());
        say(": copy-back twin "); say_dec((i64)dep); say(" -> registered "); say_dec((i64)rid); say("\n"); } }   /* w46_m10_20 */
    c5_cnt(C5R_TWBACK, 1);
}
static void c5_twin_back(u32 dep) {
    if (!dep || !g_c5_stage) return;
    if (g_w50_nobk) { g_w50_nobkn++; return; }   /* w50 NOBACK (--ngf-c5-noback, dev MEASUREMENT, OFF; graphically WRONG): upper bound of the copy-back cost */
    if (g_ngf_p1cr) { c5_twin_back_p1(dep); return; }   /* P1c-R R19 */
    const C5Tw *t = 0; c5_lock(); for (u32 i = 0; i < g_c5_ntw; i++) if (g_c5_tw[i].id == dep) { t = &g_c5_tw[i]; break; } c5_unlock();
    if (!t) return;   /* the registered image itself was the attachment */
    int d16 = t->fmt == UDR_FMT_D16_UNORM || t->fmt == UDR_FMT_D16_UNORM_S8_UINT;
    int okf = t->rid && (d16 ? t->rfmt == UDR_FMT_R16_UNORM : t->rfmt == UDR_FMT_R32_FLOAT);
    u32 w = t->w < t->rw ? t->w : t->rw, h = t->h < t->rh ? t->h : t->rh;
    if (!okf || !w || !h || c5_stg_over((u64)w * h, d16)) { lim_note(!t->rid ? LIM_TWB_NOIMG : !okf ? LIM_TWB_FMT : LIM_TWB_BIG, t->base, (u64)w * h * (d16 ? 2 : 4), C5_STAGE_BYTES); c5_cnt(C5R_TWNOBK, 1); return; }   /* n234 D16STG (audit w2 D16STG) */
    UdrImageToBuffer a; h_memset(&a, 0, sizeof a); a.image = dep; a.buffer = g_c5_stage; a.w = w; a.h = h; a.row_texels = w;
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }   /* w60_200 (P1c): the pass's depth writes (storeOp) complete before the copy reads them (N352 SYNC-HAZARD-READ-AFTER-WRITE) */
    c5_emit_rec(UDR_OP_IMAGE_TO_BUFFER, &a, sizeof a);
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    a.image = t->rid; c5_emit_rec(UDR_OP_BUFFER_TO_IMAGE, &a, sizeof a);
    c5_cnt(C5R_TWBACK, 1);
}
/* w50 DFBK (--ngf-c5-dfbk, dev, OFF): a draw samples the depth twin that is the depth attachment of its own pass (twinsamp binds the
   twin for a sampled R32F / R16 read of the depth memory). In Vulkan that is a feedback loop (undefined: stale or torn depth = flicker);
   on the PS4 the read sees the depth as written so far. Like the colour feedback copy (w60_118): the pass is ended, the twin's depth
   is copied into the registered sampled image of the same memory (the copy-back path), and the draw samples that image. */
static u32 c5_twin_fbk(u32 dep) {   /* outside a pass: twin depth -> its registered sampled image; returns that image id (0 = none) */
    C5Tw t; h_memset(&t, 0, sizeof t); int got = 0;
    c5_lock(); for (u32 i = 0; i < g_c5_ntw; i++) if (g_c5_tw[i].id == dep) { t = g_c5_tw[i]; got = 1; break; } c5_unlock();
    if (!got || !g_c5_stage) return 0;
    u32 rid = t.rid, rfmt = t.rfmt, rw = t.rw, rh = t.rh; int st = 0;
    if (g_ngf_p1cr && !ngf_res_rt_image(t.base, &rid, &rfmt, &rw, &rh, &st)) rid = 0;
    int d16 = t.fmt == UDR_FMT_D16_UNORM || t.fmt == UDR_FMT_D16_UNORM_S8_UINT;
    u32 w = t.w < rw ? t.w : rw, h = t.h < rh ? t.h : rh;
    if (!rid || rfmt != (u32)(d16 ? UDR_FMT_R16_UNORM : UDR_FMT_R32_FLOAT) || !w || !h || c5_stg_over((u64)w * h, d16)) return 0;
    UdrImageToBuffer a; h_memset(&a, 0, sizeof a); a.image = dep; a.buffer = g_c5_stage; a.w = w; a.h = h; a.row_texels = w;
    c5_emit_rec(UDR_OP_IMAGE_TO_BUFFER, &a, sizeof a);
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    a.image = rid; c5_emit_rec(UDR_OP_BUFFER_TO_IMAGE, &a, sizeof a);
    return rid;
}
static void c5_bfw_emit(u32 q) {   /* w46_m9_28 R29 (--ngf-c5-buf-fwd): execution side, outside a pass, after the dispatch and its barrier */
    const C5Bfw *f = &g_bfw[q & (BFW_N - 1)]; u64 need = (u64)f->w * f->h * f->tb;
    if (!g_c5_stage || !f->img || !need || need > C5_STAGE_BYTES) { lim_note(LIM_BFW, f->a, need, C5_STAGE_BYTES); g_bfw_n[3]++; return; }
    for (u64 lo = f->a; lo < f->a + need; ) { u64 se = ((lo >> NM_SH) + 1) << NM_SH, hi = f->a + need < se ? f->a + need : se;
        UdrBufferCopy bc; h_memset(&bc, 0, sizeof bc); bc.src = g_c5_ring; bc.dst = g_c5_stage; bc.src_offset = f->so[(lo >> NM_SH) - (f->a >> NM_SH)] + (lo & (NM_SPAN - 1)); bc.dst_offset = lo - f->a; bc.bytes = hi - lo;
        c5_emit_rec(UDR_OP_BUFFER_COPY, &bc, sizeof bc); lo = hi; }
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    UdrImageToBuffer t; h_memset(&t, 0, sizeof t); t.image = f->img; t.buffer = g_c5_stage; t.w = f->w; t.h = f->h; t.row_texels = f->w;
    c5_emit_rec(UDR_OP_BUFFER_TO_IMAGE, &t, sizeof t);
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    g_bfw_n[2]++;
}
/* w60_211: format / size of a C5 image: the image table (registry targets, depth), else the alias table (storage aliases made by
   c5_calias are not in the image table - w60_208's twin-fwd lookup failed on them: N368 "impossible" 12 / run, "filled" 0) */
static int c5_img_info_p1(u32 id, u32 *fmt, u32 *w, u32 *h) {   /* P1c-R: c5_img_info under the lock (the image table is compacted by the flip thread); the id's last use stamped */
    if (c5_p1_dead(id)) return 0;   /* R17: a registry image whose destroy is pending (never handed to a new record) */
    int r = 0; c5_lock();
    const C5Im *m = c5_im_get(id); if (m) { *fmt = m->fmt; *w = m->w; *h = m->h; r = 1; }
    else for (u32 i = 0; i < g_c5_nca; i++) if (g_c5_ca[i].id == id && !g_c5_ca[i].d) { *fmt = g_c5_ca[i].fmt; *w = g_c5_ca[i].w; *h = g_c5_ca[i].h; r = 1; break; }
    if (r) c5_p1_touch_locked(id);
    c5_unlock(); return r;
}
static int c5_img_info(u32 id, u32 *fmt, u32 *w, u32 *h) {
    if (g_ngf_p1cr) return c5_img_info_p1(id, fmt, w, h);   /* P1c-R R18 */
    const C5Im *m = c5_im_get(id); if (m) { *fmt = m->fmt; *w = m->w; *h = m->h; return 1; }
    int r = 0; c5_lock(); for (u32 i = 0; i < g_c5_nca; i++) if (g_c5_ca[i].id == id && !g_c5_ca[i].d) { *fmt = g_c5_ca[i].fmt; *w = g_c5_ca[i].w; *h = g_c5_ca[i].h; r = 1; break; } c5_unlock();
    return r;
}
/* w60_208 (--ngf-c5-twin-fwd, dev, off): the reverse of c5_twin_back. A depth twin stands in for a game surface that is also
   written as a colour / storage image (e.g. a compute pass writes a 120x68 R32F tile-depth image, then light-binning draws depth-test
   against the same memory as D32). At record time: when X->dep is a twin and the image that last wrote its base is not the twin
   (R32_FLOAT for D32 / D32S8, R16_UNORM for D16), that image is the source; the twin becomes the base's last writer. At execution,
   before the pass begins: source -> staging buffer -> the twin's depth aspect. Core Vulkan copies (cross-vendor). */
/* REGRESSION GUARD DRK: dark / old picture for a frame. Cause: depth forward decided in record order put an old image into the depth twin. Fixed: TWFX (n124). Check lodge_cut before changing this (guards.py). */
static u32 c5_twf(u64 base, u32 dep) {
    if (!g_ngf_c5_twinfwd || !base || !dep) return 0;
    const C5Tw *t = 0; c5_lock(); for (u32 i = 0; i < g_c5_ntw; i++) if (g_c5_tw[i].id == dep) { t = &g_c5_tw[i]; break; }
    u32 lw = 0, lwe = 0; for (u32 i = 0; i < g_c5_nlw; i++) if (g_c5_lw[i].base == base) { lw = g_c5_lw[i].id; lwe = g_c5_lwe[i]; break; }
    u32 tww = t ? t->w : 0, twh = t ? t->h : 0; c5_unlock();
    if (!t) return 0;   /* the registered image itself is the attachment */
    c5_lw_note(base, dep);
    u32 ep = (u32)g_c5_ep, ta = dep & 1023, used = g_w46_twa_id[ta] == dep && g_w46_twa_ep[ta] == ep; if (g_w46_twd_on) { g_w46_twa_id[ta] = dep; g_w46_twa_ep[ta] = ep; }   /* w46_m10_20 */
    if (!lw || lw == dep) return 0;
    if (g_w46_twd_on && tww >= 1280) { w46_twd_start(); g_w46_twd_n[0]++;   /* w46_m10_20 */
        int stale = g_ngf_p1cr && lwe != ep, ref = ((g_w46_twdbg & 1) && stale) ? 1 : ((g_w46_twdbg & 2) && used) ? 2 : 0;
        if (ref && g_ngf_c5_tsy) { g_w46_tsy_n[7]++; ref = 0; }   /* w46_mc5 TWINSYNC: the alias was seeded from the twin -> forwarding it is correct; the refusal stays diagnostic */
        if (ref) g_w46_twd_n[ref]++;
        if (w46_twd_win(ep) && w46_twd_lim(ep)) { say("w46 TWDBG rec ep "); say_dec((i64)ep); say(": twin-fwd "); say(ref ? "REFUSED" : "made"); say(" twin "); say_dec((i64)dep); say(" "); say_dec((i64)tww); say("x"); say_dec((i64)twh);
            say(" <- writer "); say_dec((i64)lw); say(" noted ep "); say_dec((i64)lwe); say(stale ? " (earlier flip)" : " (this flip)"); say(used ? ", twin used earlier this flip" : ", first use this flip"); say("\n"); }
        if (ref) return 0; }
    if (g_ngf_c5_tsy && w46_tsy_unsynced(lw)) { __atomic_add_fetch(&g_w46_tsy_n[6], 1, __ATOMIC_RELAXED); return 0; }   /* w46_mc5 TWINSYNC: an alias written without a seed would overwrite the whole twin */
    u32 mf = 0, mw = 0, mh = 0; int ok = c5_img_info(lw, &mf, &mw, &mh); int d16 = t->fmt == UDR_FMT_D16_UNORM || t->fmt == UDR_FMT_D16_UNORM_S8_UINT;
    if (!ok || mf != (d16 ? UDR_FMT_R16_UNORM : UDR_FMT_R32_FLOAT) || !mw || !mh) { lim_note(LIM_TWF_FMT, t->base, mf, 0); c5_cnt(C5R_TWFWDX, 1);
        static volatile u32 s_n; if (__atomic_add_fetch(&s_n, 1, __ATOMIC_RELAXED) <= 4) { say("  w60_211 twin-fwd refused: twin "); say_dec((i64)dep); say(" fmt "); say_dec((i64)t->fmt); say(" "); say_dec((i64)t->w); say("x"); say_dec((i64)t->h); say(", last writer "); say_dec((i64)lw); say(ok ? " fmt " : " (unknown image)"); if (ok) { say_dec((i64)mf); say(" "); say_dec((i64)mw); say("x"); say_dec((i64)mh); } say("\n"); }
        return 0; }
    if (tww >= 1280) __atomic_add_fetch(&g_w13_tw[0], 1, __ATOMIC_RELAXED);   /* audit w13 HAIRDEPTH: a record-order forward into a main-size twin */
    return lw;
}
static u32 g_w47_twskip; static u64 g_w47_tws_n, g_w47_tws_c;   /* --ngf-c5-twin-skip (w47 S7, dev, default OFF); copy-backs skipped / made */
/* w47 TWINLAZY (--ngf-c5-twin-lazy, dev, OFF; port of S8, tree_s1, 7 Dec). P90: draw-free GPU gaps holding img2buf + buf2img = the
   depth-twin copy-back after EVERY pass (twin -> staging -> the R32F / R16 image the game samples), 15-20 ms / flip in 40-63 gaps.
   With --ngf-c5-twinsamp (standing set) sampled depth reads bind the twin itself, so the copy is needed only before a record that uses
   the sampled image (binding / target / copy / twin-fwd source / seed / rt-fill), or once at the end of the frame's records. Several
   passes into the same twin before such a use need ONE copy (the last contents). Same copies, same order relative to every user.
   --ngf-c5-twin-lazy-verify: the bookkeeping runs, but every copy is still made at its pass end (= today's behaviour); counts what lazy
   would merge and the registry writes into an owed image (conflicts: must be 0 for lazy to be safe). */
typedef struct { u32 dep, rid; } W47Tl; static W47Tl g_w47_tl[16]; static u32 g_w47_tln; static u64 g_w47_tl_n[6];   /* merged, owed, at once, before a user, frame end, pass ends */
static void w47_tl_pub(void) { for (u32 i = 0; i < g_w47_tln; i++) g_w47_tlr[i] = g_w47_tl[i].rid; __atomic_store_n(&g_w47_tlrn, g_w47_tln, __ATOMIC_RELEASE); }
static void c5_twin_back_w(u32 dep, u32 wrote) {   /* w47 S7: wrote = 0 only when every draw of the pass had nzw and no clear ran */
    if (g_w47_twskip && dep && !wrote) { g_w47_tws_n++; return; }
    if (g_w47_twskip && dep) g_w47_tws_c++;
    if (g_w47_twlazy && dep && g_c5_stage) {   /* w47 TWINLAZY: owe the copy until a record uses the sampled image, or the frame's end */
        g_w47_tl_n[5]++;
        for (u32 i = 0; i < g_w47_tln; i++) if (g_w47_tl[i].dep == dep) { g_w47_tl_n[0]++; if (g_w47_twlv) c5_twin_back(dep); return; }   /* already owed: one copy serves both passes */
        u64 base = 0; u32 rid = 0, rf = 0, rw = 0, rh = 0; int st = 0, got = 0;
        c5_lock(); for (u32 i = 0; i < g_c5_ntw; i++) if (g_c5_tw[i].id == dep) { base = g_c5_tw[i].base; rid = g_c5_tw[i].rid; got = 1; break; } c5_unlock();
        if (!got) return;   /* the registered image itself was the attachment (as c5_twin_back) */
        if (g_ngf_p1cr && !ngf_res_rt_image(base, &rid, &rf, &rw, &rh, &st)) rid = 0;
        if (rid && g_w47_tln < 16) { g_w47_tl[g_w47_tln].dep = dep; g_w47_tl[g_w47_tln].rid = rid; g_w47_tln++; g_w47_tl_n[1]++; w47_tl_pub(); if (g_w47_twlv) c5_twin_back(dep); return; }
        g_w47_tl_n[2]++; }   /* no sampled image / list full: at once, as before */
    c5_twin_back(dep);
}
static int w47_tl_ref(const NgfX *X, u32 rid) {   /* does this record use image rid in any way (binding, target, copy source / destination)? */
    if (X->twf == rid || X->dep == rid || X->xf_img == rid) return 1;
    for (u32 i = 0; i < X->ncol && i < 8; i++) if (X->col[i] == rid) return 1;
    for (u32 i = 0; i < X->nsd && i < 2; i++) if (X->sds[i] == rid || X->sdd[i] == rid) return 1;
    for (u32 j = 0; j < X->nb; j++) if (g_c5_b[X->b0 + j].id == rid) return 1;
    return 0;
}
static int w50_twf_ok(const NgfX *X);
/* REGRESSION GUARD DRK: dark / old picture for a frame. Cause: depth forward decided in record order put an old image into the depth twin. Fixed: TWFX (n124). Check lodge_cut before changing this (guards.py). */
static int w47_tl_ref2(const NgfX *X, const W47Tl *e) {   /* + a record that writes INTO the owed twin before its pass (twin-fwd / seed) */
    if (w47_tl_ref(X, e->rid)) return 1; if (X->twf && X->dep == e->dep && w50_twf_ok(X)) return 1;
    for (u32 i = 0; i < X->nsd && i < 2; i++) if (X->sdd[i] == e->dep || X->sds[i] == e->dep) return 1; return 0; }
/* w50 TWFX (--ngf-c5-twf-exec, dev, OFF): a depth-twin forward (X->twf, decided at RECORD time from the record-order last writer of
   the depth surface - records are made on several game threads, so that order is not the GPU order) is made only when, in EXECUTION
   order, the forward's source is still the last writer of the surface: depth-writing draws into the twin now count as writers too
   (c5_lwx_note). N56c (hybrid with E6): in the dark / old-image frames a G-buffer draw carried twf = an older R32F image; twin-lazy
   cut the pass for it and the forward copied the old depth over the G-buffer depth mid-pass. */
static u64 c5_tw_base(u32 dep) { u64 b = 0; c5_lock(); for (u32 i = 0; i < g_c5_ntw; i++) if (g_c5_tw[i].id == dep) { b = g_c5_tw[i].base; break; } c5_unlock(); return b; }
static u32 c5_xlw_get(u64 base);
static int w50_twf_ok(const NgfX *X) {   /* execution side: may X's forward run? */
    if (!X->twf) return 0; if (!g_w50_twfx || !g_c5_balt) return 1;
    u64 b = c5_tw_base(X->dep); u32 xw = b ? c5_xlw_get(b) : 0;
    return !xw || xw == X->twf; }
static int w47_tl_hit(const NgfX *X) { for (u32 i = 0; i < g_w47_tln; i++) if (w47_tl_ref2(X, &g_w47_tl[i])) return 1; return 0; }
static void w47_tl_flush(const NgfX *X) {   /* outside a pass: the owed copies this record needs (X = 0: all, at the frame's end) */
    u32 k = 0;
    for (u32 i = 0; i < g_w47_tln; i++) {
        if (X && !w47_tl_ref2(X, &g_w47_tl[i])) { g_w47_tl[k++] = g_w47_tl[i]; continue; }
        if (!g_w47_twlv) c5_twin_back(g_w47_tl[i].dep); g_w47_tl_n[X ? 3 : 4]++; }
    g_w47_tln = k; w47_tl_pub();
}
static void w13_on_fwd(u32 src, u32 dep);   /* audit w13 HAIRDEPTH */
static void c5_twin_fwd(u32 src, u32 dep) {   /* execution side, outside a pass */
    if (!src || !dep || !g_c5_stage) return;
    const C5Tw *t = 0; c5_lock(); for (u32 i = 0; i < g_c5_ntw; i++) if (g_c5_tw[i].id == dep) { t = &g_c5_tw[i]; break; } c5_unlock();
    u32 mf = 0, mw = 0, mh = 0; if (!t || !c5_img_info(src, &mf, &mw, &mh)) return;
    u32 w = t->w < mw ? t->w : mw, h = t->h < mh ? t->h : mh;
    if (!w || !h || c5_stg_over((u64)w * h, t->fmt == UDR_FMT_D16_UNORM || t->fmt == UDR_FMT_D16_UNORM_S8_UINT)) { lim_note(LIM_TWF_BIG, t->base, (u64)w * h * 4, C5_STAGE_BYTES); c5_cnt(C5R_TWFWDX, 1); return; }   /* n234 D16STG (audit w2 D16STG) */
    UdrImageToBuffer a; h_memset(&a, 0, sizeof a); a.image = src; a.buffer = g_c5_stage; a.w = w; a.h = h; a.row_texels = w;
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    c5_emit_rec(UDR_OP_IMAGE_TO_BUFFER, &a, sizeof a);
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    a.image = dep; c5_emit_rec(UDR_OP_BUFFER_TO_IMAGE, &a, sizeof a);   /* udr_vk: the depth aspect of a depth image (w60_208) */
    if (dep == g_dfb_vdep) g_dfb_dirty = 1;   /* w50 DFBK */
    if (g_ngf_c5_tsy && t->w >= 1280) g_w46_tsy_n[2]++;   /* w46_mc5 TWINSYNC: main-size forwards (execution side) */
    if (g_w46_twd_on && t->w >= 1280) { g_w46_twd_n[3]++; u32 fl = (u32)g_c5_fl; if (w46_twd_win(fl) && w46_twd_lim(fl + 0x40000000u)) { say("w46 TWDBG exe flip "); say_dec((i64)fl); say(" pass "); say_dec((i64)w46_twd_pass());
        say(": twin-fwd copy "); say_dec((i64)src); say(" ("); say_dec((i64)mf); say(" "); say_dec((i64)mw); say("x"); say_dec((i64)mh); say(") -> twin "); say_dec((i64)dep); say("\n"); } }   /* w46_m10_20 */
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    if (g_w13_daf) w13_on_fwd(src, dep);   /* audit w13 HAIRDEPTH: the twin's content changed (in step with src when src is its alias) */
    c5_cnt(C5R_TWFWD, 1);
}
/* audit w13 HAIRDEPTH (--ngf-c5-depth-alias-fwd, dev, OFF): execution-side pairing of a C5 storage alias (R32_FLOAT / R16_UNORM) with the
   depth twin over the same memory (same base, the twin at least the alias's size and < 128 larger, D32 / D32S8 <-> R32F, D16 / D16S8 <-> R16,
   the storage T#'s tile-mode index and pitch = the depth target's). Sequence numbers in execution order say which side is newer:
   aseq = last dispatch write of the alias, dseq = last write of the twin (depth-writing draw, carried / explicit clear, twin forward).
   All of it runs on the execution thread only (as the other c5_twin_* helpers). */
typedef struct { u64 base; u32 ali, dep, aw, ah, tw, aseq, dseq; u8 pend, aval; } W13E;   /* pend: 1 alias newer (seeded), 2 alias newer but unseeded */
typedef struct { u32 id, tm, pitch; } W13Al;
static W13E g_w13_e[16]; static u32 g_w13_ne, g_w13_seq, g_w13_fl, g_w13_mine, g_w13_done; static W13Al g_w13_al[64];
static void w13_al_note(u32 a, u32 tm, u32 pitch) { c5_lock(); W13Al *e = &g_w13_al[a & 63]; e->id = a; e->tm = tm; e->pitch = pitch; c5_unlock(); }   /* record side */
static int w13_find(u32 ali) { for (u32 i = 0; i < g_w13_ne; i++) if (g_w13_e[i].ali == ali) return (int)i; return -1; }
/* the depth twin paired with storage alias a: 0 = not a depth-class alias / no twin at its base (not counted), 1 = paired (*o filled),
   -1 = a twin exists but format / size / layout differ ([3]), -2 = staging size ([4]) */
static int w13_pair(u32 a, W13E *o) {
    u64 base = 0; u32 af = 0, aw = 0, ah = 0, got = 0, tid = 0, tf = 0, tw = 0, th = 0, ltm = 0, lp = 0, lok = 0, dtm = 0, dp = 0, dok = 0;
    c5_lock();
    for (u32 i = 0; i < g_c5_nca; i++) if (g_c5_ca[i].id == a && !g_c5_ca[i].d) { base = g_c5_ca[i].base; af = g_c5_ca[i].fmt; aw = g_c5_ca[i].w; ah = g_c5_ca[i].h; got = 1; break; }
    if (got && (af == UDR_FMT_R32_FLOAT || af == UDR_FMT_R16_UNORM)) {
        for (u32 i = 0; i < g_c5_ntw; i++) { const C5Tw *t = &g_c5_tw[i]; if (t->base != base) continue;
            if (t->w < aw || t->h < ah || t->w - aw >= 128 || t->h - ah >= 128) { if (!tid) tid = ~0u; continue; }
            tid = t->id; tf = t->fmt; tw = t->w; th = t->h; break; }
        if (g_w13_al[a & 63].id == a) { ltm = g_w13_al[a & 63].tm; lp = g_w13_al[a & 63].pitch; lok = 1; }
        for (u32 i = 0; i < g_w46_dl_n; i++) if (g_w46_dl[i].base == base) { dtm = g_w46_dl[i].tm; dp = g_w46_dl[i].pitch; dok = 1; break; }
        if (g_ngf_p1cr && tid && tid != ~0u) { c5_p1_touch_locked(tid); c5_p1_touch_locked(a); } }
    c5_unlock();
    if (!got || !tid || (af != UDR_FMT_R32_FLOAT && af != UDR_FMT_R16_UNORM)) return 0;
    if (tid == ~0u) return -1;   /* a twin at the base, but of another size */
    int d16 = tf == UDR_FMT_D16_UNORM || tf == UDR_FMT_D16_UNORM_S8_UINT, d32 = tf == UDR_FMT_D32_FLOAT || tf == UDR_FMT_D32_FLOAT_S8_UINT;
    if (!(d16 ? af == UDR_FMT_R16_UNORM : d32 && af == UDR_FMT_R32_FLOAT) || !lok || !dok || ltm != dtm || lp != dp) return -1;
    if (c5_stg_over((u64)aw * ah, d16)) return -2;   /* n234 D16STG: the staging-size rule of the twin copies */
    h_memset(o, 0, sizeof *o); o->base = base; o->ali = a; o->dep = tid; o->aw = aw; o->ah = ah; o->tw = tw; (void)th;
    return 1;
}
static int w13_get(u32 a) {   /* execution side, at a dispatch that writes alias a: its entry (re-paired: the twin at the base can change), -1 none */
    W13E n; int r = w13_pair(a, &n), i = w13_find(a);
    if (r <= 0) { if (r == -1) g_w13_n[3]++; else if (r == -2) g_w13_n[4]++; if (i >= 0) g_w13_e[i].pend = 0; return -1; }
    if (i >= 0 && g_w13_e[i].dep == n.dep) return i;
    if (i < 0) { if (g_w13_ne < 16) i = (int)g_w13_ne++; else { i = 0; for (u32 k = 1; k < 16; k++) if (!g_w13_e[k].pend && (g_w13_e[i].pend || g_w13_e[k].aseq < g_w13_e[i].aseq)) i = (int)k; } }
    g_w13_e[i] = n;   /* new pair (or a new twin): unseeded, nothing pending */
    return i;
}
static void w13_on_fwd(u32 src, u32 dep) {   /* c5_twin_fwd copied src into twin dep */
    for (u32 i = 0; i < g_w13_ne; i++) { W13E *e = &g_w13_e[i]; if (e->dep != dep) continue;
        if (e->ali == src) { if (e->pend && !g_w13_mine) g_w13_n[10]++; e->pend = 0; e->dseq = e->aseq; }   /* both sides hold the same depth now */
        else e->dseq = ++g_w13_seq; }
    if (g_w13_mine) g_w13_done = 1;
}
static void w13_dwrite(u32 dep) { if (!dep) return; for (u32 i = 0; i < g_w13_ne; i++) if (g_w13_e[i].dep == dep) g_w13_e[i].dseq = ++g_w13_seq; }   /* the twin was written (after its uses were checked) */
static int w13_samp(const NgfX *X, u32 id) { for (u32 j = 0; j < X->nb; j++) { const UdrBinding *b = &g_c5_b[X->b0 + j]; if ((b->type == UDR_BIND_SAMPLED_IMAGE || b->type == UDR_BIND_COMBINED) && b->id == id) return 1; } return 0; }
static u32 w13_used(const NgfX *X) {   /* entries whose alias is newer than the twin and that X uses the twin of (attachment or sampled) */
    u32 m = 0; for (u32 i = 0; i < g_w13_ne; i++) { const W13E *e = &g_w13_e[i]; if (!e->pend) continue;
        if ((X->kind <= 3 && X->dep == e->dep) || w13_samp(X, e->dep)) m |= 1u << i; }
    return m;
}
static void w13_fwd(u32 m) {   /* ON, outside a pass: alias -> staging -> twin depth aspect (c5_twin_fwd: full barriers, DFBK dirty) */
    for (u32 i = 0; i < g_w13_ne; i++) { if (!(m >> i & 1)) continue; W13E *e = &g_w13_e[i];
        if (e->pend != 1) { g_w13_n[5]++; e->pend = 0; continue; }   /* unseeded: the alias holds only the dispatch's texels - never copied over the depth */
        g_w13_done = 0; g_w13_mine = 1; c5_twin_fwd(e->ali, e->dep); g_w13_mine = 0;
        if (g_w13_done) { g_w13_n[0]++; if (e->tw >= 1280) g_w13_n[1]++; } else { g_w13_n[4]++; e->pend = 0; } }
}
static void w13_miss(const NgfX *X) {   /* measurement (both modes; ON should keep it 0): a twin use while the alias is still newer */
    u32 m = w13_used(X); if (!m) return;
    for (u32 i = 0; i < g_w13_ne; i++) if (m >> i & 1) { g_w13_n[8]++; if (g_w13_e[i].tw >= 1280) g_w13_n[9]++; g_w13_e[i].pend = 0; }
}
/* n492 DT (diagnostic, 0x8dx / 0x8ex with --ngf-c5-probe-from N, flips N..N+649): the execution-order story of the main-size depth twin and its storage alias, one line per event:
   P first draw of a pass on the twin (ps, writes depth 1/0), C clear, D dispatch that writes the alias, S seed from the twin, F forward alias -> twin. ep = the epoch the record was made in. */
static u64 g_n492_drop;
static int dt_on(void) { return N484_OW() && g_w50_probe_from && g_c5_fl >= g_w50_probe_from && g_c5_fl < g_w50_probe_from + 650; }
static void dt_say(const char *ev, const NgfX *X, u32 img) { say("n492 DT flip "); say_dec((i64)g_c5_fl); say(" ep "); say_dec((i64)X->ep); say(ev); say_dec((i64)img); say(" "); say_hex(X->kind == 4 ? X->n324_cs : X->ps); say("\n"); }
static int dt_dep(u32 dep) { if (!dep) return 0; for (u32 i = 0; i < g_w13_ne; i++) if (g_w13_e[i].dep == dep && g_w13_e[i].tw >= 1280) return 1; return 0; }
static void dt_read(const NgfX *X) {   /* a record that samples the main depth twin (R-twin) or its storage alias (R-alias); runs of the same reader once */
    static u64 lp; static u32 li, lf; if (X->kind > 4) return; u64 sh = X->kind == 4 ? X->n324_cs : X->ps;
    for (u32 j = 0; j < X->nb; j++) { const UdrBinding *b = &g_c5_b[X->b0 + j]; if ((b->type != UDR_BIND_SAMPLED_IMAGE && b->type != UDR_BIND_COMBINED) || !b->id) continue;
        for (u32 i = 0; i < g_w13_ne; i++) { const W13E *e = &g_w13_e[i]; if (e->tw < 1280 || (b->id != e->dep && b->id != e->ali)) continue;
            if (lp == sh && li == (u32)b->id && lf == (u32)g_c5_fl) continue; lp = sh; li = (u32)b->id; lf = (u32)g_c5_fl;
            dt_say(b->id == e->dep ? (e->pend ? " R-twin(alias newer) " : " R-twin ") : e->dseq > e->aseq ? " R-alias(twin newer) " : " R-alias ", X, (u32)b->id); } } }
static u32 w13_disp_pre(const NgfX *X) {   /* kind 4, outside a pass, after its leading barrier: seeds; returns the TWINSYNC seeds to skip (bit i = X->sds[i]) */
    u32 fl = (u32)g_c5_fl, skip = 0;
    if (fl != g_w13_fl) { g_w13_fl = fl;
        if (dt_on()) { static u64 o_[12]; say("n492 W13 flip "); say_dec((i64)fl); say(" ep "); say_dec((i64)X->ep); for (u32 q = 0; q < 12; q++) { say(" "); say_dec((i64)(g_w13_n[q] - o_[q])); o_[q] = g_w13_n[q]; }
            say(" |"); for (u32 i = 0; i < g_w13_ne; i++) { const W13E *e = &g_w13_e[i]; say(" "); say_dec((i64)e->aw); say(":p"); say_dec((i64)e->pend); say("v"); say_dec((i64)e->aval); say(e->dseq > e->aseq ? "D" : "A"); } say("\n"); }
        for (u32 i = 0; i < g_w13_ne; i++) { if (g_ngf_c5_probeps == 0x8e0) { g_w13_e[i].aval = 0; if (g_w13_e[i].pend) { g_w13_e[i].pend = 0; g_n492_drop++; } } else if (g_w13_e[i].pend != 1) g_w13_e[i].aval = 0; } }   /* first storage write of each alias in a flip: seeded again from the twin (an alias still newer than its twin keeps its texels) */
    w13_miss(X);   /* the dispatch samples a twin whose alias is newer (ON: forwarded before this point) */
    for (u32 j = 0; j < X->nb; j++) { const UdrBinding *b = &g_c5_b[X->b0 + j]; if (b->type != UDR_BIND_STORAGE_IMAGE || !b->id) continue;
        int ix = w13_get(b->id); if (ix < 0) continue; W13E *e = &g_w13_e[ix];
        int ts = -1; for (u32 i = 0; i < X->nsd && i < 2; i++) if ((X->sdt >> i & 1) && X->sdd[i] == b->id) ts = (int)i;
        if (!e->aval || e->dseq > e->aseq) {
            if (ts >= 0 && X->sds[ts] == e->dep) { e->aval = 1; g_w13_n[11]++; continue; }   /* TWINSYNC seeds it from this twin below */
            if (g_w13_daf != 1) continue;   /* measure: left unseeded (pend 2 after the write) */
            UdrImageToBuffer tb; h_memset(&tb, 0, sizeof tb); tb.image = e->dep; tb.buffer = g_c5_stage; tb.w = e->aw; tb.h = e->ah; tb.row_texels = e->aw;
            if (!g_c5_stage) continue;
            c5_emit_rec(UDR_OP_IMAGE_TO_BUFFER, &tb, sizeof tb); { UdrBarrier br = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &br, sizeof br); }   /* the twin's depth aspect (udr_vk) */
            tb.image = e->ali; c5_emit_rec(UDR_OP_BUFFER_TO_IMAGE, &tb, sizeof tb); { UdrBarrier br = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &br, sizeof br); }
            if (e->tw >= 1280 && dt_on()) dt_say(" S ", X, e->ali);
            e->aval = 1; g_w13_n[2]++; if (ts >= 0) skip |= 1u << ts; }   /* a record-order seed from another source would undo it */
        else if (ts >= 0 && g_w13_daf == 1) { skip |= 1u << ts; g_w13_n[7]++; } }   /* the alias is current or newer: the record-order seed would overwrite newer texels */
    return skip;
}
static void w13_disp_post(const NgfX *X) {   /* kind 4, after the dispatch: the alias is the newer side */
    for (u32 j = 0; j < X->nb; j++) { const UdrBinding *b = &g_c5_b[X->b0 + j]; if (b->type != UDR_BIND_STORAGE_IMAGE || !b->id) continue;
        int ix = w13_find(b->id); if (ix < 0) continue; W13E *e = &g_w13_e[ix]; e->aseq = ++g_w13_seq; e->pend = e->aval ? 1 : 2; if (e->tw >= 1280 && dt_on()) dt_say(e->aval ? " D " : " D(unseeded) ", X, e->ali); }
}
static u32 w13_tww(u32 dep) { u32 w = 0; c5_lock(); for (u32 i = 0; i < g_c5_ntw; i++) if (g_c5_tw[i].id == dep) { w = g_c5_tw[i].w; break; } c5_unlock(); return w; }
static int w13_tracked(u32 src, u32 dep) { for (u32 i = 0; i < g_w13_ne; i++) if (g_w13_e[i].ali == src && g_w13_e[i].dep == dep) return 1; return 0; }
/* the depth attachment of a draw / clear: the registered image when it has the format, else the twin. 0 = none (reason in *bad) */
/* REGRESSION GUARD D18: main menu loses its entries, hint and most of the logo. Cause: an older, smaller depth image still registered at
   the address the engine's pool gave the interface's depth / stencil surface was taken for it, and the 1920x960 pass was clipped to its 96
   rows. Fixed: n442. Check menu_sam (menuchk.py) before changing this (guards.py). A registered image that does not cover the area the
   record draws, while the typed depth target does cover it, is not that surface. 0x889 (probe-from) = old rule (control). */
static volatile u32 g_n442_n;
static int n442_stale(u32 w, u32 h, u32 aw, u32 ah, u32 dx, u32 dy, u64 base) {
    if (g_w50_probe_from == 889 || !aw || !ah || !dx || !dy || dx < aw || dy < ah || (w >= aw && h >= ah)) return 0;
    u32 n = __atomic_add_fetch(&g_n442_n, 1, __ATOMIC_RELAXED); static volatile u64 s_last; u64 key = (u64)w << 48 | (u64)h << 32 | (u64)aw << 16 | ah; int new_ = __atomic_exchange_n(&s_last, key, __ATOMIC_RELAXED) != key; if (n <= 12 || !(n & 1023) || (new_ && n < 600)) { say("  n443 flip "); say_dec((i64)g_c5_ep); say("  n442 DEPSTALE "); say_dec(n); say(": registered "); say_dec(w); say("x"); say_dec(h); say(" at "); say_hex(base); say(" does not cover "); say_dec(aw); say("x"); say_dec(ah); say(", typed "); say_dec(dx); say("x"); say_dec(dy); say(" used\n"); }
    return 1; }
static u32 c5_depth(u64 base, u32 want, u32 *pw, u32 *ph, u32 *bad, C5Dg *D, u32 vx, u32 vy, u32 dx, u32 dy) {   /* vx / vy: the viewport extent (w60_179); dx / dy: the typed depth-target size (w60_180) */
    u32 id = 0, fmt = 0, w = 0, h = 0; int st = -1;
    int ok = base && (g_ngf_c5_depsz && dx && dy ? ngf_res_rt_image_sz(base, dx, dy, 63, 1, 0, &id, &fmt, &w, &h, &st) : ngf_res_rt_image(base, &id, &fmt, &w, &h, &st));   /* w46_m9_24 R36: several registered images at the depth base -> the one of the typed size */
    if (ok && g_ngf_c5_dsize && dx && dy && !(dx >= w && dx - w < 64 && dy >= h && dy - h < 64)) { u32 q = 8; for (u32 j = 0; j < 8; j++) { if (g_c5_dszh[j][4] && g_c5_dszh[j][0] == dx && g_c5_dszh[j][1] == dy && g_c5_dszh[j][2] == w && g_c5_dszh[j][3] == h) { q = j; break; } if (!g_c5_dszh[j][4]) { q = j; g_c5_dszh[j][0] = dx; g_c5_dszh[j][1] = dy; g_c5_dszh[j][2] = w; g_c5_dszh[j][3] = h; break; } } if (q < 8) g_c5_dszh[q][4]++; }   /* w46_m9_24: which sizes differ (first 8 kinds, unlocked diagnostic counters) */
    if (ok && g_ngf_c5_dsize && n442_stale(w, h, *pw < (1u << 16) ? *pw : vx, *ph < (1u << 16) ? *ph : vy, dx, dy, base)) { ok = 0; id = 0; fmt = 0; st = -1; }
    c5_dw_note(base);   /* w60_182 */
    D->dwant = want; D->dhave = fmt; D->dst = st;
    if (ok && g_ngf_c5_dsize && dx && dy) c5_cnt((dx >= w && dx - w < 64 && dy >= h && dy - h < 64) ? C5R_DSZOK : C5R_DSZNO, 1);   /* w60_180: the typed size checked against registered depth images */
    if (!ok && g_ngf_c5_dsize && dx && dy && dx <= 16384 && dy <= 16384) { if (*pw >= (1u << 16) || (dx >= *pw && dy >= *ph)) { w = dx; h = dy; if (*pw >= (1u << 16)) { *pw = dx; *ph = dy; } c5_cnt(C5R_DSIZE, 1);   /* one twin per buffer: its real size for the mask (no colour) and the content draws */
            id = c5_twin(base, want, w, h, 0, 0, w, h); if (!id) { *bad = C5R_DEPFMT; return 0; } c5_cnt(C5R_TWIN, 1); if (w < *pw) *pw = w; if (h < *ph) *ph = h; return id; } }
    if (!ok) { if (*pw >= (1u << 16)) { if (!(g_ngf_c5_dsize && vx && vy)) { *bad = C5R_DEP; return 0; } *pw = vx; *ph = vy; c5_cnt(C5R_DSIZE, 1); }   /* w60_179: no colour target -> the viewport's size */
        w = *pw; h = *ph; fmt = 0; id = 0; }   /* not registered: the colour targets' size */
    if (fmt != want) { id = c5_twin(base, want, w, h, ok ? id : 0, ok ? fmt : 0, w, h); if (!id) { *bad = C5R_DEPFMT; return 0; } c5_cnt(C5R_TWIN, 1); }
    if (w < *pw) *pw = w;
    if (h < *ph) *ph = h;
    return id;
}
/* viewport + scissor of a record from the typed API state (needs X->pw / ph; with no attachments the pass covers the viewport) */
static float c5_clamp01(float v);
static void c5_vpsc(const NgfSt *s, NgfX *X) {
    /* the PS4 transform x_screen = scale * x_ndc + offset is Vulkan's (x + w / 2, w / 2); depth: fix_z maps clip z to [0, w]
       (ndc' = (ndc + 1) / 2), so the depth range is [offset - scale, offset + scale]; with clip_01 it is [offset, offset + scale] */
    if (s->vp_set) {
        float sx = nsh_f(s->vp_scale[0]), ox = nsh_f(s->vp_off[0]), sy = nsh_f(s->vp_scale[1]), oy = nsh_f(s->vp_off[1]), sz = nsh_f(s->vp_scale[2]), oz = nsh_f(s->vp_off[2]);
        X->vp.x = ox - sx; X->vp.w = 2 * sx; X->vp.y = oy - sy; X->vp.h = 2 * sy;
        if (s->ts.clip_01) { X->vp.min_depth = c5_clamp01(oz); X->vp.max_depth = c5_clamp01(oz + sz); } else { X->vp.min_depth = c5_clamp01(oz - sz); X->vp.max_depth = c5_clamp01(oz + sz); }
        if (X->pw >= (1u << 16)) {
            float r = X->vp.x + (X->vp.w > 0 ? X->vp.w : 0), b = X->vp.h < 0 ? X->vp.y : X->vp.y + X->vp.h;
            X->pw = r < 1 ? 1 : r > 16384 ? 16384 : (u32)(r + 0.999f); X->ph = b < 1 ? 1 : b > 16384 ? 16384 : (u32)(b + 0.999f); }
    } else { if (X->pw >= (1u << 16)) { X->pw = X->ph = 16; } X->vp.x = 0; X->vp.y = 0; X->vp.w = (float)X->pw; X->vp.h = (float)X->ph; X->vp.min_depth = 0; X->vp.max_depth = 1; }
    i32 l = 0, t = 0, r = (i32)X->pw, b = (i32)X->ph;   /* screen scissor and viewport-0 scissor (left, top, right, bottom), when set */
    if (s->scr[2] || s->scr[3]) { if ((i32)s->scr[0] > l) l = (i32)s->scr[0]; if ((i32)s->scr[1] > t) t = (i32)s->scr[1]; if ((i32)s->scr[2] < r) r = (i32)s->scr[2]; if ((i32)s->scr[3] < b) b = (i32)s->scr[3]; }
    if (s->vpsc[2] || s->vpsc[3]) { if ((i32)s->vpsc[0] > l) l = (i32)s->vpsc[0]; if ((i32)s->vpsc[1] > t) t = (i32)s->vpsc[1]; if ((i32)s->vpsc[2] < r) r = (i32)s->vpsc[2]; if ((i32)s->vpsc[3] < b) b = (i32)s->vpsc[3]; }
    if (r < l) r = l;
    if (b < t) b = t;
    X->sc.x = l; X->sc.y = t; X->sc.w = (u32)(r - l); X->sc.h = (u32)(b - t);
}
static u32 c5_diag(const C5Dg *d) { u32 i = 0; c5_lock();
    if (g_c5_dg && (!g_ngf_c5_recyc || !g_c5_xgen)) { if (g_c5_ndg < C5_X_N) { g_c5_dg[g_c5_ndg] = *d; i = ++g_c5_ndg; } }
    else if (g_c5_dg && g_c5_dseq - g_c5_dfl < C5_X_N) { u32 s = g_c5_dseq++ & (C5_X_N - 1); g_c5_dg[s] = *d; i = s + 1; if (g_c5_ndg < C5_X_N) g_c5_ndg++; }   /* w60_215 ring */
    c5_unlock(); return i; }
static float c5_clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
/* w46_m9_19 --ngf-c5-vpclear (dev, default OFF): a depth / stencil clear is the draw's rectangle = scissors AND the viewport rectangle (a shadow atlas is cleared one light tile
   at a time through the viewport). Reads the record's own typed viewport + scissor. 0 = nothing left to clear. */
static int c5_clr_rect(const NgfX *X, UdrClearAttachments *ca) {
    i32 l = X->sc.x, t = X->sc.y, r = l + (i32)X->sc.w, b = t + (i32)X->sc.h;
    if (g_ngf_c5_vpclear) { float x0 = X->vp.x, x1 = X->vp.x + X->vp.w, y0 = X->vp.y, y1 = X->vp.y + X->vp.h, q; int sm = 0;
        if (x1 < x0) { q = x0; x0 = x1; x1 = q; } if (y1 < y0) { q = y0; y0 = y1; y1 = q; }
        nsh_add(&g_c5_vpc_n[0], 1);
        if (x1 > x0 && y1 > y0) { i32 a = x0 < 0 ? 0 : (i32)x0, c = y0 < 0 ? 0 : (i32)y0, d = (i32)(x1 + 0.5f), e = (i32)(y1 + 0.5f);
            if (a > l) { l = a; sm = 1; } if (c > t) { t = c; sm = 1; } if (d < r) { r = d; sm = 1; } if (e < b) { b = e; sm = 1; } }
        if (sm) nsh_add(&g_c5_vpc_n[1], 1);
        if (r <= l || b <= t) { nsh_add(&g_c5_vpc_n[2], 1); return 0; } }
    ca->x = l; ca->y = t; ca->w = (u32)(r - l); ca->h = (u32)(b - t); return 1;
}
/* the end of the draw: the record (pidx1 / sp: nsh_dc_draw's pipeline and shaped pipeline; kind / count / off / iaddr: the draw call) */
static void c5_clear(const NgfSt *s);   /* w60_164 */
static void c5_end_t(NgfC5W *cw, const NgfSt *s, u32 pidx1, u32 sp, u8 kind, u32 count, u32 off, u64 iaddr, const UdrPipelineCreate *tpc, u32 tpid);
static void c5_end(NgfC5W *cw, const NgfSt *s, u32 pidx1, u32 sp, u8 kind, u32 count, u32 off, u64 iaddr) { c5_end_t(cw, s, pidx1, sp, kind, count, off, iaddr, 0, 0); }
/* tpc / tpid (w60_190): the record's pipeline is NGF backend pipeline tpid made through the IR from tpc (native tessellation) */
/* REGRESSION GUARD UI2: menu background drops for a frame. Cause: pipeline published before its create info. Fixed: n220. Check menu_sam before changing this (guards.py). */
/* REGRESSION GUARD OPN5: snow streaks. Cause: OPEN; candidate: index reads past the buffer. Not fixed. Check lodge_cut before changing this (guards.py). */
static void c5_end_t(NgfC5W *cw, const NgfSt *s, u32 pidx1, u32 sp, u8 kind, u32 count, u32 off, u64 iaddr, const UdrPipelineCreate *tpc, u32 tpid) {
#if NGF_PROF   /* w50 P70: [23] bias + diag lookups + pipe resolve, [24] targets / depth, [25] index data, [26] state + commit */
    u64 p7a_ = __builtin_ia32_rdtsc();
#endif
    nm_bias_bind(cw);   /* P1b: the byte-bias table (only with --ngf-mem) */
    NgfX X; h_memset(&X, 0, sizeof X); u32 bad = cw->bad; X.ep = (u32)g_c5_ep;
    if (!g_n321_f0 && s->rt[0] && s->rtw[0] == 512 && s->rth[0] == 512 && s->rtfmt[0] == UDR_FMT_R16G16B16A16_FLOAT && (s->ps >> 36) == 1) { g_n321_f0 = g_c5_ep ? g_c5_ep : 1; say("  n321 UI window: first draw into a dialogue card at flip "); say_dec((i64)g_c5_ep); say(" -> interface log at flips +40..+43\n"); }
    if (g_n323_nfb) for (u32 i_ = 0; i_ < 4; i_++) if (s->rt[i_] && n323_fb_has(s->rt[i_])) n323_who(s->rt[i_], s->ps, s->vs, 0, kind, s->ts.bl_en[i_]);   /* n323: who draws into a filled image */
    if (cw->bad && s->rt[0] && n321_is_card(s->rt[0])) { static volatile u32 s_cb; if (__atomic_fetch_add(&s_cb, 1, __ATOMIC_RELAXED) < 60) { say("  n321 CARD draw arrives at C5 already refused: reason "); say_dec(cw->bad); say(" ("); say(cw->bad < C5R_N ? g_c5_rn[cw->bad] : "?"); say(") ps "); say_hex(s->ps); say(" dop "); say_dec(s->ts.dop); say(" cb_mode "); say_dec(s->ts.cb_mode); say(" flip "); say_dec((i64)g_c5_ep); say("\n"); } }
    C5Dg D; h_memset(&D, 0, sizeof D); D.kind = kind; D.count = count; D.dep = s->depth; for (u32 i = 0; i < 8; i++) D.rt[i] = s->rt[i]; for (u32 i = 0; i < 4; i++) D.st[i] = -2; D.dst = -2;
    D.rtw = s->rtw[0]; D.rth = s->rth[0]; D.miss = cw->miss; D.vsa = s->vs; D.psa = s->ps; if (!g_w50_ndl) for (u32 i = 0; i < 3; i++) if (s->rt[i]) { u32 f0 = 0, w0 = 0, h0 = 0; int s0 = 0; ngf_res_rt_image(s->rt[i], &D.rid[i], &f0, &w0, &h0, &s0); }   /* w60_125 diag */
    if (cw->miss && !g_w50_ndl) { u32 i0 = 0, f0 = 0, w0 = 0, h0 = 0; ngf_res_rt_image(cw->miss, &i0, &f0, &w0, &h0, &D.mst); }   /* w50 NDL (--ngf-c5-nodiaglk, dev, OFF): these registry lookups (global lock, 3 + 1 per draw) only fill the window-end draw table (c5_write_tsv) */
#if NGF_PROF
    u64 p7w_ = __builtin_ia32_rdtsc();
#endif
    if (!bad && !tpc) c5_pw_wait_chain(sp ? sp - 1 : pidx1 - 1);   /* w60_235 */
#if NGF_PROF
    __atomic_add_fetch(&g_w47_dp[27], __builtin_ia32_rdtsc() - p7w_, __ATOMIC_RELAXED);
#endif
    int q = (bad || tpc) ? -1 : c5_pipe_resolve(sp ? sp - 1 : pidx1 - 1);
    if (!bad && !tpc && q < 0) bad = C5R_NOVK;
    const UdrPipelineCreate *pc = tpc ? tpc : q >= 0 ? g_nsh_pipe[q].xpc : 0;
    if (!bad && !pc) { bad = C5R_NOXPC;   /* n220 NOXPC diag: the first 16 drops (flip, pipeline, shaders, whether xpc appeared since: 1 = publish race) */
        static volatile u32 s_xpd; if (__atomic_fetch_add(&s_xpd, 1, __ATOMIC_RELAXED) < 16) { say("  n220 NOXPC flip "); say_dec((i64)g_c5_fl); say(" q "); say_dec(q); say(" vs "); say_hex(s->vs); say(" ps "); say_hex(s->ps);
            say(" xpc_now "); say_dec(__atomic_load_n(&g_nsh_pipe[q].xpc, __ATOMIC_ACQUIRE) != 0); say(" rt0 "); say_hex(s->rt[0]); say(" w "); say_dec(s->rtw[0]); say("\n"); } }
#if NGF_PROF
    u64 p7b_ = __builtin_ia32_rdtsc(); __atomic_add_fetch(&g_w47_dp[23], p7b_ - p7a_, __ATOMIC_RELAXED);
#endif
    X.pw = X.ph = 1u << 16;
    u32 vx = 0, vy = 0;   /* w60_133: the viewport's extent (right / bottom edge), the real size of an aliased target */
    if (s->vp_set) { float sx = nsh_f(s->vp_scale[0]), ox = nsh_f(s->vp_off[0]), sy = nsh_f(s->vp_scale[1]), oy = nsh_f(s->vp_off[1]);
        float rx = ox + (sx < 0 ? -sx : sx), ry = oy + (sy < 0 ? -sy : sy); if (rx > 0 && rx < 16384 && ry > 0 && ry < 16384) { vx = (u32)(rx + 0.5f); vy = (u32)(ry + 0.5f); } }
    if (!bad) {
        X.nzw = !pc->depth_write && !pc->stencil_test;   /* w47 S7 */
        { const UdrStencilFace *f2[2] = {&pc->stencil_front, &pc->stencil_back}; int sw = 0; if (pc->stencil_test) for (int q = 0; q < 2; q++) if (f2[q]->write_mask && (f2[q]->fail != UDR_SO_KEEP || f2[q]->depth_fail != UDR_SO_KEEP || f2[q]->pass != UDR_SO_KEEP)) sw = 1;
          X.nzs = !pc->depth_write && !sw; }   /* w50 DFBK */
        X.ncol = pc->ncolor; D.ncol = pc->ncolor; D.pipe = (u32)q; D.zs = (u32)pc->depth_test | (u32)pc->depth_write << 1 | (u32)(pc->depth_compare & 7) << 4 | (u32)pc->stencil_test << 8;   /* w60_218 diag */
        for (u32 i = 0; i < pc->ncolor && !bad; i++) {
            if (!pc->color_format[i]) { if (!g_ngf_c5_gaps) { bad = C5R_RTGAP; break; }   /* w60_147 --ngf-c5-gaps: an empty slot (the game's target write mask 0): no attachment (the backend leaves it unused) */
                X.col[i] = 0; c5_cnt(C5R_GAPOK, 1); continue; }
            u32 hv = 0; int st = -1; c5_target(s->rt[i], pc->color_format[i], &X.col[i], &X.pw, &X.ph, C5R_RT, C5R_RTFMT, &bad, &hv, &st, s->rtw[i], s->rth[i], vx, vy);
            if (i < 4) { D.want[i] = pc->color_format[i]; D.have[i] = hv; D.st[i] = st; } if (i < 2) D.cid[i] = X.col[i];
            if ((g_ngf_rtrb | g_ngf_phash) && !bad) w46_rtrb_note(X.col[i], s->rt[i], s->rtw[i], s->rth[i], pc->color_format[i]);   /* w46_m9_6 HOOK (one line, --ngf-rt-readback, dev, OFF): target id -> game base */
        }
#if NGF_PROF
        u64 p7t_ = __builtin_ia32_rdtsc();
#endif
        if (!bad && pc->depth_format) { X.dep = c5_depth(s->depth, pc->depth_format, &X.pw, &X.ph, &bad, &D, vx, vy, s->dtw, s->dth); D.did = X.dep; if (!bad) { w46_tsy_dlay(s->depth, s->dtm, s->dtw); X.twf = c5_twf(s->depth, X.dep); } }
        if (!bad && !pc->ncolor && !pc->depth_format) { if (s->vp_set) c5_cnt(C5R_NOATT, 1); else bad = C5R_RT; }
#if NGF_PROF
        __atomic_add_fetch(&g_w47_dp[28], __builtin_ia32_rdtsc() - p7t_, __ATOMIC_RELAXED);
#endif
    }
#if NGF_PROF
    u64 p7c_ = __builtin_ia32_rdtsc(); __atomic_add_fetch(&g_w47_dp[24], p7c_ - p7b_, __ATOMIC_RELAXED);
#endif
    if (!bad && s->vte && (s->vte & 0x3F) != 0x3F) bad = C5R_VTE;
    if (!bad && kind != 2) {
        u32 isz = (s->idx_size & 1) ? 4 : 2; u64 a = kind == 1 ? iaddr : iaddr + (u64)off * isz, o2;
        if (!g_ngf_c5_ibsz && kind == 0 && s->idx_bufsize && count && (u64)off + count > s->idx_bufsize) { __atomic_add_fetch(&g_w8_geo_n[0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w8_geo_n[1], (u64)off + count - (s->idx_bufsize > off ? s->idx_bufsize : off), __ATOMIC_RELAXED); }   /* audit w8 GEOCNT: the PS4 VGT reads these indices as 0; NGF reads the memory behind the buffer */
        if (!g_ngf_c5_quadx && s->ts.topo_ok == 2) lim_note(LIM_QUADIDX, s->ps, count, 0);
        if (!g_ngf_c5_quadx && s->ts.topo_ok == 2) __atomic_add_fetch(&g_w8_geo_n[2], 1, __ATOMIC_RELAXED);   /* audit w8 GEOCNT: an INDEXED quad list drawn as a plain triangle list (4 indices per quad read as triangles) */
        if (g_ngf_c5_ibsz && kind == 0 && s->idx_bufsize && count && (u64)off + count > s->idx_bufsize && s->ts.topo_ok != 2) {   /* w46_mc2 --ngf-c5-ibsize (dev, OFF): the PS4 VGT reads indices past setIndexBufferSize as 0 */
            u32 valid = s->idx_bufsize > off ? s->idx_bufsize - off : 0; nsh_add(&g_w46ib_n[0], 1); nsh_add(&g_w46ib_n[3], count - valid);
            if (g_ngf_c5_ibsz == 2) { count = valid; nsh_add(&g_w46ib_n[1], 1); }
            else { void *tq = (!valid || mem_ok(a, (u64)valid * isz)) ? c5_qx_take((u64)count * isz) : 0;
                   if (tq) { if (valid) mem_copy(tq, (const void *)a, (u64)valid * isz); h_memset((u8 *)tq + (u64)valid * isz, 0, (u64)(count - valid) * isz); a = (u64)tq; nsh_add(&g_w46ib_n[1], 1); } else nsh_add(&g_w46ib_n[2], 1); }
            u64 nn = g_w46ib_n[0]; if (nn == 1 || nn == 10 || nn == 100 || nn == 1000 || nn == 10000 || nn == 100000) { say("  w46 IBSIZE USE: draws reading past the index buffer size "); say_dec((i64)nn); say(", fixed "); say_dec((i64)g_w46ib_n[1]); say(", not fixed "); say_dec((i64)g_w46ib_n[2]); say(", indices past the size "); say_dec((i64)g_w46ib_n[3]); say("\n"); } }
        if (g_ngf_c5_quadx && s->ts.topo_ok == 2 && count >= 4) {   /* w46_m9_18: an INDEXED quad list -> the game's indices, two triangles per quad */
            u32 nq = count / 4; void *tq = mem_ok(a, (u64)count * isz) ? c5_qx_take((u64)nq * 6 * isz) : 0;
            if (!tq) nsh_add(&g_c5_qx_n[2], 1);
            else { if (isz == 4) { const u32 *si = (const u32 *)a; u32 *di = (u32 *)tq; for (u32 q = 0; q < nq; q++, si += 4, di += 6) { u32 v0, v1, v2, v3; mem_copy(&v0, si, 4); mem_copy(&v1, si + 1, 4); mem_copy(&v2, si + 2, 4); mem_copy(&v3, si + 3, 4); di[0] = v0; di[1] = v1; di[2] = v2; di[3] = v0; di[4] = v2; di[5] = v3; } }
                   else { const u16 *si = (const u16 *)a; u16 *di = (u16 *)tq; for (u32 q = 0; q < nq; q++, si += 4, di += 6) { u16 v0, v1, v2, v3; mem_copy(&v0, si, 2); mem_copy(&v1, si + 1, 2); mem_copy(&v2, si + 2, 2); mem_copy(&v3, si + 3, 2); di[0] = v0; di[1] = v1; di[2] = v2; di[3] = v0; di[4] = v2; di[5] = v3; } }
                   a = (u64)tq; count = nq * 6; nsh_add(&g_c5_qx_n[0], 1); nsh_add(&g_c5_qx_n[3], nq); } }
        u64 w47io = ~0ull; if (g_w47_imact && count && !(g_c5_qx && a >= (u64)g_c5_qx && a < (u64)g_c5_qx + C5_QX_BYTES)) { u64 o_; if (w47_im_bind(a, (u64)count * isz, &cw->rep, &o_, 1)) w47io = o_; }   /* w47 IMMUT (--ngf-c5-immut, dev, OFF): game index data from its pool copy */
        int w50ri = g_w50_ramvs && g_ngf_c5_probeps && cw->ps == g_ngf_c5_probeps; if (w50ri) w47io = ~0ull;   /* w50 RAWVS: the probed draws' index data = fresh RAM copy */
        u32 why = w50ri ? 0x57A57Au : C5R_IDX; o2 = w47io != ~0ull ? w47io : count ? c5_copy_s(a, (u64)count * isz, &why, 0, &cw->rep, C5RF_IDX) : 0; if (why == 0) why = C5R_IDX;
        if (o2 == ~0ull) bad = why == C5R_BUFRD ? C5R_IDX : why; else { X.ioff = o2; X.idx32 = isz == 4; X.ibase = count ? a : 0; X.ibytes = count * isz; X.w47ib = w47io != ~0ull ? g_w47_imbuf : 0; }
        if (g_w50_idd && g_ngf_c5_probeps && cw->ps == g_ngf_c5_probeps) w50_idx_dump(a, count, isz, w47io != ~0ull, o2, kind);   /* w50 IDXDUMP (dev) */
    }
    if (!bad && kind == 2 && g_ngf_c5_quad && s->ts.topo_ok == 2 && count >= 4) {   /* w60_162: a quad list -> two triangles per quad, native 16-bit indices */
        static u16 s_qi[6 * 4096]; static volatile u32 s_qn;
        if (!__atomic_load_n(&s_qn, __ATOMIC_ACQUIRE)) { for (u32 qq = 0; qq < 4096; qq++) { u16 b = (u16)(4 * qq); u16 *p = s_qi + 6 * qq; p[0] = b; p[1] = (u16)(b + 1); p[2] = (u16)(b + 2); p[3] = b; p[4] = (u16)(b + 2); p[5] = (u16)(b + 3); }
            __atomic_store_n(&s_qn, 1, __ATOMIC_RELEASE); }
        u32 nq = count / 4;
        if (nq > 4096) { u32 *tq = g_ngf_c5_quadx ? (u32 *)c5_qx_take((u64)nq * 24) : 0; u32 why = C5R_IDX; u64 o2 = ~0ull;   /* w46_m9_18: more than 4096 quads -> 32-bit indices */
            if (tq) { for (u32 qq = 0; qq < nq; qq++) { u32 bq = 4 * qq, *pq = tq + 6 * qq; pq[0] = bq; pq[1] = bq + 1; pq[2] = bq + 2; pq[3] = bq; pq[4] = bq + 2; pq[5] = bq + 3; } o2 = c5_copy_s((u64)tq, (u64)nq * 24, &why, 0, &cw->rep, C5RF_IDX); }
            if (o2 == ~0ull) { lim_note(LIM_QUADBIG, s->ps, nq, 4096); c5_cnt(C5R_QUADF, 1); if (g_ngf_c5_quadx) nsh_add(&g_c5_qx_n[2], 1); } else { X.ioff = o2; X.idx32 = 1; X.ibase = (u64)tq; X.ibytes = nq * 24; kind = 1; count = nq * 6; nsh_add(&g_c5_qx_n[1], 1); nsh_add(&g_c5_qx_n[3], nq); } }
        else { u32 why = C5R_IDX; u64 o2 = c5_copy_s((u64)s_qi, (u64)nq * 12, &why, 0, &cw->rep, C5RF_IDX);
            if (o2 == ~0ull) c5_cnt(C5R_QUADF, 1); else { X.ioff = o2; X.idx32 = 0; X.ibase = (u64)s_qi; X.ibytes = nq * 12; kind = 1; count = nq * 6; c5_cnt(C5R_QUAD, 1); } } }
#if NGF_PROF
    u64 p7d_ = __builtin_ia32_rdtsc(); __atomic_add_fetch(&g_w47_dp[25], p7d_ - p7c_, __ATOMIC_RELAXED);
#endif
    D.pw = X.pw; D.ph = X.ph;
    if (bad && !cw->bad && s->rt[0] && n321_is_card(s->rt[0])) { static volatile u32 s_cb2; if (__atomic_fetch_add(&s_cb2, 1, __ATOMIC_RELAXED) < 60) { say("  n321 CARD draw NOT RECORDED by C5: reason "); say_dec(bad); say(" ("); say(bad < C5R_N ? g_c5_rn[bad] : "?"); say(") ps "); say_hex(s->ps); say(" flip "); say_dec((i64)g_c5_ep); say("\n"); } }
    if (bad) { c5_cnt(bad, 1); D.reason = bad; c5_diag(&D); if (s->ts.dop & 0x1F) c5_clear(s); return; }   /* w60_164: a clrcol draw not made still clears */
    X.pipe = tpc ? tpid : (u32)q; X.irp = tpc ? 1u : 0u; X.kind = kind; X.count = count; X.ninst = s->ninst ? s->ninst : 1; X.ce = cw->ce; X.vs = s->vs; X.ps = s->ps; X.nsd = 0;
    if (s->base_index && (g_w12_census || g_w12_io)) { __atomic_add_fetch(&g_w12_ac[4], 1, __ATOMIC_RELAXED); if (g_w12_io) X.w12vo = s->base_index; }   /* audit w12 W12-2 */
    if (cw->ce) c5_cnt(C5R_CE, 1);
    c5_vpsc(s, &X); D.pw = X.pw; D.ph = X.ph;
    X.dyn = s->dyn;
    if (g_ngf_c5_dbounds && (pc->depth_bias & 2)) { X.dbx = 1; X.dbn = s->db_set ? nsh_f(s->db_min) : 0.0f; X.dbm = s->db_set ? nsh_f(s->db_max) : 1.0f; c5_cnt(C5R_DBND, 1); }   /* w60_172 */
    if (s->ts.dop & 0x1F) { u32 ops = s->ts.dop & 0x1F;   /* w60_164: a clrcol draw's DB clear rides in its own record (one xi per draw) */
        if (X.dep && !(ops & ~(u32)(NGF_DOP_DCLEAR | NGF_DOP_SCLEAR))) { X.dcl = ((ops & NGF_DOP_DCLEAR) ? 1u : 0u) | ((ops & NGF_DOP_SCLEAR) ? 2u : 0u); X.dcz = nsh_f(s->ts.dclear); X.dcs = s->ts.sclear; c5_cnt(C5R_DCLIN, 1); }
        else c5_cnt(C5R_DCLNO, 1); }
    if (pc->stencil_test && s->dyn.st_opval != s->dyn.st_ref) {
        const UdrStencilFace *f = &pc->stencil_front, *g = &pc->stencil_back;
        if (f->fail == UDR_SO_REPLACE || f->depth_fail == UDR_SO_REPLACE || f->pass == UDR_SO_REPLACE || g->fail == UDR_SO_REPLACE || g->depth_fail == UDR_SO_REPLACE || g->pass == UDR_SO_REPLACE) { c5_cnt(C5R_OPVAL, 1);
            /* w50 OPVAL (--ngf-c5-stencil-opval, dev): the PS4 compares with the TEST value and REPLACE writes the OP value; Vulkan has one
               reference. When the test value cannot matter (both faces compare ALWAYS / NEVER, or the read mask is 0) the op value IS the exact reference. */
            int tv_irrelevant = ((f->compare == UDR_CMP_ALWAYS || f->compare == UDR_CMP_NEVER) && (g->compare == UDR_CMP_ALWAYS || g->compare == UDR_CMP_NEVER)) || !f->read_mask;
            if (g_w50_opval && tv_irrelevant) { X.dyn.st_ref = s->dyn.st_opval; __atomic_add_fetch(&g_w50_opval_n[0], 1, __ATOMIC_RELAXED); }
            else __atomic_add_fetch(&g_w50_opval_n[1], 1, __ATOMIC_RELAXED); }
    }
    for (u32 i = 0; i < 16; i++) { X.push[i] = (s->ud[2].sgm >> i & 1) ? s->ud[2].sg[i] : 0; X.push[16 + i] = (s->ud[1].sgm >> i & 1) ? s->ud[1].sg[i] : 0; }
    D.vp[0] = X.vp.x; D.vp[1] = X.vp.y; D.vp[2] = X.vp.w; D.vp[3] = X.vp.h; D.reason = C5R_REC;
    u32 xi = 0; X.dg = (g_w47_cw || g_w50_tfast) ? 0 : c5_diag(&D);   /* w50 TFAST: the diag slot inside the commit lock (as w47 CWPOOL does) */
    X.ncpb = cw->ncpb; for (u32 i = 0; i < 4; i++) { X.cpb0[i] = cw->cpb0[i]; X.cpbn[i] = cw->cpbn[i]; }   /* w60_193 */
    u64 w7h_[C5_LB], w7ih_ = 0; int w7on_ = g_w7_lc && w7_lc_alloc(); if (w7on_) w7_lc_hash(cw, &X, w7h_, &w7ih_);   /* audit w7 LATECHK: the bytes this draw bound */
    c5_lock();
    if (g_w47_cw || g_w50_tfast) { X.dg = c5_diag_l(&D); if (g_w47_cw) __atomic_add_fetch(&g_w47_cwc[7], 1, __ATOMIC_RELAXED); }   /* w47 CWPOOL: the diag slot in this critical section (same slot rule, same entry) */
    u32 xs = ~0u, xg = 0, bs = ~0u; if ((xs = c5_x_take(&xg)) == ~0u) bad = C5R_XFULL; else if ((bs = c5_b_take(cw->nb)) == ~0u) { bad = C5R_BFULL; if (!g_ngf_c5_recyc) g_c5_nx--; else g_c5_xseq--; }
    else { X.b0 = bs; X.nb = cw->nb; mem_copy(&g_c5_b[bs], cw->b, (u64)cw->nb * sizeof(UdrBinding)); mem_copy(&g_c5_bsrc[bs], cw->src, (u64)cw->nb * 8); mem_copy(&g_c5_bsrn[bs], cw->srcn, (u64)cw->nb * 4); if (g_c5_bbz) mem_copy(&g_c5_bbz[bs], cw->bz, (u64)cw->nb * 2); if (g_c5_balt) { mem_copy(&g_c5_balt[bs], cw->alt, (u64)cw->nb * 4); mem_copy(&g_c5_bbase[bs], cw->bb, (u64)cw->nb * 8); } if (g_c5_bsn) mem_copy(&g_c5_bsn[bs], cw->sn, (u64)cw->nb * 4); if (g_nm_ba) { mem_copy(&g_nm_ba[bs], cw->na, (u64)cw->nb * 8); mem_copy(&g_nm_bl[bs], cw->nl, (u64)cw->nb * 4); } nm_rf_close_l(&g_c5_x[xs].rep, 0); X.rep = cw->rep; cw->rep = 0; g_c5_x[xs] = X; if (g_c5_xsh) g_c5_xsh[xs] = s->sh; xi = ((xg << 16) | xs) + 1; }
    if (g_ngf_cefill && !bad && bs != ~0u) w46_cf_commit(cw, bs, cw->nb); /* w46_m9_9 HOOK (one line, --ngf-cefill, dev, OFF) */
    if (w7on_ && !bad && bs != ~0u) w7_lc_put_l(cw, w7h_, bs, xs, &X, w7ih_);   /* audit w7 LATECHK */
    c5_unlock();
    if (bad) { c5_cnt(bad, 1); if (X.dg) g_c5_dg[X.dg - 1].reason = bad; return; }
    cw->cpdone = 1;   /* w60_193: the record carries the consolidation copies */
#if NGF_PROF
    __atomic_add_fetch(&g_w47_dp[26], __builtin_ia32_rdtsc() - p7d_, __ATOMIC_RELAXED);
#endif
    if (X.dg) g_c5_dg[X.dg - 1].xi = xi;
    c5_cnt(C5R_REC, 1);
    ngf_xi_set(xi);
}
/* an explicit depth / stencil operation (nsh class 2: DB render control). Clears become records (kind 3): a depth-only pass on the
   target's attachment (twin or registered image) and CLEAR_ATTACHMENTS over the draw's scissor (PS4 DB clears cover only the
   pixels the draw covers). Copies / resummarize are counted. */
static void c5_clear(const NgfSt *s) {
    const NgfTs *t = &s->ts; C5Dg D; h_memset(&D, 0, sizeof D); D.kind = 3; D.dep = s->depth; for (u32 i = 0; i < 4; i++) D.st[i] = -2;
    u32 ops = t->dop & 0x1F, bad = 0; NgfX X; h_memset(&X, 0, sizeof X); X.ep = (u32)g_c5_ep; X.pw = X.ph = 1u << 16;
    u32 want = t->d_kind == NGF_DK_D16 ? UDR_FMT_D16_UNORM : t->d_kind == NGF_DK_D32S8 ? UDR_FMT_D32_FLOAT_S8_UINT : 0;
    if (!(ops & (NGF_DOP_DCLEAR | NGF_DOP_SCLEAR)) || (ops & ~(u32)(NGF_DOP_DCLEAR | NGF_DOP_SCLEAR)) || !want || !s->depth) bad = C5R_XOP;
    u32 ax = 0, ay = 0;
    if (!bad) { u32 id = 0, fmt = 0, w = 0, h = 0; int st = -1;   /* the size: the registered image's (the clear has no colour target) */
        if (s->vp_set) { float sx = nsh_f(s->vp_scale[0]), sy = nsh_f(s->vp_scale[1]); float r_ = nsh_f(s->vp_off[0]) + (sx < 0 ? -sx : sx), b_ = nsh_f(s->vp_off[1]) + (sy < 0 ? -sy : sy);   /* n442: the area the clear covers */
            if (r_ >= 1 && r_ <= 16384 && b_ >= 1 && b_ <= 16384) { ax = (u32)(r_ + 0.999f); ay = (u32)(b_ + 0.999f); } }
        if ((s->scr[2] || s->scr[3]) && (i32)s->scr[2] > 0 && (i32)s->scr[3] > 0) { if (ax > s->scr[2]) ax = s->scr[2]; if (ay > s->scr[3]) ay = s->scr[3]; }   /* n443: a viewport's guard margin is not drawn */
        if ((s->vpsc[2] || s->vpsc[3]) && (i32)s->vpsc[2] > 0 && (i32)s->vpsc[3] > 0) { if (ax > s->vpsc[2]) ax = s->vpsc[2]; if (ay > s->vpsc[3]) ay = s->vpsc[3]; }
        if (ngf_res_rt_image(s->depth, &id, &fmt, &w, &h, &st) && !(g_ngf_c5_dsize && n442_stale(w, h, ax, ay, s->dtw, s->dth, s->depth))) { X.pw = w; X.ph = h; }
        else { __atomic_add_fetch(&g_c5_clu_n[0], 1, __ATOMIC_RELAXED);
            /* w46_m9_21 R28 (--ngf-c5-clr-typed, dev, off): the buffer has no surface object -> the typed depth-target size (setDepthRenderTarget)
               sizes the clear; c5_depth below then makes / finds the buffer's twin by that size (X.pw stays 'no colour target') */
            if (g_ngf_c5_clrtyped && g_ngf_c5_dsize && s->dtw && s->dth && s->dtw <= 16384 && s->dth <= 16384) __atomic_add_fetch(&g_c5_clu_n[1], 1, __ATOMIC_RELAXED);
            else bad = C5R_XOP; } }
    if (!bad) { X.dep = c5_depth(s->depth, want, &X.pw, &X.ph, &bad, &D, ax, ay, s->dtw, s->dth); if (!bad) { w46_tsy_dlay(s->depth, s->dtm, s->dtw); X.twf = c5_twf(s->depth, X.dep); } }
    if (bad) { c5_cnt(bad, 1); D.reason = bad; c5_diag(&D); return; }
    c5_vpsc(s, &X); D.pw = X.pw; D.ph = X.ph;
    X.kind = 3; X.count = ops; X.pipe = ~0u; X.dyn.blend_const[0] = nsh_f(t->dclear); X.dyn.st_ref = t->sclear;
    D.reason = C5R_CLR; X.dg = c5_diag(&D); u32 xi = 0;
    c5_lock(); { u32 xg = 0, xs = c5_x_take(&xg); if (xs != ~0u) { nm_rf_close_l(&g_c5_x[xs].rep, 0); g_c5_x[xs] = X; xi = ((xg << 16) | xs) + 1; } } c5_unlock();
    if (!xi) { c5_cnt(C5R_XFULL, 1); return; }
    if (X.dg) g_c5_dg[X.dg - 1].xi = xi;
    c5_cnt(C5R_CLR, 1); ngf_xi_set(xi);
}
/* ---- C5 compute (w60_122, NGF_C5_RENDER.md s8). A dispatch (ngf.c K_DISPATCH, game thread) uses the typed compute state NgfCs decoded
   at setCsShader. The CS program goes through the SAME native path as VS / PS: nsh_prog_get (the player's own code), one base variant
   per (code, typed compute inputs) translated by the translation thread (gcn2spv native mode, stage UDRC_CS), then a SHAPED variant
   from this dispatch's descriptor words (nsh_shape_variant, as C4c does for draws). Its bindings are resolved from the CS user data
   (stage 0 user SGPRs) exactly as a draw's (nsh_dc_words + c5_bind). The compute pipeline is created on NGF's device through the IR
   (SHADER_CREATE + PIPELINE_CREATE, compute) the first time a shaped variant is used in the window. Dispatches are recorded and run
   only in the C5 window; outside it they only warm the translation (so frame N finds its programs ready). Nothing here reads PM4, a
   register or a command buffer. */
typedef struct { u32 var, pipe; } C5Cp;   /* shaped CS variant -> NGF pipeline id (0 = not made, ~0 failed) */
enum { C5_CP_N = 1024 };
static C5Cp g_c5_cp[C5_CP_N]; static u32 g_c5_ncp;
static u64 nsh_cs_vkey(const NshProg *pg, const NgfCs *k) {
    const u64 vbase = NSH_VER + 1000ull * (u64)g2s_native_guard + 100000ull * (u64)g2s_native_loopctl + 10000000ull * (u64)g2s_native_bias + 1000000000ull * (u64)g2s_invpos + 100000000000ull * (u64)g2s_native_spantab + 1000000000000ull * (u64)g2s_native_wext + 10000000000000ull * (u64)g2s_pkrtz + 100000000000000ull * (u64)g2s_native_sofs + 1000000000000000ull * (u64)g2s_native_pcf + 10000000000000000ull * G2S_N234_KEYBITS();   /* n234: gate bits (0 when all OFF) */   /* w4_shader S6: as ngf_shader.c (CS / tess / GS stage variants) */   /* w60_248 */   /* w60_218: + invariant position */
    u64 sig = nsh_m(nsh_m(nsh_m(0x5459435300ull, (u64)k->nvgpr | (u64)k->nuser << 16 | (u64)k->tidig << 24 | (u64)k->tgid << 28 | (u64)k->tgsize << 31),
                          (u64)k->lds_dw), (u64)k->threads[0] | (u64)k->threads[1] << 16 | (u64)k->threads[2] << 32);
    return nsh_m(nsh_m(nsh_m(vbase, pg->code_hash), sig), NSH_SHAPE_POLICY | 0x4353);
}
static int c5_cs_base(const NgfCs *k, u32 prog) {   /* the base CS variant (index), queued on first sight; -1 table full */
    const NshProg *pg = &g_nsh_prog[prog]; u64 vk = nsh_cs_vkey(pg, k); u32 vh;
    nsh_lock();
    int vx = nsh_var_find(vk, &vh);
    if (vx < 0) {
        NshReq *q = g_nsh_nvar < NSH_VAR_N - 1 && vh != ~0u ? (NshReq *)calloc(1, sizeof *q) : 0;
        if (q) {
            q->stage = UDRC_CS; q->prog = prog; q->ty = 1; q->ty_nvgpr = k->nvgpr; q->ty_nuser = k->nuser;
            q->cs_lds = k->lds_dw; q->cs_tidig = k->tidig; q->cs_tgid = k->tgid; q->cs_tgsize = k->tgsize; for (int i = 0; i < 3; i++) q->cs_thr[i] = k->threads[i];
            vx = (int)g_nsh_nvar++; NshVar *x = &g_nsh_var[vx]; mem_fill(x, 0, sizeof *x); x->key = vk; x->state = NV_QUEUED; x->stage = UDRC_CS; x->prog = prog; g_nsh_vidx[vh] = (u32)vx + 1;
            q->var = (u32)vx; q->var_key = vk; nsh_enqueue(q);
        }
    }
    nsh_unlock();
    return vx;
}
/* P1c-R R15 (--ngf-p1cr): pipeline caches as open-addressing tables. A missing entry is RESERVED (pending) under the lock before anything
   is created, so nothing is created that the cache cannot hold (over 3/4 full: refused and counted) and no thread makes a duplicate
   (another thread waits for the pending entry, bounded). */
enum { C5_CPH_N = 16384, C5_TPH_N = 4096 };
static struct { u32 var, pipe; } g_c5_cph[C5_CPH_N]; static u32 g_c5_ncph;   /* var + 1 (0 empty); pipe 0 pending, ~0 failed */
static u32 c5_cs_pipe_p1(u32 sv) {
    u64 t0 = 0; u32 slot = 0;
    for (;;) {
        c5_lock(); u32 i = (sv * 0x9E3779B1u) & (C5_CPH_N - 1), n = 0, hit = 0;
        for (; n < C5_CPH_N && g_c5_cph[i].var; n++, i = (i + 1) & (C5_CPH_N - 1)) if (g_c5_cph[i].var == sv + 1) { hit = 1; break; }
        if (hit) { u32 p = g_c5_cph[i].pipe; c5_unlock();
            if (p) return p == ~0u ? 0 : p;
            if (!t0) t0 = plat_ticks(); else if (plat_ticks() - t0 > plat_ticks_per_sec() * 5) { c5_cnt(C5R_P1PWT, 1); return 0; }
            Sleep(0); continue; }
        if (g_c5_ncph >= C5_CPH_N * 3 / 4) { c5_unlock(); c5_cnt(C5R_P1CPF, 1); return 0; }
        g_c5_cph[i].var = sv + 1; g_c5_cph[i].pipe = 0; g_c5_ncph++; slot = i; c5_unlock(); break; }
    const NshVar *x = &g_nsh_var[sv]; u32 pid = 0;
    if (x->words && x->nwords && x->nbind <= UDR_MAX_BINDINGS) {
        u32 sid = c5_new_id(); pid = sid ? c5_new_id() : 0;
        if (pid) {
            UdrShaderCreate sc = {sid, UDR_STAGE_CS, x->nwords}; nr_emit(UDR_OP_SHADER_CREATE, &sc, sizeof sc, x->words, 4ull * x->nwords);
            UdrPipelineCreate *pc = (UdrPipelineCreate *)calloc(1, sizeof *pc);
            if (pc) { pc->id = pid; pc->cs = sid; pc->push_bytes = 128; pc->nbind = x->nbind;
                for (u32 j = 0; j < x->nbind; j++) { pc->bind[j].binding = x->b_binding[j]; pc->bind[j].type = x->b_type[j]; pc->bind[j].stages = 1u << UDR_STAGE_CS; pc->bind[j].access = x->b_access[j]; }
                pc->nbind = nsh_bias_add(pc->bind, pc->nbind, 1u << UDR_STAGE_CS);
                nr_emit(UDR_OP_PIPELINE_CREATE, pc, sizeof *pc, 0, 0); free(pc); c5_cnt(C5R_CSPIPE, 1); }
            else { pid = 0; UdrDestroy dd = {sid}; nr_emit(UDR_OP_DESTROY, &dd, sizeof dd, 0, 0); }
        }
    }
    c5_lock(); g_c5_cph[slot].pipe = pid ? pid : ~0u; c5_unlock();
    return pid;
}
static u32 c5_cs_pipe(u32 sv) {   /* the NGF backend pipeline of a ready shaped CS variant (made on first use); 0 none */
    if (g_ngf_p1cr) return c5_cs_pipe_p1(sv);   /* P1c-R R15 */
    c5_lock(); for (u32 i = 0; i < g_c5_ncp; i++) if (g_c5_cp[i].var == sv) { u32 p = g_c5_cp[i].pipe; c5_unlock(); return p == ~0u ? 0 : p; } c5_unlock();
    const NshVar *x = &g_nsh_var[sv]; u32 pid = 0;
    if (x->words && x->nwords && x->nbind <= UDR_MAX_BINDINGS) {
        u32 sid = c5_new_id(); pid = sid ? c5_new_id() : 0;
        if (pid) {
            UdrShaderCreate sc = {sid, UDR_STAGE_CS, x->nwords}; nr_emit(UDR_OP_SHADER_CREATE, &sc, sizeof sc, x->words, 4ull * x->nwords);
            UdrPipelineCreate *pc = (UdrPipelineCreate *)calloc(1, sizeof *pc);
            if (pc) { pc->id = pid; pc->cs = sid; pc->push_bytes = 128; pc->nbind = x->nbind;
                for (u32 j = 0; j < x->nbind; j++) { pc->bind[j].binding = x->b_binding[j]; pc->bind[j].type = x->b_type[j]; pc->bind[j].stages = 1u << UDR_STAGE_CS; pc->bind[j].access = x->b_access[j]; }
                pc->nbind = nsh_bias_add(pc->bind, pc->nbind, 1u << UDR_STAGE_CS);
                nr_emit(UDR_OP_PIPELINE_CREATE, pc, sizeof *pc, 0, 0); free(pc); c5_cnt(C5R_CSPIPE, 1); }
            else pid = 0;
        }
    }
    c5_lock(); u32 i = 0; for (; i < g_c5_ncp; i++) if (g_c5_cp[i].var == sv) break;
    if (i < g_c5_ncp) { u32 p = g_c5_cp[i].pipe; c5_unlock(); return p == ~0u ? 0 : p; }   /* (another thread made it first: its pipeline is used; ours stays unused) */
    if (g_c5_ncp < C5_CP_N) { g_c5_cp[g_c5_ncp].var = sv; g_c5_cp[g_c5_ncp].pipe = pid ? pid : ~0u; g_c5_ncp++; }
    c5_unlock();
    return pid;
}
static u32 g_c5_cs_fail_var[16], g_c5_cs_nfail;   /* report: the failed CS variants (their translation reason) */
static void c5_cs_failnote(u32 v) { c5_lock(); int seen = 0; for (u32 i = 0; i < g_c5_cs_nfail; i++) if (g_c5_cs_fail_var[i] == v) seen = 1; if (!seen && g_c5_cs_nfail < 16) g_c5_cs_fail_var[g_c5_cs_nfail++] = v; c5_unlock(); }
static u32 ngf_c5_cfill(u64 off, u32 value, u32 bytes) {   /* w60_163: kind 5 = fill counters [off, off + bytes) with value */
    if (!g_ngf_c5_frame || g_c5_done || !g_c5_x || __atomic_load_n(&g_c5_cap, __ATOMIC_ACQUIRE) != 1) return 0;
    if ((off & 3) || off >= C5_CTR_BYTES || !bytes) { c5_cnt(C5R_CFBAD, 1); return 0; }
    NgfX X; h_memset(&X, 0, sizeof X); X.ep = (u32)g_c5_ep; X.kind = 5; X.pipe = ~0u; X.count = value; X.ioff = off; X.ibytes = (u32)(off + bytes > C5_CTR_BYTES ? C5_CTR_BYTES - off : bytes) & ~3u;
    u32 xi = 0; c5_lock(); { u32 xg = 0, xs = c5_x_take(&xg); if (xs != ~0u) { nm_rf_close_l(&g_c5_x[xs].rep, 0); g_c5_x[xs] = X; xi = ((xg << 16) | xs) + 1; } } c5_unlock();
    if (!xi) { c5_cnt(C5R_XFULL, 1); return 0; }
    c5_cnt(C5R_CFILL, 1); return xi;
}
static u32 ngf_c5_syncpt(u32 why) {   /* audit w9 WAITBAR (--ngf-wait-barrier, dev, OFF): kind 6 = a GPU ordering point of the game (why: 1 waitOnAddress, 2 fullBarrier, 3 surfaceSync, 4 flushCachesOrDbMeta, 5 writeEvent flush) */
    if (!g_ngf_c5_frame || g_c5_done || !g_c5_x || __atomic_load_n(&g_c5_cap, __ATOMIC_ACQUIRE) != 1) return 0;
    NgfX X; h_memset(&X, 0, sizeof X); X.ep = (u32)g_c5_ep; X.kind = 6; X.pipe = ~0u; X.count = why;
    u32 xi = 0; c5_lock(); { u32 xg = 0, xs = c5_x_take(&xg); if (xs != ~0u) { nm_rf_close_l(&g_c5_x[xs].rep, 0); g_c5_x[xs] = X; xi = ((xg << 16) | xs) + 1; } } c5_unlock();
    if (!xi) c5_cnt(C5R_XFULL, 1);
    return xi;
}
enum { W9_WD_N = 1024 };   /* audit w9 WDCHK (--ngf-wd-check, dev, OFF): recent writeData destinations (ring) */
static struct { u64 a; u32 n, ep; } g_w9_wdt[W9_WD_N]; static volatile u32 g_w9_wdh, g_w9_wdlk; static u64 g_w9_wdx[8]; static u32 g_w9_wdxn;
static void w9_wd_note(u64 a, u32 nb) {   /* game thread, at the writeData call */
    if (!a || !nb) return;
    __atomic_add_fetch(&g_w9_wd[0], 1, __ATOMIC_RELAXED);
    if (g_nm_niv) { int in = 0; c5_lock(); for (u32 i = nm_iv_first(a); i < g_nm_niv && g_nm_ivl[i] < a + nb; i++) if (g_nm_ivh[i] > a) { in = 1; break; } c5_unlock();
        if (in) __atomic_add_fetch(&g_w9_wd[3], 1, __ATOMIC_RELAXED); }
    while (__atomic_exchange_n(&g_w9_wdlk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    u32 h = g_w9_wdh; g_w9_wdt[h % W9_WD_N].a = a; g_w9_wdt[h % W9_WD_N].n = nb; g_w9_wdt[h % W9_WD_N].ep = (u32)g_c5_ep; __atomic_store_n(&g_w9_wdh, h + 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_w9_wdlk, 0, __ATOMIC_RELEASE);
}
static int w9_wd_hit(u64 a, u64 n, u32 ep) {   /* execution thread: [a, a + n) overlaps a destination noted in epoch ep or ep - 1 */
    if (!a || !n) return 0;
    u32 h = __atomic_load_n(&g_w9_wdh, __ATOMIC_ACQUIRE), m = h < W9_WD_N ? h : W9_WD_N;
    for (u32 k = 0; k < m; k++) { u32 q = (h - 1 - k) % W9_WD_N; u32 e = g_w9_wdt[q].ep; if (e != ep && e + 1 != ep) continue;
        if (g_w9_wdt[q].a < a + n && a < g_w9_wdt[q].a + g_w9_wdt[q].n) { if (g_w9_wdxn < 8) { int dup = 0; for (u32 z = 0; z < g_w9_wdxn; z++) if (g_w9_wdx[z] == g_w9_wdt[q].a) dup = 1; if (!dup) g_w9_wdx[g_w9_wdxn++] = g_w9_wdt[q].a; } return 1; } }
    return 0;
}
static void w9_wd_exec(const NgfX *X) {   /* audit w9 WDCHK: does this record read writeData'd memory? (count only) */
    u32 hb = 0;
    for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j; u64 a = g_nm_ba && g_nm_ba[i] ? g_nm_ba[i] : g_c5_bsrc[i], n = g_nm_ba && g_nm_ba[i] ? (g_nm_bl[i] & 0x7FFFFFFFu) : g_c5_bsrn[i];
        if (w9_wd_hit(a, n, X->ep)) hb++; }
    if (X->ibase && X->ibytes && w9_wd_hit(X->ibase, X->ibytes, X->ep)) hb++;
    if (hb) { g_w9_wd[1]++; g_w9_wd[2] += hb; }
}
/* REGRESSION GUARD UI2: menu background drops for a frame. Cause: pipeline published before its create info. Fixed: n220. Check menu_sam before changing this (guards.py). */
static int w9_x_stor(const NgfX *X) {   /* audit w9 WAITBAR: the record may write memory through a shader (storage buffer / image written or atomic) */
    const UdrPipelineCreate *pc = 0;
    if (X->kind <= 2 && !X->irp && X->pipe < NSH_PIPE_N) pc = g_nsh_pipe[X->pipe].xpc ? g_nsh_pipe[X->pipe].xpc : g_nsh_pipe[X->pipe].pc;
    for (u32 j = 0; j < X->nb; j++) { const UdrBinding *b = &g_c5_b[X->b0 + j]; if (b->type != UDR_BIND_STORAGE_BUFFER && b->type != UDR_BIND_STORAGE_IMAGE) continue;
        if (!pc) return 1;   /* no pipeline description (tessellation / IR pipelines): the conservative reading */
        for (u32 d = 0; d < pc->nbind && d < UDR_MAX_BINDINGS; d++) if (pc->bind[d].binding == b->binding) { u32 ac = pc->bind[d].access; if (!ac || (ac & (UDR_ACCESS_WRITE | UDR_ACCESS_ATOMIC))) return 1; break; } }
    return 0;
}
/* w46_m9_20 --ngf-x-rtfill: EXPERIMENTAL PROOF for inventory R3 (not a fix, never part of a checkpoint). A dispatch with exactly one written buffer whose address is a registered
   render target's memory, and whose one read-only buffer holds a uniform pattern, is taken as a uniform fill of that target: the image is cleared to the pattern after the dispatch.
   Reads the dispatch's own buffer descriptions and the pattern memory. No shader identity, no constant. Proves or refutes 'the target image misses the game's compute fill'. */
static float c5_xrf_half(u32 h) { u32 s = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023; float v; if (!e) v = (float)m / 16777216.0f; else if (e == 31) v = 65504.0f; else { v = 1.0f + (float)m / 1024.0f; int k = (int)e - 15; while (k > 0) { v *= 2; k--; } while (k < 0) { v *= 0.5f; k++; } } return s ? -v : v; }
static void c5_xrf_test(NgfX *X, u32 wn, u64 wbase, u32 rn, u64 rbase, u64 rbytes) {
    if (wn != 1) return; nsh_add(&g_c5_xrf_n[0], 1);
    u32 id = 0, fmt = 0, w = 0, h = 0; int st = 0; if (!ngf_res_rt_image(wbase, &id, &fmt, &w, &h, &st) || !id) return;
    nsh_add(&g_c5_xrf_n[1], 1);
    u32 el = fmt == UDR_FMT_R16G16B16A16_FLOAT ? 8 : (fmt == UDR_FMT_R8G8B8A8_UNORM || fmt == UDR_FMT_R8G8B8A8_SRGB || fmt == UDR_FMT_B8G8R8A8_UNORM || fmt == UDR_FMT_B8G8R8A8_SRGB) ? 4 : 0;
    if (!el) { nsh_add(&g_c5_xrf_n[4], 1);
        { u32 k = 0; for (; k < 8 && g_c5_xrf_f[k][3]; k++) if (g_c5_xrf_f[k][0] == fmt && g_c5_xrf_f[k][1] == w && g_c5_xrf_f[k][2] == h) break;   /* w46_m9_22: which format / size (first 8 kinds) */
            if (k < 8) { g_c5_xrf_f[k][0] = fmt; g_c5_xrf_f[k][1] = w; g_c5_xrf_f[k][2] = h; g_c5_xrf_f[k][3]++; } }   /* no lock: a diagnostic count, a lost increment is acceptable */
        return; }
    u64 n = rbytes > 4096 ? 4096 : rbytes; n -= n % el;
    if (rn != 1 || n < el || !nsh_rd_ok(rbase, n)) { nsh_add(&g_c5_xrf_n[3], 1); return; }
    const u8 *p = (const u8 *)rbase; for (u64 i = el; i < n; i++) if (p[i] != p[i % el]) { nsh_add(&g_c5_xrf_n[3], 1); return; }
    if (el == 8) { const u16 *q = (const u16 *)p; for (u32 i = 0; i < 4; i++) X->xf_col[i] = c5_xrf_half(q[i]); }
    else { int bgr = fmt == UDR_FMT_B8G8R8A8_UNORM || fmt == UDR_FMT_B8G8R8A8_SRGB; for (u32 i = 0; i < 4; i++) X->xf_col[i] = (float)p[(bgr && i < 3) ? 2 - i : i] / 255.0f; }
    X->xf_img = id; nsh_add(&g_c5_xrf_n[2], 1);
}
/* n322 FILL IDENTITY (dev candidate, 23 Dec; user reports D8 + Dr Hill book: the dialogue cards are never cleared; E6 history: the card is "cleared every frame by
   the fill-from-pattern compute" that writes its memory AS A BUFFER). The game fills memory with a compute dispatch: one written buffer, one read-only buffer holding
   the pattern. NGF runs the dispatch into its buffer span of that address; an IMAGE that owns the same memory (a registered render target, a C5 alias) never saw the
   fill. Rule, for every dispatch (no shader identity, no address, no constant): when the one written buffer starts at memory an image owns, covers that image, and
   the pattern is uniform per texel, the image is cleared to the pattern right after the dispatch, in submission order - the registered image now, and at execution the
   image that wrote that memory last when it is another one (an alias). Nothing is cleared that the game does not fill. Not applied (counted by case): pattern not
   uniform / not readable, a format whose non-zero pattern has no colour conversion here, a fill smaller than the surface, a volume, a depth format. */
static volatile u32 g_n322_fill = 1; static volatile u64 g_n322_c[12];
typedef struct { u64 base, cs, bytes; u32 fmt, w, h, why, n, f0, f1, pat; } N322K; static N322K g_n322_k[64]; static u32 g_n322_kn;
static void n322_note(u64 base, u64 cs, u64 bytes, u32 fmt, u32 w, u32 h, u32 why, u32 pat) {
    c5_lock(); u32 n = g_n322_kn, i = 0; for (; i < n; i++) if (g_n322_k[i].base == base && g_n322_k[i].cs == cs && g_n322_k[i].why == why && g_n322_k[i].fmt == fmt && g_n322_k[i].w == w && g_n322_k[i].h == h) break;
    if (i == n && n < 64) { N322K *k = &g_n322_k[n]; k->base = base; k->cs = cs; k->bytes = bytes; k->fmt = fmt; k->w = w; k->h = h; k->why = why; k->n = 0; k->f0 = (u32)g_c5_ep; k->pat = pat; g_n322_kn = n + 1; }
    if (i < 64) { g_n322_k[i].n++; g_n322_k[i].f1 = (u32)g_c5_ep; } c5_unlock(); }
static float n322_lin(float v) { if (v <= 0.04045f) return v / 12.92f; float x = (v + 0.055f) / 1.055f, r = 1.0f; for (int i = 0; i < 14; i++) { float r4 = r * r * r * r; r = (4.0f * r + x / r4) / 5.0f; } return x * x * r * r; }   /* sRGB -> linear: x^2.4 = x^2 * (x^0.2)^2, the fifth root by Newton (no libm here) */
static int n322_color(u32 fmt, const u8 *p, float *c) {   /* one texel of the pattern as a clear colour; 0 = no conversion for this format */
    c[0] = c[1] = c[2] = c[3] = 0;
    if (fmt == UDR_FMT_R16G16B16A16_FLOAT) { const u16 *q = (const u16 *)p; for (u32 i = 0; i < 4; i++) c[i] = c5_xrf_half(q[i]); return 1; }
    if (fmt == UDR_FMT_R16G16_FLOAT) { const u16 *q = (const u16 *)p; c[0] = c5_xrf_half(q[0]); c[1] = c5_xrf_half(q[1]); return 1; }
    if (fmt == UDR_FMT_R16_FLOAT) { const u16 *q = (const u16 *)p; c[0] = c5_xrf_half(q[0]); return 1; }
    if (fmt == UDR_FMT_R32_FLOAT || fmt == UDR_FMT_R32G32_FLOAT || fmt == UDR_FMT_R32G32B32A32_FLOAT) { u32 nc = fmt == UDR_FMT_R32_FLOAT ? 1 : fmt == UDR_FMT_R32G32_FLOAT ? 2 : 4; mem_copy(c, p, nc * 4); return 1; }
    if (fmt == UDR_FMT_R8G8B8A8_UNORM || fmt == UDR_FMT_B8G8R8A8_UNORM || fmt == UDR_FMT_R8G8B8A8_SRGB || fmt == UDR_FMT_B8G8R8A8_SRGB) { int bgr = fmt == UDR_FMT_B8G8R8A8_UNORM || fmt == UDR_FMT_B8G8R8A8_SRGB, sr = fmt == UDR_FMT_R8G8B8A8_SRGB || fmt == UDR_FMT_B8G8R8A8_SRGB;
        for (u32 i = 0; i < 4; i++) { float v = (float)p[(bgr && i < 3) ? 2 - i : i] / 255.0f; c[i] = (sr && i < 3) ? n322_lin(v) : v; } return 1; }
    if (fmt == UDR_FMT_R8_UNORM) { c[0] = (float)p[0] / 255.0f; return 1; }
    if (fmt == UDR_FMT_R8G8_UNORM) { c[0] = (float)p[0] / 255.0f; c[1] = (float)p[1] / 255.0f; return 1; }
    if (fmt == UDR_FMT_R16_UNORM) { const u16 *q = (const u16 *)p; c[0] = (float)q[0] / 65535.0f; return 1; }
    return 0; }
/* n323: the game's fill dispatch as it is bound (E6 history, reference only: pattern buffer P, destination D, constants K = {dword count, index mask}; the
   destination gets P[i & mask] for i < count). Recognised by SHAPE, not by its code: one written buffer; either ONE read-only buffer = the pattern (n322), or TWO
   small read-only buffers where exactly one reads as {count, mask} (mask = 2^k - 1 <= 63, count > 0) and the other holds mask + 1 equal dwords. */
/* n325 (diagnostic, 23 Dec): BUFFER / IMAGE CENSUS. Every storage buffer a dispatch binds is compared with the memory C5 renders / stores to (the last-writer
   list). Kinds: 1 a WRITTEN buffer starts at such an image and the dispatch writes 2 or more buffers (the fill test only judges one-written-buffer dispatches);
   2 a written buffer starts BEFORE such an image and reaches into it; 3 a written buffer starts INSIDE one; 4 a READ-ONLY buffer starts at one (the kernel reads as
   bytes what was drawn - GPU data that is never in game memory); 5 a read-only buffer overlaps one in another way. Counted and tabled per (kind, image memory,
   kernel); nothing acts on it. */
typedef struct { u64 base, cs, lo, n; u32 kind, cnt, f0, f1, id; } N325S; static N325S g_n325_s[48]; static u32 g_n325_ns; static volatile u64 g_n325_c[8];
static void n325_put(u32 kind, u64 base, u32 id, u64 cs, u64 lo, u64 n) {
    __atomic_add_fetch(&g_n325_c[kind], 1, __ATOMIC_RELAXED);
    c5_lock(); u32 m = g_n325_ns, i = 0; for (; i < m; i++) if (g_n325_s[i].kind == kind && g_n325_s[i].base == base && g_n325_s[i].cs == cs) break;
    if (i == m && m < 48) { N325S *e = &g_n325_s[m]; e->base = base; e->cs = cs; e->lo = lo; e->n = n; e->kind = kind; e->cnt = 0; e->f0 = (u32)g_c5_ep; e->id = id; g_n325_ns = m + 1; }
    if (i < 48) { g_n325_s[i].cnt++; g_n325_s[i].f1 = (u32)g_c5_ep; } else __atomic_add_fetch(&g_n325_c[7], 1, __ATOMIC_RELAXED);
    c5_unlock(); }
static void n325_span(u64 cs, u64 lo, u64 n, int written, u32 wn) {
    if (!lo || n < 16) return; __atomic_add_fetch(&g_n325_c[0], 1, __ATOMIC_RELAXED); u64 hi = lo + n, hb[5], below = 0; u32 hid[5], hk[5], nh = 0, bid = 0;
    c5_lock();
    for (u32 i = 0; i < g_c5_nlw; i++) { u64 b = g_c5_lw[i].base; if (!b) continue;   /* the address test first, the liveness test only for a candidate */
        if (b == lo) { if ((written && wn < 2) || nh >= 4 || !c5_live(b, &g_c5_lw[i].seq)) continue; hb[nh] = b; hid[nh] = g_c5_lw[i].id; hk[nh++] = written ? 1u : 4u; }
        else if (b > lo && b < hi) { if (nh >= 4 || !c5_live(b, &g_c5_lw[i].seq)) continue; hb[nh] = b; hid[nh] = g_c5_lw[i].id; hk[nh++] = written ? 2u : 5u; }
        else if (b < lo && b > below && c5_live(b, &g_c5_lw[i].seq)) { below = b; bid = g_c5_lw[i].id; } }
    c5_unlock();
    if (below) { u32 id = 0, fmt = 0, w = 0, h = 0; int st = 0;   /* the nearest rendered-to image below the buffer: does its memory reach the buffer's start? (size from the registry image) */
        if (ngf_res_rt_image(below, &id, &fmt, &w, &h, &st) && id) { u64 sz = (u64)w * h * (u64)udr_format_bytes(fmt); if (sz && lo < below + sz) { hb[nh] = below; hid[nh] = bid; hk[nh++] = written ? 3u : 5u; } } }
    for (u32 q = 0; q < nh; q++) { n325_put(hk[q], hb[q], hid[q], cs, lo, n); if (hk[q] >= 2) n324_watch2(hb[q], hid[q], lo); } }   /* n326: the ORDER trace follows these images too */
static volatile u64 g_n323_c[8];
static volatile u64 g_n326_c[8];   /* n326 COVERED IMAGES: 0 found inside a zero fill and recorded, 1 no registry image at the address, 2 not fully covered / depth / block format, 3 more than three, 4 clears executed (registry image), 5 clears executed (last-writer alias) */
static int n324_sig(u64 code, u32 *nd, u64 *hh) {   /* 0 unknown / unreadable, 1 = the 12-dword copy, 2 = the 27-dword value fill, 3 = the 18-dword pattern fill */
    *nd = 0; *hh = 0; if (!code || !nsh_rd_ok(code, 4)) return 0; u32 n = 0; for (; n < 1024; n++) { if (!nsh_rd_ok(code + 4ull * n, 4)) return 0; if (*(const u32 *)(code + 4ull * n) == 0xBF810000u) { n++; break; } } if (n >= 1024 && *(const u32 *)(code + 4ull * 1023) != 0xBF810000u) return 0;
    const u8 *c = (const u8 *)code; u64 h = 0xcbf29ce484222325ull; for (u32 i = 0; i < 4 * n; i++) h = (h ^ c[i]) * 0x100000001b3ull; *nd = n; *hh = h;
    return (n == 12 && h == 0x9e7c4b6c7eda7041ull) ? 1 : (n == 27 && h == 0xa55a26d3b5a7ba20ull) ? 2 : (n == 18 && h == 0x8ff4a5ff123dd4f8ull) ? 3 : (n == 12 && h == 0x4041d224051d0872ull) ? 4 : 0; }   /* n325: 4 = the value fill from a parameter buffer. Read from this build's own listing of the game's kernel (q23i_menu_sam, --ngf-diag-spvdump): i = group * 64 + thread; if i < destination records: destination[i] = the FIRST dword of the read-only buffer in s[4:7]; the destination is the buffer in s[0:3]. Its other 12 bytes are never read */
static void n324_sig_say(u64 cs) { static u64 s_c[16]; static volatile u32 s_n; u32 n = s_n; if (n > 16) n = 16; for (u32 i = 0; i < n; i++) if (s_c[i] == cs) return; u32 i = __atomic_fetch_add(&s_n, 1, __ATOMIC_RELAXED); if (i >= 16) return; s_c[i] = cs;
    u32 nd = 0; u64 hh = 0; int k = n324_sig(cs, &nd, &hh); say("  n324 KERNEL "); say_hex(cs); say(": "); say_dec(nd); say(" dwords, code hash "); say_hex(hh); say(k == 1 ? " = the block copy" : k == 2 ? " = the value fill" : k == 3 ? " = the pattern fill" : k == 4 ? " = the value fill from a parameter buffer (every record gets the buffer's first dword)" : " = not a known kernel"); say("\n"); }
static void n323_detail(u64 cs, u32 gx, u64 wb, u64 wz, u32 fmt, u32 w, u32 h, u32 why, u32 rn, const u64 *rb, const u64 *rz, u32 nub, u64 ub, u64 uz) {
    static u64 s_k[24][2]; static volatile u32 s_n; u32 n = s_n, c = 0; if (n > 24) n = 24; for (u32 i = 0; i < n; i++) if (s_k[i][0] == cs && s_k[i][1] == why) c++; if (c >= 3) return;
    u32 i = __atomic_fetch_add(&s_n, 1, __ATOMIC_RELAXED); if (i >= 24) return; s_k[i][0] = cs; s_k[i][1] = why;
    say("  n323 FILLDETAIL: dispatch "); say_hex(cs); say(" groups "); say_dec(gx); say(" writes "); say_hex(wb); say(" + "); say_dec((i64)wz); say(" (image "); say_dec(w); say("x"); say_dec(h); say(" fmt "); say_dec(fmt); say(") case "); say_dec(why); say(" flip "); say_dec((i64)g_c5_ep); say("; read-only storage buffers "); say_dec(rn);
    for (u32 k = 0; k < rn && k < 4; k++) { say(" ["); say_hex(rb[k]); say(" + "); say_dec((i64)rz[k]); u64 m = rz[k] > 32 ? 32 : rz[k]; if (m >= 4 && nsh_rd_ok(rb[k], m)) { say(" :"); for (u64 q = 0; q + 4 <= m; q += 4) { say(" "); say_hex(*(const u32 *)(rb[k] + q)); } } else say(" not readable"); say("]"); }
    say("; uniform buffers "); say_dec(nub); if (nub) { say(" ["); say_hex(ub); say(" + "); say_dec((i64)uz); u64 m = uz > 32 ? 32 : uz; if (m >= 4 && nsh_rd_ok(ub, m)) { say(" :"); for (u64 q = 0; q + 4 <= m; q += 4) { say(" "); say_hex(*(const u32 *)(ub + q)); } } say("]"); }
    say("\n"); }
static void n322_fill_test(NgfX *X, u64 cs, u32 gx, u32 wn, u64 wbase, u64 wbytes, u32 rn, const u64 *rb, const u64 *rz, u32 nub, u64 ub, u64 uz) {
    if (wn != 1 || !wbase) return; __atomic_add_fetch(&g_n322_c[0], 1, __ATOMIC_RELAXED);
    u32 id = 0, fmt = 0, w = 0, h = 0, ali = 0, vol = 0; int st = 0; int reg = ngf_res_rt_image(wbase, &id, &fmt, &w, &h, &st) && id;
    if (!reg) { id = 0; c5_lock(); for (u32 i = g_c5_nca; i-- > 0; ) { const C5Ca *a = &g_c5_ca[i]; if (a->base != wbase) continue; if (a->d) { vol = 1; continue; } ali = a->id; fmt = a->fmt; w = a->w; h = a->h; break; } c5_unlock(); }
    if (!reg && !ali) { if (vol) { __atomic_add_fetch(&g_n322_c[6], 1, __ATOMIC_RELAXED); n322_note(wbase, cs, wbytes, 0, 0, 0, 6, 0); n323_detail(cs, gx, wbase, wbytes, 0, 0, 0, 6, rn, rb, rz, nub, ub, uz); } else __atomic_add_fetch(&g_n322_c[7], 1, __ATOMIC_RELAXED); return; }
    __atomic_add_fetch(&g_n322_c[reg ? 1 : 2], 1, __ATOMIC_RELAXED);
    if (!reg || c5_lw_has(wbase)) { n324_watch(wbase, reg ? id : ali); n324_sig_say(cs); }
    if (reg && !c5_lw_has(wbase)) { __atomic_add_fetch(&g_n322_c[11], 1, __ATOMIC_RELAXED); return; }   /* the image at this memory was never a render / storage target (a texture the game uploads): its content comes from the game's memory, not from here (counted, not tabled) */
    #define N323_NO(why_, ci_, pat_) do { __atomic_add_fetch(&g_n322_c[ci_], 1, __ATOMIC_RELAXED); n322_note(wbase, cs, wbytes, fmt, w, h, why_, pat_); n323_detail(cs, gx, wbase, wbytes, fmt, w, h, why_, rn, rb, rz, nub, ub, uz); return; } while (0)
    u32 el = (u32)udr_format_bytes(fmt); int dep = fmt == UDR_FMT_D16_UNORM || fmt == UDR_FMT_D32_FLOAT || fmt == UDR_FMT_D32_FLOAT_S8_UINT || fmt == UDR_FMT_D16_UNORM_S8_UINT;
    if (!el || el > 16 || dep) N323_NO(4, 5, 0);
    u8 tx[16]; int zero = 1; u64 fill = wbytes;   /* fill: the bytes the dispatch writes from the start of the buffer */
    u32 sgn_ = 0; u64 sgh_ = 0; int sg_ = rn == 1 ? n324_sig(cs, &sgn_, &sgh_) : 0;
    if (rn == 1 && sg_ == 4) {   /* n325: the value-fill kernel - every record of the destination gets the first dword of its small read-only buffer */
        if (rz[0] < 4 || !nsh_rd_ok(rb[0], 4)) N323_NO(3, 4, 0);
        u32 val = *(const u32 *)rb[0]; u64 nd = (u64)gx * 64; if (wbytes / 4 < nd) nd = wbytes / 4; fill = nd * 4;
        if (el % 4 == 0) { for (u32 i = 0; i < el; i++) tx[i] = (u8)(val >> (8 * (i & 3))); }
        else { const u8 *vb = (const u8 *)&val; for (u32 i = 1; i < 4; i++) if (vb[i] != vb[i % el]) N323_NO(2, 3, val); for (u32 i = 0; i < el; i++) tx[i] = vb[i]; }   /* a texel shorter than the dword: uniform only when the dword repeats it */
        zero = !val; __atomic_add_fetch(&g_n323_c[2], 1, __ATOMIC_RELAXED); }
    else if (rn == 1) {
        u64 n = rz[0]; if (n > 4096) N323_NO(7, 3, (u32)n);   /* a source longer than a pattern: a copy, not a fill */
        if (!n || !nsh_rd_ok(rb[0], n)) N323_NO(3, 4, 0);
        const u8 *p = (const u8 *)rb[0]; int uni = 1;
        if (n >= el) { for (u64 i = 0; i < n; i++) { if (p[i]) zero = 0; if (i >= el && p[i] != p[i % el]) { uni = 0; break; } } for (u32 i = 0; i < el; i++) tx[i] = p[i]; }
        else if (el % (u32)n == 0) { for (u32 i = 0; i < el; i++) { tx[i] = p[i % n]; if (tx[i]) zero = 0; } }   /* a pattern shorter than one texel repeats inside it */
        else uni = 0;
        if (!uni) N323_NO(2, 3, 0);
        { u32 nd_ = 0; u64 hh_ = 0; if (n324_sig(cs, &nd_, &hh_) != 3 || rz[0] > 256) N323_NO(9, 3, zero ? 0u : 1u); }   /* n324: ONE read-only buffer is taken as a pattern only for the pattern-fill code itself; any other kernel's small buffer is its parameters, not a pattern (n322 / n323 cleared the 1920x1080 R8 target at 0x236668000 whenever kernel 0x24f261f00's 16 parameter bytes were all zero - not a proven fill) */
        __atomic_add_fetch(&g_n323_c[0], 1, __ATOMIC_RELAXED); }
    else if (rn == 2) { int hit = -1; u32 val = 0; u64 cnt = 0;
        for (int i = 0; i < 2; i++) { u64 ka = rb[i], kn = rz[i], pa = rb[1 - i], pn = rz[1 - i]; if (kn < 8 || kn > 64 || pn < 4 || pn > 4096 || !nsh_rd_ok(ka, 8)) continue;
            u32 c0 = ((const u32 *)ka)[0], mk = ((const u32 *)ka)[1]; if (!c0 || mk > 63 || (mk & (mk + 1)) || pn < 4ull * (mk + 1) || !nsh_rd_ok(pa, 4ull * (mk + 1))) continue;
            const u32 *pt = (const u32 *)pa; int eq = 1; for (u32 j = 1; j <= mk; j++) if (pt[j] != pt[0]) { eq = 0; break; } if (!eq) continue;
            if (hit >= 0) { hit = -2; break; } hit = i; val = pt[0]; cnt = c0; }
        if (hit == -2) N323_NO(3, 4, 2);   /* both readings fit: ambiguous */
        if (hit < 0) N323_NO(rz[0] > 4096 || rz[1] > 4096 ? 7 : 2, 3, 0);
        u64 nd = cnt; if ((u64)gx * 64 < nd) nd = (u64)gx * 64; if (wbytes / 4 < nd) nd = wbytes / 4; fill = nd * 4;
        if (el % 4 == 0) { for (u32 i = 0; i < el; i++) tx[i] = (u8)(val >> (8 * (i & 3))); }
        else { const u8 *vb = (const u8 *)&val; for (u32 i = 1; i < 4; i++) if (vb[i] != vb[i % el]) N323_NO(2, 3, val); for (u32 i = 0; i < el; i++) tx[i] = vb[i]; }
        zero = !val; __atomic_add_fetch(&g_n323_c[1], 1, __ATOMIC_RELAXED); }
    else N323_NO(3, 4, rn);
    if (fill < (u64)w * h * el) N323_NO(5, 10, (u32)fill);   /* the fill is smaller than the surface: another layout of the memory, or a partial fill */
    float c[4] = {0, 0, 0, 0}; u32 pat = 0; mem_copy(&pat, tx, el < 4 ? el : 4);
    if (!zero && !n322_color(fmt, tx, c)) N323_NO(4, 5, pat);
    #undef N323_NO
    X->xf_mn = 0;
    if (zero) {   /* n326 COVERED IMAGES: the fill zeroes all of [wbase, wbase + fill); every other image C5 renders to whose memory lies inside it is zeroed on the console too (census n325: a 480x270 target inside the R8 target's memory) */
        u64 hi_ = wbase + fill, cb_[8]; u32 cn_ = 0;
        c5_lock(); for (u32 i = 0; i < g_c5_nlw && cn_ < 8; i++) { u64 b = g_c5_lw[i].base; if (b > wbase && b < hi_ && c5_live(b, &g_c5_lw[i].seq)) cb_[cn_++] = b; } c5_unlock();
        for (u32 q = 0; q < cn_; q++) { u32 id2 = 0, f2 = 0, w2 = 0, h2 = 0; int st2 = 0;
            if (!ngf_res_rt_image(cb_[q], &id2, &f2, &w2, &h2, &st2) || !id2) { __atomic_add_fetch(&g_n326_c[1], 1, __ATOMIC_RELAXED); continue; }
            u64 sz2 = (u64)w2 * h2 * (u64)udr_format_bytes(f2); int dp2 = f2 == UDR_FMT_D16_UNORM || f2 == UDR_FMT_D32_FLOAT || f2 == UDR_FMT_D32_FLOAT_S8_UINT || f2 == UDR_FMT_D16_UNORM_S8_UINT;
            if (!sz2 || dp2 || udr_format_bytes(f2) > 16 || cb_[q] + sz2 > hi_) { __atomic_add_fetch(&g_n326_c[2], 1, __ATOMIC_RELAXED); continue; }
            if (X->xf_mn >= 3) { __atomic_add_fetch(&g_n326_c[3], 1, __ATOMIC_RELAXED); continue; }
            X->xf_mb[X->xf_mn] = cb_[q]; X->xf_mi[X->xf_mn] = id2; X->xf_mn++; __atomic_add_fetch(&g_n326_c[0], 1, __ATOMIC_RELAXED);
            { static volatile u32 s_m; static u64 s_mb[16]; u32 m_ = s_m, sn_ = 0; if (m_ > 16) m_ = 16; for (u32 i = 0; i < m_; i++) if (s_mb[i] == cb_[q]) sn_ = 1;
              if (!sn_) { u32 i = __atomic_fetch_add(&s_m, 1, __ATOMIC_RELAXED); if (i < 16) { s_mb[i] = cb_[q]; say("  n326 COVERED: the zero fill of "); say_hex(wbase); say(" + "); say_dec((i64)fill); say(" by dispatch "); say_hex(cs); say(" also covers image "); say_dec(id2); say(" at "); say_hex(cb_[q]); say(" "); say_dec(w2); say("x"); say_dec(h2); say(" fmt "); say_dec(f2); say(" -> cleared with it, first at flip "); say_dec((i64)g_c5_ep); say("\n"); } } } } }
    for (u32 i = 0; i < 4; i++) X->xf_col[i] = c[i];
    X->xf_img = reg ? id : 0; X->xf_base = wbase; X->xf_fmt = fmt; X->xf_zero = zero ? 1u : 0u;
    n322_note(wbase, cs, wbytes, fmt, w, h, reg ? 0 : 1, pat); n323_fb_add(wbase);
    { static volatile u32 s_l; static u64 s_b[16]; u32 q = s_l, seen = 0; if (q > 16) q = 16; for (u32 i = 0; i < q; i++) if (s_b[i] == wbase) seen = 1;
      if (!seen) { u32 i = __atomic_fetch_add(&s_l, 1, __ATOMIC_RELAXED); if (i < 16) { s_b[i] = wbase; say("  n322 FILL: dispatch "); say_hex(cs); say(" fills "); say_hex(wbase); say(" + "); say_dec((i64)fill); say(" bytes with a uniform pattern (first word "); say_hex(pat); say(rn == 2 ? ", pattern + constants buffers) = " : sg_ == 4 ? ", value-fill kernel: first dword of its parameter buffer) = " : ", one pattern buffer) = ");
        say(reg ? "registered image " : "C5 alias "); say_dec((i64)(reg ? id : ali)); say(" "); say_dec(w); say("x"); say_dec(h); say(" fmt "); say_dec(fmt); say(" -> cleared after the dispatch, first at flip "); say_dec((i64)g_c5_ep); say("\n"); } } }
}
/* w47 R1 (--ngf-mem-reloc N, dev, default OFF; user approval 10.45, 9 Dec 2026): the game's loading-time GPU block copies at their DECLARED size.
   The game moves blocks of its streamed pool with one compute shader (code hash below; read from the game's own code in run p34a: thread
   index -> compare against its bound -> typed 16-byte load from binding 0 at that index -> store to binding 1 at the SAME index). NGF bound
   both sides at C5_BUF_CAP (16,777,216 B), so everything beyond 16 MB of a larger job was never copied (P32: 14+ jobs per run of 16.8-108.6 MB).
   N = 1: such a dispatch is recorded as consecutive dispatches of the same shader, each over at most C5_BUF_CAP of source and destination
   (bases advanced by the same offset, group count = the part's bytes / bytes per group). Exactly equivalent for a same-index copy; every
   part goes through the EXISTING binding, span, ordering and write-back path, in submission order, inside the same command list.
   Gate: the code hash is in the verified list AND the record has exactly one read-only and one written storage buffer above the cap, of
   equal size and stride, a one-dimensional dispatch whose group count matches size / (64 * stride). Anything else is left alone and counted.
   Overlapping source / destination (never seen in 42 logged pairs): parts run from the far end when the destination is above the source.
   N = 2: measurement only (no change to what is recorded): the jobs are listed and compared, as the control of a with / without test.
   Verification (both modes): after a job's frame completed on the GPU (+4 frames) and again 32 frames later, source and destination are
   compared in GAME memory per 4 KB page, split at 16 MB -> one log line per job and check. Game memory is only read.
   The translated module of the shader is written once to captures/ngf_reloc_cs.spv (measurement).
   Native: inputs are the game's buffer descriptors and dispatch arguments; nothing from E6, no command or memory model. */
enum { W47_RL_N = 128, W47_RL_PG = 4096 };
static const u64 g_w47_rl_hash[] = { 0x778b36f310eb66caull };
typedef struct { u64 src, dst, n; u32 per, ovl; } W47RlJ;
enum { W47_RL_PAR = 64, W47_RS_N = 512, W47_RS_MAX = 1 << 20 };   /* R3: 64 pending copies (was 12) */
typedef struct { u64 src, dst, n, np; u8 *pg, *sw; u32 nsw, said, nrd; u32 *hs, *sh;   /* R3: sw = page written again by a later small copy of the same shader; nrd = chained pages whose pending source was not readable at issue */ u64 pd[W47_RL_PAR], ps[W47_RL_PAR], pn[W47_RL_PAR], c0[10], y0[8], y1[8]; u32 ep, st, nch, nrec, ovl, age, cf, rb, wb, ev, npar, parov, nosrc, nomem, unr, ser[2], lvd[2], lvm[2], lvf[2]; } W47Rl;
/* R2: pg bit 0 = page matched once, bit 1 = matches now, bit 2 = its source was still on the GPU at issue (inside the destination of a copy not yet in game memory);
   sh = hash of the job's OWN source page at issue (the bytes the GPU consumes for a page that is not bit 2); pd / ps / pn = those pending copies (destination, source, bytes),
   nearest first, frozen at issue; hs = last hash of a never-matched destination page; c0 = NGF's own loss counters at issue; y0 / y1 = the game's sync calls at issue / 2 flips later;
   ser = marker serial of the earliest frame that can hold the job / of the frame after which its records were retired; lvm = pages not yet correct when the completion values of that serial were released. */
typedef struct { u64 src, dst, n; u32 h, ep, st, age; } W47Rs;   /* a copy of 16 MB or less of the same shader: counts only (st 1 = watched) */
static W47Rs g_w47_rs[W47_RS_N]; static u32 g_w47_rsn; static u64 g_w47_rsc[12], g_w47_rsb[2];   /* rsc: 0 issued, 1 bytes, 2 overwritten while watched, 3 source still on the GPU (not verified), 4 not readable, 5..9 arrived after +0 +1 +2 +3 +4 or more flips, 10 not arrived in 16 frames */
static int w47_rl_eq(u64 a, u64 b, u64 m) { const u8 *p = (const u8 *)a, *q = (const u8 *)b; u64 i = 0;
    for (; i + 8 <= m; i += 8) if (*(const u64 *)(p + i) != *(const u64 *)(q + i)) return 0;
    for (; i < m; i++) if (p[i] != q[i]) return 0;
    return 1; }
static u32 w47_rl_hash(u64 a, u64 m) { const u8 *p = (const u8 *)a; u64 h = 0x9E3779B97F4A7C15ull, i = 0;
    for (; i + 8 <= m; i += 8) h = (h ^ *(const u64 *)(p + i)) * 0x100000001B3ull;
    for (; i < m; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return (u32)(h ^ (h >> 32)); }
static u64 w47_rl_map(const W47Rl *e, u64 a, u64 m) {   /* the address whose bytes the GPU consumes for this source page: back through the copies still pending at issue */
    for (u32 k = 0; k < e->npar; k++) if (a >= e->pd[k] && a + m <= e->pd[k] + e->pn[k]) a = e->ps[k] + (a - e->pd[k]);
    return a; }
static void w47_rs_note(u64 src, u64 dst, u64 n);
static void w47_rl_ser(u32 s); static void w47_rl_upto(u32 v); static void w47_fu_frame(void);   /* ngf_geo.c */
static u32 g_w47_rll, g_w47_rln, g_w47_rldump; static W47Rl g_w47_rlj[W47_RL_N];
static int w47_rc_inrl(u64 a) { u32 n = __atomic_load_n(&g_w47_rln, __ATOMIC_ACQUIRE); if (n > W47_RL_N) n = W47_RL_N; for (u32 i = 0; i < n; i++) { const W47Rl *e = &g_w47_rlj[i]; if ((a >= e->src && a < e->src + e->n) || (a >= e->dst && a < e->dst + e->n)) return 1; } return 0; }   /* w47 gd3d */
static u64 g_w47_rlc[8];   /* R2: 6 = jobs without watch memory */ static u64 g_w47_rlc_pad;   /* 0 jobs, 1 parts asked, 2 parts recorded, 3 verified shader but another structure (left alone), 4 overlapping pairs, 5 jobs not listed (table full) */
static void w47_rl_frame(void);   /* ngf_geo.c */
static u32 ngf_c5_dispatch_1(const NgfSt *s, u32 gx, u32 gy, u32 gz, u64 rloff, u64 rllen);
static u32 ngf_c5_dispatch(const NgfSt *s, u32 gx, u32 gy, u32 gz) { return ngf_c5_dispatch_1(s, gx, gy, gz, 0, 0); }
static void w47_rl_words(u32 *w, u64 off, u64 len) {   /* one part: a storage-buffer descriptor above the cap -> base + off, len bytes */
    u64 sd = (w[1] >> 16) & 0x3FFF, b = (u64)w[0] | ((u64)(w[1] & 0xFFF) << 32), by = sd ? sd * (u64)w[2] : (u64)w[2];
    if (by <= C5_BUF_CAP) return;
    b += off; w[0] = (u32)b; w[1] = (w[1] & ~0xFFFu) | (u32)((b >> 32) & 0xFFF); w[2] = (u32)(sd ? len / sd : len);
}
static int w47_rl_job(const NgfSt *s, u32 gx, u32 gy, u32 gz, W47RlJ *J) {   /* 1 = this dispatch is a block copy above the cap of the verified shape */
    if (!g_ngf_c5_frame || g_c5_done || !g_c5_x || !g_nsh_on || gy != 1 || gz != 1 || !gx) return 0;
    if (__atomic_load_n(&g_c5_cap, __ATOMIC_ACQUIRE) != 1) return 0;   /* only inside the recording window */
    const NgfCs *k = &s->cs; if (!k->ok || !k->code || k->scratch) return 0;
    int pg = nsh_prog_get(k->code, (u32)g_nsh_flips + 1); if (pg < 0) return 0;
    { u64 h = g_nsh_prog[pg].code_hash; u32 hit = 0; for (u32 i = 0; i < sizeof g_w47_rl_hash / sizeof g_w47_rl_hash[0]; i++) if (h == g_w47_rl_hash[i]) hit = 1; if (!hit) return 0; }
    int vx = c5_cs_base(k, (u32)pg); if (vx < 0) return 0;
    u32 st = __atomic_load_n(&g_nsh_var[vx].state, __ATOMIC_ACQUIRE);
    if (st == NV_QUEUED) { c5_pw_wait(1, (u32)vx); st = __atomic_load_n(&g_nsh_var[vx].state, __ATOMIC_ACQUIRE); }
    if (st != NV_READY) return 0;
    const NshVar *x = &g_nsh_var[vx]; if (x->nbind > UDR_MAX_BINDINGS) return 0;
    const NgfStageUd *ud = &s->ud[0]; const NshProg *pp = &g_nsh_prog[x->prog];
    u64 a[2] = {0, 0}, n[2] = {0, 0}; u32 sdv[2] = {0, 0}, cnt[2] = {0, 0}, big = 0;
    for (u32 j = 0; j < x->nbind; j++) { const NshOrg *o = &x->org[j]; u32 w[8], ce = 0, rboff = 0; u64 rg = 0;
        int r = nsh_dc_words(ud, pp, o, w, &ce, &rg, &rboff);
        if ((r != DR_OK && r != DR_CE) || o->dwords < 4 || x->b_type[j] != UDR_BIND_STORAGE_BUFFER) continue;
        u64 sd = (w[1] >> 16) & 0x3FFF, b = (u64)w[0] | ((u64)(w[1] & 0xFFF) << 32), by = sd ? sd * (u64)w[2] : (u64)w[2];
        u32 wr = (x->b_access[j] & (UDR_ACCESS_WRITE | UDR_ACCESS_ATOMIC)) != 0; if (by > C5_BUF_CAP) big++; if (cnt[wr]++) continue;
        a[wr] = b; n[wr] = by; sdv[wr] = (u32)sd; }
    if (!big) { if (cnt[0] == 1 && cnt[1] == 1 && n[0] == n[1] && n[0]) w47_rs_note(a[0], a[1], n[0]); return 0; }   /* a job of 16 MB or less: the existing path already copies all of it; R2: counted and watched (nothing changed) */
    u64 per = 64ull * sdv[0];
    if (big != 2 || cnt[0] != 1 || cnt[1] != 1 || n[0] != n[1] || sdv[0] != sdv[1] || !sdv[0] || (C5_BUF_CAP % per) || (u64)(gx - 1) * per >= n[0] || n[0] > (u64)gx * per) { __atomic_add_fetch(&g_w47_rlc[3], 1, __ATOMIC_RELAXED); return 0; }
    if (!__atomic_exchange_n(&g_w47_rldump, 1, __ATOMIC_ACQ_REL) && x->words && x->nwords) { char p[600]; Sb sb = {p, 0, sizeof p - 1}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_reloc_cs.spv"); p[sb.n] = 0; nsh_file_write2(p, x->words, (u64)x->nwords * 4, 0, 0); }
    J->src = a[0]; J->dst = a[1]; J->n = n[0]; J->per = (u32)per; J->ovl = a[0] < a[1] + n[0] && a[1] < a[0] + n[0];
    if (J->ovl && (n[0] % per)) { __atomic_add_fetch(&g_w47_rlc[3], 1, __ATOMIC_RELAXED); return 0; }   /* overlapping AND not whole groups: the repeated tail would not be the same values - left alone, counted */
    return 1;
}
static const u32 g_w47_rl_nm[10] = {NM_DROP, NM_OVB, NM_WBDEF, NM_WBDEFOVF, NM_WBCPU, NM_WBNOSP, NM_WBSKDROP, NM_WBRDROP, NM_WBGIVEUP, NM_WBBPF};
static void w47_rl_par(W47Rl *e, u64 d, u64 s, u64 n) { if (e->npar < W47_RL_PAR) { e->pd[e->npar] = d; e->ps[e->npar] = s; e->pn[e->npar] = n; e->npar++; } else e->parov = 1; }
static int w47_rl_pend(u64 a, u64 n) {   /* [a, a + n) overlaps the destination of a watched copy that is not yet in game memory */
    u32 c = __atomic_load_n(&g_w47_rln, __ATOMIC_ACQUIRE);
    for (u32 k = 0; k < c; k++) { const W47Rl *q = &g_w47_rlj[k]; if (q->st != 3 && !q->cf && a < q->dst + q->n && q->dst < a + n) return 1; }
    for (u32 k = 0; k < W47_RS_N; k++) { const W47Rs *q = &g_w47_rs[k]; if (q->st == 1 && a < q->dst + q->n && q->dst < a + n) return 1; }
    return 0; }
static void w47_rs_note(u64 src, u64 dst, u64 n) {   /* record time: a copy of 16 MB or less of the verified shader (counts only) */
    __atomic_add_fetch(&g_w47_rsc[0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_rsc[1], n, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_rsb[0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_rsb[1], n, __ATOMIC_RELAXED);
    if (!g_w47_rlv) return;   /* L1 light: counted above, nothing hashed */
    u64 m = n < W47_RS_MAX ? n : W47_RS_MAX;
    { u32 c = __atomic_load_n(&g_w47_rln, __ATOMIC_ACQUIRE);   /* R3: a later small copy into the destination of a watched job (byte stores of 1, idempotent) */
      for (u32 k = 0; k < c; k++) { W47Rl *q = &g_w47_rlj[k]; if (q->st == 3 || !q->sw || !(dst < q->dst + q->n && q->dst < dst + n)) continue;
          u64 lo = dst > q->dst ? dst : q->dst, hi = dst + n < q->dst + q->n ? dst + n : q->dst + q->n; for (u64 p = (lo - q->dst) / W47_RL_PG; p <= (hi - 1 - q->dst) / W47_RL_PG; p++) q->sw[p] = 1;
          __atomic_add_fetch(&q->nsw, 1, __ATOMIC_RELAXED); } }
    if (w47_rl_pend(src, n)) { __atomic_add_fetch(&g_w47_rsc[3], 1, __ATOMIC_RELAXED); return; }
    if (!nsh_rd_ok(src, m)) { __atomic_add_fetch(&g_w47_rsc[4], 1, __ATOMIC_RELAXED); return; }
    while (__atomic_exchange_n(&g_w47_rll, 1, __ATOMIC_ACQUIRE)) { }
    W47Rs *s = &g_w47_rs[g_w47_rsn++ % W47_RS_N]; if (s->st == 1) g_w47_rsc[2]++;
    __atomic_store_n(&s->st, 0, __ATOMIC_RELEASE); s->src = src; s->dst = dst; s->n = n; s->h = w47_rl_hash(src, m); s->ep = (u32)g_c5_ep; s->age = 0; __atomic_store_n(&s->st, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_w47_rll, 0, __ATOMIC_RELEASE);
}
static void w47_rl_note(const W47RlJ *J, u32 nch, u32 nrec, u64 cbkey) {   /* record time: one job for the verification (R2: its reference is fixed here, at issue) */
    while (__atomic_exchange_n(&g_w47_rll, 1, __ATOMIC_ACQUIRE)) { }
    g_w47_rlc[0]++; g_w47_rlc[1] += nch; g_w47_rlc[2] += nrec; g_w47_rlc[4] += J->ovl;
    if (g_w47_rc) { rc_rel(J->src, J->n, 18); rc_rel(J->dst, J->n, 18); }   /* w47 gd3d: block-copy source / destination never watched */
    if (g_w47_rln < W47_RL_N) { W47Rl *e = &g_w47_rlj[g_w47_rln]; mem_fill(e, 0, sizeof *e); e->src = J->src; e->dst = J->dst; e->n = J->n; e->ep = (u32)g_c5_ep; e->nch = nch; e->nrec = nrec; e->ovl = J->ovl;
        e->np = (e->n + W47_RL_PG - 1) / W47_RL_PG;
        if (!g_w47_rlv) e->nosrc = 1; else {   /* L1 light: no per-page arrays, no hashing (nosrc = not verified) */
        e->pg = (u8 *)calloc((size_t)e->np, 1); e->hs = (u32 *)calloc((size_t)e->np, 4); e->sh = (u32 *)calloc((size_t)e->np, 4); e->sw = (u8 *)calloc((size_t)e->np, 1);
        if (!e->pg || !e->hs || !e->sh || !e->sw) { e->nomem = 1; e->st = 3; g_w47_rlc[6]++; }
        else {
            for (u32 k = g_w47_rln; k-- > 0; ) { const W47Rl *q = &g_w47_rlj[k]; if (q->st == 3 || q->cf || !(e->src < q->dst + q->n && q->dst < e->src + e->n)) continue;   /* a copy whose result is not yet in game memory */
                w47_rl_par(e, q->dst, q->src, q->n); for (u32 j = 0; j < q->npar; j++) w47_rl_par(e, q->pd[j], q->ps[j], q->pn[j]); }
            for (u32 k = 0; k < W47_RS_N; k++) { const W47Rs *q = &g_w47_rs[k]; if (q->st == 1 && e->src < q->dst + q->n && q->dst < e->src + e->n) w47_rl_par(e, q->dst, q->src, q->n); }
            if (!nsh_rd_ok(e->src, e->n)) e->nosrc = 1;
            else for (u64 p = 0; p < e->np; p++) { u64 o = p * W47_RL_PG, m = e->n - o < W47_RL_PG ? e->n - o : W47_RL_PG;
                u64 r = w47_rl_map(e, e->src + o, m);   /* R3: the reference of a chained page is a SNAPSHOT (hash) of the pending copy's source at issue, no longer a live compare */
                if (r != e->src + o) { e->pg[p] = 4; if (nsh_rd_ok(r, m)) e->sh[p] = w47_rl_hash(r, m); else { e->pg[p] = 12; e->nrd++; } } else e->sh[p] = w47_rl_hash(e->src + o, m); }
        } }
        for (u32 k = 0; k < 10; k++) e->c0[k] = g_nm_n[g_w47_rl_nm[k]];
        for (u32 k = 0; k < 8; k++) e->y0[k] = g_w47_sy[k];
        if (g_w47_rln < 128) { for (u32 k = 0; k < 8; k++) g_w47_jsy[g_w47_rln][k] = 0; g_w47_jix = g_w47_rln; g_w47_jcb = cbkey; }   /* R3: sync calls on this command buffer from here on belong to this job */
        __atomic_store_n(&g_w47_rln, g_w47_rln + 1, __ATOMIC_RELEASE); }
    else g_w47_rlc[5]++;
    __atomic_store_n(&g_w47_rll, 0, __ATOMIC_RELEASE);
}
static u32 g_w47_umsaid;
static void w47_rl_unmap(u64 va, u64 len) {   /* R3 (diagnostics; a game thread, at the release / unmap / remap of game memory): what NGF still holds for [va, va + len) */
    if (!len) return;
    u64 hi = va + len; u32 c = __atomic_load_n(&g_w47_rln, __ATOMIC_ACQUIRE), jd = ~0u, jc = 0, sc = 0, wbp = 0, wbn = 0; u32 tag0 = 0;
    for (u32 k = 0; k < c; k++) { const W47Rl *q = &g_w47_rlj[k]; if (q->st == 3 || q->cf || !(va < q->dst + q->n && q->dst < hi)) continue; jd = k; jc++; }
    for (u32 k = 0; k < W47_RS_N; k++) { const W47Rs *q = &g_w47_rs[k]; if (q->st == 1 && va < q->dst + q->n && q->dst < hi) sc++; }
    c5_lock();
    u32 f = nm_iv_first(va); int held = f < g_nm_niv && g_nm_ivl[f] < hi;
    for (u32 t = g_nm_wbt; t != g_nm_wbh; t++) { const NmWb *w = &g_nm_wb[t % NM_WB_N]; if (w->pad || !w->np || !(va < w->a + w->n && w->a < hi)) continue; if (!wbn) tag0 = w->tag; wbn++; wbp += w->np; }
    u32 xs = (u32)g_nm_xser;
    c5_unlock();
    __atomic_add_fetch(&g_w47_um[0], 1, __ATOMIC_RELAXED); if (wbn) { __atomic_add_fetch(&g_w47_um[1], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_um[2], wbn, __ATOMIC_RELAXED); }
    if (held) __atomic_add_fetch(&g_w47_um[3], 1, __ATOMIC_RELAXED); if (jc) __atomic_add_fetch(&g_w47_um[4], 1, __ATOMIC_RELAXED); if (sc) __atomic_add_fetch(&g_w47_um[5], 1, __ATOMIC_RELAXED);
    if (!(wbn || jc || sc) || __atomic_fetch_add(&g_w47_umsaid, 1, __ATOMIC_RELAXED) >= 96) return;
    say("  w47 RELOC RELEASE: the game released "); say_hex(va); say(" +"); say_hex(len); say(" at flip "); say_dec((i64)g_c5_ep); say(" while NGF holds for it: write-back pieces not yet in game memory "); say_dec((i64)wbn); say(" (pages "); say_dec((i64)wbp);
    if (wbn) { say(", first serial "); say_dec((i64)tag0); say(", executed serial "); say_dec((i64)xs); }
    say("), GPU-written data "); say(held ? "yes" : "no"); say(", watched block-copy destinations not yet complete "); say_dec((i64)jc); if (jc) { say(" (job "); say_dec((i64)jd); say(")"); } say(", watched small-copy destinations "); say_dec((i64)sc); say("\n");
}
static void w47_rl_seen(u64 base, u64 bytes, int wr) {   /* record time (c5_bind): a record of a LATER flip binds a destination whose bytes are not yet all in game memory (user check 3) */
    u32 n = __atomic_load_n(&g_w47_rln, __ATOMIC_ACQUIRE), ep = (u32)g_c5_ep;
    for (u32 i = 0; i < n; i++) { W47Rl *e = &g_w47_rlj[i];
        if (__atomic_load_n(&e->st, __ATOMIC_RELAXED) == 3 || __atomic_load_n(&e->cf, __ATOMIC_RELAXED) || ep <= e->ep) continue;
        if (base < e->dst + e->n && e->dst < base + bytes) __atomic_add_fetch(wr ? &e->wb : &e->rb, 1, __ATOMIC_RELAXED); }
}
static int w47_rl_dispatch(NgfCb *c, u32 x, u32 y, u32 z) {   /* ngf_dispatch HOOK: 1 = handled here (recorded as parts) */
    W47RlJ J; if (!g_w47_rl || !w47_rl_job(&c->st, x, y, z, &J)) return 0;
    if (g_w47_rl != 1 || g_w47_full) { w47_rl_note(&J, 0, 0, c->key); return 0; }   /* 2: measurement only; F1: with --ngf-mem-full the pair is bound at declared size and copied by the one original dispatch - no split */   /* 2: measurement only */
    const u64 CH = C5_BUF_CAP; u32 nch = (u32)((J.n + CH - 1) / CH), nrec = 0; int desc = J.ovl && J.dst > J.src;
    for (u32 q = 0; q < nch; q++) { u32 ci = desc ? nch - 1 - q : q; u64 off = (u64)ci * CH, len = J.n - off < CH ? J.n - off : CH;
        if (len % J.per) { len = (len + J.per - 1) / J.per * J.per; off = J.n - len; }   /* the last part ends exactly at the declared end: whole groups only, so no thread reads or writes past it (it repeats < one group of the part before, same values) */
        u32 g = (u32)(len / J.per);
        NgfDraw d; mem_fill(&d, 0, sizeof d); d.kind = 4; d.count = g; d.offset = 1; d.ninst = 1; d.vs = c->st.cs.code; d.cb = c->key; d.ord = ~0u;
        d.xi = ngf_c5_dispatch_1(&c->st, g, 1, 1, off, len); if (d.xi) nrec++;
        ngf_rec_put(c, &d); }
    w47_rl_note(&J, nch, nrec, c->key); return 1;
}
/* REGRESSION GUARD D16: missing / black ground. Cause: tessellation layout refused (33,900 draws). Fixed: n450. Check stranger_cut,ch1_cut before changing this (guards.py). */
static u32 ngf_c5_dispatch_1(const NgfSt *s, u32 gx, u32 gy, u32 gz, u64 rloff, u64 rllen) {   /* w47 R1: rllen != 0 = one part of a block copy (bases + rloff, rllen bytes) */
    if (!g_ngf_c5_frame || g_c5_done || !g_c5_x || !g_nsh_on) return 0;
    c5_cnt(C5R_CSALL, 1);
    int win = __atomic_load_n(&g_c5_cap, __ATOMIC_ACQUIRE) == 1; if (win) c5_cnt(C5R_CSW, 1);
    const NgfCs *k = &s->cs; u32 bad = 0; int pg = -1;
    C5Dg D; h_memset(&D, 0, sizeof D); D.kind = 4; D.count = gx; D.pw = gy; D.ph = gz; for (u32 i = 0; i < 4; i++) D.st[i] = -2; D.dst = -2; D.rt[0] = k->code;
    if (!k->ok || !k->code) bad = C5R_CSPROG; else if (k->scratch) bad = C5R_CSSCR;
    if (!bad && (pg = nsh_prog_get(k->code, (u32)g_nsh_flips + 1)) < 0) bad = C5R_CSPROG;
    int vx = bad ? -1 : c5_cs_base(k, (u32)pg); u32 st = vx >= 0 ? __atomic_load_n(&g_nsh_var[vx].state, __ATOMIC_ACQUIRE) : NV_FAILED;
    if (!bad && vx < 0) bad = C5R_CSFAIL;
    if (!bad && win && vx >= 0 && st == NV_QUEUED) { c5_pw_wait(1, (u32)vx); st = __atomic_load_n(&g_nsh_var[vx].state, __ATOMIC_ACQUIRE); }   /* w60_235 */
    if (!bad && st == NV_QUEUED) bad = C5R_CSPEND;
    if (!bad && st != NV_READY) { bad = C5R_CSFAIL; c5_cs_failnote((u32)vx); }
    const NshVar *x = bad ? 0 : &g_nsh_var[vx];
    if (x && x->nbind > UDR_MAX_BINDINGS) bad = C5R_CSNB;
    NgfC5W *cw = !bad && win ? (NgfC5W *)calloc(1, sizeof(NgfC5W)) : 0; if (cw) { cw->cs = 1; cw->ps = k->code; }   /* w46_mc5: a dispatch (seeds run before it); n308: ps = the compute shader's code (as n305) */
    if (!bad && win && !cw) bad = C5R_BFULL;
    u32 sv = ~0u; u32 xrf_wn = 0, xrf_rn = 0; u64 xrf_wb = 0, xrf_rb = 0, xrf_rz = 0, xrf_wz = 0; u64 n323_rb[4] = {0, 0, 0, 0}, n323_rz[4] = {0, 0, 0, 0}, n323_ub = 0, n323_uz = 0; u32 n323_nub = 0; u64 n325_wb[4] = {0, 0, 0, 0}, n325_wz[4] = {0, 0, 0, 0};
    if (!bad) {
        u32 nb = x->nbind; const NgfStageUd *ud = &s->ud[0]; const NshProg *pp = &g_nsh_prog[x->prog];
        u32 (*shp)[8] = (u32 (*)[8])calloc(NSH_MAXB, 32); u16 shb[NSH_MAXB]; u64 vec = 0x5348415045ull; int unk = 0;
        for (u32 j = 0; j < nb && shp; j++) {
            const NshOrg *o = &x->org[j]; u32 w[8], ce = 0, rboff = 0; u64 rg = 0;
            int r = nsh_dc_words(ud, pp, o, w, &ce, &rg, &rboff);
            if (rllen && (r == DR_OK || r == DR_CE) && o->dwords >= 4 && x->b_type[j] == UDR_BIND_STORAGE_BUFFER) w47_rl_words(w, rloff, rllen);   /* w47 R1 HOOK (one line, --ngf-mem-reloc, dev, OFF) */
            if ((g_ngf_x_rtfill || g_n322_fill) && cw && (r == DR_OK || r == DR_CE) && o->dwords >= 4 && x->b_type[j] == UDR_BIND_STORAGE_BUFFER) { u64 fs = (w[1] >> 16) & 0x3FFF, fb = (u64)w[0] | ((u64)(w[1] & 0xFFF) << 32), fn = fs ? fs * (u64)w[2] : (u64)w[2];   /* w46_m9_20 proof */
                if (x->b_access[j] & (UDR_ACCESS_WRITE | UDR_ACCESS_ATOMIC)) { if (xrf_wn < 4) { n325_wb[xrf_wn] = fb; n325_wz[xrf_wn] = fn; } xrf_wn++; xrf_wb = fb; xrf_wz = fn; } else { if (xrf_rn < 4) { n323_rb[xrf_rn] = fb; n323_rz[xrf_rn] = fn; } xrf_rn++; xrf_rb = fb; xrf_rz = fn; } }
            else if (g_n322_fill && cw && (r == DR_OK || r == DR_CE) && o->dwords >= 4 && x->b_type[j] == UDR_BIND_UNIFORM_BUFFER) { u64 fs = (w[1] >> 16) & 0x3FFF; n323_ub = (u64)w[0] | ((u64)(w[1] & 0xFFF) << 32); n323_uz = fs ? fs * (u64)w[2] : (u64)w[2]; n323_nub++; }   /* n323: for the detail lines only */
            if (cw) c5_bind(cw, x, j, r, w, o->dwords);
            u32 tyt = x->b_type[j], sc = (r == DR_OK || r == DR_CE) ? nsh_shape_canon(tyt, w, o->dwords) : 0;
            if (r == DR_OK || r == DR_CE) nsh_shape_words(tyt, w, o->dwords, shp[j]); else if (nsh_shunk_takes(o->src)) { nsh_shape_defw(tyt, shp[j], 0); sc = g_nsh_sh_dc[nsh_use_of(tyt)]; nsh_add(&g_nsh_shunk_n[o->src == UDR_SRC_GDS ? 0 : 1], 1); } else unk = 1;   /* w46_m9_18 */
            vec += nsh_m(0x5348ull + j, sc); shb[j] = x->b_binding[j];   /* (CS binding base 0: plan numbers) */
        }
        if (!shp) bad = C5R_CSFAIL;
        else if (!nb) sv = (u32)vx;
        else if (!unk) sv = nsh_shape_variant((u32)vx, shb, shp, 0, nb, vec);
        free(shp);
        if (!bad && sv == ~0u) bad = unk ? C5R_UNRES : C5R_CSFAIL;
        if (!bad && win) c5_pw_wait(1, sv);   /* w60_235 */
        if (!bad) { u32 s2 = __atomic_load_n(&g_nsh_var[sv].state, __ATOMIC_ACQUIRE); if (s2 == NV_QUEUED) bad = C5R_CSPEND; else if (s2 != NV_READY) { bad = C5R_CSFAIL; c5_cs_failnote(sv); } }
    }
    if (!win) { c5_cw_free(cw); return 0; }   /* outside the window: translation warm-up only */
    if (!bad && cw && cw->bad) bad = cw->bad;
    if (!bad && cw) { nm_bias_bind(cw); if (cw->bad) bad = cw->bad; }   /* P1b */
    u32 pid = 0; if (!bad) { pid = c5_cs_pipe(sv); if (!pid) bad = C5R_CSFAIL; }
    if (bad) { c5_cw_free(cw); c5_cnt(bad, 1); D.reason = bad; c5_diag(&D); return 0; }
    NgfX X; h_memset(&X, 0, sizeof X); X.ep = (u32)g_c5_ep; X.kind = 4; X.pipe = pid; X.n324_cs = k->code; X.gxyz[0] = gx; X.gxyz[1] = gy; X.gxyz[2] = gz; X.ce = cw->ce; X.nsd = cw->nsd; X.sdt = cw->sdt; for (u32 i = 0; i < cw->nsd && i < 2; i++) { X.sds[i] = cw->sds[i]; X.sdd[i] = cw->sdd[i]; X.sdw[i] = cw->sdw[i]; X.sdh[i] = cw->sdh[i]; } D.pipe = sv; X.ps = k->code; D.psa = k->code;   /* w60_145: the CS address (solo by address) */
    for (u32 i = 0; i < 16; i++) X.push[i] = (s->ud[0].sgm >> i & 1) ? s->ud[0].sg[i] : 0;
    if (cw->ce) c5_cnt(C5R_CE, 1);
    { u32 ns = 0; for (u32 j = 0; j < cw->nb; j++) { const UdrBinding *b = &cw->b[j];   /* w60_123 diag: storage images written (id0 / id1), first sampled image (did) */
        if (b->type == UDR_BIND_STORAGE_IMAGE && ns < 2) D.cid[ns++] = b->id; else if ((b->type == UDR_BIND_SAMPLED_IMAGE || b->type == UDR_BIND_COMBINED) && !D.did) D.did = b->id; } }
    if (g_n322_fill && !rllen) n322_fill_test(&X, k->code, gx, xrf_wn, xrf_wb, xrf_wz, xrf_rn, n323_rb, n323_rz, n323_nub, n323_ub, n323_uz);   /* n322 / n323 FILL IDENTITY */
    if (g_n322_fill && !rllen) { for (u32 q_ = 0; q_ < xrf_wn && q_ < 4; q_++) n325_span(k->code, n325_wb[q_], n325_wz[q_], 1, xrf_wn); for (u32 q_ = 0; q_ < xrf_rn && q_ < 4; q_++) n325_span(k->code, n323_rb[q_], n323_rz[q_], 0, xrf_wn); }   /* n325 census (diagnostic) */
    else if (g_ngf_x_rtfill) c5_xrf_test(&X, xrf_wn, xrf_wb, xrf_rn, xrf_rb, xrf_rz);   /* w46_m9_20 proof */
    D.reason = C5R_CSREC; X.dg = c5_diag(&D); u32 xi = 0;
    X.ncpb = cw->ncpb; for (u32 i = 0; i < 4; i++) { X.cpb0[i] = cw->cpb0[i]; X.cpbn[i] = cw->cpbn[i]; }   /* w60_193 */
    u64 w7h_[C5_LB], w7ih_ = 0; int w7on_ = g_w7_lc && w7_lc_alloc(); if (w7on_) w7_lc_hash(cw, 0, w7h_, &w7ih_);   /* audit w7 LATECHK */
    c5_lock();
    u32 xs = ~0u, xg = 0, bs = ~0u; if ((xs = c5_x_take(&xg)) == ~0u) bad = C5R_XFULL; else if ((bs = c5_b_take(cw->nb)) == ~0u) { bad = C5R_BFULL; if (!g_ngf_c5_recyc) g_c5_nx--; else g_c5_xseq--; }
    else { X.b0 = bs; X.nb = cw->nb; mem_copy(&g_c5_b[bs], cw->b, (u64)cw->nb * sizeof(UdrBinding)); mem_copy(&g_c5_bsrc[bs], cw->src, (u64)cw->nb * 8); mem_copy(&g_c5_bsrn[bs], cw->srcn, (u64)cw->nb * 4); if (g_c5_bbz) mem_copy(&g_c5_bbz[bs], cw->bz, (u64)cw->nb * 2); if (g_c5_balt) { mem_copy(&g_c5_balt[bs], cw->alt, (u64)cw->nb * 4); mem_copy(&g_c5_bbase[bs], cw->bb, (u64)cw->nb * 8); } if (g_c5_bsn) mem_copy(&g_c5_bsn[bs], cw->sn, (u64)cw->nb * 4); if (g_nm_ba) { mem_copy(&g_nm_ba[bs], cw->na, (u64)cw->nb * 8); mem_copy(&g_nm_bl[bs], cw->nl, (u64)cw->nb * 4); } nm_rf_close_l(&g_c5_x[xs].rep, 0); X.rep = cw->rep; cw->rep = 0; g_c5_x[xs] = X; xi = ((xg << 16) | xs) + 1; }
    if (g_ngf_cefill && !bad && bs != ~0u) w46_cf_commit(cw, bs, cw->nb); /* w46_m9_9 HOOK (one line, --ngf-cefill, dev, OFF) */
    if (w7on_ && !bad && bs != ~0u) w7_lc_put_l(cw, w7h_, bs, xs, &X, 0);   /* audit w7 LATECHK */
    c5_unlock(); if (!bad) cw->cpdone = 1; c5_cw_free(cw);
    if (bad) { c5_cnt(bad, 1); if (X.dg) g_c5_dg[X.dg - 1].reason = bad; return 0; }
    if (X.dg) g_c5_dg[X.dg - 1].xi = xi;
    c5_cnt(C5R_CSREC, 1);
    return xi;
}
/* ---------------------------------------------------------------- w60_190 (--ngf-c5-tess-draw, dev, default off): native tessellation
   A draw with the LS / HS / DS stage set (setLsShader / setHsShader typed at the API, the domain shader bound as the VS) is drawn with
   NATIVE Vulkan tessellation: the LS is translated as the vertex shader (its LDS record -> per-vertex outputs), the HS as the
   tessellation control shader (its tessellation-factor stores -> TessLevelOuter / Inner, clamped to the HS's own min / max level: the
   original detail), the DS as the tessellation evaluation shader (TessCoord -> its u / v). The player's own programs, the same
   translator (gcn2spv native mode, tess_mode 5 / 6 / 7) and binding resolution as every other draw; the LS / HS user SGPRs come from a
   small per-draw buffer (no push constants added). The GPU's tessellationShader feature is required and checked; a draw that cannot
   be made is COUNTED with its reason (never silently missing geometry). Nothing here reads PM4, a register or a command buffer. */
enum { C5T_SEEN, C5T_WIN, C5T_NOFEAT, C5T_DOMAIN, C5T_CB, C5T_PROG, C5T_FETCH, C5T_STATE, C5T_PEND, C5T_FAIL, C5T_UNRES, C5T_NBIND, C5T_PIPE, C5T_UDF, C5T_REC, C5T_PMADE, C5T_BASEV, C5T_NOPS, C5T_N };
static const char *const g_c5_tnm[C5T_N] = {"tessellated draws seen", "in the C5 window", "GPU without tessellationShader (NOT drawn)", "domain not triangles (not drawn)",
    "tessellation constants not readable / unexpected layout", "LS / HS / DS / PS program not readable", "stage calls a fetch shader (not supported here)", "pipeline state not supported",
    "translation pending", "translation failed", "binding not resolvable", "too many bindings", "pipeline not made", "user-data copy failed", "recorded", "pipelines made", "stage used its base variant (binding words unknown at shape time)", "depth-only draw built WITHOUT its PS (--ngf-c5-tess-nops, dev test)"};
static volatile u64 g_c5_tn[C5T_N]; static u32 g_w50_tw; static volatile u64 g_w50_twn[4];   /* n209 TESSWAIT: [0/1] base stage ready / still pending after the wait, [2/3] shaped stage */
static void c5_tcnt(u32 r) { __atomic_add_fetch(&g_c5_tn[r], 1, __ATOMIC_RELAXED); if (g_ngf_tl) w46_tl_why(r); }   /* w46_m9_11 HOOK (one line, --ngf-tess-log, dev, OFF): this draw's reason into the per-draw log */
enum { C5_TUD_N = 4096, C5_TP_N = 256, C5_TPIN_N = 512 };
static u32 g_c5_tud[C5_TUD_N][2][16]; static volatile u32 g_c5_tudn;   /* per-draw LS / HS user data (a fresh slot per draw: c5_copy dedupes by address within a flip) */
static volatile u8 g_c5_tudb[C5_TUD_N];   /* w60_254 R29: the slot's draw is still copying it */
static void c5_tud_take(u32 kr) {   /* w60_254 R29 (counted only): reuse of a live slot; slots taken in this flip (beyond C5_TUD_N = modulo wrap inside the flip) */
    if (__atomic_exchange_n(&g_c5_tudb[kr % C5_TUD_N], 1, __ATOMIC_ACQ_REL)) nm_cnt(NM_TUDLIVE, 1);
    u32 n = kr - __atomic_load_n(&g_nm_tud0, __ATOMIC_RELAXED) + 1; if (n > C5_TUD_N) nm_cnt(NM_TUDWRAP, 1); if (n > g_nm_tudhw && n < 0x80000000u) g_nm_tudhw = n;
}
static void c5_tud_done(u32 k) { __atomic_store_n(&g_c5_tudb[k], 0, __ATOMIC_RELEASE); }
typedef struct { u64 key; u32 pid; UdrPipelineCreate *pc; } C5Tp;
static C5Tp g_c5_tp[C5_TP_N]; static u32 g_c5_ntp;
static u32 g_c5_tpin[C5_TPIN_N], g_c5_ntpin;   /* variants this path keeps in memory (a reference each, once) */
static u32 g_c5_tfail[8], g_c5_ntfail;
static NshReq *nsh_make_req(u32 stage, u32 prog, u32 fix_z, u32 early_z, const NgfSt *s, const u8 *fetch, u32 fetch_bytes);
static void c5_tpin(u32 v) {   /* under nsh_lock */
    for (u32 i = 0; i < g_c5_ntpin; i++) if (g_c5_tpin[i] == v) return;
    if (g_c5_ntpin < C5_TPIN_N) { g_c5_tpin[g_c5_ntpin++] = v; g_nsh_var[v].refs++; }
}
/* the variant with key vk (queued from q on first sight; q is consumed); -1 table full */
static int c5_tvar(u64 vk, NshReq *q) {
    u32 vh; nsh_lock();
    int vx = nsh_var_find(vk, &vh);
    if (vx < 0 && q && g_nsh_nvar < NSH_VAR_N - 1 && vh != ~0u) {
        vx = (int)g_nsh_nvar++; NshVar *x = &g_nsh_var[vx]; mem_fill(x, 0, sizeof *x); x->key = vk; x->state = NV_QUEUED; x->stage = q->stage; x->prog = q->prog; g_nsh_vidx[vh] = (u32)vx + 1;
        q->var = (u32)vx; q->var_key = vk; nsh_enqueue(q); q = 0; }
    if (vx >= 0) c5_tpin((u32)vx);
    nsh_unlock();
    if (q) { free(q->fetch); free(q); }
    return vx;
}
static int c5_tfind(u64 vk) { u32 vh; nsh_lock(); int vx = nsh_var_find(vk, &vh); nsh_unlock(); return vx; }
/* 0 ready, 1 pending (an on-disk variant is reloaded), 2 failed */
static int c5_tstate(u32 vx) {
    u32 st = __atomic_load_n(&g_nsh_var[vx].state, __ATOMIC_ACQUIRE);
    if (st == NV_READY) return 0;
    if (st == NV_ONDISK) { nsh_lock(); NshVar *x = &g_nsh_var[vx];
        if (x->state == NV_ONDISK) { NshReq *q = (NshReq *)calloc(1, sizeof *q); if (q) { q->var_key = x->key; q->var = vx; q->stage = x->stage; q->reload = 1; q->prog = x->prog; x->state = NV_QUEUED; nsh_enqueue(q); g_nsh_words_reload++; } }
        nsh_unlock(); return 1; }
    if (st == NV_QUEUED) return 1;
    c5_lock(); int seen = 0; for (u32 i = 0; i < g_c5_ntfail; i++) if (g_c5_tfail[i] == vx) seen = 1; if (!seen && g_c5_ntfail < 8) g_c5_tfail[g_c5_ntfail++] = vx; c5_unlock();
    return 2;
}
static u32 c5_tbase(const NshVar *x) { const NshReq *t = (const NshReq *)x->tmpl; return t ? t->base : 0; }
/* one stage's shaped variant from its descriptor words (and, in the window, its bindings into cw); ~0u none (*why set) */
static void c5_sayx(u64 v);
static u32 c5_tshape(NgfC5W *cw, u32 vx, const NgfStageUd *ud, u32 *why, u32 st, int dg) {
    const NshVar *x = &g_nsh_var[vx]; u32 nb = x->nbind; if (nb > NSH_MAXB || x->prog >= NSH_PROG_N) { *why = C5T_NBIND; return ~0u; }
    if (!nb) return vx;
    const NshProg *pg = &g_nsh_prog[x->prog]; u32 tb = c5_tbase(x);
    u32 (*shp)[8] = (u32 (*)[8])calloc(NSH_MAXB, 32); u16 shb[NSH_MAXB]; u64 vec = 0x5348415045ull; int unk = 0;
    if (!shp) { *why = C5T_FAIL; return ~0u; }
    for (u32 j = 0; j < nb; j++) {
        const NshOrg *o = &x->org[j]; u32 w[8], ce = 0, rboff = 0; u64 rg = 0;
        int r = nsh_dc_words(ud, pg, o, w, &ce, &rg, &rboff);
        if (cw) c5_bind(cw, x, j, r, w, o->dwords);
        if (dg && (r == DR_OK || r == DR_CE) && nsh_use_of(x->b_type[j]) == 2 && o->dwords >= 4) {   /* w60_190d diag: the stage's buffers (base, stride, records, format) */
            u64 bb = (u64)w[0] | ((u64)(w[1] & 0xFFF) << 32); u32 strd = (w[1] >> 16) & 0x3FFF;
            say("    tess diag stage "); say_dec((i64)st); say(" buffer "); say_dec((i64)j); say(" base "); c5_sayx(bb); say(" stride "); say_dec((i64)strd); say(" records "); say_dec((i64)w[2]);
            say(" dfmt "); say_dec((i64)((w[3] >> 15) & 15)); say(" nfmt "); say_dec((i64)((w[3] >> 12) & 7)); say(" readable "); say_dec((i64)(bb && nsh_rd_ok(bb, strd ? (u64)strd : 16)));
            say(" type "); say_dec((i64)x->b_type[j]); say("\n"); }
        u32 tyt = x->b_type[j], sc = (r == DR_OK || r == DR_CE) ? nsh_shape_canon(tyt, w, o->dwords) : 0;
        if (r == DR_OK || r == DR_CE) nsh_shape_words(tyt, w, o->dwords, shp[j]); else if (nsh_shunk_takes(o->src)) { nsh_shape_defw(tyt, shp[j], 0); sc = g_nsh_sh_dc[nsh_use_of(tyt)]; nsh_add(&g_nsh_shunk_n[o->src == UDR_SRC_GDS ? 0 : 1], 1); } else unk = 1;   /* w46_m9_18 */
        vec += nsh_m(0x5348ull + j, sc); shb[j] = (u16)(x->b_binding[j] - tb);
    }
    u32 sv = unk ? vx : nsh_shape_variant(vx, shb, shp, 0, nb, vec);   /* (a binding whose words are not known now, e.g. an append counter: the base variant, as a two-stage draw's base pipeline) */
    if (unk) c5_tcnt(C5T_BASEV);
    free(shp);
    if (sv == ~0u) { *why = C5T_FAIL; return ~0u; }
    nsh_lock(); c5_tpin(sv); nsh_unlock();
    return sv;
}
/* P1c-R R15: the tessellation / geometry pipeline cache (same rules as the compute cache above) */
typedef struct { u64 key; u32 used, pid; UdrPipelineCreate *pc; } C5Tph;
static C5Tph g_c5_tph[C5_TPH_N]; static u32 g_c5_ntph;
static volatile u64 g_w50_ttrn[4];   /* (g_w50_tr: ngf_shader.c) */ static volatile u64 g_w50_twd[2];   /* n212 TWORDS: [0] stage made resident by the wait, [1] still not resident */   /* n209 TESSRETRY (--ngf-c5-tess-retry, dev, OFF): [0] tess / GS pipelines not made because a stage's SPIR-V words were not in memory, [1] other reasons, [2] re-made after such a failure, [3] stage reloads queued */
static u8 *g_w50_tpinb;
static void w50_tpin(const u32 *sv, u32 nst) {   /* n209 TESSRETRY: one kept reference per tess / GS stage variant, so nsh_var_unref never frees its words (a pipeline made later still finds them) */
    if (!g_w50_tpinb) { u8 *b = (u8 *)calloc(NSH_VAR_N / 8 + 1, 1); if (!b) return; u8 *z = 0; if (!__atomic_compare_exchange_n(&g_w50_tpinb, &z, b, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) free(b); }
    for (u32 i = 0; i < nst; i++) { u32 v = sv[i]; if (v >= NSH_VAR_N || (__atomic_load_n(&g_w50_tpinb[v >> 3], __ATOMIC_ACQUIRE) >> (v & 7) & 1)) continue;
        nsh_lock(); if (!(g_w50_tpinb[v >> 3] >> (v & 7) & 1)) { g_w50_tpinb[v >> 3] |= (u8)(1u << (v & 7)); g_nsh_var[v].refs++; } nsh_unlock(); }
}
static int c5_tp_begin(u64 key, const UdrPipelineCreate **out, u32 *pid) {   /* 1 = answered (*pid / *out, 0 = none), 0 = reserved: this thread makes it */
    u64 t0 = 0; *pid = 0; *out = 0;
    if (g_w50_tfast) {   /* w50 TFAST: a finished entry found without the lock (insert-only table; pid published last with release) */
        u32 i = (u32)(key ^ key >> 29) & (C5_TPH_N - 1);
        for (u32 n = 0; n < C5_TPH_N && __atomic_load_n(&g_c5_tph[i].used, __ATOMIC_ACQUIRE); n++, i = (i + 1) & (C5_TPH_N - 1))
            if (__atomic_load_n(&g_c5_tph[i].key, __ATOMIC_RELAXED) == key) { u32 p = __atomic_load_n(&g_c5_tph[i].pid, __ATOMIC_ACQUIRE);
                if (p && p != ~1u) { *pid = p == ~0u ? 0 : p; *out = __atomic_load_n(&g_c5_tph[i].pc, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w50_tfn[10], 1, __ATOMIC_RELAXED); return 1; } break; }   /* (~1u = n209 TESSRETRY: failed for a transient reason, made again: the locked path) */
        __atomic_add_fetch(&g_w50_tfn[11], 1, __ATOMIC_RELAXED); }
    for (;;) {
        c5_lock(); u32 i = (u32)(key ^ key >> 29) & (C5_TPH_N - 1), n = 0, hit = 0;
        for (; n < C5_TPH_N && g_c5_tph[i].used; n++, i = (i + 1) & (C5_TPH_N - 1)) if (g_c5_tph[i].key == key) { hit = 1; break; }
        if (hit && g_c5_tph[i].pid == ~1u) { g_c5_tph[i].pid = 0; g_c5_tph[i].pc = 0; c5_unlock(); g_w50_ttrn[2]++; return 0; }   /* n209 TESSRETRY: this thread makes it again */
        if (hit) { u32 p = g_c5_tph[i].pid; const UdrPipelineCreate *pc = g_c5_tph[i].pc; c5_unlock();
            if (p) { *pid = p == ~0u ? 0 : p; *out = pc; return 1; }
            if (!t0) t0 = plat_ticks(); else if (plat_ticks() - t0 > plat_ticks_per_sec() * 5) { c5_cnt(C5R_P1PWT, 1); return 1; }
            Sleep(0); continue; }
        if (g_c5_ntph >= C5_TPH_N * 3 / 4) { c5_unlock(); c5_cnt(C5R_P1TPF, 1); return 1; }
        g_c5_tph[i].key = key; g_c5_tph[i].pid = 0; g_c5_tph[i].pc = 0; __atomic_store_n(&g_c5_tph[i].used, 1, __ATOMIC_RELEASE); g_c5_ntph++; c5_unlock(); return 0; }
}
static void c5_tp_end(u64 key, u32 pid, UdrPipelineCreate *pc) {   /* the reserved entry gets its pipeline (~0 = failed) */
    c5_lock(); u32 i = (u32)(key ^ key >> 29) & (C5_TPH_N - 1);
    for (u32 n = 0; n < C5_TPH_N && g_c5_tph[i].used; n++, i = (i + 1) & (C5_TPH_N - 1)) if (g_c5_tph[i].key == key) { g_c5_tph[i].pc = pc; __atomic_store_n(&g_c5_tph[i].pid, pid ? pid : ~0u, __ATOMIC_RELEASE); break; }
    g_c5_ntp++; c5_unlock();   /* (g_c5_ntp: the count the dev SPIR-V dump uses) */
}
/* n212 TWORDS (with --ngf-c5-tess-retry): before a tess / GS pipeline is made, every stage's SPIR-V is made resident first
   (a READY variant without words - SP-1 recipe / freed - is loaded from disk; in the C5 window with --ngf-c5-tess-wait the
   draw waits for it, bounded as pipewait) so the first draws are not dropped while the load runs. */
static u8 g_w50_tlv[4096]; static int w50_tlv_hit(const u32 *sv, u32 nst) { for (u32 i = 0; i < nst; i++) if (sv[i] < 32768 && (g_w50_tlv[sv[i] >> 3] >> (sv[i] & 7) & 1)) return 1; return 0; }   /* n213: stage variants the A10 load made resident */
static void w50_tsr_say(u64 n, const NgfSt *s, const UdrPipelineCreate *pc, u32 kind, u32 count, u32 nst) {   /* n214 TSKIPR log: the first 32 dropped draws */
    if (n >= 32) return; char t[20];
    say("  n214 TSKIPR dropped #"); say_dec((i64)n); say(" flip "); say_dec((i64)g_ngf_flips); say(" PS 0x"); nsh_hex16(t, s->ps); say(t); say(" VS/DS 0x"); nsh_hex16(t, s->vs); say(t);
    say(" stages "); say_dec((i64)nst); say(" kind "); say_dec((i64)kind); say(" count "); say_dec((i64)count); say(" ncol "); say_dec((i64)pc->ncolor);
    for (u32 i = 0; i < pc->ncolor && i < 8; i++) { say(" cf"); say_dec((i64)pc->color_format[i]); }
    say(" dfmt "); say_dec((i64)pc->depth_format); say(" ztest "); say_dec((i64)pc->depth_test); say(" zwrite "); say_dec((i64)pc->depth_write); say(" bias "); say_dec((i64)pc->depth_bias);
    say(" rt0 0x"); nsh_hex16(t, s->rt[0]); say(t); say(" depth 0x"); nsh_hex16(t, s->depth); say(t); say(" dsize "); say_dec((i64)s->dtw); say("x"); say_dec((i64)s->dth); say("\n");
}
static int w50_twords(const u32 *sv, u32 nst, int win) {   /* 1 = a stage had no SPIR-V in memory (the A10 class) */
    if (!g_w50_tr) return 0; int lo = 0;
    w50_tpin(sv, nst);
    for (u32 i = 0; i < nst; i++) { u32 v = sv[i]; if (v >= NSH_VAR_N) continue;
        if (__atomic_load_n(&g_nsh_var[v].state, __ATOMIC_ACQUIRE) == NV_READY && g_nsh_var[v].words) continue;
        lo = 1; if (v < 32768) __atomic_or_fetch(&g_w50_tlv[v >> 3], (u8)(1u << (v & 7)), __ATOMIC_RELAXED); nsh_lock(); NshVar *x = &g_nsh_var[v]; if (x->state == NV_READY && !x->words) x->state = NV_ONDISK; nsh_unlock();
        if (c5_tstate(v) == 1 && win && g_w50_tw) { c5_pw_wait(1, v); g_w50_twd[c5_tstate(v) == 0 && g_nsh_var[v].words ? 0 : 1]++; } }
    return lo;
}
/* n212 TSKIPR (--ngf-c5-tess-skip-retry, dev diagnostic, OFF): draws of tess / GS pipelines that failed at least once before
   being made (the A10 class) are dropped again - a same-scene A/B shows what that geometry is. */
static u32 g_w50_tsr; static u64 g_w50_tfk[64]; static u32 g_w50_ntfk; static u32 g_w50_trp[64]; static u32 g_w50_ntrp; static volatile u64 g_w50_tsrn;
static void w50_tf_note(u64 key) { c5_lock(); u32 i = 0; for (; i < g_w50_ntfk; i++) if (g_w50_tfk[i] == key) break; if (i == g_w50_ntfk && g_w50_ntfk < 64) g_w50_tfk[g_w50_ntfk++] = key; c5_unlock(); }
static void w50_tf_made(u64 key, u32 pid) { c5_lock(); for (u32 i = 0; i < g_w50_ntfk; i++) if (g_w50_tfk[i] == key) { if (g_w50_ntrp < 64) g_w50_trp[g_w50_ntrp++] = pid; break; } c5_unlock(); }
static int w50_tf_isretry(u32 pid) { for (u32 i = 0; i < __atomic_load_n(&g_w50_ntrp, __ATOMIC_ACQUIRE); i++) if (g_w50_trp[i] == pid) return 1; return 0; }
/* the pipeline of four shaped variants (PS optional) and the draw's state: made through the IR on first use; 0 none */
static u32 c5_tpipe(const u32 *sv, u32 nst, const UdrPipelineCreate *pb, u32 icp, const u32 *ubind, const UdrPipelineCreate **out) {
    u64 key = nsh_hb(0x54504950ull + icp, pb, (u64)((const u8 *)&pb->nbind - (const u8 *)pb));
    key = nsh_m(nsh_m(nsh_m(key, pb->depth_bias), (u64)nsh_bits(pb->bias_constant) | (u64)nsh_bits(pb->bias_slope) << 32), nsh_bits(pb->bias_clamp));
    for (u32 i = 0; i < nst; i++) key = nsh_m(key, (u64)g_nsh_var[sv[i]].key);
    if (g_w50_tr) w50_tpin(sv, nst);   /* n209 TESSRETRY: the stages' SPIR-V stays in memory (one reference each, kept) */
    if (g_ngf_p1cr) { u32 p1 = 0; if (c5_tp_begin(key, out, &p1)) return p1; }   /* P1c-R R15 */
    else { c5_lock(); for (u32 i = 0; i < g_c5_ntp; i++) if (g_c5_tp[i].key == key) { u32 p = g_c5_tp[i].pid; *out = g_c5_tp[i].pc; c5_unlock(); return p == ~0u ? 0 : p; } c5_unlock(); }
    u32 pid = 0; UdrPipelineCreateTess *T = (UdrPipelineCreateTess *)calloc(1, sizeof *T); UdrPipelineCreate *pc = T ? (UdrPipelineCreate *)malloc(sizeof *pc) : 0; int wmiss = 0;
    u32 n = 0, ok = T && pc;
    if (ok) { T->base = *pb; mem_fill(T->base.bind, 0, sizeof T->base.bind); T->base.push_bytes = 128; T->base.topology = UDR_TOPO_PATCHES; T->patch_cp = icp;
        for (u32 k = 0; k < 2; k++) { T->base.bind[n].binding = ubind[k]; T->base.bind[n].type = UDR_BIND_STORAGE_BUFFER; T->base.bind[n].stages = 1u << (k ? UDR_STAGE_TCS : UDR_STAGE_VS); T->base.bind[n].access = UDR_ACCESS_READ; n++; }
        static const u32 stg[4] = {UDR_STAGE_VS, UDR_STAGE_TCS, UDR_STAGE_TES, UDR_STAGE_PS};
        for (u32 i = 0; i < nst && ok; i++) { const NshVar *x = &g_nsh_var[sv[i]]; if (!x->words || !x->nwords) { ok = 0; wmiss = 1; if (g_w50_tr) { nsh_lock(); NshVar *xw = &g_nsh_var[sv[i]]; if (xw->state == NV_READY && !xw->words) { xw->state = NV_ONDISK; } nsh_unlock(); (void)c5_tstate(sv[i]); g_w50_ttrn[3]++; } break; }   /* n209: words freed (NV_ONDISK) - n211: or never loaded (SP-1 recipe variant: READY from its recipe, words 0) -> marked on-disk, c5_tstate queues the load */
            for (u32 j = 0; j < x->nbind; j++) { if (n >= UDR_MAX_BINDINGS) { ok = 0; break; }
                T->base.bind[n].binding = x->b_binding[j]; T->base.bind[n].type = x->b_type[j]; T->base.bind[n].stages = 1u << stg[i]; T->base.bind[n].access = x->b_access[j]; n++; } }
        n = nsh_bias_add(T->base.bind, n, (1u << UDR_STAGE_VS) | (1u << UDR_STAGE_PS) | (1u << UDR_STAGE_TCS) | (1u << UDR_STAGE_TES));
        T->base.nbind = n; }
    if (ok) {
        u32 sid[4] = {0, 0, 0, 0}; static const u32 stg2[4] = {UDR_STAGE_VS, UDR_STAGE_TCS, UDR_STAGE_TES, UDR_STAGE_PS};
        for (u32 i = 0; i < nst && ok; i++) { const NshVar *x = &g_nsh_var[sv[i]]; sid[i] = c5_new_id(); if (!sid[i]) { ok = 0; break; }
            UdrShaderCreate sc = {sid[i], stg2[i], x->nwords}; nr_emit(UDR_OP_SHADER_CREATE, &sc, sizeof sc, x->words, 4ull * x->nwords);
            if (g_c5_ntp < 16) { char p[600], d[24]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_tess_spv_"); fmt_hex(d, g_c5_ntp); sb_s(&sb, d); sb_s(&sb, "_"); fmt_hex(d, i); sb_s(&sb, d); sb_s(&sb, ".spv");   /* dev: offline spirv-val (local run folder) */
                void *f = plat_open_write(p); if (f) { plat_write_bin(f, x->words, 4u * x->nwords); plat_close(f); } } }
        pid = ok ? c5_new_id() : 0;
        if (pid) { T->base.id = pid; T->base.vs = sid[0]; T->tcs = sid[1]; T->tes = sid[2]; T->base.ps = nst > 3 ? sid[3] : 0;
            nr_emit(UDR_OP_PIPELINE_CREATE_TESS, T, sizeof *T, 0, 0); *pc = T->base; c5_tcnt(C5T_PMADE); }
    }
    free(T);
    if (!pid) { free(pc); pc = 0; }
    if (!pid) g_w50_ttrn[wmiss ? 0 : 1]++;   /* n209 (always counted) */
    if (!pid) w50_tf_note(key); else w50_tf_made(key, pid);   /* n212 TSKIPR bookkeeping (64 keys) */
    if (g_ngf_p1cr) { c5_tp_end(key, pid ? pid : (wmiss && g_w50_tr ? ~1u : 0), pc); *out = pc; return pid; }   /* P1c-R R15; n209 TESSRETRY: a transient failure is not kept */
    c5_lock(); u32 i = 0; for (; i < g_c5_ntp; i++) if (g_c5_tp[i].key == key) break;
    if (i < g_c5_ntp) { u32 p = g_c5_tp[i].pid; *out = g_c5_tp[i].pc; c5_unlock(); free(pc); return p == ~0u ? 0 : p; }   /* (another thread made it first; ours stays unused) */
    if (g_c5_ntp < C5_TP_N) { g_c5_tp[g_c5_ntp].key = key; g_c5_tp[g_c5_ntp].pid = pid ? pid : ~0u; g_c5_tp[g_c5_ntp].pc = pc; g_c5_ntp++; } else { free(pc); pc = 0; pid = 0; }
    c5_unlock();
    *out = pc; return pid;
}
/* w60_190d: the tessellation constants a stage's program reads (LS stride, CP stride, patches per group, output base, patch-constant
   bytes, patch-constant base, patch stride): found by their layout in any user-SGPR quad of the stage (the game's own data, from the
   user-data API arguments; programs keep them in different SGPRs, e.g. 8-11 or 4-7). Returns the quad + 1, 0 none. */
/* n450 (agent GROUND, D16): the second layout of the same constants - the HS writes its own control points (stride d[1], multiple of 4,
   may differ from the LS stride d[0]) after the LS records of the patch group: HS output base d[3] = patches x cp x LS stride, patch
   output bytes d[6] = cp x d[1], patch-constant base d[5] = d[3] + patches x d[6]. Chapter 1 path / sanatorium approach (displaced
   terrain and snow): 108 112 11 3564 64 7260 336, 132 144 9 3564 64 7452 432, 124 128 9 3348 64 6804 384. */
static volatile u64 g_n450_hs[4];   /* [0] tessellated draws with this layout rejected (switch off), [1] taken into the tessellation path, [2] of them recorded, [3] patch constants not mapped */
/* REGRESSION GUARD D16: missing / black ground. Cause: tessellation layout refused (33,900 draws). Fixed: n450. Check stranger_cut,ch1_cut before changing this (guards.py). */
static int c5_tcb_hsw(const u32 *d, u32 icp, u32 ppt) {
    return d[0] >= 16 && d[0] <= 240 && !(d[0] & 3) && d[1] >= 16 && d[1] <= 240 && !(d[1] & 3) && d[2] == ppt && ppt && icp
        && d[3] == ppt * icp * d[0] && d[6] == icp * d[1] && d[5] == d[3] + ppt * d[6] && d[5] < 0x40000;
}
/* REGRESSION GUARD D16: missing / black ground. Cause: tessellation layout refused (33,900 draws). Fixed: n450. Check stranger_cut,ch1_cut before changing this (guards.py). */
static u32 c5_tcb_find(const NgfStageUd *u, u32 icp, u32 ppt, u32 *cb) {
    for (u32 q = 0; q < 4; q++) { u32 r = q * 4; if (((u->sgm >> r) & 3) != 3) continue;
        u64 a = (u64)u->sg[r] | ((u64)(u->sg[r + 1] & 0xFFFF) << 32); u32 d[8];
        if (!a || !nsh_rd_ok(a, 32)) continue;
        mem_copy(d, (const void *)a, 32);
        if (d[0] < 16 || d[0] > 240 || (d[0] & 3) || d[1] != d[0] || d[3] != 0 || d[2] != ppt || d[6] != icp * d[0] || d[5] != ppt * d[6]) {
            if (!(g_ngf_c5_probeps != 0x87f && c5_tcb_hsw(d, icp, ppt))) continue; }   /* n450 (agent GROUND, D16; switch 0x870): the second layout - the HS writes its own control points */
        for (u32 k = 0; k < 8; k++) cb[k] = d[k];
        return q + 1; }
    return 0;
}
static volatile u32 g_c5_tdn;   /* w60_190d: data reports printed */
/* audit w11 (always counted; behaviour only with the dev options): [0] tess draws whose LS calls a fetch shader, [1] of them given the fetch code
   (--ngf-c5-stage-fetch), [2] fetch pointer / code not readable; [3] GS draws whose ES calls a fetch shader, [4] given, [5] not readable;
   [6] tess draws with patch-constant bytes > 0 (DS reads of that area return 0 without --ngf-c5-tess-pc), [7] mapped HS -> DS, [8] not mapped
   (over 480 bytes / 32 locations, or the DS's layout differs); [9] tess draws recorded with --ngf-c5-tess-tfcull; [10] GS draws with
   VGT_GS_INSTANCE_CNT enabled, [11] recorded with Vulkan invocations (--ngf-gs-inst), [12] instance count 0 or over 32; [13] GS draws with
   stream-out enabled in VGT_STRMOUT_CONFIG (NOT emulated: the stream-out buffer writes are lost), [14] GS draws recorded with --ngf-gs-s0,
   [15] largest GS instance count seen */
static volatile u64 g_w11_n[16];
static u64 g_w11_dm[3];   /* audit w11 B-DISPMIX (always counted): [0] frames whose alias -> display copy (--ngf-c5-disp) overwrote display draws made into the registry image in the same frame, [1] frames whose last display writer was the registry image while display draws of the frame went to an alias (never shown), [2] alias display copies */
static void w11_cnt(u32 i) { __atomic_add_fetch(&g_w11_n[i], 1, __ATOMIC_RELAXED); }
static int w11_fetch_ptr(const NgfStageUd *ud, int freg, u64 *fa) {   /* as nsh_fetch_ptr (VS = stage 2), for the stage's own user data (LS 6, ES 4) */
    for (u32 i = 0; i < ud->nslots; i++) { const NgfUd *e = &ud->slot[i];
        if (e->reg == (u32)freg && e->kind == 2) { *fa = e->v0 & 0xFFFFFFFFFFFFull; return *fa != 0; }
        if (e->reg == (u32)freg && e->kind == 1) {
            for (u32 j = 0; j < ud->nslots; j++) if (ud->slot[j].reg == (u32)freg + 1 && ud->slot[j].kind == 1) { *fa = (e->v0 & 0xFFFFFFFFull) | ((ud->slot[j].v0 & 0xFFFFull) << 32); return *fa != 0; }
            return 0; } }
    return 0;
}
static void w11_req_fetch(NshReq *q, u64 fa, u32 ci) {   /* the fetch code into the stage's translation request (read again: the rare path, as nsh_slow_a) */
    u8 fb[NSH_FETCH_MAX]; u32 fn = nsh_fetch_read(fa, fb);
    if (!fn || !(q->fetch = (u8 *)malloc(fn))) { w11_cnt(ci + 2); return; }
    mem_copy(q->fetch, fb, fn); q->fetch_bytes = fn; w11_cnt(ci + 1);
}
/* REGRESSION GUARD D16: missing / black ground. Cause: tessellation layout refused (33,900 draws). Fixed: n450. Check stranger_cut,ch1_cut before changing this (guards.py). */
static void ngf_c5_tdraw(const NgfSt *s, u8 kind, u32 count, u32 off, u64 iaddr) {
    if (!g_nsh_on || g_c5_done || !g_c5_x) return;
    c5_tcnt(C5T_SEEN); __atomic_fetch_add(&g_c5_tsf, 1, __ATOMIC_RELAXED);
    int win = __atomic_load_n(&g_c5_cap, __ATOMIC_ACQUIRE) == 1; if (win) c5_tcnt(C5T_WIN);
    u32 why = 0;
    if (!g_nsh_ids.tess) { c5_tcnt(C5T_NOFEAT); return; }   /* reported: the device has no tessellationShader */
    if (!s->tess.ls || !s->tess.hs || !s->vs || !s->sh.vs_ok || (s->ps && !s->sh.ps_ok)) { c5_tcnt(C5T_PROG); return; }
    if (s->tess.domain != 1 || !s->tess.cfg_ok || s->tess.icp > 32 || s->tess.ocp > 32 || (s->tess.ocp && s->tess.ocp != s->tess.icp)) { c5_tcnt(C5T_DOMAIN); return; }
    u32 cb[8] = {0, 0, 0, 0, 0, 0, 0, 0}, cbq = c5_tcb_find(&s->ud[5], s->tess.icp, s->tess.ppt, cb);   /* the HS's tessellation constants (w60_190d: by layout) */
    u32 stride = cb[0];
    if (!cbq) { c5_tcnt(C5T_CB); { const NgfStageUd *u = &s->ud[5]; u64 a = (u64)u->sg[8] | ((u64)(u->sg[9] & 0xFFFF) << 32); if (a && nsh_rd_ok(a, 32)) mem_copy(cb, (const void *)a, 32); }
        static u64 s_cbs[8]; static volatile u32 s_ncb; u32 seen = 0; for (u32 i = 0; i < 8; i++) if (s_cbs[i] == s->tess.hs) seen = 1;   /* dev diag: the first sets rejected here */
        if (!seen) { u32 i = __atomic_fetch_add(&s_ncb, 1, __ATOMIC_RELAXED); if (i < 8) { s_cbs[i] = s->tess.hs; char t[20]; say("  NGF C5 tess: constants rejected, HS 0x"); nsh_hex16(t, s->tess.hs); say(t); say(" DS 0x"); nsh_hex16(t, s->vs); say(t); say(" PS 0x"); nsh_hex16(t, s->ps); say(t); say(" cb");
            for (u32 j = 0; j < 8; j++) { say(" "); say_dec((i64)cb[j]); } say(" | icp "); say_dec((i64)s->tess.icp); say(" ocp "); say_dec((i64)s->tess.ocp); say(" ppt "); say_dec((i64)s->tess.ppt); say(c5_tcb_hsw(cb, s->tess.icp, s->tess.ppt) ? " (n450: HS-written control points layout)" : ""); say("\n"); } }
        if (c5_tcb_hsw(cb, s->tess.icp, s->tess.ppt)) __atomic_add_fetch(&g_n450_hs[0], 1, __ATOMIC_RELAXED);   /* n450 */
        return; }
    { u32 d[8]; if (c5_tcb_find(&s->ud[2], s->tess.icp, s->tess.ppt, d) && d[0] != stride) { c5_tcnt(C5T_CB); return; } }   /* the DS's copy (when found) must agree */
    const u32 hsw = (cb[3] || cb[1] != cb[0]) ? 1u : 0u, ostride = hsw ? cb[1] : 0u, obase = hsw ? cb[3] : 0u;   /* n450: the HS writes its own control points (only accepted under switch 0x870) */
    if (hsw) __atomic_add_fetch(&g_n450_hs[1], 1, __ATOMIC_RELAXED);
    u32 nloc = (stride + 15) / 16, icp = s->tess.icp, ep = (u32)g_nsh_flips + 1;
    const u32 onloc = hsw ? (ostride + 15) / 16 : nloc, tfx = hsw ? ((ostride / 4) << 8 | (obase / 4) << 16) : 0u;   /* n450: G2SIn tess_flags bits 8-15 / 16-31 (gcn2spv.c nt_ostr / nt_obase) */
    int pl = nsh_prog_get(s->tess.ls, ep), ph = nsh_prog_get(s->tess.hs, ep), pd = nsh_prog_get(s->vs, ep), pp = s->ps ? nsh_prog_get(s->ps, ep) : -1;
    if (pl < 0 || ph < 0 || pd < 0 || (s->ps && pp < 0)) { c5_tcnt(C5T_PROG); return; }
    u64 lfa = 0, lfh = 0; u32 lfn = 0;   /* audit w11 W11-G1: the LS's fetch shader */
    if (g_nsh_prog[pl].fetch_reg >= 0) { w11_cnt(0);
        if (!g_w11_sfetch) { c5_tcnt(C5T_FETCH); return; }
        if (!w11_fetch_ptr(&s->ud[6], g_nsh_prog[pl].fetch_reg, &lfa) || !nsh_fetch_hash(lfa, ep, &lfh, &lfn)) { w11_cnt(2); c5_tcnt(C5T_FETCH); return; } }
    if (g_nsh_prog[ph].fetch_reg >= 0 || g_nsh_prog[pd].fetch_reg >= 0) { c5_tcnt(C5T_FETCH); return; }
    UdrPipelineCreate pc; NshDec dd; mem_fill(&pc, 0, sizeof pc);
    if (nsh_decode_tx(s, kind, &pc, &dd, 1) || dd.explicit_op) { c5_tcnt(C5T_STATE); return; }
    const u64 vbase = NSH_VER + 1000ull * (u64)g2s_native_guard + 100000ull * (u64)g2s_native_loopctl + 10000000ull * (u64)g2s_native_bias + 1000000000ull * (u64)g2s_invpos + 100000000000ull * (u64)g2s_native_spantab + 1000000000000ull * (u64)g2s_native_wext + 10000000000000ull * (u64)g2s_pkrtz + 100000000000000ull * (u64)g2s_native_sofs + 1000000000000000ull * (u64)g2s_native_pcf + 10000000000000000ull * G2S_N234_KEYBITS();   /* n234: gate bits (0 when all OFF) */   /* w4_shader S6: as ngf_shader.c (CS / tess / GS stage variants) */   /* w60_248 */   /* w60_218: + invariant position */
    const u32 ttp = (g_ngf_c5_tflip && (s->tess.topo == 2 || s->tess.topo == 3)) ? 5u - s->tess.topo : s->tess.topo;   /* w60_217 --ngf-c5-tess-flip (dev): output vertex order swapped */
    const u64 tsig = (u64)stride | (u64)icp << 16 | (u64)nloc << 24 | (u64)s->tess.part << 32 | (u64)ttp << 36;
    const u64 tsigd = hsw ? ((u64)ostride | (u64)icp << 16 | (u64)onloc << 24 | (u64)s->tess.part << 32 | (u64)ttp << 36) : tsig;   /* n450: the DS reads the HS's records */
    const u32 lmax = g_ngf_c5_tl1 ? 0x3F800000u : s->tess.maxl, lmin = g_ngf_c5_tl1 ? 0x3F800000u : s->tess.minl;   /* --ngf-c5-tess-l1 (dev): every level 1 (stage isolation) */
    u32 tfl = g_w11_tfcull ? 1u : 0u, tpcb = 0, tpcn = 0;   /* audit w11 W11-T1 / W11-T2 (G2SIn tess_flags; 0 = keys and translation unchanged) */
    if (cb[4]) w11_cnt(6);
    if (g_w11_tpc) { tfl |= 2; u32 npc = (cb[4] + 15) / 16, dsd[8]; int dsok = !c5_tcb_find(&s->ud[2], icp, s->tess.ppt, dsd) || (dsd[4] == cb[4] && dsd[5] == cb[5]);
        if (cb[4] && npc <= 30 && onloc + npc <= 32 && !(cb[4] & 3) && dsok) { tpcb = cb[5]; tpcn = cb[4]; w11_cnt(7); } else if (cb[4]) { w11_cnt(8); if (hsw) __atomic_add_fetch(&g_n450_hs[3], 1, __ATOMIC_RELAXED); } }   /* (n450: onloc == nloc in the pass-through layout) */
    const u64 tfk = (u64)tfl | (u64)tpcn << 8 | (u64)tpcb << 32;
    /* the base variants, in order (each stage's bindings are numbered after the previous stage's: LS user data 0, LS 1.., HS user data, HS, DS, PS) */
    u32 bv[4], nst = (s->ps && !(g_ngf_c5_tnops && !pc.ncolor)) ? 4u : 3u, base = 1, ub[2];   /* w60_190f --ngf-c5-tess-nops (dev): depth-only draws without their PS (stage isolation) */
    if (s->ps && nst == 3) c5_tcnt(C5T_NOPS);
    for (u32 st = 0; st < nst; st++) {
        u64 vk; int vx; NshReq *q = 0;
        if (st == 0) { vk = nsh_m(nsh_m(nsh_m(nsh_m(vbase, g_nsh_prog[pl].code_hash), 0x54534C53ull), tsig), (u64)s->tess.ls_nvgpr | (u64)s->tess.ls_nuser << 16 | (u64)base << 32);
            if (lfh) vk = nsh_m(nsh_m(vk, 0x5731314645ull), lfh);   /* audit w11 W11-G1: the fetch code is part of the LS variant */
            vx = c5_tfind(vk);
            if (vx < 0 && (q = (NshReq *)calloc(1, sizeof *q))) { q->stage = UDRC_VS; q->prog = (u32)pl; q->ty = 1; q->ty_nvgpr = s->tess.ls_nvgpr; q->ty_nuser = s->tess.ls_nuser; q->ty_vcc = 3; if (lfh) w11_req_fetch(q, lfa, 0); } }
        else if (st == 1) { vk = nsh_m(nsh_m(nsh_m(nsh_m(nsh_m(vbase, g_nsh_prog[ph].code_hash), 0x54534853ull), tsig), (u64)s->tess.hs_nvgpr | (u64)s->tess.hs_nuser << 16 | (u64)base << 32), (u64)lmax | (u64)lmin << 32);
            if (tfk) vk = nsh_m(nsh_m(vk, 0x5731315446ull), tfk);   /* audit w11 */
            if (tfx) vk = nsh_m(nsh_m(vk, 0x4E34353048ull), tfx);   /* n450 */
            vx = c5_tfind(vk);
            if (vx < 0 && (q = (NshReq *)calloc(1, sizeof *q))) { q->stage = UDRC_VS; q->prog = (u32)ph; q->ty = 1; q->ty_nvgpr = s->tess.hs_nvgpr; q->ty_nuser = s->tess.hs_nuser; q->ty_vcc = 3; } }
        else if (st == 2) { vk = nsh_m(nsh_m(nsh_m(nsh_m(nsh_m(vbase, g_nsh_prog[pd].code_hash), 0x54534453ull), tsigd), nsh_ty_vsig(&s->sh)), (u64)dd.fix_z | (u64)base << 32);
            if (tfk & ~1ull) vk = nsh_m(nsh_m(vk, 0x5731315446ull), tfk & ~1ull);   /* audit w11 (the DS: patch constants only) */
            if (tfx) vk = nsh_m(nsh_m(vk, 0x4E34353044ull), tfx);   /* n450 */
            vx = c5_tfind(vk);
            if (vx < 0) q = nsh_make_req(UDRC_VS, (u32)pd, dd.fix_z, 0, s, 0, 0); }
        else { const u32 zo = s->sh.ps_zorder, kill = s->sh.ps_kill, zexp = s->sh.ps_zexp, zw = s->ts.z_write, early = ((zo == 1 || zo == 3) && !zexp && !(kill && zw)) ? 1u : 0u;
            vk = nsh_m(nsh_ty_pre(&s->sh, vbase, g_nsh_prog[pp].code_hash, early), base);   /* (the same key as a two-stage draw's PS at this base: identical translation) */
            vx = c5_tfind(vk);
            if (vx < 0) q = nsh_make_req(UDRC_PS, (u32)pp, 0, early, s, 0, 0); }
        if (q) { q->base = base; if (st < 3) { q->tmode = 5 + st; q->tstride = stride; q->tcp = icp; q->tocp = icp; q->tnloc = nloc; q->tmaxl = lmax; q->tminl = lmin; q->tpart = s->tess.part; q->ttopo = ttp; }
            if (st == 1 || st == 2) { q->tflags = (st == 1 ? tfl : (tfl & 2)) | tfx; q->tpcb = tpcb; q->tpcn = tpcn; }   /* audit w11 */
            if (st == 2 && hsw) { q->tstride = ostride; q->tnloc = onloc; } }   /* n450: the DS's control-point records are the HS's */
        if (vx < 0) vx = c5_tvar(vk, q); else if (q) { free(q->fetch); free(q); }
        if (vx < 0) { c5_tcnt(C5T_FAIL); return; }
        int r = c5_tstate((u32)vx); if (r == 1 && win && g_w50_tw) { c5_pw_wait(1, (u32)vx); r = c5_tstate((u32)vx); g_w50_twn[r == 0 ? 0 : 1]++; }   /* n209 TESSWAIT (dev, OFF): wait as a non-tess draw does */
        if (r == 1) { c5_tcnt(C5T_PEND); return; } if (r == 2) { c5_tcnt(C5T_FAIL); return; }
        bv[st] = (u32)vx;
        if (st < 2) ub[st] = base - 1;
        base += g_nsh_var[vx].nbind + (st == 0 ? 1u : 0u);   /* (after the LS: the HS's user-data binding) */
    }
    if (base > UDR_MAX_BINDINGS) { c5_tcnt(C5T_NBIND); return; }
    nsh_shape_init();
    NgfC5W *cw = win ? (NgfC5W *)calloc(1, sizeof(NgfC5W)) : 0; if (cw) cw->ps = s->ps;
    if (win && !cw) { c5_tcnt(C5T_FAIL); return; }
    u32 sv[4]; static const u32 udi[4] = {6, 5, 2, 1};
    if (cw) {   /* the LS / HS user data: a fresh slot, copied into the ring (read-only, not re-copied at submit) */
        u32 kr = __atomic_fetch_add(&g_c5_tudn, 1, __ATOMIC_RELAXED), k = kr % C5_TUD_N; c5_tud_take(kr);
        for (u32 h = 0; h < 2 && !why; h++) { const NgfStageUd *u = &s->ud[h ? 5 : 6]; for (u32 i = 0; i < 16; i++) g_c5_tud[k][h][i] = (u->sgm >> i & 1) ? u->sg[i] : 0;
            u32 w2 = 0; u64 o = g_ngf_p1cr ? c5_copy_nd((u64)g_c5_tud[k][h], 64, &w2, &cw->rep) : c5_copy_s((u64)g_c5_tud[k][h], 64, &w2, 0, &cw->rep, C5RF_TUD);   /* P1c-R R24 */
            if (o == ~0ull || cw->nb >= C5_LB) { why = C5T_UDF; break; }
            UdrBinding b; h_memset(&b, 0, sizeof b); b.type = UDR_BIND_STORAGE_BUFFER; b.id = g_c5_ring; b.offset = o; b.range = 64; b.binding = ub[h];
            cw->src[cw->nb] = 0; cw->srcn[cw->nb] = 0; cw->sn[cw->nb] = 0; cw->b[cw->nb++] = b; } c5_tud_done(k); }
    int dg = 0;
    if (cw && g_ngf_c5_tdiag && __atomic_fetch_add(&g_c5_tdn, 1, __ATOMIC_RELAXED) < 16) {   /* w60_190d diag: what the draw supplies (indices, user data, levels, constants) */
        dg = 1; char t[20];
        say("  NGF C5 tess diag: LS 0x"); nsh_hex16(t, s->tess.ls); say(t); say(" HS 0x"); nsh_hex16(t, s->tess.hs); say(t); say(" DS 0x"); nsh_hex16(t, s->vs); say(t); say(" PS 0x"); nsh_hex16(t, s->ps); say(t);
        say(" kind "); say_dec((i64)kind); say(" count "); say_dec((i64)count); say(" off "); say_dec((i64)off); say(" inst "); say_dec((i64)s->ninst);
        say(" icp "); say_dec((i64)icp); say(" ocp "); say_dec((i64)s->tess.ocp); say(" ppt "); say_dec((i64)s->tess.ppt); say(" part "); say_dec((i64)s->tess.part); say(" topo "); say_dec((i64)s->tess.topo);
        { union { u32 u; float f; } a1, a2; a1.u = s->tess.maxl; a2.u = s->tess.minl; say(" levels "); say_dec((i64)(a2.f * 1000)); say(".."); say_dec((i64)(a1.f * 1000)); say(" (x1000)"); }
        say(" cb q"); say_dec((i64)cbq); for (u32 k = 0; k < 8; k++) { say(" "); say_dec((i64)cb[k]); }
        say(" state: ncol "); say_dec((i64)pc.ncolor); say(" dfmt "); say_dec((i64)pc.depth_format); say(" ztest "); say_dec((i64)pc.depth_test); say(" zwrite "); say_dec((i64)pc.depth_write); say(" zcmp "); say_dec((i64)pc.depth_compare);
        say(" cull "); say_dec((i64)pc.cull); say(" ccw "); say_dec((i64)pc.front_ccw); say(" clamp "); say_dec((i64)pc.depth_clamp); say(" bias "); say_dec((i64)pc.depth_bias);
        say(" stencil "); say_dec((i64)pc.stencil_test); say(" f "); say_dec((i64)pc.stencil_front.fail); say("/"); say_dec((i64)pc.stencil_front.depth_fail); say("/"); say_dec((i64)pc.stencil_front.pass); say(" cmp "); say_dec((i64)pc.stencil_front.compare); say(" wm "); say_dec((i64)pc.stencil_front.write_mask);   /* w60_190g diag: the draw's native pipeline state */
        say(" sgm LS "); c5_sayx(s->ud[6].sgm); say(" HS "); c5_sayx(s->ud[5].sgm); say(" DS "); c5_sayx(s->ud[2].sgm); say(" PS "); c5_sayx(s->ud[1].sgm); say("\n");
        if (kind != 2 && count) { u32 isz = (s->idx_size & 1) ? 4 : 2; u64 a = kind == 1 ? iaddr : iaddr + (u64)off * isz;
            if (a && nsh_rd_ok(a, (u64)count * isz)) { u32 mn = ~0u, mx = 0; u64 big = 0;
                for (u32 i = 0; i < count; i++) { u32 v = isz == 4 ? ((const u32 *)a)[i] : ((const u16 *)a)[i]; if (v < mn) mn = v; if (v > mx) mx = v; if (isz == 4 && v > 0x00FFFFFFu) big++; }
                say("    tess diag indices: size "); say_dec((i64)isz); say(" min "); say_dec((i64)mn); say(" max "); say_dec((i64)mx); say(" values > 2^24 "); say_dec((i64)big);
                say(" first"); for (u32 i = 0; i < 9 && i < count; i++) { say(" "); say_dec((i64)(isz == 4 ? ((const u32 *)a)[i] : ((const u16 *)a)[i])); } say("\n"); }
            else say("    tess diag indices: NOT READABLE\n"); }
        say("    tess diag user SGPRs LS"); for (u32 i = 0; i < 16; i++) { say(" "); c5_sayx(s->ud[6].sg[i]); } say("\n");
    }
    for (u32 st = 0; st < nst && !why; st++) {
        sv[st] = c5_tshape(cw, bv[st], &s->ud[udi[st]], &why, st, dg);
        if (sv[st] == ~0u) break;
        int r = c5_tstate(sv[st]); if (r == 1 && win && g_w50_tw) { c5_pw_wait(1, sv[st]); r = c5_tstate(sv[st]); g_w50_twn[r == 0 ? 2 : 3]++; }   /* n209 TESSWAIT (shaped stage; tess and GS) */
        if (r == 1) why = C5T_PEND; else if (r == 2) why = C5T_FAIL;
    }
    if (!why && cw && cw->bad) why = cw->bad == C5R_UNRES ? C5T_UNRES : C5T_FAIL;
    if (!win) { c5_cw_free(cw); if (why) c5_tcnt(why); return; }   /* outside the window: translation warm-up only */
    if (why) { c5_cw_free(cw); c5_tcnt(why); return; }
    if (g_ngf_c5_tzall && !pc.ncolor && pc.depth_format) { pc.depth_test = 1; pc.depth_write = 1; pc.depth_compare = UDR_CMP_ALWAYS; pc.cull = 0; }   /* w60_190g --ngf-c5-tess-zall (dev): depth-only draws always pass and write, no culling (stage isolation) */
    w50_twords(sv, nst, win);   /* n212 TWORDS */
    const UdrPipelineCreate *tpc = 0; u32 pid = c5_tpipe(sv, nst, &pc, icp, ub, &tpc);
    if (!pid || !tpc) { c5_cw_free(cw); c5_tcnt(C5T_PIPE); return; }
    if (g_w50_tsr && (w50_tf_isretry(pid) || w50_tlv_hit(sv, nst))) { c5_cw_free(cw); u64 n_ = g_w50_tsrn++; w50_tsr_say(n_, s, &pc, kind, count, nst); return; }   /* n212 TSKIPR (dev diagnostic); n213: also draws using a stage the A10 load made resident */
    u64 r0 = g_c5_n[C5R_REC]; c5_end_t(cw, s, 0, 0, kind, count, off, iaddr, tpc, pid); c5_cw_free(cw);
    if (g_c5_n[C5R_REC] != r0) { c5_tcnt(C5T_REC); if (tfl & 1) w11_cnt(9); if (hsw) __atomic_add_fetch(&g_n450_hs[2], 1, __ATOMIC_RELAXED); }
}
static void c5_tess_report(void) {
    if (!g_ngf_c5_tdraw) return;
    say("      native tessellation (--ngf-c5-tess-draw): GPU tessellationShader "); say(g_nsh_ids.tess ? "supported" : "NOT SUPPORTED - tessellated geometry is not drawn (reported, not silent)");
    if (g_ngf_c5_tflip) say(" [--ngf-c5-tess-flip: output vertex order swapped - dev winding test]");
    if (g_ngf_c5_tl1) say(" [--ngf-c5-tess-l1: every level forced to 1 - stage isolation test, not the original detail]"); say("\n       ");
    for (u32 i = 0; i < C5T_N; i++) { if (!g_c5_tn[i] && i > C5T_WIN) continue; say(" "); say(g_c5_tnm[i]); say(" "); say_dec((i64)g_c5_tn[i]); say(";"); }
    say(" n212 TWORDS resident by the wait "); say_dec((i64)g_w50_twd[0]); say(" / not "); say_dec((i64)g_w50_twd[1]); say(", keys failed once "); say_dec((i64)g_w50_ntfk); say(", of them made later "); say_dec((i64)g_w50_ntrp); if (g_w50_tsr) { say(", TSKIPR dropped "); say_dec((i64)g_w50_tsrn); } say(";");
    say(" n209 tess / GS pipelines not made: stage words not in memory "); say_dec((i64)g_w50_ttrn[0]); say(", other "); say_dec((i64)g_w50_ttrn[1]); if (g_w50_tr) { say(", TESSRETRY re-made "); say_dec((i64)g_w50_ttrn[2]); say(", reloads "); say_dec((i64)g_w50_ttrn[3]); } say(";");
    if (g_w50_tw) { say(" n209 TESSWAIT waited: base stage ready "); say_dec((i64)g_w50_twn[0]); say(" / still pending "); say_dec((i64)g_w50_twn[1]); say(", shaped stage ready "); say_dec((i64)g_w50_twn[2]); say(" / still pending "); say_dec((i64)g_w50_twn[3]); say(";"); } say("\n");
    for (u32 i = 0; i < g_c5_ntfail; i++) { const NshVar *x = &g_nsh_var[g_c5_tfail[i]]; char t[20]; nsh_hex16(t, x->prog < NSH_PROG_N ? g_nsh_prog[x->prog].addr : 0);
        say("        failed tessellation-path variant: code 0x"); say(t); say(" state "); say_dec((i64)x->state); say(" reason: "); say(x->reason < NSH_REASON_N ? g_nsh_reason[x->reason].txt : "?"); say("\n"); }
    say("        w11 TESS: draws whose LS calls a fetch shader "); say_dec((i64)g_w11_n[0]); say(" (given its code, --ngf-c5-stage-fetch "); say_dec((i64)g_w11_n[1]); say(", not readable "); say_dec((i64)g_w11_n[2]);
    say("); draws with HS -> DS patch constants "); say_dec((i64)g_w11_n[6]); say(" (DS reads of them return 0 unless mapped; mapped, --ngf-c5-tess-pc "); say_dec((i64)g_w11_n[7]); say(", not mapped "); say_dec((i64)g_w11_n[8]);
    say("); recorded with outer factors <= 0 culling (--ngf-c5-tess-tfcull) "); say_dec((i64)g_w11_n[9]); say("\n");   /* audit w11 */
    say("        n450 HSCP (switch 0x870 "); say(g_ngf_c5_probeps != 0x87f ? "ON (n371 default; 0x87f = off)" : "off"); say("): tessellated draws whose HS writes its own control points - rejected (layout not accepted) "); say_dec((i64)g_n450_hs[0]);
    say(", taken into the tessellation path "); say_dec((i64)g_n450_hs[1]); say(", recorded "); say_dec((i64)g_n450_hs[2]); say(", patch constants not mapped "); say_dec((i64)g_n450_hs[3]); say("\n");   /* n450 (agent GROUND, D16) */
}
/* ---- w60_214 (--ngf-gs, dev, off): geometry-shader draws (VGT stages ES + GS + copy VS) drawn as a native Vulkan VS -> GS -> FS
   pipeline. The ES becomes the vertex shader, the GS a geometry shader (gcn2spv gsn_mode 1 / 2); the copy VS is not drawn: its exports
   are read once (g2s_gsn_copymap) and become the geometry shader's outputs. No ring buffers, no PS4 ring layout at run time. ---- */
enum { C5G_SEEN, C5G_WIN, C5G_NOFEAT, C5G_PROG, C5G_COPY, C5G_ES, C5G_FETCH, C5G_STATE, C5G_INST, C5G_LIMIT, C5G_PEND, C5G_FAIL, C5G_UNRES, C5G_NBIND, C5G_PIPE, C5G_UDF, C5G_REC, C5G_PMADE, C5G_N };
static const char *const g_c5_gnm[C5G_N] = {"geometry-shader draws seen", "in the C5 window", "GPU without geometryShader (NOT drawn)", "ES / GS / copy VS not set or not readable",
    "copy VS not a plain copy (not drawn)", "ES record not mapped (not drawn)", "fetch shader in a stage (not drawn)", "unsupported state", "GS instancing (not drawn yet)",
    "over the GPU's geometry limits (not drawn)", "translation pending", "translation failed", "unresolved bindings", "too many bindings", "pipeline not made", "user-data copy failed",
    "recorded", "pipelines made"};
static volatile u64 g_c5_gn[C5G_N];
static void c5_gcnt(u32 r) { __atomic_add_fetch(&g_c5_gn[r], 1, __ATOMIC_RELAXED); }
/* REGRESSION GUARD FUR: missing fur. Cause: geometry-shader draws not made. Fixed: gs accepted. Check ch1_path before changing this (guards.py). */
static u32 c5_g_of_t(u32 why) { return why == C5T_PEND ? C5G_PEND : why == C5T_UNRES ? C5G_UNRES : why == C5T_NBIND ? C5G_NBIND : why == C5T_UDF ? C5G_UDF : C5G_FAIL; }
/* the copy VS analysis, once per program (code hash) */
enum { C5_GM_N = 128 };
typedef struct { u64 h; int ncomp; u32 maxv, nparam; u16 map[4 + 4 * 32]; const char *why; u32 so; } C5Gm;   /* n453: so = the copy VS also stores the position to the stream-out buffer */
static struct { u64 a; u32 n, fl; } g_n456_w[256]; static volatile u32 g_n456_wi; static volatile u64 g_n456_c[8];   /* n456 SOCHK (0x873): recorded stream-out windows, checked in game RAM one flip later: [0] windows checked, [1] triangles, [2] flag 0 (touches), [3] flag 1 (culled), [4] other flag, [5] windows all zero, [6] not readable */
static volatile u64 g_n453_n[8];   /* n453 SO: [0] stream-out draws seen, [1] switch off (dropped as before), [2] no buffer state / descriptor, [3] window not usable, [4] binding numbers, [5] recorded, [6] not recorded after the binding was added */
static C5Gm g_c5_gm[C5_GM_N]; static u32 g_c5_ngm;
static const C5Gm *c5_gmap(const NshProg *pg) {
    c5_lock(); for (u32 i = 0; i < g_c5_ngm; i++) if (g_c5_gm[i].h == pg->code_hash) { const C5Gm *m = &g_c5_gm[i]; c5_unlock(); return m; } c5_unlock();
    C5Gm m; h_memset(&m, 0, sizeof m); m.h = pg->code_hash; m.maxv = 0;
    m.ncomp = g2s_gsn_copymap((const u32 *)pg->code, pg->code_bytes / 4, &m.maxv, m.map, &m.nparam, &m.why);
    if (m.nparam & G2S_GSN_SO) { m.nparam &= ~G2S_GSN_SO; m.so = 1; }   /* n453 */
    c5_lock(); const C5Gm *r = 0;
    for (u32 i = 0; i < g_c5_ngm; i++) if (g_c5_gm[i].h == m.h) r = &g_c5_gm[i];
    if (!r && g_c5_ngm < C5_GM_N) { g_c5_gm[g_c5_ngm] = m; r = &g_c5_gm[g_c5_ngm++];
        say("  NGF C5 GS: copy VS 0x"); { char t[20]; nsh_hex16(t, pg->addr); say(t); } say(m.ncomp > 0 ? " mapped: components " : " NOT mapped: "); if (m.ncomp > 0) { say_dec((i64)m.ncomp); say(" maxv "); say_dec((i64)m.maxv); say(" params "); say_dec((i64)m.nparam); if (m.so) say(" + stream-out store of the position (n453)"); } else say(m.why ? m.why : "?"); say("\n"); }
    c5_unlock();
    if (!r) { static C5Gm full; full = m; return &full; }   /* (table full: not cached) */
    return r;
}
/* REGRESSION GUARD FUR: missing fur. Cause: geometry-shader draws not made. Fixed: gs accepted. Check ch1_path before changing this (guards.py). */
static u32 c5_gpipe(const u32 *sv, u32 nst, const UdrPipelineCreate *pb, const u32 *ubind, u32 maxv, u32 ocomp, const UdrPipelineCreate **out, int so) {
    u64 key = nsh_hb(0x47534950ull + maxv * 4096ull + ocomp + (so ? 1ull << 40 : 0), pb, (u64)((const u8 *)&pb->nbind - (const u8 *)pb));
    key = nsh_m(nsh_m(nsh_m(key, pb->depth_bias), (u64)nsh_bits(pb->bias_constant) | (u64)nsh_bits(pb->bias_slope) << 32), nsh_bits(pb->bias_clamp));
    for (u32 i = 0; i < nst; i++) key = nsh_m(key, (u64)g_nsh_var[sv[i]].key);
    if (g_w50_tr) w50_tpin(sv, nst);   /* n209 TESSRETRY: the stages' SPIR-V stays in memory (one reference each, kept) */
    if (g_ngf_p1cr) { u32 p1 = 0; if (c5_tp_begin(key, out, &p1)) return p1; }   /* P1c-R R15 */
    else { c5_lock(); for (u32 i = 0; i < g_c5_ntp; i++) if (g_c5_tp[i].key == key) { u32 p = g_c5_tp[i].pid; *out = g_c5_tp[i].pc; c5_unlock(); return p == ~0u ? 0 : p; } c5_unlock(); }
    u32 pid = 0; UdrPipelineCreateGs *G = (UdrPipelineCreateGs *)calloc(1, sizeof *G); UdrPipelineCreate *pc = G ? (UdrPipelineCreate *)malloc(sizeof *pc) : 0; int wmiss = 0;
    u32 n = 0, ok = G && pc;
    static const u32 stg[3] = {UDR_STAGE_VS, UDR_STAGE_GS, UDR_STAGE_PS};
    if (ok) { G->base = *pb; mem_fill(G->base.bind, 0, sizeof G->base.bind); G->base.push_bytes = 128; G->out_vertices = maxv; G->out_comps = ocomp;
        for (u32 k = 0; k < 2; k++) { G->base.bind[n].binding = ubind[k]; G->base.bind[n].type = UDR_BIND_STORAGE_BUFFER; G->base.bind[n].stages = 1u << stg[k]; G->base.bind[n].access = UDR_ACCESS_READ; n++; }
        for (u32 i = 0; i < nst && ok; i++) { const NshVar *x = &g_nsh_var[sv[i]]; if (!x->words || !x->nwords) { ok = 0; wmiss = 1; if (g_w50_tr) { nsh_lock(); NshVar *xw = &g_nsh_var[sv[i]]; if (xw->state == NV_READY && !xw->words) { xw->state = NV_ONDISK; } nsh_unlock(); (void)c5_tstate(sv[i]); g_w50_ttrn[3]++; } break; }   /* n209: words freed (NV_ONDISK) - n211: or never loaded (SP-1 recipe variant: READY from its recipe, words 0) -> marked on-disk, c5_tstate queues the load */
            for (u32 j = 0; j < x->nbind; j++) { if (n >= UDR_MAX_BINDINGS) { ok = 0; break; }
                G->base.bind[n].binding = x->b_binding[j]; G->base.bind[n].type = x->b_type[j]; G->base.bind[n].stages = 1u << stg[i]; G->base.bind[n].access = x->b_access[j]; n++; } }
        if (so && ok) { if (n >= UDR_MAX_BINDINGS) ok = 0; else { G->base.bind[n].binding = G2S_SO_BINDING; G->base.bind[n].type = UDR_BIND_STORAGE_BUFFER; G->base.bind[n].stages = 1u << UDR_STAGE_GS; G->base.bind[n].access = UDR_ACCESS_WRITE; n++; } }   /* n453: the stream-out window */
        n = nsh_bias_add(G->base.bind, n, (1u << UDR_STAGE_VS) | (1u << UDR_STAGE_PS) | (1u << UDR_STAGE_GS));
        G->base.nbind = n; }
    if (ok) {
        u32 sid[3] = {0, 0, 0};
        for (u32 i = 0; i < nst && ok; i++) { const NshVar *x = &g_nsh_var[sv[i]]; sid[i] = c5_new_id(); if (!sid[i]) { ok = 0; break; }
            UdrShaderCreate sc = {sid[i], stg[i], x->nwords}; nr_emit(UDR_OP_SHADER_CREATE, &sc, sizeof sc, x->words, 4ull * x->nwords);
            if (g_c5_ntp < 24) { char p[600], d[24]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_gs_spv_"); fmt_hex(d, g_c5_ntp); sb_s(&sb, d); sb_s(&sb, "_"); fmt_hex(d, i); sb_s(&sb, d); sb_s(&sb, ".spv");   /* dev: offline spirv-val (local run folder) */
                void *f = plat_open_write(p); if (f) { plat_write_bin(f, x->words, 4u * x->nwords); plat_close(f); } } }
        pid = ok ? c5_new_id() : 0;
        if (pid) { G->base.id = pid; G->base.vs = sid[0]; G->gs = sid[1]; G->base.ps = nst > 2 ? sid[2] : 0;
            nr_emit(UDR_OP_PIPELINE_CREATE_GS, G, sizeof *G, 0, 0); *pc = G->base; c5_gcnt(C5G_PMADE); }
    }
    free(G);
    if (!pid) { free(pc); pc = 0; }
    if (!pid) g_w50_ttrn[wmiss ? 0 : 1]++;   /* n209 (always counted) */
    if (!pid) w50_tf_note(key); else w50_tf_made(key, pid);   /* n212 TSKIPR bookkeeping (64 keys) */
    if (g_ngf_p1cr) { c5_tp_end(key, pid ? pid : (wmiss && g_w50_tr ? ~1u : 0), pc); *out = pc; return pid; }   /* P1c-R R15; n209 TESSRETRY: a transient failure is not kept */
    c5_lock(); u32 i = 0; for (; i < g_c5_ntp; i++) if (g_c5_tp[i].key == key) break;
    if (i < g_c5_ntp) { u32 p = g_c5_tp[i].pid; *out = g_c5_tp[i].pc; c5_unlock(); free(pc); return p == ~0u ? 0 : p; }
    if (g_c5_ntp < C5_TP_N) { g_c5_tp[g_c5_ntp].key = key; g_c5_tp[g_c5_ntp].pid = pid ? pid : ~0u; g_c5_tp[g_c5_ntp].pc = pc; g_c5_ntp++; } else { free(pc); pc = 0; pid = 0; }
    c5_unlock();
    *out = pc; return pid;
}
static volatile u64 g_w50_gsw[2];   /* n228 GSWAIT: GS base-stage waits that made the stage ready / still pending */
/* REGRESSION GUARD FUR: missing fur. Cause: geometry-shader draws not made. Fixed: gs accepted. Check ch1_path before changing this (guards.py). */
static void ngf_c5_gdraw(const NgfSt *s, u8 kind, u32 count, u32 off, u64 iaddr) {
    if (!g_nsh_on || g_c5_done || !g_c5_x) return;
    c5_gcnt(C5G_SEEN);
    int win = __atomic_load_n(&g_c5_cap, __ATOMIC_ACQUIRE) == 1; if (win) c5_gcnt(C5G_WIN);
    if (!g_nsh_ids.gs) { c5_gcnt(C5G_NOFEAT); return; }   /* reported: the device has no geometryShader */
    if (!s->gsn.es || !s->gsn.gs || !s->vs || (s->ps && !s->sh.ps_ok)) { c5_gcnt(C5G_PROG); return; }
    u32 ginst = 1;   /* audit w11 W11-G2: VGT_GS_INSTANCE_CNT (ENABLE bit 0, CNT bits 2-8 = instances) -> Vulkan Invocations; InvocationId is v7 (gsn_setup) */
    if (s->gsn.ninst & 1) { u32 cnt = (s->gsn.ninst >> 2) & 0x7F; w11_cnt(10); if (cnt > g_w11_n[15]) g_w11_n[15] = cnt;
        if (!g_w11_gsinst) { c5_gcnt(C5G_INST); return; }   /* GS instancing (VGT_GS_INSTANCE_CNT enable): not drawn without the option */
        if (!cnt || cnt > 32) { w11_cnt(12); c5_gcnt(C5G_INST); return; }   /* (32 = the Vulkan minimum of maxGeometryShaderInvocations) */
        ginst = cnt; }
    if (s->gsn.so & 0xF) w11_cnt(13);   /* audit w11 W11-G3: stream-out enabled - its buffer writes are not emulated (always counted) */
    u32 gfl = (g_w11_gss0 && !(s->gsn.so & 0x8000007Fu)) ? 1u : 0u;   /* --ngf-gs-s0: no stream-out, RAST_STREAM 0, no stream mask */
    if (s->ts.topo_ok != 1) { c5_gcnt(C5G_STATE); return; }
    u32 vpp = s->ts.topo == UDR_TOPO_POINTS ? 1u : (s->ts.topo == UDR_TOPO_LINES || s->ts.topo == UDR_TOPO_LINESTRIP) ? 2u : 3u;
    u32 ep = (u32)g_nsh_flips + 1;
    int pe = nsh_prog_get(s->gsn.es, ep), pg = nsh_prog_get(s->gsn.gs, ep), pv = nsh_prog_get(s->vs, ep), pp = s->ps ? nsh_prog_get(s->ps, ep) : -1;
    if (pe < 0 || pg < 0 || pv < 0 || (s->ps && pp < 0)) { c5_gcnt(C5G_PROG); return; }
    if (g_nsh_prog[pg].fetch_reg >= 0) { c5_gcnt(C5G_FETCH); return; }   /* (the ES may have a fetch shader: it is a vertex-like stage; the GS may not) */
    u64 efa = 0, efh = 0; u32 efn = 0;   /* audit w11 W11-G1: the ES's fetch shader (without the option its translation fails: "native: fetch shader code not given") */
    if (g_nsh_prog[pe].fetch_reg >= 0) { w11_cnt(3);
        if (g_w11_sfetch && (!w11_fetch_ptr(&s->ud[4], g_nsh_prog[pe].fetch_reg, &efa) || !nsh_fetch_hash(efa, ep, &efh, &efn))) { w11_cnt(5); c5_gcnt(C5G_FETCH); return; } }
    const C5Gm *gm = c5_gmap(&g_nsh_prog[pv]);
    if (gm->ncomp <= 0) { c5_gcnt(C5G_COPY); return; }
    /* n453 (agent GROUND, switch 0x873; kb/recon/SUBSYSTEMS/decals.md): a copy VS that stores the position to the stream-out buffer. Every input triangle
       writes 48 bytes (3 emitted vertices x 4 dwords) in input order, so the geometry stage writes them itself: storage buffer = the game's stream-out
       window [buffer base + start offset, + triangles x 48), a GPU-written range like a compute output (written back to game RAM by the write-back). */
    u64 soa = 0; u32 son = 0;
    /* REGRESSION GUARD DECAL (n431): the decal stream-out draws are drawn natively (before: refused). 0x881 = old behaviour (control). */
    if (gm->so) { __atomic_add_fetch(&g_n453_n[0], 1, __ATOMIC_RELAXED);
        if (NGF_SO_OFF(g_ngf_c5_probeps)) { __atomic_add_fetch(&g_n453_n[1], 1, __ATOMIC_RELAXED); c5_gcnt(C5G_COPY); return; }   /* switch off: not drawn, as before */
        const NgfStageUd *uv = &s->ud[2]; u64 tp = (uv->sgm & 0xC) == 0xC ? ((u64)uv->sg[2] | (u64)uv->sg[3] << 32) : 0, sb = 0;   /* VS stage user SGPR 2 / 3 -> stream-out buffer table, V# 0 */
        if (tp && !(tp & 3) && mem_ok(tp, 16)) { const u32 *vw = (const u32 *)tp; sb = (u64)vw[0] | (u64)(vw[1] & 0xFFu) << 32; }
        u32 ntri = count / 3, wb = s->gsn.so_size > s->gsn.so_off ? (s->gsn.so_size - s->gsn.so_off) * 4u : 0;
        { static volatile u32 s_l; if (__atomic_add_fetch(&s_l, 1, __ATOMIC_RELAXED) <= 12) { say("  n453 SO draw: table "); say_hex(tp); say(" base "); say_hex(sb); say(" size dw "); say_dec((i64)s->gsn.so_size); say(" stride dw "); say_dec((i64)s->gsn.so_stride);
            say(" offset dw "); say_dec((i64)s->gsn.so_off); say(" count "); say_dec((i64)count); say(" kind "); say_dec((i64)kind); say(" vpp "); say_dec((i64)(s->ts.topo == UDR_TOPO_POINTS ? 1 : 3)); say(" maxv "); say_dec((i64)gm->maxv); say(" so cfg "); say_hex(s->gsn.so); say("\n"); } }
        if (!sb || !wb || s->gsn.so_stride != 4) { __atomic_add_fetch(&g_n453_n[2], 1, __ATOMIC_RELAXED); c5_gcnt(C5G_COPY); return; }
        soa = sb + (u64)s->gsn.so_off * 4; son = ntri * 48u < wb ? ntri * 48u : wb;
        if (!ntri || gm->maxv != 3 || (soa & 3) || !nm_cand(soa, son, UDR_BIND_STORAGE_BUFFER)) { __atomic_add_fetch(&g_n453_n[3], 1, __ATOMIC_RELAXED); c5_gcnt(C5G_COPY); return; } }
    if (soa) gfl |= 2u;   /* n453: the geometry stage writes the stream-out window (gcn2spv gsn_flags bit 1) */
    u32 esdw = g2s_gsn_esdwords((const u32 *)g_nsh_prog[pe].code, g_nsh_prog[pe].code_bytes / 4);
    if (!esdw || esdw > 64) { c5_gcnt(C5G_ES); return; }
    u32 nloc = (esdw + 3) / 4, maxv = gm->maxv, ncomp = (u32)gm->ncomp, oprim = s->gsn.oprim > 2 ? 2u : s->gsn.oprim, ocomp = 4u * (1u + gm->nparam);
    if (maxv > g_nsh_ids.gs_maxv || ocomp > g_nsh_ids.gs_maxc || maxv * ocomp > g_nsh_ids.gs_maxtot) { c5_gcnt(C5G_LIMIT); return; }
    UdrPipelineCreate pc; NshDec dd; mem_fill(&pc, 0, sizeof pc);
    if (nsh_decode_tx(s, kind, &pc, &dd, 2) || dd.explicit_op) { c5_gcnt(C5G_STATE); return; }
    pc.topology = s->ts.topo; pc.primitive_restart = 0;
    const u64 vbase = NSH_VER + 1000ull * (u64)g2s_native_guard + 100000ull * (u64)g2s_native_loopctl + 10000000ull * (u64)g2s_native_bias + 1000000000ull * (u64)g2s_invpos + 100000000000ull * (u64)g2s_native_spantab + 1000000000000ull * (u64)g2s_native_wext + 10000000000000ull * (u64)g2s_pkrtz + 100000000000000ull * (u64)g2s_native_sofs + 1000000000000000ull * (u64)g2s_native_pcf + 10000000000000000ull * G2S_N234_KEYBITS();   /* n234: gate bits (0 when all OFF) */   /* w4_shader S6: as ngf_shader.c (CS / tess / GS stage variants) */   /* w60_248 */   /* w60_218: + invariant position */
    u64 gsig = (u64)nloc | (u64)vpp << 8 | (u64)maxv << 16 | (u64)ncomp << 32 | (u64)oprim << 40 | (u64)gm->nparam << 44;
    gsig = nsh_m(gsig, gm->h);
    if (ginst > 1 || gfl) gsig = nsh_m(gsig, 0x5731314753ull + ginst + ((u64)gfl << 8));   /* audit w11 (1 / 0: keys unchanged) */
    u32 bv[3], nst = s->ps ? 3u : 2u, base = 1, ub[2];
    for (u32 st = 0; st < nst; st++) {
        u64 vk; int vx; NshReq *q = 0;
        if (st == 0) { vk = nsh_m(nsh_m(nsh_m(nsh_m(vbase, g_nsh_prog[pe].code_hash), 0x47534553ull), (u64)nloc), (u64)s->gsn.es_nvgpr | (u64)s->gsn.es_nuser << 16 | (u64)base << 32);
            if (efh) vk = nsh_m(nsh_m(vk, 0x5731314645ull), efh);   /* audit w11 W11-G1 */
            vx = c5_tfind(vk);
            if (vx < 0 && (q = (NshReq *)calloc(1, sizeof *q))) { q->stage = UDRC_VS; q->prog = (u32)pe; q->ty = 1; q->ty_nvgpr = s->gsn.es_nvgpr; q->ty_nuser = s->gsn.es_nuser; q->ty_vcc = 3; q->gmode = 1; q->gnloc = nloc; if (efh) w11_req_fetch(q, efa, 3); } }
        else if (st == 1) { vk = nsh_m(nsh_m(nsh_m(nsh_m(nsh_m(vbase, g_nsh_prog[pg].code_hash), 0x47534753ull), gsig), (u64)s->gsn.gs_nvgpr | (u64)s->gsn.gs_nuser << 16 | (u64)base << 32), (u64)dd.fix_z);
            vx = c5_tfind(vk);
            if (vx < 0 && (q = (NshReq *)calloc(1, sizeof *q))) { q->stage = UDRC_VS; q->prog = (u32)pg; q->ty = 1; q->ty_nvgpr = s->gsn.gs_nvgpr; q->ty_nuser = s->gsn.gs_nuser; q->ty_vcc = 3; q->fix_z = dd.fix_z;
                q->gmode = 2; q->gnloc = nloc; q->gvpp = vpp; q->gmaxv = maxv; q->gncomp = ncomp; q->goprim = oprim; q->gninst = ginst; q->gflags = gfl; q->gnparam = gm->nparam; for (u32 k = 0; k < 4 + 4 * 32; k++) q->gmap[k] = gm->map[k]; } }
        else { const u32 zo = s->sh.ps_zorder, kill = s->sh.ps_kill, zexp = s->sh.ps_zexp, zw = s->ts.z_write, early = ((zo == 1 || zo == 3) && !zexp && !(kill && zw)) ? 1u : 0u;
            vk = nsh_m(nsh_ty_pre(&s->sh, vbase, g_nsh_prog[pp].code_hash, early), base);
            vx = c5_tfind(vk);
            if (vx < 0) q = nsh_make_req(UDRC_PS, (u32)pp, 0, early, s, 0, 0); }
        if (q) q->base = base;
        if (vx < 0) vx = c5_tvar(vk, q); else if (q) { free(q->fetch); free(q); }
        if (vx < 0) { c5_gcnt(C5G_FAIL); return; }
        int r = c5_tstate((u32)vx);
        if (r == 1 && win && g_w50_tw) { c5_pw_wait(1, (u32)vx); r = c5_tstate((u32)vx); g_w50_gsw[r == 0 ? 0 : 1]++; }   /* n228 GSWAIT: the GS base stages wait like the tessellation ones (TESSWAIT) instead of dropping the draw while translation is pending */
        if (r == 1) { c5_gcnt(C5G_PEND); return; } if (r == 2) { c5_gcnt(C5G_FAIL); return; }
        bv[st] = (u32)vx;
        if (st < 2) ub[st] = base - 1;
        base += g_nsh_var[vx].nbind + (st == 0 ? 1u : 0u);   /* (after the ES: the GS's user-data binding) */
    }
    if (base > UDR_MAX_BINDINGS) { c5_gcnt(C5G_NBIND); return; }
    if (soa && base > G2S_SO_BINDING) { __atomic_add_fetch(&g_n453_n[4], 1, __ATOMIC_RELAXED); c5_gcnt(C5G_NBIND); return; }   /* n453: binding 45 must be free */
    nsh_shape_init();
    NgfC5W *cw = win ? (NgfC5W *)calloc(1, sizeof(NgfC5W)) : 0; if (cw) cw->ps = s->ps;
    if (win && !cw) { c5_gcnt(C5G_FAIL); return; }
    u32 sv[3], why = 0; static const u32 udi[3] = {4, 3, 1};   /* Gnm stage user data: ES 4, GS 3, PS 1 */
    if (cw) {   /* the ES / GS user data: a fresh slot, copied into the ring (read-only) */
        u32 kr = __atomic_fetch_add(&g_c5_tudn, 1, __ATOMIC_RELAXED), k = kr % C5_TUD_N; c5_tud_take(kr);
        for (u32 h = 0; h < 2 && !why; h++) { const NgfStageUd *u = &s->ud[h ? 3 : 4]; for (u32 i = 0; i < 16; i++) g_c5_tud[k][h][i] = (u->sgm >> i & 1) ? u->sg[i] : 0;
            u32 w2 = 0; u64 o = g_ngf_p1cr ? c5_copy_nd((u64)g_c5_tud[k][h], 64, &w2, &cw->rep) : c5_copy_s((u64)g_c5_tud[k][h], 64, &w2, 0, &cw->rep, C5RF_TUD);   /* P1c-R R24 */
            if (o == ~0ull || cw->nb >= C5_LB) { why = C5T_UDF; break; }
            UdrBinding b; h_memset(&b, 0, sizeof b); b.type = UDR_BIND_STORAGE_BUFFER; b.id = g_c5_ring; b.offset = o; b.range = 64; b.binding = ub[h];
            cw->src[cw->nb] = 0; cw->srcn[cw->nb] = 0; cw->sn[cw->nb] = 0; cw->b[cw->nb++] = b; } c5_tud_done(k); }
    for (u32 st = 0; st < nst && !why; st++) {
        sv[st] = c5_tshape(cw, bv[st], &s->ud[udi[st]], &why, st, 0);
        if (sv[st] == ~0u) break;
        int r = c5_tstate(sv[st]); if (r == 1 && win && g_w50_tw) { c5_pw_wait(1, sv[st]); r = c5_tstate(sv[st]); g_w50_twn[r == 0 ? 2 : 3]++; }   /* n209 TESSWAIT (shaped stage; tess and GS) */
        if (r == 1) why = C5T_PEND; else if (r == 2) why = C5T_FAIL;
    }
    if (!why && cw && cw->bad) why = cw->bad == C5R_UNRES ? C5T_UNRES : C5T_FAIL;
    if (!win) { c5_cw_free(cw); if (why) c5_gcnt(c5_g_of_t(why)); return; }   /* outside the window: translation warm-up only */
    if (!why && soa) {   /* n453: the stream-out window as a written span candidate (resolved at submission like a compute output; placeholder = the ring's zero region) */
        if (cw->nb >= C5_LB) why = C5T_NBIND;
        else { UdrBinding b; h_memset(&b, 0, sizeof b); b.type = UDR_BIND_STORAGE_BUFFER; b.id = g_c5_ring; b.offset = 0; b.range = C5_ALIGN; b.binding = G2S_SO_BINDING;
            cw->src[cw->nb] = 0; cw->srcn[cw->nb] = 0; cw->sn[cw->nb] = 0; cw->na[cw->nb] = soa; cw->nl[cw->nb] = son | 0x80000000u; cw->b[cw->nb++] = b; c5_cnt(C5R_GPUW, 1); } }
    if (why) { c5_cw_free(cw); c5_gcnt(c5_g_of_t(why)); return; }
    w50_twords(sv, nst, win);   /* n212 TWORDS */
    const UdrPipelineCreate *gpc = 0; u32 pid = c5_gpipe(sv, nst, &pc, ub, maxv, ocomp, &gpc, soa != 0);
    if (!pid || !gpc) { c5_cw_free(cw); c5_gcnt(C5G_PIPE); return; }
    if (g_w50_tsr && (w50_tf_isretry(pid) || w50_tlv_hit(sv, nst))) { c5_cw_free(cw); u64 n_ = g_w50_tsrn++; w50_tsr_say(n_, s, &pc, kind, count, nst); return; }   /* n212 TSKIPR (dev diagnostic); n213: also draws using a stage the A10 load made resident */
    u64 r0 = g_c5_n[C5R_REC]; c5_end_t(cw, s, 0, 0, kind, count, off, iaddr, gpc, pid); c5_cw_free(cw);
    if (soa) __atomic_add_fetch(&g_n453_n[g_c5_n[C5R_REC] != r0 ? 5 : 6], 1, __ATOMIC_RELAXED);
    if (soa && g_c5_n[C5R_REC] != r0) { u32 wi = __atomic_fetch_add(&g_n456_wi, 1, __ATOMIC_RELAXED) & 255; g_n456_w[wi].a = soa; g_n456_w[wi].n = son; g_n456_w[wi].fl = (u32)g_ngf_flips; }   /* n456 */
    if (g_c5_n[C5R_REC] != r0) { c5_gcnt(C5G_REC); if (ginst > 1) w11_cnt(11); if (gfl & 1) w11_cnt(14); }
}
static void c5_gs_report(void) {
    if (!g_ngf_gs) return;
    say("      native geometry stage (--ngf-gs): GPU geometryShader "); say(g_nsh_ids.gs ? "supported" : "NOT SUPPORTED - geometry-shader effects (fur, fibres) are not drawn (reported, not silent)");
    if (g_nsh_ids.gs) { say(" (max output vertices "); say_dec((i64)g_nsh_ids.gs_maxv); say(", components "); say_dec((i64)g_nsh_ids.gs_maxc); say(", total "); say_dec((i64)g_nsh_ids.gs_maxtot); say(")"); }
    say("\n       ");
    for (u32 i = 0; i < C5G_N; i++) { if (!g_c5_gn[i] && i > C5G_WIN) continue; say(" "); say(g_c5_gnm[i]); say(" "); say_dec((i64)g_c5_gn[i]); say(";"); } say("\n");
    say("        n228 GSWAIT base-stage waits: ready after the wait "); say_dec((i64)g_w50_gsw[0]); say(", still pending (dropped) "); say_dec((i64)g_w50_gsw[1]); say("\n");
    say("        w11 GS: draws whose ES calls a fetch shader "); say_dec((i64)g_w11_n[3]); say(" (given its code, --ngf-c5-stage-fetch "); say_dec((i64)g_w11_n[4]); say(", not readable "); say_dec((i64)g_w11_n[5]);
    say("); GS instancing draws "); say_dec((i64)g_w11_n[10]); say(" (largest count "); say_dec((i64)g_w11_n[15]); say("; recorded as invocations, --ngf-gs-inst "); say_dec((i64)g_w11_n[11]); say(", count 0 / over 32 "); say_dec((i64)g_w11_n[12]);
    say("); stream-out enabled (NOT emulated) "); say_dec((i64)g_w11_n[13]); say("; recorded with --ngf-gs-s0 "); say_dec((i64)g_w11_n[14]); say("\n");   /* audit w11 */
    say("        n456 SOCHK: windows checked in game RAM one flip later "); say_dec((i64)g_n456_c[0]); say(", triangles "); say_dec((i64)g_n456_c[1]); say(", flag 0 (touches the decal) "); say_dec((i64)g_n456_c[2]); say(", flag 1 (culled) "); say_dec((i64)g_n456_c[3]); say(", other flag "); say_dec((i64)g_n456_c[4]); say(", windows all zero "); say_dec((i64)g_n456_c[5]); say(", not readable "); say_dec((i64)g_n456_c[6]); say("\n");
    say("        n453 SO (0x881 = off: "); say(NGF_SO_OFF(g_ngf_c5_probeps) ? "off" : "ON"); say("): stream-out draws seen "); say_dec((i64)g_n453_n[0]); say(", switch off (not drawn) "); say_dec((i64)g_n453_n[1]); say(", no buffer state / descriptor "); say_dec((i64)g_n453_n[2]);
    say(", window not usable "); say_dec((i64)g_n453_n[3]); say(", binding numbers "); say_dec((i64)g_n453_n[4]); say(", recorded "); say_dec((i64)g_n453_n[5]); say(", binding added but not recorded "); say_dec((i64)g_n453_n[6]); say("\n");
    for (u32 i = 0; i < g_c5_ngm && i < 32; i++) { const C5Gm *m = &g_c5_gm[i]; if (m->ncomp > 0) continue; say("        copy VS not mapped: "); say(m->why ? m->why : "?"); say("\n"); }
}
/* ngf_submit.c: the draw lists of one submitted command buffer, in submission order */
/* w60_134: the game memory of a record's read-only buffers and indices is copied AGAIN at submit (into the same ring bytes): the GPU
   reads memory when the list executes, and the game may write constants after the draw call that uses them (E6 reads at submit). */
static void c5_recopy(u64 base, u64 bytes, u64 off) {
    if (!base || !bytes || !nsh_rd_ok(base, bytes)) return;
    u64 b4 = (bytes + 3) & ~3ull;
    for (u64 done = 0; done < b4; ) {
        u64 n = b4 - done > (4u << 20) ? (4u << 20) : b4 - done, src = n > bytes - done ? bytes - done : n;
        nr_room_wait(n + 64);
        UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = off + done; bw.bytes = n;
        __atomic_add_fetch(&g_w50_bws[3], (u64)src, __ATOMIC_RELAXED); nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, (const void *)(base + done), src);
        done += n;
    }
    c5_cnt(C5R_RECOPY, bytes);
}
static void ngf_c5_submit(const NgfDraw *d, u32 n) {
    int on = __atomic_load_n(&g_c5_sub, __ATOMIC_ACQUIRE);
    u32 k0 = 0;
    c5_lock(); k0 = g_c5_nord;
    for (u32 i = 0; i < n; i++) {
        if (g_w50_camcb && d[i].xi) { const NgfX *Xc_ = &g_c5_x[(d[i].xi - 1) & (C5_X_N - 1)]; if (Xc_->ps == 0x24f32af00ull && Xc_->kind <= 2) w50_camcb_x(Xc_); }   /* w50 CAMCB (dev, OFF) */
        if (g_ngf_c5_probeps && d[i].xi && g_c5_ep >= g_w50_probe_from) { u32 xs_ = (d[i].xi - 1) & (C5_X_N - 1); const NgfX *Xp = &g_c5_x[xs_];   /* w50 PSPROBE-SUB (dev): the probed PS's draws at submission */
            if (Xp->ps == g_ngf_c5_probeps && Xp->kind <= 2) { static volatile u32 s_sb; if (s_sb++ < 120) { say("  w50 PSPROBE-SUB ep "); say_dec((i64)g_c5_ep); say(" xi "); say_dec(d[i].xi); say(" rec ep "); say_dec(Xp->ep);
                say(!on ? " SUBOUT(recording closed)" : (g_ngf_c5_recyc && g_c5_xgen && (g_c5_xgen[xs_] != (u16)((d[i].xi - 1) >> 16) || (u64)Xp->ep < g_c5_fle)) ? " RECYCLED" : g_c5_nord >= C5_X_N ? " ORDER-FULL" : " queued"); say("\n"); } } }
        if (!d[i].xi) { if (on) g_c5_n[d[i].kind == 4 ? C5R_CSNOREC : C5R_NOREC]++; continue; }   /* a draw of the frame without a record (made before recording opened, or not recordable: counted at record time) */
        if (!on) { g_c5_n[C5R_SUBOUT]++; { u32 xs0 = (d[i].xi - 1) & (C5_X_N - 1); if (!g_ngf_c5_recyc || !g_c5_xgen || g_c5_xgen[xs0] == (u16)((d[i].xi - 1) >> 16)) nm_rf_close_l(&g_c5_x[xs0].rep, 0); } continue; }   /* recorded, but submitted with another frame (w60_254 R30: never executed) */
        if (g_c5_nord < C5_X_N) { u32 xs = (d[i].xi - 1) & (C5_X_N - 1);
            if (g_ngf_c5_recyc && g_c5_xgen && (g_c5_xgen[xs] != (u16)((d[i].xi - 1) >> 16) || (u64)g_c5_x[xs].ep < g_c5_fle)) { g_c5_n[C5R_XRECY]++; continue; }   /* w60_215: slot reused */
            g_c5_x[xs].n325_ck = g_n325_ck; g_c5_x[xs].n325_sk = g_n325_sk; g_c5_x[xs].n325_li = i;   /* n325 UIORD (diagnostic) */
            g_c5_ord[g_c5_nord++] = xs + 1; g_c5_n[C5R_SUB]++; } else { if (g_ngf_p1cr) g_c5_n[C5R_P1ORDF]++; { u32 xs0 = (d[i].xi - 1) & (C5_X_N - 1); if (!g_ngf_c5_recyc || !g_c5_xgen || g_c5_xgen[xs0] == (u16)((d[i].xi - 1) >> 16)) nm_rf_close_l(&g_c5_x[xs0].rep, 0); } } }   /* w60_254 R30: not executed */   /* P1c-R R23 (gate) */
    u32 k1 = g_c5_nord;
    c5_unlock();
    if (g_w50_dglate && g_w50_dgsl && !g_c5_sn && g_c5_bsn) for (u32 k = k0; k < k1; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1];   /* n254 LATE */
        if ((u64)X->ep < g_c5_fep) continue;
        for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j, hd = g_c5_bsn[i]; if (!hd || !g_c5_bsrc[i] || !g_c5_bsrn[i] || g_c5_bsrn[i] == 0xFFFFFFFFu) continue;
            u64 a_ = g_c5_bsrc[i], n_ = g_c5_bsrn[i] < 65536u ? g_c5_bsrn[i] : 65536u; if (!nsh_rd_ok(a_, n_)) continue;
            u64 key_ = 0, h_ = 0; { int lr_ = 0; if (g_w50_dgxa) for (u32 v_ = 0; v_ < 2 && !lr_; v_++) { u64 nb_ = g_c5_bsrn[i] - (v_ ? 256u : 0u); u64 k_ = a_ | ((nb_ & 0xFFFFFFu) << 40), hh_ = ((a_ >> 4) ^ nb_ * 0x9E37u) & 65535; if (__atomic_load_n(&g_w50_dgxa[hh_], __ATOMIC_RELAXED) == k_) { lr_ = 1; key_ = k_; h_ = hh_; } }
              if (!lr_) continue; }   /* only learned (exact) ranges: their copies are the draw-call bytes */
            u32 hs = (u32)c5_hash((const u8 *)a_, n_) | 1u;
            __atomic_add_fetch(&g_w50_dgln[0], 1, __ATOMIC_RELAXED);
            u64 *sl = &g_w50_dgsl[h_ * 2]; u32 prev = sl[0] == key_ ? (u32)sl[1] : 0;
            if (hs == hd) __atomic_add_fetch(&g_w50_dgln[1], 1, __ATOMIC_RELAXED);
            else if (!prev) __atomic_add_fetch(&g_w50_dgln[4], 1, __ATOMIC_RELAXED);
            else if (hd == prev || g_w50_dglate == 2) { __atomic_add_fetch(&g_w50_dgln[3], 1, __ATOMIC_RELAXED); c5_recopy(g_c5_bsrc[i], g_c5_bsrn[i], g_c5_b[i].offset);   /* late update: the submit bytes are the intended data */
                if (g_w50_dglt < 64) { g_w50_dglt++; char t_[20]; say("  n254 LATE refresh flip "); say_dec((i64)g_c5_fl); nsh_hex16(t_, a_); say(" a 0x"); say(t_ + 6); say(" bytes "); say_dec((i64)g_c5_bsrn[i]); nsh_hex16(t_, X->ps); say(" ps 0x"); say(t_ + 7); say("\n"); } }
            else __atomic_add_fetch(&g_w50_dgln[2], 1, __ATOMIC_RELAXED);
            sl[0] = key_; sl[1] = hs; } }
    if (g_w50_dgen && !g_c5_sn && g_c5_bsn && g_nm_ba && g_nm_bl) for (u32 k = k0; k < k1; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1];   /* n249 DGEN compact: RMIR bindings, the game's bytes at its submit vs at the draw call */
        if ((u64)X->ep < g_c5_fep) continue;
        for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j, hv = g_c5_bsn[i]; if (!hv || g_c5_bsrn[i] != 0xFFFFFFFFu) continue; u64 a_ = g_nm_ba[i], n_ = g_nm_bl[i] < 65536u ? g_nm_bl[i] : 65536u; if (!a_ || !nsh_rd_ok(a_, n_)) continue;
            __atomic_add_fetch(&g_w50_dsbn[0], 1, __ATOMIC_RELAXED);
            if (((u32)c5_hash((const u8 *)a_, n_) | 1u) != hv) { __atomic_add_fetch(&g_w50_dsbn[1], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w50_dgn[0], 1, __ATOMIC_RELAXED);
                int ce_ = 0; { u64 e_ = a_ + (g_nm_bl[i] < 4096u ? g_nm_bl[i] : 4096u); for (u64 l_ = a_ >> 6; l_ <= (e_ - 1) >> 6 && !ce_; l_++) if (ngf_cel_slot(l_ + 1, 0) >= 0) ce_ = 1; }   /* n253: inside a CE dump destination (any 64-byte line of its first 4 KB) */
                int gw_ = 0; { u64 e2_ = a_ + g_nm_bl[i]; c5_lock(); u32 f_ = nm_iv_first(a_); gw_ = f_ < g_nm_niv && g_nm_ivl[f_] < e2_; c5_unlock(); } if (gw_) __atomic_add_fetch(&g_w50_dgce[3], 1, __ATOMIC_RELAXED);   /* n257: overlaps GPU-written memory */
                __atomic_add_fetch(&g_w50_dgce[ce_ ? 0 : 1], 1, __ATOMIC_RELAXED);
                if (g_w50_dgll < 256) { g_w50_dgll++; char t_[20]; say("  n253 DGEN LEARN flip "); say_dec((i64)g_c5_fl); nsh_hex16(t_, a_); say(" a 0x"); say(t_ + 6); say(" bytes "); say_dec((i64)g_nm_bl[i]); say(" kind "); say_dec((i64)X->kind); nsh_hex16(t_, X->ps); say(" ps 0x"); say(t_ + 7); say(ce_ ? " CE-DEST" : " ram"); say(gw_ ? " GPUW" : ""); say("\n"); }
                if (gw_ && g_w50_dgnogw) continue;   /* n257 -nogw: not learned */
                if (ce_ && g_w50_dgnoce) { __atomic_add_fetch(&g_w50_dgce[2], 1, __ATOMIC_RELAXED); continue; }   /* n253 -noce: never learned */
                if (g_w50_dgx && g_w50_dgxa) { u64 key_ = a_ | ((u64)(g_nm_bl[i] & 0xFFFFFFu) << 40), h_ = ((a_ >> 4) ^ (u64)g_nm_bl[i] * 0x9E37u) & 65535; if (g_w50_dgxa[h_] != key_) { g_w50_dgxa[h_] = key_; __atomic_add_fetch(&g_w50_dgn[1], 1, __ATOMIC_RELAXED); } }   /* n251 exact */
                else for (u64 si = a_ >> NM_SH; si <= (a_ + g_nm_bl[i] - 1) >> NM_SH; si++) { u32 h_ = (u32)(si & 65535); if (g_w50_dgk[h_] != si + 1) { g_w50_dgk[h_] = si + 1; __atomic_add_fetch(&g_w50_dgn[1], 1, __ATOMIC_RELAXED); } } } } }
    if ((g_w50_dsb || g_w50_dgen) && g_c5_sn && g_c5_bsn) for (u32 k = k0; k < k1; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1];   /* n247 DRAWSUB: the game's bytes now (its submit call) vs at the draw call */
        if ((u64)X->ep < g_c5_fep) continue;
        for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j, sn = g_c5_bsn[i]; if (!sn) continue; const C5Sn *q = &g_c5_sn[sn - 1]; if (!q->h || !q->hn) continue;
            u32 cl = g_c5_bsrn[i] == 0xFFFFFFFFu ? 0 : g_c5_bsrc[i] ? 1 : 2;
            u64 eb = cl == 0 ? (g_nm_ba ? g_nm_ba[i] : 0) : cl == 1 ? g_c5_bsrc[i] : q->base;   /* the snapshot belongs to this binding (ring not wrapped; CONTAIN copies: another base -> skipped) */
            if (eb != q->base || !nsh_rd_ok(q->base, q->hn)) { __atomic_add_fetch(&g_w50_dsbn[6], 1, __ATOMIC_RELAXED); continue; }
            __atomic_add_fetch(&g_w50_dsbn[cl * 2], 1, __ATOMIC_RELAXED);
            u32 lb_ = 0; { u64 t_ = q->bytes; while (t_ > 1 && lb_ < 25) { t_ >>= 1; lb_++; } } if (cl == 0) __atomic_add_fetch(&g_w50_dgh[0][lb_], 1, __ATOMIC_RELAXED);
            if ((c5_hash((const u8 *)q->base, q->hn) | 1) != q->h) { __atomic_add_fetch(&g_w50_dsbn[cl * 2 + 1], 1, __ATOMIC_RELAXED);
                if (cl == 0) { __atomic_add_fetch(&g_w50_dgh[1][lb_], 1, __ATOMIC_RELAXED);
                    if (g_w50_dgen && g_w50_dgk) { __atomic_add_fetch(&g_w50_dgn[0], 1, __ATOMIC_RELAXED);   /* n248 RMIR-DGEN: learn - these spans take draw-call copies from now on */
                        for (u64 si = q->base >> NM_SH; si <= (q->base + q->bytes - 1) >> NM_SH; si++) { u32 h_ = (u32)(si & 65535); if (g_w50_dgk[h_] != si + 1) { g_w50_dgk[h_] = si + 1; __atomic_add_fetch(&g_w50_dgn[1], 1, __ATOMIC_RELAXED); } } } }
                /* n360 (experiment, 24 Dec; D12 with rule 1 of the version map in place): beyond the first 64 lines, every binding served by the
                   draw-call copy whose game bytes changed before the submit is listed from flip 1500 on (up to 12000 lines). */
                { static u32 n349_dl; if (cl == 1 && g_c5_fl >= 1500 && g_w50_dsbl >= 64 && n349_dl < 12000) { n349_dl++; g_w50_dsbl = 63; } }
                if (g_w50_dsbl < 64) { g_w50_dsbl++; char t_[20]; say("  n247 DRAWSUB CHANGED flip "); say_dec((i64)g_c5_fl); say(" rec-ep "); say_dec((i64)X->ep); say(cl == 0 ? " RMIR(submit-read)" : cl == 1 ? " DRAWCOPY" : " OTHER");
                    nsh_hex16(t_, X->ps); say(" ps 0x"); say(t_ + 7); say(" binding "); say_dec(g_c5_b[i].binding); nsh_hex16(t_, q->base); say(" a 0x"); say(t_ + 6); say(" bytes "); say_dec((i64)q->bytes); say("\n"); } } } }
    vmap_submit();   /* n356: the resource-version map takes the CPU writes of this submit interval (shadow mode) */
    nm_submit(k0, k1); if (g_nm_shift) { k0 = k0 > g_nm_shift ? k0 - g_nm_shift : 0; k1 -= g_nm_shift; }   /* n614: executed records left the list */
    /* w60_194 P1a: span decisions of the records that execute, in submission order (before the re-copy) */
    if (g_w47_bufchk) w47_bc_submit(k0, k1);   /* w47 G1 (--ngf-bufchk, dev, OFF; hashes only) */
    if (g_ngf_c5_recopy) for (u32 k = k0; k < k1; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1];   /* outside the lock (backpressure) */
        if ((u64)X->ep < g_c5_fep) continue;
        for (u32 j = 0; j < X->nb; j++) if (g_c5_bsrc[X->b0 + j]) c5_recopy(g_c5_bsrc[X->b0 + j], g_c5_bsrn[X->b0 + j], g_c5_b[X->b0 + j].offset);
        if (X->ibase) c5_recopy(X->ibase, X->ibytes, X->ioff); }
    if (g_ngf_c5_rcvb1 && !g_ngf_c5_recopy) for (u32 k = k0; k < k1; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1]; int any = 0;   /* w46_mc1 --ngf-c5-recopy-vb */
        if ((u64)X->ep < g_c5_fep) continue;
        for (u32 j = 0; j < X->nb; j++) { u64 s = g_c5_bsrc[X->b0 + j]; u32 n = g_c5_bsrn[X->b0 + j]; if (!s || n < g_ngf_c5_rcvb0 || n > g_ngf_c5_rcvb1) continue;
            if (g_c5_b[X->b0 + j].id != g_c5_ring) { g_w46rv_n[3]++; continue; }
            c5_recopy(s, n, g_c5_b[X->b0 + j].offset); g_w46rv_n[0]++; g_w46rv_n[1] += n; any = 1;
            { u64 c = g_w46rv_n[0]; u64 p = 1; while (p < c) p *= 10; if (p == c) { say("  w46 RCVB USE: ranges copied again "); say_dec((i64)c); say(", bytes "); say_dec((i64)g_w46rv_n[1]); say(", records "); say_dec((i64)g_w46rv_n[2] + 1); say(", in-window ranges not in the ring (left) "); say_dec((i64)g_w46rv_n[3]); say("\n"); } } }
        if (any) g_w46rv_n[2]++; }
    if (g_ngf_cefill) w46_cf_submit(k0, k1); /* w46_m9_9 HOOK (one line, --ngf-cefill, dev, OFF) */ /* after nm_submit + re-copy: payload final */
}
/* the backend thread, before it executes a swapped IR buffer (ngf_res.c g_nr_prehook): pipelines queued for registration */
static void c5_backend_hook(void) {
    u32 n = __atomic_load_n(&g_c5_nreg, __ATOMIC_ACQUIRE);
    for (u32 i = g_c5_reg_done; i < n; i++) { const C5Reg *r = &g_c5_reg[i]; if (!udr_pipe_register(g_nr_vk, r->id, r->pipe, r->pc)) c5_cnt(C5R_REGF, 1); }
    g_c5_reg_done = n;
}
static void c5_hex(Sb *b, u64 v) { char t[20]; int n = 0; do { t[n++] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v); sb_s(b, "0x"); while (n) { char c[2] = {t[--n], 0}; sb_s(b, c); } }
static void c5_dec(Sb *b, i64 v) { char t[24]; if (v < 0) { sb_s(b, "-"); v = -v; } fmt_dec(t, (u64)v); sb_s(b, t); }
static void c5_write_tsv(void) {   /* Logs\captures\ngf_frame_N_draws.tsv: one row per draw seen in the window */
    char p[300]; Sb sb = {p, 0, sizeof p}; char t[24]; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_frame_"); fmt_dec(t, g_ngf_c5_frame); sb_s(&sb, t); sb_s(&sb, "_draws.tsv"); p[sb.n] = 0;
    void *f = plat_open_write(p); if (!f) return;
    plat_write(f, "row\treason\txi\torder\tpass\tpipe\tkind\tcount\tncol\trt0\tst0\twant0\thave0\trt1\tst1\twant1\thave1\trt2\tst2\trt3\tst3\tdepth\tdst\tdwant\tdhave\tpw\tph\tvp_x\tvp_y\tvp_w\tvp_h\tid0\tid1\tdid\tfbcopy\trid0\trid1\trid2\tmiss\tmiss_st\trt0_w\trt0_h\tvs\tps\tzs\n");
    char L[900];
    for (u32 i = 0; i < g_c5_ndg; i++) { const C5Dg *d = &g_c5_dg[i]; Sb b = {L, 0, sizeof L - 2};
        c5_dec(&b, i + 1); sb_s(&b, "\t"); sb_s(&b, d->reason < C5R_N ? g_c5_rn[d->reason] : "?"); sb_s(&b, "\t"); c5_dec(&b, d->xi); sb_s(&b, "\t"); c5_dec(&b, d->order); sb_s(&b, "\t"); c5_dec(&b, d->pass);
        sb_s(&b, "\t"); c5_dec(&b, d->pipe); sb_s(&b, "\t"); c5_dec(&b, d->kind); sb_s(&b, "\t"); c5_dec(&b, d->count); sb_s(&b, "\t"); c5_dec(&b, d->ncol);
        for (u32 k = 0; k < 4; k++) { sb_s(&b, "\t"); c5_hex(&b, d->rt[k]); sb_s(&b, "\t"); c5_dec(&b, d->st[k]); if (k < 2) { sb_s(&b, "\t"); c5_dec(&b, d->want[k]); sb_s(&b, "\t"); c5_dec(&b, d->have[k]); } }
        sb_s(&b, "\t"); c5_hex(&b, d->dep); sb_s(&b, "\t"); c5_dec(&b, d->dst); sb_s(&b, "\t"); c5_dec(&b, d->dwant); sb_s(&b, "\t"); c5_dec(&b, d->dhave);
        sb_s(&b, "\t"); c5_dec(&b, d->pw); sb_s(&b, "\t"); c5_dec(&b, d->ph);
        for (u32 k = 0; k < 4; k++) { sb_s(&b, "\t"); c5_dec(&b, (i64)d->vp[k]); }
        for (u32 k = 0; k < 2; k++) { sb_s(&b, "\t"); c5_hex(&b, d->cid[k]); } sb_s(&b, "\t"); c5_hex(&b, d->did); sb_s(&b, "\t"); c5_dec(&b, d->fbk);
        for (u32 k = 0; k < 3; k++) { sb_s(&b, "\t"); c5_hex(&b, d->rid[k]); } sb_s(&b, "\t"); c5_hex(&b, d->miss); sb_s(&b, "\t"); c5_dec(&b, d->mst); sb_s(&b, "\t"); c5_dec(&b, d->rtw); sb_s(&b, "\t"); c5_dec(&b, d->rth);
        sb_s(&b, "\t"); c5_hex(&b, d->vsa); sb_s(&b, "\t"); c5_hex(&b, d->psa);   /* w60_158 */
        sb_s(&b, "\t"); c5_dec(&b, d->zs);   /* w60_218: depth test | write << 1 | compare << 4 | stencil << 8 */
        sb_s(&b, "\n"); L[b.n] = 0; plat_write(f, L); }
    plat_close(f);
    say("  NGF C5: per-draw table "); say(p); say(" ("); say_dec((i64)g_c5_ndg); say(" rows)\n");
}
static void c5_say_reasons(void) {
    say("  NGF C5 frame "); say_dec((i64)g_ngf_c5_frame); say(" (--ngf-c5-frame, development):");
    for (u32 r = 0; r < C5R_N; r++) if (g_c5_n[r] || r == C5R_REC || r == C5R_EXEC || r == C5R_CSEXEC) { say("\n      "); say(g_c5_rn[r]); say(" "); say_dec((i64)g_c5_n[r]); }
    say("\n");
    { const volatile u64 *n_ = g_w10_bn;   /* audit w10 BIND */
      say("      w10 BIND: registry bindings with a view format the image cannot be viewed as "); say_dec((i64)n_[0]); say(" (dropped, --ngf-c5-viewchk "); say(g_w10_viewchk ? "ON" : "off"); say(": "); say_dec((i64)n_[2]);
      say("), registry bindings of another size "); say_dec((i64)n_[1]); say("; alias views by texel size (--ngf-c5-viewsz "); say(g_w10_viewsz ? "ON" : "off"); say(") "); say_dec((i64)n_[3]);
      say("; level > 0 reads bound to a level-0 alias "); say_dec((i64)n_[4]); say(", to the level's alias (--ngf-c5-mipalias "); say(g_w10_mipalias ? "ON" : "off"); say(") "); say_dec((i64)n_[5]);
      say("; images from game memory asked for over a GPU-written base "); say_dec((i64)n_[6]); say(" (refused, --ngf-c5-dtgpuw "); say(g_w10_dtgpuw ? "ON" : "off"); say(": "); say_dec((i64)n_[7]); say(")");
      say("; T# swizzle dropped (--ngf-c5-aliasswz "); say(g_w10_aliasswz ? "ON: kept" : "off"); say("): alias bindings "); say_dec((i64)n_[8]); say(", twin bindings "); say_dec((i64)n_[9]);
      say("; depth-format reads of a depth base with no twin "); say_dec((i64)n_[10]); say(", twin lookups past a twin whose base identity changed "); say_dec((i64)n_[11]); say("\n"); }
    { static const char *const wy[10] = {"registered image cleared", "alias cleared at execution", "NOT applied: pattern not uniform", "NOT applied: pattern not readable / not one read-only buffer", "NOT applied: format (depth, block, or a non-zero pattern with no conversion)", "NOT applied: fill smaller than the surface", "NOT applied: a volume lies at this memory", "NOT applied: source longer than a pattern (a copy; pattern field = source bytes)", "NOT applied: the image was never a render / storage target (pattern field = source bytes)", "NOT applied: one small read-only buffer, uniform, but the kernel is not the pattern fill (its parameters; pattern field 0 = all zero)"};
      say("      n322 FILL IDENTITY: dispatches with exactly one written buffer "); say_dec((i64)g_n322_c[0]); say("; the buffer starts at memory a registered image owns "); say_dec((i64)g_n322_c[1]); say(", only a C5 alias owns "); say_dec((i64)g_n322_c[2]); say(", only a volume "); say_dec((i64)g_n322_c[6]); say(", no image "); say_dec((i64)g_n322_c[7]);
      say(" | clears executed: registered image "); say_dec((i64)g_n322_c[8]); say(", last-writer alias "); say_dec((i64)g_n322_c[9]); say(" | not applied: pattern not uniform "); say_dec((i64)g_n322_c[3]); say(", pattern not readable "); say_dec((i64)g_n322_c[4]); say(", format "); say_dec((i64)g_n322_c[5]); say(", fill smaller than the surface "); say_dec((i64)g_n322_c[10]); say(", image never a render target "); say_dec((i64)g_n322_c[11]); say(" | fills recognised: one pattern buffer "); say_dec((i64)g_n323_c[0]); say(", pattern + constants buffers "); say_dec((i64)g_n323_c[1]); say(", value-fill kernel (first dword of its parameter buffer) "); say_dec((i64)g_n323_c[2]); say("\n");
      say("      n326 COVERED IMAGES: other rendered-to images inside a zero fill, recorded "); say_dec((i64)g_n326_c[0]); say(" | not taken: no registry image "); say_dec((i64)g_n326_c[1]); say(", not fully covered / depth / block format "); say_dec((i64)g_n326_c[2]); say(", more than three "); say_dec((i64)g_n326_c[3]); say(" | clears executed: registry image "); say_dec((i64)g_n326_c[4]); say(", last-writer alias "); say_dec((i64)g_n326_c[5]); say("\n");
      u32 nk = g_n322_kn < 64 ? g_n322_kn : 64; for (u32 i = 0; i < nk; i++) { const N322K *k = &g_n322_k[i]; say("        n322 fill at "); say_hex(k->base); say(" + "); say_dec((i64)k->bytes); say(" by dispatch "); say_hex(k->cs); say(" image "); say_dec(k->w); say("x"); say_dec(k->h); say(" fmt "); say_dec(k->fmt);
          say(" pattern "); say_hex(k->pat); say(" x "); say_dec(k->n); say(" flips "); say_dec(k->f0); say(".."); say_dec(k->f1); say(" : "); say(k->why < 10 ? wy[k->why] : "?"); say("\n"); } }
    { static const char *kn[6] = {"?", "WRITTEN buffer at the image, dispatch writes 2+ buffers", "WRITTEN buffer starts before the image and reaches into it", "WRITTEN buffer starts inside the image", "READ-ONLY buffer at the image (kernel reads drawn data as bytes)", "READ-ONLY buffer overlaps the image"};   /* n325 census (diagnostic) */
      say("      n325 BUFFER/IMAGE CENSUS: dispatch storage buffers checked "); say_dec((i64)g_n325_c[0]); say(" against memory C5 renders / stores to | written: at the image with 2+ written buffers "); say_dec((i64)g_n325_c[1]); say(", reaching into an image "); say_dec((i64)g_n325_c[2]); say(", starting inside an image "); say_dec((i64)g_n325_c[3]);
      say(" | read-only: at the image "); say_dec((i64)g_n325_c[4]); say(", overlapping "); say_dec((i64)g_n325_c[5]); say(" | not tabled "); say_dec((i64)g_n325_c[7]); say("\n");
      u32 ns = g_n325_ns < 48 ? g_n325_ns : 48; for (u32 i = 0; i < ns; i++) { const N325S *e = &g_n325_s[i]; u32 id = 0, fmt = 0, w = 0, h = 0; int st = 0; int rt = ngf_res_rt_image(e->base, &id, &fmt, &w, &h, &st) && id;
          say("        n325 image memory "); say_hex(e->base); if (rt) { say(" ("); say_dec(w); say("x"); say_dec(h); say(" fmt "); say_dec(fmt); say(")"); } else say(" (alias / no registry image now)");
          say(" kernel "); say_hex(e->cs); say(" buffer "); say_hex(e->lo); say(" + "); say_dec((i64)e->n); say(" x "); say_dec(e->cnt); say(" flips "); say_dec(e->f0); say(".."); say_dec(e->f1); say(" : "); say(e->kind < 6 ? kn[e->kind] : "?"); say("\n"); } }
    { u32 nd = g_n320_dman < 384 ? g_n320_dman : 384; char t[20];   /* n320 DMAHIST (diagnostic build only) */
      say("      n320 DMAHIST: the game's dmaData calls - memory destinations "); say_dec((i64)g_n320_dmac[0]); say(" (fills with immediate data "); say_dec((i64)g_n320_dmac[4]); say(" = "); say_dec((i64)g_n320_dmac[6]); say(" bytes; copies "); say_dec((i64)g_n320_dmac[5]); say(" = "); say_dec((i64)g_n320_dmac[7]);
      say(" bytes), GDS destinations "); say_dec((i64)g_n320_dmac[1]); say(", other destinations "); say_dec((i64)g_n320_dmac[2]); say("; distinct (destination, bytes, source kind) "); say_dec((i64)nd); say(", not tabled "); say_dec((i64)g_n320_dmac[3]); say("\n");
      for (u32 i = 0; i < nd; i++) { const N320Dma *d = &g_n320_dma[i]; u32 id = 0, fmt = 0, w = 0, h = 0; int st = -1; int rt = ngf_res_rt_image(d->dst, &id, &fmt, &w, &h, &st);
          say("        n320 dma dst 0x"); nsh_hex16(t, d->dst); say(t + 4); say(" bytes "); say_dec((i64)d->bytes); say(" dsel "); say_dec((i64)d->dsel); say(" ssel "); say_dec((i64)d->ssel); say((d->ssel & 3) == 2 ? " FILL value 0x" : " COPY from 0x"); nsh_hex16(t, d->src); say(t + 4);
          say(" calls "); say_dec((i64)d->n); say(" flips "); say_dec((i64)d->f0); say(".."); say_dec((i64)d->f1);
          if (rt) { say(" | render-target image "); say_dec((i64)id); say(" "); say_dec((i64)w); say("x"); say_dec((i64)h); say(" fmt "); say_dec((i64)fmt); say(" st "); say_dec((i64)st); }
          if (n319_tgt_has(d->dst)) say(" | has been a colour-target address"); if (c5_lw_has(d->dst)) say(" | has a last writer"); if (c5_dw_has(d->dst)) say(" | depth base");
          say("\n"); }
      u32 nr = g_n320_rtn < 192 ? g_n320_rtn : 192; say("      n320 RTINFO: setRenderTarget calls "); say_dec((i64)g_n320_rtc[0]); say(", with FAST_CLEAR "); say_dec((i64)g_n320_rtc[1]); say(", with BLEND_BYPASS "); say_dec((i64)g_n320_rtc[2]); say("; descriptors tabled "); say_dec((i64)nr); say(", not tabled "); say_dec((i64)g_n320_rtc[3]); say("\n");
      for (u32 i = 0; i < nr; i++) { const N320Rt *r = &g_n320_rt[i]; say("        n320 rt base 0x"); nsh_hex16(t, (u64)r->w[0] << 8); say(t + 4); say(" calls "); say_dec((i64)r->n); say(" flips "); say_dec((i64)r->f0); say(".."); say_dec((i64)r->f1);
          say(" fast_clear "); say_dec((r->w[4] >> 13) & 1); say(" compression "); say_dec((r->w[4] >> 14) & 1); say(" blend_clamp "); say_dec((r->w[4] >> 15) & 1); say(" blend_bypass "); say_dec((r->w[4] >> 16) & 1); say(" cmask 0x"); nsh_hex16(t, (u64)r->w[7] << 8); say(t + 4);
          say(" w"); for (u32 k = 0; k < 13; k++) { nsh_hex16(t, r->w[k]); say(" "); say(t + 8); } say("\n"); } }
    if (g_ngf_c5_dmaprobe) { u32 nd = g_ngf_ndmap < 64 ? g_ngf_ndmap : 64; say("      memory copy / fill calls in the C5 window (--ngf-c5-dmaprobe, log only): "); say_dec((i64)g_ngf_ndma_all); say("\n");
        for (u32 i = 0; i < nd; i++) { const NgfDmaP *d = &g_ngf_dmap[i]; char t[20]; say("        dma "); say_dec((i64)i); say(" draws "); say_dec((i64)d->draws); nsh_hex16(t, d->cb); say(" cb 0x"); say(t);
            for (u32 j = 0; j < 5; j++) { nsh_hex16(t, d->a[j]); say(j == 0 ? " esi 0x" : j == 1 ? " rdx 0x" : j == 2 ? " ecx 0x" : j == 3 ? " r8 0x" : " r9 0x"); say(t); } say("\n"); } }
    if (g_ngf_c5_cepay) { say("      CE-backed words from the game's payload (--ngf-c5-cepay, C5 window): resolved "); say_dec((i64)g_ngf_cep[0]); say(", of them differing from the destination memory ");
        say_dec((i64)g_ngf_cep[1]); say("; not resolvable (destination memory used) "); say_dec((i64)g_ngf_cep[2]); say(", dump record replaced "); say_dec((i64)g_ngf_cep[3]); say("\n"); }
    if (g_ngf_c5_pipewait) { say("      w60_235 pipewait (--ngf-c5-pipewait): waits "); say_dec((i64)g_c5_pw_n); say(", total "); say_dec((i64)(g_c5_pw_us / 1000));
        say(" ms, longest "); say_dec((i64)(g_c5_pw_max_us / 1000)); say(" ms, timed out "); say_dec((i64)g_c5_pw_to); say(g_c5_pw_giveup >= 3 ? " (stopped waiting after 3 timeouts)\n" : "\n"); }
    c5_tess_report();   /* w60_190 */
    c5_gs_report();   /* w60_214 */
    if (g_ngf_c5_disp) { say("      w11 DISPMIX (--ngf-c5-disp): alias -> display copies "); say_dec((i64)g_w11_dm[2]); say(", of them over display draws made into the registry image in the same frame (overwritten) "); say_dec((i64)g_w11_dm[0]); say("; frames whose display draws into an alias were never shown (registry image last) "); say_dec((i64)g_w11_dm[1]); say("\n"); }   /* audit w11 */
    c5_gw_report();   /* w60_191f */
    if (g_ngf_p1cr) c5_p1_report();   /* P1c-R */
    nm_report();   /* P1a */
    for (u32 i = 0; i < g_c5_cs_nfail; i++) { const NshVar *x = &g_nsh_var[g_c5_cs_fail_var[i]]; char t[20]; nsh_hex16(t, x->key);
        say("      compute variant 0x"); say(t); say(" state "); say_dec((i64)x->state); say(" reason: "); say(x->reason < NSH_REASON_N ? g_nsh_reason[x->reason].txt : "?"); say("\n"); }
}

static void c5_emit_rec(u32 op, const void *p, u32 n) { nr_emit(op, p, n, 0, 0); }
int udr_sparse_ok(const UdrCtx *c); udr_u64 udr_sparse_bytes(const UdrCtx *c);
static u32 g_nm_refsim;   /* n641 test: --ngf-c5-probe-from 1000000 + MAX*1000+INIT = optional growth is refused */
static void c5_ring_create(void) {   /* n615: the C5 ring. Store switches with sparse support: kept region 256 MB at first, grown on demand; --ngf-c5-probe-from
                                       MAX*1000+INIT (MB) sets both for tests; 64..767 keeps the fixed test cap (flush and reuse only, all memory bound) */
    u64 knob = g_w50_probe_from, size = C5_PERMR + g_c5_circ0; if (knob >= 1000000) { knob -= 1000000; g_nm_refsim = 1; } u32 us = UDR_BUF_STORAGE | UDR_BUF_UNIFORM | UDR_BUF_INDEX | UDR_BUF_TRANSFER | (g_n295_lv && g_n295_ringsys ? UDR_BUF_SYSPREF : 0);
    g_nm_kcom = 0; g_nm_growoff = 0;
    if ((g_ngf_c5_probeps == 0x8e7 || g_ngf_c5_probeps == 0x8ec) && (!knob || knob >= 1000) && udr_sparse_ok(g_nr_vk)) {
        u64 mx = knob ? (knob / 1000) << 20 : (u64)C5_PERMR, in = knob ? (knob % 1000) << 20 : 256ull << 20;
        if (mx > C5_PERMR || !mx) mx = C5_PERMR; if (in < (64ull << 20)) in = 64ull << 20; if (in > mx) in = mx;
        UdrBufferCreate bc = {g_c5_ring, us | 32, size}; c5_emit_rec(UDR_OP_BUFFER_CREATE, &bc, sizeof bc);
        UdrBufferCreate g0 = {g_c5_ring, 64, in}; c5_emit_rec(UDR_OP_BUFFER_CREATE, &g0, sizeof g0);
        UdrBufferCreate g1 = {g_c5_ring, 64 | (u32)(C5_PERMR >> 20) << 16, g_c5_circ0}; c5_emit_rec(UDR_OP_BUFFER_CREATE, &g1, sizeof g1);
        g_nm_kcom = in; g_nm_kmax = mx; g_nm_kexp = in + g_c5_circ0;
        say("  n615 GROWTH: kept region starts at "); say_dec((i64)(in >> 20)); say(" MB, may grow to "); say_dec((i64)(mx >> 20)); say(" MB within the VRAM budget\n");
    } else { UdrBufferCreate bc = {g_c5_ring, us, size}; c5_emit_rec(UDR_OP_BUFFER_CREATE, &bc, sizeof bc); }
}
static void nm_ring_check(void) {   /* n615: after a GPU wait the creation records have executed - the first commit must be there */
    if (g_nm_kcom && udr_sparse_bytes(g_nr_vk) < g_nm_kexp) { say("  n615 FATAL: no video memory for the initial ring. Nothing is discarded: the run ends here.\n"); plat_exit(79); } }
static int nm_grow_i(int need) {   /* n615: submit thread, no lock held. 1 = the kept region has 64 MB more */
    if (!g_nm_kcom || g_nm_kcom >= g_nm_kmax || (!need && (g_nm_growoff || g_nm_refsim))) return 0;
    u64 add = g_nm_kmax - g_nm_kcom < (64ull << 20) ? g_nm_kmax - g_nm_kcom : 64ull << 20;
    udr_u64 use = 0, bud = 0;
    if (!need && udr_vram_usage(g_nr_vk, &use, &bud) && use + add + (256ull << 20) > bud) { static u32 nl; if (nl++ < 4) { say("  n615 GROWTH: not within the VRAM budget (used "); say_dec((i64)(use >> 20)); say(" of "); say_dec((i64)(bud >> 20)); say(" MB): flush and reuse instead\n"); } return 0; }
    UdrBufferCreate g = {g_c5_ring, 64 | (u32)(g_nm_kcom >> 20) << 16, add}; c5_emit_rec(UDR_OP_BUFFER_CREATE, &g, sizeof g); c5_emit_rec(UDR_OP_FLUSH, 0, 0);
    u64 t0 = plat_ticks(), lim = plat_ticks_per_sec() * 5;
    while (udr_sparse_bytes(g_nr_vk) < g_nm_kexp + add) { if (plat_ticks() - t0 > lim) { g_nm_growoff = 1; say("  n615 GROWTH: the device refused more memory - flush and reuse from here on\n"); return 0; } plat_sleep_ms(1); }
    g_nm_kcom += add; g_nm_kexp += add; g_nm_kgrown++;
    say("  n615 GROWTH flip "); say_dec((i64)g_c5_fl); say(": kept region now "); say_dec((i64)(g_nm_kcom >> 20)); say(" MB, after "); say_dec((i64)((plat_ticks() - t0) * 1000 / plat_ticks_per_sec())); say(need ? " ms (REQUIRED by one record, budget not applied)\n" : " ms\n");
    return 1;
}
static int nm_grow(void) { return nm_grow_i(0); }
static int nm_grow_need(void) { return nm_grow_i(1); }   /* n641 */
static u32 g_c5_prb, g_c5_prb_id[C5_PRB_N], g_c5_prb_n[C5_PRB_N];
static u32 g_c5_xlwe[C5_XLW_N];   /* P1c-R R18: epoch of each execution-side last-writer entry (flip thread only) */
static void c5_xlw_set_p1(u64 base, u32 id) {   /* full: the least recently set entry is replaced */
    u32 i = 0; for (; i < g_c5_nxlw; i++) if (g_c5_xlw[i].base == base) break;
    if (i == C5_XLW_N) { u32 b = 0; for (u32 k = 1; k < C5_XLW_N; k++) if (g_c5_xlwe[k] < g_c5_xlwe[b]) b = k; i = b; c5_cnt(C5R_P1PURGE, 1); }
    g_c5_xlw[i].base = base; g_c5_xlw[i].id = id; g_c5_xlwe[i] = (u32)g_c5_ep; if (i == g_c5_nxlw) g_c5_nxlw++;
}
static u32 c5_xlw_get(u64 base) { for (u32 i = 0; i < g_c5_nxlw; i++) if (g_c5_xlw[i].base == base) return g_c5_xlw[i].id; return 0; }   /* w60_168 */
static void c5_xlw_set(u64 base, u32 id) { if (!base || !id) return; if (g_ngf_p1cr) { c5_xlw_set_p1(base, id); return; } u32 i = 0; for (; i < g_c5_nxlw; i++) if (g_c5_xlw[i].base == base) break;
    if (i < C5_XLW_N) { g_c5_xlw[i].base = base; g_c5_xlw[i].id = id; if (i == g_c5_nxlw) g_c5_nxlw++; } }
/* w50 RTFWD (--ngf-c5-rtfwd, dev, OFF): storage writes go to a C5 alias image, never into the registry colour target of that memory.
   When a pass then draws to the registry target while the alias was the last writer (submission order), the alias content was lost
   (on PS4 both are the same memory). Before such a pass opens, copy the alias into the target (same format / view-compatible). */
static void w50_rtfwd(const NgfX *X) {
    for (u32 i = 0; i < X->ncol && i < 4; i++) { u32 rid = X->col[i]; if (!rid) continue; c5_lock(); u64 base = w50_rb_get(rid); c5_unlock(); if (!base) continue;   /* not the dg ring (recycled / 0) */
        u32 lw = c5_xlw_get(base); if (!lw || lw == rid) continue;
        u32 af = 0, aw = 0, ah = 0, ok = 0; c5_lock(); for (u32 j = 0; j < g_c5_nca; j++) if (g_c5_ca[j].id == lw && !g_c5_ca[j].d) { af = g_c5_ca[j].fmt; aw = g_c5_ca[j].w; ah = g_c5_ca[j].h; ok = 1; break; }
        const C5Im *m = c5_im_get(rid); u32 rf = m ? m->fmt : 0; c5_unlock();
        if (!ok) { if (!c5_is_alias(lw)) continue; g_w50_rf[3]++; continue; }
        if (!c5_fmt_view_ok(af, rf)) { g_w50_rf[1]++; continue; }
        if (aw < X->pw || ah < X->ph) { g_w50_rf[2]++; continue; }   /* a smaller alias is another layout of the memory (120x1080 over 480x270): no texel copy */
        u32 w = X->pw, h = X->ph;
        UdrImageCopy cp; h_memset(&cp, 0, sizeof cp); cp.src = lw; cp.dst = rid; cp.w = w; cp.h = h;
        { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
        c5_emit_rec(UDR_OP_IMAGE_COPY, &cp, sizeof cp);
        { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
        c5_xlw_set(base, rid); g_w50_rf[0]++; }
}
static int c5_is_alias(u32 id) { int r = 0; c5_lock(); for (u32 i = 0; i < g_c5_nca; i++) if (g_c5_ca[i].id == id) { r = 1; break; } c5_unlock(); return r; }
static int n319_alias_info(u32 id, u64 base, u32 *w, u32 *h, u32 *fmt) { int r = 0; c5_lock(); for (u32 i = 0; i < g_c5_nca; i++) if (g_c5_ca[i].id == id) { r = 1; if (g_c5_ca[i].base == base && !g_c5_ca[i].d) { r = 2; *w = g_c5_ca[i].w; *h = g_c5_ca[i].h; *fmt = g_c5_ca[i].fmt; } break; } c5_unlock(); return r; }   /* 0 not an alias, 1 an alias (other base / a volume), 2 a 2D alias of this base */
static int n326_alias_dim(u32 id, u32 *w, u32 *h, u64 *base) { int r = 0; c5_lock(); for (u32 i = 0; i < g_c5_nca; i++) if (g_c5_ca[i].id == id) { r = 1; *w = g_c5_ca[i].w; *h = g_c5_ca[i].h; *base = g_c5_ca[i].base; break; } c5_unlock(); return r; }   /* n326 UIORD (diagnostic): size and address of an alias image */
/* REGRESSION GUARD HD: Hannah see-through hair. Cause: depth forward of the hair merge refused by a missing type check. Fixed: n420 (0x87b). Check beth_cut before changing this (guards.py). */
static void c5_lwx_apply(const NgfX *X) {   /* before a record executes: its sampled reads follow the last writer of their base in submission order */
    for (u32 j = 0; j < X->nb; j++) { u32 ix = g_c5_balt[X->b0 + j]; if (!ix) continue; const C5Alt *t = &g_c5_alt[ix - 1]; u32 lw = c5_xlw_get(t->base); if (!lw) continue;
        UdrBinding *b = &g_c5_b[X->b0 + j];
        if (t->ali && lw == t->ali) { if (b->id != t->ali) { b->id = t->ali; b->view_format = t->vf; b->base_mip = 0; b->mip_count = 1; b->base_layer = 0; b->layer_count = 1; c5_cnt(C5R_LWXA, 1); } continue; }
        u32 aw = 0, ah = 0, af = 0; int al = n319_alias_info(lw, t->base, &aw, &ah, &af);
        if (!al && (g_ngf_c5_probeps == 0x87b || N468_ON()) && b->type == UDR_BIND_STORAGE_IMAGE) { g_n461_st++; continue; }   /* n461 GROUND / RECON hair_oit.md (switch 0x87b; n468 combined): a STORAGE binding stays on its alias when the last writer is not an alias (the base's depth twin) - the DepthMerge output must reach the depth twin through the alias forward */
        if (!al) { if (t->ali && b->id != t->reg.id) { u32 bd = b->binding, ty = b->type; UdrId sm = b->sampler; *b = t->reg; b->binding = bd; b->type = ty; if (sm) b->sampler = sm; c5_cnt(C5R_LWXR, 1); } continue; }
        if (al == 2 && aw >= t->tw && ah >= t->th && aw - t->tw < 64 && ah - t->th < 64 && (!t->ex || (aw == t->tw && ah == t->th)) && c5_fmt_view_ok(af, t->tf)) {   /* n319: ANOTHER alias wrote this address last and fits the read */
            if (b->id != lw) { u32 was = b->id; b->id = lw; b->view_format = af == t->tf ? 0 : t->tf; b->base_mip = 0; b->mip_count = 1; b->base_layer = 0; b->layer_count = 1;
                u64 q_ = __atomic_add_fetch(&g_n319_c[0], 1, __ATOMIC_RELAXED); if (q_ <= 40) { say("  n319 LAST-WRITER: read of "); say_hex(t->base); say(" "); say_dec(t->tw); say("x"); say_dec(t->th); say(" now binds alias "); say_dec(lw); say(" ("); say_dec(aw); say("x"); say_dec(ah); say(", written last) instead of image "); say_dec(was); say(" (record-time alias "); say_dec(t->ali); { u32 rw_ = 0, rh_ = 0, rf_ = 0; if (t->ali && n319_alias_info(t->ali, t->base, &rw_, &rh_, &rf_) == 2) { say(" = "); say_dec(rw_); say("x"); say_dec(rh_); say(" fmt "); say_dec(rf_); say("; written-last fmt "); say_dec(af); } } say("), flip "); say_dec((i64)X->ep); say("\n"); } } }
        else { u64 q_ = __atomic_add_fetch(&g_n319_c[1], 1, __ATOMIC_RELAXED); if (q_ <= 20) { say("  n319 LAST-WRITER: the alias written last at "); say_hex(t->base); say(" does not fit the read ("); say_dec(aw); say("x"); say_dec(ah); say(" fmt "); say_dec(af); say(" kind "); say_dec(al); say(" vs read "); say_dec(t->tw); say("x"); say_dec(t->th); say(" fmt "); say_dec(t->tf); say(") - binding unchanged, flip "); say_dec((i64)X->ep); say("\n"); } } } }
static void c5_lwx_note(const NgfX *X) {   /* after it executed: what it wrote */
    /* REGRESSION GUARD D17 (n432, agent GROUND): EVERY colour target a draw wrote is the last writer of its memory. With targets 0-3 only, the character
       mask (G-buffer target 5, 0x22da70000) was never noted: the lights sampled the storage alias the previous frame's dispatch wrote (dark outline on moving
       characters). 0x882 = old behaviour (control). */
    if (X->kind <= 2) { for (u32 i = 0; i < X->ncol && i < (g_ngf_c5_probeps == 0x882 ? 4u : 8u); i++) if (X->col[i] && X->dg) { if (i >= 4) g_n432_n++; c5_xlw_set(g_c5_dg[X->dg - 1].rt[i], X->col[i]); }
        if (g_w50_twfx && X->dep && !X->nzw) { u64 b = c5_tw_base(X->dep); if (b && c5_xlw_get(b) != X->dep) { c5_xlw_set(b, X->dep); g_w50_twfx_n[2]++; } } }   /* w50 TWFX: a depth write into the twin = the surface's last writer */
    else if (X->kind == 4) { for (u32 j = 0; j < X->nb; j++) if (g_c5_bbase[X->b0 + j] && g_c5_b[X->b0 + j].type == UDR_BIND_STORAGE_IMAGE) c5_xlw_set(g_c5_bbase[X->b0 + j], (u32)g_c5_b[X->b0 + j].id); } }
/* w50 FLDRAW (--ngf-diag-fldraw PSHEX A B, dev, OFF; measurement only, reads game memory): when a record with pixel shader PSHEX
   executes in flips [A, B), its span buffer bindings (<= 64 KB) as the game memory holds them NOW (submit): hash, float statistics. */
static u64 g_w50_fld_ps; static u32 g_w50_fld_a, g_w50_fld_b;
/* w50 LIGHTCMP (--ngf-diag-lightcmp A B PSHEX,PSHEX..., dev, OFF; measurement only): for draws with one of the listed pixel shaders in
   flips [A, B): every buffer binding <= 1 KB is read back from NGF's GPU buffer at the pass end and compared with the game memory at
   submit (execution) time; one line per binding when they differ, one summary line per draw. */
#define W50_LC_TAG 0x4E3F9000u
static u32 g_w50_lc_k, g_w50_lc_pn;
static u32 g_w50_lc_fl[256], g_w50_lc_bd[256], g_w50_lc_n[256], g_w50_lc_po[256]; static u64 g_w50_lc_pss[256], g_w50_lc_ad[256]; static u8 g_w50_lc_g[256][40960];   /* n93: up to 40 KB (the 35 KB light table b14) */
static struct { u32 id, bd, n, po; u64 off, a, ps; } g_w50_lc_p[256];
/* w50 ALLCMP (--ngf-diag-allcmp A B, dev, OFF; measurement only): LIGHTCMP for EVERY draw in flips [A, B): each buffer binding <= 4 KB, once per
   game address per flip, GPU copy at the pass end vs game bytes at execution; DIFF lines only + one summary line per flip. */
#define W50_LCA_TAG 0x4E3FA000u
#define W50_LCA_N 2048u
#define W50_LCB_TAG 0x4E3FB000u
#define W50_LCB_N 1024u
static u32 g_w50_lcb_k, g_w50_lcb_fl[W50_LCB_N], g_w50_lcb_n[W50_LCB_N]; static u64 g_w50_lcb_ps[W50_LCB_N], g_w50_lcb_ad[W50_LCB_N]; static u8 *g_w50_lcb_g;   /* w50 ALLCMP-BIG (--ngf-diag-allcmp-big A B, dev, OFF) */
static volatile u8 g_w50_lca_own[W50_LCA_N], g_w50_lcb_own[W50_LCB_N]; static u64 g_w50_lca_busy, g_w50_lca_stray;   /* n243 (w50 diag fix): a slot is OWNED from emit until its read-back is delivered; a busy slot is never overwritten (skipped, counted) - was: % ring reuse attributed one record's GPU bytes to another record's game bytes (false DIFFs) */
static u32 g_w50_lca, g_w50_lca_k, g_w50_lca_fl[W50_LCA_N], g_w50_lca_bd[W50_LCA_N], g_w50_lca_n[W50_LCA_N]; static u64 g_w50_lca_ps[W50_LCA_N], g_w50_lca_ad[W50_LCA_N]; static u8 *g_w50_lca_g;
static u64 g_w50_lca_set[8192]; static u32 g_w50_lca_setfl = ~0u, g_w50_lca_cmp, g_w50_lca_dif, g_w50_lca_sumfl = ~0u, g_w50_lca_drop;
static int w50_lca_seen(u64 a) {   /* per flip: 1 = this game address was already taken */
    if (g_w50_lca_setfl != (u32)g_c5_fl) { g_w50_lca_setfl = (u32)g_c5_fl; h_memset(g_w50_lca_set, 0, sizeof g_w50_lca_set); }
    u32 h = (u32)((a * 0x9E3779B97F4A7C15ull) >> 51); for (u32 k = 0; k < 8192; k++) { u32 q = (h + k) & 8191; if (g_w50_lca_set[q] == a) return 1; if (!g_w50_lca_set[q]) { g_w50_lca_set[q] = a; return 0; } } return 1; }
static struct { u32 i, ns, fl; u64 a, so[4]; } g_w50_lcn[65536]; static u32 g_w50_lcnn, g_w50_lcnfl;
static struct { u64 a, off, ps; u32 n, fl; } g_w50_lcl[16384]; static u32 g_w50_lcln, g_w50_lclc, g_w50_lclfl = ~0u, g_w50_lcl_skip;   /* w50 ALLCMP v3: span-table buffers noted at submit (nm_pt_rec), read back at the pass ends of the same flip */
static struct { u32 gen, i; u64 a, so0; } g_w50_lcm[262144]; static u32 g_w50_lca_nsp, g_w50_lca_nsz, g_w50_lca_nok;   /* w50 ALLCMP: (binding index, address) -> span slot of its first piece; gen = flip + 1 at the note */
static void w50_lc_note(const NgfX *X, u32 i, u64 a, u32 ns, const u64 *so) {   /* nm_pt_rec (submit, before the execution): where the span-table binding i lives in the ring */
    if (!g_w50_lc_nps || g_c5_fl < g_w50_lc_a || g_c5_fl >= g_w50_lc_b || ns > 4) return; int m = g_w50_lca; for (u32 q = 0; q < g_w50_lc_nps; q++) if (X->ps == g_w50_lc_ps[q]) m = 1; if (!m) return;
    if (g_w50_lcnfl != (u32)g_c5_fl) { g_w50_lcnfl = (u32)g_c5_fl; g_w50_lcnn = 0; } if (g_w50_lcnn >= 65536) return;
    if (g_w50_lca && ns) {   /* w50 ALLCMP v3 */
        if (g_w50_lclfl != (u32)g_c5_fl) { g_w50_lclfl = (u32)g_c5_fl; g_w50_lcln = 0; g_w50_lclc = 0; }
        if (g_w50_lca == 2) { u64 e = a + g_w50_lcnd; for (u32 k = 0; k < ns && g_w50_lcln < 240; k++) { u64 x = k ? ((a >> 16) + k) << 16 : a, xe = ((x >> 16) + 1) << 16; if (xe > e) xe = e; if (x >= xe) break;   /* w50 ALLCMP-BIG (n117): every span piece (<= 64 KB) */
                if (w50_lca_seen(x)) continue; g_w50_lcl[g_w50_lcln].a = x; g_w50_lcl[g_w50_lcln].off = so[k] + (x & 0xFFFFu); g_w50_lcl[g_w50_lcln].ps = X->ps; g_w50_lcl[g_w50_lcln].n = (u32)((xe - x) & ~3ull); g_w50_lcl[g_w50_lcln].fl = (u32)g_c5_fl; g_w50_lcln++; } }
        else { u32 nd = g_w50_lcnd; if (nd > 4096) nd = 4096; if ((a & 0xFFFFu) + nd > 0x10000u) nd = (u32)(0x10000u - (a & 0xFFFFu)); nd &= ~3u; if (nd && g_w50_lcln < 16384 && !w50_lca_seen(a)) {   /* n113: the first <= 4 KB of any binding (within its first span piece) */ g_w50_lcl[g_w50_lcln].a = a; g_w50_lcl[g_w50_lcln].off = so[0] + (a & 0xFFFFu); g_w50_lcl[g_w50_lcln].ps = X->ps; g_w50_lcl[g_w50_lcln].n = nd; g_w50_lcl[g_w50_lcln].fl = (u32)g_c5_fl; g_w50_lcln++; } else g_w50_lcl_skip++; } }
    if (g_w50_lca && ns) { u32 G = (u32)g_c5_fl + 1, h = (u32)(((u64)i * 0x9E3779B97F4A7C15ull ^ a * 0xC2B2AE3D27D4EB4Full) >> 46); for (u32 k = 0; k < 64; k++) { u32 q = (h + k) & 262143;   /* w50 ALLCMP index */
            if (g_w50_lcm[q].gen + 3 < G || g_w50_lcm[q].gen > G || (g_w50_lcm[q].i == i && g_w50_lcm[q].a == a)) { g_w50_lcm[q].gen = G; g_w50_lcm[q].i = i; g_w50_lcm[q].a = a; g_w50_lcm[q].so0 = so[0]; break; } } }
    g_w50_lcn[g_w50_lcnn].i = i; g_w50_lcn[g_w50_lcnn].ns = ns; g_w50_lcn[g_w50_lcnn].a = a; for (u32 k = 0; k < ns; k++) g_w50_lcn[g_w50_lcnn].so[k] = so[k]; g_w50_lcnn++; }
#define W50_FLI_TAG 0x4E3F8000u
typedef struct { u8 *p; u64 cap, n; u32 fl, bd, w, h, fmt; } W50Fb;   /* w50 FLDUMP: the light draw's sampled images kept for the current and the previous flip */
static W50Fb g_w50_fb[2][8]; static u32 g_w50_fbn[2], g_w50_fbfl[2] = {~0u, ~0u}, g_w50_fbdumps;
static void w50_fb_put(u32 fl, u32 bd, u32 w, u32 h, u32 fmt, const void *px, u64 bytes) {
    u32 s = fl & 1; if (g_w50_fbfl[s] != fl) { g_w50_fbfl[s] = fl; g_w50_fbn[s] = 0; } if (g_w50_fbn[s] >= 8) return;
    W50Fb *b = &g_w50_fb[s][g_w50_fbn[s]]; if (b->cap < bytes) { if (b->p) free(b->p); b->p = (u8 *)malloc(bytes); b->cap = b->p ? bytes : 0; } if (!b->p) return;
    mem_copy(b->p, px, bytes); b->n = bytes; b->fl = fl; b->bd = bd; b->w = w; b->h = h; b->fmt = fmt; g_w50_fbn[s]++; }
static void w50_fb_dump(u32 fl) {   /* the flip with the explosion and the one before it: captures/w50_fl_F_bB_WxH_fFMT.raw */
    if (g_w50_fbdumps >= 3) return; g_w50_fbdumps++;
    for (u32 d = 0; d < 2; d++) { u32 f = fl - d, s = f & 1; if (g_w50_fbfl[s] != f) continue;
        for (u32 i = 0; i < g_w50_fbn[s]; i++) { const W50Fb *b = &g_w50_fb[s][i]; char p[300]; Sb sb = {p, 0, sizeof p - 1}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/w50_fl_"); c5_dec(&sb, f); sb_s(&sb, "_b"); c5_dec(&sb, b->bd);
            sb_s(&sb, "_"); c5_dec(&sb, b->w); sb_s(&sb, "x"); c5_dec(&sb, b->h); sb_s(&sb, "_f"); c5_dec(&sb, b->fmt); sb_s(&sb, ".raw"); p[sb.n] = 0;
            void *h = plat_open_write(p); if (h) { plat_write_bin(h, b->p, b->n); plat_close(h); } } }
    say("  w50 FLDUMP: light inputs of flips "); say_dec((i64)fl - 1); say(" and "); say_dec((i64)fl); say(" written (w50_fl_*.raw)\n"); }
static u32 g_w50_fli_n, g_w50_fli_id[8], g_w50_fli_bd[8], g_w50_fli_mip[8], g_w50_fli_k; static u32 g_w50_fli_tfl[2048], g_w50_fli_tbd[2048];   /* w50 FLDRAW: the draw's sampled images, read back at its pass end */
static void w50_fld(const NgfX *X) {
    u64 f = g_c5_fl; if (f < g_w50_fld_a || f >= g_w50_fld_b || !g_nm_ba) return;
    for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j; const UdrBinding *bd = &g_c5_b[i]; if (bd->type != UDR_BIND_UNIFORM_BUFFER && bd->type != UDR_BIND_STORAGE_BUFFER) continue;
        u64 a = g_nm_ba[i], nb = g_nm_bl[i] & 0x7FFFFFFFu; if (!a || !nb || nb > 65536 || !mem_ok(a, nb)) continue;
        const u32 *w = (const u32 *)a; u32 n = (u32)(nb / 4), nf = 0, big = 0; float mx = 0; u64 h = 0xcbf29ce484222325ull;
        for (u32 k = 0; k < n; k++) { u32 v = w[k]; h ^= v; h *= 0x100000001b3ull; u32 e = (v >> 23) & 255; if (e == 255) { nf++; continue; } union { u32 u; float x; } c; c.u = v & 0x7FFFFFFFu; if (e < 200 && c.x > mx) mx = c.x; if (e >= 140 && e < 200) big++; }
        char t[20]; say("  w50 FLDRAW flip "); say_dec((i64)f); say(" b"); say_dec(bd->binding); nsh_hex16(t, a); say(" 0x"); say(t); say(" bytes "); say_dec((i64)nb);
        nsh_hex16(t, h); say(" hash 0x"); say(t); say(" nonfinite "); say_dec(nf); say(" big(>=2^13) "); say_dec(big); say(" maxabs_x1000 "); say_dec((i64)(mx > 1e15f ? 1e18 : mx * 1000.0f));
        if (nb <= 1024) { say(" w"); for (u32 k = 0; k < n; k++) { nsh_hex16(t, w[k]); say(" "); say(t + 8); } }   /* n96: up to 1 KB */
        say("\n"); }
    g_w50_fli_n = 0; for (u32 j = 0; j < X->nb && g_w50_fli_n < 8; j++) { const UdrBinding *bd = &g_c5_b[X->b0 + j];
        if (bd->id && (bd->type == UDR_BIND_SAMPLED_IMAGE || bd->type == UDR_BIND_COMBINED)) { g_w50_fli_id[g_w50_fli_n] = bd->id; g_w50_fli_bd[g_w50_fli_n] = bd->binding; g_w50_fli_mip[g_w50_fli_n] = bd->base_mip; g_w50_fli_n++; } } }
static void n435_draw(const NgfX *X, u32 k) {   /* n435 PDRAW (dev, measurement only) */
    static u32 s_lines, s_files; char t[20]; if (s_lines >= 3000) return; s_lines++;
    say("  n435 DRAW flip "); say_dec((i64)g_c5_fl); say(" k "); say_dec(k); nsh_hex16(t, X->vs); say(" vs "); say(t + 6); nsh_hex16(t, X->ps); say(" ps "); say(t + 6); say(" count "); say_dec(X->count); say(" inst "); say_dec(X->ninst); say(" vo "); say_dec(X->w12vo); say(" nmd "); say_dec(X->nmd);
    for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j; const UdrBinding *bd = &g_c5_b[i];
        if (bd->type == UDR_BIND_SAMPLED_IMAGE || bd->type == UDR_BIND_COMBINED) { say(" img b"); say_dec(bd->binding); say("="); say_dec(bd->id); say("/m"); say_dec(bd->base_mip); { u64 sf = 0, ga = 0, tb = 0; u32 v[8]; if (ngf_res_img_info(bd->id, &sf, &ga, &tb, v) && ga) { nsh_hex16(t, ga); say("@"); say(t + 6); } } continue; }
        if (bd->type != UDR_BIND_UNIFORM_BUFFER && bd->type != UDR_BIND_STORAGE_BUFFER) continue;
        u64 a = g_nm_ba && g_nm_ba[i] ? g_nm_ba[i] : g_c5_bsrc ? g_c5_bsrc[i] : 0, n = g_nm_ba && g_nm_ba[i] ? (g_nm_bl[i] & 0x7FFFFFFFu) : g_c5_bsrn ? g_c5_bsrn[i] : 0;
        say(" | b"); say_dec(bd->binding); nsh_hex16(t, a); say(" a "); say(t + 4); say(" n "); say_dec((i64)n);
        if (!a || !n || n > 65536 || !mem_ok(a, n)) { say(" (not read)"); continue; }
        const u32 *w = (const u32 *)a; u32 nf = 0; float mx = 0; u64 h = 0xcbf29ce484222325ull;
        for (u32 q = 0; q < (u32)(n / 4); q++) { u32 v = w[q]; h ^= v; h *= 0x100000001b3ull; u32 e = (v >> 23) & 255; if (e == 255) { nf++; continue; } union { u32 u; float f; } c; c.u = v & 0x7FFFFFFFu; if (e >= 100 && e < 190 && c.f > mx) mx = c.f; }
        nsh_hex16(t, h); say(" h "); say(t + 8); say(" nf "); say_dec(nf); say(" max "); say_dec((i64)mx);
        (void)s_files;   /* n436: no input files (record-thread timing) */ }
    if (X->ibase && X->ibytes && X->ibytes <= 65536 && mem_ok(X->ibase, X->ibytes)) { u32 mxi = 0; for (u32 q = 0; q < X->count && (u64)(q + 1) * (X->idx32 ? 4 : 2) <= X->ibytes; q++) { u32 v = X->idx32 ? ((const u32 *)X->ibase)[q] : ((const u16 *)X->ibase)[q]; if (v > mxi) mxi = v; } nsh_hex16(t, X->ibase); say(" | ib "); say(t + 4); say(" bytes "); say_dec(X->ibytes); say(" maxindex "); say_dec(mxi); }
    say("\n"); }
static void w50_split(u32 why, const NgfX *X, const UdrBeginPass *cur, u32 npd) {   /* w50 SPLIT (dev, with --ngf-diag-passluma): why a pass of >= 20 draws ends: 1 twin-lazy copy-back, 2 counter fill, 3 compute, 4 other targets */
    if (!g_w50_plum_b || g_c5_fl < g_w50_plum_a || g_c5_fl >= g_w50_plum_b) return; char t[20];
    say("  w50 SPLIT flip "); say_dec((i64)g_c5_fl); say(" after "); say_dec(npd); say(" draws why "); say_dec(why); say(" next kind "); say_dec(X->kind);
    nsh_hex16(t, X->ps); say(" ps 0x"); say(t + 6); nsh_hex16(t, X->vs); say(" vs 0x"); say(t + 6); say(" twf "); say_dec(X->twf); say(" nsd "); say_dec(X->nsd); nsh_hex16(t, cur->color[0].image); say(" cur c0 "); say(t + 12);
    if (X->kind <= 3) { nsh_hex16(t, X->col[0]); say(" next c0 "); say(t + 12); say(" ncol "); say_dec(X->ncol); say("/"); say_dec(cur->ncolor); nsh_hex16(t, X->dep); say(" dep "); say(t + 12); nsh_hex16(t, cur->depth.image); say("/"); say(t + 12); say(" size "); say_dec(X->pw); say("x"); say_dec(X->ph); }
    say("\n"); }
static void c5_pass_rb(const UdrBeginPass *p, u32 ndraw) {
    if (g_w50_lca == 2 && g_w50_lclfl + 1 == (u32)g_c5_fl && g_w50_lclc < g_w50_lcln) { if (!g_w50_lcb_g) g_w50_lcb_g = (u8 *)malloc((u64)W50_LCB_N << 16);   /* w50 ALLCMP-BIG */
        for (; g_w50_lclc < g_w50_lcln && g_w50_lcb_g; g_w50_lclc++) { const u32 z = g_w50_lclc; u32 q = g_w50_lcb_k++ % W50_LCB_N; if (__atomic_load_n(&g_w50_lcb_own[q], __ATOMIC_ACQUIRE)) { g_w50_lca_busy++; continue; }
            g_w50_lcb_fl[q] = (u32)g_c5_fl; g_w50_lcb_n[q] = g_w50_lcl[z].n; g_w50_lcb_ps[q] = g_w50_lcl[z].ps; g_w50_lcb_ad[q] = g_w50_lcl[z].a;
            mem_copy(g_w50_lcb_g + ((u64)q << 16), (const void *)g_w50_lcl[z].a, g_w50_lcl[z].n);
            __atomic_store_n(&g_w50_lcb_own[q], 1, __ATOMIC_RELEASE); UdrReadbackBuffer r = {g_c5_ring, W50_LCB_TAG + q, g_w50_lcl[z].off, g_w50_lcl[z].n}; c5_emit_rec(UDR_OP_READBACK_BUFFER, &r, sizeof r); } }
    if (g_w50_lca == 1 && g_w50_lclfl + 1 == (u32)g_c5_fl && g_w50_lclc < g_w50_lcln) {   /* notes of the submissions made during flip f - 1 = this execution */ if (!g_w50_lca_g) g_w50_lca_g = (u8 *)malloc((u64)W50_LCA_N * 4096);   /* w50 ALLCMP v3 */
        for (u32 e = 0; e < 256 && g_w50_lclc < g_w50_lcln && g_w50_lclc < W50_LCA_N - 48 && g_w50_lca_g; e++, g_w50_lclc++) {   /* at most one slot ring per flip */ const u32 z = g_w50_lclc; u32 q = g_w50_lca_k++ % W50_LCA_N; if (__atomic_load_n(&g_w50_lca_own[q], __ATOMIC_ACQUIRE)) { g_w50_lca_busy++; continue; }
            g_w50_lca_fl[q] = (u32)g_c5_fl; g_w50_lca_bd[q] = 999; g_w50_lca_n[q] = g_w50_lcl[z].n; g_w50_lca_ps[q] = g_w50_lcl[z].ps; g_w50_lca_ad[q] = g_w50_lcl[z].a;
            mem_copy(g_w50_lca_g + (u64)q * 4096, (const void *)g_w50_lcl[z].a, g_w50_lcl[z].n);
            __atomic_store_n(&g_w50_lca_own[q], 1, __ATOMIC_RELEASE); UdrReadbackBuffer r = {g_c5_ring, W50_LCA_TAG + q, g_w50_lcl[z].off, g_w50_lcl[z].n}; c5_emit_rec(UDR_OP_READBACK_BUFFER, &r, sizeof r); } }
    if (g_w50_lc_pn && g_w50_lca) { if (!g_w50_lca_g) g_w50_lca_g = (u8 *)malloc((u64)W50_LCA_N * 4096);
        for (u32 k = 0; k < g_w50_lc_pn && g_w50_lca_g; k++) { u32 q = g_w50_lca_k++ % W50_LCA_N; if (__atomic_load_n(&g_w50_lca_own[q], __ATOMIC_ACQUIRE)) { g_w50_lca_busy++; continue; } g_w50_lca_fl[q] = (u32)g_c5_fl; g_w50_lca_bd[q] = g_w50_lc_p[k].bd; g_w50_lca_n[q] = g_w50_lc_p[k].n; g_w50_lca_ps[q] = g_w50_lc_p[k].ps; g_w50_lca_ad[q] = g_w50_lc_p[k].a;
            mem_copy(g_w50_lca_g + (u64)q * 4096, (const void *)g_w50_lc_p[k].a, g_w50_lc_p[k].n);
            __atomic_store_n(&g_w50_lca_own[q], 1, __ATOMIC_RELEASE); UdrReadbackBuffer r = {g_w50_lc_p[k].id, W50_LCA_TAG + q, g_w50_lc_p[k].off, g_w50_lc_p[k].n}; c5_emit_rec(UDR_OP_READBACK_BUFFER, &r, sizeof r); } g_w50_lc_pn = 0; }   /* w50 ALLCMP (dev) */
    if (g_w50_lc_pn) { for (u32 k = 0; k < g_w50_lc_pn; k++) { u32 q = g_w50_lc_k++ % 256; g_w50_lc_fl[q] = (u32)g_c5_fl; g_w50_lc_bd[q] = g_w50_lc_p[k].bd; g_w50_lc_n[q] = g_w50_lc_p[k].n; g_w50_lc_po[q] = g_w50_lc_p[k].po; g_w50_lc_pss[q] = g_w50_lc_p[k].ps; g_w50_lc_ad[q] = g_w50_lc_p[k].a;
            mem_copy(g_w50_lc_g[q], (const void *)g_w50_lc_p[k].a, g_w50_lc_p[k].n);   /* game bytes at execution */
            UdrReadbackBuffer r = {g_w50_lc_p[k].id, W50_LC_TAG + q, g_w50_lc_p[k].off, g_w50_lc_p[k].n}; c5_emit_rec(UDR_OP_READBACK_BUFFER, &r, sizeof r); } g_w50_lc_pn = 0; }   /* w50 LIGHTCMP (dev) */
    if (g_w50_fli_n) { for (u32 k = 0; k < g_w50_fli_n; k++) { u32 q = g_w50_fli_k++ % 2048; g_w50_fli_tfl[q] = (u32)g_c5_fl; g_w50_fli_tbd[q] = g_w50_fli_bd[k];
            UdrReadback r = {g_w50_fli_id[k], g_w50_fli_mip[k], 0, W50_FLI_TAG + q}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); } g_w50_fli_n = 0; }   /* w50 FLDRAW (dev) */
    if (g_w50_xc2_b) { u64 f = g_c5_fl; if (f >= g_w50_xc2_a && f < g_w50_xc2_b) { if (f != g_w50_xc2_pf) { g_w50_xc2_pf = f; g_w50_xc2_pi = 0; } g_w50_xc2_pi++;   /* w50 XC2 HOOK (dev, OFF) */
            for (u32 c = 0; c <= UDR_MAX_TARGETS; c++) { u32 im = c < UDR_MAX_TARGETS ? (c < p->ncolor ? p->color[c].image : 0) : (g_w50_xc2_m & 2 ? p->depth.image : 0);
                if (!im || (c && c < UDR_MAX_TARGETS && !(g_w50_xc2_m & 1))) continue;
                u32 q = g_w50_xc2_k % W50_XC2_N; if (__atomic_load_n(&g_w50_xc2_bz[q], __ATOMIC_ACQUIRE)) { g_w50_xc2_busy++; continue; } g_w50_xc2_k++; g_w50_xc2_fl[q] = (u32)f; g_w50_xc2_ps[q] = g_w50_xc2_pi; g_w50_xc2_nd[q] = ndraw; g_w50_xc2_id[q] = im; g_w50_xc2_sl[q] = (u8)(c < UDR_MAX_TARGETS ? c : 8); g_w50_xc2_lp[q] = g_w50_plum_lps;
                __atomic_store_n(&g_w50_xc2_bz[q], 1, __ATOMIC_RELEASE); UdrReadback r = {im, c < UDR_MAX_TARGETS ? p->color[c].mip : p->depth.mip, c < UDR_MAX_TARGETS ? p->color[c].layer : p->depth.layer, W50_XC2_TAG + q}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); } } }
    if (w50_434()) { if (g_c5_fl != g_n434_fl) { g_n434_fl = g_c5_fl; n434_check(); }   /* n434 FRING (dev) */
        if (p->ncolor && p->color[0].image) { u32 q = g_n434_k++ & 2047; g_n434_m[q].fl = (u32)g_c5_fl; g_n434_m[q].nd = ndraw; g_n434_m[q].id = p->color[0].image; g_n434_m[q].ps = g_w50_plum_lps; g_n434_m[q].vs = g_w50_plum_lvs;
            UdrReadback r = {p->color[0].image, p->color[0].mip, p->color[0].layer, 0x4E500000u + q}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); } }
    if (g_w50_plum_b) {   /* w50 PLUM HOOK (dev, OFF) */
        u64 f = g_c5_fl; if (f >= g_w50_plum_a && f < g_w50_plum_b) { if (f != g_w50_plum_pf) { g_w50_plum_pf = f; g_w50_plum_pi = 0; } g_w50_plum_pi++;
            if (p->ncolor && p->color[0].image) { u32 q = g_w50_plum_k++ % W50_PLUM_N; g_w50_plum_fl[q] = (u32)f; g_w50_plum_ps[q] = g_w50_plum_pi; g_w50_plum_nd[q] = ndraw; g_w50_plum_id[q] = p->color[0].image; g_w50_plum_dp[q] = p->depth.image; g_w50_plum_dl[q] = (u32)p->depth.load; g_w50_plum_ps_[q] = g_w50_plum_lps; g_w50_plum_vs_[q] = g_w50_plum_lvs;
                UdrReadback r = {p->color[0].image, 0, 0, W50_PLUM_TAG + q}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r);
                if (g_w50_plumd && g_w50_plum_pi <= 6) { char t_[20]; say("  w50 PLUMP flip "); say_dec((i64)f); say(" pass "); say_dec((i64)g_w50_plum_pi); say(" draws "); say_dec(ndraw); say(" ncol "); say_dec(p->ncolor);   /* w50 PLUMD: the pass layout */
                    for (u32 c = 0; c < p->ncolor && c < UDR_MAX_TARGETS; c++) { nsh_hex16(t_, p->color[c].image); say(" c"); say_dec(c); say("="); say(t_ + 12); say("/L"); say_dec(p->color[c].load); say("/m"); say_dec(p->color[c].mip); say("/vf"); say_dec(p->color[c].view_format); }
                    nsh_hex16(t_, p->depth.image); say(" d="); say(t_ + 12); say("/L"); say_dec(p->depth.load); say("/ro"); say_dec(p->depth.read_only); say(" "); say_dec(p->width); say("x"); say_dec(p->height); if (p->depth.image) { u64 ga_ = 0, sf_ = 0, tb_ = 0; u32 v_[8]; if (!ngf_res_img_info(p->depth.image, &sf_, &ga_, &tb_, v_)) { ga_ = 0; for (u32 k = 0; k < g_c5_ntw; k++) if (g_c5_tw[k].id == p->depth.image) { ga_ = g_c5_tw[k].base; break; } }   /* w50 DEPMEM (dev): the depth target's game memory */
                        nsh_hex16(t_, ga_); say(" dga 0x"); say(t_ + 6); if (ga_ && mem_ok(ga_, 65536)) { u32 n1 = 0, n0 = 0; for (u32 k = 0; k < 16384; k++) { u32 v = ((const u32 *)ga_)[k]; n1 += v == 0x3F800000u; n0 += v == 0; } say(" mem64k one "); say_dec(n1); say(" zero "); say_dec(n0); say(" first "); nsh_hex16(t_, *(const u32 *)ga_); say(t_ + 8); } else say(" mem unreadable"); }
                    say("\n"); }
                if (g_w50_plumd && p->depth.image && g_w50_plum_pi <= 6) { UdrReadback rd = {p->depth.image, 0, 0, W50_PLUMD_TAG + q}; c5_emit_rec(UDR_OP_READBACK, &rd, sizeof rd); } } } }   /* w50 PLUMD (--ngf-diag-passdepth, dev, OFF): depth after the first 6 passes */
    if (g_w46_twd_on || g_ngf_c5_tsy) w46_twd_pe();   /* w46_m10_20; w46_mc6: also with twinsync (its USE line) */   /* w60_120: the frame's timeline - each pass's first colour target after the pass */
    if (g_ngf_ddraw) w46_dd_pass(p);   /* w46_m9_30 HOOK (one line, --ngf-depth-draw, dev, OFF) */
    if (g_ngf_gbuf) w46_gb_pass(p);   /* w46_m9_32 HOOK (one line, --ngf-gbuf-dump, dev, OFF; measurement only) */
    if (w1d_on()) w1d_pass(p, ndraw);   /* w1 DIAG HOOK (one line, --ngf-diag-tiles / -raw / -draw, dev, OFF): exact per-tile fingerprints / raw dumps of the pass targets */
    if (g_ngf_rtrb | g_ngf_phash) w46_rtrb_pass(p);   /* w46_m9_6 HOOK (one line, --ngf-rt-readback, dev, OFF): small colour targets read back after their pass (every pass end calls this) */
    if (!g_c5_fin || !p->ncolor || !p->color[0].image || g_c5_prb >= C5_PRB_N) return;
    g_c5_prb_id[g_c5_prb] = p->color[0].image; g_c5_prb_n[g_c5_prb] = ndraw;
    UdrReadback r = {p->color[0].image, 0, 0, C5_TAG_PASS + g_c5_prb}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); g_c5_prb++;
}
static void c5_id_info(u32 id) {   /* w60_126 diag: the registry entry holding NGF image id, with all of its ways (format views of one memory range) */
    if (!g_nr_t || !id) return; u32 shown = 0;
    nr_lock();
    for (u32 i = 0; i < NR_N && shown < 2; i++) { const NrImg *c = &g_nr_t[i]; if (c->surf <= 1) continue;
        int hit = 0; for (u32 w = 0; w < NR_WAYS; w++) if (c->way[w].id == id) hit = 1; if (!hit) continue;
        char t[20]; say("      registry entry: T# base 0x"); nsh_hex16(t, c->tb); say(t); say(" decoded base 0x"); nsh_hex16(t, c->d.base); say(t);
        say(" fmt "); say_dec((i64)c->d.fmt); say(" "); say_dec((i64)c->d.w); say("x"); say_dec((i64)c->d.h); say(" fam "); say_dec((i64)c->fam); say(" cur way "); say_dec((i64)c->cur); say("\n");
        for (u32 w = 0; w < NR_WAYS; w++) { const NrWay *y = &c->way[w]; if (!y->id) continue;
            say("        way "); say_dec((i64)w); say(": id 0x"); nsh_hex16(t, y->id); say(t); say(" base 0x"); nsh_hex16(t, y->base); say(t);
            say(" fmt "); say_dec((i64)y->fmt); say(" "); say_dec((i64)y->w); say("x"); say_dec((i64)y->h); say(" levels "); say_dec((i64)y->nlev); say(" first "); say_dec((i64)y->first); say(" uploaded-level mask 0x"); nsh_hex16(t, y->mask); say(t); say(" layers "); say_dec((i64)y->dl); say(" type "); say_dec((i64)y->type);
            if (y->id == id) {   /* w60_184 diag: the zero-byte share of the levels' current memory (the E6 dump prints it for the first MB) */
                UdrTexDesc d = c->d; UdrMipLevel L[16]; u32 nl = d.nlev > 16 ? 16 : d.nlev;
                udr_mip_chain(d.tile_mode, d.bpe, (int)d.bc, d.w, d.h, d.bc ? (d.pitch + 3) / 4 : d.pitch, d.depth_or_layers, d.is3d, (int)d.pow2pad, nl, L);
                for (u32 lv = y->first; lv < nl && lv < y->first + 3; lv++) { u64 la = y->base + L[lv].offset, ls = L[lv].size, z = 0;
                    say("; level "); say_dec((i64)lv); say(" offset 0x"); nsh_hex16(t, L[lv].offset); say(t); say(" bytes "); say_dec((i64)ls);
                    if (ls && mem_ok(la, ls)) { for (u64 q = 0; q < ls; q++) z += ((const u8 *)la)[q] == 0; say(" zero "); say_dec((i64)z); } else say(" unreadable"); }
            }
            say(y->id == id ? "  <-\n" : "\n"); }
        shown++; }
    nr_unlock();
    if (!shown) say("      registry entry: none holds this id\n");
}
/* w60_136 (--ngf-c5-solo N): isolated textured draws. A draw qualifies when it has a colour target and samples an image that is no
   colour target C5 has seen (an asset texture); one draw per PS address, the largest viewports first. Its complete inputs are printed
   at execute time; its colour target 0 is read back right before and right after it (the pass is split around it), and the difference
   is saved as ngf_frame_N_soloI.bmp (unchanged pixels magenta); its sampled textures are read back as ngf_frame_N_soloI_tJ.*. */
static u32 g_c5_so_k[8], g_c5_so_t[8][16], g_c5_so_n;
static u32 c5_solo_pick(u32 n) {
    u32 ns = 0; u64 pss[8];
    if (g_ngf_c5_nsps) {   /* w60_138: by PS address, each entry the next draw of that PS (in submission order) */
        for (u32 e = 0; e < g_ngf_c5_nsps && ns < 8; e++) { u32 n0 = ns; u64 sp = g_ngf_c5_sps[e] & 0x00FFFFFFFFFFFFFFull; u32 occ = (u32)(g_ngf_c5_sps[e] >> 56), seen = 0;   /* w60_172: occ = n-th draw of the PS */
            for (u32 k = 0; k < n; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1];
                if ((X->kind == 4 ? 0 : (X->kind > 2 || !X->ncol || !X->col[0])) || (u64)X->ep < g_c5_fep || X->ps != sp) continue;   /* w60_145: dispatches too (CS address) */
                u32 pid = (X->kind == 4 || X->irp) ? X->pipe : g_c5_pid[X->pipe]; if (!pid || pid == ~0u) continue;
                if (occ && ++seen != occ) continue;
                int dup = 0; for (u32 i = 0; i < ns; i++) if (g_c5_so_k[i] == k) dup = 1; if (dup) continue;
                g_c5_so_k[ns++] = k; break; }
            if (ns == n0) { char t[20]; nsh_hex16(t, sp); say("  NGF C5 solo: no executable draw with ps 0x"); say(t); say(" in the frame\n"); } }
        for (u32 a = 1; a < ns; a++) for (u32 b = a; b > 0 && g_c5_so_k[b - 1] > g_c5_so_k[b]; b--) { u32 t = g_c5_so_k[b]; g_c5_so_k[b] = g_c5_so_k[b - 1]; g_c5_so_k[b - 1] = t; }
        g_c5_so_n = ns; say("  NGF C5 solo: "); say_dec((i64)ns); say(" draw(s) chosen by PS address\n"); return ns; }
    for (u32 pass2 = 0; pass2 < 2 && ns < g_ngf_c5_solo; pass2++)
    for (u32 k = 0; k < n && ns < g_ngf_c5_solo; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1];
        if (X->kind > 2 || !X->ncol || !X->col[0] || (u64)X->ep < g_c5_fep) continue;
        u32 pid = X->irp ? X->pipe : g_c5_pid[X->pipe]; if (!pid || pid == ~0u) continue;
        if (!pass2 && X->vp.w * X->vp.h < 128.0f * 128.0f) continue;   /* first round: draws with a viewport of 128 x 128 or more */
        int tex = 0; for (u32 j = 0; j < X->nb; j++) { const UdrBinding *b = &g_c5_b[X->b0 + j]; if ((b->type == UDR_BIND_SAMPLED_IMAGE || b->type == UDR_BIND_COMBINED) && b->id && !c5_im_get(b->id)) tex = 1; }
        if (!tex) continue;
        int dup = 0; for (u32 i = 0; i < ns; i++) if (pss[i] == X->ps || g_c5_so_k[i] == k) dup = 1; if (dup) continue;
        pss[ns] = X->ps; g_c5_so_k[ns++] = k; }
    g_c5_so_n = ns;
    say("  NGF C5 solo: "); say_dec((i64)ns); say(" textured draw(s) isolated\n");
    return ns;
}
static void c5_sayx(u64 v) { char t[20]; nsh_hex16(t, v); say("0x"); say(t); }
static void c5_sayf(float f) { i64 m = (i64)(f * 1000.0f); if (m < 0) { say("-"); m = -m; } say_dec(m / 1000); say("."); char t[8]; i64 r = m % 1000; t[0] = (char)('0' + r / 100); t[1] = (char)('0' + r / 10 % 10); t[2] = (char)('0' + r % 10); t[3] = 0; say(t); }
/* REGRESSION GUARD UI2: menu background drops for a frame. Cause: pipeline published before its create info. Fixed: n220. Check menu_sam before changing this (guards.py). */
static void c5_solo_dump(u32 si, u32 k, const NgfX *X, u32 pid) {
    say("  NGF C5 SOLO "); say_dec((i64)si); say(": order "); say_dec((i64)k + 1); say(" kind "); say_dec((i64)X->kind); say(" count "); say_dec((i64)X->count); say(" inst "); say_dec((i64)X->ninst);
    say(" idx32 "); say_dec((i64)X->idx32); say(" vs "); c5_sayx(X->vs); say(" ps "); c5_sayx(X->ps); say(" nsh pipe "); say_dec((i64)X->pipe); say(" ngf pipe "); c5_sayx(pid); say("\n");
    say("    pass "); say_dec((i64)X->pw); say("x"); say_dec((i64)X->ph); for (u32 i = 0; i < X->ncol; i++) { say(" col"); say_dec((i64)i); say(" "); c5_sayx(X->col[i]); } say(" depth "); c5_sayx(X->dep);
    say(" | vp "); c5_sayf(X->vp.x); say(" "); c5_sayf(X->vp.y); say(" "); c5_sayf(X->vp.w); say(" "); c5_sayf(X->vp.h); say(" z "); c5_sayf(X->vp.min_depth); say(".."); c5_sayf(X->vp.max_depth);
    say(" | sc "); say_dec((i64)X->sc.x); say(" "); say_dec((i64)X->sc.y); say(" "); say_dec((i64)X->sc.w); say(" "); say_dec((i64)X->sc.h); say("\n");
    if (!X->irp && X->pipe < NSH_PIPE_N && g_nsh_pipe[X->pipe].xpc) { const UdrPipelineCreate *pc = g_nsh_pipe[X->pipe].xpc;
        say("    pipeline: vs "); say_dec((i64)pc->vs); say(" ps "); say_dec((i64)pc->ps); say(" topology "); say_dec((i64)pc->topology); say(" cull "); say_dec((i64)pc->cull); say(" depth fmt "); say_dec((i64)pc->depth_format);
        say(" test "); say_dec((i64)pc->depth_test); say(" write "); say_dec((i64)pc->depth_write); say(" cmp "); say_dec((i64)pc->depth_compare);
        for (u32 i = 0; i < pc->ncolor && i < 8; i++) { const UdrBlend *bl = &pc->blend[i]; say(" | c"); say_dec((i64)i); say(" fmt "); say_dec((i64)pc->color_format[i]); say(" mask "); say_dec((i64)bl->write_mask); say(" blend "); say_dec((i64)bl->enable);
            if (bl->enable) { say(" "); say_dec((i64)bl->src_color); say("/"); say_dec((i64)bl->dst_color); say("/"); say_dec((i64)bl->op_color); say(" a "); say_dec((i64)bl->src_alpha); say("/"); say_dec((i64)bl->dst_alpha); say("/"); say_dec((i64)bl->op_alpha); } }
        say("\n"); }
    if (!X->irp && X->pipe < NSH_PIPE_N) { const NshPipe *P = &g_nsh_pipe[X->pipe];   /* w60_219b diag: the solo draw's programs for offline review: variant keys (= Cache\ngf_spirv\<key>.spv) + the game code */
        for (u32 st = 0; st < 2; st++) { u32 vi = st ? P->ps_var : P->vs_var; if (st && !P->has_ps) continue;
            if (vi >= NSH_VAR_N) continue;
            const NshVar *V = &g_nsh_var[vi]; char fp[600], d[24]; Sb sb = {fp, 0, sizeof fp};
            say(st ? "    PS" : "    VS"); say(" variant key "); { char t[20]; nsh_hex16(t, V->key); say(t); } say(" words "); say_dec((i64)V->nwords); say(" in memory "); say_dec((i64)(V->words != 0));
            u64 ca = st ? X->ps : X->vs; u32 cb = V->prog < NSH_PROG_N ? g_nsh_prog[V->prog].code_bytes : 0;
            say(" code bytes "); say_dec((i64)cb);
            sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_frame_"); fmt_dec(d, g_ngf_c5_frame); sb_s(&sb, d); sb_s(&sb, "_solo"); fmt_dec(d, si); sb_s(&sb, d); sb_s(&sb, st ? "_ps.gcn" : "_vs.gcn");
            if (ca && cb && cb < 0x40000 && nsh_rd_ok(ca, cb)) { void *f = plat_open_write(fp); if (f) { plat_write_bin(f, (const void *)ca, cb); plat_close(f); say(" -> "); say(fp); } }
            say("\n"); } }
    say("    push (VS 0..15 | PS 16..31):"); for (u32 i = 0; i < 32; i++) { char t7[20]; nsh_hex16(t7, X->push[i]); say(i == 16 ? " |" : ""); say(" "); say(t7 + 8); } say("\n");
    if (g_c5_xsh) { u32 xi = (u32)(X - g_c5_x); const NgfSh *h = &g_c5_xsh[xi];
        say("    shader header: vs nvgpr "); say_dec((i64)h->vs_nvgpr); say(" vcc "); say_dec((i64)h->vs_vcc); say(" nuser "); say_dec((i64)h->vs_nuser); say(" | ps nvgpr "); say_dec((i64)h->ps_nvgpr); say(" nuser "); say_dec((i64)h->ps_nuser);
        say(" interp "); c5_sayx(h->ps_interp); say(" kill "); say_dec((i64)h->ps_kill); say(" zorder "); say_dec((i64)h->ps_zorder); say(" | ps inputs "); say_dec((i64)h->psin_n); say(":");
        for (u32 i = 0; i < h->psin_n && i < 32; i++) { say(" "); say_dec((i64)h->psin_loc[i]); if (h->psin_fl[i]) { say("/f"); say_dec((i64)h->psin_fl[i]); } } say("\n"); }
    for (u32 j = 0; j < X->nb; j++) { const UdrBinding *b = &g_c5_b[X->b0 + j];
        say("    binding "); say_dec((i64)b->binding); say(" type "); say_dec((i64)b->type); say(" id "); c5_sayx(b->id);
        if (nsh_use_of(b->type) != 2) { say(" sampler "); c5_sayx(b->sampler); say(" view fmt "); say_dec((i64)b->view_format); say(" swizzle "); c5_sayx(b->swizzle); say(" mips "); say_dec((i64)b->base_mip); say("+"); say_dec((i64)b->mip_count);
            say(" layers "); say_dec((i64)b->base_layer); say("+"); say_dec((i64)b->layer_count); say(c5_im_get(b->id) ? " (a colour target)" : " (asset)"); }
        else { say(" ring offset "); say_dec((i64)b->offset); say(" range "); say_dec((i64)b->range); }
        say("\n");
        u32 sn = g_c5_bsn[X->b0 + j];
        if (sn) { const C5Sn *q = &g_c5_sn[sn - 1]; say("      words ("); say_dec((i64)q->dw); say(")"); u32 nw = nsh_use_of(b->type) != 2 ? (q->dw < 28 ? q->dw : 28) : (q->dw < 4 ? q->dw : 4);
            for (u32 i = 0; i < nw; i++) { char t[20]; nsh_hex16(t, q->w[i]); say(" "); say(t + 8); }
            if (nsh_use_of(b->type) == 2) { say(" | memory "); c5_sayx(q->base); say(" bytes "); say_dec((i64)q->bytes); say(":"); u64 m = q->bytes < 96 ? q->bytes / 4 : 24;
                for (u32 i = 0; i < m; i++) { char t[20]; nsh_hex16(t, q->w[4 + i]); say(i % 8 ? " " : "\n        "); say(t + 8); } }
            say("\n"); }
        else say("      (no snapshot)\n");
        if (nsh_use_of(b->type) != 2 && b->type != UDR_BIND_SAMPLER) c5_id_info(b->id); }
}
/* ---- P1c-R (--ngf-p1cr): the sweep (flip thread). Deferred entries whose epoch left the window are processed: registry ids destroyed (R17),
   base tables purged for destroyed registry surfaces and C5 images at those bases taken out (R18 / R14 / R12), C5 images destroyed and
   their bytes taken off the VRAM estimate (R21). The image table is aged when it passes 3/4 (entries older than the window; their
   feedback copies destroyed). all = 1 at the window's end: every pending destroy is emitted. */
static struct { u32 id; u64 b; } g_c5_p1col[1024]; static u32 g_c5_np1col;
static int c5_p1_inr(u64 x, const C5Dq *q) { return (q->a && x >= q->a && x < q->a + q->n) || (q->b && x >= q->b && x < q->b + q->n); }
static void c5_p1_destroy(u32 id, u64 bytes) {   /* flip thread, no lock held: the id out of the image / base tables, then destroyed (bytes 0: a registry image) */
    u32 fb = 0; u64 fbb = 0;
    c5_lock();
    for (u32 i = 0; i < g_c5_nim; i++) if (g_c5_im[i].id == id) { fb = g_c5_im[i].fb; fbb = c5_p1_ibytes(g_c5_im[i].fmt, g_c5_im[i].w, g_c5_im[i].h, 1);
        C5_TSQ_B(); g_c5_nim--; g_c5_im[i] = g_c5_im[g_c5_nim]; g_c5_ime[i] = g_c5_ime[g_c5_nim]; C5_TSQ_E(); c5_cnt(C5R_P1PURGE, 1); break; }
    c5_lw_drop_id(id);
    c5_unlock();
    for (u32 i = 0; i < g_c5_nxlw; ) if (g_c5_xlw[i].id == id) { g_c5_nxlw--; g_c5_xlw[i] = g_c5_xlw[g_c5_nxlw]; g_c5_xlwe[i] = g_c5_xlwe[g_c5_nxlw]; } else i++;
    if (fb) { UdrDestroy f = {fb}; nr_emit(UDR_OP_DESTROY, &f, sizeof f, 0, 0); c5_p1_vram(fbb, 0); }
    UdrDestroy dd = {id}; nr_emit(UDR_OP_DESTROY, &dd, sizeof dd, 0, 0);
    if (bytes) c5_p1_vram(bytes, 0);
}
static void c5_p1_range(const C5Dq *q) {   /* flip thread: a destroyed registry surface's ranges; entries noted / used after the destroy stay */
    u32 tag = (u32)q->tag; u64 fep = g_c5_fep;
    c5_lock();
    for (u32 i = 0; i < g_c5_nlw; ) if (c5_p1_inr(g_c5_lw[i].base, q) && g_c5_lwe[i] <= tag) { C5_TSQ_B(); w47_rk_bump(g_c5_lw[i].base); g_c5_nlw--; g_c5_lw[i] = g_c5_lw[g_c5_nlw]; g_c5_lwe[i] = g_c5_lwe[g_c5_nlw]; C5_TSQ_E(); c5_cnt(C5R_P1PURGE, 1); } else i++;
    for (u32 i = 0; i < g_c5_ndw; ) if (c5_p1_inr(g_c5_dw[i], q) && g_c5_dwe[i] <= tag) { C5_TSQ_B(); w47_rk_bump(g_c5_dw[i]); g_c5_ndw--; g_c5_dw[i] = g_c5_dw[g_c5_ndw]; g_c5_dwe[i] = g_c5_dwe[g_c5_ndw]; C5_TSQ_E(); c5_cnt(C5R_P1PURGE, 1); } else i++;
    for (u32 i = 0; i < g_c5_nca && g_c5_np1col < 1024; ) { const C5Ca *a = &g_c5_ca[i];
        if (c5_p1_inr(a->base, q) && g_c5_cal[i] <= tag && (u64)g_c5_cal[i] < fep) { g_c5_p1col[g_c5_np1col].id = a->id; g_c5_p1col[g_c5_np1col].b = c5_p1_ibytes(a->fmt, a->w, a->h, a->d); g_c5_np1col++; c5_ca_del(i); c5_cnt(C5R_P1CAEVI, 1); } else i++; }
    for (u32 i = 0; i < g_c5_ntw && g_c5_np1col < 1024; i++) { C5Tw *t = &g_c5_tw[i];
        if (t->id && c5_p1_inr(t->base, q) && g_c5_twl[i] <= tag && (u64)g_c5_twl[i] < fep) { g_c5_p1col[g_c5_np1col].id = t->id; g_c5_p1col[g_c5_np1col].b = c5_p1_ibytes(t->fmt, t->w, t->h, 1); g_c5_np1col++; { C5_TSQ_B(); u64 ob = t->base; t->id = 0; t->base = 0; w47_rk_bump(ob); C5_TSQ_E(); } c5_cnt(C5R_P1TWEVI, 1); } }
    for (u32 i = 0; g_c5_dtp && i < C5_DT_N; i++) { C5Dtp *e = &g_c5_dtp[i]; if (!e->n || !c5_p1_inr(e->base, q) || e->use > tag || (u64)e->use >= fep || g_c5_np1col + C5_DTP_N > 1024) continue;
        int bz = 0; for (u32 j = 0; j < e->n; j++) bz |= e->busy[j]; if (bz) continue;
        for (u32 j = 0; j < e->n; j++) if (e->id[j]) { g_c5_p1col[g_c5_np1col].id = e->id[j]; g_c5_p1col[g_c5_np1col].b = e->vb; g_c5_np1col++; }
        e->n = 0; g_c5_ndtk--; c5_cnt(C5R_P1DTEVI, 1); }
    c5_unlock();
    for (u32 i = 0; i < g_c5_nxlw; ) if (c5_p1_inr(g_c5_xlw[i].base, q) && g_c5_xlwe[i] <= tag) { g_c5_nxlw--; g_c5_xlw[i] = g_c5_xlw[g_c5_nxlw]; g_c5_xlwe[i] = g_c5_xlwe[g_c5_nxlw]; c5_cnt(C5R_P1PURGE, 1); } else i++;
}
static void c5_p1_sweep(int all) {
    static C5Dq b[256];
    u32 nrg = 0;
    for (int round = 0; round < 64; round++) {
        u32 n = 0; u64 fep = g_c5_fep;
        while (__atomic_exchange_n(&g_c5_dqlk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
        while (n < 256 && g_c5_dqh != g_c5_dqt) { const C5Dq *q = &g_c5_dq[g_c5_dqh & (C5_DQ_N - 1)];
            if (!all && ((q->kind != 3 && q->tag >= fep) || (q->kind == 2 && nrg >= 64))) break;   /* in order; at most 64 range purges per flip */
            if (q->kind == 2) nrg++;
            if (q->kind == 1) c5_ds_del(q->id);
            b[n++] = *q; g_c5_dqh++; }
        __atomic_store_n(&g_c5_dqlk, 0, __ATOMIC_RELEASE);
        if (!n) break;
        for (u32 k = 0; k < n; k++) { const C5Dq *q = &b[k];
            if (q->kind == 1) c5_p1_destroy(q->id, 0);
            else if (q->kind == 3) c5_p1_destroy(q->id, q->n);
            else if (!all) { g_c5_np1col = 0; c5_p1_range(q); for (u32 i = 0; i < g_c5_np1col; i++) c5_p1_destroy(g_c5_p1col[i].id, g_c5_p1col[i].b); } }
    }
    if (!all && g_c5_nim > C5_IM_N * 3 / 4) {   /* image table: entries no record of the window uses leave (re-noted on their next use) */
        u64 fep = g_c5_fep; g_c5_np1col = 0;
        c5_lock();
        for (u32 i = 0; i < g_c5_nim && g_c5_np1col < 1024; ) if ((u64)g_c5_ime[i] < fep) { const C5Im *m = &g_c5_im[i];
                if (m->fb) { g_c5_p1col[g_c5_np1col].id = m->fb; g_c5_p1col[g_c5_np1col].b = c5_p1_ibytes(m->fmt, m->w, m->h, 1); g_c5_np1col++; }
                C5_TSQ_B(); g_c5_nim--; g_c5_im[i] = g_c5_im[g_c5_nim]; g_c5_ime[i] = g_c5_ime[g_c5_nim]; C5_TSQ_E(); c5_cnt(C5R_P1IMEVI, 1); }
            else i++;
        c5_unlock();
        for (u32 i = 0; i < g_c5_np1col; i++) { UdrDestroy dd = {g_c5_p1col[i].id}; nr_emit(UDR_OP_DESTROY, &dd, sizeof dd, 0, 0); c5_p1_vram(g_c5_p1col[i].b, 0); }
    }
}
static void c5_p1_reset(void) {   /* under c5_lock, at the window's start */
    if (g_c5_bkg) h_memset(g_c5_bkg, 0, (u64)(C5_BULK / 4096) * 4);
    g_c5_nbkdl = 0; h_memset(g_c5_bkrc, 0, sizeof g_c5_bkrc);
}
static void c5_p1_install(void) {
    g_c5_dtp = (C5Dtp *)calloc(C5_DT_N, sizeof(C5Dtp)); g_c5_bkg = (u32 *)calloc(C5_BULK / 4096, 4); g_c5_bkdl = (u32 *)calloc(C5_BK_N, 4);
    if (!g_c5_bkg || !g_c5_bkdl) { free(g_c5_bkg); free(g_c5_bkdl); g_c5_bkg = 0; g_c5_bkdl = 0; }
    g_nr_dfhook = c5_p1_dfhook; g_nr_rghook = c5_p1_rghook;
    say("  NGF C5 (--ngf-p1cr, development): long-window lifecycle of C5's tables and images (dyntex pools, alias / twin / pipeline / base-table aging, deferred registry destroys, bulk re-carve)");
    if (!g_c5_dtp) say(" - dyntex pool allocation FAILED (run-long dyntex table)");
    if (!g_c5_bkg) say(" - bulk map allocation FAILED (no re-carve)");
    say("\n");
}
static void c5_p1_report(void) {
    u32 ca = 0, tw = 0, dk = 0, di = 0; c5_lock();
    ca = g_c5_nca; for (u32 i = 0; i < g_c5_ntw; i++) if (g_c5_tw[i].id) tw++;
    if (g_c5_dtp) for (u32 i = 0; i < C5_DT_N; i++) if (g_c5_dtp[i].n) { dk++; for (u32 j = 0; j < g_c5_dtp[i].n; j++) if (g_c5_dtp[i].id[j]) di++; }
    u32 nlw = g_c5_nlw, ndw = g_c5_ndw, nim = g_c5_nim, nbk = g_c5_nbk, ndl = g_c5_nbkdl; c5_unlock();
    u32 dq = g_c5_dqt - g_c5_dqh;
    say("      P1c-R C5 tables (--ngf-p1cr): aliases "); say_dec((i64)ca); say("/"); say_dec(C5_CA_N); say(", twins "); say_dec((i64)tw); say("/512, dyntex keys "); say_dec((i64)dk); say("/"); say_dec(C5_DT_N);
    say(" ("); say_dec((i64)di); say(" images), last-writer "); say_dec((i64)nlw); say("/"); say_dec(C5_LW_N); say(", depth bases "); say_dec((i64)ndw); say("/"); say_dec(C5_DW_N);
    say(", exec writers "); say_dec((i64)g_c5_nxlw); say("/"); say_dec(C5_XLW_N); say(", images "); say_dec((i64)nim); say("/"); say_dec(C5_IM_N);
    say(", CS pipelines "); say_dec((i64)g_c5_ncph); say("/"); say_dec(C5_CPH_N * 3 / 4); say(", tess / GS pipelines "); say_dec((i64)g_c5_ntph); say("/"); say_dec(C5_TPH_N * 3 / 4);
    say(", registered "); say_dec((i64)g_c5_nreg); say("/"); say_dec(C5_REG_NP); say(", bulk entries "); say_dec((i64)nbk); say(" ("); say_dec((i64)ndl); say(" unused)");
    say(", deferral queue "); say_dec((i64)dq); say("; NGF VRAM estimate "); say_dec((i64)(g_nr_vram_est >> 20)); say(" MB (peak "); say_dec((i64)(g_nr_vram_peak >> 20)); say(" MB)\n");
}
static u32 g_c5_tdr, g_c5_tdr_o[C5_TDEP_N];   /* w60_190d diag: depth runs captured, the order of each run's last draw */
/* w46 P3 M5 / M7 / M8 (--ngf-present-win, dev, OFF): NGF presents the frame it executed. Emitted AFTER the frame's FLUSH and markers, so
   with --ngf-async the copy is its own submission (acquire semaphore -> copy -> present semaphore) and no frame work waits for the
   window. Frame id = the C5 flip number (the game's flip CALL count; S5 step 2: = the NGF frame id under --ngf-vo). A shot frame's
   present is synchronous and its window pixels go to ngf_shot_<frame id>.bmp. */
static u32 g_c5_ps_fl[256], g_c5_nps; static u64 g_c5_ps_asked, g_c5_ps_noimg;
static u32 g_ngf_wcatch;   /* w46 --ngf-white-catch N (dev, default OFF; measurement only): N = white share in per mille that triggers (ngf_rtdump.c) */
static void w46_wc_check(u32 fid, u64 wh, u64 tot);   /* ngf_rtdump.c */
static u32 g_w50_rk, g_w50_fui, g_w50_fsk, g_w50_disp_id, g_w50_uipre_done; static void w50_fstat_put(u32 fl, u32 ui, u32 sk);
enum { W50_UIPRE_TAG = 0x4E4A0000u };   /* + C5 flip & 63: the display image just before the frame's first UI draw on it (w50 SHOT ui-pixels, dev) */
static void w50_uipre_put(u32 fl, u32 w, u32 h, u32 fmt, u32 bpp, const void *px);
static int c5_ps_want_x(u64 fid);
static int c5_ps_want(u64 fid) { if (g_w50_rk) return 1; return c5_ps_want_x(fid); }
static int c5_ps_want_x(u64 fid) {
    if (g_ngf_pwin_shots && fid % g_ngf_pwin_shots == 0) return 1;
    if (g_w47_psb && fid >= g_w47_psa && fid <= g_w47_psb) return 1;   /* w47 --ngf-present-shots-win */
    if (g_opt_shot > 0 && (u64)g_opt_shot == fid) return 1;
    for (int i = 0; i < g_nshot_more; i++) if (g_shot_more[i] == fid) return 1;
    return 0;
}
static void c5_pwin_present(u64 disp) {
    if (!g_nr_pwin_on || !disp) return;
    u32 id = 0, fmt = 0, w = 0, h = 0; int cok = 0;
    if (!ngf_res_rt_image(disp, &id, &fmt, &w, &h, &cok)) { g_w50_disp_id = 0; if (g_c5_ps_noimg++ < 5) { say("  NGF present window: flip "); say_dec((i64)g_c5_fl); say(" display buffer has no NGF image - not presented\n"); } return; }
    g_w50_disp_id = id;   /* w50 SHOT (dev): the display image, for the pre-UI readback of the next frame */
    UdrPresent pr = {id, g_vo_attr.w && g_vo_attr.w <= w ? g_vo_attr.w : 0, g_vo_attr.h && g_vo_attr.h <= h ? g_vo_attr.h : 0, 0};   /* the display's size: the top-left part of the image */
    u64 fid = g_ngf_vo ? __atomic_load_n(&g_vo_frame_id, __ATOMIC_ACQUIRE) : g_c5_fl;   /* S5: the NGF frame id (= the C5 flip call count) */
    if (c5_ps_want(fid)) { u32 k = g_c5_nps++ & 255; g_c5_ps_fl[k] = (u32)fid; pr.readback_tag = C5_TAG_PSHOT + k; }
    c5_emit_rec(UDR_OP_PRESENT, &pr, sizeof pr); g_c5_ps_asked++;
}
static void c5_execute_b(u64 disp);
static u32 g_w50_fsa, g_w50_fsb; static u64 g_w50_fsp[C5R_N];   /* w50 FSTAT (--ngf-diag-fstat A B, dev, OFF): per execution in flips [A, B) the C5 reason counters that changed (index:delta) */
static void w50_lca_hk(void) {   /* w50 ALLCMP: per execution, what the hook took / skipped */
    if (!g_w50_lca || g_c5_fl < g_w50_lc_a || g_c5_fl >= g_w50_lc_b) return;
    say("  w50 ALLCMP hook flip "); say_dec((i64)g_c5_fl); say(" span-noted "); say_dec(g_w50_lclfl + 1 == (u32)g_c5_fl ? g_w50_lcln : 0); say(" emitted "); say_dec(g_w50_lclfl + 1 == (u32)g_c5_fl ? g_w50_lclc : 0); say(" notefl "); say_dec(g_w50_lclfl); say(" note-skips "); say_dec(g_w50_lcl_skip); g_w50_lcl_skip = 0; say(" taken "); say_dec(g_w50_lca_nok); say(" no-span-note "); say_dec(g_w50_lca_nsp); say(" size/addr "); say_dec(g_w50_lca_nsz); say(" dropped "); say_dec(g_w50_lca_drop); say("\n");
    g_w50_lca_nok = g_w50_lca_nsp = g_w50_lca_nsz = 0; }
static void w50_fstat(void) {
    if (!g_w50_fsb) return; u64 f = g_c5_fl; int in = f >= g_w50_fsa && f < g_w50_fsb;
    if (in) { say("  w50 FSTAT flip "); say_dec((i64)f); for (u32 k = 0; k < C5R_N; k++) { u64 v = g_c5_n[k], d = v - g_w50_fsp[k]; if (d) { say(" "); say_dec(k); say(":"); say_dec((i64)d); } } say("\n"); }
    for (u32 k = 0; k < C5R_N; k++) g_w50_fsp[k] = g_c5_n[k]; }
static void c5_execute(u64 disp) {   /* w60_260 F2: with --ngf-mem-wbflush one execution (emit tag xser + 1 .. FLUSH .. marker .. S4 mark) never
                                       interleaves with an F2 write-back batch (ngf_mem.c g_nm_exlk; F2 only try-locks it). Off: the old body. */
    if (g_w50_dcq) w50_dc_drain();   /* w50 DEFCOPY: every queued record-time copy is in the IR before the records execute */
    w50_ev(5, g_nm_xser, 0);
    if (!g_ngf_mem_wbflush) { c5_execute_b(disp); w50_ev(6, g_nm_xser, 0); w50_fstat(); w50_lca_hk(); return; }
    nm_exlk_take(); c5_execute_b(disp); nm_exlk_drop(); w50_ev(6, g_nm_xser, 0); w50_fstat(); w50_lca_hk();
}
static void c5_execute_b(u64 disp);
/* w50 TRACE (--ngf-c5-trace-base HEX FLIP, dev, measurement): ids of the images at that memory (aliases + registry targets), then
   for every executed record of one execution: which of them it writes (colour / storage) or samples, with the id it ended up using */
static u32 g_w50_tri[32], g_w50_trn, g_w50_trl; static int g_w50_trd;
static int w50_tr_is(u32 id, u32 *isal) { for (u32 i = 0; i < g_w50_trn; i++) if (g_w50_tri[i] == id) { *isal = c5_is_alias(id); return 1; } return 0; }
static void w50_tr_ids(void) {
    g_w50_trn = 0; c5_lock(); for (u32 i = 0; i < g_c5_nca && g_w50_trn < 32; i++) if (g_c5_ca[i].base == g_c5_trb) g_w50_tri[g_w50_trn++] = g_c5_ca[i].id;
    for (u32 j = 0; j < W50_RB_N && g_w50_trn < 32; j++) if (g_w50_rbi[j] && g_w50_rbb[j] == g_c5_trb) g_w50_tri[g_w50_trn++] = g_w50_rbi[j]; c5_unlock();
    u32 rid = 0, f = 0, w = 0, h = 0; int st = -1; if (ngf_res_rt_image(g_c5_trb, &rid, &f, &w, &h, &st) && rid && g_w50_trn < 32) { int dup = 0; for (u32 i = 0; i < g_w50_trn; i++) if (g_w50_tri[i] == rid) dup = 1; if (!dup) g_w50_tri[g_w50_trn++] = rid; }
    char t[20]; say("  w50 TRACE base 0x"); nsh_hex16(t, g_c5_trb); say(t); say(" flip "); say_dec((i64)g_ngf_flips); say(": ids");
    for (u32 i = 0; i < g_w50_trn; i++) { u32 al = 0; c5_lock(); for (u32 j = 0; j < g_c5_nca; j++) if (g_c5_ca[j].id == g_w50_tri[i]) { al = 1; say(" alias 0x"); nsh_hex16(t, g_w50_tri[i]); say(t + 8); say(" fmt "); say_dec(g_c5_ca[j].fmt); say(" "); say_dec(g_c5_ca[j].w); say("x"); say_dec(g_c5_ca[j].h); break; } c5_unlock();
        if (!al) { say(" reg 0x"); nsh_hex16(t, g_w50_tri[i]); say(t + 8); } }
    say("\n");
}
static void w50_tr_rec(const NgfX *X, u32 k) {
    if (g_w50_trl >= 400) return; char t[20]; u32 al = 0; int hit = 0;
    for (u32 i = 0; i < X->ncol && i < 8; i++) if (X->col[i] && w50_tr_is(X->col[i], &al)) { if (!hit++) { say("    #"); say_dec(k); say(X->kind == 4 ? " CS " : " draw "); nsh_hex16(t, X->kind == 4 ? X->vs : X->ps); say(t + 6); }
        say(" | colour"); say_dec(i); say(al ? " ALIAS 0x" : " REG 0x"); nsh_hex16(t, X->col[i]); say(t + 8); }
    for (u32 j = 0; j < X->nb; j++) { const UdrBinding *b = &g_c5_b[X->b0 + j]; if (!b->id || !w50_tr_is((u32)b->id, &al)) continue;
        if (!hit++) { say("    #"); say_dec(k); say(X->kind == 4 ? " CS " : " draw "); nsh_hex16(t, X->kind == 4 ? X->vs : X->ps); say(t + 6); }
        say(b->type == UDR_BIND_STORAGE_IMAGE ? " | STORE" : " | samp"); say(al ? " ALIAS 0x" : " REG 0x"); nsh_hex16(t, (u32)b->id); say(t + 8);
        if (b->view_format) { say(" vf "); say_dec(b->view_format); } }
    if (hit) { say("\n"); g_w50_trl++; }
}
/* n215 PROGEXEC (--ngf-c5-progexec N, dev, OFF): during the game's submit, once N new records are final, they are executed
   (IR emitted, the open pass closed, one FLUSH = an async submit) so the backend / GPU start before the flip; the flip's execution
   continues from that record with the SAME epoch end as before (one marker, write-back, labels, read-backs per frame). */
static volatile u64 g_w50_a11n;   /* n219 A11 diag */
static u32 g_w50_ata, g_w50_atb; static u64 g_w50_atn[3];   /* n219 ATLAS (--ngf-diag-atlas A:B, dev): per flip, draws into big depth-only targets */
static u32 g_w50_px_part;   /* (g_w50_pex: ngf_submit.c) */ static volatile u64 g_w50_pxn[4];   /* [0] partial executions [1] records executed early [2] flips with a partial [3] stale state dropped */
static struct { int act; u32 k, lastcol, nds, nck, w50ei, w50ef; u64 ep; } g_w50_px;
/* n226 LATECAP (--ngf-c5-latecap, dev, OFF): capture CPU-written data as late as the PS4's GPU reads it. Right before a batch of records
   executes, every span its read bindings use that holds mirror-VALID pages is asked (write-tracking client 2) for writes made since NGF
   copied them at submission; a written VALID page is copied again (RAM -> span) in IR order before the batch (one full barrier before
   the copies; the execution's own barrier orders them before the draws). Same data path and the same page state as RMIR - only later. */
static void *g_w50_lcpg[16]; static struct { u64 off, src; } g_w50_lcu[4096];
static void w50_lc_exec(u32 k0, u32 n) {
    if (!g_w50_lc || !g_w50_rm || !g_nm_ba || k0 >= n) return;   /* n227: g_w50_rm (RMIR on); n226 tested g_w50_rmq = a per-binding flag that is 0 here -> never ran (N7AX void) */
    if (!g_w50_lcs) { g_w50_lcs = (u32 *)calloc(NM_MAP_MAX, 4); if (!g_w50_lcs) return; }
    u32 ser = ++g_w50_lcser, nu = 0; g_w50_lkn[0]++;
    c5_lock();
    for (u32 k = k0; k < n && nu < 4096; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1];
        for (u32 j = 0; j < X->nb && nu < 4096; j++) { u32 i = X->b0 + j; u64 a = g_nm_ba[i]; if (!a || (g_nm_bl[i] >> 31)) continue;
            u64 e = a + (g_nm_bl[i] & 0x7FFFFFFFu); if (e <= a) continue;
            for (u64 si = a >> NM_SH; si <= (e - 1) >> NM_SH && nu < 4096; si++) { int m = nm_slot(si, 0); if (m < 0) continue;
                if (g_w50_lcs[m] == ser) continue; g_w50_lcs[m] = ser;
                if (!g_w50_rmv[m] || g_w50_rmk[m] != si + 1 || g_w50_rmo[m] != g_nm_so[m]) continue;   /* no page served from the mirror at this placement */
                i64 r = wts_dirty(2, (void *)(si << NM_SH), NM_SPAN, g_w50_lcpg, 16); g_w50_lkn[1]++;
                if (r < 0) { g_w50_lkn[6]++; g_w50_rmv[m] = 0; continue; }   /* cannot tell: the pages are no longer VALID (the next use copies them) */
                for (i64 q = 0; q < r; q++) { u64 pp = (u64)g_w50_lcpg[q] & ~4095ull; if ((pp >> NM_SH) != si) continue; u16 bit = (u16)(1u << ((pp >> 12) & 15)); g_w50_lkn[2]++;
                    if (nu >= 4096) { g_w50_rmv[m] &= (u16)~bit; continue; }   /* audit w7: the query consumed this page's write - with no room for the late copy it must not stay VALID (the next use uploads it) */
                    if (!(g_w50_rmv[m] & bit)) { g_w50_lkn[5]++; continue; }   /* not VALID: every use copies it anyway */
                    if (!nsh_rd_ok(pp, 4096)) { g_w50_rmv[m] &= (u16)~bit; continue; }
                    g_w50_lcu[nu].off = g_nm_so[m] + (pp & (NM_SPAN - 1)); g_w50_lcu[nu].src = pp; nu++;
                    if (g_w50_rmvy && g_w50_rmph) g_w50_rmph[(u32)m * 16 + (u32)((pp >> 12) & 15)] = (u32)(c5_hash((const u8 *)pp, 4096) | 1); } } } }
    c5_unlock();
    if (!nu) return;
    g_w50_lkn[4]++; g_w50_lkn[3] += nu;
    nr_room_wait(64); { UdrBarrier b_ = {UDR_BARRIER_ALL, 0}; nr_emit(UDR_OP_BARRIER, &b_, sizeof b_, 0, 0); }   /* the span pages may still be read by earlier submissions' draws */
    for (u32 q = 0; q < nu; q++) { nr_room_wait(4096 + 64);
        UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = g_w50_lcu[q].off; bw.bytes = 4096;
        bw.pad = nm_gsh_up(bw.offset, (const u8 *)g_w50_lcu[q].src, 4096, 4096);
        nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, (const void *)g_w50_lcu[q].src, 4096); g_w50_lkn[7] += 4096; }
}
/* REGRESSION GUARD HD: Hannah see-through hair. Cause: depth forward of the hair merge refused by a missing type check. Fixed: n420 (0x87b). Check beth_cut before changing this (guards.py). */
/* REGRESSION GUARD UI2: menu background drops for a frame. Cause: pipeline published before its create info. Fixed: n220. Check menu_sam before changing this (guards.py). */
static void c5_execute_b(u64 disp) {
    c5_lock(); u32 n = g_c5_nord; c5_unlock();
    if (g_nm_splim && n > g_nm_splim) n = g_nm_splim;   /* n614: a split segment */
    int part = (int)g_w50_px_part;
    if (g_w50_px.act && g_w50_px.k > n) { g_w50_px.act = 0; g_w50_pxn[3]++; }   /* (the order list was reset: nothing carried over). n216: no epoch test - the flip steps g_c5_ep before its execution and a non-flip submit's execution does not; every FULL execution ends the carried state (act = 0 at its frame end), a window reset clears it (ngf_s3.c) */
    u32 k0 = g_w50_px.act ? g_w50_px.k : 0;
    if (part && k0 >= n) return;
    w50_lc_exec(k0, n);   /* n226 LATECAP (dev, OFF): late copies of written mirror pages, before the barrier below */
    w7_lc_exec(k0, n);   /* audit w7 LATECHK (dev, OFF): record-time copies whose game memory changed after the draw call */
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }   /* the ring's copies before every draw */
    nm_exec_orph();   /* w60_193 */
    /* pipelines: registered by the backend thread before it executes this IR (the queue is read after the IR buffer swap) */
    for (u32 k = k0; k < n; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1]; u32 q = X->pipe;
        if (X->kind >= 3 || X->irp || g_c5_pid[q]) continue;
        u32 id = c5_new_id(); u32 m = __atomic_load_n(&g_c5_nreg, __ATOMIC_RELAXED);
        if (!id || m >= (g_ngf_p1cr ? (u32)C5_REG_NP : (u32)C5_REG_N)) { g_c5_pid[q] = ~0u; c5_cnt(C5R_REGF, 1); continue; }   /* P1c-R R16 */
        g_c5_reg[m].id = id; g_c5_reg[m].pipe = g_nsh_pipe[q].pipe; g_c5_reg[m].pc = g_nsh_pipe[q].xpc; __atomic_store_n(&g_c5_nreg, m + 1, __ATOMIC_RELEASE);
        g_c5_pid[q] = id; c5_cnt(C5R_REGN, 1); }
    u32 pzw = 0;   /* w47 S7: a record of the open pass may have written depth / stencil */
    u64 w9mw = ~0ull;   /* audit w9 WAITBAR: the pass (C5R_PASS count) in which a draw with storage bindings executed since the last ordering point */
    u32 open = 0, lastcol = 0, nds = 0, npd = 0, nck = 0; UdrBeginPass cur; h_memset(&cur, 0, sizeof cur);
    if (g_w50_px.act) { lastcol = g_w50_px.lastcol; nds = g_w50_px.nds; nck = g_w50_px.nck; }   /* n215 PROGEXEC: the frame's counters carried over (no pass is ever open between calls) */
    int w50tr = g_c5_trb && g_w50_trd < 2 && g_ngf_flips >= g_c5_trf; if (w50tr) { g_w50_trd++; w50_tr_ids(); }
    u32 nso = g_c5_fin && g_ngf_c5_solo && g_c5_bsn ? c5_solo_pick(n) : 0;
    u64 rbq[(sizeof(UdrBindResources) + C5_LB * sizeof(UdrBinding)) / 8 + 1]; u8 *rb = (u8 *)rbq;
    u32 w50ei = 0, w50ef = 0;   /* w50 EARLYLBL: next split point of this execution */
    if (g_w50_px.act) { w50ei = g_w50_px.w50ei; w50ef = g_w50_px.w50ef; }
    u32 w50lo[W50_EL_N], w50ls[W50_EL_N], w50ln = 0, w50fw = ~0u; if (g_w50_el) { w50_el_lk(); w50ln = g_w50_eln < W50_EL_N ? g_w50_eln : W50_EL_N; for (u32 i = 0; i < w50ln; i++) { w50lo[i] = g_w50_elo[i]; w50ls[i] = g_w50_els[i]; } w50fw = g_w50_elfw; w50_el_ulk(); }   /* n182: a consistent snapshot (later notes belong to later records) */
    for (u32 k = k0; k < n; k++) {
        const NgfX *X = &g_c5_x[g_c5_ord[k] - 1];
        while (g_w50_el && w50ei < w50ln && k >= w50lo[w50ei]) {   /* w50 EARLYLBL HOOK (dev, OFF) */
            u32 ser = w50ls[w50ei], lim = w50lo[w50ei]; while (w50ei + 1 < w50ln && w50lo[w50ei + 1] <= k) { w50ei++; ser = w50ls[w50ei]; }   /* points at the same record: one split, the last serial */
            if (part && lim + 16 >= n) break;   /* n215 PROGEXEC: the frame's end is not known yet - decided by a later call */
            w50ei++;
            if (lim + 16 >= n) { g_w50_eln_[3]++; continue; }   /* at the end of the frame: nothing to gain */
            if (g_w50_el == 1 && w50fw < lim) { g_w50_eln_[2]++; continue; }   /* level 1: a record before the split wrote game memory (written back with the frame) */
            if (open) { c5_emit_rec(UDR_OP_END_PASS, 0, 0); c5_twin_back_w(cur.depth.image, pzw); c5_pass_rb(&cur, npd); open = 0; npd = 0; }
            { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
            u32 et = ++g_w50_etag & 0x7FFFFFFFu; int wbok = 1;
            if (g_ngf_el_rtrb) w46_rtrb_split(et);   /* n234 ELRTRB (audit w5 F1, --ngf-early-label-rtrb): the read-backs of the passes before this split are stored before its early labels */
            if (g_w50_el == 3 && w50fw < lim) { wbok = nm_wb_emit_early(k, et); g_w50_eln_[wbok ? 6 : 7]++; { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); } }   /* level 3: this segment's write-back, at the split */
            UdrMarker m = {et | 0x80000000u}; c5_emit_rec(UDR_OP_MARKER, &m, sizeof m);
            if (!wbok) continue;   /* a piece did not fit the host ring now: these labels complete with the frame (as without the option) */
            s4_mark_early(et, ser); g_w50_eln_[1]++; if (!w50ef) { w50ef = 1; g_w50_eln_[4]++; } }
        nm_exec_x(X, (int)open, &cur);   /* w60_193: consolidation copies before the record (pass split around them) */
        if (g_ngf_c5_probeps && X->ps == g_ngf_c5_probeps && X->kind <= 2 && g_c5_ep >= g_w50_probe_from) { static volatile u32 s_sk; if (s_sk++ < 120) { char t_[20];   /* w50 PSPROBE-EXEC (dev): the probed PS's records at execution - executed or why not */
                u32 pid_ = X->irp ? X->pipe : g_c5_pid[X->pipe]; say("  w50 PSPROBE-EXEC flip "); say_dec((i64)g_c5_fl); say(" #"); say_dec(k); say(" ep "); say_dec(X->ep); say(" fep "); say_dec((i64)g_c5_fep);
                say(X->nmd ? " DROPPED-at-submission" : (u64)X->ep < g_c5_fep ? " STALE" : " ok"); say(" pipe "); say_dec(pid_ == ~0u ? -1 : (i64)pid_); say(" ncol "); say_dec(X->ncol); say(" col0 0x"); nsh_hex16(t_, X->col[0]); say(t_ + 8); say("\n"); } }
        if (X->nmd) continue;   /* w60_194: dropped at submission (counted there) */
        if (X->nmd && g_w50_rk && X->kind <= 2) g_w50_fsk++;   /* w50 SHOT detector (dev) */
        if ((u64)X->ep < g_c5_fep) { c5_cnt(C5R_STALE, 1); if (g_w50_rk) g_w50_fsk++; continue; }
        if (g_n269_ce >= 2) { u64 o_ = __atomic_load_n(&g_n273_minep, __ATOMIC_RELAXED); while ((u64)X->ep < o_ && !__atomic_compare_exchange_n(&g_n273_minep, &o_, (u64)X->ep, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {} }   /* n273 L2SAFE: oldest epoch executed since the last ring advance */   /* w60_127: its ring copies were recycled */
        if (g_c5_balt && (X->kind <= 2 || X->kind == 4)) c5_lwx_apply(X);   /* w60_168 */
        if (w50tr) w50_tr_rec(X, k);   /* w50 TRACE (dev) */
        if (g_n324_nw) { u32 nw_ = g_n324_nw; if (nw_ > 8) nw_ = 8; for (u32 q_ = 0; q_ < nw_; q_++) { N324W *wt = &g_n324_w[q_]; int wi_ = (X->ep == wt->f0 + 3 || X->ep == wt->f0 + 4) ? 0 : X->ep <= wt->f0 + 4 ? -1 : X->ep == 3000 ? 1 : X->ep == 6000 ? 2 : X->ep == 8700 ? 3 : -1; if (wi_ < 0 || wt->wn[wi_] >= (wi_ ? 60u : 70u)) continue; int hit = 0;   /* n324 ORDER; n325: three more one-flip windows */
                if (X->kind == 4) { for (u32 j_ = 0; j_ < X->nb && !hit; j_++) { u32 i_ = X->b0 + j_; const UdrBinding *b_ = &g_c5_b[i_]; if (b_->type == UDR_BIND_STORAGE_BUFFER || b_->type == UDR_BIND_UNIFORM_BUFFER) { u64 a_ = g_nm_ba && g_nm_ba[i_] ? g_nm_ba[i_] : g_c5_bsrc[i_]; if (a_ == wt->base || (wt->lo && a_ == wt->lo)) hit = 1; } else if ((b_->type == UDR_BIND_SAMPLED_IMAGE || b_->type == UDR_BIND_COMBINED || b_->type == UDR_BIND_STORAGE_IMAGE) && b_->id == wt->img) hit = 2; } }
                else if (X->kind <= 2) { for (u32 c_ = 0; c_ < X->ncol && c_ < 8; c_++) if (X->col[c_] == wt->img) hit = 3; for (u32 j_ = 0; j_ < X->nb && !hit; j_++) { const UdrBinding *b_ = &g_c5_b[X->b0 + j_]; if ((b_->type == UDR_BIND_SAMPLED_IMAGE || b_->type == UDR_BIND_COMBINED) && b_->id == wt->img) hit = 4; } }
                if (hit) { wt->n++; wt->wn[wi_]++; say("  n324 ORDER memory "); say_hex(wt->base); say(" flip "); say_dec((i64)X->ep); say(" #"); say_dec(k); say(hit == 1 ? " DISPATCH binds this memory as a buffer, code " : hit == 2 ? " DISPATCH binds the image, code " : hit == 3 ? " DRAW into the image, ps " : " DRAW samples the image, ps "); say_hex(X->kind == 4 ? X->n324_cs : X->ps);
                    if (hit == 3) { say(" kind "); say_dec(X->kind); say(" count "); say_dec(X->count); } say("\n"); } } }
        if (X->kind <= 2 && X->ps == 0x100000b100ull) { u64 f_ = g_n321_f0; static u32 s_uo; if (f_ && X->ep >= f_ + 6 && X->ep < f_ + 60 && s_uo < 700) { s_uo++; u32 rd_ = 0;   /* n325 UIORD (diagnostic): the interface's copy draws (scratch target -> layer / card) of the 54 flips after a choice appears, with the chunk they were submitted in */
                for (u32 j_ = 0; j_ < X->nb && !rd_; j_++) { const UdrBinding *b_ = &g_c5_b[X->b0 + j_]; if (b_->type == UDR_BIND_SAMPLED_IMAGE || b_->type == UDR_BIND_COMBINED) rd_ = b_->id; }
                say("  n325 UIORD flip "); say_dec((i64)X->ep); say(" #"); say_dec(k); say(" copy into image "); say_dec(X->ncol ? X->col[0] : 0); say(" pass "); say_dec(X->pw); say("x"); say_dec(X->ph); say(" reads image "); say_dec(rd_); { u32 aw_ = 0, ah_ = 0; u64 ab_ = 0; if (rd_ && n326_alias_dim(rd_, &aw_, &ah_, &ab_)) { say(" ("); say_dec(aw_); say("x"); say_dec(ah_); say(" at "); say_hex(ab_); say(")"); } }
                say(" chunk "); say_hex(X->n325_ck); say(" submit "); say_dec(X->n325_sk >> 8); say("."); say_dec(X->n325_sk & 255); say(" list# "); say_dec(X->n325_li); say("\n"); } }
        int n317ui = X->kind <= 2 && ((X->ps >> 36) == 1 || (X->pw == 512 && X->ph == 512)) && n321_win(X->ep, 4);   /* n318d UILOG, n321: the window follows the first card draw */
        if (X->kind >= 3 && n321_win(X->ep, 2)) { static u32 s_cs; if (s_cs++ < 600) { say("  n320 REC flip "); say_dec((i64)X->ep); say(" #"); say_dec(k); say(" kind "); say_dec(X->kind); say(" count "); say_dec(X->count); say(" dep "); say_dec(X->dep); say(" pass "); say_dec(X->pw); say("x"); say_dec(X->ph);   /* n320 UILOG2: the non-draw records of the two flips (depth / stencil clears, dispatches with the memory their storage images name, fills, sync points) */
                if (X->kind == 4 && g_c5_bbase) for (u32 j_ = 0; j_ < X->nb; j_++) { const UdrBinding *b_ = &g_c5_b[X->b0 + j_]; if (b_->type != UDR_BIND_STORAGE_IMAGE || !g_c5_bbase[X->b0 + j_]) continue; say(" | simg "); say_dec(b_->id); say(" at "); say_hex(g_c5_bbase[X->b0 + j_]); }
                say("\n"); } }
        if (!n317ui && X->kind <= 2 && n321_win(X->ep, 4)) { for (u32 j_ = 0; j_ < X->nb && !n317ui; j_++) { const UdrBinding *b_ = &g_c5_b[X->b0 + j_]; if (b_->type != UDR_BIND_SAMPLED_IMAGE && b_->type != UDR_BIND_COMBINED) continue;   /* n320 UILOG2: the scene draw that shows a dialogue card (samples 0x237600000 / 0x237800000) */
                u64 sf_ = 0, mm_ = 0, tb_ = 0; u32 v_[8]; h_memset(v_, 0, sizeof v_); if (ngf_res_img_info(b_->id, &sf_, &mm_, &tb_, v_) && (mm_ == 0x237600000ull || mm_ == 0x237800000ull || n321_is_card(mm_))) n317ui = 2; } }   /* n318d UILOG (diagnostic build only): every Scaleform (UI) draw of flips 8600-8603 with its blend / stencil / mask state */
        if ((g_ngf_c5_probeps && X->ps == g_ngf_c5_probeps && X->kind <= 2) || n317ui) { static u32 s_pd; if (s_pd++ < (n317ui ? 1200u : 30u)) { char t[20];   /* w50 PSPROBE-DRAW (dev): the probed PS's draws at execution */
            if (n317ui) { say("  n317 UI flip "); say_dec((i64)X->ep); say(" ps 0x"); nsh_hex16(t, X->ps); say(t + 6); say(" stref "); say_dec(X->dyn.st_ref); say(" stop "); say_dec(X->dyn.st_opval);
                if (X->ncol) { u64 sf_ = 0, mm_ = 0, tb_ = 0; u32 v_[8]; h_memset(v_, 0, sizeof v_); int in_ = ngf_res_img_info(X->col[0], &sf_, &mm_, &tb_, v_); say(" RT0 id "); say_dec(X->col[0]); if (in_) { say(" mem "); say_hex(mm_); say(" fam "); say_dec(v_[0]); say(" "); say_dec(v_[4]); say("x"); say_dec(v_[5]); say(" fmt "); say_dec(v_[6]); } else say(" (not a registry image)"); }
                for (u32 j_ = 0; j_ < X->nb; j_++) { const UdrBinding *b_ = &g_c5_b[X->b0 + j_]; if (b_->type != UDR_BIND_SAMPLED_IMAGE && b_->type != UDR_BIND_COMBINED) continue; u64 sf_ = 0, mm_ = 0, tb_ = 0; u32 v_[8]; h_memset(v_, 0, sizeof v_); int in_ = ngf_res_img_info(b_->id, &sf_, &mm_, &tb_, v_);
                    say(" | tex"); say_dec(j_); say(" id "); say_dec(b_->id); if (in_) { say(" mem "); say_hex(mm_); say(" fam "); say_dec(v_[0]); say(" "); say_dec(v_[4]); say("x"); say_dec(v_[5]); say(" fmt "); say_dec(v_[6]); say(" lv "); say_dec(v_[1]); say("+"); say_dec(v_[2]); } else say(" (not a registry image)"); }
                for (u32 j_ = 0; j_ < X->nb; j_++) { u32 i_ = X->b0 + j_; const UdrBinding *b_ = &g_c5_b[i_]; if (b_->type != UDR_BIND_UNIFORM_BUFFER && b_->type != UDR_BIND_STORAGE_BUFFER) continue;   /* n320 UILOG2: the buffer bindings' game bytes (shader constants, vertex data): first 40 words */
                    u64 a_ = g_nm_ba && g_nm_ba[i_] ? g_nm_ba[i_] : g_c5_bsrc[i_], n_ = g_nm_ba && g_nm_ba[i_] ? (g_nm_bl[i_] & 0x7FFFFFFFu) : g_c5_bsrn[i_]; if (!a_ || !n_ || n_ == 0xFFFFFFFFu || !mem_ok(a_, n_ < 160 ? n_ : 160)) continue;
                    say(" | buf"); say_dec(j_); say(" b"); say_dec(b_->binding); say(b_->type == UDR_BIND_UNIFORM_BUFFER ? " U " : " S "); say_hex(a_); say(" n "); say_dec((i64)n_); say(" w"); { const u32 *w_ = (const u32 *)a_; u32 nw_ = (u32)(n_ / 4); if (nw_ > 40) nw_ = 40; for (u32 q_ = 0; q_ < nw_; q_++) { nsh_hex16(t, w_[q_]); say(" "); say(t + 8); } } }
                say(n317ui == 2 ? " | CARD-READER |" : " |"); }
            u32 pid = X->irp ? X->pipe : g_c5_pid[X->pipe]; const NshPipe *pp = (!X->irp && X->pipe < NSH_PIPE_N) ? &g_nsh_pipe[X->pipe] : 0;
            say("  w50 PSPROBE-DRAW #"); say_dec(k); say(" kind "); say_dec(X->kind); say(" count "); say_dec(X->count); say(" inst "); say_dec(X->ninst); say(" vs 0x"); nsh_hex16(t, X->vs); say(t + 6);
            say(" pipe "); say_dec(pid); { const UdrPipelineCreate *pcx = pp ? (pp->xpc ? pp->xpc : pp->pc) : 0; if (pcx) { say(" topo "); say_dec(pcx->topology); say(" cull "); say_dec(pcx->cull); say(" ccw "); say_dec(pcx->front_ccw);
                say(" ztest "); say_dec(pcx->depth_test); say(" zwrite "); say_dec(pcx->depth_write); say(" zcmp "); say_dec(pcx->depth_compare); say(" bias/bounds "); say_dec(pcx->depth_bias);
                say(" stencil "); say_dec(pcx->stencil_test); if (pcx->stencil_test) { const UdrStencilFace *sf_ = &pcx->stencil_front; say(" (cmp "); say_dec(sf_->compare); say(" fail/zfail/pass "); say_dec(sf_->fail); say("/"); say_dec(sf_->depth_fail); say("/"); say_dec(sf_->pass); say(" rm "); say_dec(sf_->read_mask); say(" wm "); say_dec(sf_->write_mask); say(")"); } say(" ncolor "); say_dec(pcx->ncolor); for (u32 ci_ = 0; ci_ < pcx->ncolor && ci_ < 8; ci_++) { const UdrBlend *bl_ = &pcx->blend[ci_]; say(" [c"); say_dec(ci_); say(" fmt "); say_dec(pcx->color_format[ci_]); say(" wm 0x"); { char h_[20]; nsh_hex16(h_, bl_->write_mask); say(h_ + 15); } if (bl_->enable) { say(" blend "); say_dec(bl_->src_color); say("/"); say_dec(bl_->dst_color); say("/"); say_dec(bl_->op_color); say(" a "); say_dec(bl_->src_alpha); say("/"); say_dec(bl_->dst_alpha); say("/"); say_dec(bl_->op_alpha); } say("]"); }   /* n184: per-target write mask / blend */ say(" zfmt "); say_dec(pcx->depth_format); say(" clamp "); say_dec(pcx->depth_clamp); }
              say(" dbx "); say_dec(X->dbx); say(" db "); say_dec((i64)(X->dbn * 1000)); say(".."); say_dec((i64)(X->dbm * 1000)); }
            say(" vp "); say_dec((i64)X->vp.x); say(","); say_dec((i64)X->vp.y); say(" "); say_dec((i64)X->vp.w); say("x"); say_dec((i64)X->vp.h); say(" z "); say_dec((i64)(X->vp.min_depth * 1000)); say(".."); say_dec((i64)(X->vp.max_depth * 1000));
            say(" sc "); say_dec(X->sc.x); say(","); say_dec(X->sc.y); say(" "); say_dec(X->sc.w); say("x"); say_dec(X->sc.h); say(" pass "); say_dec(X->pw); say("x"); say_dec(X->ph); say(" ncol "); say_dec(X->ncol); say(" dep 0x"); nsh_hex16(t, X->dep); say(t + 8); say(" | push"); for (u32 q = 0; q < 32; q++) { say(q == 16 ? " / " : " "); nsh_hex16(t, X->push[q]); say(t + 8); } say(" | ioff "); say_dec((i64)X->ioff); say(" idx32 "); say_dec((i64)X->idx32); say("\n"); } }
        if (g_w47_tln && w47_tl_hit(X)) {   /* w47 TWINLAZY (OFF: the list is empty): the owed copy-back before its first user */
            if (open && npd >= 20) w50_split(1, X, &cur, npd);   /* w50 SPLIT (dev, with PLUM) */
            if (open) { c5_emit_rec(UDR_OP_END_PASS, 0, 0); c5_twin_back_w(cur.depth.image, pzw); c5_pass_rb(&cur, npd); open = 0; npd = 0; }
            w47_tl_flush(X); }
        if (g_w13_daf == 1 && g_w13_ne && X->kind <= 4) { u32 um_ = w13_used(X);   /* audit w13 HAIRDEPTH (ON): the twin is used while its storage alias is newer -> alias -> twin first */
            if (um_) { if (open) { c5_emit_rec(UDR_OP_END_PASS, 0, 0); c5_twin_back_w(cur.depth.image, pzw); c5_pass_rb(&cur, npd); open = 0; npd = 0; }
                if (dt_on()) for (u32 i_ = 0; i_ < g_w13_ne; i_++) if ((um_ >> i_ & 1) && g_w13_e[i_].tw >= 1280) dt_say(" F ", X, g_w13_e[i_].dep);
                w13_fwd(um_); } }
        if (g_r3_vf && r3_ck_post(k)) {   /* n492: a draw before this record wrote sampled bytes: copied out before anything else runs */
            if (open) { c5_emit_rec(UDR_OP_END_PASS, 0, 0); c5_twin_back_w(cur.depth.image, pzw); c5_pass_rb(&cur, npd); open = 0; npd = 0; }
            { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); } r3_ck_emit_post(k); }
        if (dt_on()) dt_read(X);
        if (g_r3_vf && r3_ck_due(k)) {   /* n492: the store's GPU-side check: what this record is about to read is copied out here, directly before it (outside a pass) */
            if (open) { c5_emit_rec(UDR_OP_END_PASS, 0, 0); c5_twin_back_w(cur.depth.image, pzw); c5_pass_rb(&cur, npd); open = 0; npd = 0; }
            { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); } r3_ck_emit(k, 0); }
        if (g_ngf_w9wd && X->kind != 6 && X->kind != 5) w9_wd_exec(X);   /* audit w9 WDCHK (dev, OFF; count only) */
        if (X->kind == 6) {   /* audit w9 WAITBAR (--ngf-wait-barrier, dev, OFF): the game's ordering point between the draws before and after it */
            g_w9_wb[1]++;
            if (!open) g_w9_wb[4]++;   /* every pass end below is followed by a full barrier: already ordered */
            else if (w9mw == g_c5_n[C5R_PASS]) { g_w9_wb[2]++;
                if (g_ngf_w9wb >= 2) { c5_emit_rec(UDR_OP_END_PASS, 0, 0); c5_twin_back_w(cur.depth.image, pzw); c5_pass_rb(&cur, npd); open = 0; npd = 0;
                    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); } } }   /* the next draw opens a new pass (LOAD) */
            else g_w9_wb[3]++;
            w9mw = ~0ull;
            continue; }
        if (X->kind == 5) {   /* w60_163: counter fill, outside any pass, in submission order */
            if (open && npd >= 20) w50_split(2, X, &cur, npd);   /* w50 SPLIT (dev, with PLUM) */
            if (open) { c5_emit_rec(UDR_OP_END_PASS, 0, 0); c5_twin_back_w(cur.depth.image, pzw); c5_pass_rb(&cur, npd); open = 0; npd = 0; }
            { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
            if (g_c5_ctr && X->ibytes) { UdrBufferFill bf; h_memset(&bf, 0, sizeof bf); bf.buffer = g_c5_ctr; bf.value = X->count; bf.offset = X->ioff; bf.bytes = X->ibytes; c5_emit_rec(UDR_OP_BUFFER_FILL, &bf, sizeof bf); c5_cnt(C5R_CFEXEC, 1); }
            { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
            continue; }
        if (X->kind == 4) {   /* C5 compute: outside any pass, full barriers before and after (narrowed later) */
            if (open && npd >= 20) w50_split(3, X, &cur, npd);   /* w50 SPLIT (dev, with PLUM) */
            if (open) { c5_emit_rec(UDR_OP_END_PASS, 0, 0); c5_twin_back_w(cur.depth.image, pzw); c5_pass_rb(&cur, npd); open = 0; npd = 0; }
            if (g_ngf_c5_chunk && ++nck >= g_ngf_c5_chunk) { c5_emit_rec(UDR_OP_FLUSH, 0, 0); g_w50_nck++; nck = 0; nds = 1; }   /* w50 CHUNK */
            if (++nds > 3500) { c5_emit_rec(UDR_OP_FLUSH, 0, 0); c5_cnt(C5R_FLUSH, 1); nds = 1; }
            { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
            u32 w13sk = g_w13_daf ? w13_disp_pre(X) : 0;   /* audit w13 HAIRDEPTH: seeds in execution order; TWINSYNC seeds it replaces */
            if (X->nsd) { for (u32 i = 0; i < X->nsd && i < 2; i++) { if (w13sk >> i & 1) continue; if (X->sdt >> i & 1) {   /* w46_mc5 TWINSYNC: depth twin -> staging buffer -> R32F / R16 alias (depth and colour images cannot use an image copy) */
                    if (!g_c5_stage) continue; UdrImageToBuffer tb; h_memset(&tb, 0, sizeof tb); tb.image = X->sds[i]; tb.buffer = g_c5_stage; tb.w = X->sdw[i]; tb.h = X->sdh[i]; tb.row_texels = X->sdw[i];
                    c5_emit_rec(UDR_OP_IMAGE_TO_BUFFER, &tb, sizeof tb); { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
                    tb.image = X->sdd[i]; c5_emit_rec(UDR_OP_BUFFER_TO_IMAGE, &tb, sizeof tb); g_w46_tsy_n[1]++; continue; }
                    UdrImageCopy cp; h_memset(&cp, 0, sizeof cp); cp.src = X->sds[i]; cp.dst = X->sdd[i]; cp.w = X->sdw[i]; cp.h = X->sdh[i];   /* w60_161 */
                    c5_emit_rec(UDR_OP_IMAGE_COPY, &cp, sizeof cp); c5_cnt(C5R_SEEDX, 1); }
                UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
            int cso = -1; u32 csid = 0, csmip = 0; for (u32 i = 0; i < nso; i++) if (g_c5_so_k[i] == k) cso = (int)i;   /* w60_145: dispatch solo - storage image 0 before / after */
            if (cso >= 0) { for (u32 j = 0; j < X->nb; j++) if (g_c5_b[X->b0 + j].type == UDR_BIND_STORAGE_IMAGE && g_c5_b[X->b0 + j].id) { csid = g_c5_b[X->b0 + j].id; csmip = g_c5_b[X->b0 + j].base_mip; break; }
                c5_solo_dump((u32)cso, k, X, X->pipe); say("    dispatch groups "); say_dec((i64)X->gxyz[0]); say("x"); say_dec((i64)X->gxyz[1]); say("x"); say_dec((i64)X->gxyz[2]); say("\n");
                if (csid) { UdrReadback r = {csid, csmip, 0, C5_TAG_SOLO + 2 * (u32)cso}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); } }
            { UdrBindPipeline bp = {X->pipe}; c5_emit_rec(UDR_OP_BIND_PIPELINE, &bp, sizeof bp); }
            if (X->nb) { UdrBindResources *h = (UdrBindResources *)rb; h->count = X->nb; h->pad = 0; mem_copy(rb + sizeof *h, &g_c5_b[X->b0], (u64)X->nb * sizeof(UdrBinding));
                c5_emit_rec(UDR_OP_BIND_RESOURCES, rb, (u32)(sizeof *h + X->nb * sizeof(UdrBinding))); }
            { struct { UdrPushConstants h; u32 d[32]; } pcn; pcn.h.offset = 0; pcn.h.bytes = 128; mem_copy(pcn.d, X->push, 128); c5_emit_rec(UDR_OP_PUSH_CONSTANTS, &pcn, sizeof pcn); }
            { UdrDispatch dd = {X->gxyz[0], X->gxyz[1], X->gxyz[2]}; c5_emit_rec(UDR_OP_DISPATCH, &dd, sizeof dd); } if (g_c5_balt) c5_lwx_note(X); if (g_w13_daf) w13_disp_post(X);   /* audit w13 HAIRDEPTH */
            { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
            if (g_r3_vf) r3_ck_emit(k, 1);   /* n492: what this dispatch wrote (after its barrier) */
            if (X->bf) c5_bfw_emit(X->bf - 1);   /* w46_m9_28 (--ngf-c5-buf-fwd, dev, OFF) */
            if (X->xf_img) { UdrImageClear ic; h_memset(&ic, 0, sizeof ic); ic.image = X->xf_img; for (u32 i = 0; i < 4; i++) ic.color[i] = X->xf_col[i]; c5_emit_rec(UDR_OP_IMAGE_CLEAR, &ic, sizeof ic); if (X->xf_base) __atomic_add_fetch(&g_n322_c[8], 1, __ATOMIC_RELAXED); }   /* w46_m9_20 proof / n322: the registered image */
            if (X->xf_base) { u32 lw = c5_xlw_get(X->xf_base), aw = 0, ah = 0, af = 0;   /* n322: the image that wrote this memory last, when it is an alias (another image than the registered one) */
                if (lw && lw != X->xf_img && n319_alias_info(lw, X->xf_base, &aw, &ah, &af) == 2 && (X->xf_zero || af == X->xf_fmt)) { UdrImageClear ic; h_memset(&ic, 0, sizeof ic); ic.image = lw; for (u32 i = 0; i < 4; i++) ic.color[i] = X->xf_col[i]; c5_emit_rec(UDR_OP_IMAGE_CLEAR, &ic, sizeof ic); __atomic_add_fetch(&g_n322_c[9], 1, __ATOMIC_RELAXED); }
                for (u32 q_ = 0; q_ < X->xf_mn && q_ < 3; q_++) { UdrImageClear ic; h_memset(&ic, 0, sizeof ic); ic.image = X->xf_mi[q_]; c5_emit_rec(UDR_OP_IMAGE_CLEAR, &ic, sizeof ic); __atomic_add_fetch(&g_n326_c[4], 1, __ATOMIC_RELAXED);   /* n326 COVERED IMAGES (zero fills only) */
                    u32 lw2 = c5_xlw_get(X->xf_mb[q_]), aw2 = 0, ah2 = 0, af2 = 0; if (lw2 && lw2 != X->xf_mi[q_] && n319_alias_info(lw2, X->xf_mb[q_], &aw2, &ah2, &af2) == 2) { ic.image = lw2; c5_emit_rec(UDR_OP_IMAGE_CLEAR, &ic, sizeof ic); __atomic_add_fetch(&g_n326_c[5], 1, __ATOMIC_RELAXED); } }
                { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); } }
            if (cso >= 0 && csid) { UdrReadback r = {csid, csmip, 0, C5_TAG_SOLO + 2 * (u32)cso + 1}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); }
            for (u32 j = 0; g_c5_fin && j < X->nb && g_c5_prb < C5_PRB_N; j++) { const UdrBinding *b = &g_c5_b[X->b0 + j]; if (b->type != UDR_BIND_STORAGE_IMAGE) continue;   /* w60_123 timeline: what the dispatch wrote */
                g_c5_prb_id[g_c5_prb] = b->id; g_c5_prb_n[g_c5_prb] = 0x80000000u | (k + 1); UdrReadback r = {b->id, b->base_mip, 0, C5_TAG_PASS + g_c5_prb}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); g_c5_prb++; break; }
            c5_cnt(C5R_CSEXEC, 1);
            if (X->dg) { g_c5_dg[X->dg - 1].pass = (u32)g_c5_n[C5R_PASS]; g_c5_dg[X->dg - 1].order = k + 1; }
            continue; }
        u32 pid = X->kind == 3 ? 0 : X->irp ? X->pipe : g_c5_pid[X->pipe];
        if (X->kind != 3 && (pid == ~0u || !pid)) { if (g_ngf_p1cr) c5_cnt(C5R_P1REGSKIP, 1); if (g_w50_rk) g_w50_fsk++; continue; }   /* P1c-R R16 */
        if (g_w50_rk && X->kind <= 2 && (X->ps >> 36) == 1) g_w50_fui++;   /* w50 SHOT: UI (Scaleform) draws executed */
        if (g_w50_rk && !g_w50_uipre_done && g_w50_disp_id && X->kind <= 2 && (X->ps >> 36) == 1 && X->ncol && X->col[0] == g_w50_disp_id) {   /* w50 SHOT ui-pixels (dev): the display before the UI */
            g_w50_uipre_done = 1; if (open) { c5_emit_rec(UDR_OP_END_PASS, 0, 0); c5_twin_back_w(cur.depth.image, pzw); c5_pass_rb(&cur, npd); open = 0; npd = 0; }
            { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); } UdrReadback r = {X->col[0], 0, 0, W50_UIPRE_TAG + ((u32)g_c5_fl & 63)}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); }
        int same = open && cur.ncolor == X->ncol && cur.depth.image == X->dep && cur.width == X->pw && cur.height == X->ph;
        for (u32 i = 0; same && i < X->ncol; i++) if (cur.color[i].image != X->col[i]) same = 0;
        if (same && X->twf) g_w13_tw[3]++;   /* audit w13: a record-order twin forward on a record that continues the open pass is never made */
        if (!same) {
            if (open && npd >= 20) w50_split(4, X, &cur, npd);   /* w50 SPLIT (dev, with PLUM) */
            if (open) { c5_emit_rec(UDR_OP_END_PASS, 0, 0); c5_twin_back_w(cur.depth.image, pzw); c5_pass_rb(&cur, npd); UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
            if (g_ngf_c5_chunk && nck >= g_ngf_c5_chunk) { c5_emit_rec(UDR_OP_FLUSH, 0, 0); g_w50_nck++; nck = 0; nds = 1; }   /* w50 CHUNK (dev, OFF): no pass open here */
            npd = 0; pzw = 0;
            h_memset(&cur, 0, sizeof cur); cur.width = X->pw; cur.height = X->ph; cur.ncolor = X->ncol;
            for (u32 i = 0; i < X->ncol; i++) { cur.color[i].image = X->col[i]; cur.color[i].load = UDR_LOAD_LOAD; cur.color[i].store = UDR_STORE_STORE; }
            cur.depth.image = X->dep; cur.depth.load = cur.depth.stencil_load = UDR_LOAD_LOAD; cur.depth.store = cur.depth.stencil_store = UDR_STORE_STORE; g_dfb_wpass = 0; g_dfb_pass++;   /* w50 DFBK: a new pass (the pass change emits a full barrier) */
            if (X->twf && g_w13_daf == 1 && w13_tracked(X->twf, X->dep)) g_w13_n[6]++;   /* audit w13 HAIRDEPTH (ON): this pair is kept in step in execution order (above); the record-order forward would copy a stale alias */
            else if (X->twf) { int mz_ = w13_tww(X->dep) >= 1280; if (w50_twf_ok(X)) { c5_twin_fwd(X->twf, X->dep); g_w50_twfx_n[0]++; if (mz_) g_w13_tw[1]++; } else { g_w50_twfx_n[1]++; if (mz_) g_w13_tw[2]++; } }   /* w60_208; w50 TWFX: only when the source is still the last writer in execution order */
            if (g_ngf_c5_rtfwd && g_c5_balt && X->kind <= 2) w50_rtfwd(X);   /* w50 RTFWD (dev, OFF) */
            if (dt_on() && dt_dep(X->dep)) dt_say(X->kind == 3 ? " P-clear " : X->nzw ? " P-ro " : " P-zw ", X, X->dep);
            c5_emit_rec(UDR_OP_BEGIN_PASS, &cur, sizeof cur); open = 1; c5_cnt(C5R_PASS, 1);
            if (X->ncol && X->col[0]) lastcol = X->col[0];
        }
        if (X->kind == 3) {   /* explicit depth / stencil clear over the scissor */
            UdrClearAttachments ca; h_memset(&ca, 0, sizeof ca); ca.aspects = ((X->count & NGF_DOP_DCLEAR) ? 1u : 0u) | ((X->count & NGF_DOP_SCLEAR) ? 2u : 0u);
            ca.depth = X->dyn.blend_const[0]; ca.stencil = X->dyn.st_ref;
            if (g_w13_daf) { w13_miss(X); if (X->count & NGF_DOP_DCLEAR) w13_dwrite(X->dep); }   /* audit w13 HAIRDEPTH */
            if (c5_clr_rect(X, &ca)) c5_emit_rec(UDR_OP_CLEAR_ATTACHMENTS, &ca, sizeof ca); c5_cnt(C5R_EXEC, 1); pzw = 1;   /* w46_m9_19 */
            if (X->dep && X->dep == g_dfb_vdep) g_dfb_dirty = 1;   /* w50 DFBK */ g_dfb_wpass = 1;
            if (X->dg) { g_c5_dg[X->dg - 1].pass = (u32)g_c5_n[C5R_PASS]; g_c5_dg[X->dg - 1].order = k + 1; }
            continue; }
        if (++nds > 3500) {   /* w60_119: the backend's descriptor pool (4000 sets) is reset only at a submit: FLUSH (submit + wait), the pass split around it */
            if (open) c5_emit_rec(UDR_OP_END_PASS, 0, 0);
            c5_emit_rec(UDR_OP_FLUSH, 0, 0); c5_cnt(C5R_FLUSH, 1); nds = 1;
            if (open) c5_emit_rec(UDR_OP_BEGIN_PASS, &cur, sizeof cur);
        }
        u32 dfb_rid = 0;   /* w50 DFBK */
        if (g_w50_dfbk && X->nb && open && cur.depth.image) {
            int dh = 0; for (u32 j = 0; j < X->nb; j++) { const UdrBinding *b = &g_c5_b[X->b0 + j]; if ((b->type == UDR_BIND_SAMPLED_IMAGE || b->type == UDR_BIND_COMBINED) && b->id == cur.depth.image) dh = 1; }
            if (dh && X->nzs && !g_w50_dfnf) {   /* w50 DFNOFEED (--ngf-c5-dfbk-nofeed, dev, OFF) skips this read-read shortcut: the draw samples a snapshot, never its own attachment. The draw does not write depth / stencil: reading the attachment is a read-read use; only the pass's earlier
                                     depth writes must be visible to the shader -> split the pass once after them (no copy), bind the twin itself */
                if (g_dfb_wpass) { c5_emit_rec(UDR_OP_END_PASS, 0, 0); { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); } c5_emit_rec(UDR_OP_BEGIN_PASS, &cur, sizeof cur); g_dfb_wpass = 0; g_w50_dfbk_n[4]++; }
                else g_w50_dfbk_n[5]++; }
            else if (dh && g_dfb_vrid && g_dfb_vdep == cur.depth.image && (!g_dfb_dirty || (g_w50_dfbk == 2 && g_dfb_cpass == g_dfb_pass))) {   /* DFBK 2: one snapshot per pass */ dfb_rid = g_dfb_vrid; g_w50_dfbk_n[3]++; }   /* the copy made earlier in this pass is still current (no depth write since) */
            else if (dh) { c5_emit_rec(UDR_OP_END_PASS, 0, 0); { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
                dfb_rid = c5_twin_fbk(cur.depth.image); g_w50_dfbk_n[dfb_rid ? 0 : 2]++; g_dfb_vrid = dfb_rid; g_dfb_vdep = cur.depth.image; g_dfb_dirty = 0; g_dfb_cpass = g_dfb_pass;
                { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
                c5_emit_rec(UDR_OP_BEGIN_PASS, &cur, sizeof cur); } }
        if (g_w50_dfbk && !X->nzs && X->dep && X->dep == g_dfb_vdep) g_dfb_dirty = 1;   /* this draw may write depth / stencil after its reads */
        if (g_w50_dfbk && !X->nzs && X->dep) g_dfb_wpass = 1;   /* a depth / stencil write in the open pass (a later sampling draw needs a split first) */
        if (g_w50_pcb && X->kind <= 2) w50_pscount(X->ps, X->count);   /* n201 PSCOUNT (--ngf-diag-pscount A:B, dev, OFF) */
        if (g_w50_spn && X->kind <= 2) { int sp = g_w50_spn == 0xFFFFFFFFu; for (u32 q = 0; !sp && q < g_w50_spn; q++) if (X->ps == g_w50_sps[q]) sp = 1;   /* n198 SPLITPS (--ngf-c5-split-ps, dev, OFF): end the pass + full barrier before this draw */
            if (sp) { c5_emit_rec(UDR_OP_END_PASS, 0, 0); { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); } c5_emit_rec(UDR_OP_BEGIN_PASS, &cur, sizeof cur); g_w50_spc++; } }
        if (X->nb) {   /* w60_118: feedback - a sampled image that is a colour target of the open pass */
            u32 hit = 0, nf = 0;
            for (u32 j = 0; j < X->nb; j++) { const UdrBinding *b = &g_c5_b[X->b0 + j]; if (b->type != UDR_BIND_SAMPLED_IMAGE && b->type != UDR_BIND_COMBINED) continue;
                for (u32 i = 0; i < cur.ncolor; i++) if (cur.color[i].image && cur.color[i].image == b->id) hit = 1; }
            if (hit) {
                c5_emit_rec(UDR_OP_END_PASS, 0, 0);
                { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }   /* w60_201 (P1c): the pass's colour writes complete before the feedback copy reads them (N353 SYNC-HAZARD-READ-AFTER-WRITE) */
                for (u32 i = 0; i < cur.ncolor; i++) { u32 cid = cur.color[i].image; if (!cid) continue;
                    int used = 0; for (u32 j = 0; j < X->nb; j++) if (g_c5_b[X->b0 + j].id == cid && (g_c5_b[X->b0 + j].type == UDR_BIND_SAMPLED_IMAGE || g_c5_b[X->b0 + j].type == UDR_BIND_COMBINED)) used = 1;
                    if (!used) continue;
                    C5Im *m = c5_im_get(cid); if (!m) { c5_cnt(C5R_FBNO, 1); continue; }
                    if (!m->fb) { m->fb = c5_new_id(); if (!m->fb) { c5_cnt(C5R_FBNO, 1); continue; }
                        UdrImageCreate ic; h_memset(&ic, 0, sizeof ic); ic.id = m->fb; ic.type = UDR_IMG_2D; ic.format = m->fmt; ic.width = m->w; ic.height = m->h; ic.depth_or_layers = 1; ic.mips = 1;
                        ic.usage = UDR_USE_SAMPLED | UDR_USE_TRANSFER; c5_emit_rec(UDR_OP_IMAGE_CREATE, &ic, sizeof ic); if (g_ngf_p1cr) c5_p1_vram(c5_p1_ibytes(m->fmt, m->w, m->h, 1), 1); }   /* P1c-R R21 */
                    UdrImageCopy cp; h_memset(&cp, 0, sizeof cp); cp.src = cid; cp.dst = m->fb; cp.w = m->w; cp.h = m->h; c5_emit_rec(UDR_OP_IMAGE_COPY, &cp, sizeof cp); nf++; }
                { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
                c5_emit_rec(UDR_OP_BEGIN_PASS, &cur, sizeof cur);
                c5_cnt(C5R_FBK, nf); if (X->dg) g_c5_dg[X->dg - 1].fbk = nf;
            }
        }
        int so = -1; for (u32 i = 0; i < nso; i++) if (g_c5_so_k[i] == k) so = (int)i;
        if (so >= 0) { c5_solo_dump((u32)so, k, X, pid); c5_emit_rec(UDR_OP_END_PASS, 0, 0);
            { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
            UdrReadback r = {X->col[0], 0, 0, C5_TAG_SOLO + 2 * (u32)so}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); c5_emit_rec(UDR_OP_BEGIN_PASS, &cur, sizeof cur); }
        int tdr = g_ngf_c5_tdiag && g_c5_fin && X->irp && X->dep && g_c5_tdr < C5_TDEP_N;   /* w60_190d diag: depth before a run of tessellated draws */
        if (tdr && (k == 0 || !g_c5_x[g_c5_ord[k - 1] - 1].irp)) {
            c5_emit_rec(UDR_OP_END_PASS, 0, 0); { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
            UdrReadback r = {X->dep, 0, 0, C5_TAG_TDEP + 2 * g_c5_tdr}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); c5_emit_rec(UDR_OP_BEGIN_PASS, &cur, sizeof cur); }
        if (X->kind <= 2 && !X->irp && X->pipe < NSH_PIPE_N) { const UdrPipelineCreate *pcx_ = g_nsh_pipe[X->pipe].xpc ? g_nsh_pipe[X->pipe].xpc : g_nsh_pipe[X->pipe].pc;   /* n219 A11 diag (always counted): the pipeline's colour-target count vs the pass the record opened */
            if (pcx_ && pcx_->ncolor != cur.ncolor) { u64 na_ = g_w50_a11n++; if (na_ < 8) { char t_[20]; say("  n219 A11: record #"); say_dec(k); say(" flip "); say_dec((i64)g_c5_fl); say(" PS 0x"); nsh_hex16(t_, X->ps); say(t_);
                say(" VS 0x"); nsh_hex16(t_, X->vs); say(t_); say(" pipeline ncolor "); say_dec((i64)pcx_->ncolor); say(" pass / record ncol "); say_dec((i64)cur.ncolor); say("/"); say_dec((i64)X->ncol);
                for (u32 i = 0; i < X->ncol && i < 8; i++) { say(" col"); say_dec(i); say(" 0x"); nsh_hex16(t_, X->col[i]); say(t_ + 8); } say(" dep 0x"); nsh_hex16(t_, X->dep); say(t_ + 8); say(" kind "); say_dec(X->kind); say("\n"); } } }
        { UdrBindPipeline bp = {pid}; c5_emit_rec(UDR_OP_BIND_PIPELINE, &bp, sizeof bp); }
        if (X->nb) { UdrBindResources *h = (UdrBindResources *)rb; h->count = X->nb; h->pad = 0; mem_copy(rb + sizeof *h, &g_c5_b[X->b0], (u64)X->nb * sizeof(UdrBinding));
            { UdrBinding *bb = (UdrBinding *)(rb + sizeof *h);   /* w60_118: bind the feedback copies */
              if (dfb_rid) for (u32 j = 0; j < X->nb; j++) if ((bb[j].type == UDR_BIND_SAMPLED_IMAGE || bb[j].type == UDR_BIND_COMBINED) && bb[j].id == cur.depth.image) { bb[j].id = dfb_rid; bb[j].view_format = 0; bb[j].base_mip = 0; bb[j].mip_count = 1; bb[j].base_layer = 0; bb[j].layer_count = 1; bb[j].swizzle = 0; g_w50_dfbk_n[1]++; }   /* w50 DFBK */
              for (u32 j = 0; j < X->nb; j++) { if (bb[j].type != UDR_BIND_SAMPLED_IMAGE && bb[j].type != UDR_BIND_COMBINED) continue;
                  for (u32 i = 0; i < cur.ncolor; i++) if (cur.color[i].image && cur.color[i].image == bb[j].id) { C5Im *m = c5_im_get(bb[j].id);
                      if (m && m->fb && !bb[j].base_mip && !bb[j].base_layer) { bb[j].id = m->fb; bb[j].mip_count = 1; bb[j].layer_count = 1; } else c5_cnt(C5R_FBNO, 1); } } }
            c5_emit_rec(UDR_OP_BIND_RESOURCES, rb, (u32)(sizeof *h + X->nb * sizeof(UdrBinding))); }
        { struct { UdrPushConstants h; u32 d[32]; } pcn; pcn.h.offset = 0; pcn.h.bytes = 128; mem_copy(pcn.d, X->push, 128); c5_emit_rec(UDR_OP_PUSH_CONSTANTS, &pcn, sizeof pcn); }
        c5_emit_rec(UDR_OP_SET_VIEWPORT, &X->vp, sizeof X->vp); c5_emit_rec(UDR_OP_SET_SCISSOR, &X->sc, sizeof X->sc);
        { UdrBlendConstants bc; for (int i = 0; i < 4; i++) bc.c[i] = X->dyn.blend_const[i]; c5_emit_rec(UDR_OP_SET_BLEND_CONSTANTS, &bc, sizeof bc); }
        { UdrStencilRef sr = {X->dyn.st_ref}; c5_emit_rec(UDR_OP_SET_STENCIL_REF, &sr, sizeof sr); }
        if (X->dbx) { UdrDepthBounds db = {X->dbn, X->dbm}; c5_emit_rec(UDR_OP_SET_DEPTH_BOUNDS, &db, sizeof db); }   /* w60_172 */
        if (X->dcl) { UdrClearAttachments ca; h_memset(&ca, 0, sizeof ca); ca.aspects = ((X->dcl & 1) ? 1u : 0u) | ((X->dcl & 2) ? 2u : 0u);   /* w60_164 */
            ca.depth = X->dcz; ca.stencil = X->dcs; if (c5_clr_rect(X, &ca)) c5_emit_rec(UDR_OP_CLEAR_ATTACHMENTS, &ca, sizeof ca); c5_cnt(C5R_DCLX, 1);   /* w46_m9_19 */
            if (g_w50_dfbk && X->dep && X->dep == g_dfb_vdep && !g_dfb_dirty) { g_w8_dcl_n[0]++; if (g_w8_dcl) { g_dfb_dirty = 1; g_dfb_wpass = 1; g_w8_dcl_n[1]++; } } }   /* audit w8 DFBKDCL: the carried clear wrote the depth / stencil the DFBK snapshot was taken from (the draw itself is nzs) */
        if (X->kind == 2) { UdrDraw d = {X->count, X->ninst, X->w12vo, 0}; c5_emit_rec(UDR_OP_DRAW, &d, sizeof d); }   /* audit w12 W12-2: w12vo = 0 unless --ngf-index-offset */
        else { UdrDrawIndexed d; h_memset(&d, 0, sizeof d); d.index_buffer = X->w47ib ? X->w47ib : g_c5_ring; d.index_32bit = X->idx32; d.offset = X->ioff; d.index_count = X->count; d.instance_count = X->ninst; d.vertex_offset = (i32)X->w12vo; c5_emit_rec(UDR_OP_DRAW_INDEXED, &d, sizeof d); }
        if (g_w50_plum_b | g_w50_xc2_b | w50_434()) { g_w50_plum_lps = X->ps; g_w50_plum_lvs = X->vs; }   /* w50 PLUM (dev) */
        if (w50_434() && open && X->kind <= 2 && g_c5_fl >= 245 && g_c5_fl < 300 && X->vs >= 0x24fcb0000ull && X->vs < 0x24fce0000ull) {   /* n436 PDRAW (agent GROUND, dev): 883 = record-time log of the particle draws only (no GPU change); 884 = log + the pass split with a barrier after each of them (n435 without --ngf-diag-allcmp) */
            n435_draw(X, k);
            if (g_w50_probe_from == 884) { c5_emit_rec(UDR_OP_END_PASS, 0, 0); c5_twin_back_w(cur.depth.image, pzw); c5_pass_rb(&cur, npd); open = 0; npd = 0;
            { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); } } }
        if (((g_w50_xc2ps && X->ps == g_w50_xc2ps) || (g_w50_xc2k1 && k >= g_w50_xc2k0 && k < g_w50_xc2k1)) && X->kind <= 2 && open && g_c5_fl >= g_w50_xc2_a && g_c5_fl < g_w50_xc2_b) {   /* n193: also every draw with record index in [K0, K1) (--ngf-diag-xc2-k) */   /* w50 XC2 per-draw (--ngf-diag-xc2-ps, dev): the target after this draw */
            c5_emit_rec(UDR_OP_END_PASS, 0, 0); c5_twin_back_w(cur.depth.image, pzw); c5_pass_rb(&cur, npd); open = 0; npd = 0;
            { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
            for (u32 c = 0; c < X->ncol && c < 8; c++) if (X->col[c]) { u32 q = g_w50_xc2_k % W50_XC2_N; if (__atomic_load_n(&g_w50_xc2_bz[q], __ATOMIC_ACQUIRE)) { g_w50_xc2_busy++; continue; } g_w50_xc2_k++; __atomic_store_n(&g_w50_xc2_bz[q], 1, __ATOMIC_RELEASE); g_w50_xc2_fl[q] = (u32)g_c5_fl; g_w50_xc2_ps[q] = 1000 + k; g_w50_xc2_nd[q] = 1; g_w50_xc2_id[q] = X->col[c]; g_w50_xc2_sl[q] = (u8)c; g_w50_xc2_lp[q] = X->ps;
                UdrReadback r = {X->col[c], 0, 0, W50_XC2_TAG + q}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); } }
        if (g_w50_fld_ps && X->ps == g_w50_fld_ps) w50_fld(X);   /* w50 FLDRAW HOOK (dev, OFF) */
        if (g_w50_lc_nps && g_c5_fl >= g_w50_lc_a && g_c5_fl < g_w50_lc_b && g_nm_ba) { int m = 0; for (u32 q = 0; q < g_w50_lc_nps; q++) if (X->ps == g_w50_lc_ps[q]) m = 1;   /* w50 LIGHTCMP HOOK (dev, OFF) */
            if (g_w50_lca) { m = 0; for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j; const UdrBinding *bd = &g_c5_b[i]; if (bd->type != UDR_BIND_UNIFORM_BUFFER && bd->type != UDR_BIND_STORAGE_BUFFER) continue;   /* w50 ALLCMP (dev, OFF) */
                u64 a = g_nm_ba[i] ? g_nm_ba[i] : g_c5_bsrc ? g_c5_bsrc[i] : 0, n = g_nm_ba[i] ? (g_nm_bl[i] & 0x7FFFFFFFu) : g_c5_bsrn ? g_c5_bsrn[i] : 0; if (!a || !n || n > 4096 || !bd->id || !mem_ok(a, n) || ((a & 0xFFFFu) + n > 0x10000u)) { g_w50_lca_nsz++; continue; }
                int sp = -1; u64 so0 = 0; if (g_nm_ba[i]) { u32 h = (u32)(((u64)i * 0x9E3779B97F4A7C15ull ^ a * 0xC2B2AE3D27D4EB4Full) >> 46); for (u32 k = 0; k < 64; k++) { u32 q = (h + k) & 262143; if (g_w50_lcm[q].i == i && g_w50_lcm[q].a == a && g_w50_lcm[q].gen) { sp = 1; so0 = g_w50_lcm[q].so0; break; } } if (sp < 0) { g_w50_lca_nsp++; continue; } }
                if (w50_lca_seen(a)) continue; if (g_w50_lc_pn >= 256) { g_w50_lca_drop++; continue; } g_w50_lca_nok++;
                g_w50_lc_p[g_w50_lc_pn].id = sp >= 0 ? g_c5_ring : bd->id; g_w50_lc_p[g_w50_lc_pn].bd = bd->binding; g_w50_lc_p[g_w50_lc_pn].n = (u32)n; g_w50_lc_p[g_w50_lc_pn].po = 0;
                g_w50_lc_p[g_w50_lc_pn].off = sp >= 0 ? so0 + (a & 0xFFFFu) : bd->offset; g_w50_lc_p[g_w50_lc_pn].a = a; g_w50_lc_p[g_w50_lc_pn].ps = X->ps; g_w50_lc_pn++; } }
            if (m) { char t_[20]; nsh_hex16(t_, X->ps); say("  w50 LCSTATE flip "); say_dec((i64)g_c5_fl); say(" ps "); say(t_ + 7); say(" pipe "); say_dec(X->pipe); say(" dep 0x"); nsh_hex16(t_, X->dep); say(t_ + 8);
                say(" dbx "); say_dec(X->dbx); say(" dbn_x1e6 "); say_dec((i64)(X->dbn * 1e6f)); say(" dbm_x1e6 "); say_dec((i64)(X->dbm * 1e6f)); say(" stref "); say_dec(X->dyn.st_ref); say(" stop "); say_dec(X->dyn.st_opval); say(" set "); say_dec(X->dyn.set);
                say(" nzs "); say_dec(X->nzs); say(" nzw "); say_dec(X->nzw); say(" twf 0x"); nsh_hex16(t_, X->twf); say(t_ + 8); say(" nsd "); say_dec(X->nsd); say(" sdt "); say_dec(X->sdt); say(" dcl "); say_dec(X->dcl);
                say(" vp "); say_dec((i64)X->vp.x); say(","); say_dec((i64)X->vp.y); say(","); say_dec((i64)X->vp.w); say(","); say_dec((i64)X->vp.h); say(" z_x1e6 "); say_dec((i64)(X->vp.min_depth * 1e6f)); say(","); say_dec((i64)(X->vp.max_depth * 1e6f));
                say(" push"); for (u32 q = 16; q < 32; q++) { nsh_hex16(t_, X->push[q]); say(" "); say(t_ + 8); }
                say(" imgs"); for (u32 q = 0; q < X->nb; q++) { const UdrBinding *bd = &g_c5_b[X->b0 + q]; if (bd->type != UDR_BIND_SAMPLED_IMAGE && bd->type != UDR_BIND_COMBINED && bd->type != UDR_BIND_STORAGE_IMAGE) continue;
                    say(" b"); say_dec(bd->binding); say("="); nsh_hex16(t_, bd->id); say(t_ + 12); say("/"); say_dec(bd->view_format); say("/m"); say_dec(bd->base_mip); }
                say(" col0 "); nsh_hex16(t_, X->col[0]); say(t_ + 12); say("\n"); }
            if (m) for (u32 j = 0; j < X->nb && g_w50_lc_pn < 32; j++) { u32 i = X->b0 + j; const UdrBinding *bd = &g_c5_b[i]; if (bd->type != UDR_BIND_UNIFORM_BUFFER && bd->type != UDR_BIND_STORAGE_BUFFER) continue;
                u64 a = g_nm_ba[i] ? g_nm_ba[i] : g_c5_bsrc ? g_c5_bsrc[i] : 0, n = g_nm_ba[i] ? (g_nm_bl[i] & 0x7FFFFFFFu) : g_c5_bsrn ? g_c5_bsrn[i] : 0; if (!a || !n || n > 40960 || !bd->id || !mem_ok(a, n)) continue;
                int sp = -1; if (g_nm_ba[i]) for (u32 q = 0; q < g_w50_lcnn; q++) if (g_w50_lcn[q].i == i && g_w50_lcn[q].a == a) { sp = (int)q; break; }
                if (g_nm_ba[i] && sp < 0) { say("  w50 LIGHTCMP span binding without a noted span layout (skipped)\n"); continue; }
                for (u64 x = a; x < a + n && g_w50_lc_pn < 32; ) { u64 se = ((x >> 16) + 1) << 16, xe = a + n < se ? a + n : se;
                    g_w50_lc_p[g_w50_lc_pn].id = sp >= 0 ? g_c5_ring : bd->id; g_w50_lc_p[g_w50_lc_pn].bd = bd->binding; g_w50_lc_p[g_w50_lc_pn].n = (u32)(xe - x); g_w50_lc_p[g_w50_lc_pn].po = (u32)(x - a);
                    g_w50_lc_p[g_w50_lc_pn].off = sp >= 0 ? g_w50_lcn[sp].so[(x >> 16) - (a >> 16)] + (x & 0xFFFFu) : bd->offset; g_w50_lc_p[g_w50_lc_pn].a = x; g_w50_lc_p[g_w50_lc_pn].ps = X->ps; g_w50_lc_pn++;
                    if (sp < 0) { g_w50_lc_p[g_w50_lc_pn - 1].n = (u32)n; g_w50_lc_p[g_w50_lc_pn - 1].po = 0; g_w50_lc_p[g_w50_lc_pn - 1].a = a; break; }
                    x = xe; } } }
        c5_cnt(C5R_EXEC, 1); npd++; nck++; if (!X->nzw || X->dcl) pzw = 1; if (g_c5_balt) c5_lwx_note(X);
        if (g_w13_daf) { w13_miss(X); if (!X->nzw || X->dcl) w13_dwrite(X->dep); }   /* audit w13 HAIRDEPTH: uses checked, then this draw's depth writes */
        if (g_ngf_w9wb && open && w9_x_stor(X)) w9mw = g_c5_n[C5R_PASS];   /* audit w9 WAITBAR */
        if (g_w50_atb && open && cur.width >= 2048 && !cur.ncolor) { g_w50_atn[0]++; if (X->irp) g_w50_atn[1]++; if (cur.width == 4096 && cur.height == 3072) g_w50_atn[2]++; }   /* n219 ATLAS diag: draws into big depth-only targets (shadow maps) this frame */   /* n277: was unterminated since n219 (swallowed the w46 depth-draw hook below) */
        if (g_ngf_ddraw && open) w46_dd_draw(k, &cur);   /* w46_m9_30 HOOK (one line, --ngf-depth-draw, dev, OFF): main-pass depth read back after every N-th draw of ONE frame (pass split around it; loads are LOAD) */
        if (g_ngf_simg && open) w46_si_draw(X, k, &cur);   /* w46_m9_32 HOOK (one line, --ngf-simg-dump, dev, OFF; measurement only) */
        if (g_ngf_phdraw && open) w46_ph_draw(X, k, &cur);   /* w46_m9_10 HOOK (one line, --ngf-phash-draw, dev, OFF): colour target 0 read back after this draw (pass split around it; loads are LOAD) */
        if (w1d_draw_on() && open) w1d_draw(X, k, &cur);   /* w1 DIAG HOOK (one line, --ngf-diag-draw, dev, OFF): targets + inputs after each draw of the selected pass (pass split around it; loads are LOAD) */
        if (tdr && (k + 1 >= n || !g_c5_x[g_c5_ord[k + 1] - 1].irp)) {   /* w60_190d diag: depth after the run */
            c5_emit_rec(UDR_OP_END_PASS, 0, 0); { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
            UdrReadback r = {X->dep, 0, 0, C5_TAG_TDEP + 2 * g_c5_tdr + 1}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); c5_emit_rec(UDR_OP_BEGIN_PASS, &cur, sizeof cur);
            g_c5_tdr_o[g_c5_tdr] = k + 1; g_c5_tdr++; }
        if (so >= 0) { c5_emit_rec(UDR_OP_END_PASS, 0, 0);
            { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
            UdrReadback r = {X->col[0], 0, 0, C5_TAG_SOLO + 2 * (u32)so + 1}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r);
            for (u32 c = 1; c < X->ncol && c < 8; c++) if (X->col[c]) { UdrReadback rm = {X->col[c], 0, 0, C5_TAG_SOLOM + 8 * (u32)so + c}; c5_emit_rec(UDR_OP_READBACK, &rm, sizeof rm); }   /* w60_153: every MRT */
            c5_emit_rec(UDR_OP_BEGIN_PASS, &cur, sizeof cur); }
        if (X->dg) { g_c5_dg[X->dg - 1].pass = (u32)g_c5_n[C5R_PASS]; g_c5_dg[X->dg - 1].order = k + 1; }
    }
    if (!part && g_w50_atb && g_c5_fl >= g_w50_ata && g_c5_fl <= g_w50_atb) { say("  n219 ATLAS flip "); say_dec((i64)g_c5_fl); say(" depth-only >=2048 draws "); say_dec((i64)g_w50_atn[0]); say(" (tess "); say_dec((i64)g_w50_atn[1]); say(", into 4096x3072 "); say_dec((i64)g_w50_atn[2]); say(") records "); say_dec((i64)n); say("\n"); }
    if (!part) { g_w50_atn[0] = g_w50_atn[1] = g_w50_atn[2] = 0; }
    if (part) {   /* n215 PROGEXEC: close the pass, hand what is emitted to the GPU (async submit), keep the frame open */
        if (open) { c5_emit_rec(UDR_OP_END_PASS, 0, 0); c5_twin_back_w(cur.depth.image, pzw); c5_pass_rb(&cur, npd); open = 0; npd = 0; }
        { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
        c5_emit_rec(UDR_OP_FLUSH, 0, 0); nds = 1;
        g_w50_pxn[0]++; g_w50_pxn[1] += n - k0; if (!g_w50_px.act) g_w50_pxn[2]++;
        g_w50_px.act = 1; g_w50_px.k = n; g_w50_px.lastcol = lastcol; g_w50_px.nds = nds; g_w50_px.nck = nck; g_w50_px.w50ei = w50ei; g_w50_px.w50ef = w50ef; g_w50_px.ep = g_c5_ep;
        return; }
    g_w50_px.act = 0;   /* n215: the frame's execution ends here (every later call starts a new frame) */
    if (open) { c5_emit_rec(UDR_OP_END_PASS, 0, 0); c5_twin_back_w(cur.depth.image, pzw); c5_pass_rb(&cur, npd); open = 0; }   /* w60_139: before the solo texture readbacks (no READBACK inside a pass) */
    if (g_r3_vf && r3_ck_post(n)) { { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); } r3_ck_emit_post(n); }   /* n492: written by the last draw */
    w47_tl_flush(0);   /* w47 TWINLAZY: every owed copy-back is made by the end of the frame's records (OFF: none owed) */
    open = 0;
    for (u32 i = 0; i < nso; i++) { const NgfX *X = &g_c5_x[g_c5_ord[g_c5_so_k[i]] - 1]; u32 nt = 0;   /* w60_136: the solo draws' sampled textures (the view's first level / layer) */
        for (u32 j = 0; j < X->nb && nt < 16; j++) { const UdrBinding *b = &g_c5_b[X->b0 + j]; if ((b->type != UDR_BIND_SAMPLED_IMAGE && b->type != UDR_BIND_COMBINED) || !b->id) continue;
            g_c5_so_t[i][nt] = b->binding; UdrReadback r = {b->id, b->base_mip, b->base_layer, C5_TAG_SOLOT + 16 * i + nt}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); nt++; } }
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    if (g_ngf_c5_disp && disp) { u32 di = 0, df = 0, dw = 0, dh = 0; int ds = 0;   /* w60_174: the image the game drew for the display -> the display image */
        if (ngf_res_rt_image(disp, &di, &df, &dw, &dh, &ds)) { u32 lw = g_c5_balt ? c5_xlw_get(disp) : 0;
            if (!lw) { c5_lock(); for (u32 i = 0; i < g_c5_nlw; i++) if (g_c5_lw[i].base == disp) { lw = g_c5_lw[i].id; break; } c5_unlock(); }
            { u32 nreg = 0, nal = 0; for (u32 k = 0; k < n; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1];   /* audit w11 B-DISPMIX (measurement only) */
                  if (X->kind == 3 || !X->ncol || !X->col[0]) continue; if (X->col[0] == di) nreg++; else if (X->dg && g_c5_dg[X->dg - 1].rt[0] == disp) nal++; }
              if (lw && lw != di && c5_is_alias(lw)) { g_w11_dm[2]++; if (nreg) g_w11_dm[0]++; } else if (nal) g_w11_dm[1]++; }
            if (lw && lw != di && c5_is_alias(lw)) { UdrImageCopy ic; h_memset(&ic, 0, sizeof ic); ic.src = lw; ic.dst = di; ic.w = dw; ic.h = dh;
                c5_emit_rec(UDR_OP_IMAGE_COPY, &ic, sizeof ic); UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); c5_cnt(C5R_DISPC, 1); g_c5_dlw = lw; g_c5_dlw_fl = g_c5_fl; } } }
    if (!g_c5_fin || g_ngf_mem_wb2) nm_wb_emit(n); g_pf_wbk = 0;   /* w60_228: the window's last frame too */   /* w60_221 (P1d): this frame's GPU-written ranges -> host ring, in the frame's submission (no wait) */
    if (!g_c5_fin) {   /* w60_124: a history frame (--ngf-c5-frames): executed and submitted; its records leave the order list */
        if (g_ngf_c5_hshot && disp && g_c5_fl % g_ngf_c5_hshot == 0) { u32 id = 0, fmt = 0, w = 0, h = 0; int cok = 0;   /* w46_4: frame-matched NGF shot */
            if (ngf_res_rt_image(disp, &id, &fmt, &w, &h, &cok)) { u32 k = g_c5_nhs++ & 255; g_c5_hs_fl[k] = (u32)g_c5_fl; c5_prov(id, n, &g_c5_hs_nd[k], &g_c5_hs_na[k]); UdrReadback r = {id, 0, 0, C5_TAG_HSHOT + k}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); }
            else { say("  NGF C5: history flip "); say_dec((i64)g_c5_fl); say(": display buffer has no NGF image (no ngf_shot)\n"); } }
        c5_emit_rec(UDR_OP_FLUSH, 0, 0);
        nm_frame_done();   /* w60_195: fence-backed marker of this executed frame (retired spans become reusable after it) */
        if (g_ngf_async || g_ngf_sync_log || g_ngf_s4) c5_async_mark();   /* w46_3; w46 S2: the marker its sync records complete with */
        if (g_w47_full) w47_fu_frame();   /* w47 F1 HOOK (one line, dev, OFF; prints counters) */
        if (g_w47_rl) w47_rl_ser(g_c5_aser[g_c5_ep & 63]);   /* w47 R2 HOOK (one line, dev, OFF; notes the frame's marker serial per watched job) */
        if (g_ngf_sync_log) s2_mark(g_c5_aser[g_c5_ep & 63]);
        if (g_ngf_s4) s4_mark(g_c5_aser[g_c5_ep & 63]);   /* w46 M11 */
        w46_rtdump(disp, n);   /* w46_m9_4 --ngf-rtdump (dev, OFF): BEFORE the executed records leave g_c5_ord (m9_3 called it after: 0 rows, Q31) */
        if (g_w47_rl) w47_rl_frame();   /* w47 R1 HOOK (one line, --ngf-mem-reloc, dev, OFF; reads game memory only) */
        if (g_w47_wks) w47_wk_frame();   /* w47 WWSKIP HOOK (one line, dev, OFF): arming queries once per executed frame */
        if (g_w47_ac) w47_ac_frame();   /* w47 G5 HOOK (one line, --ngf-c5-append-count, dev, OFF): counter buffer read-back after the frame's work */
#if NGF_PROF
        w47_dp_line();   /* w47 P61 (profile builds only) */
#endif
        if (g_w47_wx || g_w47_wxv) w47_wx_line();   /* w47 WRINDEX HOOK (one line, --ngf-c5-wrindex / --ngf-c5-wrcheck, dev, OFF) */
        if (g_w47_wf) w47_wf_line();   /* w47 WRFILTER HOOK (one line, --ngf-c5-wrfilter, dev, OFF) */
        if (g_w47_ico) w47_io_line();   /* w47 COPYOUT HOOK (one line, --ngf-ir-copyout, dev, OFF) */
        if (g_w47_sb) w47_sb_line();   /* w47 SB (one line every 250 flips, --ngf-barrier-scoped, dev, OFF) */
        if (g_w47_fx) w47_fx_line();   /* w47 FRESHIDX (one line every 250 flips, --ngf-c5-freshidx, dev, OFF) */
        if (g_w47_im && g_w50_imat) w50_imat_kick(); else   /* n205 IMAT (--ngf-c5-immut-armthr, dev, OFF): the arming pass on its own thread */
        if (g_w47_im) w47_im_frame();   /* w47 IMMUT HOOK (one line, --ngf-c5-immut, dev, OFF): arming queries once per executed frame + its periodic line every 250 */
        if (g_w47_xr) w47_xr_line();   /* w47 EXACT HOOK (one line, --ngf-c5-exact, dev, OFF): periodic line every 250 flips */
        if (g_w47_cw) w47_cw_line();   /* w47 CWPOOL HOOK (one line, --ngf-c5-cwpool, dev, OFF): its periodic line every 25 flips (independent of --ngf-mem-reloc) */
        c5_lock(); for (u32 i = 0; i < n; i++) nm_rf_close_l(&g_c5_x[g_c5_ord[i] - 1].rep, g_nm_xser); nm_rf_exec_l(g_nm_xser);   /* w60_254 R30: executed under this frame's marker */
        if (g_w50_rk) { w50_fstat_put((u32)g_c5_fl, g_w50_fui, g_w50_fsk); g_w50_fui = 0; g_w50_fsk = 0; g_w50_uipre_done = 0; }   /* w50 SHOT detector: this frame's renderer signals */
        if (g_w50_el) w50_el_lk();   /* n182 EARLYLBL-FIX: a note reads g_c5_nord under this lock - it sees the order before the shift (and is rebased) or after it */
        u32 r = g_c5_nord - n; for (u32 i = 0; i < r; i++) g_c5_ord[i] = g_c5_ord[n + i]; g_c5_nord = r;
        if (g_w50_el) { w50_el_rebase_l(n); w50_el_ulk(); }
        if (g_ngf_c5_recyc && g_c5_xgen) { u64 e = g_c5_ep > 6 ? g_c5_ep - 6 : 0;   /* w60_215: oldest epoch that may still be needed (C5_LEAD 3 + 3 margin; C5_LEAD is declared below) */
            for (u32 i = 0; i < r; i++) { u64 xe = g_c5_x[g_c5_ord[i] - 1].ep; if (xe < e) e = xe; }
            if (e > g_c5_fle && g_c5_ep - e < 60) { const u32 *q = g_c5_snp[e & 63]; g_c5_xfl = q[0]; g_c5_bfl = q[1]; g_c5_dfl = q[2]; g_c5_afl = q[3]; g_c5_fle = e; g_c5_n[C5R_RECYW]++; } }
        c5_unlock();
        if (g_ngf_s3) g_s3_nx++; else { say("  NGF C5: history frame "); say_dec((i64)g_c5_fl); say(" executed on NGF: "); say_dec((i64)n); say(" records\n"); }   /* w46 M10: counted, not printed per frame */
        c5_pwin_present(disp);   /* w46 P3 (dev, OFF) */
        return; }
    { u32 nd = 0, nr = 0; for (u32 i = 0; i < g_c5_ndg; i++) if (disp && g_c5_dg[i].rt[0] == disp) { nr++; if (g_c5_dg[i].order) nd++; } c5_cnt(C5R_DISP, nd);
      int st = -1; u32 i2 = 0, f2 = 0, w2 = 0, h2 = 0; int ok2 = disp ? ngf_res_rt_image(disp, &i2, &f2, &w2, &h2, &st) : 0;
      char t[20]; nsh_hex16(t, disp);
      say("  NGF C5: display buffer 0x"); say(t); say(" registry state "); say_dec(st); say(ok2 ? " (image " : " (no image"); if (ok2) { nsh_hex16(t, i2); say("id 0x"); say(t); } say(")");
      say("; window draws with it as rt0 "); say_dec((i64)nr); say(", executed "); say_dec((i64)nd); say("\n"); }
    c5_write_tsv();
    { u32 id = 0, fmt = 0, w = 0, h = 0; int cok = 0;
      if (disp && ngf_res_rt_image(disp, &id, &fmt, &w, &h, &cok)) { { u32 qd = 0, qa = 0; c5_prov(id, n, &qd, &qa); g_c5_fbad = !(qd || qa); }   /* w46_4d: set before the readback is emitted */
        UdrReadback r = {id, 0, 0, C5_TAG_DISP}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r);
        u32 pd = 0, pa = 0; c5_prov(id, n, &pd, &pa);   /* w46_4c provenance of ngf_frame_N.bmp */
        say("  NGF C5: ngf_frame flip "); say_dec((i64)g_c5_fl); say(" provenance: NGF draws into the display image in this flip "); say_dec((i64)pd); say(", into its alias copied by NGF "); say_dec((i64)pa);
        say(pd || pa ? " - NGF-rendered\n" : " - NOT RENDERED BY NGF IN THIS FLIP (saved as _NOTNGF, invalid for comparison)\n"); }
      else say("  NGF C5: the display buffer has no NGF image (not read back)\n");
      if (lastcol && lastcol != id) { UdrReadback r = {lastcol, 0, 0, C5_TAG_LAST}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); }
      if (id) { const NgfX *D = 0; for (u32 k = 0; k < n; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1]; if (X->kind != 3 && X->ncol && (X->col[0] == id || (disp && X->dg && g_c5_dg[X->dg - 1].rt[0] == disp))) D = X; }   /* w60_165: also a display draw rendered into a C5 alias (game format != registry format) */
        u32 pr = g_ngf_c5_probe;
        if (!pr && g_ngf_c5_probeps) { for (u32 k = 0; k < n && !pr; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1]; if (X->kind <= 2 && X->ps == g_ngf_c5_probeps) pr = k + 1; }   /* w60_166 */
            if (!pr) say("  NGF C5: --ngf-c5-probe-ps: no record with that PS in the frame\n"); }
        if (!pr && D) { u32 s0 = 0;   /* w60_127: automatic probe = the last record before the display draw that writes the display draw's first sampled image */
            for (u32 j = 0; j < D->nb && !s0; j++) { const UdrBinding *b = &g_c5_b[D->b0 + j]; if ((b->type == UDR_BIND_SAMPLED_IMAGE || b->type == UDR_BIND_COMBINED) && b->id && b->id != id) s0 = b->id; }
            for (u32 k = 0; s0 && k < n; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1]; if (X == D) break;
                if (X->kind != 3 && X->kind != 4) { for (u32 i = 0; i < X->ncol; i++) if (X->col[i] == s0) pr = k + 1; }
                else if (X->kind == 4) { for (u32 j = 0; j < X->nb; j++) if (g_c5_b[X->b0 + j].type == UDR_BIND_STORAGE_IMAGE && g_c5_b[X->b0 + j].id == s0) pr = k + 1; } }
            if (pr) { char t5[20]; nsh_hex16(t5, s0); say("  NGF C5: automatic probe: the last writer of the display source 0x"); say(t5); say("\n"); } }
        if (pr && pr <= n) { D = &g_c5_x[g_c5_ord[pr - 1] - 1]; say("  NGF C5: probe = record at order "); say_dec((i64)pr); say(" (pipe "); say_dec((i64)D->pipe); say(")\n");
          if (D->kind != 3 && D->kind != 4 && D->pipe < NSH_PIPE_N && g_nsh_pipe[D->pipe].xpc) { const UdrPipelineCreate *pc = g_nsh_pipe[D->pipe].xpc;   /* w60_128 diag: output state of the probed draw */
            say("    pipeline: ps "); say_dec((i64)pc->ps); say(" ncolor "); say_dec((i64)pc->ncolor); say(" depth fmt "); say_dec((i64)pc->depth_format);
            for (u32 i = 0; i < pc->ncolor && i < 8; i++) { const UdrBlend *bl = &pc->blend[i]; say(" | c"); say_dec((i64)i); say(" fmt "); say_dec((i64)pc->color_format[i]); say(" mask "); say_dec((i64)bl->write_mask); say(" blend "); say_dec((i64)bl->enable);
                if (bl->enable) { say(" "); say_dec((i64)bl->src_color); say("/"); say_dec((i64)bl->dst_color); say("/"); say_dec((i64)bl->op_color); } }
            say("\n    push (VS 0..15 | PS 16..31):"); for (u32 i = 0; i < 32; i++) { char t7[20]; nsh_hex16(t7, D->push[i]); say(i == 16 ? " |" : ""); say(" "); say(t7 + 8); } say("\n"); }
          for (u32 j = 0; j < D->nb; j++) { const UdrBinding *b = &g_c5_b[D->b0 + j]; char t4[20]; say("    binding "); say_dec((i64)b->binding); say(" type "); say_dec((i64)b->type); nsh_hex16(t4, b->id); say(" id 0x"); say(t4); say(" offset "); say_dec((i64)b->offset); say(" range "); say_dec((i64)b->range); say(" view fmt "); say_dec((i64)b->view_format); say(" mips "); say_dec((i64)b->base_mip); say("+"); say_dec((i64)b->mip_count); say("\n");
            if (b->type == UDR_BIND_SAMPLED_IMAGE || b->type == UDR_BIND_COMBINED || b->type == UDR_BIND_STORAGE_IMAGE) c5_id_info(b->id); }
          for (u32 i = 0; i < D->ncol; i++) { say("    colour target "); say_dec((i64)i); say(":\n"); c5_id_info(D->col[i]); } }   /* w60_116b: what the display draw samples */
        u32 got[4], ng = 0;
        for (u32 j = 0; D && j < D->nb && ng < 4; j++) { const UdrBinding *b = &g_c5_b[D->b0 + j];
            if ((b->type != UDR_BIND_SAMPLED_IMAGE && b->type != UDR_BIND_COMBINED) || !b->id || b->id == id) continue;
            int dup = 0; for (u32 q = 0; q < ng; q++) if (got[q] == b->id) dup = 1; if (dup) continue;
            got[ng] = b->id; UdrReadback r = {b->id, 0, 0, C5_TAG_SRC + ng}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); ng++; }
        say(g_ngf_c5_probe ? "  NGF C5: the probed draw " : "  NGF C5: the last display draw "); say(D ? "samples " : "not found"); if (D) { say_dec((i64)ng); say(" image(s) (read back as ngf_frame_N_srcI.bmp), bindings "); say_dec((i64)D->nb); for (u32 q = 0; q < ng; q++) { char t3[20]; nsh_hex16(t3, got[q]); say(", src"); say_dec((i64)q); say(" id 0x"); say(t3); } } say("\n"); } }
    c5_emit_rec(UDR_OP_FLUSH, 0, 0);
    if (g_ngf_mem_wb2) nm_frame_done();   /* w60_228: marker after the last frame's write-back copies */
    say("  NGF C5: frame "); say_dec((i64)g_ngf_c5_frame); say(" handed to NGF's backend: "); say_dec((i64)n); say(" draws in submission order, ring ");
    say_dec((i64)(g_c5_ring_used >> 10)); say(" KB in use (peak "); say_dec((i64)(g_c5_ring_peak >> 10)); say(" KB, kept GPU-written "); say_dec((i64)(g_c5_perm >> 10)); say(" KB");
    if (g_ngf_c5_bulk) { say(", bulk cache "); say_dec((i64)(g_c5_bktop >> 10)); say(" KB in "); say_dec((i64)g_c5_nbk); say(" blocks of "); say_dec((i64)(C5_BULK >> 10)); say(" KB"); } say(")\n");
    if (g_ngf_p1cr) c5_p1_sweep(1);   /* P1c-R: the window ended: every deferred destroy is emitted */
    c5_pwin_present(disp);   /* w46 P3 (dev, OFF): the last frame of the window too */
    c5_say_reasons();
}
static void s4_pre_exec(void);
static void c5_split_exec(u32 k) {   /* n614: execute the first k records as a segment with its own write-back and marker; they leave the order list */
    if (g_ngf_s4) s4_pre_exec();
    int fin = g_c5_fin; g_c5_fin = 0; g_w50_px_part = 0; g_nm_splim = k;
    if (g_ngf_mem_wbflush) { nm_exlk_take(); c5_execute_b(0); c5_emit_rec(UDR_OP_FLUSH, 0, 0); nm_exlk_drop(); } else { c5_execute_b(0); c5_emit_rec(UDR_OP_FLUSH, 0, 0); }
    g_nm_splim = 0; g_c5_fin = fin; __atomic_store_n(&g_w50_rmnew, 1, __ATOMIC_RELEASE);
}
static void c5_execute_part(void) {   /* n215 PROGEXEC: ngf_submit.c, after a submitted chunk once N new records are final (game submit thread) */
    if (!g_ngf_s3 || !__atomic_load_n(&g_c5_sub, __ATOMIC_ACQUIRE) || __atomic_load_n(&g_c5_cap, __ATOMIC_ACQUIRE) != 1 || g_c5_done) return;
    if (g_ngf_s4) s4_pre_exec();
    w50_ev(5, g_nm_xser, 1);
    g_c5_fin = 0; g_w50_px_part = 1; u64 pt0_ = __builtin_ia32_rdtsc(), pt1_ = pt0_;
    if (g_ngf_mem_wbflush) { nm_exlk_take(); pt1_ = __builtin_ia32_rdtsc(); c5_execute_b(0); nm_exlk_drop(); } else c5_execute_b(0);
    if (g_w50_sp) { g_w50_spt[28] += __builtin_ia32_rdtsc() - pt0_; g_w50_spt[29] += pt1_ - pt0_; g_w50_spt[30]++; }   /* n221 SUBPROF: partial executions (total, exlk wait, count) */
    g_w50_px_part = 0; g_c5_fin = 1; __atomic_store_n(&g_w50_rmnew, 1, __ATOMIC_RELEASE);   /* n218 RMIRPB: the next chunk starts a new batch */
    w50_ev(6, g_nm_xser, 1);
}
/* e5_gpu.c, at every flip after ngf_flip (g_ngf_flips = this flip's number). The FRAME is defined by submission: the lists
   submitted between flip N - 1 and flip N (the game's submit-and-flip hands a frame's lists over just before its flip). Their draws
   may be recorded up to two flips earlier (N152 pro_lodge: recorded one flip ahead), so recording opens after flip N - C5_LEAD.
   At flip N the frame is executed and the display buffer flipped at N is read back (e6_shot_N.bmp is the same flip). */
enum { C5_LEAD = 3 };
_Static_assert(C5_DTP_N >= C5_LEAD + 2, "P1c-R R12: dyntex pool >= C5_LEAD + 2 images");
/* n463 (agent GROUND; switch 0x87d; dev log, no game hook, every pointer checked readable; from n452): one line per flip call for the light statistics
   feedback (game manager *(eboot+0x8c6e580): +0x60 buffer object (+0x30 address), +0x68 label index, +0x88 expected label value, +0x70 lights, +0xe8 kept;
   label table *(*(eboot+0xd636c18) + 0xf8008), 8 bytes per label - agent RECON, lighting.md, a2b320). */
static void n463_flip(u64 f) {
    if (N420_REC() && g_eboot.base) { u64 eb = (u64)g_eboot.base, M = 0, B = 0, A = 0, D = 0, T = 0, L = 0; u32 idx = 0;
        if (plat_readable(eb + 0x8c6e580ull, 8)) M = *(const u64 *)(eb + 0x8c6e580ull);
        if (M && !plat_readable(M, 0xf0)) M = 0;
        if (M) { B = *(const u64 *)(M + 0x60); idx = *(const u32 *)(M + 0x68); }
        if (B && plat_readable(B, 0x38)) A = *(const u64 *)(B + 0x30);
        if (plat_readable(eb + 0xd636c18ull, 8)) D = *(const u64 *)(eb + 0xd636c18ull);
        if (D && plat_readable(D + 0xf8008ull, 8)) T = *(const u64 *)(D + 0xf8008ull);
        if (T && M && idx < 65536) L = T + (u64)idx * 8;
        g_n463_A = (A && !(A & 3) && plat_readable(A, 7168)) ? A : 0; g_n463_L = (L && plat_readable(L, 8)) ? L : 0;
        u32 i = g_n465_n; if (i < N465_N) { N465R *r = &g_n465_r[i]; g_n465_n = i + 1; r->flip = (u32)g_ngf_flips; r->mxtag = g_n465_mx; r->stale = g_n465_stale; r->lbl = g_n465_lbl; r->us = plat_ticks() * 1000000ull / plat_ticks_per_sec();
            r->lights = r->kept = r->expect = r->nz = r->cut = r->lh = 0; r->pixsum = 0;
            if (M) { r->lights = *(const u32 *)(M + 0x70); r->kept = *(const u32 *)(M + 0xe8); r->expect = *(const u32 *)(M + 0x88);
                u64 P = *(const u64 *)(M + 0x78); if (P && r->lights && r->lights <= 64 && plat_readable(P, (u64)r->lights * 8)) r->lh = (u32)c5_hash((const u8 *)P, (u64)r->lights * 8); }
            if (g_n463_A) { const u32 *w = (const u32 *)g_n463_A; for (int k = 0; k < 64; k++) { r->pixsum += w[k]; if (w[k]) r->nz++; } }
            if (plat_readable(eb + 0xd75f3c0ull, 0x10 + 0x740)) r->cut = *(const u32 *)(eb + 0xd75f3d0ull + 0x70c); }
        return; }
    if (g_ngf_c5_probeps != 0x87d || !g_eboot.base) return; u64 eb = (u64)g_eboot.base;
    say("n463 LS flip "); say_dec((i64)g_ngf_flips); say(" call "); say_dec((i64)f); u64 M = 0, B = 0, A = 0, D = 0, T = 0, L = 0; u32 idx = 0;
    if (plat_readable(eb + 0x8c6e580ull, 8)) M = *(const u64 *)(eb + 0x8c6e580ull);
    if (M && plat_readable(M, 0xf0)) { B = *(const u64 *)(M + 0x60); idx = *(const u32 *)(M + 0x68); }
    if (B && plat_readable(B, 0x38)) A = *(const u64 *)(B + 0x30);
    if (plat_readable(eb + 0xd636c18ull, 8)) D = *(const u64 *)(eb + 0xd636c18ull);
    if (D && plat_readable(D + 0xf8008ull, 8)) T = *(const u64 *)(D + 0xf8008ull);
    if (T && M && idx < 65536) L = T + (u64)idx * 8;
    g_n463_A = (A && !(A & 3)) ? A : 0; g_n463_L = (L && plat_readable(L, 8)) ? L : 0;
    say(" A "); say_hex(A); say(" L "); say_hex(L);
    if (M && plat_readable(M, 0xf0)) { say(" lights "); say_dec((i64)*(const int *)(M + 0x70)); say(" kept "); say_dec((i64)*(const int *)(M + 0xe8)); say(" exist "); say_dec((i64)*(const u8 *)(M + 0x6c));
        say(" label "); say_dec((i64)idx); say(" expect "); say_dec((i64)*(const u32 *)(M + 0x88)); if (g_n463_L) { say(" labelnow "); say_dec((i64)*(const u32 *)g_n463_L); } }
    if (A && plat_readable(A, 7168)) { const u32 *w = (const u32 *)A; u64 sum = 0; u32 nz = 0; for (int i = 0; i < 64; i++) { sum += w[i]; if (w[i]) nz++; }
        say(" h768 "); say_hex(c5_hash((const u8 *)A, 768)); say(" pixsum "); say_dec((i64)sum); say(" nz "); say_dec((i64)nz); say(" wbn "); say_dec((i64)g_n463_wbn); }
    else say(" A-UNREADABLE");
    { u64 V = eb + 0xd75f3d0ull; if (plat_readable(eb + 0xd75f3c0ull, 0x10 + 0x740)) { say(" cut "); say_dec((i64)*(const u32 *)(V + 0x70c)); } }
    say(" us "); say_dec((i64)(plat_ticks() * 1000000ull / plat_ticks_per_sec())); say("\n");
}
static void n456_hex(char *t, u32 v) { for (int i = 0; i < 8; i++) t[i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15]; t[8] = 0; }
/* n456 SOCHK (agent GROUND, switch 0x873, read-only): at flip f the windows recorded before flip f - 1 .. f (the game read them during this frame) are looked at in game RAM */
static void n456_flip(void) {
    if (NGF_SO_OFF(g_ngf_c5_probeps)) return; u32 fl = (u32)g_ngf_flips; static volatile u32 s_l;
    for (u32 i = 0; i < 256; i++) { u64 a = g_n456_w[i].a; u32 n = g_n456_w[i].n; if (!a || g_n456_w[i].fl + 2 != fl) continue;   /* recorded in frame f - 1 (flips counted then: f - 2), read by the game in frame f */
        if (!plat_readable(a, n)) { g_n456_c[6]++; continue; }
        u32 f0 = 0, f1 = 0, fo = 0, nzw = 0; const u32 *w = (const u32 *)a;
        for (u32 t = 0; t + 48 <= n; t += 48) { u32 fg = w[t / 4 + 3] & 0xFF; if (fg == 0) f0++; else if (fg == 1) f1++; else fo++; for (u32 q = 0; q < 12; q++) if (w[t / 4 + q]) { nzw++; break; } }
        g_n456_c[0]++; g_n456_c[1] += n / 48; g_n456_c[2] += f0; g_n456_c[3] += f1; g_n456_c[4] += fo; if (!nzw) g_n456_c[5]++;
        if (__atomic_add_fetch(&s_l, 1, __ATOMIC_RELAXED) <= 16) { char t_[12]; say("n456 SOCHK flip "); say_dec((i64)fl); say(" window "); say_hex(a); say(" triangles "); say_dec((i64)(n / 48)); say(" flag0 "); say_dec((i64)f0); say(" flag1 "); say_dec((i64)f1); say(" other "); say_dec((i64)fo);
            say(" non-zero triangles "); say_dec((i64)nzw); say(" first vertex"); for (u32 q = 0; q < 4; q++) { n456_hex(t_, w[q]); say(" "); say(t_); } say("\n"); } }
}
static void ngf_c5_flip(u64 disp) {
    static u64 s_calls; u64 f = ++s_calls;   /* w60_116: f = the game's f-th flip call (game thread) */
    w46_tier_assert();   /* w46_m9_4c HOOK (one line): --ngf-mem-tier given + ring created + tier never decided -> stop (exit 76), never silent */
    w50_ev(21, f, 0);   /* w50 TIMELINE: ngf_c5_flip entry */
    n456_flip();   /* n456 (agent GROUND): stream-out windows checked in game RAM */
    n463_flip(f);   /* n463 (agent GROUND, dev, switch 0x87d) */
    if (g_ngf_s3) s3_flip(f);   /* w46 M10 (dev): continuous execution keeps the window's last frame ahead */
    w50_ev(22, f, 0);   /* w50 TIMELINE: after s3_flip */
    u32 N = g_ngf_c5_frame;
    if (g_ngf_sync_log) s2_flip(f);   /* w46 S2 (dev) */
    if (g_ngf_only) { if (g_c5_done || !N) ngf_only_trip(NO_NO_FRAME, "NGF executes only the C5 frame window; continuous execution is M10 / M11");   /* w46 M9 */
        u32 K_ = g_ngf_c5_frames ? g_ngf_c5_frames : 1; if (f + C5_LEAD < (u64)N - K_ + 1) g_no_flips_pre++; }
    u32 K = g_ngf_c5_frames ? g_ngf_c5_frames : 1; if (K + C5_LEAD > N) K = N > C5_LEAD ? N - C5_LEAD : 1;
    if (g_c5_open0) K = N;   /* w46 M8 item 2 (--ngf-c5-open0, dev, OFF; --ngf-only --ngf-s3 only): recording was opened at install (s3_install, before the first submit), so F0 = 1: no lead needed */
    u64 F0 = (u64)N - K + 1;   /* w60_124 (--ngf-c5-frames K): frames F0 .. N all execute on NGF, only N is read back */
    u32 tsf = __atomic_exchange_n(&g_c5_tsf, 0, __ATOMIC_RELAXED);
    if (g_ngf_c5_ftess && f + C5_LEAD == F0 && !tsf && g_c5_tdef < 3000) { g_ngf_c5_frame++; g_c5_tdef++; return; }   /* w60_190e (dev): defer the window until a flip with tessellated draws (game timing varies run to run) */
    if (g_ngf_c5_ftess && f + C5_LEAD == F0 && g_c5_tdef) { say("  NGF C5 (--ngf-c5-frame-tess): window deferred "); say_dec((i64)g_c5_tdef); say(" flips to frame "); say_dec((i64)N); say(tsf ? " (tessellated draws in the flip before)\n" : " (limit reached, no tessellated draws)\n"); g_c5_tdef = 0; }
    if (g_ngf_p1cr) c5_p1_sweep(0);   /* P1c-R: deferred destroys / purges whose epoch left the window */
    int cap = __atomic_load_n(&g_c5_cap, __ATOMIC_ACQUIRE) == 1; g_c5_fl = f;
    if (cap) { c5_lock(); g_c5_ep++; g_c5_eps[g_c5_ep & 63] = g_c5_vh; __atomic_store_n(&g_nm_tud0, g_c5_tudn, __ATOMIC_RELAXED);   /* w60_254 R29 */
        { u32 *q = g_c5_snp[g_c5_ep & 63]; q[0] = g_c5_xseq; q[1] = g_c5_bseq; q[2] = g_c5_dseq; q[3] = g_c5_aseq; }   /* w60_215: table positions at the start of this epoch */
        c5_unlock(); }
    if (f + 1 == F0 && cap) { c5_lock(); g_rf_xep = g_c5_ep; c5_unlock(); __atomic_store_n(&g_c5_sub, 1, __ATOMIC_RELEASE); return; }   /* w60_254 R30: submissions from this epoch on are executed by the next flips */
    w50_ev(23, f, 0);   /* w50 TIMELINE: before the frame's c5_execute */
    if (f >= F0 && f < N && cap) { g_c5_fin = 0; c5_execute(disp); g_c5_fin = 1;
        if (g_c5_ep > C5_LEAD + 1 && (!g_ngf_async || c5_async_ok())) { u64 e = g_c5_ep - C5_LEAD - 1; if (g_n269_ce >= 2) { u64 m_ = __atomic_exchange_n(&g_n273_minep, ~0ull, __ATOMIC_RELAXED); g_n273_adv[0]++; if (m_ < e) { e = m_; g_n273_adv[1]++; } }   /* n273 L2SAFE: never free a range that a record executed since the last advance (possibly still on the GPU) reads */ c5_lock(); if (e > g_c5_fep) { if (g_ngf_async) { u32 s = g_c5_aser[e & 63]; g_c5_adv++; if (s && (int)(udr_marker_done(g_nr_vk) - s) < 0) g_c5_prem++; }   /* w46_4 audit: epoch e complete on the GPU? */
            if (g_c5_eps[e & 63] > g_c5_vt) g_c5_vt = g_c5_eps[e & 63]; g_c5_fep = e; } c5_unlock(); }   /* w60_127: after FLUSH, copies of flips before e are free; w46_3: with --ngf-async only after the GPU completed the previous epoch (w60_254 R30: never behind an early tail) */
        { c5_lock(); nm_rf_adv_l(udr_marker_done(g_nr_vk)); c5_unlock(); }   /* w60_254 R30 (--ngf-c5-ringfix; no-op when off): epochs already resolved and complete */
        return; }
    if (f == N && cap) {
        __atomic_store_n(&g_c5_cap, 0, __ATOMIC_RELEASE); __atomic_store_n(&g_ngf_c5_win, 0, __ATOMIC_RELEASE); __atomic_store_n(&g_c5_sub, 0, __ATOMIC_RELEASE); g_c5_done = 1;
        c5_execute(disp);
        if (g_ngf_async) { say("  NGF C5 P2 S1 reclaim gate (--ngf-async): ready "); say_dec((i64)g_c5_agok); say(", waited "); say_dec((i64)g_c5_agw); say(" ("); say_dec((i64)g_c5_agw_ms); say(" ms), timeouts "); say_dec((i64)g_c5_agto);
            say("; w46_4 audit: ring-tail advances "); say_dec((i64)g_c5_adv); say(", premature (epoch not complete on the GPU) "); say_dec((i64)g_c5_prem); say("\n"); }   /* w46_3 */
        if (g_wts_on && g_ngf_mem == 1 && g_ngf_mem_wt) wts_unsub(1);   /* w60_233: ngf_mem no longer asks after its window */
        return;
    }
    if (f + C5_LEAD == F0) {
        if (!g_c5_ring) { g_c5_ring = c5_new_id(); if (!g_c5_ring) { say("  NGF C5: no resource id for the ring\n"); g_c5_done = 1; return; }
            w46_size_decide();   /* w60_259 B / w60_263: before the ring exists; w46_m9_4c: = if (tier) c5_tier_decide(); else if (budget) c5_budget_decide(); shared with s3_open0 (ngf_s3.c) */
            c5_ring_create(); w47_gd_setup();
            UdrBufferFill bf; h_memset(&bf, 0, sizeof bf); bf.buffer = g_c5_ring; bf.bytes = C5_ALIGN; c5_emit_rec(UDR_OP_BUFFER_FILL, &bf, sizeof bf);
            if (g_ngf_c5_dimg && !g_c5_dimg) { g_c5_dimg = c5_new_id(); if (g_c5_dimg) { UdrImageCreate dc; h_memset(&dc, 0, sizeof dc); dc.id = g_c5_dimg; dc.type = UDR_IMG_2D; dc.format = UDR_FMT_R8G8B8A8_UNORM; dc.width = 4; dc.height = 4; dc.depth_or_layers = 1; dc.mips = 1; dc.usage = UDR_USE_SAMPLED | UDR_USE_TRANSFER;   /* w46_m9_18 */
                c5_emit_rec(UDR_OP_IMAGE_CREATE, &dc, sizeof dc); UdrImageClear dz; h_memset(&dz, 0, sizeof dz); dz.image = g_c5_dimg; c5_emit_rec(UDR_OP_IMAGE_CLEAR, &dz, sizeof dz); } }
            if (g_ngf_c5_append) { g_c5_ctr = c5_new_id(); if (g_c5_ctr) { UdrBufferCreate cc = {g_c5_ctr, UDR_BUF_STORAGE | UDR_BUF_TRANSFER, C5_CTR_BYTES}; c5_emit_rec(UDR_OP_BUFFER_CREATE, &cc, sizeof cc);   /* w60_163 */
                UdrBufferFill cf; h_memset(&cf, 0, sizeof cf); cf.buffer = g_c5_ctr; cf.bytes = C5_CTR_BYTES; c5_emit_rec(UDR_OP_BUFFER_FILL, &cf, sizeof cf); } }
            g_c5_stage = c5_new_id(); if (g_c5_stage) { UdrBufferCreate sc = {g_c5_stage, UDR_BUF_TRANSFER, C5_STAGE_BYTES}; c5_emit_rec(UDR_OP_BUFFER_CREATE, &sc, sizeof sc); } }
        g_w50_px.act = 0;   /* n216 PROGEXEC: window reset */
        c5_lock(); g_c5_nx = g_c5_nb = g_c5_nord = g_c5_ndg = 0; g_c5_nalt = 0;
        g_c5_xseq = g_c5_bseq = g_c5_dseq = g_c5_aseq = 0; g_c5_xfl = g_c5_bfl = g_c5_dfl = g_c5_afl = 0; g_c5_fle = g_c5_ep; h_memset(g_c5_snp, 0, sizeof g_c5_snp);   /* w60_215 */
        g_c5_nxlw = 0; g_c5_nwr = 0; g_w47_wfgen++; g_w50_tcgen++; g_c5_ring_used = C5_ALIGN; g_c5_perm = C5_ALIGN; nm_reset(); g_c5_vh = g_c5_vt = 0; g_c5_fep = 0; g_c5_ring_peak = 0; g_c5_eps[g_c5_ep & 63] = 0; h_memset(g_c5_dd, 0, (u64)C5_DD_N * sizeof(C5Dd)); g_c5_nbk = 0; g_c5_bktop = 0; g_c5_bkpeak = 0; g_c5_ndw = 0; h_memset(g_c5_bkh, 0, sizeof g_c5_bkh); h_memset(g_c5_bkt, 0, sizeof g_c5_bkt); h_memset(g_c5_bkc, 0, sizeof g_c5_bkc); h_memset(g_c5_bkn, 0, sizeof g_c5_bkn);
        if (g_ngf_c5_bulkmin >= 4 && g_ngf_c5_bulkmin <= 64 && !(g_ngf_c5_bulkmin & (g_ngf_c5_bulkmin - 1))) g_c5_bkmin = (u64)g_ngf_c5_bulkmin << 10; if (g_ngf_p1cr) c5_p1_reset(); c5_unlock(); w47_rk_gbump();   /* w47 RCACHE: C5 tables reset */
        if (g_w47_im) w47_im_reset();   /* w47 IMMUT HOOK (one line, --ngf-c5-immut, dev, OFF): its table and pool reset with the ring */
        __atomic_store_n(&g_c5_cap, 1, __ATOMIC_RELEASE); __atomic_store_n(&g_ngf_c5_win, 1, __ATOMIC_RELEASE);   /* w60_152: cepay only inside the window */
        say("  NGF C5: recording from flip "); say_dec((i64)f); say(" for frame "); say_dec((i64)N); if (K > 1) { say(" (frames "); say_dec((i64)F0); say(".."); say_dec((i64)N); say(" on NGF)"); } say("\n");
    }
}
/* the readbacks (backend thread): a BMP in the captures folder + what the pixels hold */
static float c5_half(u32 h) { u32 e = (h >> 10) & 31, m = h & 1023; float v = e == 0 ? (float)m / 16777216.0f : e == 31 ? 65504.0f : (float)(1024 + m) * (float)(1u << e) / 33554432.0f; return (h & 0x8000) ? -v : v; }
static u8 c5_u8f(float v) { v = v < 0 ? 0 : v > 1 ? 1 : v; return (u8)(v * 255.0f + 0.5f); }
static void c5_px_rgb(u32 fmt, u32 bpp, const u8 *q, u8 *r, u8 *g, u8 *b) {
    if (fmt == UDR_FMT_B8G8R8A8_UNORM || fmt == UDR_FMT_B8G8R8A8_SRGB) { *b = q[0]; *g = q[1]; *r = q[2]; }
    else if (fmt == UDR_FMT_A2B10G10R10_UNORM) { u32 c; mem_copy(&c, q, 4); *r = (u8)((c & 0x3FF) >> 2); *g = (u8)(((c >> 10) & 0x3FF) >> 2); *b = (u8)(((c >> 20) & 0x3FF) >> 2); }
    else if (fmt == UDR_FMT_R16G16B16A16_FLOAT) { u16 c[4]; mem_copy(c, q, 8); *r = c5_u8f(c5_half(c[0])); *g = c5_u8f(c5_half(c[1])); *b = c5_u8f(c5_half(c[2])); }
    else if (fmt == UDR_FMT_R16_FLOAT || fmt == UDR_FMT_R16G16_FLOAT) { u16 c[2] = {0, 0}; mem_copy(c, q, bpp); *r = c5_u8f(c5_half(c[0])); *g = bpp > 2 ? c5_u8f(c5_half(c[1])) : *r; *b = bpp > 2 ? 0 : *r; }
    else if (bpp == 1) { *r = *g = *b = q[0]; }
    else { *r = q[0]; *g = bpp > 1 ? q[1] : 0; *b = bpp > 2 ? q[2] : 0; }
}
static void c5_solo_path(char *p, u32 cap, u32 i, int t, u32 j, const char *ext) {
    Sb sb = {p, 0, cap}; char d[24]; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_frame_"); fmt_dec(d, g_ngf_c5_frame); sb_s(&sb, d); sb_s(&sb, "_solo"); fmt_dec(d, i); sb_s(&sb, d);
    if (t) { sb_s(&sb, t == 2 ? "_m" : "_t"); fmt_dec(d, j); sb_s(&sb, d); } sb_s(&sb, ext);
}
static int c5_bmp32(const char *p, u32 w, u32 h, const u8 *bgra);
/* w60_190d diag: a depth target around a run of tessellated draws (D32 float first plane): range, and after the run the pixels the
   run changed (count + bounding box) and a BMP (changed pixels white over the depth in grey) */
static float *g_c5_tdb; static u32 g_c5_tdbw, g_c5_tdbh;
static void c5_tdep_rb(u32 i, u32 w, u32 h, u32 fmt, const void *px, u64 bytes) {
    u32 run = i / 2, post = i & 1; u64 n = (u64)w * h;
    say("  NGF C5 tess depth run "); say_dec((i64)run); say(post ? " after" : " before"); say(" (to order "); say_dec((i64)g_c5_tdr_o[run < C5_TDEP_N ? run : 0]); say("): ");
    say_dec((i64)w); say("x"); say_dec((i64)h); say(" format "); say_dec((i64)fmt);
    int d16 = fmt == UDR_FMT_D16_UNORM;   /* w60_190f: D16 (shadow maps) converted to float */
    if (!px || !n || bytes < n * (d16 ? 2 : 4) || !(d16 || fmt == UDR_FMT_D32_FLOAT || fmt == UDR_FMT_D32_FLOAT_S8_UINT)) { say(" (not a depth plane: skipped)\n"); return; }
    static float *s_cv; static u64 s_cvn;
    if (d16) { if (s_cvn < n) { free(s_cv); s_cv = (float *)malloc(n * 4); s_cvn = s_cv ? n : 0; } if (!s_cv) { say(" (no memory)\n"); return; }
        for (u64 q = 0; q < n; q++) s_cv[q] = (float)((const u16 *)px)[q] * (1.0f / 65535.0f); px = s_cv; }
    const float *d = (const float *)px; float mn = 1e30f, mx = -1e30f; u64 nan = 0;
    for (u64 q = 0; q < n; q++) { float v = d[q]; if (v != v) { nan++; continue; } if (v < mn) mn = v; if (v > mx) mx = v; }
    say(" depth x1e6 "); say_dec((i64)(mn * 1e6f)); say(".."); say_dec((i64)(mx * 1e6f)); say(" NaN "); say_dec((i64)nan);
    if (!post) { free(g_c5_tdb); g_c5_tdb = (float *)malloc(n * 4); if (g_c5_tdb) { mem_copy(g_c5_tdb, d, n * 4); g_c5_tdbw = w; g_c5_tdbh = h; } say("\n"); return; }
    if (!g_c5_tdb || g_c5_tdbw != w || g_c5_tdbh != h) { say(" (no before image)\n"); return; }
    u64 ch = 0; u32 x0 = w, y0 = h, x1 = 0, y1 = 0; u8 *o = (u8 *)malloc(n * 4);
    for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) { u64 q = (u64)y * w + x; int c = d[q] != g_c5_tdb[q];
        if (c) { ch++; if (x < x0) x0 = x; if (y < y0) y0 = y; if (x > x1) x1 = x; if (y > y1) y1 = y; }
        if (o) { float v = d[q]; u8 gl = (u8)(v != v ? 0 : v < 0 ? 0 : v > 1 ? 255 : (u32)(v * 255.0f)); u8 *p = o + ((u64)(h - 1 - y) * w + x) * 4; p[0] = c ? 255 : gl; p[1] = c ? 255 : gl; p[2] = c ? 255 : gl; p[3] = 255; } }
    say(" changed "); say_dec((i64)ch); if (ch) { say(" bbox "); say_dec((i64)x0); say(","); say_dec((i64)y0); say(".."); say_dec((i64)x1); say(","); say_dec((i64)y1); }
    if (o) { char p[600], dd[24]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_tess_depth_run"); fmt_hex(dd, run); sb_s(&sb, dd); sb_s(&sb, ".bmp");
        if (c5_bmp32(p, w, h, o)) { say(" -> "); say(p); } free(o); }   /* (c5_bmp32 rows: written as the solo BMPs) */
    say("\n");
}
static int c5_bmp32(const char *p, u32 w, u32 h, const u8 *bgra) {
    void *f = plat_open_write(p); if (!f) return 0;
    u8 hd[54]; h_memset(hd, 0, sizeof hd); hd[0] = 'B'; hd[1] = 'M'; u32 sz = 54 + w * h * 4;
    mem_copy(hd + 2, &sz, 4); u32 v = 54; mem_copy(hd + 10, &v, 4); v = 40; mem_copy(hd + 14, &v, 4); mem_copy(hd + 18, &w, 4); i32 nh = -(i32)h; mem_copy(hd + 22, &nh, 4);
    u16 one = 1, b32 = 32; mem_copy(hd + 26, &one, 2); mem_copy(hd + 28, &b32, 2); v = w * h * 4; mem_copy(hd + 34, &v, 4);
    plat_write_bin(f, hd, 54); plat_write_bin(f, bgra, (u64)w * h * 4); plat_close(f); return 1;
}
static u8 *g_c5_so_pre; static u64 g_c5_so_pre_n;
/* w60_143: NaN / Inf counts per channel of a half-float image (R16F / RG16F / RGBA16F), for the solo before / after report */
static void c5_say_nan(const char *what, u32 fmt, const u8 *px, u64 n) {
    u32 nc = fmt == UDR_FMT_R16_FLOAT ? 1 : fmt == UDR_FMT_R16G16_FLOAT ? 2 : fmt == UDR_FMT_R16G16B16A16_FLOAT ? 4 : 0; if (!nc || !px) return;
    u64 nan[4] = {0, 0, 0, 0}, inf[4] = {0, 0, 0, 0};
    for (u64 q = 0; q < n; q++) for (u32 c = 0; c < nc; c++) { u32 v = (u32)px[(q * nc + c) * 2] | (u32)px[(q * nc + c) * 2 + 1] << 8;
        if ((v & 0x7C00) == 0x7C00) { if (v & 0x3FF) nan[c]++; else inf[c]++; } }
    say(", "); say(what); say(" NaN"); for (u32 c = 0; c < nc; c++) { say(" "); say_dec((i64)nan[c]); } say(" Inf"); for (u32 c = 0; c < nc; c++) { say(" "); say_dec((i64)inf[c]); }
}
static void c5_solo_rb(u32 tag, u32 w, u32 h, u32 fmt, const void *px, u64 bytes) {
    u32 bpp = udr_format_bytes(fmt); char p[300];
    if (tag >= C5_TAG_SOLOT) { u32 i = (tag - C5_TAG_SOLOT) / 16, j = (tag - C5_TAG_SOLOT) % 16;
        u64 hsh = 1469598103934665603ull; for (u64 q = 0; q < bytes; q++) hsh = (hsh ^ ((const u8 *)px)[q]) * 1099511628211ull;
        u32 mn = 255, mx = 0; for (u64 q = 0; q < bytes; q++) { u8 c = ((const u8 *)px)[q]; if (c < mn) mn = c; if (c > mx) mx = c; }
        say("  NGF C5 SOLO "); say_dec((i64)i); say(" texture "); say_dec((i64)j); say(" (binding "); say_dec((i64)g_c5_so_t[i][j]); say("): "); say_dec((i64)w); say("x"); say_dec((i64)h); say(" format "); say_dec((i64)fmt);
        say(" bytes "); say_dec((i64)bytes); say(" fnv "); c5_sayx(hsh); say(" byte range "); say_dec((i64)mn); say(".."); say_dec((i64)mx);
        c5_solo_path(p, sizeof p, i, 1, j, ".raw"); void *f = plat_open_write(p); if (f) { plat_write_bin(f, px, bytes); plat_close(f); say(" -> "); say(p); }
        if (bpp && bpp <= 8 && w && h && (u64)w * h * bpp <= bytes && (fmt < UDR_FMT_BC1_UNORM || fmt > UDR_FMT_BC7_SRGB)) { u8 *o = (u8 *)malloc((u64)w * h * 4);
            if (o) { for (u64 q = 0; q < (u64)w * h; q++) { u8 r, g, b; c5_px_rgb(fmt, bpp, (const u8 *)px + q * bpp, &r, &g, &b); o[q * 4] = b; o[q * 4 + 1] = g; o[q * 4 + 2] = r; o[q * 4 + 3] = 255; }
                c5_solo_path(p, sizeof p, i, 1, j, ".bmp"); if (c5_bmp32(p, w, h, o)) { say(" + "); say(p); } free(o); } }
        say("\n"); return; }
    u32 i = (tag - C5_TAG_SOLO) / 2, post = (tag - C5_TAG_SOLO) & 1;
    if (!post) { free(g_c5_so_pre); g_c5_so_pre = (u8 *)malloc(bytes); g_c5_so_pre_n = g_c5_so_pre ? bytes : 0; if (g_c5_so_pre) mem_copy(g_c5_so_pre, px, bytes);
        { c5_solo_path(p, sizeof p, i, 0, 0, "_pre.raw"); void *f = plat_open_write(p); if (f) { plat_write_bin(f, px, bytes); plat_close(f); } }   /* w60_149: the before-image, raw */
        return; }
    say("  NGF C5 SOLO "); say_dec((i64)i); say(" output: target "); say_dec((i64)w); say("x"); say_dec((i64)h); say(" format "); say_dec((i64)fmt);
    if (!bpp || !w || !h || (u64)w * h * bpp > bytes || g_c5_so_pre_n != bytes) { say(" - not compared (size / format / no before-image)\n"); return; }
    c5_say_nan("before", fmt, g_c5_so_pre, (u64)w * h); c5_say_nan("after", fmt, (const u8 *)px, (u64)w * h);
    { c5_solo_path(p, sizeof p, i, 0, 0, ".raw"); void *f = plat_open_write(p); if (f) { plat_write_bin(f, px, bytes); plat_close(f); } }   /* w60_143: the after-image, raw */
    u64 nch = 0; u32 x0 = w, y0 = h, x1 = 0, y1 = 0; u32 nd = 0; u8 dv[16][16]; u32 dn[16]; u64 fx = ~0ull;
    for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) { u64 o = ((u64)y * w + x) * bpp; const u8 *a = g_c5_so_pre + o, *c = (const u8 *)px + o; int ch = 0; for (u32 q = 0; q < bpp; q++) if (a[q] != c[q]) ch = 1;
        if (!ch) continue; nch++; if (x < x0) x0 = x; if (y < y0) y0 = y; if (x > x1) x1 = x; if (y > y1) y1 = y; if (fx == ~0ull) fx = o;
        u32 f2 = 16; for (u32 q = 0; q < nd; q++) { int eq = 1; for (u32 z = 0; z < bpp && z < 16; z++) if (dv[q][z] != c[z]) eq = 0; if (eq) { f2 = q; break; } }
        if (f2 < 16) dn[f2]++; else if (nd < 16) { for (u32 z = 0; z < bpp && z < 16; z++) dv[nd][z] = c[z]; dn[nd++] = 1; } }
    say(", changed texels "); say_dec((i64)nch); if (nch) { say(" in box "); say_dec((i64)x0); say(","); say_dec((i64)y0); say(".."); say_dec((i64)x1); say(","); say_dec((i64)y1);
        say(", distinct values "); say(nd >= 16 ? ">= 16" : ""); if (nd < 16) say_dec((i64)nd); say(", first:");
        for (u32 q = 0; q < nd && q < 4; q++) { say(" ["); for (u32 z = 0; z < bpp && z < 16; z++) { char t[20]; nsh_hex16(t, dv[q][z]); say(t + 14); } say(" x"); say_dec((i64)dn[q]); say("]"); } }
    u8 *o = (u8 *)malloc((u64)w * h * 4);
    if (o) { for (u64 q = 0; q < (u64)w * h; q++) { const u8 *a = g_c5_so_pre + q * bpp, *c = (const u8 *)px + q * bpp; int ch = 0; for (u32 z = 0; z < bpp; z++) if (a[z] != c[z]) ch = 1;
            u8 r = 255, g = 0, b = 255; if (ch) c5_px_rgb(fmt, bpp, c, &r, &g, &b); o[q * 4] = b; o[q * 4 + 1] = g; o[q * 4 + 2] = r; o[q * 4 + 3] = 255; }
        c5_solo_path(p, sizeof p, i, 0, 0, ".bmp"); if (c5_bmp32(p, w, h, o)) { say(" -> "); say(p); } free(o); }
    say("\n");
}
static float w50_f16(u32 h, u32 *inf) { u32 e = (h >> 10) & 31, m = h & 1023; if (e == 31) { (*inf)++; return 0; } union { u32 u; float f; } v;
    if (!e) return (float)m * (1.0f / 16777216.0f); v.u = ((h & 0x8000u) << 16) | ((e + 112) << 23) | (m << 13); return v.f; }
static float w50_f11(u32 x, u32 mb, u32 *inf) { u32 e = (x >> mb) & 31, m = x & ((1u << mb) - 1); if (e == 31) { (*inf)++; return 0; } union { u32 u; float f; } v;
    if (!e) return (float)m / (float)(1u << mb) * (1.0f / 16384.0f); v.u = ((e + 112) << 23) | (m << (23 - mb)); return v.f; }
/* n434 FRING: once per flip the game's two 32x8 exposure targets (menu addresses) are read; when their mean jumps (> 0.3 and > 20 x the last
   value) the ring's slots of the last 8 flips are summarised, one line per pass in execution order (at most 3 dumps). */
static void n434_check(void) {
    static float prev; float v = 0; u32 inf = 0;
    for (u32 t = 0; t < 2; t++) { u64 b = t ? 0x24f572900ull : 0x24f572700ull; if (!mem_ok(b, 16)) continue; float s = 0; for (u32 i = 0; i < 8; i++) s += w50_f16(((const u16 *)b)[i], &inf); s /= 8; if (s > v) v = s; }
    float p = prev; prev = v; const u8 *map = (const u8 *)udr_fring_map;
    if (!(v > 0.3f && p > 0.0f && v > 20.0f * p) || !map || g_n434_dumps >= 3) return;
    g_n434_dumps++; say("  n434 FRING SPIKE at flip "); say_dec((i64)g_c5_fl); say(" exposure_x1000 "); say_dec((i64)(v * 1000)); say(" before "); say_dec((i64)(p * 1000)); say("\n");
    u32 k = g_n434_k, n = k < 2048 ? k : 2048;
    for (u32 z = k - n; z != k; z++) { u32 q = z & 2047; if (g_n434_m[q].fl + 8 < g_c5_fl) continue;
        u32 w = udr_fring_info[q][0], h = udr_fring_info[q][1], fmt = udr_fring_info[q][2]; if (!w) continue;
        u32 bpp = udr_format_bytes(fmt); int hf = fmt == UDR_FMT_R16G16B16A16_FLOAT, rf = fmt == UDR_FMT_R11G11B10_FLOAT; if (!hf && !rf && bpp != 4) continue;
        const u8 *s = map + (u64)q * 48 * 27 * 8; double sum = 0; float mx = 0; u32 hot = 0, one = 0, nan = 0;
        for (u32 i = 0; i < 48 * 27; i++, s += bpp) { float r, g, b;
            if (hf) { const u16 *t = (const u16 *)s; r = w50_f16(t[0], &nan); g = w50_f16(t[1], &nan); b = w50_f16(t[2], &nan); }
            else if (rf) { u32 x = *(const u32 *)s; r = w50_f11(x & 0x7FF, 6, &nan); g = w50_f11((x >> 11) & 0x7FF, 6, &nan); b = w50_f11(x >> 22, 5, &nan); }
            else { r = s[0] / 255.0f; g = s[1] / 255.0f; b = s[2] / 255.0f; }
            float l = 0.2126f * r + 0.7152f * g + 0.0722f * b; sum += l; if (l > mx) mx = l; hot += l > 4.0f; one += l > 0.9f; }
        char t[20]; say("  n434 FR flip "); say_dec((i64)g_n434_m[q].fl); say(" slot "); say_dec((i64)z); say(" draws "); say_dec((i64)g_n434_m[q].nd); say(" img "); say_dec((i64)g_n434_m[q].id); say(" "); say_dec(w); say("x"); say_dec(h); say(" fmt "); say_dec(fmt);
        say(" mean "); say_dec((i64)(sum * 1000 / 1296)); say(" max "); say_dec((i64)(mx * 1000)); say(" hot4 "); say_dec(hot); say(" bright "); say_dec(one); say(" nan "); say_dec(nan);
        nsh_hex16(t, g_n434_m[q].vs); say(" vs "); say(t + 6); nsh_hex16(t, g_n434_m[q].ps); say(" ps "); say(t + 6); say("\n"); }
}
static void w50_plumd_rb(u32 q, u32 w, u32 h, u32 fmt, const void *px, u64 bytes) {   /* w50 PLUMD (dev) */
    u32 bpp = udr_format_bytes(fmt); char t[20];
    say("  w50 PLUMD flip "); say_dec((i64)g_w50_plum_fl[q]); say(" pass "); say_dec((i64)g_w50_plum_ps[q]); nsh_hex16(t, g_w50_plum_dp[q]); say(" dep 0x"); say(t + 8); say(" "); say_dec(w); say("x"); say_dec(h); say(" fmt "); say_dec(fmt);
    if (!bpp || (u64)w * h * bpp > bytes || (bpp != 4 && bpp != 2 && bpp != 8)) { say(" (not read)\n"); return; }
    double sum = 0; u32 n = 0, z0 = 0, z1 = 0, mid = 0;
    for (u32 y = 0; y < h; y += 4) for (u32 x = 0; x < w; x += 4) { const u8 *s = (const u8 *)px + ((u64)y * w + x) * bpp; float v;
        if ((bpp == 4 && (fmt == UDR_FMT_D32_FLOAT || fmt == UDR_FMT_D32_FLOAT_S8_UINT)) || bpp == 8) { union { u32 u; float f; } c; c.u = *(const u32 *)s; v = c.f; }   /* w1 F2: the depth aspect of D32_S8 is 4-byte float (was decoded as a 24-bit integer) */
        else if (bpp == 4) v = (float)(*(const u32 *)s & 0xFFFFFFu) / 16777215.0f; else v = *(const u16 *)s / 65535.0f;
        if (!(v >= 0.0f && v <= 1.0f)) v = 1.0f; sum += v; n++; if (v == 0.0f) z0++; else if (v == 1.0f) z1++; else mid++; }
    say(" mean_x1e6 "); say_dec(n ? (i64)(sum * 1e6 / n) : 0); say(" zero_pm "); say_dec(n ? (i64)((u64)z0 * 1000 / n) : 0); say(" one_pm "); say_dec(n ? (i64)((u64)z1 * 1000 / n) : 0); say(" lastps "); nsh_hex16(t, g_w50_plum_ps_[q]); say(t + 7); say("\n"); }
static void w50_plum_rb(u32 q, u32 w, u32 h, u32 fmt, const void *px, u64 bytes) {
    u32 bpp = udr_format_bytes(fmt); if (w < 480 || !bpp || (u64)w * h * bpp > bytes) return;
    int hf = fmt == UDR_FMT_R16G16B16A16_FLOAT, rf = fmt == UDR_FMT_R11G11B10_FLOAT, u8f = bpp == 4 && !rf && fmt != UDR_FMT_R32_FLOAT && fmt != UDR_FMT_R16G16_FLOAT && fmt != UDR_FMT_R32_UINT;
    if (!hf && !rf && !u8f) return;
    double sum = 0, gsum[64]; float mx = 0; u32 n = 0, inf = 0, hot = 0, gn[64]; for (u32 i = 0; i < 64; i++) { gsum[i] = 0; gn[i] = 0; }
    for (u32 y = 0; y < h; y += 4) for (u32 x = 0; x < w; x += 4) { const u8 *s = (const u8 *)px + ((u64)y * w + x) * bpp; float r, g, b;
        if (hf) { const u16 *t = (const u16 *)s; r = w50_f16(t[0], &inf); g = w50_f16(t[1], &inf); b = w50_f16(t[2], &inf); }
        else if (rf) { u32 v = *(const u32 *)s; r = w50_f11(v & 0x7FF, 6, &inf); g = w50_f11((v >> 11) & 0x7FF, 6, &inf); b = w50_f11(v >> 22, 5, &inf); }
        else { r = s[0] / 255.0f; g = s[1] / 255.0f; b = s[2] / 255.0f; }
        float l = 0.2126f * r + 0.7152f * g + 0.0722f * b; sum += l; if (l > mx) mx = l; if (l > 16.0f) hot++; n++;
        { u32 gi = (y * 8 / h) * 8 + (x * 8 / w); gsum[gi] += l < 64.0f ? l : 64.0f; gn[gi]++; } }   /* w50 GRID: 8 x 8 cell means (first-divergence localisation; same cells as E6XC) */
    char t[20]; nsh_hex16(t, g_w50_plum_id[q]);
    if (hf && hot > 2000 && g_w50_fld_ps && g_w50_plum_ps_[q] == g_w50_fld_ps) w50_fb_dump(g_w50_plum_fl[q]);   /* w50 FLDUMP: an exploding pass of the FLDRAW shader */
    say("  w50 PLUM flip "); say_dec((i64)g_w50_plum_fl[q]); say(" pass "); say_dec((i64)g_w50_plum_ps[q]); say(" draws "); say_dec((i64)g_w50_plum_nd[q]); say(" id 0x"); say(t);
    say(" "); say_dec(w); say("x"); say_dec(h); say(" fmt "); say_dec(fmt); say(" mean_x1000 "); say_dec(n ? (i64)(sum * 1000.0 / n) : 0); say(" max_x1000 "); say_dec((i64)(mx * 1000.0f));
    say(" hot "); say_dec((i64)hot); say(" inf "); say_dec((i64)inf); nsh_hex16(t, g_w50_plum_vs_[q]); say(" lastvs 0x"); say(t); nsh_hex16(t, g_w50_plum_ps_[q]); say(" lastps 0x"); say(t); nsh_hex16(t, g_w50_plum_dp[q]); say(" dep 0x"); say(t + 8); say(" dload "); say_dec(g_w50_plum_dl[q]); say(" grid"); for (u32 i = 0; i < 64; i++) { say(i ? "." : " "); say_dec(gn[i] ? (i64)(gsum[i] * 1000.0 / gn[i]) : -1); }
    { u64 ga = 0, sf_ = 0, tb_ = 0; u32 v_[8]; if (!ngf_res_img_info(g_w50_plum_id[q], &sf_, &ga, &tb_, v_)) for (u32 k = 0; k < g_c5_nca; k++) if (g_c5_ca[k].id == g_w50_plum_id[q]) { ga = g_c5_ca[k].base; break; }   /* w50 XC: the target's game address (registry image, else C5 alias base) */
      nsh_hex16(t, ga); say(" ga 0x"); say(t); }
    say("\n"); }
static void w50_fli_rb(u32 q, u32 w, u32 h, u32 fmt, const void *px, u64 bytes) {
    u32 bpp = udr_format_bytes(fmt); if (!bpp || (u64)w * h * bpp > bytes) { say("  w50 FLIMG unsupported\n"); return; }
    int f32 = fmt == UDR_FMT_R32_FLOAT || fmt == UDR_FMT_R32G32_FLOAT || fmt == UDR_FMT_R32G32B32A32_FLOAT || fmt == UDR_FMT_D32_FLOAT, f16 = fmt == UDR_FMT_R16_FLOAT || fmt == UDR_FMT_R16G16_FLOAT || fmt == UDR_FMT_R16G16B16A16_FLOAT;
    double sum = 0; float mx = 0; u32 n = 0, inf = 0, nz = 0;
    for (u32 y = 0; y < h; y += 2) for (u32 x = 0; x < w; x += 2) { const u8 *s = (const u8 *)px + ((u64)y * w + x) * bpp; float v; u32 i0 = inf;
        if (f32) { u32 u = *(const u32 *)s; if (((u >> 23) & 255) == 255) { inf++; v = 0; } else { union { u32 u; float f; } c; c.u = u & 0x7FFFFFFFu; v = c.f; } }
        else if (f16) v = w50_f16(*(const u16 *)s, &inf); else if (fmt == UDR_FMT_R11G11B10_FLOAT) v = w50_f11(*(const u32 *)s & 0x7FF, 6, &inf); else v = s[0] / 255.0f;
        (void)i0; if (v < 0) v = -v; sum += v; if (v > mx) mx = v; if (v != 0) nz++; n++; }
    w50_fb_put(g_w50_fli_tfl[q], g_w50_fli_tbd[q], w, h, fmt, px, (u64)w * h * bpp);   /* w50 FLDUMP */
    say("  w50 FLIMG flip "); say_dec((i64)g_w50_fli_tfl[q]); say(" b"); say_dec(g_w50_fli_tbd[q]); say(" "); say_dec(w); say("x"); say_dec(h); say(" fmt "); say_dec(fmt);
    say(" ch0 mean_x1000 "); say_dec(n ? (i64)(sum * 1000.0 / n) : 0); say(" max_x1000 "); say_dec((i64)(mx > 1e15f ? 1e18 : mx * 1000.0f)); say(" nonfinite "); say_dec(inf); say(" nz_pm "); say_dec(n ? (i64)((u64)nz * 1000 / n) : 0); say("\n"); }
static void w50_lc_rb(u32 q, const void *px, u64 bytes) {
    u32 n = g_w50_lc_n[q]; const u32 *g = (const u32 *)g_w50_lc_g[q], *v = (const u32 *)px; char t[20];
    say("  w50 LIGHTCMP flip "); say_dec((i64)g_w50_lc_fl[q]); nsh_hex16(t, g_w50_lc_pss[q]); say(" ps "); say(t + 7); say(" b"); say_dec(g_w50_lc_bd[q]); say(" piece@"); say_dec(g_w50_lc_po[q]); say(" bytes "); say_dec(n);
    if (bytes < n) { say(" SHORT\n"); return; }
    u32 nd = 0, first = ~0u; for (u32 k = 0; k < n / 4; k++) if (g[k] != v[k]) { nd++; if (first == ~0u) first = k; }
    say(nd ? " DIFF dwords " : " same"); if (nd) { say_dec(nd); say(" first "); say_dec(first); say(" gpu/game:"); for (u32 k = first; k < n / 4 && k < first + 8; k++) { nsh_hex16(t, v[k]); say(" "); say(t + 8); say("/"); nsh_hex16(t, g[k]); say(t + 8); } }
    say("\n"); }
static void w50_lca_rb_(u32 q, const void *px, u64 bytes);
static void w50_lca_rb(u32 q, const void *px, u64 bytes) { if (!__atomic_load_n(&g_w50_lca_own[q], __ATOMIC_ACQUIRE)) { g_w50_lca_stray++; return; } w50_lca_rb_(q, px, bytes); __atomic_store_n(&g_w50_lca_own[q], 0, __ATOMIC_RELEASE); }
static void w50_lca_rb_(u32 q, const void *px, u64 bytes) {
    u32 n = g_w50_lca_n[q]; const u32 *g = (const u32 *)(g_w50_lca_g + (u64)q * 4096), *v = (const u32 *)px; char t[20];
    if (g_w50_lca_sumfl != g_w50_lca_fl[q]) { if (g_w50_lca_sumfl != ~0u) { say("  w50 ALLCMP sum flip "); say_dec((i64)g_w50_lca_sumfl); say(" compared "); say_dec(g_w50_lca_cmp); say(" diff "); say_dec(g_w50_lca_dif); say(" dropped "); say_dec(g_w50_lca_drop); say(" | n243 slot-busy skips "); say_dec((i64)g_w50_lca_busy); say(" stray "); say_dec((i64)g_w50_lca_stray); say("\n"); }
        g_w50_lca_sumfl = g_w50_lca_fl[q]; g_w50_lca_cmp = g_w50_lca_dif = g_w50_lca_drop = 0; }
    g_w50_lca_cmp++; if (bytes < n) return;
    u32 nd = 0, first = ~0u; for (u32 k = 0; k < n / 4; k++) if (g[k] != v[k]) { nd++; if (first == ~0u) first = k; }
    if (!nd) return; g_w50_lca_dif++;
    say("  w50 ALLCMP flip "); say_dec((i64)g_w50_lca_fl[q]); nsh_hex16(t, g_w50_lca_ps[q]); say(" ps "); say(t + 7); say(" b"); say_dec(g_w50_lca_bd[q]); nsh_hex16(t, g_w50_lca_ad[q]); say(" a "); say(t + 4); say(" bytes "); say_dec(n);
    say(" DIFF dwords "); say_dec(nd); say(" first "); say_dec(first); say(" gpu/game:"); for (u32 k = first; k < n / 4 && k < first + 6; k++) { nsh_hex16(t, v[k]); say(" "); say(t + 8); say("/"); nsh_hex16(t, g[k]); say(t + 8); } say("\n"); }
static void w50_lcb_rb_(u32 q, const void *px, u64 bytes);
static void w50_lcb_rb(u32 q, const void *px, u64 bytes) { if (!__atomic_load_n(&g_w50_lcb_own[q], __ATOMIC_ACQUIRE)) { g_w50_lca_stray++; return; } w50_lcb_rb_(q, px, bytes); __atomic_store_n(&g_w50_lcb_own[q], 0, __ATOMIC_RELEASE); }
static void w50_lcb_rb_(u32 q, const void *px, u64 bytes) {   /* w50 ALLCMP-BIG: one span piece, GPU copy at the pass end vs game bytes at execution */
    u32 n = g_w50_lcb_n[q]; const u32 *g = (const u32 *)(g_w50_lcb_g + ((u64)q << 16)), *v = (const u32 *)px; char t[20];
    if (bytes < n) return;
    u32 nd = 0, first = ~0u, pg[16], npg = 0; for (u32 k = 0; k < n / 4; k++) if (g[k] != v[k]) { nd++; if (first == ~0u) first = k; u32 p_ = (k * 4) >> 12; if (!npg || pg[npg - 1] != p_) { if (npg < 16) pg[npg++] = p_; } }
    say("  w50 ALLCMPB flip "); say_dec((i64)g_w50_lcb_fl[q]); nsh_hex16(t, g_w50_lcb_ad[q]); say(" a "); say(t + 4); nsh_hex16(t, g_w50_lcb_ps[q]); say(" ps "); say(t + 6); say(" bytes "); say_dec(n);
    if (!nd) { say(" same\n"); return; }
    say(" DIFF dwords "); say_dec(nd); say(" first "); say_dec(first); say(" pages"); for (u32 k = 0; k < npg; k++) { say(" "); say_dec(pg[k]); }
    say(" gpu/game:"); for (u32 k = first; k < n / 4 && k < first + 4; k++) { nsh_hex16(t, v[k]); say(" "); say(t + 8); say("/"); nsh_hex16(t, g[k]); say(t + 8); } say("\n"); }
#include "w50_shot.c"   /* w50 SHOT (dev, OFF): camera-cut / shot windows / shot ring */
#include "w1_diag.c"   /* w1 DIAG (dev, OFF): --ngf-diag-tiles / --ngf-diag-raw / --ngf-diag-draw */
static void ngf_c5_readback(u32 tag, u32 w, u32 h, u32 fmt, const void *px, u64 bytes) {
    if (tag >= W1D_TAG && tag < W1D_TAG + W1D_N) { w1d_rb(tag, w, h, fmt, px, bytes); return; }   /* w1 DIAG (dev) */
    if (tag >= W50_LCB_TAG && tag < W50_LCB_TAG + W50_LCB_N) { w50_lcb_rb(tag - W50_LCB_TAG, px, bytes); return; }   /* w50 ALLCMP-BIG (dev) */
    if (tag >= W50_LCA_TAG && tag < W50_LCA_TAG + W50_LCA_N) { w50_lca_rb(tag - W50_LCA_TAG, px, bytes); return; }   /* w50 ALLCMP (dev) */
    if (tag >= W50_LC_TAG && tag < W50_LC_TAG + 256) { w50_lc_rb(tag - W50_LC_TAG, px, bytes); return; }   /* w50 LIGHTCMP (dev) */
    if (tag >= W50_FLI_TAG && tag < W50_FLI_TAG + 2048) { w50_fli_rb(tag - W50_FLI_TAG, w, h, fmt, px, bytes); return; }   /* w50 FLDRAW (dev) */
    if (tag >= W50_PLUMD_TAG && tag < W50_PLUMD_TAG + W50_PLUM_N) { w50_plumd_rb(tag - W50_PLUMD_TAG, w, h, fmt, px, bytes); return; }   /* w50 PLUMD (dev) */
    if (tag >= W50_UIPRE_TAG && tag < W50_UIPRE_TAG + 64) { u32 bp_ = udr_format_bytes(fmt); if ((bp_ == 4 || bp_ == 8) && (u64)w * h * bp_ <= bytes) { u32 k_ = tag - W50_UIPRE_TAG, fl_ = (u32)g_c5_fl; while ((fl_ & 63) != k_) fl_--; w50_uipre_put(fl_, w, h, fmt, bp_, px); } return; }   /* w50 SHOT ui-pixels (dev) */
    if (tag >= W50_XC2_TAG && tag < W50_XC2_TAG + W50_XC2_N) { u32 q = tag - W50_XC2_TAG; u64 ga = 0, sf_ = 0, tb_ = 0; u32 v_[8];   /* w50 XC2 (dev) */
        if (!ngf_res_img_info(g_w50_xc2_id[q], &sf_, &ga, &tb_, v_)) { ga = 0; for (u32 k = 0; k < g_c5_nca; k++) if (g_c5_ca[k].id == g_w50_xc2_id[q]) { ga = g_c5_ca[k].base; break; } }
        if (!ga) for (u32 k = 0; k < g_c5_ntw; k++) if (g_c5_tw[k].id == g_w50_xc2_id[q]) { ga = g_c5_tw[k].base; break; }   /* depth twin */
        xc2_put(0, g_w50_xc2_fl[q], g_w50_xc2_ps[q], g_w50_xc2_nd[q], g_w50_xc2_sl[q], ga, g_w50_xc2_lp[q], g_w50_xc2_id[q], w, h, fmt, px, bytes); __atomic_store_n(&g_w50_xc2_bz[q], 0, __ATOMIC_RELEASE); return; }
    if (tag >= W50_PLUM_TAG && tag < W50_PLUM_TAG + W50_PLUM_N) { w50_plum_rb(tag - W50_PLUM_TAG, w, h, fmt, px, bytes); return; }   /* w50 PLUM (dev) */
    if (g_w47_ac && w47_ac_rb(tag, px, bytes)) return;   /* w47 G5 HOOK (one line, --ngf-c5-append-count, dev, OFF): its own tags */
    if ((g_ngf_rtrb | g_ngf_phash | g_ngf_bindrb | g_ngf_ddraw | g_ngf_gbuf | g_ngf_simg) && w46_rtrb_rb(tag, w, h, fmt, px, bytes)) return;   /* w46_m9_6 HOOK (one line, --ngf-rt-readback, dev, OFF): its own tags */
    u32 pk = 0;
    if (tag >= C5_TAG_SOLOM && tag < C5_TAG_SOLOM + 64) {   /* w60_153: a solo draw's colour target c after the draw: non-zero bytes per channel byte, raw file */
        u32 i = (tag - C5_TAG_SOLOM) / 8, c = (tag - C5_TAG_SOLOM) % 8, bpp = udr_format_bytes(fmt); char p[300]; u64 n = (u64)w * h, nzc[16] = {0}, nzt = 0;
        if (bpp && bpp <= 16 && n * bpp <= bytes) for (u64 q = 0; q < n; q++) { const u8 *s = (const u8 *)px + q * bpp; u32 any = 0; for (u32 z = 0; z < bpp; z++) if (s[z]) { nzc[z]++; any = 1; } if (any) nzt++; }
        say("  NGF C5 SOLO "); say_dec((i64)i); say(" MRT"); say_dec((i64)c); say(" after: "); say_dec((i64)w); say("x"); say_dec((i64)h); say(" format "); say_dec((i64)fmt);
        if (n) { say(", non-zero texels "); say_dec((i64)(nzt * 1000 / n)); say(" per mille, per byte"); for (u32 z = 0; z < bpp && z < 16; z++) { say(" "); say_dec((i64)(nzc[z] * 1000 / n)); } }
        c5_say_nan("after", fmt, (const u8 *)px, n);
        c5_solo_path(p, sizeof p, i, 2, c, ".raw"); void *f = plat_open_write(p); if (f) { plat_write_bin(f, px, bytes); plat_close(f); say(" -> "); say(p); }
        say("\n"); return; }
    if (tag >= C5_TAG_SOLO && tag < C5_TAG_SOLOT + 128) { c5_solo_rb(tag, w, h, fmt, px, bytes); return; }
    if (tag >= C5_TAG_TDEP && tag < C5_TAG_TDEP + 2 * C5_TDEP_N) { c5_tdep_rb(tag - C5_TAG_TDEP, w, h, fmt, px, bytes); return; }
    if (tag >= C5_TAG_PASS && tag < C5_TAG_PASS + C5_PRB_N) {   /* w60_120 timeline: one line per pass */
        u32 k = tag - C5_TAG_PASS, bpp = udr_format_bytes(fmt); u64 nz = 0, nc = 0, n = (u64)w * h, cb = bpp >= 4 ? bpp - bpp / 4 : bpp;   /* w60_128: nc = texels with a non-zero byte in the first 3/4 (RGB of RGBA formats) */
        if (bpp && n * bpp <= bytes) for (u64 i = 0; i < n; i++) { const u8 *q = (const u8 *)px + i * bpp; u32 any = 0, c3 = 0; for (u32 j = 0; j < bpp; j++) { any |= q[j]; if (j < cb) c3 |= q[j]; } if (any) nz++; if (c3) nc++; }
        char t[20]; nsh_hex16(t, g_c5_prb_id[k]);
        if (g_c5_prb_n[k] & 0x80000000u) { say("  NGF C5 dispatch at order "); say_dec((i64)(g_c5_prb_n[k] & 0x7FFFFFFFu)); say(": storage image 0 id 0x"); say(t); say(" "); say_dec(w); say("x"); say_dec(h); }
        else { say("  NGF C5 pass "); say_dec((i64)k + 1); say(": draws "); say_dec((i64)g_c5_prb_n[k]); say(", colour 0 id 0x"); say(t); say(" "); say_dec(w); say("x"); say_dec(h); }
        say(" format "); say_dec(fmt); say(", non-zero texels "); say_dec(n ? (i64)(nz * 1000 / n) : 0); say(" per mille, colour bytes non-zero "); say_dec(n ? (i64)(nc * 1000 / n) : 0); say("\n");
        static u32 s_nbmp;   /* w60_129: big colour passes also as BMPs (ngf_frame_N_pK.bmp), the first 40 */
        if (!(g_c5_prb_n[k] & 0x80000000u) && w >= 480 && s_nbmp < 40 && (bpp == 4 || bpp == 8) && fmt != UDR_FMT_R11G11B10_FLOAT && fmt != UDR_FMT_R32_FLOAT && fmt != UDR_FMT_R16G16_FLOAT && fmt != UDR_FMT_R32_UINT) {
            s_nbmp++; pk = k + 1; goto c5_bmp; }
        return; }
    c5_bmp:;
    int k = tag == C5_TAG_DISP ? 0 : 1, src = tag >= C5_TAG_SRC && tag < C5_TAG_SRC + 4 ? (int)(tag - C5_TAG_SRC) + 1 : 0; u32 bpp = udr_format_bytes(fmt);
    if (pk) { k = 1; src = 0; }
    u32 hsf = 0; if (tag >= C5_TAG_HSHOT && tag < C5_TAG_HSHOT + 256) { hsf = g_c5_hs_fl[tag - C5_TAG_HSHOT]; k = 1; src = 0; }   /* w46_4 */
    u32 psf = 0; if (tag >= C5_TAG_PSHOT && tag < C5_TAG_PSHOT + 256) { psf = g_c5_ps_fl[tag - C5_TAG_PSHOT]; k = 1; src = 0; pk = 0; }   /* w46 P3 M7: the development window's pixels */
    if (psf && g_w50_rk) { if ((bpp == 4 || bpp == 8) && (u64)w * h * bpp <= bytes) w50_ring_put(psf, w, h, fmt, bpp, px); if (!c5_ps_want_x(psf)) return; }   /* w50 SHOT RING (dev): kept in the ring; written only when a window asked for it too */
    int hsbad = 0; if (hsf) { u32 q = tag - C5_TAG_HSHOT; hsbad = !g_c5_hs_nd[q] && !g_c5_hs_na[q];   /* w46_4c provenance */
        say("  NGF C5: ngf_shot flip "); say_dec((i64)hsf); say(" provenance: NGF draws into the display image in this flip "); say_dec((i64)g_c5_hs_nd[q]);
        say(", into its alias copied by NGF "); say_dec((i64)g_c5_hs_na[q]); say(hsbad ? " - NOT RENDERED BY NGF IN THIS FLIP (saved as _NOTNGF, invalid for comparison)\n" : " - NGF-rendered\n"); }
    say(pk ? "    pass BMP:" : "  NGF C5: readback "); if (!pk) say(src ? "display draw source" : psf ? "present window (what reached it)" : hsf ? "history display buffer" : k ? "last colour target" : "display buffer"); say(" "); say_dec(w); say(" x "); say_dec(h); say(" format "); say_dec(fmt);
    if (!w || !h || (u64)w * h * bpp > bytes || (bpp != 4 && bpp != 8)) { say(" - not saved (unsupported size / format)\n"); return; }
    char p[300]; Sb sb = {p, 0, sizeof p}; char t[24]; sb_s(&sb, g_cap_dir); sb_s(&sb, (hsf || psf) ? "/ngf_shot_" : "/ngf_frame_"); fmt_dec(t, psf ? (u64)psf : hsf ? (u64)hsf : (u64)g_ngf_c5_frame); sb_s(&sb, t); if (psf) sb_s(&sb, g_ngf_c5_hshot ? "_win.bmp" : ".bmp"); else if (hsf) sb_s(&sb, hsbad ? "_NOTNGF.bmp" : ".bmp"); else if (pk) { sb_s(&sb, "_p"); fmt_dec(t, (u64)pk); sb_s(&sb, t); sb_s(&sb, ".bmp"); } else if (src) { sb_s(&sb, "_src"); fmt_dec(t, (u64)(src - 1)); sb_s(&sb, t); sb_s(&sb, ".bmp"); } else sb_s(&sb, k ? "_last.bmp" : g_c5_fbad ? "_NOTNGF.bmp" : ".bmp"); p[sb.n] = 0;   /* w46_4d */
    void *f = plat_open_write(p); if (!f) { say(" - could not open "); say(p); say("\n"); return; }
    u8 hd[54]; h_memset(hd, 0, sizeof hd); hd[0] = 'B'; hd[1] = 'M'; u32 sz = 54 + w * h * 4;
    mem_copy(hd + 2, &sz, 4); u32 v = 54; mem_copy(hd + 10, &v, 4); v = 40; mem_copy(hd + 14, &v, 4); mem_copy(hd + 18, &w, 4); i32 nh = -(i32)h; mem_copy(hd + 22, &nh, 4);
    u16 one = 1, b32 = 32; mem_copy(hd + 26, &one, 2); mem_copy(hd + 28, &b32, 2); v = w * h * 4; mem_copy(hd + 34, &v, 4);
    plat_write_bin(f, hd, 54);
    u8 *row = (u8 *)malloc((u64)w * 4); u64 nz = 0, sum = 0, wh = 0;
    for (u32 y = 0; y < h && row; y++) {
        const u8 *s = (const u8 *)px + (u64)y * w * bpp;
        for (u32 x = 0; x < w; x++) { u8 r, g, b; const u8 *q = s + (u64)x * bpp;
            if (fmt == UDR_FMT_B8G8R8A8_UNORM || fmt == UDR_FMT_B8G8R8A8_SRGB) { b = q[0]; g = q[1]; r = q[2]; }
            else if (fmt == UDR_FMT_A2B10G10R10_UNORM) { u32 c; mem_copy(&c, q, 4); r = (u8)((c & 0x3FF) >> 2); g = (u8)(((c >> 10) & 0x3FF) >> 2); b = (u8)(((c >> 20) & 0x3FF) >> 2); }
            else if (fmt == UDR_FMT_R16G16B16A16_FLOAT) { u16 c[4]; mem_copy(c, q, 8); r = c5_u8f(c5_half(c[0])); g = c5_u8f(c5_half(c[1])); b = c5_u8f(c5_half(c[2])); }
            else { r = q[0]; g = bpp > 1 ? q[1] : 0; b = bpp > 2 ? q[2] : 0; }   /* R8G8B8A8 and other 4-byte formats: the first three bytes */
            row[x * 4] = b; row[x * 4 + 1] = g; row[x * 4 + 2] = r; row[x * 4 + 3] = 255; if (r | g | b) nz++; sum += (u64)r + g + b; if (r > 235 && g > 235 && b > 235) wh++; }
        plat_write_bin(f, row, (u64)w * 4);
    }
    free(row); plat_close(f);
    if (!src && !pk && !hsf && !psf) { g_c5_rb_stats[k][0] = w; g_c5_rb_stats[k][1] = h; g_c5_rb_stats[k][2] = nz; g_c5_rb_stats[k][3] = sum; }
    say(" saved "); say(p); say("; non-black pixels "); say_dec((i64)(nz * 1000 / ((u64)w * h))); say(" per mille, mean level "); say_dec((i64)(sum / ((u64)w * h * 3))); say("\n");
    if (psf && g_ngf_wcatch) w46_wc_check(psf, wh, (u64)w * h);   /* w46 --ngf-white-catch (dev, OFF) */
}
static void ngf_c5_install(void) {
    if (g_ngf_sync_log) s2_install();   /* w46 S2 (dev) */
    /* w46_4b g_pt_gt_async (ngf_pt.c async GPU-time hunk) NOT ported: ngf_pt.c is P1-owned; w36 applies it at the tree_v060 port */
    if (!g_ngf_c5_frame) return;
    if (g_ngf_c5_frame < 4 || !g_ngf_desc || !g_nr_vk) { say("  NGF C5: --ngf-c5-frame needs N >= 4, --ngf-desc and --ngf-res - off\n"); g_ngf_c5_frame = 0; return; }
    g_c5_x = (NgfX *)calloc(C5_X_N, sizeof(NgfX)); g_c5_b = (UdrBinding *)calloc(C5_B_N, sizeof(UdrBinding)); g_c5_bsrc = (u64 *)calloc(C5_B_N, 8); g_c5_bsrn = (u32 *)calloc(C5_B_N, 4); g_c5_ord = (u32 *)calloc(C5_X_N, 4); if (g_w50_ctn) { g_c5_bbz = (u16 *)calloc(C5_B_N, 2); g_c5_ct = (C5Ct *)calloc(C5_CT_N, sizeof(C5Ct)); }
    if (g_ngf_c5_recyc) { g_c5_xgen = (u16 *)calloc(C5_X_N, 2); say(g_c5_xgen ? "  NGF C5 (--ngf-c5-recycle, development): record / binding / diag / alt tables reuse slots of executed records\n" : "  NGF C5: --ngf-c5-recycle table allocation failed - append-only tables\n"); }
    if (g_ngf_c5_lwexec) { g_c5_alt = (C5Alt *)calloc(C5_ALT_N, sizeof(C5Alt)); g_c5_balt = (u32 *)calloc(C5_B_N, 4); g_c5_bbase = (u64 *)calloc(C5_B_N, 8);   /* w60_168 */
        if (!g_c5_alt || !g_c5_balt || !g_c5_bbase) { g_c5_alt = 0; g_c5_balt = 0; g_c5_bbase = 0; say("  NGF C5: --ngf-c5-lwexec allocation failed - off\n"); } }
    if (g_w50_dgen && !g_w50_dgk) g_w50_dgk = (u64 *)calloc(65536, 8); if (g_w50_dgx && !g_w50_dgxa) g_w50_dgxa = (u64 *)calloc(65536, 8); if (g_w50_dglate && !g_w50_dgsl) g_w50_dgsl = (u64 *)calloc(65536 * 2, 8);
    if ((g_w50_dgen || OW_ORA()) && !g_ngf_c5_solo && !g_w50_dsb && !g_c5_bsn) g_c5_bsn = (u32 *)calloc(C5_B_N, 4);   /* n249: DGEN alone keeps a 32-bit draw-call hash per binding (2 MB), no snapshot ring / shader-state arrays */
    if (g_ngf_c5_solo || g_w50_dsb) { g_c5_sn = (C5Sn *)calloc(C5_SN_N, sizeof(C5Sn)); g_c5_bsn = (u32 *)calloc(C5_B_N, 4); g_c5_xsh = (NgfSh *)calloc(C5_X_N, sizeof(NgfSh));
        if (!g_c5_sn || !g_c5_bsn || !g_c5_xsh) { g_c5_sn = 0; g_c5_bsn = 0; g_c5_xsh = 0; g_ngf_c5_solo = 0; say("  NGF C5: solo allocation failed - solo off\n"); } }
    g_c5_dd = (C5Dd *)calloc(C5_DD_N, sizeof(C5Dd)); g_c5_pid = (u32 *)calloc(NSH_PIPE_N, 4); g_c5_dg = (C5Dg *)calloc(C5_X_N, sizeof(C5Dg));
    if (!g_c5_x || !g_c5_b || !g_c5_ord || !g_c5_dd || !g_c5_pid) { say("  NGF C5: allocation failed - off\n"); g_ngf_c5_frame = 0; return; }
    g_nr_prehook = c5_backend_hook; g_nr_rbhook = ngf_c5_readback;
    if (g_ngf_p1cr) c5_p1_install();   /* P1c-R */
    /* w60_146 (user approval 29 Nov, C5 only, after regression): payload descriptors (R2) and dynamic textures are C5 defaults */
    g_ngf_c5_cepay = g_ngf_c5_nocepay ? 0 : 1; g_ngf_c5_dyntex = g_ngf_c5_nodyntex ? 0 : 1;
    say("  NGF C5: CE-backed words from the game's payload "); say(g_ngf_c5_cepay ? "on" : "off (--ngf-c5-no-cepay)"); say(", dynamic textures from game memory "); say(g_ngf_c5_dyntex ? "on" : "off (--ngf-c5-no-dyntex)"); say(", cube images as 2D-array views "); say(g_ngf_cube_arr ? "on" : "off (--ngf-c5-no-cube-array)"); say("\n");
    say("  NGF C5 (--ngf-c5-frame, development): flip "); say_dec((i64)g_ngf_c5_frame); say(" is rendered by NGF alone (offscreen, read back to ngf_frame_");
    say_dec((i64)g_ngf_c5_frame); say(".bmp)\n");
    if (N468_ON()) { g_w13_daf = 1; say("  n420 COMBINED (= n468 without the per-flip light record; switch 0x86f / 0x86e; 0x86d = 0x86f + record, dev): label rule + hair-depth repair (HAIRDEPTH forward ON) + PERF 0x7f7"); say(N420_DZ() ? " + PERF depth-copy route (0x7fa)\n" : " (0x86e: without the depth-copy route)\n"); }
    s3_install(); s4_install();   /* w46 M10 / M11 (--ngf-s3 / --ngf-s4, dev, default OFF) */
}
/* w60_259 B: the budget decision (once, before the C5 ring and the host ring exist). Fixed sizes as asked; 'auto' = the largest of
   256 / 192 / 128 MB that fits what is AVAILABLE now: device-local heap budget - usage (VK_EXT_memory_budget, detected at run time;
   absent -> 128, logged), free physical RAM and free commit (each with a reserve), and maxStorageBufferRange (the span-table binding
   covers the whole kept region). Extra cost of a size s over 128 MB: VRAM s - 128 (kept region), host-visible RAM (s - 128) / 2 (host
   ring) + the same again for the CPU snapshot copy of the ring (w60_249). Inputs and the choice are logged. Native Windows + core Vulkan. */
enum { C5B_VRAM_RES = 512u << 20, C5B_RAM_RES = 1024u << 20, C5B_COMMIT_RES = 2048u << 20 };
static u64 g_c5b_in[8]; static int g_c5b_auto, g_c5b_hv;
static void c5_budget_decide(void) {
    u64 vu = 0, vb = 0; int hv = g_nr_vk && udr_vram_usage(g_nr_vk, &vu, &vb); PlatProcMem pm; plat_proc_mem(&pm);
    u64 msr = g_nr_vk ? udr_max_storage_range(g_nr_vk) : 0, want = 128;
    g_c5b_in[0] = vu; g_c5b_in[1] = vb; g_c5b_in[2] = pm.sys_avail; g_c5b_in[3] = pm.sys_total; g_c5b_in[4] = pm.commit_avail; g_c5b_in[5] = pm.commit_total; g_c5b_in[6] = msr; g_c5b_hv = hv;
    if (g_ngf_mem_budget > 0) want = (u64)g_ngf_mem_budget;
    else { g_c5b_auto = 1;
        static const u64 cand[3] = {256, 192, 128};
        for (int i = 0; i < 3; i++) { u64 x = (cand[i] - 128) << 20, ram = x;   /* (x / 2 ring + x / 2 snapshot) */
            if (cand[i] == 128) { want = 128; break; }
            if (!hv) continue;   /* no heap budget figures: never guess from advertised VRAM */
            if (vb <= vu || vb - vu < x + C5B_VRAM_RES) continue;
            if (pm.sys_avail < ram + C5B_RAM_RES || pm.commit_avail < ram + C5B_COMMIT_RES) continue;
            if (msr && msr < (cand[i] << 20)) continue;
            want = cand[i]; break; } }
    if (msr && msr < (want << 20)) { say("    w60_259 BUDGET: maxStorageBufferRange "); say_dec((i64)(msr >> 20)); say(" MB < asked size: 128 MB kept\n"); want = 128; }
    g_c5_permr = want << 20; g_nm_hring = want << 19;
    if (g_c5_permr != C5_PERM && !udr_set_host_ring_bytes(g_nr_vk, g_nm_hring)) { say("    w60_259 BUDGET: host ring already created - 128 MB kept\n"); g_c5_permr = C5_PERM; g_nm_hring = UDR_HOST_RING_BYTES; }
    say("    w60_259 BUDGET (--ngf-mem-budget, measurement): "); say(g_c5b_auto ? "auto" : "fixed"); say(" -> kept region "); say_dec((i64)(g_c5_permr >> 20));
    say(" MB, host ring "); say_dec((i64)(g_nm_hring >> 20)); say(" MB, STOP rule "); say_dec((i64)((g_c5_permr / 16 * 15) >> 20)); say(" MB | inputs: VRAM heap ");
    if (hv) { say("usage "); say_dec((i64)(vu >> 20)); say(" MB budget "); say_dec((i64)(vb >> 20)); say(" MB (VK_EXT_memory_budget)"); } else say("figures not available (no VK_EXT_memory_budget: auto stays at 128)");
    say(", RAM free "); say_dec((i64)(pm.sys_avail >> 20)); say(" of "); say_dec((i64)(pm.sys_total >> 20)); say(" MB, commit free "); say_dec((i64)(pm.commit_avail >> 20)); say(" of ");
    say_dec((i64)(pm.commit_total >> 20)); say(" MB, maxStorageBufferRange "); say_dec((i64)(msr >> 20)); say(" MB; reserves VRAM 512 / RAM 1024 / commit 2048 MB\n");
}
/* w60_263: the tier decision (once, before the C5 ring and the host ring exist). Sizes per tier (MB): off 128 / 256 / 384 / 64 (today),
   low 192 / 256 / 384 / 96, full 256 / 384 / 384 / 128 (kept / circular / bulk / host write-back ring; the CPU snapshot ring follows the host
   ring). auto: VK_EXT_memory_budget headroom (budget - usage of the device-local heaps) >= 3 GB full, >= 1.5 GB low, else off; no extension
   -> off. Device limits are read at run time (any vendor): the span-table binding covers the whole kept region (<= maxStorageBufferRange,
   spec minimum 128 MB) and the ring is one VkBuffer in one allocation (<= maxMemoryAllocationSize, <= maxBufferSize when reported); a
   tier that does not fit is refused with a line and the next lower one is tried (no window split in this build). */
static const char *const c5_tier_nm[3] = {"off", "low", "full"};
static void c5_tier_decide(void) {
    static const u64 kept[3] = {128, 192, 256}, circ[3] = {256, 256, 384}, wb[3] = {64, 96, 128};
    u64 vu = 0, vb = 0; int hv = g_nr_vk && udr_vram_usage(g_nr_vk, &vu, &vb);
    u64 msr = g_nr_vk ? udr_max_storage_range(g_nr_vk) : 0, mal = 0, mbf = 0, hdl = 0, hmx = 0; int hl = g_nr_vk && udr_dev_limits(g_nr_vk, &mal, &mbf, &hdl, &hmx);
    int t = g_ngf_mem_tier > 0 ? g_ngf_mem_tier : 0; const char *why = "asked";
    { u64 lim_ = 6ull << 30; g_n295_lv = g_n295_lvopt >= 0 ? g_n295_lvopt : ((hv && vb && vb < lim_) || (hl && hdl && hdl < lim_));   /* n295 LOWVRAM: auto = VK_EXT_memory_budget device-local budget or device-local heaps under 6 GB */
      if (g_nr_vk) udr_set_mem_fallback(g_nr_vk, !g_n295_nomf);
      say("    n295 LOWVRAM (dev): "); say(g_n295_lv ? "ON" : "off"); say(g_n295_lvopt < 0 ? " (auto: device-local budget " : g_n295_lvopt ? " (asked: --ngf-mem-lowvram on; budget " : " (asked: --ngf-mem-lowvram off; budget ");
      if (hv) { say_dec((i64)(vb >> 20)); say(" MB"); } else say("n/a"); say(", heaps "); say_dec((i64)(hdl >> 20)); say(" MB, limit 6144 MB)");
      say(g_n295_lv ? (g_n297_nogd ? " -> C5 circular part 512 MB (or --ngf-mem-tier-circ), G-DIFF off (--ngf-lowvram-nogdiff), IMMUT pool 256 MB" : " -> C5 circular part 512 MB (or --ngf-mem-tier-circ), G-DIFF shadow in system memory (n297; 768 MB VRAM freed), IMMUT pool 256 MB") : ""); say(g_n295_lv && g_n295_ringsys ? ", C5 ring + IMMUT pool in system memory" : "");
      say(g_n295_nomf ? "; MEMFALL OFF (--udr-no-memfall)\n" : "; MEMFALL on (refused device-local allocations go to system memory)\n"); }
    if (g_ngf_mem_budget) { say("    w60_263 TIER: --ngf-mem-budget is ignored - --ngf-mem-tier owns the sizing (conflict reported)\n"); g_ngf_mem_budget = 0; }
    if (g_ngf_mem_tier < 0) { u64 h = hv && vb > vu ? vb - vu : 0;
        if (!hv) { t = 0; why = "auto: no VK_EXT_memory_budget figures -> off"; }
        else if (h >= (3ull << 30)) { t = 2; why = "auto: headroom >= 3 GB -> full"; } else if (h >= (3ull << 29)) { t = 1; why = "auto: headroom >= 1.5 GB -> low"; } else { t = 0; why = "auto: headroom < 1.5 GB -> off"; } }
    u64 circ_of[3] = {circ[0], circ[1], circ[2]}; if (g_ngf_mem_tier_circ) { for (int i = 1; i < 3; i++) circ_of[i] = g_ngf_mem_tier_circ; }
    for (; t > 0; t--) { u64 k = kept[t] << 20, ring = k + (C5_BULK + (circ_of[t] << 20));
        const char *bad = msr && msr < k ? "kept region > maxStorageBufferRange" : hl && mal && mal < ring ? "ring > maxMemoryAllocationSize" : hl && mbf && mbf < ring ? "ring > maxBufferSize" : 0;
        if (!bad) break;
        say("    w60_263 TIER "); say(c5_tier_nm[t]); say(" REFUSED: "); say(bad); say(" (device limit read at run time) - trying the next lower tier\n"); why = "lowered by a device limit"; }
    g_c5_tier_on = t; g_c5_permr = kept[t] << 20; g_c5_circ0 = C5_BULK + (circ_of[t] << 20); g_nm_hring = wb[t] << 20;
    if (g_w47_full) {   /* w47 F1 (--ngf-mem-full, dev, OFF): kept region 768 MB with a 32768-entry span map (F1c), circular part 1024 MB, host write-back ring 256 MB (user 10.61), larger write-back queues. Needs --ngf-mem-tier full; a device limit is reported, nothing smaller is tried */
        u64 k = 768ull << 20, cz = C5_BULK + ((u64)(g_n295_lv ? (g_ngf_mem_tier_circ ? g_ngf_mem_tier_circ : 512) : 1024) << 20), ring = k + cz;   /* n295: circular 512 MB in the low-VRAM profile (high-water 240-366 MB in the 11-scene suite) */   /* F1c: circular 1024 MB (P39: 768 full, demand 774-799 MB) */ const char *bad = t != 2 ? "needs --ngf-mem-tier full" : msr && msr < k ? "kept region 768 MB > maxStorageBufferRange" : hl && mal && mal < ring ? "ring 2176 MB > maxMemoryAllocationSize" : hl && mbf && mbf < ring ? "ring 2176 MB > maxBufferSize" : 0;
        if (bad) { say("  w47 FULL (--ngf-mem-full): NOT ACTIVE - "); say(bad); say(" (limits read at run time); the 16 MB path stays\n"); g_w47_full = 0; }
        else { if (g_w50_rauto && g_w47_fring == 256) {   /* w50 RINGAUTO (--ngf-mem-ring-auto, dev, OFF): 512 MB write-back ring only with room to spare */
                PlatMemStatus ms_; ms_.len = sizeof ms_; u64 tot_ = 0, av_ = 0; if (GlobalMemoryStatusEx(&ms_)) { tot_ = ms_.phys_total; av_ = ms_.phys_avail; }
                int big_ = tot_ >= (15ull << 30) && av_ >= (6ull << 30); if (big_) g_w47_fring = 512;
                say("  w50 RINGAUTO (--ngf-mem-ring-auto): physical memory "); say_dec((i64)(tot_ >> 20)); say(" MB, available "); say_dec((i64)(av_ >> 20)); say(big_ ? " MB -> host write-back ring 512 MB\n" : " MB -> host write-back ring 256 MB (512 needs >= 15 GB total and >= 6 GB available)\n"); }
            g_c5_permr = k; g_c5_circ0 = cz; g_nm_hring = (u64)g_w47_fring << 20;   /* user 10.61: 256 MB; --ngf-mem-full-ring for the larger-ring test (10.63) */ g_nm_wbcap = NM_WB_MAX; g_nm_wbpcap = NM_WBP_MAX; if (!g_nm_nspan) g_nm_mapn = (g_ngf_c5_probeps == 0x8ea || g_ngf_c5_probeps == 0x8ed) ? 4096u : NM_MAP_MAX; } }   /* (span map size only before the first span) */
    if (g_n295_lv) { g_n295_impool = 256ull << 20; if (g_w47_gd && g_n297_nogd) { say("  w47 G-DIFF (--ngf-mem-gdiff): NOT ACTIVE - n295 low-VRAM profile (write-back pieces are copied whole, as without G-DIFF)\n"); g_w47_gd = 0; } }   /* n295 */
    if (g_w47_gd && !g_w47_full) { say("  w47 G-DIFF (--ngf-mem-gdiff): NOT ACTIVE - needs --ngf-mem-full active\n"); g_w47_gd = 0; }
    if (g_w47_gc) { if (!g_w47_gd) { say("  w47 GPUCLASS (--ngf-mem-gpuclass): NOT ACTIVE - needs --ngf-mem-gdiff active\n"); g_w47_gc = 0; }
        else say("  w47 GPUCLASS (--ngf-mem-gpuclass, dev, MEASUREMENT ONLY, route C): ACTIVE - G-DIFF write-back bytes and CPU-changed words per span, classified by the PS4 protection of the game's mapping (no protection change)\n"); }
    w47_rc_setup();   /* w47 RC (diagnostic; prints its own ACTIVE / NOT ACTIVE line) */
    if (g_w47_sp && (!g_w47_gd || !g_ngf_mem_wbupto)) { say("  w47 gd3 SPLIT (--ngf-mem-wbsplit): NOT ACTIVE - needs --ngf-mem-gdiff and --ngf-mem-wbupto active\n"); g_w47_sp = 0; }
    if (g_w47_gda && (!g_w47_gd || NM_WBP_N > (1u << 19))) { say("  w47 gd3 ARENA (--ngf-mem-gdiff-arena): NOT ACTIVE - needs --ngf-mem-gdiff (and a page ring of at most 2^19)\n"); g_w47_gda = 0; }
    if (g_w47_rl && t && g_nm_hring < (256ull << 20)) g_nm_hring = 256ull << 20;   /* w47 R2 HOOK (--ngf-mem-reloc, dev, OFF; user 10.46): host write-back ring 256 MB (P36: 127 of 128 MB, 386 pieces deferred) */
    if (t && g_ngf_mem_tier_circ) { say("    w60_264 TIER circular override (--ngf-mem-tier-circ, dev): "); say_dec((i64)g_ngf_mem_tier_circ); say(" MB\n"); }
    if (t && !udr_set_host_ring_bytes(g_nr_vk, g_nm_hring)) { if (g_w47_full) { say("  w47 FULL (--ngf-mem-full): NOT ACTIVE - host ring already created\n"); g_w47_full = 0; g_nm_wbcap = 16384; g_nm_wbpcap = 1 << 17; } say("    w60_263 TIER: host ring already created - tier off\n"); g_c5_tier_on = t = 0; g_c5_permr = C5_PERM; g_c5_circ0 = C5_CIRC0; g_nm_hring = UDR_HOST_RING_BYTES; why = "host ring already created"; }
    g_w47_hr = g_w47_rl && t && g_nm_hring == (256ull << 20) ? g_nm_hring : 0;   /* w47 R2: the ring arithmetic of ngf_mem.c follows only when the renderer took the size */
    say("    w60_263 TIER (--ngf-mem-tier, experimental): "); say(c5_tier_nm[t]); say(" ("); say(why); say(") -> kept "); say_dec((i64)(g_c5_permr >> 20)); say(" MB, circular "); say_dec((i64)((g_c5_circ0 - C5_BULK) >> 20));
    say(" MB, bulk "); say_dec((i64)(C5_BULK >> 20)); say(" MB, host write-back ring "); say_dec((i64)(g_nm_hring >> 20)); say(" MB (CPU snapshot ring the same), C5 ring "); say_dec((i64)((g_c5_permr + g_c5_circ0) >> 20)); say(" MB");
    say(" | device limits: maxStorageBufferRange "); say_dec((i64)(msr >> 20)); say(" MB, maxMemoryAllocationSize "); if (hl) say_dec((i64)(mal >> 20)); else say("n/a"); say(" MB, maxBufferSize "); if (hl && mbf) say_dec((i64)(mbf >> 20)); else say("n/a");
    say(" MB, device-local heaps "); say_dec((i64)(hdl >> 20)); say(" MB (largest "); say_dec((i64)(hmx >> 20)); say(" MB) | VRAM "); if (hv) { say("usage "); say_dec((i64)(vu >> 20)); say(" MB budget "); say_dec((i64)(vb >> 20)); say(" MB (VK_EXT_memory_budget)"); } else say("budget figures n/a"); say("\n");
}
static void c5_budget_report(void) {   /* at the report: the same figures now (VRAM / RAM / commit after the window) */
    if (!g_ngf_mem_budget && !g_ngf_mem_tier) return;
    u64 vu = 0, vb = 0; int hv = g_nr_vk && udr_vram_usage(g_nr_vk, &vu, &vb); PlatProcMem pm; plat_proc_mem(&pm);
    say("    w60_259 BUDGET report: kept region "); say_dec((i64)(g_c5_permr >> 20)); say(" MB ("); say(g_c5b_auto ? "auto" : "fixed"); say("), host ring "); say_dec((i64)(g_nm_hring >> 20));
    say(" MB | now: VRAM heap "); if (hv) { say("usage "); say_dec((i64)(vu >> 20)); say(" MB budget "); say_dec((i64)(vb >> 20)); say(" MB"); } else say("n/a");
    say(", process working set "); say_dec((i64)(pm.ws >> 20)); say(" MB (peak "); say_dec((i64)(pm.ws_peak >> 20)); say("), private commit "); say_dec((i64)(pm.priv >> 20));
    say(" MB (peak "); say_dec((i64)(pm.priv_peak >> 20)); say("), RAM free "); say_dec((i64)(pm.sys_avail >> 20)); say(" of "); say_dec((i64)(pm.sys_total >> 20));
    say(" MB, commit free "); say_dec((i64)(pm.commit_avail >> 20)); say(" of "); say_dec((i64)(pm.commit_total >> 20)); say(" MB\n");
}
#include "ngf_lim_rep.c"
static void ngf_c5_report(void) { if (!(g_ngf_c5_frame || g_c5_done)) return;
    if (g_c5_fatal) { if (!c5_lock_try_ms(100)) { nm_cnt(NM_C5TRYF, 1); say("  NGF C5 / P1 report SKIPPED: the C5 lock was still held when the run stopped (crash / fatal path; w60_259 F5)\n"); return; }
        c5_unlock(); }   /* w60_259 F5: free now -> the report may take it as before */
    c5_say_reasons(); c5_budget_report(); lim_report(); }

#include "ngf_s2.c"   /* w46 S2 (--ngf-sync-log, dev, default OFF): typed sync records + completion thread, log only */
#include "ngf_s4.c"   /* w46 M11 (--ngf-s4, dev, default OFF): S4 write mode - NGF writes labels / data / flip state at its completion */
#include "ngf_s3.c"   /* w46 M10 (--ngf-s3, dev, default OFF): S3 continuous execution, no K-frame window end */
#include "ngf_rtdump.c"   /* w46_m9_3 T16 (--ngf-rtdump N, dev, default OFF; class C, measurement only) */
#include "ngf_geo.c"   /* w47 G1 (--ngf-geodump / --ngf-bufchk, dev, default OFF; class C, measurement only) */
#include "ngf_only_chk.c"   /* w46 M9 (--ngf-only, dev, default OFF; class C): start checks + R4 proof */
