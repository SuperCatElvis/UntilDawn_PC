/* ngf_mem.c - P1a (--ngf-mem, dev, default off): NGF buffer memory keyed by the GAME'S OWN ADDRESS (P1_PLAN.md s3).
   Included by ngf_c5.c (C5 window). Status: first stage of the permanent design, inside the C5 dev window only.

   Problem (N335 / N337): C5 gave every buffer BINDING its own ring copy and shared a GPU-written copy only with later bindings that
   were contained in it and 256-byte aligned. Ring buffers (a writer at a moving base), grown ranges (the same base written a few
   bytes longer) and vertex reads at +0xc / +0x18 inside GPU-written memory therefore got second copies seeded from RAM: readers
   saw RAM, not what NGF's GPU work wrote.
   Here memory is the unit of identity:
   - Spans: game address space in 1 MB spans, each backed by 1 MB of the ring's kept region [256, C5_PERMR), allocated on first
     use. A binding [a, a + n) that crosses spans needs them contiguous in the ring (allocated together, or extended at the top
     of the kept region); otherwise it is a counted conflict and the binding falls back to the old per-binding copy.
   - One GPU copy per game address: every GPU-written binding (and every read that overlaps GPU-written memory) is served from
     the span copy, so writers and readers of overlapping / shifted / grown ranges share the same bytes.
   - Written intervals: a merged, sorted list of the game ranges NGF's GPU work writes. A binding uploads from RAM only the parts
     of its range that are NOT GPU-written (the complement), at most once per flip for the same range; GPU-written bytes are
     never overwritten by RAM.
   - Arbitrary offsets (P1b): the binding is made at the ring offset aligned down to 256 bytes (the largest
     minStorageBufferOffsetAlignment Vulkan allows, so it is valid on every vendor) and the remainder goes to the shader as a
     per-binding byte bias (gcn2spv native helpers, table at binding G2S_BIAS_BINDING). Addresses must be 4-byte aligned.
   Consolidation (w60_193): a range whose spans are not contiguous in the ring (a ring buffer or grown range reaching a span made
   earlier for another range) gets ONE fresh contiguous run for all its spans. The GPU-written intervals of the old spans are
   copied GPU -> GPU into the new run (UDR_OP_BUFFER_COPY), carried by the record whose binding caused the move and executed in
   submission order before it (pass split + barriers); the not-GPU-written parts are uploaded again from RAM (the per-flip
   upload table is cleared). The kept-region offsets of the GPU-written range list (c5_wr_note) move with them, so the old
   per-binding copy path never returns an old location. A record that is dropped after its bindings were made hands its copies
   to the frame's start (counted as orphans: they run before every draw of the frame, not exactly in order).
   Not in this stage (P1c-P1e): barriers beyond the backend's own hazard tracking, timeline lifetime, budget / eviction, CPU
   writes after the first upload of a GPU-written range (write-watch service), GPU -> CPU write-back.
   Zero emulation: inputs are the buffer descriptors the game passes (decoded at the interception boundary) and the game's own
   memory. No PM4, register, command-processor, constant-engine or PS4 memory model; nothing from E6. */
static u32 nm_gsh_up(u64 ro, const u8 *src, u64 sn, u64 bytes);   /* w50 GDSHADOW (below) */

enum { NM_SH = 16, NM_SPAN = 1u << NM_SH, NM_MAP_MAX = 32768, NM_IV_N = 8192, NM_DD_N = 8192, NM_TB_N = 2048, NM_PC_N = 64, NM_RUN_MAX = 512, NM_CP_N = 65536, NM_ORPH_N = 1024 };   /* w47 F1c: NM_MAP_MAX = array size; NM_MAP_N = the span map of this run (8192 = as before; --ngf-mem-full: 32768, half-full limit 16384 spans = 1 GB, so the 768 MB kept region can be used) */
static u32 g_nm_mapn = 8192;
#define NM_MAP_N g_nm_mapn
static int g_ngf_mem;   /* --ngf-mem: 1 = spans + bias; 2 (--ngf-mem-bias-only, measurement) = bias tables and translations only, no spans */
static int g_ngf_mem_spantab, g_ngf_mem_wext;   /* w60_248 (dev, off): --ngf-mem-spantab / --ngf-mem-wext (ngf_pt.c) */
static int g_ngf_mem_wbage;   /* w60_251 A13 (dev, off): --ngf-mem-wbage - write-back order (stable / cold / hot) + pacing while congested (nm_wb_age) */
static int g_ngf_mem_wtrecl;   /* w60_252 R26 (dev, off; needs --ngf-p1cr): --ngf-mem-wtrecl - write-tracking baseline reclamation (nm_wt_check, NM_WTFULL) */
static int g_ngf_mem_ptfix;   /* w60_253 R27 (dev, off; needs an active --ngf-mem-spantab): --ngf-mem-ptfix - span tables that find the circular part full go to the
                                 idle fixed-region table slab, fence-backed (reused only after the marker of their last frame completed); bounded wait; counted (ngf_pt.c) */
static int g_ngf_c5_ringfix;   /* w60_254 R30 (dev, off; needs --ngf-mem --ngf-p1cr): --ngf-c5-ringfix - the C5 circular part (per-flip copies) is retired as soon as
                                  every record that copied into an epoch is resolved and the marker of the frame that executed them completed (fence), not only
                                  C5_LEAD + 1 flips later; a refused take retries, with a bounded wait (no lock held) only on an emitted marker; still refused = counted */
static int g_pt_on, g_pt_wx;   /* w60_248: active in this window (decided by pt_reset at the window start) */
static void pt_reset(void); static void pt_wtc_note(int ovf);
static void c5_emit_rec(u32 op, const void *p, u32 n);
typedef struct { u64 src, dst, bytes; } NmCp;
static NmCp *g_nm_cp; static u32 g_nm_ncp;   /* GPU -> GPU copies of moved spans (ring offsets) */
static u32 g_nm_orph0[NM_ORPH_N], g_nm_orphn[NM_ORPH_N], g_nm_norph;   /* copy batches of dropped records */
static volatile u64 g_nm_tk;   /* ticks spent in ngf_mem on the recording threads (CPU cost of the memory management) */
static u64 g_nm_sg[NM_MAP_MAX], g_nm_sgc;   /* n492: placement generation of a span: a new 64-bit number at every placement / move (never repeats in a run), carried through the map rebuild of the span GC */
static u64 g_nm_sk[NM_MAP_MAX], g_nm_so[NM_MAP_MAX];   /* span index + 1 -> ring offset of the span */
static u32 g_nm_sw[NM_MAP_MAX], g_nm_swb[NM_MAP_MAX], g_nm_swf[NM_MAP_MAX];   /* w60_236: frame tag of the span's last GPU write; highest tag fully
   written back (drain); highest tag whose write-back failed (page not readable / writable, no host ring) */
static u64 g_nm_ev_sp, g_nm_ev_b, g_nm_ev_skip, g_nm_ev_cand;   /* w60_236 counters */
static u64 g_nm_su[NM_MAP_MAX];   /* w60_222: epoch of the span's last use (binding resolved / moved) */
enum { NM_IV_BIG = 65536 };   /* w60_259 F4 (--ngf-mem-umbig): written-interval list capacity with the option (off: NM_IV_N) */
/* n494 (agent OWNER; user direction 25 Dec 16:29): the lists that decide ownership have no fixed capacity. A list reserves address space once and commits memory as it grows, so it never moves
   (a lock-free reader stays valid). With the page store switches (OW_GROW) the limit is the reserve; every other configuration keeps its old limits. Memory refused = ledger, never silent. */
typedef struct { void **p; u32 el; } NmGa; static u32 g_nm_gmin = 65536, g_nm_ggr[5];   /* first commit in entries; growth steps: 0 intervals, 1 written ranges, 2 releases, 3 dirty pages, 4 owner tables */
static int nm_gl(const NmGa *g, u32 n, u32 *cap, u32 need, u32 max, u32 k) {   /* 1 = every array of the list holds need entries */
    if (need <= *cap) return 1; if (need > max) return 0;
    u32 c = *cap ? *cap : g_nm_gmin; while (c < need) c *= 2; if (c > max) c = max;
    for (u32 i = 0; i < n; i++) { if (!*g[i].p) { *g[i].p = VirtualAlloc(0, (u64)max * g[i].el, 0x2000, 0x04); if (!*g[i].p) return 0; }
        if (!VirtualAlloc(*g[i].p, (u64)c * g[i].el, 0x1000, 0x04)) return 0; }   /* committing committed pages again keeps their contents */
    if (*cap) g_nm_ggr[k]++; *cap = c; return 1; }
enum { NM_GMAX = 1 << 22, NM_WMAX = 1 << 20, NM_CMAX = 1 << 24 };
static u64 *g_nm_ivl, *g_nm_ivh; static u32 g_nm_niv, g_nm_ivc, g_nm_ivpk;   /* GPU-written game ranges [lo, hi), sorted, merged */
static struct { u64 base, bytes, ep, h, xs; } g_nm_dd[NM_DD_N];   /* n245 UPVER: h = hash of the RAM pieces uploaded (only with --ngf-mem-upver) */
enum { NM_WF_N = 16384 }; static u64 *g_nm_wfl, *g_nm_wfh, *g_nm_wl2, *g_nm_wh2, *g_nm_wk1, *g_nm_wk2, *g_nm_wk3; static u32 g_nm_nwf, g_nm_wfovf, g_nm_wfc, g_nm_wfpk;   /* w60_206 (--ngf-mem-ramchk 4): write bindings since the last ramchk */   /* complement uploads done this flip */
static struct { u64 h, off; u32 ready, pad; } g_nm_tb[NM_TB_N]; static u32 g_nm_ntb;   /* bias tables (content hash -> ring offset) */
static u32 g_nm_nspan;
/* w60_196: spans are 64 KB (was 1 MB: N346e held ~91 MB of spans for 24 GPU-written ranges) and sit on a fixed 64 KB grid of the
   kept region, so a retired span is a grid slot: g_nm_ftag[slot] = tag + 1 of a free slot (0 = in use / never used). */
#ifndef C5_PERMR   /* host harness (w45, read-only): the fixed 128 MB layout */
#define C5_PERMR ((u64)C5_PERM)
#define NM_HRING ((u64)UDR_HOST_RING_BYTES)
#define C5_PERM_MAX C5_PERM
#endif
enum { NM_SLOTS = C5_PERM_MAX >> NM_SH };   /* w60_259 B: arrays for the largest budget; NM_SLOTSR = the slots of this run */
#define NM_SLOTSR ((u64)(C5_PERMR >> NM_SH))
static u32 g_nm_ftag[NM_SLOTS]; static u32 g_nm_nfr, g_nm_xser;   /* w60_241 */
static u32 g_nm_sx[NM_MAP_MAX]; static u64 g_nm_lt_n, g_nm_lt_old;
/* w60_242 P1c-R state */
enum { NM_SF_PIN = 0x100, NM_SF_DEF = 0x200, NM_P1CR_BASE = 5u << 16, NM_TBS_N = 1024, NM_PC_BIG = 8192, NM_CMP_RUN = 64 };
static u32 g_nm_sfl[NM_MAP_MAX]; static u16 g_nm_spq[NM_MAP_MAX]; static u32 g_nm_sdp[NM_MAP_MAX], g_nm_dpass;   /* w60_247f: drain pass of the span's last counted attempt */   /* per span: retries (bits 0-7) | pinned | deferred write-back pending; in-flight write-back entries */
static volatile u32 g_nm_cpt;   /* copy ring tail (entries before it were emitted by an executed frame) */
static u64 g_nm_hw_iv, g_nm_hw_cp, g_nm_hw_tb, g_nm_hw_pb, g_nm_hw_wbq, g_nm_hw_wbd, g_nm_hw_sp, g_nm_hw_top;
static u32 g_nm_tbtag[2048]; static u16 g_nm_tbfree[NM_TBS_N]; static u32 g_nm_ntbfree;
enum { NM_RT_N = 16384 };   /* w60_246: retried write-back pieces (<= 1 page each) WITH their first CPU snapshot (review M2). An entry lives from the
   failed drain to the next emit only: re-emitted (keeps its snapshot), superseded by a newer range of the same bytes, clipped / dropped when no longer
   GPU-written, or gone with a given-up span. Bounded by the write-back entries in flight; replaces w60_243's global hash table (22059 overflows, N429f). */
static u64 g_nm_rtl[NM_RT_N], g_nm_rth[NM_RT_N], g_nm_rths[NM_RT_N]; static u32 g_nm_nrt;   /* under c5_lock */
static u32 g_nm_ffdone;   /* w60_246 --ngf-failfast */
static u64 g_nm_cmpw = 64, g_nm_cmpw_ep;   /* w60_247: compaction window = the largest recently failed request in spans (64..NM_RUN_MAX); decays after 600 flips */
static u32 g_nm_tsub;   /* w60_243 (review L6): thread of the last nm_submit */
static u32 g_w50_ptgen;   /* n195 PTCACHE: bumped whenever an existing span slot changes (map reset / gc rebuild / move) */
static int nm_ovl(u64 a, u64 n);   /* g_nm_xser = executed frames whose marker was emitted */
static void nm_w50_shseed(u64 a, u64 e);   /* w50 CPUWORDS (below) */
static u64 *g_nm_ba; static u32 *g_nm_bl;   /* w60_194: per binding of g_c5_b: span candidate game address (0 = none) and bytes (bit 31 = written) */
enum { NM_BR, NM_BW, NM_SPANS, NM_UPB, NM_UPN, NM_DDUP, NM_CONF, NM_PCF, NM_UNAL, NM_NOTSB, NM_IVF, NM_BIAS, NM_TBL, NM_TBLF,
       NM_OVLS, NM_OVLF, NM_BTAB, NM_MOVE, NM_MOVEB, NM_MOVEF, NM_MOVECW, NM_ORPH, NM_CPX, NM_SUBR, NM_SUBB, NM_WFB, NM_DROP, NM_RET, NM_RETF, NM_REUSE, NM_RWAIT, NM_RWTO, NM_EXT, NM_UMEV, NM_UMOV, NM_UMCUT, NM_RCK, NM_RCKB, NM_RCE, NM_RCEB, NM_RCC, NM_RCCB, NM_RCUT, NM_RCNW, NM_RCNWB, NM_WTCK, NM_WTDP, NM_WTCHG, NM_WTCUT, NM_WTSAME, NM_WTKEEP, NM_WTNOB, NM_WTOVF, NM_WTFULL,
       NM_WBR, NM_WBEB, NM_WBFULL, NM_WBNOSP, NM_WBW, NM_WBB, NM_WBSAME, NM_WBCPU, NM_WBRO, NM_WBNOHR, NM_WBREB, NM_GCSP, NM_GCWR, NM_WBHELD, NM_WBVQ, NM_WBVQUS, NM_WBTAB, NM_WBDEF, NM_WBDEFOVF, NM_WBLZ, NM_WBFINW, NM_WBFINLEFT,
       NM_TBREC, NM_TBOVR, NM_CPOVR, NM_PBPR, NM_RSTU, NM_RSTF, NM_RSTALE, NM_PRESS, NM_PRESSEV, NM_PRESSOK, NM_OVB, NM_CMP, NM_CMPSP, NM_WBRETRY, NM_WBCLR, NM_WBGIVEUP, NM_PCBIG, NM_IVRES,
       NM_RSTNB, NM_THRX, NM_WBRDROP, NM_RSOVF, NM_RSUSE, NM_CMPSKIP, NM_PRSKIP, NM_PBCAP,   /* w60_243 */
       NM_WBNOSPP, NM_WBSKDROP, NM_WBROSAME, NM_WBROLOSS, NM_RTSUP, NM_RTCLIP,
       NM_PTB, NM_PTSP, NM_PTTAB, NM_PTTBF, NM_PTFAIL, NM_PTCP, NM_PTLEG, NM_WXSL, NM_WXSLF, NM_WXRB, NM_WXRBF, NM_WXKEY, NM_WXOVF, NM_WXOVFL,
       NM_WXDECL, NM_WXMEAS, NM_WXNARB, NM_WXMISS, NM_WXSKB, NM_WXCUT, NM_WXBIG, NM_WXSHR, NM_WBSELF, NM_PTDUP, NM_WBE6OWN, NM_WBE6GW, NM_WBSELFC, NM_WBWTOLD, NM_WBAGE, NM_WBDEFX, NM_WBAGEOLD, NM_WBPACE, NM_WBAGE2,
       NM_WTFA, NM_WTFB, NM_WTFC, NM_WTFD, NM_WTCOVF, NM_PBDZ, NM_PBDI, NM_WTRECL, NM_WTODP, NM_WTCONS, NM_WTCLF,
       NM_PTTBFR, NM_PTTBFW, NM_PTTBFP, NM_PTFXS, NM_PTFXSB, NM_PTFXW, NM_PTFXWTO, NM_PTFXNP, NM_PTFXDDX, NM_PTFXREC,
       NM_WSOVF, NM_WSCLR, NM_WBCT, NM_WBCTO, NM_TUDLIVE, NM_TUDWRAP,   /* w60_254 R29 */
       NM_RFB, NM_RFI, NM_RFT, NM_RFS, NM_RFLOST, NM_RFWIN, NM_RFASK, NM_RFXADV, NM_RFXB, NM_RFXW, NM_RFXWTO, NM_RFXOK,
       NM_WBUP, NM_WBUPE, NM_WBUPBUSY, NM_WBUPPEND, NM_WBUPNA, NM_WBUPORD, NM_WBUNMAPM, NM_WBUNMAP, NM_WBBP, NM_WBBPOK, NM_WBBPF, NM_WBHOLDW, NM_WBHOLDTO, NM_OWNW, NM_OWNTO, NM_WBUPDEF,
       NM_CFQ, NM_CFQF, NM_CFREL, NM_CFBAD, NM_CFCOLD, NM_CFCOLDB, NM_CFPACEX, NM_CFFAIL, NM_CFSTOP, NM_CFLAGN, NM_CFLAGS, NM_CFNWB, NM_UMOVQ, NM_UMOVS,
       NM_WCP, NM_WCB, NM_WCO, NM_WCSU, NM_WCPASS, NM_WCTK, NM_UMMRG, NM_NPPASS, NM_C5TRYF, NM_F2B, NM_F2P, NM_F2BY, NM_F2BUSY, NM_F2ORD, NM_F2INFL, NM_F2NOROOM, NM_F2XW, NM_F2ORG, NM_N };   /* w60_260 F2 */   /* w60_259 F4 / F1 / F5 */   /* w60_258 --ngf-mem-wbcold (D1) */   /* w60_257 P1C-CAP step 2 */   /* w60_256 R31 */   /* w60_254 R30 */   /* w60_253 R27 */   /* w60_252 R26 */   /* w60_251 */   /* w60_250 */   /* w60_248 */   /* w60_246 */
static const char *const g_nm_nm[NM_N] = {"read bindings served by spans (overlap GPU-written memory)", "write bindings served by spans",
    "spans allocated (64 KB each)", "bytes uploaded from RAM (complement of GPU-written ranges)", "upload pieces", "complement uploads skipped (same range this flip)",
    "span conflicts (not contiguous / kept region full) -> per-binding copy", "too many pieces -> per-binding copy", "address not 4-byte aligned -> per-binding copy",
    "not a storage buffer -> per-binding copy", "written-interval list full -> per-binding copy", "span bindings with a byte bias != 0",
    "bias tables made", "bias table could not be made (draw not recorded)", "bindings overlapping GPU-written memory served by spans",
    "bindings overlapping GPU-written memory NOT served (fell back)", "bias table bound (draws / dispatches)",
    "consolidations (ranges moved to one contiguous run)", "bytes copied GPU -> GPU by consolidations", "consolidation impossible (kept region / copy list full)",
    "consolidation refused (the draw already carries 4)", "copy batches of dropped records (run at the frame start)", "consolidation copies executed", "records resolved at submission (executed frame)", "span candidate bindings resolved at submission",
    "written bindings not served by spans -> per-binding copy at submission", "records dropped at submission (no room for a written binding / bias table)",
    "spans retired by consolidations (reusable once their last frame completed on the GPU)", "retired-slot frees refused (slot already retired / not a slot = a double free; GATE silent; w60_257 text)",
    "retired spans reused", "waits for the GPU to complete a frame before reuse (fence-backed marker)", "reuse waits timed out (200 ms)", "moves widened to the mapped cluster and / or forward headroom (w60_197)", "game memory release / unmap events seen (w60_203)",
    "GPU-written list dropped whole (unmap queue overflow, or an interval split with the list full; GATE silent; w60_257 NM_UMOV line says which)", "GPU-written bytes dropped because the game released the memory",
    "w60_205 ramchk: GPU-written ranges checked at flip changes", "w60_205 ramchk: bytes hashed", "w60_205 ramchk: ranges whose RAM changed, E6 holds / wrote them (E6 write-back)",
    "w60_205 ramchk: bytes of those", "w60_205 ramchk: ranges whose RAM changed, NOT an E6 write (CPU write under GPU ownership)", "w60_205 ramchk: bytes of those",
    "w60_205 ramchk: GPU-written bytes cut (mode 2: CPU-changed, mode 3: every changed range; reads take RAM again)",
    "w60_206 ramchk 4: changed ranges NGF did NOT write since the previous check (cut: another writer)", "w60_206 ramchk 4: bytes of those",
    "w60_207 wt: checks (executed flips)", "w60_207 wt: dirty pages inside GPU-written ranges (journal + not-yet-reset watch)",
    "w60_207 wt: pages whose bytes changed (hash vs baseline)", "w60_207 wt: GPU-written bytes cut (changed, NGF did not write the range since the last check: reads take RAM)",
    "w60_207 wt: dirty pages with unchanged bytes (page shared with other data: kept)", "w60_207 wt: changed pages kept (NGF wrote the range since the last check)",
    "w60_207 wt: dirty pages without a baseline", "w60_207 wt: journal / candidate overflows (full check of every GPU-written page)", "w60_207 wt: baseline table full",
    "w60_221 wb: span pieces copied to the host ring", "w60_221 wb: bytes copied to the host ring", "w60_221 wb: NOT copied (host ring / list full)",
    "w60_221 wb: GPU-written ranges NOT in spans (per-binding copy: not written back)", "w60_221 wb: page pieces written to game memory",
    "w60_221 wb: bytes written to game memory", "w60_221 wb: page pieces already equal (no write)", "w60_221 wb: page pieces skipped - RAM changed since the submission (CPU / other writer was last)",
    "w60_221 wb: page pieces skipped - not readable / writable, or inside a module image (w60_224)", "w60_221 wb: completed entries without a host ring", "w60_221 wb: write-tracking baselines renewed after a write",
    "w60_222 gc: spans retired (no GPU-written bytes left, unused for 6 flips)", "w60_222 gc: GPU-written range list entries dropped with them",
    "w60_225 wb: page pieces not read - page not readable now (e.g. held no-access by E6 coherence: E6 writes it back)",
    "w60_226 wb: VirtualQuery calls (protection checks; one per region of equal protection per pass)",
    "w60_226 wb: microseconds spent in those VirtualQuery calls",
    "w60_228 wb: protection answers from the runtime's own table (no VirtualQuery)", "w60_228 wb: span pieces deferred to the next pass (host ring / list full; not dropped)",
    "w60_228 wb: deferred list full (pieces LOST - must stay 0)", "w60_228 wb: page pieces in a lazily reserved granule not committed yet (skipped)",
    "w60_228 wb: final drain at the end of the window: entries written", "w60_228 wb: final drain: entries still pending after 3 s",
    "w60_242 R3: bias tables recycled (last use completed on the GPU)", "w60_242 R3: bias table pool over capacity (record dropped)",
    "w60_242 R4: copy ring full (move refused)", "w60_242 R5: write-tracking baselines pruned (outside every GPU-written range)",
    "w60_242 R6: uniform / index reads of GPU-written memory copied from the span (in order)", "w60_242 R6: such reads that could not be served (record dropped)",
    "w60_242 R6: GPU-written memory read through RAM (STALE RISK - must stay 0)", "w60_242 R8: pressure events (span allocation failed)",
    "w60_242 R8: spans released under pressure", "w60_242 R8: allocations served after pressure release",
    "w60_242 R2/R8: bindings over budget (record dropped)", "w60_242 R9: compaction passes", "w60_242 R9: spans relocated by compaction",
    "w60_242 R10: write-back pieces queued for retry", "w60_242 R10: write-back failure marks cleared (retry done)", "w60_242 R10: write-back given up (span pinned - must stay 0)",
    "w60_242 R7: complement uploads with > 64 pieces (heap path)", "w60_242 R7: interval list at its reserve (binding not served)",
    "w60_243: stale-risk reads by other binding types", "w60_243: flips on another thread than submit", "w60_243: deferred write-back bytes no longer GPU-written (dropped)",
    "w60_243: retry-snapshot table full (w60_246: unused, retry list)", "w60_243: retries emitted with their first snapshot", "w60_243: compaction spans skipped (pending use)",
    "w60_243: pressure skipped (unfixable)", "w60_243: baselines over cap",
    "w60_246: write-back PIECES with no span at emit (loss - must stay 0)", "w60_246: written ranges of dropped / not executed records skipped at write-back emit (GPU never wrote them)",
    "w60_246: non-writable / module pieces whose GPU copy equals RAM (the GPU did not change them - not a loss)",
    "w60_246: non-writable / module pieces whose GPU copy DIFFERS from RAM (real loss: logged, retried, then pinned)",
    "w60_246: retry pieces superseded by a newer write-back range of the same bytes", "w60_246: retry pieces clipped to the GPU-written intervals (fresh snapshot)",
    "w60_248 spantab: bindings served by span tables", "w60_248 spantab: spans referenced by span tables", "w60_248 spantab: span tables made",
    "w60_248 spantab: span table not placed - circular ring full / table too big (record dropped)", "w60_248 spantab: span allocations that failed after pressure",
    "w60_248 spantab: R6 GPU -> GPU copies per span piece", "w60_248 spantab: storage bindings >= 47 on the contiguous path",
    "w60_248 wext: extent slots assigned", "w60_248 wext: no free extent slot (binding not measured)", "w60_248 wext: extent read-backs",
    "w60_248 wext: extent read-backs not possible (host ring / FIFO full)", "w60_248 wext: ranges measured",
    "w60_248 wext: writes beyond the mapped extent (all)", "w60_248 wext: writes beyond the mapped extent after the range was measured (LOSS - gate)",
    "w60_248 wext: bytes mapped of measured written bindings", "w60_248 wext: bytes the GPU wrote (measured windows)", "w60_248 wext: write-back copy bytes saved by the measured history",
    "w60_248 wext: measured bytes outside the copied window (deferred write-back)", "w60_248 wext: RAM bytes not written back (outside the measured window)",
    "w60_248 wext: GPU-written interval bytes cut (claimed, not written)", "w60_248 wext: bindings mapped above the 16 MB cap", "w60_248 wext: oversized bindings that fell back to 16 MB",
    "w60_248: write-back pieces skipped as CPU-written with no CPU write seen by write tracking (wbself)", "w60_248 spantab: span tables shared by records of the same epoch (identical words)",
    "w60_249 (C1 / N13, E6 coexistence only, removed with E6): write-back pieces on E6-held pages left to E6 (pieces)",
    "w60_250 (E6 coexistence only, removed with E6): write-back pieces changed after their emit by E6's own GPU writes into RAM (E6's GPU-write log; invisible to OS write tracking) - E6's words kept (e6gw)",
    "w60_250: of the wbself pieces, those in a 64 KB page E6's GPU wrote since the emit (E6 log overrun: not exact, still wbself)",
    "w60_250: CPU-written pieces whose write only a check older than the last 4 saw (w60_248 counted these as wbself)",
    "w60_251 A13 wbage: T2 cold ranges (no earlier copy pending or deferred in their spans)", "w60_251: deferred write-back pieces appended without coalescing (out of address order)",
    "w60_251 A13 wbage: T3 hot ranges whose deferred bytes waited >= NM_WBAGE_MAX passes (emitted first within T3)",
    "w60_251 A13 wbage: span pieces deferred by the per-pass ring share (pacing)", "w60_251 A13 wbage: T1 stable ranges (deferred bytes not written again)",
    "w60_252 R26 NM_WTFULL site A: dirty candidate piece without a baseline slot (change detection skipped; silent)",
    "w60_252 R26 NM_WTFULL site B: new GPU-written range without a baseline slot (rest of the range skipped; silent)",
    "w60_252 R26 NM_WTFULL site C: R5 prune keep-list over cap / re-insert failed (silent)",
    "w60_252 R26 NM_WTFULL site D: word-level cut list (4096) full in nm_wbs_cut (silent)",
    "w60_252 R26: piece cut dropped because the write-tracking cut list (4096) was full (no counter before w60_252; silent)",
    "w60_252 R26 instrument: keys with no baseline (hash 0) at an R5 prune", "w60_252 R26 instrument: keys inside a GPU-written range but no longer a piece start at an R5 prune (stale)",
    "w60_252 R26 wtrecl: baseline keys deleted at once when the piece left GPU ownership (backward-shift deletion)",
    "w60_252 R26 wtrecl: on-demand prunes (an insert found the table full / probe run long, inside the check)",
    "w60_252 R26 wtrecl: pieces handled conservatively without a baseline (change treated as unknown: CPU bytes win) - NOT silent",
    "w60_252 R26 wtrecl: write-tracking cut list flushed mid-check (cut list full: applied in parts, nothing dropped)",
    "w60_253 R27 instrument: NM_PTTBF site 1 - the circular part of the ring was full when the span table was placed",
    "w60_253 R27 instrument: NM_PTTBF site 2 - the record's span table would exceed PT_TAB_MAXW words (before the binding)",
    "w60_253 R27 instrument: NM_PTTBF site 3 - pt_tab_put refused the binding (table words / binding number / span count)",
    "w60_253 R27 ptfix: span tables placed in the fence-backed table slab (circular part full)", "w60_253 R27 ptfix: bytes of span tables placed in the table slab",
    "w60_253 R27 ptfix: bounded waits for GPU retirement of table-slab blocks (marker emitted, not yet complete)", "w60_253 R27 ptfix: bounded waits that timed out",
    "w60_253 R27 ptfix: span tables NOT placed after the slab + bounded wait (record dropped, counted in records dropped - GATE)",
    "w60_253 R27 ptfix: table dedupe hits refused (slab block no longer owned by that table; defensive, expected 0)",
    "w60_253 R27 ptfix: table-slab block runs reclaimed after their marker completed (fence-backed)",
    "w60_254 R29: write-tracking page generations not recorded (wbself page table chain full / no memory / candidate list overflow)",
    "w60_254 R29: wbself page table cleared early (half full / chain full): pieces emitted before can no longer tell",
    "w60_254 R29: write-back pieces changed with 'cannot tell' (treated as CPU-written, not wbself: a real wbself could hide here)",
    "w60_254 R29: of them 'cannot tell' because the page table overflowed / was cleared (the rest: page not watchable)",
    "w60_254 R29: tess / GS user-data slot (C5_TUD_N 4096) reused while its previous draw was still copying it (live slot)",
    "w60_254 R29: tess / GS user-data slots taken beyond C5_TUD_N in one flip (modulo wrap inside a flip)",
    "w60_254 R30: C5 circular part full - read-binding copy refused at record time (c5_bind)",
    "w60_254 R30: C5 circular part full - index copy refused at record time (index / quad list)",
    "w60_254 R30: C5 circular part full - tess / GS user-data copy refused at record time",
    "w60_254 R30: C5 circular part full - submit-time take refused (R6 copy / span table: handled by their own paths)",
    "w60_254 R30: record-time copies refused in the end (draw NOT recorded; whole run)",
    "w60_254 R30: of them while the frame window submits (records the window would execute: image loss - GATE line)",
    "w60_254 R30: bytes asked by the record-time copies the circular part refused (first attempt)",
    "w60_254 R30 ringfix: circular tail moved early (epochs whose records were resolved and whose marker completed)",
    "w60_254 R30 ringfix: circular bytes retired early (before the fixed C5_LEAD + 1 flips)",
    "w60_254 R30 ringfix: bounded waits for an emitted frame marker (no lock held)", "w60_254 R30 ringfix: bounded waits that timed out",
    "w60_254 R30 ringfix: refused copies recorded after the early retirement / wait",
    "w60_256 R31 (--ngf-mem-wbupto): nm_wb_drain_upto calls", "w60_256 R31: write-back entries drained by nm_wb_drain_upto",
    "w60_256 R31: nm_wb_drain_upto found another thread draining (returned 0, retried by the caller)", "w60_256 R31: nm_wb_drain_upto returned 0 (an entry <= v still pending)",
    "w60_256 R31: nm_wb_drain_upto with the option off / no write-back (read-only check)", "w60_256 R31: entries drained out of tag order (must be 0; GATE)",
    "w60_256 R31: pending write-back pieces cancelled by an unmap (marked)", "w60_256 R31: cancelled pieces skipped at the drain (NM_WBUNMAP)",
    "w60_256 R31: host ring + deferred list full - back-pressure (wait for the oldest emitted serial, drain, retry)", "w60_256 R31: back-pressure placed the piece",
    "w60_256 R31: back-pressure could not place the piece (deferred as before; nm_wb_drain_upto reports it pending)", "w60_256 R31: submit thread waited for a drain of another thread (bounded)",
    "w60_256 R31: submit-thread drain ownership timed out (write tracking ran beside a drain; GATE)", "w60_256 R31: own writes noted (nm_own_write: baselines + pending snapshots renewed)",
    "w60_256 R31: own writes without drain ownership (bounded wait timed out; GATE)",
    "w60_256 R31: nm_wb_drain_upto returned 0 for deferred / retry pieces that may hold bytes of serial <= v (not yet copied)",
    "w60_257 capfix (--ngf-mem-capfix): kept-region slots retired through SPAN_SLOT (released by completion serial)", "w60_257 capfix: SPAN_SLOT refused (cap) - slot retired the old way (same tag rule)",
    "w60_257 capfix: SPAN_SLOT slots released (completed serial >= tag)", "w60_257 capfix: SPAN_SLOT release of a slot that was not queued (must be 0; GATE)",
    "w60_257 capfix: write-back pieces of cold GPU-written spans emitted first", "w60_257 capfix: bytes of those cold pieces",
    "w60_257 capfix: cold pieces the per-pass pacing share would have deferred (exempt)", "w60_257 capfix: span allocation failures (after pressure)",
    "w60_257 capfix: failures with > 120 MB GPU-written bytes used within 2 epochs (STOP rule: report, never enlarge)", "w60_257 capfix: cold pieces with a write tag (lag sample count)",
    "w60_257 capfix: sum of their emit lag (frames from the last GPU write to the copy)", "w60_257 capfix: cold GPU-written spans with write-back still incomplete after pressure gc (sum over pressure events)",
    "w60_257 NM_UMOV site: unmap queue overflow (nm_unmap_apply)", "w60_257 NM_UMOV site: interval split with the list full (nm_iv_cut)",
    "w60_258 wbcold: write-back pieces emitted in the cold class (span not bound in the recording epoch, or overdue)", "w60_258 wbcold: bytes of those cold pieces",
    "w60_258 wbcold: of them overdue (A13 deferral age >= NM_WBAGE_MAX: bounded latency kept)", "w60_258 wbcold: write-back copies that did NOT refresh the span's use epoch (fence tag only)",
    "w60_258 wbcold: emit passes with the option", "w60_258 wbcold: ticks spent in those emit passes",
    "w60_259 F4 umbig: game release events merged into the newest queued range", "w60_259 F1 wbnopace: emit passes with deferred pieces that ran without the pacing share",
    "w60_259 F5: crash-path report sections skipped (C5 lock held at the crash, try-lock timed out)",
    "w60_260 F2 wbflush: copy-only write-back batches emitted from nm_wb_drain_upto (no game submit)", "w60_260 F2: span pieces put by those batches",
    "w60_260 F2: bytes put by those batches", "w60_260 F2: batch not emitted - a frame execution holds the emission lock (pending, no wait)",
    "w60_260 F2: batch not emitted - records submitted but not executed (their xser + 1 tags name the next execution)",
    "w60_260 F2: batch not emitted - the previous F2 batch has not completed (one in flight)", "w60_260 F2: batch not emitted - host ring / FIFO full (pending; next poll)",
    "w60_260 F2: frame executions that waited for an F2 batch to finish appending (emission lock)",
    "w60_260 F2: write-back entries carrying bytes of an older serial than their tag (origin tracked)"};
static volatile u64 g_nm_n[NM_N];
static void nm_cnt(u32 r, u64 v) { __atomic_add_fetch(&g_nm_n[r], v, __ATOMIC_RELAXED); }
#include "ngf_retire.c"   /* w60_256: shared GPU-completion release module (NGF_RETIRE_DESIGN.md; --ngf-retire, dev, off) */
static int g_ngf_mem_wbupto;   /* w60_256 R31 (--ngf-mem-wbupto, dev, off; needs --ngf-p1cr): nm_wb_drain_upto from any thread, unmap cancel, own-write note, ring back-pressure */
enum { NM_UM_N = 4096 };   /* w60_242 R7: was 256 (overflow drops every GPU-written range) */
/* w60_259 F4 (--ngf-mem-umbig, dev, OFF; needs --ngf-p1cr; Q23: 1-3 NM_UMOV silent losses under --ngf-validate = more than NM_UM_N
   game release events between two nm_unmap_apply calls): with the option the queue holds NM_UM_BIG events (1 MB host RAM, not the
   kept region) and a release adjacent to / overlapping the newest queued one is merged into it (same address set -> the same cut and
   the same write-back cancel). Off: NM_UM_N, no merge - byte-identical behaviour (the arrays are only larger). */
enum { NM_UM_BIG = 65536 }; static int g_ngf_mem_umbig;
/* w60_259 F4 (evidence correction, 6 Dec): Q23's NM_UMOV was the nm_iv_cut SPLIT site (426 release events in the whole run: the 4096
   queue cannot overflow; w60_256's counter text said 'queue full' for both sites; = N442 n442v). Under --ngf-validate write tracking
   cuts far more CPU-written words (q23 4.3-16 MB vs q22 34 KB), each cut can split an interval, and the list (NM_IV_N 8192) fills ->
   the whole GPU-written list is dropped. The option therefore also raises the written-interval list and write tracking's check arrays
   (R7: they must cover every interval) to NM_IV_BIG; ~5 MB host RAM, not the kept region. Off: every limit as before. */
#define NM_IVCAP (OW_GROW() ? (u32)NM_GMAX : g_ngf_mem_umbig ? (u32)NM_IV_BIG : (u32)NM_IV_N)
#define NM_RHCAP (OW_GROW() ? (u32)NM_GMAX : g_ngf_mem_umbig ? (u32)NM_IV_BIG : (u32)NM_RH_N)
typedef struct { u64 va, len; } NmUm; static NmUm *g_nm_um, *g_nm_umq; static u32 g_nm_num, g_nm_umc, g_nm_umpk; static volatile int g_nm_umlk, g_nm_umovf;
/* w60_259 F1 (--ngf-mem-wbnopace, dev, OFF; acts with --ngf-mem-wbage): no fixed per-pass ring share while pieces are deferred
   (A13 pacing = 1 / g_nm_wbpace of the ring; N445 / host: write-back throughput capped at ~22 MB per pass); a full ring then uses R31
   back-pressure (with --ngf-mem-wbupto) or defers as before. Same order, same guarantees; no GPU wait added. */
static int g_ngf_mem_wbnopace;
static int g_ngf_mem_wbjournal; static u64 g_nm_wbj_n;   /* w46_m9_15 (--ngf-mem-wbjournal, dev, default off; measurement only): NGF write-back / own stores into game memory go into the heap watcher journal (hw_note kinds 6 / 7) */
/* w60_260 F2 (--ngf-mem-wbflush, dev, OFF; needs --ngf-p1cr --ngf-mem-wbupto --ngf-mem-wbage; P1_F2_DESIGN.md s2-s9): deferred / retry
   write-back pieces of a completed serial are emitted by nm_wb_drain_upto itself as a copy-only native submission (BARRIER, COPY_TO_HOST,
   FLUSH, MARKER = ++g_nm_xser), so a label never waits for a game submit (the Q24 / Q25 / Q26 cycle). g_nm_exlk: leaf lock held by
   c5_execute for a whole execution (option on only); F2 only try-locks it. F2 runs only while no record is submitted-but-not-executed
   (g_c5_nord == 0; s9 hazard). Every write-back entry carries its ORIGIN (oldest serial whose bytes it may hold); pending = origin <= v.
   Option off: no lock taken, origin == tag everywhere -> byte-identical behaviour. Native; no PS4 state, no command words, nothing from E6. */
/* n280 MKINJECT (--ngf-mk-inject, dev TEST, OFF): a BARRIER record between every write-back / frame FLUSH and its MARKER - deterministically
   reproduces 'records after the FLUSH' (the 10-20 s label-hold freeze with --ngf-mk-nosplit; must not freeze with the n280 fix) */
static int g_n280_inj; static u64 g_n280_injn;
static int g_ngf_mem_wbflush; static volatile int g_nm_exlk; static u32 g_nm_porg, g_nm_wborgn, g_nm_f2ser;
static u64 g_nm_hw_hr, g_nm_kdem, g_nm_kfail;   /* w60_263: host write-back ring high-water (bytes in flight), kept-region demand peak (spans in use + ask at a failure), failures */
static int nm_exlk_try(void) { return !__atomic_exchange_n(&g_nm_exlk, 1, __ATOMIC_ACQUIRE); }
static void nm_exlk_drop(void) { __atomic_store_n(&g_nm_exlk, 0, __ATOMIC_RELEASE); }
static void nm_cnt(u32 r, u64 v);
static void nm_exlk_take(void) { if (nm_exlk_try()) return; nm_cnt(NM_F2XW, 1); while (!nm_exlk_try()) __builtin_ia32_pause(); }   /* held only for one bounded F2 batch */
static volatile int g_c5_fatal;   /* w60_259 F5: set by e3_fatal_summary (crash / fatal path); read by ngf_c5_report / nm_report */
static void nm_unmap_hook(u64 va, u64 len);
static void w47_rl_unmap(u64 va, u64 len); static u64 g_w47_um[8];   /* w47 R3 (diagnostics, counts only; ngf_c5.c): 0 release events, 1 with pending write-back pieces, 2 such pieces, 3 with GPU-written data held, 4 inside a watched job destination not yet complete, 5 inside a watched small-copy destination, 6 write-back pages WRITTEN into memory whose release was queued and not yet applied, 7 first such address */
static u64 g_nm_wtcur;   /* w60_207: this subscriber's write-tracking journal cursor */
/* ---- w60_255 P1C-CAP step 1 (dev, off): --ngf-mem-capdiag - observation only, changes no decision.
   (1) one CAPDIAG line per epoch inside the window (<= 300 lines; then every 10th): kept top, live spans by class (GPU-written /
       CPU-only), GPU-written spans + bytes by epochs since last use (0 / 1 / 2 / 3-5 / 6+) and by flips since the last GPU write, why
       the gc keeps the GPU-written spans not used in the current epoch, slots (ready / retired-waiting / largest ready run), and the
       epoch's deltas: span allocations (top / reused), releases (clean / evict / move), pressure (events, ms), failures, asks by size,
       uploads, records resolved, drops, retired waits, write-back queue.
   (2) at the first span-allocation failure: the same classes + the 20 largest GPU-written ranges (spans mapped, use age, write age,
       written back) - printed by the next CAPDIAG line (never under c5_lock).
   (3) the window's allocation / free trace -> Logs\captures\capdiag_trace.csv (k,ep,xs,sl,si,x) for the offline grid / TLSF replay
       (p1ccap\replay.py): k 0 window start, 1 span placed (x bit0 wr, bit1 from the top), 3 released clean, 4 released by evict,
       5 retired by a move / compaction, 6 a binding's ask (sl missing spans, si game address, x bytes | wr << 63), 7 allocation
       failure (sl missing spans, si address, x bytes), 8 executed frame (x = completed marker), 9 epoch line; frees carry the
       fence tag in sl (the slot is reusable once the completed marker >= tag).
       w60_258 (same option): 10 span-served binding, once per (address, bytes, epoch) (sl spans, si address, x bytes | wr << 63 |
       overlaps GPU-written << 62); 11 gc release of a span (sl last-use epoch, si span index, x last GPU-write serial << 32 |
       write-back-complete serial); 12 at every allocation failure the pressure classes (nm_cd_pcls). */
static int g_ngf_mem_capdiag;
static u64 g_nm_cdba, g_nm_cdmiss;   /* the binding being placed (address, missing spans) */
enum { NM_CD_EV_N = 1 << 19, NM_CD_FB = 8192 };
typedef struct { u32 k, ep, xs, sl; u64 si, x; } NmCdEv;
static NmCdEv *g_nm_cdev; static u32 g_nm_ncdev; static u64 g_nm_cdovf;
static u32 g_nm_cdrk = 5; static u64 g_nm_cdsi = ~0ull;   /* reason / span of the next nm_fr_put(_t) (set by the caller) */
static u64 g_nm_cdask[6], g_nm_cdpr_n, g_nm_cdpr_tk, g_nm_cdpr_mx, g_nm_cdal_top, g_nm_cdal_re, g_nm_cdfr[3];
static u32 g_nm_cdfail, g_nm_cdlines, g_nm_cdfbn; static int g_nm_cdfbp; static char g_nm_cdfb[NM_CD_FB];
/* ---- w60_257 P1C-CAP step 2 (dev, off): --ngf-mem-capfix (needs --ngf-p1cr). N437 / N440 (w60_255 / 255b capdiag): the failure is
   retention of COLD GPU-written spans whose write-back has not completed (a2 first failure: 974 'write-back not complete', 678 young;
   used within 2 epochs 89 MB < 128 MB). (1) ONLY with --ngf-mem-capfix-wb (A/B variant: in the host repro it floods the 64 MB ring - every
   piece deferred ring-full, pressure releases 2541 -> 3; w36 NOTES w60_257): nm_wb_emit: write-back pieces of cold spans (not used in the recording epoch) are put
   FIRST and are exempt from the A13 per-pass pacing share, so their write-back completes within the next frames and the pressure gc
   can release them. (2) kept-region slots the gc retires go through the shared retire module, kind SPAN_SLOT (ngf_retire.c,
   NGF_RETIRE_DESIGN.md): the slot gets its tag as before AND is marked queued (g_nm_fq: not ready) and becomes ready only when the completed
   serial >= its last-use tag (free callback under c5_lock = lock_cb); the allocator polls (under c5_lock) before placing and in
   nm_fr_pending, whose bounded waits now also cover queued slots. Same tag rule as --ngf-mem-lasttag: never reused before the GPU
   finished. (3) every allocation failure counts the GPU-written bytes used within 2 epochs (the stop-rule number) -> GATE line.
   No size change (128 MB kept region, host ring, C5 ring untouched). */
static u64 g_nm_umov1[6];   /* w60_257: first NM_UMOV - site (1 queue, 2 split), intervals, o, epoch, executed serial, caller tag */
static u32 g_nm_cutsite;   /* w60_257: caller of nm_iv_cut (1 unmap, 2 gc evict, 3 ramchk, 4 wt) */
static int g_ngf_mem_capfix, g_ngf_mem_capfix_wb;   /* w60_257: --ngf-mem-capfix; --ngf-mem-capfix-wb = its write-back variant (1) (A/B: the host repro floods the ring with it) */
/* ---- w60_258 working-set redesign D1 (dev, off): --ngf-mem-wbcold (needs --ngf-p1cr + --ngf-mem-wbage). N441 / N444 heavy lodge
   (w36 NOTES 5 Dec ~22:00): live GPU-written spans stay because their write-back is late, not because records still use them.
   (1) A write-back copy no longer counts as a use of the span for the epoch age (g_nm_su): it keeps its fence tag (g_nm_sx = the copy's
       frame) and its in-flight count (g_nm_spq), which already stop every release / reuse until the copy completed and was drained.
       Before, each (often deferred) copy made the span 'used this epoch' again, so a span written once stayed young for epochs.
   (2) Emit order inside the SAME pacing share (pb0 not reset, NM_WBAGE_MAX bound kept): pass 0 = pieces of spans no record bound in
       the recording epoch (they become releasable once written back), oldest use first, plus A13 ranges deferred >= NM_WBAGE_MAX
       passes (overdue); pass 1 = the rest in A13 order. Same pieces, same bytes, same ring, same budget; no new wait (the existing
       per-submission drain applies only completed copies). Not capfix-wb (that exempted cold pieces from the share: ring flood). */
static int g_ngf_mem_wbcold;
static u64 g_nm_emtk, g_nm_emn;   /* w60_258: nm_wb_emit ticks / passes (emit only; g_nm_wbtk also holds the drain) */
static u8 g_nm_fq[NM_SLOTS];   /* retired slot queued in SPAN_SLOT (not ready until its free callback; g_nm_ftag keeps the tag) */
static u64 g_nm_cf_rubmax, g_nm_cf_rublast, g_nm_cf_lagmax, g_nm_cf_nwbmax; static u32 g_nm_cf_nrub;
static int nm_cf_lock(int on) { if (on) c5_lock(); else c5_unlock(); return 1; }   /* SPAN_SLOT lock_cb: the region lock is c5_lock */
static void nm_cf_free(u64 off, u64 b) {   /* SPAN_SLOT free_cb (c5_lock held): the queued slot becomes ready (stored tag 0 = completed) */
    (void)b; u64 sl = off >> NM_SH; if (sl < NM_SLOTSR && g_nm_ftag[sl] && g_nm_fq[sl] && (int)(nr_serial_done() - (g_nm_ftag[sl] - 1)) >= 0) { g_nm_fq[sl] = 0; nm_cnt(NM_CFREL, 1); } else nm_cnt(NM_CFBAD, 1); }
static u32 nm_iv_first(u64 a); static int nm_fr_ok(u64 sl, u32 d); static int nm_slot(u64 si, int make);
static void nm_cd_line(u32 s);
static void nm_cd_ev(u32 k, u64 sl, u64 si, u64 x) {
    if (!g_nm_cdev) return; if (g_nm_ncdev >= NM_CD_EV_N) { g_nm_cdovf++; return; }
    NmCdEv *e = &g_nm_cdev[g_nm_ncdev++]; e->k = k; e->ep = (u32)g_c5_ep; e->xs = g_nm_xser; e->sl = (u32)sl; e->si = si; e->x = x; }
static void nm_cd_place(u64 at, u64 si, int top) {   /* under c5_lock: a span got slot at */
    if (!g_ngf_mem_capdiag) return; if (top) g_nm_cdal_top++; else g_nm_cdal_re++; nm_cd_ev(1, at >> NM_SH, si, (u64)(top ? 2 : 0)); }
static void nm_cd_free(u64 off, u32 tag) {   /* under c5_lock: nm_fr_put(_t) retired slot off (reason g_nm_cdrk) */
    if (!g_ngf_mem_capdiag) return; u32 r = g_nm_cdrk >= 3 && g_nm_cdrk <= 5 ? g_nm_cdrk : 5; g_nm_cdfr[r - 3]++; nm_cd_ev(r, tag, g_nm_cdsi, off >> NM_SH); }
static void nm_cd_s(const char *s) { while (*s && g_nm_cdfbn + 1 < NM_CD_FB) g_nm_cdfb[g_nm_cdfbn++] = *s++; g_nm_cdfb[g_nm_cdfbn] = 0; }
static void nm_cd_d(u64 v) { char b[24]; int n = 0; do { b[n++] = (char)('0' + v % 10); v /= 10; } while (v && n < 23); char o[24]; for (int i = 0; i < n; i++) o[i] = b[n - 1 - i]; o[n] = 0; nm_cd_s(o); }
static void nm_cd_x(u64 v) { char o[20]; int n = 0; o[n++] = '0'; o[n++] = 'x'; int st = 0; for (int i = 60; i >= 0; i -= 4) { u32 q = (u32)(v >> i) & 15; if (q || st || !i) { st = 1; o[n++] = (char)(q < 10 ? '0' + q : 'a' + q - 10); } } o[n] = 0; nm_cd_s(o); }
/* classes (under c5_lock). why = the first reason the gc keeps a GPU-written span not used in the current epoch:
   0 young (unused < evict-age epochs), 1 last use by a record not executed yet (sx > xser), 2 no GPU-write tag (sw 0),
   3 write-back not complete (swb < sw), 4 write-back failed (swf), 5 pinned / deferred (PIN | DEF), 6 write-back entries in flight,
   7 releasable now (every condition met: the next gc pass releases it) */
typedef struct { u64 live, gw, gwb, cpu, cpuold, ag[5], agb[5], wa[6], why[8], rdy, pend, big, top; } NmCdC;
static u32 nm_cd_ab(u64 a) { return a == 0 ? 0 : a == 1 ? 1 : a == 2 ? 2 : a < 6 ? 3 : 4; }
static u64 nm_cd_gwb(u64 va) { u64 ve = va + NM_SPAN, b = 0;
    for (u32 i = nm_iv_first(va); i < g_nm_niv && g_nm_ivl[i] < ve; i++) { u64 lo = g_nm_ivl[i] > va ? g_nm_ivl[i] : va, hi = g_nm_ivh[i] < ve ? g_nm_ivh[i] : ve; if (hi > lo) b += hi - lo; }
    return b; }
static void nm_cd_cls(NmCdC *c) {
    h_memset(c, 0, sizeof *c); u32 d = udr_marker_done(g_nr_vk); u64 ep = g_c5_ep, run = 0;
    for (u64 sl = 0; sl < NM_SLOTSR; sl++) { if (nm_fr_ok(sl, d)) { c->rdy++; if (++run > c->big) c->big = run; } else { run = 0; if (g_nm_ftag[sl]) c->pend++; } }
    c->top = g_c5_perm;
    for (u32 h = 0; h < NM_MAP_N; h++) { u64 k = g_nm_sk[h]; if (!k) continue; c->live++;
        u64 b = nm_cd_gwb((k - 1) << NM_SH), age = ep > g_nm_su[h] ? ep - g_nm_su[h] : 0;
        if (!b) { c->cpu++; if (age >= 6) c->cpuold++; continue; }
        u32 ab = nm_cd_ab(age); c->gw++; c->gwb += b; c->ag[ab]++; c->agb[ab] += b;
        c->wa[g_nm_sw[h] ? nm_cd_ab((u64)(g_nm_xser + 1 - g_nm_sw[h])) : 5]++;
        if (!age) continue;
        u32 w = age < g_ngf_mem_evict_age ? 0 : g_nm_sx[h] > g_nm_xser ? 1 : !g_nm_sw[h] ? 2 : g_nm_swb[h] < g_nm_sw[h] ? 3 : g_nm_swf[h] ? 4 : (g_nm_sfl[h] & (NM_SF_PIN | NM_SF_DEF)) ? 5 : g_nm_spq[h] ? 6 : 7;
        c->why[w]++; } }
static void nm_cd_cls_s(const NmCdC *c) {   /* into the snapshot text */
    nm_cd_s(" top KB "); nm_cd_d(c->top >> 10); nm_cd_s(" live "); nm_cd_d(c->live); nm_cd_s(" gw "); nm_cd_d(c->gw); nm_cd_s(" ("); nm_cd_d(c->gwb >> 10);
    nm_cd_s(" KB) cpu "); nm_cd_d(c->cpu); nm_cd_s(" (unused 6+ "); nm_cd_d(c->cpuold); nm_cd_s(")\n        gw spans / KB by epochs since last use 0 / 1 / 2 / 3-5 / 6+:");
    for (u32 i = 0; i < 5; i++) { nm_cd_s(" "); nm_cd_d(c->ag[i]); nm_cd_s("/"); nm_cd_d(c->agb[i] >> 10); }
    nm_cd_s("\n        gw spans by flips since the last GPU write 0 / 1 / 2 / 3-5 / 6+ / no tag:"); for (u32 i = 0; i < 6; i++) { nm_cd_s(" "); nm_cd_d(c->wa[i]); }
    nm_cd_s("\n        gw spans not used this epoch, kept because: young "); nm_cd_d(c->why[0]); nm_cd_s(", record not executed "); nm_cd_d(c->why[1]); nm_cd_s(", no write tag "); nm_cd_d(c->why[2]);
    nm_cd_s(", write-back not complete "); nm_cd_d(c->why[3]); nm_cd_s(", write-back failed "); nm_cd_d(c->why[4]); nm_cd_s(", pinned / deferred "); nm_cd_d(c->why[5]); nm_cd_s(", entries in flight "); nm_cd_d(c->why[6]);
    nm_cd_s(", releasable "); nm_cd_d(c->why[7]); nm_cd_s("\n        slots ready "); nm_cd_d(c->rdy); nm_cd_s(", retired waiting for the GPU "); nm_cd_d(c->pend); nm_cd_s(", largest ready run "); nm_cd_d(c->big); nm_cd_s("\n"); }
/* w60_258 capdiag: what keeps the live spans at an allocation failure, by the PRESSURE release rules (nm_span_gc_m pr = 1), first
   matching: [0] GPU-written, bound in the recording epoch; [1] its last record / copy not executed (sx > xser); [2] write-back copy in
   flight or deferred (spq / DEF); [3] write-back failed / pinned; [4] write-back not complete otherwise (swb < sw); [5] releasable;
   [6] CPU-only spans (no GPU-written bytes). Trace event k12: sl = [0] | [6] << 16, si = [1] << 32 | [2], x = [3] << 48 | [4] << 32 | [5]. */
static void nm_cd_pcls(u64 *v) {
    for (u32 i = 0; i < 7; i++) v[i] = 0;
    for (u32 h = 0; h < NM_MAP_N; h++) { u64 k = g_nm_sk[h]; if (!k) continue;
        if (!nm_cd_gwb((k - 1) << NM_SH)) { v[6]++; continue; }
        u32 c = g_nm_su[h] >= g_c5_ep ? 0 : g_nm_sx[h] > g_nm_xser ? 1 : (g_nm_spq[h] || (g_nm_sfl[h] & NM_SF_DEF)) ? 2 : (g_nm_swf[h] || (g_nm_sfl[h] & NM_SF_PIN)) ? 3 : (g_nm_sw[h] && g_nm_swb[h] < g_nm_sw[h]) ? 4 : 5;
        v[c]++; } }
static void nm_cd_fail(u64 a, u64 bytes, u64 miss, int wr) {   /* under c5_lock: a span allocation failed (after pressure) */
    if (!g_ngf_mem_capdiag) return; nm_cd_ev(7, miss, a, bytes | ((u64)(wr != 0) << 63));
    { u64 v[7]; nm_cd_pcls(v); nm_cd_ev(12, (v[0] & 0xFFFF) | (v[6] & 0xFFFF) << 16, v[1] << 32 | v[2], v[3] << 48 | v[4] << 32 | v[5]);   /* w60_258 */
      if (!g_nm_cdfail) { nm_cd_s("    CAPDIAG FIRST FAILURE pressure classes (w60_258): bound this epoch "); nm_cd_d(v[0]); nm_cd_s(", not executed "); nm_cd_d(v[1]); nm_cd_s(", copy in flight / deferred "); nm_cd_d(v[2]);
          nm_cd_s(", wb failed / pinned "); nm_cd_d(v[3]); nm_cd_s(", wb not complete "); nm_cd_d(v[4]); nm_cd_s(", releasable "); nm_cd_d(v[5]); nm_cd_s(", CPU-only "); nm_cd_d(v[6]); nm_cd_s("\n"); } }
    if (g_nm_cdfail++) return;
    NmCdC c; nm_cd_cls(&c); u32 d = udr_marker_done(g_nr_vk);
    nm_cd_s("    CAPDIAG FIRST FAILURE ep "); nm_cd_d(g_c5_ep); nm_cd_s(" xser "); nm_cd_d(g_nm_xser); nm_cd_s(" done "); nm_cd_d(d); nm_cd_s(" ask "); nm_cd_d(bytes); nm_cd_s(" B (");
    nm_cd_d(miss); nm_cd_s(" missing spans) wr "); nm_cd_d((u64)(wr != 0)); nm_cd_s(" at "); nm_cd_x(a); nm_cd_s("\n       "); nm_cd_cls_s(&c);
    enum { T = 20 }; u32 ti[T], nt = 0;   /* the 20 largest GPU-written ranges */
    for (u32 i = 0; i < g_nm_niv; i++) { u64 b = g_nm_ivh[i] - g_nm_ivl[i]; u32 p = nt < T ? nt++ : T;
        if (p == T) { if (b <= g_nm_ivh[ti[T - 1]] - g_nm_ivl[ti[T - 1]]) continue; p = T - 1; }
        while (p > 0 && g_nm_ivh[ti[p - 1]] - g_nm_ivl[ti[p - 1]] < b) { ti[p] = ti[p - 1]; p--; } ti[p] = i; }
    nm_cd_s("        largest GPU-written ranges (of "); nm_cd_d(g_nm_niv); nm_cd_s("): game lo, KB, spans mapped, epochs since last use min / max, flips since last GPU write min / max, spans written back, spans with write-back pending / failed / pinned\n");
    for (u32 j = 0; j < nt; j++) { u32 i = ti[j]; u64 lo = g_nm_ivl[i], hi = g_nm_ivh[i], nsp = 0, umin = ~0ull, umax = 0, wmin = ~0ull, wmax = 0, wbd = 0, pnd = 0;
        for (u64 si = lo >> NM_SH; si <= (hi - 1) >> NM_SH; si++) { int k = nm_slot(si, 0); if (k < 0) continue; nsp++;
            u64 ua = g_c5_ep > g_nm_su[k] ? g_c5_ep - g_nm_su[k] : 0; if (ua < umin) umin = ua; if (ua > umax) umax = ua;
            if (g_nm_sw[k]) { u64 wa = (u64)(g_nm_xser + 1 - g_nm_sw[k]); if (wa < wmin) wmin = wa; if (wa > wmax) wmax = wa; if (g_nm_swb[k] >= g_nm_sw[k] && !g_nm_swf[k]) wbd++; }
            if (g_nm_spq[k] || g_nm_swf[k] || (g_nm_sfl[k] & (NM_SF_PIN | NM_SF_DEF))) pnd++; }
        nm_cd_s("          "); nm_cd_x(lo); nm_cd_s(" "); nm_cd_d((hi - lo) >> 10); nm_cd_s(" KB spans "); nm_cd_d(nsp); nm_cd_s(" use "); nm_cd_d(umin == ~0ull ? 0 : umin); nm_cd_s("/"); nm_cd_d(umax);
        nm_cd_s(" write "); if (wmin == ~0ull) nm_cd_s("-/-"); else { nm_cd_d(wmin); nm_cd_s("/"); nm_cd_d(wmax); } nm_cd_s(" wb "); nm_cd_d(wbd); nm_cd_s(" pend "); nm_cd_d(pnd); nm_cd_s("\n"); } }
static void nm_rf_reset(void);
static void nm_wb_opt_check(void) {   /* w60_262b: write-back option dependencies (order matters: wbupto first) */
    if (g_ngf_mem_wbupto && (!g_ngf_p1cr || !g_ngf_mem_wb2)) {   /* w60_256 R31: the protection table (no shared VirtualQuery cache) and the P1c-R bookkeeping */
        g_ngf_mem_wbupto = 0; say("    w60_256 R31 DISABLED: --ngf-mem-wbupto needs --ngf-p1cr (this run uses the submit-thread drain only)\n"); }
    if (g_ngf_mem_wbcold && (!g_ngf_p1cr || !g_ngf_mem_wb2 || !g_ngf_mem_wbage)) {   /* w60_258 D1 */
        g_ngf_mem_wbcold = 0; say("    w60_258 WBCOLD DISABLED: --ngf-mem-wbcold needs --ngf-p1cr and --ngf-mem-wbage (this run uses the A13 order)\n"); }
    if (g_ngf_mem_wbnopace && (!g_ngf_p1cr || !g_ngf_mem_wbage)) {   /* w60_259 F1: pacing exists only with A13 */
        g_ngf_mem_wbnopace = 0; say("    w60_259 WBNOPACE DISABLED: --ngf-mem-wbnopace needs --ngf-p1cr and --ngf-mem-wbage (no pacing to remove)\n"); }
    if (g_ngf_mem_wbnopace && !g_ngf_mem_wbupto) {   /* w60_262 (after the wbupto check): without R31 back-pressure F1 makes every pass fill the host ring
        and the next defers almost all (r261a scenario a: 701 spans deferred / in flight, 0 releasable, record dropped) */
        g_ngf_mem_wbnopace = 0; say("    w60_262 WBNOPACE DISABLED: --ngf-mem-wbnopace needs --ngf-mem-wbupto (back-pressure; without it the pacing share stays)\n"); }
    if (g_ngf_mem_wbflush && (!g_ngf_mem_wbupto || !g_ngf_mem_wbage)) {   /* w60_260 F2 (after the wbupto check: wbupto implies p1cr + wb2) */
        g_ngf_mem_wbflush = 0; say("    w60_260 WBFLUSH DISABLED: --ngf-mem-wbflush needs --ngf-p1cr --ngf-mem-wbupto --ngf-mem-wbage (deferred pieces wait for the next game submit)\n"); }
    if (g_ngf_mem_umbig && !g_ngf_p1cr) { g_ngf_mem_umbig = 0; say("    w60_259 UMBIG DISABLED: --ngf-mem-umbig needs --ngf-p1cr (the 256-entry queue stays)\n"); }
}
static void nm_reset(void) {   /* window start, under c5_lock (the kept region restarts at C5_ALIGN) */
    nm_rf_reset();   /* w60_254 R30 */
    if (g_ngf_mem_capdiag) { if (!g_nm_cdev) g_nm_cdev = (NmCdEv *)calloc(NM_CD_EV_N, sizeof(NmCdEv)); g_nm_ncdev = 0; g_nm_cdovf = 0; g_nm_cdfail = 0; g_nm_cdfbn = 0; g_nm_cdfbp = 0; g_nm_cdfb[0] = 0; g_nm_cdlines = 0; nm_cd_ev(0, 0, 0, 0); }   /* w60_255 capdiag */
    g_w50_ptgen++; h_memset(g_nm_sk, 0, sizeof g_nm_sk); g_nm_niv = 0; h_memset(g_nm_dd, 0, sizeof g_nm_dd); h_memset(g_nm_tb, 0, sizeof g_nm_tb); g_nm_ntb = 0; g_nm_nspan = 0;
    g_nm_ncp = 0; g_nm_norph = 0; g_nm_nfr = 0; h_memset(g_nm_ftag, 0, sizeof g_nm_ftag); h_memset(g_nm_umov1, 0, sizeof g_nm_umov1); h_memset(g_nm_fq, 0, sizeof g_nm_fq);   /* (the kept region restarts: no retired span survives the window reset) */
    if (g_ngf_mem == 1 && g_ngf_mem_wt && g_wts_on) wts_clear(1);   /* w60_220: client 1 pending set from the window start */
    else if (g_ngf_mem == 1 && g_ngf_mem_wt) { g_wt_on = 1; g_nm_wtcur = __atomic_load_n(&g_wt_seq, __ATOMIC_ACQUIRE); }   /* w60_207: journal from the window start */
    if (g_ngf_mem == 1) { g_ngf_unmap_hook = nm_unmap_hook;   /* w60_203 (P1c); releases from before the window are not applied to it */
        while (__atomic_exchange_n(&g_nm_umlk, 1, __ATOMIC_ACQUIRE)) { } g_nm_num = 0; g_nm_umovf = 0; __atomic_store_n(&g_nm_umlk, 0, __ATOMIC_RELEASE); }
    if (g_ngf_mem == 1 && !g_nm_ba) { g_nm_ba = (u64 *)calloc(C5_B_N, 8); g_nm_bl = (u32 *)calloc(C5_B_N, 4); if (!g_nm_ba || !g_nm_bl) { free(g_nm_ba); free(g_nm_bl); g_nm_ba = 0; g_nm_bl = 0; } }
    if (g_ngf_mem == 1 && g_ngf_p1cr) {   /* w60_242 R2: slots 0-4 = zero region + bias-table slab (fixed); spans from slot 5; nothing bumps the top but spans */
        g_c5_perm = NM_P1CR_BASE; h_memset(g_nm_sfl, 0, sizeof g_nm_sfl); h_memset(g_nm_spq, 0, sizeof g_nm_spq); g_nm_cpt = 0; h_memset(g_nm_tbtag, 0, sizeof g_nm_tbtag);
        g_nm_ntbfree = 0; for (u32 i = 0; i < NM_TBS_N; i++) g_nm_tbfree[g_nm_ntbfree++] = (u16)(NM_TBS_N - 1 - i); g_nm_nrt = 0; }
    if (g_ngf_p1cr && (g_ngf_mem != 1 || !g_nm_ba || !g_ngf_mem_wb)) {   /* w60_243 (review L3): never refuse written bindings without the span manager */
        g_ngf_p1cr = 0; say("    w60_243 P1C-R DISABLED: --ngf-p1cr needs --ngf-mem --ngf-mem-wb and their tables (this run is NOT a P1c-R run)\n"); }
    nm_wb_opt_check();   /* w60_262b: the write-back option checks (also called by the w45 harness after it sets options) */
    if (g_ngf_mem_capfix && (!g_ngf_p1cr || !g_ngf_mem_wb2 || !g_ngf_mem_gc)) {   /* w60_257 */
        g_ngf_mem_capfix = 0; say("    w60_257 CAPFIX DISABLED: --ngf-mem-capfix needs --ngf-p1cr (span gc + write-back bookkeeping)\n"); }
    if (g_ngf_mem_capfix) { g_ngf_retire = 1; g_nr_kinds |= 1u << NR_SPAN_SLOT; nr_retire_kind(NR_SPAN_SLOT, "kept-region slot", nm_cf_free, nm_cf_lock);
        nr_kind_clear(NR_SPAN_SLOT); g_nm_cf_rubmax = g_nm_cf_rublast = g_nm_cf_lagmax = g_nm_cf_nwbmax = 0; g_nm_cf_nrub = 0; }   /* (the kept region restarts: queued slots are void) */
    pt_reset();   /* w60_248 */
}
/* w60_194: a buffer binding that the span manager resolves at submission (record time: game thread / recording threads) */
/* n263 NGFW journal (--ngf-mem-rmir-dgen-ngfw, dev, OFF): NGF's OWN stores into game memory (GPU write-back, RT read-back / labels through
   nm_own_write) are GPU-produced bytes. A learned range's draw-call snapshot is taken from RAM; when NGF stores GPU results into the range
   AFTER the draw call (and before its submission) those words must come from RAM at the submission, not from the snapshot (the snapshot
   predates them). Ring of the last W50_NJ_N stores (address range + serial); the record keeps the serial at its draw call. */
enum { W50_NJ_N = 1 << 16 };
static u32 g_w50_ngfw; static u64 g_w50_njl[W50_NJ_N], g_w50_njh_[W50_NJ_N]; static volatile u32 g_w50_njh = 1; static volatile u64 g_w50_njn[6];   /* [0] stores noted [1] learned ranges with an NGF store since the draw call [2] pieces taken from RAM at submission [3] journal overrun (whole non-GPU part from RAM) [4] bytes from RAM [5] pieces over the per-range cap */
static volatile u64 g_w50_owiv[3];   /* n264 diag: [0] NGF stores overlapping GPU-written intervals, [1] their bytes, [2] NGF stores (nm_own_write) */
static void w50_nj_note(u64 lo, u64 hi) { if (!g_w50_ngfw || hi <= lo) return; u32 k = __atomic_fetch_add(&g_w50_njh, 1, __ATOMIC_ACQ_REL); g_w50_njl[k & (W50_NJ_N - 1)] = lo; __atomic_store_n(&g_w50_njh_[k & (W50_NJ_N - 1)], hi, __ATOMIC_RELEASE); __atomic_add_fetch(&g_w50_njn[0], 1, __ATOMIC_RELAXED); }
static u32 g_w50_ddsub; static u64 g_nm_subser;
/* n267 LASTSUB (--ngf-mem-rmir-dgen-lastsub, dev, OFF; implies merge): version attribution by the ORDER of references. A learned range
   referenced by several records of one submission: every record but the LAST takes its draw-call version (the game rewrote the range for
   a later draw - reuse); the LAST record takes the bytes at the submission (the game may legitimately fill a range after recording its
   last draw: n266 yaC3 / n260 z0L1 rendered Jess black with draw-call bytes). Table per submission: key (a, size) -> last record index. */
enum { W50_LU_N = 1 << 16 };
static u32 g_w50_lsub; static u64 *g_w50_luk; static u32 *g_w50_luv, *g_w50_lus; static u32 g_w50_luser, g_w50_curk; static volatile u64 g_w50_lun[3];   /* [0] learned refs at submission [1] taken at submission (last reference) [2] table collisions (merge kept) */
static void w50_lu_build(u32 k0, u32 k1) {   /* nm_submit, before the records: last reference of each learned range in [k0, k1) */
    if (!g_w50_lsub || !g_w50_dgxa) return;
    if (!g_w50_luk) { g_w50_luk = (u64 *)calloc(W50_LU_N, 8); g_w50_luv = (u32 *)calloc(W50_LU_N, 4); g_w50_lus = (u32 *)calloc(W50_LU_N, 4); if (!g_w50_luk || !g_w50_luv || !g_w50_lus) return; }
    if (!++g_w50_luser) g_w50_luser = 1;
    for (u32 k = k0; k < k1; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1]; if ((u64)X->ep < g_c5_fep) continue;
        for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j; u64 a = g_c5_bsrc[i], n = g_c5_bsrn[i]; if (!a || !n || n == 0xFFFFFFFFu) continue;
            u64 key = a | ((n & 0xFFFFFFull) << 40), h = ((a >> 4) ^ n * 0x9E37u) & 65535; if (__atomic_load_n(&g_w50_dgxa[h], __ATOMIC_RELAXED) != key) continue;
            u32 s = (u32)((key * 0x9E3779B97F4A7C15ull) >> 48) & (W50_LU_N - 1);
            if (g_w50_lus[s] == g_w50_luser && g_w50_luk[s] != key) { __atomic_add_fetch(&g_w50_lun[2], 1, __ATOMIC_RELAXED); g_w50_luv[s] = ~0u; continue; }   /* collision: nobody is "last" (merge kept) */
            if (g_w50_lus[s] == g_w50_luser && g_w50_luv[s] == ~0u) continue;
            g_w50_lus[s] = g_w50_luser; g_w50_luk[s] = key; g_w50_luv[s] = k; } }
}
static int w50_lu_last(u64 a, u64 n) {   /* 1 = the current record is the last reference of (a, n) in this submission */
    if (!g_w50_lsub || !g_w50_luk) return 0; u64 key = a | ((n & 0xFFFFFFull) << 40); u32 s = (u32)((key * 0x9E3779B97F4A7C15ull) >> 48) & (W50_LU_N - 1);
    return g_w50_lus[s] == g_w50_luser && g_w50_luk[s] == key && g_w50_luv[s] == g_w50_curk;
}   /* n265 DDSUB (--ngf-mem-ddsub, dev, OFF): the span-upload dedupe (g_nm_dd) is valid for ONE submission, not the whole flip - a range the CPU rewrites between two submissions of a flip is uploaded again (w45 harness r3) */
#define NM_DDKEY() (g_w50_ddsub ? (g_nm_subser | (1ull << 62)) : (u64)g_c5_ep)
static int nm_cand(u64 a, u64 n, u32 type) {
    if (g_ngf_mem != 1 || !g_nm_ba || !n) return 0;
    if (type != UDR_BIND_STORAGE_BUFFER && !(g_ngf_p1cr && type == UDR_BIND_UNIFORM_BUFFER)) { nm_cnt(NM_NOTSB, 1); if (g_ngf_p1cr && nsh_rd_ok(a, n) && nm_ovl(a, n)) { nm_cnt(NM_RSTALE, 1); nm_cnt(NM_RSTNB, 1); } return 0; }   /* w60_242 R6: uniform reads too; w60_243: other types counted */
    if (a & 3) { nm_cnt(NM_UNAL, 1); if (g_ngf_p1cr && nsh_rd_ok(a, n) && nm_ovl(a, n)) nm_cnt(NM_RSTALE, 1); return 0; }
    return nsh_rd_ok(a, n);
}
static int nm_slot(u64 si, int make) {   /* under c5_lock: slot of span si (-1: none / full) */
    u32 h = (u32)((si * 0x9E3779B97F4A7C15ull) >> 40) & (NM_MAP_N - 1);
    for (u32 n = 0; n < NM_MAP_N; n++, h = (h + 1) & (NM_MAP_N - 1)) {
        if (g_nm_sk[h] == si + 1) return (int)h;
        if (!g_nm_sk[h]) return make ? (int)h : -1;
    }
    return -1;
}
/* w60_195: reuse of retired spans. A span moved out by a consolidation is still read / written by the records of its frame
   submitted before the move and by the move's GPU -> GPU copies. Its tag is the serial of the frame that executes them; the frame's
   end emits UDR_OP_MARKER(serial) after a FLUSH, and the backend publishes the tag only after the Vulkan fence of that
   submission has signalled (udr_marker_done). Only then may the span take new contents (RAM uploads at submit run before
   the next frame's records, so the GPU-completion check is required, not just the frame boundary). All under c5_lock. */
static int nm_fr_ok(u64 sl, u32 d) { return sl < NM_SLOTSR && g_nm_ftag[sl] && g_nm_ftag[sl] - 1 <= d && !g_nm_fq[sl]; }   /* w60_257: and not queued in SPAN_SLOT */   /* free and its frame completed on the GPU (d = udr_marker_done) */
static void nm_fr_take(u64 sl) { if (g_nm_fq[sl]) nm_cnt(NM_CFBAD, 1); g_nm_ftag[sl] = 0; g_nm_nfr--; nm_cnt(NM_REUSE, 1); }
static u64 nm_fr_run(u64 ns);
/* w60_238 (report only, with --ngf-mem-fit): the first span-allocation failures - what was asked vs the shape of the free space */
enum { NM_FL_N = 48 };
static struct { u64 ep, bytes, top, nfr, rdy, big, live; u32 wr; } g_nm_fl[NM_FL_N]; static u32 g_nm_nfl; static u64 g_nm_fl_more;
static void nm_fl_note(u64 bytes, int wr) {   /* under c5_lock */
    { u64 dm = ((u64)g_nm_nspan << NM_SH) + bytes; if (dm > g_nm_kdem) g_nm_kdem = dm; g_nm_kfail++; }   /* w60_263: kept-region demand at a failure */
    nm_cd_fail(g_nm_cdba, bytes, g_nm_cdmiss, wr);   /* w60_255 capdiag (no-op when off) */
    if (g_ngf_mem_capfix) { nm_cnt(NM_CFFAIL, 1);   /* w60_257: the stop-rule number at every failure (first 256 of the window, then every 64th) */
        if (g_nm_cf_nrub < 256 || !(g_nm_cf_nrub & 63)) { u64 rub = 0; for (u32 h = 0; h < NM_MAP_N; h++) if (g_nm_sk[h] && g_nm_su[h] + 2 >= g_c5_ep) rub += nm_cd_gwb((g_nm_sk[h] - 1) << NM_SH);
            g_nm_cf_rublast = rub; if (rub > g_nm_cf_rubmax) g_nm_cf_rubmax = rub; if (rub > C5_PERMR / 16 * 15) nm_cnt(NM_CFSTOP, 1);   /* w60_259 B: 120 MB at 128 (ratio kept) */ }
        g_nm_cf_nrub++; }
    if (!g_ngf_mem_fit) return; if (g_nm_nfl >= NM_FL_N) { g_nm_fl_more++; return; }
    u32 d = udr_marker_done(g_nr_vk); u64 run = 0, big = 0, rdy = 0;
    for (u64 sl = 0; sl < NM_SLOTSR; sl++) { if (g_nm_ftag[sl] && g_nm_ftag[sl] - 1 <= d) { rdy++; run++; if (run > big) big = run; } else run = 0; }
    g_nm_fl[g_nm_nfl].ep = g_c5_ep; g_nm_fl[g_nm_nfl].bytes = bytes; g_nm_fl[g_nm_nfl].top = g_c5_perm; g_nm_fl[g_nm_nfl].nfr = g_nm_nfr;
    g_nm_fl[g_nm_nfl].rdy = rdy; g_nm_fl[g_nm_nfl].big = big; g_nm_fl[g_nm_nfl].live = g_nm_nspan; g_nm_fl[g_nm_nfl].wr = (u32)wr; g_nm_nfl++;
}
static u64 nm_fr_take1(u64 want) {   /* a ready retired span (want = ~0: the lowest; else exactly at want), taken; ~0 none */
    if (!g_nm_nfr) return ~0ull;
    if (g_ngf_mem_capfix) nr_retire_poll_l(NR_SPAN_SLOT, ~0u);   /* w60_257: every allocation scan sees the completed SPAN_SLOT items */
    u32 d = udr_marker_done(g_nr_vk);
    if (want != ~0ull) { if (want & (NM_SPAN - 1)) return ~0ull; u64 sl = want >> NM_SH; if (!nm_fr_ok(sl, d)) return ~0ull; nm_fr_take(sl); return want; }
    if (g_ngf_mem_fit) { u64 r = nm_fr_run(1); if (r == ~0ull) return ~0ull; nm_fr_take(r >> NM_SH); return r; }   /* w60_237 */
    for (u64 sl = 0; sl < NM_SLOTSR; sl++) if (nm_fr_ok(sl, d)) { nm_fr_take(sl); return sl << NM_SH; }
    return ~0ull;
}
static u64 nm_fr_run(u64 ns) {   /* start of ns ready retired spans contiguous in the ring (not taken); ~0 none. One pass over the grid */
    if (g_nm_nfr < ns) return ~0ull;
    if (g_ngf_mem_capfix) nr_retire_poll_l(NR_SPAN_SLOT, ~0u);   /* w60_257 */
    u32 d = udr_marker_done(g_nr_vk); u64 run = 0;
    if (g_ngf_mem_fit) {   /* w60_237: best fit - the shortest free run that holds ns (ties: the lowest) */
        u64 best = ~0ull, bl = ~0ull;
        for (u64 sl = 0; sl <= NM_SLOTSR; sl++) { if (sl < NM_SLOTSR && nm_fr_ok(sl, d)) { run++; continue; }
            if (run >= ns && run < bl) { bl = run; best = sl - run; if (run == ns) break; } run = 0; }
        return best == ~0ull ? ~0ull : best << NM_SH; }
    for (u64 sl = 0; sl < NM_SLOTSR; sl++) { run = nm_fr_ok(sl, d) ? run + 1 : 0; if (run == ns) return (sl + 1 - ns) << NM_SH; }
    return ~0ull;
}
static void nm_fr_put(u64 off) {   /* (spans are grid-aligned: off is a slot start) */
    u64 sl = off >> NM_SH; if ((off & (NM_SPAN - 1)) || sl >= NM_SLOTSR || g_nm_ftag[sl]) { nm_cnt(NM_RETF, 1); return; }
    g_nm_ftag[sl] = g_nm_xser + 2; g_nm_nfr++; nm_cnt(NM_RET, 1); nm_cd_free(off, g_nm_xser + 1); }
static void nm_fr_put_t(u64 off, u32 tag) {   /* w60_241: tag = the frame that executes the span's last user (<= xser + 1) */
    u64 sl = off >> NM_SH; if ((off & (NM_SPAN - 1)) || sl >= NM_SLOTSR || g_nm_ftag[sl]) { nm_cnt(NM_RETF, 1); return; }
    if (!tag || tag > g_nm_xser + 1) tag = g_nm_xser + 1; if (tag <= g_nm_xser) g_nm_lt_old++; g_nm_lt_n++;
    g_nm_ftag[sl] = tag + 1; g_nm_nfr++; nm_cnt(NM_RET, 1); nm_cd_free(off, tag); }   /* tag = xser + 1 (the frame that executes its last users), stored + 1 */
static void nm_cf_put(u64 off, u32 tag) {   /* w60_257 capfix: a gc retirement through SPAN_SLOT (same tag rule as nm_fr_put_t) */
    u64 sl = off >> NM_SH; if ((off & (NM_SPAN - 1)) || sl >= NM_SLOTSR || g_nm_ftag[sl]) { nm_cnt(NM_RETF, 1); nm_cnt(NM_CFBAD, 1); return; }   /* (double free: GATE silent + capfix hard) */
    if (!tag || tag > g_nm_xser + 1) tag = g_nm_xser + 1;
    if (!nr_retire_l(NR_SPAN_SLOT, off, 0, tag)) { nm_cnt(NM_CFQF, 1); nm_fr_put_t(off, tag); return; }
    if (tag <= g_nm_xser) g_nm_lt_old++; g_nm_lt_n++;
    g_nm_ftag[sl] = tag + 1; g_nm_fq[sl] = 1; g_nm_nfr++; nm_cnt(NM_RET, 1); nm_cnt(NM_CFQ, 1); nm_cd_free(off, tag); }
static int nm_fr_pending(void) { if (!g_nm_nfr) return 0;
    if (g_ngf_mem_capfix) { nr_retire_poll_l(NR_SPAN_SLOT, ~0u); u32 hs; if (nr_head(NR_SPAN_SLOT, &hs) && (int)(hs - g_nm_xser) <= 0) return 1; }   /* w60_257: queued slots whose marker is emitted */
    u32 d = udr_marker_done(g_nr_vk); for (u64 sl = 0; sl < NM_SLOTSR; sl++) { u32 t = g_nm_ftag[sl]; if (t && t - 1 > d && t - 1 <= g_nm_xser) return 1; } return 0; }   /* retired spans whose marker is emitted but not yet complete */
static void nm_soak(u32 s);
static void nm_frame_done(void) {   /* c5_execute, after a history frame's FLUSH */
    if (g_ngf_mem != 1) return;
    if (g_ngf_p1cr && g_nm_tsub && GetCurrentThreadId() != g_nm_tsub) nm_cnt(NM_THRX, 1);   /* w60_243 (review L6): the xser + 1 tags assume submit and flip are serialised */
    c5_lock(); u32 s = ++g_nm_xser; c5_unlock();
    if (g_n280_inj) { UdrBarrier b_ = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b_, sizeof b_); g_n280_injn++; } 
    UdrMarker m = {s}; c5_emit_rec(UDR_OP_MARKER, &m, sizeof m);
    nm_soak(s);   /* w60_242 R11 */
}
/* ---- w60_254 R30 (P1CR_PLAN R30, CAPACITY_REVIEW): the circular part of the C5 ring (per-flip record-time copies, span tables, R6 copies)
   is full at record time -> the draw is not recorded. Instrument (always): refused takes by caller, in the frame window or not, bytes asked
   vs free, first-failure snapshot. --ngf-c5-ringfix: the circular tail normally moves only at a flip, to the start of epoch ep - C5_LEAD - 1
   (ngf_c5.c), so 5 epochs of copies stay live. Here an epoch's region is retired as soon as nothing can still read it:
   - every record that copied into the ring holds the epoch of its FIRST copy open (nm_rf_open_l, c5_copy under c5_lock) until it is
     resolved: executed (the marker of that frame), or dead (not made, submitted outside the window, slot reused, order list full);
     a copy made later (an epoch boundary inside the recording) lies in a later region, so it is covered by the prefix rule below;
   - submit-time takes (span tables, R6 copies, lazy copies) of epoch e are read only by records executed at the next executing flip:
     nm_rf_exec_l folds that flip's marker into epoch e and moves g_rf_xep (regions at or after g_rf_xep are never retired);
   - regions [lo, k) are retired when every epoch in [lo, k) has no open record and its marker completed (udr_marker_done: the GPU
     finished) - a prefix rule, never past the current epoch, never backwards (the fixed rule still applies: the tail is the max).
   A refused take retries after the early retirement; when an EMITTED marker (tag <= g_nm_xser, never this frame's) is all that
   blocks, it waits for it, bounded (RF_WAIT_MS per take, RF_EPW_MS per epoch), sleeping with no lock held. Still refused = counted:
   NM_RFLOST / NM_RFWIN (GATE line). Never reuses a region before the GPU finished every record that reads it. No size changes. */
enum { RF_EP = 64, RF_WAIT_MS = 50, RF_EPW_MS = 200 };
static u32 g_rf_opn[RF_EP], g_rf_tag[RF_EP]; static u64 g_rf_opk[RF_EP];   /* per epoch e (slot e & 63, valid while opk == e + 1): open records; marker of its last GPU use */
static u64 g_rf_lo, g_rf_xep = ~0ull;   /* early tail = start of epoch g_rf_lo; submissions of epochs < g_rf_xep executed (~0: none in the window yet) */
static volatile u64 g_rf_wus, g_rf_wmax, g_rf_wep, g_rf_wepus;   /* waits: total / max us; the epoch budget */
static u64 g_rf_askmax, g_rf_freemin = ~0ull, g_rf_f1[10], g_rf_f1eb[8]; static u32 g_rf_f1n, g_rf_f1on[8], g_rf_f1neb;   /* first refused record-time copy */
static int nm_rf_on(void) { return g_ngf_c5_ringfix && g_ngf_mem == 1 && g_ngf_p1cr; }
static void nm_rf_reset(void) {   /* window start (nm_reset) */
    h_memset(g_rf_opn, 0, sizeof g_rf_opn); h_memset(g_rf_tag, 0, sizeof g_rf_tag); h_memset(g_rf_opk, 0, sizeof g_rf_opk); g_rf_lo = g_c5_ep; g_rf_xep = ~0ull;
}
static u32 nm_rf_slot(u64 e) { u32 s = (u32)(e & (RF_EP - 1)); if (g_rf_opk[s] != e + 1) { g_rf_opk[s] = e + 1; g_rf_opn[s] = 0; g_rf_tag[s] = 0; } return s; }
static void nm_rf_open_l(u32 *rep) {   /* under c5_lock, before a record's copy: the record holds the current epoch open (once) */
    if (!rep || *rep || !nm_rf_on()) return;
    g_rf_opn[nm_rf_slot(g_c5_ep)]++; *rep = (u32)g_c5_ep + 1;
}
static void nm_rf_close_l(u32 *rep, u32 tag) {   /* under c5_lock: the record is resolved (tag = marker of the frame that executed it, 0 = never executed) */
    if (!rep || !*rep) return;
    u64 e = (u64)(*rep - 1); u32 s = (u32)(e & (RF_EP - 1)); *rep = 0;
    if (g_rf_opk[s] != e + 1 || !g_rf_opn[s]) return;   /* (its epoch slot was reset: a new window, or 64 flips old - long behind the fixed tail) */
    g_rf_opn[s]--; if (tag && (int)(tag - g_rf_tag[s]) > 0) g_rf_tag[s] = tag;
}
static void nm_rf_exec_l(u32 tag) {   /* under c5_lock, an executing flip after its marker: every submission of epochs < g_c5_ep is in that frame */
    if (!nm_rf_on() || !g_c5_ep) return;
    u32 s = nm_rf_slot(g_c5_ep - 1); if ((int)(tag - g_rf_tag[s]) > 0) g_rf_tag[s] = tag; g_rf_xep = g_c5_ep;
}
static u64 nm_rf_k_l(u32 d, u32 *need) {   /* under c5_lock: the first epoch still in use (regions before it are free); *need = the marker blocking it, 0 = a record */
    u64 lo = g_rf_lo > g_c5_fep ? g_rf_lo : g_c5_fep, hi = g_c5_ep < g_rf_xep ? g_c5_ep : g_rf_xep, e = lo;
    if (need) *need = 0;
    for (; e < hi && e - lo < RF_EP - 4; e++) { u32 s = (u32)(e & (RF_EP - 1)); if (g_rf_opk[s] != e + 1) continue;
        if (g_rf_opn[s]) break;
        if (g_rf_tag[s] && (int)(g_rf_tag[s] - d) > 0) { if (need) *need = g_rf_tag[s]; break; } }
    return e;
}
static int nm_rf_adv_l(u32 d) {   /* under c5_lock: the tail to the start of the first epoch still in use; 1 = moved */
    if (!nm_rf_on()) return 0;
    u64 lo = g_rf_lo > g_c5_fep ? g_rf_lo : g_c5_fep, k = nm_rf_k_l(d, 0);
    if (k <= lo) return 0;
    u64 nv = g_c5_eps[k & 63]; g_rf_lo = k;
    if (nv <= g_c5_vt || nv > g_c5_vh) return 0;
    nm_cnt(NM_RFXADV, 1); nm_cnt(NM_RFXB, nv - g_c5_vt); g_c5_vt = nv;
    g_c5_ring_used = g_c5_perm + g_c5_bktop + (g_c5_vh - g_c5_vt); return 1;
}
static int nm_rf_fits_l(u64 b4, u64 circ) {   /* under c5_lock: c5_copy's circular test */
    u64 v = (g_c5_vh + C5_ALIGN - 1) & ~(u64)(C5_ALIGN - 1), p = v % circ; if (p + b4 > circ) v += circ - p;
    return b4 <= circ && v + b4 - g_c5_vt <= circ;
}
/* a circular take was refused (always counted; NOT under c5_lock). site: C5RF_BIND / IDX / TUD (record time) or SUB (submit time). win: the
   frame window submits (g_c5_sub). With --ngf-c5-ringfix: early retirement, then bounded waits on emitted markers; 1 = take again. */
static int nm_rf_fail(u32 site, u64 b4, u64 circ, int win) {
    nm_cnt(site == C5RF_BIND ? NM_RFB : site == C5RF_IDX ? NM_RFI : site == C5RF_TUD ? NM_RFT : NM_RFS, 1);
    if (site != C5RF_SUB) { nm_cnt(NM_RFASK, b4);
        c5_lock(); u64 used = g_c5_vh - g_c5_vt, fr = used < circ ? circ - used : 0; if (b4 > g_rf_askmax) g_rf_askmax = b4; if (fr < g_rf_freemin) g_rf_freemin = fr;
        if (!g_rf_f1n) { u32 d = udr_marker_done(g_nr_vk); g_rf_f1n = 1; g_rf_f1[0] = g_c5_ep; g_rf_f1[1] = g_c5_fep; g_rf_f1[2] = g_rf_lo; g_rf_f1[3] = g_rf_xep; g_rf_f1[4] = used; g_rf_f1[5] = b4;
            g_rf_f1[6] = circ; g_rf_f1[7] = g_nm_xser; g_rf_f1[8] = d; g_rf_f1[9] = (u64)site | (u64)(win != 0) << 8; g_rf_f1neb = 0;
            for (u64 e = g_c5_ep - g_c5_fep > 7 ? g_c5_ep - 7 : g_c5_fep; e <= g_c5_ep && g_rf_f1neb < 8; e++) { u32 s = (u32)(e & (RF_EP - 1));
                g_rf_f1eb[g_rf_f1neb] = (e < g_c5_ep ? g_c5_eps[(e + 1) & 63] : g_c5_vh) - g_c5_eps[e & 63]; g_rf_f1on[g_rf_f1neb++] = g_rf_opk[s] == e + 1 ? g_rf_opn[s] : 0; } }
        c5_unlock(); }
    (void)win;
    if (!nm_rf_on()) return 0;
    u64 t0 = plat_ticks(), lim = plat_ticks_per_sec() * RF_WAIT_MS / 1000; int waited = 0;
    for (;;) {
        c5_lock(); u32 d = udr_marker_done(g_nr_vk); nm_rf_adv_l(d); int fit = nm_rf_fits_l(b4, circ); u32 need = 0; u64 ep = g_c5_ep;
        if (!fit) { nm_rf_k_l(d, &need); if (need && (int)(need - g_nm_xser) > 0) need = 0; }   /* only a marker already emitted (never this frame's own) */
        c5_unlock();
        if (fit) return 1;
        if (!need) return 0;   /* an open record holds the oldest live epoch, or nothing older is left: the take stays refused */
        if (__atomic_exchange_n(&g_rf_wep, ep + 1, __ATOMIC_ACQ_REL) != ep + 1) __atomic_store_n(&g_rf_wepus, 0, __ATOMIC_RELEASE);
        if (plat_ticks() - t0 >= lim || __atomic_load_n(&g_rf_wepus, __ATOMIC_ACQUIRE) >= (u64)RF_EPW_MS * 1000) { nm_cnt(NM_RFXWTO, 1); return 0; }
        if (!waited) { nm_cnt(NM_RFXW, 1); waited = 1; }
        u64 w0 = plat_ticks(); while ((int)(udr_marker_done(g_nr_vk) - need) < 0 && plat_ticks() - t0 < lim) plat_sleep_ms(1);
        u64 us = (plat_ticks() - w0) * 1000000 / plat_ticks_per_sec(); __atomic_add_fetch(&g_rf_wus, us, __ATOMIC_RELAXED); __atomic_add_fetch(&g_rf_wepus, us, __ATOMIC_RELAXED);
        { u64 m = __atomic_load_n(&g_rf_wmax, __ATOMIC_RELAXED); while (us > m && !__atomic_compare_exchange_n(&g_rf_wmax, &m, us, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) { } }
        if ((int)(udr_marker_done(g_nr_vk) - need) < 0) { nm_cnt(NM_RFXWTO, 1); return 0; }
    }
}
static void nm_rf_res(u32 site, int ok, int win) {   /* the outcome of a refused take (after nm_rf_fail and the retry, if any) */
    if (ok) { nm_cnt(NM_RFXOK, 1); return; }
    if (site == C5RF_SUB) return;   /* (submit-time: the caller's own path counts it - span table PTTBF / R6 copy fallback) */
    nm_cnt(NM_RFLOST, 1); if (win) nm_cnt(NM_RFWIN, 1);
}
static void nm_rf_report(void) {
    say("    w60_254 R30 C5 circular part full: refused takes by caller - read bindings "); say_dec((i64)g_nm_n[NM_RFB]); say(", index "); say_dec((i64)g_nm_n[NM_RFI]);
    say(", tess / GS user data "); say_dec((i64)g_nm_n[NM_RFT]); say(", submit-time (tables / R6) "); say_dec((i64)g_nm_n[NM_RFS]); say("; draws NOT recorded: whole run ");
    say_dec((i64)g_nm_n[NM_RFLOST]); say(", in the frame window "); say_dec((i64)g_nm_n[NM_RFWIN]); say("; bytes asked "); say_dec((i64)g_nm_n[NM_RFASK]); say(" (largest ");
    say_dec((i64)g_rf_askmax); say("), least circular free at a refusal "); say_dec((i64)(g_rf_freemin == ~0ull ? 0 : g_rf_freemin)); say(" B\n");
    if (g_rf_f1n) { say("    w60_254 R30 first refusal: epoch "); say_dec((i64)g_rf_f1[0]); say(" (fixed tail epoch "); say_dec((i64)g_rf_f1[1]); say(", early tail epoch "); say_dec((i64)g_rf_f1[2]);
        say(", submissions executed before epoch "); say_dec(g_rf_f1[3] == ~0ull ? -1 : (i64)g_rf_f1[3]); say("), circular in use "); say_dec((i64)g_rf_f1[4]); say(" of "); say_dec((i64)g_rf_f1[6]);
        say(" B, asked "); say_dec((i64)g_rf_f1[5]); say(" B by "); say((g_rf_f1[9] & 255) == C5RF_BIND ? "a read binding" : (g_rf_f1[9] & 255) == C5RF_IDX ? "an index copy" : "tess / GS user data");
        say((g_rf_f1[9] >> 8) ? " (frame window)" : " (before the window submits)"); say(", frames executed "); say_dec((i64)g_rf_f1[7]); say(", completed "); say_dec((i64)g_rf_f1[8]);
        say("; bytes per live epoch (oldest first)"); for (u32 i = 0; i < g_rf_f1neb; i++) { say(" "); say_dec((i64)g_rf_f1eb[i]); } say(", open records per epoch"); for (u32 i = 0; i < g_rf_f1neb; i++) { say(" "); say_dec((i64)g_rf_f1on[i]); } say("\n"); }
    say("    w60_254 R30 ringfix: "); say(nm_rf_on() ? "ON" : g_ngf_c5_ringfix ? "requested, DISABLED (needs --ngf-mem --ngf-p1cr)" : "off"); say(", early tail moves "); say_dec((i64)g_nm_n[NM_RFXADV]);
    say(", bytes retired early "); say_dec((i64)g_nm_n[NM_RFXB]); say(", bounded waits "); say_dec((i64)g_nm_n[NM_RFXW]); say(" (timed out "); say_dec((i64)g_nm_n[NM_RFXWTO]);
    say(", total "); say_dec((i64)(g_rf_wus / 1000)); say(" ms, max "); say_dec((i64)(g_rf_wmax / 1000)); say("."); { u64 r = g_rf_wmax % 1000; if (r < 100) say("0"); if (r < 10) say("0"); say_dec((i64)r); }
    say(" ms), refused takes taken after retirement / wait "); say_dec((i64)g_nm_n[NM_RFXOK]); say("\n");
}
static void nm_map_need(u64 ns);
/* n613 CAPACITY TEST (developer, store switches 0x8e7 / 0x8ec only): --ngf-c5-probe-from N with N = 64..767 caps the kept region at N MB, to run exhaustion and the
   pressure release in the production configuration. Without it: C5_PERMR, unchanged. */
static u64 nm_toplim(void) {
    u64 m = g_w50_probe_from; static u32 once;
    if (g_nm_kcom) return g_nm_kcom;   /* n615 */
    if ((g_ngf_c5_probeps != 0x8e7 && g_ngf_c5_probeps != 0x8ec) || m < 64 || m > 767 || (m << 20) >= C5_PERMR) return C5_PERMR;
    if (!once) { once = 1; say("  n613 CAPACITY TEST: kept region capped at "); say_dec((i64)m); say(" MB\n"); }
    return m << 20; }
/* under c5_lock: ring offset of game address a for the range [a, a + n), with every span of the range present and contiguous
   in the ring (allocating missing spans at the top of the kept region); ~0 = conflict */
static u64 nm_run_try(u64 a, u64 n) {
    u64 s0 = a >> NM_SH, s1 = (a + n - 1) >> NM_SH, prev = ~0ull, first = ~0ull;
    if (s1 - s0 + 1 > NM_RUN_MAX) return ~0ull;
    nm_map_need(s1 - s0 + 1);
    if (g_ngf_mem_fit && s1 > s0) {   /* w60_237: a range with no span mapped yet takes one whole free run (best fit) or the top */
        int any = 0; for (u64 si = s0; si <= s1 && !any; si++) any = nm_slot(si, 0) >= 0;
        if (!any) { u64 ns = s1 - s0 + 1, top = (g_c5_perm + NM_SPAN - 1) & ~(u64)(NM_SPAN - 1);
            if (g_nm_nspan + ns >= NM_MAP_N / 2) return ~0ull;
            u64 at = nm_fr_run(ns); int fr = at != ~0ull;
            if (!fr) { if (top + ns * NM_SPAN > nm_toplim()) { g_nm_fit_fail++; return ~0ull; } at = top; g_c5_perm = top + ns * NM_SPAN; }
            else for (u64 q = 0; q < ns; q++) nm_fr_take((at >> NM_SH) + q);
            for (u64 q = 0; q < ns; q++) { int m = nm_slot(s0 + q, 1); if (m < 0) return ~0ull;
                g_nm_sk[m] = s0 + q + 1; nm_cd_place(at + q * NM_SPAN, s0 + q, !fr); g_nm_so[m] = at + q * NM_SPAN; g_nm_su[m] = g_c5_ep; g_nm_sx[m] = g_nm_xser + 1; g_nm_sw[m] = g_nm_swb[m] = g_nm_swf[m] = 0; g_nm_sfl[m] = 0; g_nm_spq[m] = 0; g_nm_sg[m] = ++g_nm_sgc; g_nm_nspan++; nm_cnt(NM_SPANS, 1); }
            g_nm_fit_runs++;
            g_c5_ring_used = g_c5_perm + g_c5_bktop + (g_c5_vh - g_c5_vt); if (g_c5_ring_used > g_c5_ring_peak) g_c5_ring_peak = g_c5_ring_used;
            return at + (a & (NM_SPAN - 1)); } }
    for (u64 si = s0; si <= s1; si++) {
        int k = nm_slot(si, 0);
        u64 top = (g_c5_perm + NM_SPAN - 1) & ~(u64)(NM_SPAN - 1);   /* w60_196: spans on the 64 KB grid */
        u64 want = prev == ~0ull ? ~0ull : prev + NM_SPAN;
        if (k >= 0) { if (want != ~0ull && g_nm_so[k] != want) return ~0ull; prev = g_nm_so[k]; g_nm_su[k] = g_c5_ep; g_nm_sx[k] = g_nm_xser + 1; }
        else {
            int m = nm_slot(si, 1); if (m < 0 || g_nm_nspan >= NM_MAP_N / 2) return ~0ull;
            u64 at = nm_fr_take1(want); int cdt = at == ~0ull;   /* w60_195: a retired span first (only after its frame completed on the GPU) */
            if (at == ~0ull) {
                if (want != ~0ull && want != top) return ~0ull;   /* the next span is not free right after the previous one */
                if (top + NM_SPAN > nm_toplim()) return ~0ull;
                at = top; g_c5_perm = top + NM_SPAN; }
            nm_cd_place(at, si, cdt); g_nm_sk[m] = si + 1; g_nm_so[m] = at; g_nm_su[m] = g_c5_ep; g_nm_sx[m] = g_nm_xser + 1; g_nm_sw[m] = g_nm_swb[m] = g_nm_swf[m] = 0; g_nm_sfl[m] = 0; g_nm_spq[m] = 0; g_nm_sg[m] = ++g_nm_sgc; g_nm_nspan++; nm_cnt(NM_SPANS, 1); prev = at;
            g_c5_ring_used = g_c5_perm + g_c5_bktop + (g_c5_vh - g_c5_vt); if (g_c5_ring_used > g_c5_ring_peak) g_c5_ring_peak = g_c5_ring_used;
        }
        if (first == ~0ull) first = prev;
    }
    return first + (a & (NM_SPAN - 1));
}
static u32 nm_iv_first(u64 a);
static void nm_map_need(u64 ns);
/* under c5_lock: move spans s0..s1 to one fresh contiguous run; *cp0 / *cpn = the batch of GPU -> GPU copies (may be empty).
   Returns the run's ring offset, or ~0 (no room). */
static u64 nm_move(u64 s0, u64 s1, u32 *cp0, u32 *cpn) {
    u64 ns = s1 - s0 + 1, top = (g_c5_perm + NM_SPAN - 1) & ~(u64)(NM_SPAN - 1);   /* w60_196: the 64 KB grid */
    nm_map_need(ns);
    if (ns > NM_RUN_MAX || g_nm_nspan + ns >= NM_MAP_N / 2) return ~0ull;
    u64 fr = nm_fr_run(ns);   /* w60_195: retired spans (GPU-complete) first, else the top of the kept region */
    if (fr == ~0ull && top + ns * NM_SPAN > nm_toplim()) return ~0ull;
    if (fr != ~0ull) top = fr;
    if (!g_nm_cp) { g_nm_cp = (NmCp *)calloc(NM_CP_N, sizeof(NmCp)); if (!g_nm_cp) return ~0ull; }
    u32 c0 = g_nm_ncp, nc = 0;
    for (u64 si = s0; si <= s1; si++) {   /* room check first: nothing changes unless the whole move fits */
        u64 va = si << NM_SH, ve = va + NM_SPAN;
        if (nm_slot(si, 0) < 0) continue;
        for (u32 i = nm_iv_first(va); i < g_nm_niv && g_nm_ivl[i] < ve; i++) nc++;
    }
    if (g_ngf_p1cr ? (u32)(c0 + nc - __atomic_load_n(&g_nm_cpt, __ATOMIC_ACQUIRE)) > NM_CP_N : c0 + nc > NM_CP_N) { if (g_ngf_p1cr) nm_cnt(NM_CPOVR, 1); return ~0ull; }   /* w60_242 R4: a ring */
    if (fr != ~0ull) for (u64 q = 0; q < ns; q++) nm_fr_take((fr >> NM_SH) + q);   /* the move fits: take the reused spans */
    for (u64 si = s0; si <= s1; si++) {
        u64 va = si << NM_SH, ve = va + NM_SPAN, nw = top + (si - s0) * NM_SPAN;
        int k = nm_slot(si, 0);
        if (k < 0) { int m = nm_slot(si, 1); if (m < 0) return ~0ull; nm_cd_place(nw, si, fr == ~0ull); g_nm_sk[m] = si + 1; g_nm_so[m] = nw; g_nm_su[m] = g_c5_ep; g_nm_sx[m] = g_nm_xser + 1; g_nm_sw[m] = g_nm_swb[m] = g_nm_swf[m] = 0; g_nm_sfl[m] = 0; g_nm_spq[m] = 0; g_nm_sg[m] = ++g_nm_sgc; g_nm_nspan++; nm_cnt(NM_SPANS, 1); continue; }
        u64 old = g_nm_so[k]; g_nm_cdsi = si; nm_fr_put(old); nm_cd_place(nw, si, fr == ~0ull);   /* w60_195: retired; reusable after this frame completed on the GPU */
        for (u32 i = nm_iv_first(va); i < g_nm_niv && g_nm_ivl[i] < ve; i++) {
            u64 lo = g_nm_ivl[i] > va ? g_nm_ivl[i] : va, hi = g_nm_ivh[i] < ve ? g_nm_ivh[i] : ve;
            if (hi <= lo) continue;
            NmCp *c = &g_nm_cp[(g_nm_ncp++) & (NM_CP_N - 1)]; c->src = old + (lo - va); c->dst = nw + (lo - va); c->bytes = hi - lo; nm_cnt(NM_MOVEB, hi - lo);
        }
        for (u32 r = 0; r < g_c5_nwr; r++) { C5Wr *w = &g_c5_wr[r];   /* the GPU-written range list follows its span */
            if ((w->base >> NM_SH) == si && w->off == old + (w->base - va)) w->off = nw + (w->base - va); }
        g_w50_ptgen++; g_nm_sg[k] = ++g_nm_sgc; g_nm_so[k] = nw; g_nm_su[k] = g_c5_ep; g_nm_sx[k] = g_nm_xser + 1;
    }
    if (fr == ~0ull) g_c5_perm = top + ns * NM_SPAN;
    g_c5_ring_used = g_c5_perm + g_c5_bktop + (g_c5_vh - g_c5_vt); if (g_c5_ring_used > g_c5_ring_peak) g_c5_ring_peak = g_c5_ring_used;
    h_memset(g_nm_dd, 0, sizeof g_nm_dd);   /* the RAM parts are uploaded again into the new run */
    *cp0 = c0; *cpn = g_nm_ncp - c0; nm_cnt(NM_MOVE, 1);
    return top;
}
/* w60_197: union extent + forward headroom (P1_PLAN s3.2). N347 (64 KB spans): 77 moves of ~2 MB each (2434 spans retired,
   156 MB copied) for 12 GPU-written ranges: a large range reached piece by piece was moved again at every piece, and the retired
   spans of the final frame cannot be reused before it completes, so the kept region filled. A move now takes the whole cluster of
   game-adjacent mapped spans around the range (the next piece is then already contiguous) plus forward headroom of up to the
   cluster's size (at most NM_HEAD spans, geometric growth: a range growing forward moves O(log) times, not once per piece).
   Headroom spans are mapped but hold no data until a binding uses them. No room with headroom -> the cluster alone -> the range
   alone (the w60_196 move). The kept region size is unchanged. */
enum { NM_HEAD = 32, NM_MVLOG = 48 };
static struct { u64 s0, s1, u0, u1, h; } g_nm_mvlog[NM_MVLOG]; static u32 g_nm_nmvlog;
static u64 nm_run(u64 a, u64 n, u32 *ncpb, u32 *cpb0, u32 *cpbn) {
    u64 r = nm_run_try(a, n); if (r != ~0ull) return r;
    if (*ncpb >= 4) { nm_cnt(NM_MOVECW, 1); return ~0ull; }
    u64 s0 = a >> NM_SH, s1 = (a + n - 1) >> NM_SH, u0 = s0, u1 = s1, h = 0; int dn = 0;
    /* w60_198: the cluster grows on both sides in turn (w60_197 took the low side first and hit the run cap, so two neighbouring
       ranges of 290 spans were moved back and forth: n349b / c ~135 MB of GPU copies); headroom goes the way the range grows
       (below the cluster when the range is at its low end and the cluster reaches above it: a ring buffer written downward, n349a) */
    for (int more = 1; more && u1 - u0 + 1 < NM_RUN_MAX; ) { more = 0;
        if (u0 > 0 && nm_slot(u0 - 1, 0) >= 0) { u0--; more = 1; }
        if (u1 - u0 + 1 < NM_RUN_MAX && nm_slot(u1 + 1, 0) >= 0) { u1++; more = 1; } }
    dn = s0 == u0 && s1 < u1;
    { u64 cap = u1 - u0 + 1; if (cap > NM_HEAD) cap = NM_HEAD;
      while (h < cap && u1 - u0 + 1 + h + 1 <= NM_RUN_MAX && (dn ? (u0 > h && nm_slot(u0 - h - 1, 0) < 0) : nm_slot(u1 + h + 1, 0) < 0)) h++; }
    u64 lo = dn ? u0 - h : u0, hi = dn ? u1 : u1 + h;
    u32 c0 = 0, cn = 0; u64 t = ~0ull;
    if (lo != s0 || hi != s1) { t = nm_move(lo, hi, &c0, &cn); if (t == ~0ull && h) { h = 0; lo = u0; hi = u1; t = nm_move(u0, u1, &c0, &cn); } if (t != ~0ull) { t += (s0 - lo) * NM_SPAN; nm_cnt(NM_EXT, 1); } }
    if (t == ~0ull) { u0 = s0; u1 = s1; h = 0; t = nm_move(s0, s1, &c0, &cn); }
    if (t == ~0ull) { nm_cnt(NM_MOVEF, 1); return ~0ull; }
    if (g_nm_nmvlog < NM_MVLOG) { g_nm_mvlog[g_nm_nmvlog].s0 = s0; g_nm_mvlog[g_nm_nmvlog].s1 = s1; g_nm_mvlog[g_nm_nmvlog].u0 = u0; g_nm_mvlog[g_nm_nmvlog].u1 = u1; g_nm_mvlog[g_nm_nmvlog].h = h | ((u64)(dn && h) << 63); g_nm_nmvlog++; }
    if (cn) { cpb0[*ncpb] = c0; cpbn[*ncpb] = cn; (*ncpb)++; }
    return t + (a & (NM_SPAN - 1));
}
/* w60_242 R6: one GPU -> GPU copy carried by record X (runs in order before it); under c5_lock; 0 = no room */
static u32 g_nm_xr6 = ~0u;   /* w60_243 (review H2): copy index just after the last R6 copy (only R6 copies share a batch) */
static int nm_xcp_l(u32 *ncpb, u32 *cpb0, u32 *cpbn, u64 src, u64 dst, u64 bytes) {
    if (!g_nm_cp) { g_nm_cp = (NmCp *)calloc(NM_CP_N, sizeof(NmCp)); if (!g_nm_cp) return 0; }
    u32 i = g_nm_ncp; if ((u32)(i + 1 - __atomic_load_n(&g_nm_cpt, __ATOMIC_ACQUIRE)) > NM_CP_N) { nm_cnt(NM_CPOVR, 1); return 0; }
    if (*ncpb && cpb0[*ncpb - 1] + cpbn[*ncpb - 1] == i && i == g_nm_xr6) cpbn[*ncpb - 1]++;
    else if (*ncpb < 4) { cpb0[*ncpb] = i; cpbn[*ncpb] = 1; (*ncpb)++; } else return 0;
    NmCp *c = &g_nm_cp[i & (NM_CP_N - 1)]; c->src = src; c->dst = dst; c->bytes = bytes; g_nm_ncp = i + 1; g_nm_xr6 = i + 1; return 1;
}
/* a draw's working state is freed: copy batches of a record that was not made run at the frame start (counted) */
static void c5_cw_free(NgfC5W *cw) {
    if (!cw) return;
    if (cw->rep) { c5_lock(); nm_rf_close_l(&cw->rep, 0); c5_unlock(); }   /* w60_254 R30: a draw not recorded releases its epoch */
    if (cw->ncpb && !cw->cpdone) { c5_lock(); for (u32 i = 0; i < cw->ncpb; i++) if (g_nm_norph < NM_ORPH_N) { g_nm_orph0[g_nm_norph] = cw->cpb0[i]; g_nm_orphn[g_nm_norph] = cw->cpbn[i]; g_nm_norph++; } c5_unlock(); nm_cnt(NM_ORPH, cw->ncpb); }
    free(cw);
}
static u32 r3_mv(const NmCp *c, u32 id);   /* n494 */
static void r3_ev_check(u64 lo, u64 hi, u64 off);   /* n611 */
static void nm_emit_cp(u32 c0, u32 cn) {   /* execution side (c5_execute), in submission order */
    for (u32 i = 0; i < cn; i++) { const NmCp *c = &g_nm_cp[(c0 + i) & (NM_CP_N - 1)];
        UdrBufferCopy bc; h_memset(&bc, 0, sizeof bc); bc.src = g_c5_ring; bc.dst = g_c5_ring; bc.src_offset = c->src; bc.dst_offset = c->dst; bc.bytes = c->bytes;
        u32 mv_ = r3_mv(c, 0); c5_emit_rec(UDR_OP_BUFFER_COPY, &bc, sizeof bc); nm_cnt(NM_CPX, 1); if (mv_) r3_mv(c, mv_); }
    if (g_ngf_p1cr && cn && (int)(c0 + cn - __atomic_load_n(&g_nm_cpt, __ATOMIC_ACQUIRE)) > 0) __atomic_store_n(&g_nm_cpt, c0 + cn, __ATOMIC_RELEASE);   /* w60_242 R4: consumed (single executing thread) */
}
static void nm_exec_orph(void) {   /* at the start of the frame's execution */
    c5_lock(); u32 n = g_nm_norph; c5_unlock(); if (!n) return;
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    for (u32 i = 0; i < n; i++) { if (i && g_ngf_p1cr) { UdrBarrier b2 = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b2, sizeof b2); }   /* w60_243 */
        nm_emit_cp(g_nm_orph0[i], g_nm_orphn[i]); }
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    c5_lock(); g_nm_norph = 0; c5_unlock();
}
static void nm_exec_x(const NgfX *X, int open, const UdrBeginPass *cur) {   /* before record X: its consolidation copies (pass split around them) */
    if (!X->ncpb) return;
    if (open) c5_emit_rec(UDR_OP_END_PASS, 0, 0);
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    for (u32 i = 0; i < X->ncpb && i < 4; i++) { if (i && g_ngf_p1cr) { UdrBarrier b2 = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b2, sizeof b2); }   /* w60_243 (review H2): batch i may read what batch i - 1 wrote */
        nm_emit_cp(X->cpb0[i], X->cpbn[i]); }
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    if (open) c5_emit_rec(UDR_OP_BEGIN_PASS, cur, sizeof *cur);
}
#include "ngf_own.c"   /* n480 OWNER (0x8d0, measurement) */
static u32 nm_iv_first(u64 a) {   /* first interval with hi > a */
    u32 lo = 0, hi = g_nm_niv;
    while (lo < hi) { u32 m = (lo + hi) / 2; if (g_nm_ivh[m] > a) hi = m; else lo = m + 1; }
    return lo;
}
static int n275_cov(u64 a, u64 e) {   /* n275: [a, e) wholly inside GPU-written intervals right now */
    u64 cv = a; c5_lock(); for (u32 v = nm_iv_first(a); v < g_nm_niv && g_nm_ivl[v] <= cv && cv < e; v++) if (g_nm_ivh[v] > cv) cv = g_nm_ivh[v]; c5_unlock(); return cv >= e;
}
static int nm_ovl(u64 a, u64 n) { c5_lock(); u32 f = nm_iv_first(a); int o = f < g_nm_niv && g_nm_ivl[f] < a + n; c5_unlock(); return o; }   /* w60_242 */
static int w47_wk_gpuw_l(u64 a, u64 n) { u32 f = nm_iv_first(a); return f < g_nm_niv && g_nm_ivl[f] < a + n; }   /* w47 WWSKIP (under c5_lock): [a, a+n) touches a GPU-written range */
static int nm_iv_room(u32 need);
static int nm_iv_add(u64 lo, u64 hi) {   /* under c5_lock: merge [lo, hi) into the written list; 0 = full */
    u32 i = 0; while (i < g_nm_niv && g_nm_ivh[i] < lo) i++;   /* first that touches or follows (adjacent ranges merge) */
    u32 j = i; u64 l = lo, h = hi;
    while (j < g_nm_niv && g_nm_ivl[j] <= hi) { if (g_nm_ivl[j] < l) l = g_nm_ivl[j]; if (g_nm_ivh[j] > h) h = g_nm_ivh[j]; j++; }
    if (j == i) {   /* no overlap: insert at i */
        if (g_nm_niv >= (g_ngf_p1cr ? NM_IVCAP - 64 : NM_IV_N)) { if (g_ngf_p1cr) nm_cnt(NM_IVRES, 1); return 0; }   /* w60_242 R7: cuts always keep room */
        if (!nm_iv_room(g_nm_niv + 2)) { lim_note(LIM_OWNCAP, lo & ~4095ull, g_nm_niv + 2, g_nm_ivc); return 0; }   /* n494: memory refused */
        for (u32 k = g_nm_niv; k > i; k--) { g_nm_ivl[k] = g_nm_ivl[k - 1]; g_nm_ivh[k] = g_nm_ivh[k - 1]; }
        g_nm_ivl[i] = l; g_nm_ivh[i] = h; g_nm_niv++; if (g_nm_niv > g_nm_ivpk) g_nm_ivpk = g_nm_niv; return 1;
    }
    g_nm_ivl[i] = l; g_nm_ivh[i] = h;   /* [i, j) collapse into i */
    u32 d = j - i - 1; if (d) { for (u32 k = j; k < g_nm_niv; k++) { g_nm_ivl[k - d] = g_nm_ivl[k]; g_nm_ivh[k - d] = g_nm_ivh[k]; } g_nm_niv -= d; }
    return 1;
}
static int nm_wf_room(void) {   /* under c5_lock */
    static const NmGa g[] = {{(void **)&g_nm_wfl, 8}, {(void **)&g_nm_wfh, 8}, {(void **)&g_nm_wl2, 8}, {(void **)&g_nm_wh2, 8}, {(void **)&g_nm_wk1, 8}, {(void **)&g_nm_wk2, 8}, {(void **)&g_nm_wk3, 8}};
    if (!OW_GROW() && g_nm_nwf >= NM_WF_N) return 0;
    if (!nm_gl(g, 7, &g_nm_wfc, g_nm_nwf + 1, NM_WMAX, 1)) { lim_note(LIM_OWNCAP, 1, g_nm_nwf + 1, g_nm_wfc); return 0; }
    if (g_nm_nwf >= g_nm_wfpk) g_nm_wfpk = g_nm_nwf + 1; return 1; }
static void nm_wb_drain(void); static void nm_span_gc_m(int pr);
/* n614 FLUSH AND REUSE (store switches): when a record does not fit the kept region at submission, the records resolved before it are
   executed as a segment of their own (write-back, marker), the submit thread waits for the GPU, and their spans are released and reused;
   then the record is resolved again. Nothing is left out. A record that does not fit an empty region ends the run with a message. */
enum { NM_SPL_NB = 128 }; static void c5_split_exec(u32 k); static int nm_grow(void); static int nm_grow_need(void); static void nm_ring_check(void); static u32 g_nm_splim, g_nm_shift, g_nm_canretry, g_nm_retry; static u64 g_nm_spl[4];   /* [0] splits [1] records executed early [2] wait ticks [3] records resolved after >= 1 split */
/* w60_242 R8: a span allocation failed (under c5_lock; returns with it held). Pressure release, in order: (1) wait (bounded) for the
   frames already submitted to complete on the GPU, (2) drain their write-backs, (3) release every clean span not used in the
   current epoch (retired with its last-use tag: reusable once that frame completed), (4) wait for those retirements. Never
   touches a span the current frame uses (su == epoch) or one with write-back pending / failed. */
static u64 nm_pressure(u64 a, u64 b4, u32 *ncpb, u32 *cpb0, u32 *cpbn) {
    u64 cdt0 = plat_ticks();   /* w60_255 capdiag */
    c5_unlock();
    /* n640 GROW FIRST: a failed allocation below the growth limit grows the kept region (64 MB steps). The release below waits for the
       GPU, and before n640 only a dropped record led to growth: reads that fell back to RAM repeated that wait thousands of times. */
    while (nm_grow()) { c5_lock(); u64 gr = nm_run(a, b4, ncpb, cpb0, cpbn); if (gr != ~0ull) return gr; c5_unlock(); }
    nm_cnt(NM_PRESS, 1);
    { u64 t0 = plat_ticks(), lim = plat_ticks_per_sec() / 5; while ((int)(udr_marker_done(g_nr_vk) - __atomic_load_n(&g_nm_xser, __ATOMIC_ACQUIRE)) < 0 && plat_ticks() - t0 < lim) plat_sleep_ms(1); }
    nm_wb_drain();
    c5_lock(); u64 g0 = g_nm_n[NM_GCSP]; nm_span_gc_m(1); nm_cnt(NM_PRESSEV, g_nm_n[NM_GCSP] - g0);
    if (g_ngf_mem_capfix) { u64 nwb = 0; for (u32 h = 0; h < NM_MAP_N; h++) if (g_nm_sk[h] && g_nm_su[h] < g_c5_ep && g_nm_sw[h] && g_nm_swb[h] < g_nm_sw[h]) nwb++;   /* w60_257: cold, write-back not complete */
        nm_cnt(NM_CFNWB, nwb); if (nwb > g_nm_cf_nwbmax) g_nm_cf_nwbmax = nwb; }
    u64 ro = nm_run(a, b4, ncpb, cpb0, cpbn);
    if (ro == ~0ull && nm_fr_pending()) { c5_unlock(); int ok = 0; for (int w = 0; w < 200 && !ok; w++) { plat_sleep_ms(1); c5_lock(); ok = !nm_fr_pending(); c5_unlock(); }
        c5_lock(); ro = nm_run(a, b4, ncpb, cpb0, cpbn); }
    while (ro == ~0ull) { c5_unlock(); int g = nm_grow_need(); c5_lock(); if (!g) break; ro = nm_run(a, b4, ncpb, cpb0, cpbn); }   /* n642: release did not serve it: the memory is needed */
    if (ro != ~0ull) nm_cnt(NM_PRESSOK, 1);
    if (g_ngf_mem_capdiag) { u64 dt = plat_ticks() - cdt0; g_nm_cdpr_n++; g_nm_cdpr_tk += dt; if (dt > g_nm_cdpr_mx) g_nm_cdpr_mx = dt; }
    return ro;
}
/* a buffer binding [a, a + n) (n > 0, game address). 1 = served by the span copy: *boff (256-aligned ring offset), *brange, *bias;
   0 = not a span binding (the caller makes the per-binding copy as before). */
static int nm_bind_i(u32 *ncpb, u32 *cpb0, u32 *cpbn, u64 a, u64 n, int wr, u64 *boff, u64 *brange, u32 *bias, int *ovp) {
    *ovp = 0;
    if (g_ngf_mem != 1 || !n || (a & 3) || !nsh_rd_ok(a, n)) return 0;
    u64 b4 = (n + 3) & ~3ull, e = a + b4;
    u64 pls[NM_PC_N], phs[NM_PC_N], *pl = pls, *ph = phs; u32 np = 0, pcap = NM_PC_N;   /* w60_242 R7: heap pieces beyond 64 */
    c5_lock();
    u32 f = nm_iv_first(a); int ov = f < g_nm_niv && g_nm_ivl[f] < e;
    if (!wr && !ov) { c5_unlock(); return 0; }   /* (*ovp = 0) */
    if (g_ngf_mem_capdiag) { g_nm_cdba = a; g_nm_cdmiss = ((e - 1) >> NM_SH) - (a >> NM_SH) + 1; }   /* w60_255 */
    if (g_ngf_mem_capfix) nr_retire_poll_l(NR_SPAN_SLOT, ~0u);   /* w60_257 (two atomic loads when nothing is queued) */
    u64 ro = nm_run(a, b4, ncpb, cpb0, cpbn);
    int prs = 0;
    if (ro == ~0ull && g_ngf_p1cr) { if (*ncpb < 4 && ((e - 1) >> NM_SH) - (a >> NM_SH) + 1 <= NM_RUN_MAX) { prs = 1; ro = nm_pressure(a, b4, ncpb, cpb0, cpbn); f = nm_iv_first(a); ov = f < g_nm_niv && g_nm_ivl[f] < e; }
        else nm_cnt(NM_PRSKIP, 1); }   /* w60_242 R8; w60_243 (review L2): not for a full batch list / over-long run (pressure cannot fix those) */
    if (ro == ~0ull && !prs && nm_fr_pending()) {   /* w60_195: retired spans whose frame is still on the GPU: wait for its fence-backed marker (bounded) */
        nm_cnt(NM_RWAIT, 1); c5_unlock();
        int ok = 0; for (int w = 0; w < 200 && !ok; w++) { plat_sleep_ms(1); c5_lock(); ok = !nm_fr_pending(); c5_unlock(); }
        if (!ok) nm_cnt(NM_RWTO, 1);
        c5_lock(); f = nm_iv_first(a); ov = f < g_nm_niv && g_nm_ivl[f] < e;
        ro = nm_run(a, b4, ncpb, cpb0, cpbn); }
    if (ro == ~0ull) { nm_fl_note(b4, wr);
        if (g_ngf_p1cr) { u64 nsf = ((e - 1) >> NM_SH) - (a >> NM_SH) + 1; if (nsf > NM_RUN_MAX) nsf = NM_RUN_MAX; if (nsf > g_nm_cmpw) g_nm_cmpw = nsf; g_nm_cmpw_ep = g_c5_ep; }   /* w60_247 */
        c5_unlock(); nm_cnt(NM_CONF, 1); if (ov) nm_cnt(NM_OVLF, 1); *ovp = ov; return 0; }
    u32 hd = (u32)(((a ^ b4 * 0x9E3779B97F4A7C15ull) * 0xC2B2AE3D27D4EB4Full) >> 40) & (NM_DD_N - 1);
    int dup = g_nm_dd[hd].base == a && g_nm_dd[hd].bytes == b4 && g_nm_dd[hd].ep == NM_DDKEY();
    u64 uph = 0; int upc = g_w50_upv != 0;   /* n245 UPVER: the pieces are computed for hits too, and hashed (the bytes the game holds now) */
    if (!dup || upc) {   /* the complement of the written intervals inside [a, e) */
        u64 cur; int over;
    nm_pc_again:
        cur = a; over = 0; np = 0;
        for (u32 i = f; i < g_nm_niv && g_nm_ivl[i] < e && cur < e; i++) {
            if (g_nm_ivl[i] > cur) { if (np >= pcap) { over = 1; break; } pl[np] = cur; ph[np] = g_nm_ivl[i]; np++; }
            if (g_nm_ivh[i] > cur) cur = g_nm_ivh[i];
        }
        if (!over && cur < e) { if (np >= pcap) over = 1; else { pl[np] = cur; ph[np] = e; np++; } }
        if (over && g_ngf_p1cr && pl == pls) { u64 *hb = (u64 *)malloc((u64)2 * NM_PC_BIG * 8); if (hb) { pl = hb; ph = hb + NM_PC_BIG; pcap = NM_PC_BIG; nm_cnt(NM_PCBIG, 1); goto nm_pc_again; } }
        if (over) { c5_unlock(); if (pl != pls) free(pl); nm_cnt(NM_PCF, 1); if (ov) nm_cnt(NM_OVLF, 1); *ovp = ov; return 0; }
        if (upc) { u64 hb = 0; uph = 0x9E3779B97F4A7C15ull; for (u32 i = 0; i < np; i++) { u64 lo = pl[i], hi = ph[i] < a + n ? ph[i] : a + n; if (hi > lo) { uph = (uph ^ c5_hash((const u8 *)lo, hi - lo)) * 0xC2B2AE3D27D4EB4Full; hb += hi - lo; } }
            __atomic_add_fetch(&g_w50_upvn[4], hb, __ATOMIC_RELAXED);
            if (dup) { __atomic_add_fetch(&g_w50_upvn[0], 1, __ATOMIC_RELAXED);
                if (g_nm_dd[hd].h != uph) { __atomic_add_fetch(&g_w50_upvn[1], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w50_upvn[2], hb, __ATOMIC_RELAXED);
                    if (g_w50_upvl < 64) { g_w50_upvl++; char t_[20]; say("  n245 UPVER MISMATCH flip "); say_dec((i64)g_c5_fl); say(" ep "); say_dec((i64)g_c5_ep); nsh_hex16(t_, a); say(" a 0x"); say(t_ + 6); say(" bytes "); say_dec((i64)b4); say(" ram "); say_dec((i64)hb); say(wr ? " W" : " R"); say(" first-upload submission "); say_dec((i64)g_nm_dd[hd].xs); say(" now "); say_dec((i64)g_nm_xser); say("\n"); }
                    if (g_w50_upv >= 2) { dup = 0; __atomic_add_fetch(&g_w50_upvn[3], 1, __ATOMIC_RELAXED); } }   /* versioned: this submission uploads the bytes it was given (in order, after the earlier readers) */
            }
        }
        if (dup) np = 0;   /* (verify only, or the same bytes: the epoch's first upload stays) */
    }
    if (wr && !nm_iv_add(a, e)) { c5_unlock(); if (pl != pls) free(pl); nm_cnt(NM_IVF, 1); if (ov) nm_cnt(NM_OVLF, 1); *ovp = ov; return 0; }
    if (wr) ow_claim(a, e);   /* n480 */
    if (wr) nm_w50_shseed(a, e);   /* w50 CPUWORDS (dev) */
    if (wr && g_ngf_mem_evict) { u32 tg = g_nm_xser + 1; for (u64 si = a >> NM_SH; si <= (e - 1) >> NM_SH; si++) { int k = nm_slot(si, 0); if (k >= 0) g_nm_sw[k] = tg; } }   /* w60_236 */
    if (wr && (g_ngf_mem_ramchk || g_ngf_mem_wt)) { if (nm_wf_room()) { g_nm_wfl[g_nm_nwf] = a; g_nm_wfh[g_nm_nwf] = e; g_nm_nwf++; } else g_nm_wfovf = 1; }   /* w60_206 */
    if (!dup) { g_nm_dd[hd].base = a; g_nm_dd[hd].bytes = b4; g_nm_dd[hd].ep = NM_DDKEY(); g_nm_dd[hd].h = uph; g_nm_dd[hd].xs = g_nm_xser; }
    if (!dup && g_ngf_mem_capdiag) nm_cd_ev(10, ((e - 1) >> NM_SH) - (a >> NM_SH) + 1, a, b4 | ((u64)(wr != 0) << 63) | ((u64)(ov != 0) << 62));   /* w60_258 capdiag: span-served binding (as ngf_pt.c) */
    c5_unlock();
    if (dup) nm_cnt(NM_DDUP, 1);
    for (u32 i = 0; i < np; i++)   /* RAM -> span copy, in pieces of at most 4 MB (backpressure before each, outside every lock) */
        for (u64 lo = pl[i]; lo < ph[i]; ) {
            u64 hi = ph[i] - lo > (4u << 20) ? lo + (4u << 20) : ph[i];
            u64 src = (hi < a + n ? hi : a + n) - lo;   /* the last piece: the binding's bytes, zero-padded to 4 (nr_emit) */
            nr_room_wait(hi - lo + 64);
            UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = ro + (lo - a); bw.bytes = hi - lo;
            bw.pad = nm_gsh_up(bw.offset, (const u8 *)lo, src, hi - lo);   /* w50 GDSHADOW (0 when off) */
            __atomic_add_fetch(&g_w50_bws[4], (u64)(src), __ATOMIC_RELAXED); nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, (const void *)lo, src);
            nm_cnt(NM_UPB, src); nm_cnt(NM_UPN, 1); lo = hi;
        }
    if (pl != pls) free(pl);
    *boff = ro & ~(u64)(C5_ALIGN - 1); *bias = (u32)(ro & (C5_ALIGN - 1)); *brange = *bias + b4;
    nm_cnt(wr ? NM_BW : NM_BR, 1); if (ov) nm_cnt(NM_OVLS, 1); if (*bias) nm_cnt(NM_BIAS, 1);
    return 1;
}
/* P1b: the draw's / dispatch's byte-bias table (u32 per binding number, 0 for bindings not served by spans) as binding
   G2S_BIAS_BINDING. Tables are kept in the kept region by content (one 256-byte copy per distinct table in the window). */
static void nm_bias_bind_i(NgfC5W *cw);
static void nm_bias_bind(NgfC5W *cw) {
    if (!g2s_native_bias || cw->bad) return;
    u64 t0 = plat_ticks(); nm_bias_bind_i(cw); __atomic_add_fetch(&g_nm_tk, plat_ticks() - t0, __ATOMIC_RELAXED);
}
/* w60_242 R3: bias tables in their own slab (NM_TBS_N x 256 B at ring offset 256), content-keyed, each with the tag of the frame
   that last uses it. When the slab is full, every table whose last frame completed on the GPU is freed and the hash rebuilt. */
static void nm_tb_recycle(void) {   /* under c5_lock */
    u32 d = udr_marker_done(g_nr_vk), nk = 0; static struct { u64 h, off; u32 ready, pad; } keep[2048]; static u32 kt[2048];
    for (u32 k = 0; k < NM_TB_N; k++) { if (!g_nm_tb[k].h) continue;
        if (g_nm_tb[k].ready && g_nm_tbtag[k] && g_nm_tbtag[k] <= d) { g_nm_tbfree[g_nm_ntbfree++] = (u16)g_nm_tb[k].pad; nm_cnt(NM_TBREC, 1); continue; }
        keep[nk].h = g_nm_tb[k].h; keep[nk].off = g_nm_tb[k].off; keep[nk].ready = g_nm_tb[k].ready; keep[nk].pad = g_nm_tb[k].pad; kt[nk] = g_nm_tbtag[k]; nk++; }
    h_memset(g_nm_tb, 0, sizeof g_nm_tb); h_memset(g_nm_tbtag, 0, sizeof g_nm_tbtag); g_nm_ntb = 0;
    for (u32 j = 0; j < nk; j++) { u32 k = (u32)(keep[j].h >> 40) & (NM_TB_N - 1); while (g_nm_tb[k].h) k = (k + 1) & (NM_TB_N - 1);
        g_nm_tb[k].h = keep[j].h; g_nm_tb[k].off = keep[j].off; g_nm_tb[k].ready = keep[j].ready; g_nm_tb[k].pad = keep[j].pad; g_nm_tbtag[k] = kt[j]; g_nm_ntb++; }
}
static u64 nm_tb_get_r(const u32 *t) {
    u64 h = c5_hash((const u8 *)t, 256) | 1, off = ~0ull; int emit = 0;
    c5_lock(); u32 tg = g_nm_xser + 1;
    for (int pass = 0; pass < 2 && off == ~0ull; pass++) {
        u32 k = (u32)(h >> 40) & (NM_TB_N - 1);
        for (u32 n = 0; n < NM_TB_N; n++, k = (k + 1) & (NM_TB_N - 1)) {
            if (g_nm_tb[k].h == h) { off = g_nm_tb[k].off; emit = !g_nm_tb[k].ready; g_nm_tbtag[k] = tg; break; }
            if (!g_nm_tb[k].h) { if (!g_nm_ntbfree) break;
                u32 ix = g_nm_tbfree[--g_nm_ntbfree]; g_nm_tb[k].h = h; g_nm_tb[k].off = 256 + (u64)ix * 256; g_nm_tb[k].ready = 0; g_nm_tb[k].pad = ix; g_nm_tbtag[k] = tg;
                g_nm_ntb++; off = g_nm_tb[k].off; emit = 1; nm_cnt(NM_TBL, 1); break; }
        }
        if (off == ~0ull && pass == 0) nm_tb_recycle();
    }
    if (g_nm_ntb > g_nm_hw_tb) g_nm_hw_tb = g_nm_ntb;
    c5_unlock();
    if (off == ~0ull) { nm_cnt(NM_TBOVR, 1); nm_cnt(NM_TBLF, 1); return off; }
    if (emit) {
        nr_room_wait(256 + 64);
        UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = off; bw.bytes = 256;
        __atomic_add_fetch(&g_w50_bws[6], (u64)(256), __ATOMIC_RELAXED); nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, t, 256);
        c5_lock(); for (u32 n = 0, q = (u32)(h >> 40) & (NM_TB_N - 1); n < NM_TB_N; n++, q = (q + 1) & (NM_TB_N - 1)) if (g_nm_tb[q].h == h) { g_nm_tb[q].ready = 1; break; } c5_unlock();
    }
    return off;
}
static u64 nm_tb_get(const u32 *t) {   /* the ring offset of a 256-byte bias table with these contents (made once per window), or ~0 */
    if (g_ngf_p1cr && g_ngf_mem == 1) return nm_tb_get_r(t);   /* w60_242 R3 */
    u64 h = c5_hash((const u8 *)t, 256) | 1, off = ~0ull; int emit = 0;
    c5_lock();
    u32 k = (u32)(h >> 40) & (NM_TB_N - 1);
    for (u32 n = 0; n < NM_TB_N; n++, k = (k + 1) & (NM_TB_N - 1)) {
        if (g_nm_tb[k].h == h) { off = g_nm_tb[k].off; emit = !g_nm_tb[k].ready; break; }
        if (!g_nm_tb[k].h) {
            u64 top = (g_c5_perm + C5_ALIGN - 1) & ~(u64)(C5_ALIGN - 1);
            if (top + 256 > C5_KLIM || g_nm_ntb >= NM_TB_N / 2) break;
            g_c5_perm = top + 256; g_nm_tb[k].h = h; g_nm_tb[k].off = top; g_nm_ntb++; off = top; emit = 1; nm_cnt(NM_TBL, 1); break;
        }
    }
    c5_unlock();
    if (off == ~0ull) { nm_cnt(NM_TBLF, 1); return off; }
    if (emit) {   /* (a second thread that finds the table not yet ready writes the same bytes to the same place) */
        nr_room_wait(256 + 64);
        UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = off; bw.bytes = 256;
        __atomic_add_fetch(&g_w50_bws[6], (u64)(256), __ATOMIC_RELAXED); nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, t, 256);
        c5_lock(); for (u32 n = 0, q = (u32)(h >> 40) & (NM_TB_N - 1); n < NM_TB_N; n++, q = (q + 1) & (NM_TB_N - 1)) if (g_nm_tb[q].h == h) { g_nm_tb[q].ready = 1; break; } c5_unlock();
    }
    return off;
}
static void nm_bias_bind_i(NgfC5W *cw) {
    if (cw->nb >= C5_LB) { cw->bad = C5R_BFULL; return; }
    u64 off = 0;   /* --ngf-mem (w60_194): the ring's zero region (an all-zero table) until nm_submit resolves the record's spans */
    if (g_ngf_mem != 1) {   /* --ngf-mem-bias-only: the record's table now */
        u32 t[64]; h_memset(t, 0, sizeof t);
        for (u32 j = 0; j < cw->nb; j++) if (cw->bz[j] && cw->b[j].binding < G2S_BIAS_BINDING) t[cw->b[j].binding] = cw->bz[j];
        off = nm_tb_get(t); if (off == ~0ull) { cw->bad = C5R_RING; return; }
    }
    UdrBinding b; h_memset(&b, 0, sizeof b); b.type = UDR_BIND_STORAGE_BUFFER; b.id = g_c5_ring; b.offset = off; b.range = g2s_native_spantab ? 768 : 256; b.binding = G2S_BIAS_BINDING;   /* w60_248: the lookup reads header words 0-191 */
    cw->src[cw->nb] = 0; cw->srcn[cw->nb] = 0; cw->sn[cw->nb] = 0; cw->bz[cw->nb] = 0; cw->na[cw->nb] = 0; cw->nl[cw->nb] = 0; cw->b[cw->nb++] = b;
    if (g_w50_vspos && g_c5_ctr && cw->nb < C5_LB) {   /* w50 VSPOS (dev): binding 46 = NGF's counter buffer (capture area from byte 4092) */
        UdrBinding d; h_memset(&d, 0, sizeof d); d.type = UDR_BIND_STORAGE_BUFFER; d.id = g_c5_ctr; d.offset = 0; d.range = C5_CTR_BYTES; d.binding = G2S_BIAS_BINDING - 1;
        cw->src[cw->nb] = 0; cw->srcn[cw->nb] = 0; cw->sn[cw->nb] = 0; cw->bz[cw->nb] = 0; cw->na[cw->nb] = 0; cw->nl[cw->nb] = 0; cw->b[cw->nb++] = d; }
    nm_cnt(NM_BTAB, 1);
}
/* w60_194: the span decisions are made for the records that EXECUTE, in submission order, when their frame is submitted (the game
   has written the frame's memory then). N343: made at record time, the ~4000 records of the window that are submitted with another
   frame (never executed) marked memory GPU-written (readers then skipped RAM and read bytes nobody wrote), carried every
   consolidation copy (0 executed) and filled the kept region (all "NOT served"). Called by ngf_c5_submit (submit thread). */
/* w60_203 (P1c, unmap events): the game released / unmapped / remapped [va, va + len) (e3_hle.c drel_add, any thread, with the
   mapping lock held). The hook only queues the range under its own spin lock (never c5_lock: no lock-order risk); nm_submit applies
   the queue under c5_lock before it resolves spans: GPU-written intervals inside released memory are dropped, so a later binding of
   the address takes the game's NEW RAM contents instead of stale GPU data; the per-flip upload table is cleared. Spans stay mapped
   (their ring space is reused for the address). A full queue drops every GPU-written interval (conservative, counted). */
/* w46_m9_16 (--ngf-res-life, dev, OFF): a write-back piece is never written into memory the game has released. The release is queued by
   the hook and applied at the next submission; a drain running in between consults the queue itself (1 = [lo, hi) touches a queued
   release, or the queue overflowed and nothing is known). Only NGF's own write is withheld; the game's memory handling is untouched. */
static int nm_um_pending_hit(u64 lo, u64 hi);
static int nm_um_room(void) { static const NmGa g[] = {{(void **)&g_nm_um, sizeof(NmUm)}, {(void **)&g_nm_umq, sizeof(NmUm)}}; return nm_gl(g, 2, &g_nm_umc, g_nm_num + 1, NM_GMAX, 2); }   /* under g_nm_umlk */
static void nm_unmap_hook(u64 va, u64 len) {
    while (__atomic_exchange_n(&g_nm_umlk, 1, __ATOMIC_ACQUIRE)) { }
    if (g_ngf_mem_umbig && g_nm_num && len && g_nm_um[g_nm_num - 1].len && va <= g_nm_um[g_nm_num - 1].va + g_nm_um[g_nm_num - 1].len && g_nm_um[g_nm_num - 1].va <= va + len) {   /* w60_259 F4: merge (union of touching ranges) */
        u64 l = g_nm_um[g_nm_num - 1].va < va ? g_nm_um[g_nm_num - 1].va : va, h0 = g_nm_um[g_nm_num - 1].va + g_nm_um[g_nm_num - 1].len, h = h0 > va + len ? h0 : va + len;
        g_nm_um[g_nm_num - 1].va = l; g_nm_um[g_nm_num - 1].len = h - l; nm_cnt(NM_UMMRG, 1); }
    else if (g_nm_num < (OW_GROW() ? (u32)NM_GMAX : g_ngf_p1cr ? (g_ngf_mem_umbig ? (u32)NM_UM_BIG : (u32)NM_UM_N) : 256u) && nm_um_room()) { g_nm_um[g_nm_num].va = va; g_nm_um[g_nm_num].len = len; g_nm_num++; if (g_nm_num > g_nm_umpk) g_nm_umpk = g_nm_num; } else { g_nm_umovf = 1; lim_note(LIM_OWNCAP, 2, g_nm_num + 1, g_nm_umc); }
    __atomic_store_n(&g_nm_umlk, 0, __ATOMIC_RELEASE);
    nm_cnt(NM_UMEV, 1);
    if (g_w47_rl) w47_rl_unmap(va, len);   /* w47 R3 HOOK (one line, diagnostics: reads NGF tables, changes nothing) */
}
static int nm_um_pending_hit(u64 lo, u64 hi) {
    int hit = 0; while (__atomic_exchange_n(&g_nm_umlk, 1, __ATOMIC_ACQUIRE)) { }
    if (g_nm_umovf) hit = 1; else for (u32 i = 0; i < g_nm_num; i++) if (g_nm_um[i].len && g_nm_um[i].va < hi && lo < g_nm_um[i].va + g_nm_um[i].len) { hit = 1; break; }
    __atomic_store_n(&g_nm_umlk, 0, __ATOMIC_RELEASE); return hit; }
static u64 *g_nm_tl, *g_nm_th;
static u64 *g_nm_rh_lo, *g_nm_rh_hi, *g_nm_rh_h, *g_nm_rc_lo, *g_nm_rc_hi, *g_nm_rc_h; static u8 *g_nm_rc_k;
static int nm_iv_room(u32 need) {   /* under c5_lock: the interval list and every work array that must cover it grow together */
    static const NmGa g[] = {{(void **)&g_nm_ivl, 8}, {(void **)&g_nm_ivh, 8}, {(void **)&g_nm_tl, 8}, {(void **)&g_nm_th, 8}, {(void **)&g_nm_rh_lo, 8}, {(void **)&g_nm_rh_hi, 8}, {(void **)&g_nm_rh_h, 8},
        {(void **)&g_nm_rc_lo, 8}, {(void **)&g_nm_rc_hi, 8}, {(void **)&g_nm_rc_h, 8}, {(void **)&g_nm_rc_k, 1}};
    return nm_gl(g, 11, &g_nm_ivc, need, NM_GMAX, 0); }
static void nm_umov_note(u64 site, u64 niv, u64 o) { nm_cnt(site == 1 ? NM_UMOVQ : NM_UMOVS, 1); if (g_nm_umov1[0]) return;
    g_nm_umov1[0] = site; g_nm_umov1[1] = niv; g_nm_umov1[2] = o; g_nm_umov1[3] = g_c5_ep; g_nm_umov1[4] = g_nm_xser; g_nm_umov1[5] = g_nm_cutsite; }
static void nm_iv_cut(u64 lo, u64 hi) {   /* under c5_lock: remove [lo, hi) from the written list (sorted, disjoint) */
    if (OW_R3()) r3_inval(lo, hi);   /* n486: the owner of these pages changes */
    u32 o = 0; u64 cut = 0; if (!g_nm_niv) return;
    if (!nm_iv_room(g_nm_niv + 2)) { lim_note(LIM_OWNCAP, lo & ~4095ull, g_nm_niv + 2, g_nm_ivc); return; }   /* n494: memory refused: the range stays GPU-owned, reported */
    for (u32 i = 0; i < g_nm_niv; i++) { u64 a = g_nm_ivl[i], b = g_nm_ivh[i];
        if (b <= lo || a >= hi) { if (o < NM_IVCAP) { g_nm_tl[o] = a; g_nm_th[o] = b; o++; } continue; }
        cut += (b < hi ? b : hi) - (a > lo ? a : lo);
        if (a < lo && o < NM_IVCAP) { g_nm_tl[o] = a; g_nm_th[o] = lo; o++; }
        if (b > hi) { if (o >= NM_IVCAP) { nm_umov_note(2, g_nm_niv, o); nm_cnt(NM_UMOV, 1); g_nm_niv = 0; nm_cnt(NM_UMCUT, cut); return; }   /* no slot for the split: drop all */
                      g_nm_tl[o] = hi; g_nm_th[o] = b; o++; } }
    if (!cut) return;
    for (u32 i = 0; i < o; i++) { g_nm_ivl[i] = g_nm_tl[i]; g_nm_ivh[i] = g_nm_th[i]; }
    g_nm_niv = o; if (o > g_nm_ivpk) g_nm_ivpk = o; nm_cnt(NM_UMCUT, cut);
}
/* n609 CAPACITY (0x8ed; the growth itself is harmless anywhere): the span map is no longer a fixed limit. Before a request would fail on the map's half-full limit the map doubles and is rebuilt
   (same carry-over as the span GC: places, generations, store state), up to NM_MAP_MAX = 16,384 spans = 1 GB of addresses. STATED BUDGET: the kept region of the ring (C5_PERMR, 768 MB = 12,288 spans)
   is therefore what binds; beyond it the pressure release runs and a record that still cannot be placed is dropped and counted (records dropped - GATE; acceptance requires 0). Under c5_lock. */
static u32 g_nm_grown;
static void nm_map_need(u64 ns) {
    while (g_ngf_c5_probeps == 0x8ed && g_nm_nspan + ns >= NM_MAP_N / 2 && NM_MAP_N < NM_MAP_MAX) {
        static u64 lk[NM_MAP_MAX], lo_[NM_MAP_MAX], lu[NM_MAP_MAX], lsg[NM_MAP_MAX]; static u32 lx[NM_MAP_MAX], lsf[NM_MAP_MAX], ldp[NM_MAP_MAX], lw[NM_MAP_MAX], lwb[NM_MAP_MAX], lwf[NM_MAP_MAX]; static u16 lsq[NM_MAP_MAX]; static R3S lr3[NM_MAP_MAX]; u32 nl = 0;
        for (u32 h = 0; h < NM_MAP_N; h++) { if (!g_nm_sk[h]) continue; lk[nl] = g_nm_sk[h]; lo_[nl] = g_nm_so[h]; lu[nl] = g_nm_su[h]; lsg[nl] = g_nm_sg[h]; lx[nl] = g_nm_sx[h]; lsf[nl] = g_nm_sfl[h]; ldp[nl] = g_nm_sdp[h]; lsq[nl] = g_nm_spq[h]; lw[nl] = g_nm_sw[h]; lwb[nl] = g_nm_swb[h]; lwf[nl] = g_nm_swf[h]; lr3[nl] = g_r3s[h]; nl++; }
        g_w50_ptgen++; h_memset(g_nm_sk, 0, sizeof g_nm_sk); h_memset(g_r3s, 0, sizeof g_r3s); g_nm_mapn *= 2; g_nm_grown++;
        for (u32 j = 0; j < nl; j++) { int m = nm_slot(lk[j] - 1, 1); if (m < 0) continue; g_nm_sk[m] = lk[j]; g_nm_so[m] = lo_[j]; g_nm_su[m] = lu[j]; g_nm_sg[m] = lsg[j]; g_nm_sx[m] = lx[j]; g_nm_sfl[m] = lsf[j]; g_nm_sdp[m] = ldp[j]; g_nm_spq[m] = lsq[j]; g_nm_sw[m] = lw[j]; g_nm_swb[m] = lwb[j]; g_nm_swf[m] = lwf[j]; g_r3s[m] = lr3[j]; }
        say("  n609 CAPACITY: span map grown to "); say_dec((i64)g_nm_mapn); say(" slots, spans carried "); say_dec((i64)nl); say(", flip "); say_dec((i64)g_ngf_flips); say("\n"); }
}
/* w60_222 (P1c lifetime, --ngf-mem-gc, dev, off). Spans were retired only by consolidations: a range the CPU took back (write
   tracking cut) or the game released (unmap) kept its spans for the rest of the window. A ring buffer moving through memory then
   filled the kept region (N392a pro_lodge with validation: 2046 / 2046 spans, 669 conflicts, 338 records dropped). Once per
   executed flip: a span holding no GPU-written bytes and not used for 6 flips (C5_LEAD 3 + 3, as the w60_215 recycle margin)
   is retired with the same fence-backed tag as a move (reusable only after the frame that executes its last users completed)
   and leaves the map (rebuilt: open addressing); GPU-written range list entries inside it are dropped (they no longer hold GPU
   data). Under c5_lock. */
static void nm_span_gc_m(int pr) {   /* pr (w60_242 R8): pressure release - every clean span not used in the current epoch */
    if (!g_ngf_mem_gc || g_c5_ep < 6) return;
    if (g_ngf_mem_capfix) nr_retire_poll_l(NR_SPAN_SLOT, ~0u);   /* w60_257: completed SPAN_SLOT items -> ready slots */
    int prdone = pr && g_ngf_mem_wbage && (int)(udr_marker_done(g_nr_vk) - g_nm_xser) >= 0;   /* w60_251 A13: pressure waited for every executed frame (fence-backed marker) */
    if (g_ngf_mem_fit && g_nm_nfr) { u32 d = udr_marker_done(g_nr_vk);   /* w60_237: top reclaim (only whole retired spans at the very top) */
        while (g_c5_perm >= NM_SPAN && !(g_c5_perm & (NM_SPAN - 1))) { u64 sl = (g_c5_perm >> NM_SH) - 1; if (!nm_fr_ok(sl, d)) break; nm_fr_take(sl); g_c5_perm = sl << NM_SH; g_nm_fit_top++; } }
    static u64 lk[NM_MAP_MAX], lo_[NM_MAP_MAX], lu[NM_MAP_MAX], doff[NM_MAP_MAX], evva[NM_MAP_MAX]; static u64 dsi[NM_MAP_MAX]; static u8 dev_[NM_MAP_MAX]; static u32 dtag[NM_MAP_MAX], lx[NM_MAP_MAX], lsf[NM_MAP_MAX]; static u64 lsg[NM_MAP_MAX]; static R3S lr3[NM_MAP_MAX]; int r3_ = OW_R3() && g_r3_sub; static u16 lsq[NM_MAP_MAX]; static u32 lw[NM_MAP_MAX], lwb[NM_MAP_MAX], lwf[NM_MAP_MAX]; u32 nl = 0, nd = 0, ne = 0;
    for (u32 h = 0; h < NM_MAP_N; h++) { u64 k = g_nm_sk[h]; if (!k) continue; u64 va = (k - 1) << NM_SH, ve = va + NM_SPAN;
        u32 i = nm_iv_first(va); int held = i < g_nm_niv && g_nm_ivl[i] < ve;
        int old = g_nm_su[h] + 6 <= g_c5_ep && !(g_nm_so[h] & (NM_SPAN - 1)) && !g_nm_ftag[g_nm_so[h] >> NM_SH];
        /* w60_236: a held span is released only when every GPU write to it (last tag sw) was written back to game memory
           (swb >= sw, no failed piece at or after sw), so RAM holds its bytes; the interval list must keep room for a split */
        int oldev = g_nm_su[h] + g_ngf_mem_evict_age <= g_c5_ep && !(g_nm_so[h] & (NM_SPAN - 1)) && !g_nm_ftag[g_nm_so[h] >> NM_SH];   /* w60_240 */
        int ev = held && oldev && g_ngf_mem_evict && g_nm_sw[h] && g_nm_swb[h] >= g_nm_sw[h] && g_nm_swf[h] < g_nm_sw[h];
        if (pr) { old = oldev = (pr == 2 ? g_nm_su[h] <= g_c5_ep : g_nm_su[h] < g_c5_ep) && !(g_nm_so[h] & (NM_SPAN - 1)) && !g_nm_ftag[g_nm_so[h] >> NM_SH];
                  ev = held && oldev && g_ngf_mem_evict && g_nm_sw[h] && g_nm_swb[h] >= g_nm_sw[h] && g_nm_swf[h] < g_nm_sw[h]; }
        if (g_ngf_p1cr) ev = held && oldev && g_ngf_mem_evict && g_nm_sw[h] && g_nm_swb[h] >= g_nm_sw[h] && !g_nm_swf[h] && !(g_nm_sfl[h] & (NM_SF_PIN | NM_SF_DEF)) && !g_nm_spq[h];   /* w60_242 R10: nothing pending / failed */
        if (held && oldev && g_ngf_mem_evict) g_nm_ev_cand++;
        if (ev && g_nm_niv + 2 * (ne + 2) >= NM_IVCAP) { ev = 0; g_nm_ev_skip++; }
        if (pr && g_ngf_p1cr && (g_nm_sx[h] > g_nm_xser || (g_nm_sx[h] == g_nm_xser && !prdone && pr != 2))) { old = 0; ev = 0; }   /* w60_243: last use = the last executed frame or a submitted record not executed yet; w60_251 (--ngf-mem-wbage): the last executed frame counts as done once its marker completed */
        if ((!held && old && !(g_ngf_p1cr && g_nm_spq[h])) || ev) { if (g_ngf_mem_capdiag) nm_cd_ev(11, (u32)g_nm_su[h], k - 1, (u64)g_nm_sw[h] << 32 | g_nm_swb[h]);   /* w60_258 capdiag: a span release - last-use epoch, span index, last GPU-write serial << 32 | write-back-complete serial */
            dsi[nd] = k - 1; dev_[nd] = (u8)(ev != 0); dtag[nd] = g_nm_sx[h];   /* w60_243 (review L1): write-back entries still in flight keep the span */ doff[nd++] = g_nm_so[h]; if (ev) evva[ne++] = va; }
        else { lk[nl] = k; lo_[nl] = g_nm_so[h]; lu[nl] = g_nm_su[h]; lx[nl] = g_nm_sx[h]; lsf[nl] = g_nm_sfl[h]; lsq[nl] = g_nm_spq[h]; lsg[nl] = g_nm_sg[h]; if (r3_) lr3[nl] = g_r3s[h]; lw[nl] = g_nm_sw[h]; lwb[nl] = g_nm_swb[h]; lwf[nl] = g_nm_swf[h]; nl++; } }
    if (!nd) return;
    for (u32 d = 0; d < nd; d++) { g_nm_cdrk = dev_[d] ? 4 : 3; g_nm_cdsi = dsi[d]; if (g_ngf_mem_capfix) nm_cf_put(doff[d], dtag[d]); else if (g_ngf_mem_lasttag) nm_fr_put_t(doff[d], dtag[d]); else nm_fr_put(doff[d]); }   /* w60_257 */
    g_nm_cdrk = 5; g_nm_cdsi = ~0ull;   /* w60_255 capdiag */   /* w60_241 */
    for (u32 x = 0; x < ne; x++) { u64 va = evva[x], ve = va + NM_SPAN;   /* w60_236: reads of these bytes take game memory again */
        for (u32 i = nm_iv_first(va); i < g_nm_niv && g_nm_ivl[i] < ve; i++) { u64 lo = g_nm_ivl[i] > va ? g_nm_ivl[i] : va, hi = g_nm_ivh[i] < ve ? g_nm_ivh[i] : ve; if (hi > lo) { g_nm_ev_b += hi - lo;
            if (g_r3_vf && !pr) for (u32 d = 0; d < nd; d++) if (dev_[d] && dsi[d] == va >> NM_SH) { r3_ev_check(lo, hi, doff[d] + (lo - va)); break; } } }
        g_nm_cutsite = 2; nm_iv_cut(va, ve); g_nm_ev_sp++; }
    g_w50_ptgen++; h_memset(g_nm_sk, 0, sizeof g_nm_sk); g_nm_nspan = 0; if (r3_) h_memset(g_r3s, 0, sizeof g_r3s);
    for (u32 j = 0; j < nl; j++) { int m = nm_slot(lk[j] - 1, 1); if (m < 0) continue; g_nm_sk[m] = lk[j]; g_nm_so[m] = lo_[j]; g_nm_su[m] = lu[j]; g_nm_sx[m] = lx[j]; g_nm_sfl[m] = lsf[j]; g_nm_spq[m] = lsq[j]; g_nm_sg[m] = lsg[j]; if (r3_) g_r3s[m] = lr3[j]; g_nm_sw[m] = lw[j]; g_nm_swb[m] = lwb[j]; g_nm_swf[m] = lwf[j]; g_nm_nspan++; }
    u32 o = 0;
    for (u32 r = 0; r < g_c5_nwr; r++) { const C5Wr *w = &g_c5_wr[r]; int dead = 0;
        if (w->off < C5_PERMR) for (u32 d = 0; d < nd && !dead; d++) if (w->off < doff[d] + NM_SPAN && doff[d] < w->off + w->bytes) dead = 1;
        if (dead) { nm_cnt(NM_GCWR, 1); continue; }
        if (o != r) g_c5_wr[o] = *w; o++; }
    g_c5_nwr = o;
    h_memset(g_nm_dd, 0, sizeof g_nm_dd);
    nm_cnt(NM_GCSP, nd);
}
static void nm_span_gc(void) { nm_span_gc_m(0); }
/* w60_242 R9 (bounded compaction, once per executed flip, under c5_lock): when the largest ready free run is below NM_CMP_RUN
   spans (4 MB) although at least twice that is free, the window of NM_CMP_RUN slots holding the fewest live spans (and nothing
   retired-but-pending) is emptied: each live span moves to a ready slot outside it (GPU -> GPU copy of its GPU-written bytes,
   run at the frame start before every record; RAM parts are re-uploaded by the next binding). Vacated slots are retired with
   the current frame's tag (the copies read them in this frame). At most NM_CMP_RUN spans (4 MB) per flip. */
static void nm_compact(void) {
    if (!g_ngf_p1cr || g_pt_on || !g_nm_nfr || g_nm_norph >= NM_ORPH_N) return;   /* w60_248: span tables need no runs */
    if (g_ngf_mem_capfix) nr_retire_poll_l(NR_SPAN_SLOT, ~0u);   /* w60_257b: every ready-slot count polls first (w60_257 gate: nm_pt_room did not -> 'a' 1 drop) */
    u32 d = udr_marker_done(g_nr_vk); u64 lo = NM_P1CR_BASE >> NM_SH, hi = (g_c5_perm + NM_SPAN - 1) >> NM_SH, big = 0, run = 0, rdy = 0;
    if (g_nm_cmpw > NM_CMP_RUN && g_c5_ep - g_nm_cmpw_ep > 600) g_nm_cmpw = NM_CMP_RUN;   /* w60_247: no failure for 600 flips */
    u64 W = g_nm_cmpw < NM_CMP_RUN ? NM_CMP_RUN : g_nm_cmpw > NM_RUN_MAX ? NM_RUN_MAX : g_nm_cmpw;   /* w60_247: the window the failing requests need */
    if (hi + W <= NM_SLOTSR) return;   /* the top still has a whole run */
    for (u64 sl = lo; sl < hi; sl++) { if (nm_fr_ok(sl, d)) { rdy++; if (++run > big) big = run; } else run = 0; }
    if (big >= W || rdy < W + W / 2) return;
    static int own[NM_SLOTS]; for (u64 sl = 0; sl < NM_SLOTS; sl++) own[sl] = -1;
    for (u32 h = 0; h < NM_MAP_N; h++) if (g_nm_sk[h] && !(g_nm_so[h] & (NM_SPAN - 1)) && (g_nm_so[h] >> NM_SH) < NM_SLOTSR) own[g_nm_so[h] >> NM_SH] = (int)h;
    static u8 cls[NM_SLOTS];   /* w60_247: 0 ready, 1 movable live (no pending use), 2 immovable */
    for (u64 sl = lo; sl < hi; sl++) cls[sl] = nm_fr_ok(sl, d) ? 0 : (own[sl] >= 0 && !g_nm_ftag[sl] && g_nm_sx[own[sl]] < g_nm_xser + 1) ? 1 : 2;
    u64 best = ~0ull, bl = ~0ull, nlive = 0, nbad = 0;   /* sliding window: O(slots) */
    for (u64 sl = lo; sl < hi; sl++) { nlive += cls[sl] == 1; nbad += cls[sl] == 2;
        if (sl >= lo + W) { nlive -= cls[sl - W] == 1; nbad -= cls[sl - W] == 2; }
        if (sl + 1 >= lo + W && !nbad && nlive < bl) { bl = nlive; best = sl + 1 - W; if (!nlive) break; } }
    if (best == ~0ull || !bl || rdy - (W - bl) < bl) return;
    if (!g_nm_cp) { g_nm_cp = (NmCp *)calloc(NM_CP_N, sizeof(NmCp)); if (!g_nm_cp) return; }
    u32 c0 = g_nm_ncp, moved = 0; u64 dsl = lo;
    for (u64 sl = best; sl < best + W; sl++) { int h = own[sl]; if (h < 0 || g_nm_ftag[sl]) continue; if (g_nm_sx[h] >= g_nm_xser + 1) { nm_cnt(NM_CMPSKIP, 1); continue; }   /* w60_243 */
        while (dsl < hi && ((dsl >= best && dsl < best + W) || !nm_fr_ok(dsl, d))) dsl++;
        if (dsl >= hi) break;
        u64 va = (g_nm_sk[h] - 1) << NM_SH, ve = va + NM_SPAN, old = g_nm_so[h], nw = dsl << NM_SH; u32 nc = 0;
        for (u32 i = nm_iv_first(va); i < g_nm_niv && g_nm_ivl[i] < ve; i++) nc++;
        if ((u32)(g_nm_ncp + nc - __atomic_load_n(&g_nm_cpt, __ATOMIC_ACQUIRE)) > NM_CP_N) { nm_cnt(NM_CPOVR, 1); break; }
        nm_fr_take(dsl);
        for (u32 i = nm_iv_first(va); i < g_nm_niv && g_nm_ivl[i] < ve; i++) { u64 l = g_nm_ivl[i] > va ? g_nm_ivl[i] : va, e = g_nm_ivh[i] < ve ? g_nm_ivh[i] : ve; if (e <= l) continue;
            NmCp *cp = &g_nm_cp[(g_nm_ncp++) & (NM_CP_N - 1)]; cp->src = old + (l - va); cp->dst = nw + (l - va); cp->bytes = e - l; nm_cnt(NM_MOVEB, e - l); }
        for (u32 r = 0; r < g_c5_nwr; r++) { C5Wr *w = &g_c5_wr[r];   /* w60_247: the GPU-written range list follows its span (as nm_move) */
            if ((w->base >> NM_SH) == (u64)(g_nm_sk[h] - 1) && w->off == old + (w->base - va)) w->off = nw + (w->base - va); }
        g_w50_ptgen++; g_nm_sg[h] = ++g_nm_sgc; g_nm_so[h] = nw; g_nm_sx[h] = g_nm_xser + 1; g_nm_cdsi = g_nm_sk[h] - 1; nm_fr_put(old); nm_cd_place(nw, g_nm_sk[h] - 1, 0); moved++; }
    if (!moved) return;
    if (g_nm_ncp != c0) { g_nm_orph0[g_nm_norph] = c0; g_nm_orphn[g_nm_norph] = g_nm_ncp - c0; g_nm_norph++; }
    h_memset(g_nm_dd, 0, sizeof g_nm_dd); nm_cnt(NM_CMP, 1); nm_cnt(NM_CMPSP, moved);
}
static void nm_wb_unmap_l(const u64 *va, const u64 *len, u32 stride, u32 n);   /* w60_256 R31 */
static void (*g_w50_rm_unmap_fn)(const u64 *vl, u32 n, int all);   /* w50 RMIR (set when on) */
static void nm_unmap_apply(void) {   /* under c5_lock */
    if (!__atomic_load_n(&g_nm_num, __ATOMIC_RELAXED) && !__atomic_load_n(&g_nm_umovf, __ATOMIC_RELAXED)) return;
    NmUm *q; u32 n; int ovf;   /* (w60_259: sized for F4; off fills <= NM_UM_N) */   /* (static: the submit thread may be a fiber) */
    while (__atomic_exchange_n(&g_nm_umlk, 1, __ATOMIC_ACQUIRE)) { }
    q = g_nm_umq; n = g_nm_num; for (u32 i = 0; i < n; i++) { q[i].va = g_nm_um[i].va; q[i].len = g_nm_um[i].len; } g_nm_num = 0; ovf = g_nm_umovf; g_nm_umovf = 0;
    __atomic_store_n(&g_nm_umlk, 0, __ATOMIC_RELEASE);
    if (ovf) { u64 wb = 0; for (u32 i = 0; i < g_nm_niv; i++) wb += g_nm_ivh[i] - g_nm_ivl[i]; nm_umov_note(1, g_nm_niv, n); g_nm_niv = 0; nm_cnt(NM_UMOV, 1); nm_cnt(NM_UMCUT, wb); }
    else for (u32 i = 0; i < n; i++) if (q[i].len) { g_nm_cutsite = 1; nm_iv_cut(q[i].va, q[i].va + q[i].len); }
    if (g_ngf_mem_wbupto && !ovf && n) nm_wb_unmap_l(&q[0].va, &q[0].len, 2, n);
    if (g_w50_rm_unmap_fn) g_w50_rm_unmap_fn(&q[0].va, n, ovf);   /* w50 RMIR: unmapped (or overflowed) ranges lose their VALID pages */
    if (g_ngf_mem_wbupto && ovf && g_nr_life_on) { static const u64 all_va = 0, all_len = ~0ull >> 1; nm_wb_unmap_l(&all_va, &all_len, 1, 1); g_nr_li_wbovf++; }   /* w46_m9_16: release queue overflowed - every pending write-back piece is cancelled */   /* w60_256 R31: pending write-back pieces in the released ranges are cancelled */
    h_memset(g_nm_dd, 0, sizeof g_nm_dd);
}
/* w60_205 (--ngf-mem-ramchk M, dev diagnostic): NGF never writes RAM, so a change of the game's RAM inside a GPU-written range
   means another writer: the game's CPU (P1e: a CPU write after NGF took the range; ngf_mem keeps serving its GPU copy = stale)
   or, in the dev window only, E6's write-back of the same work (c5_d1_class 6 / 7). At each new executed flip every GPU-written
   range is hashed and compared with its hash at the previous flip (same [lo, hi)). M 1: count; 2: also cut the CPU-changed ranges
   from the written list (their next read takes RAM); 3: cut every changed range. Hashing runs outside c5_lock. */
enum { NM_RH_N = 8192 };   /* (w60_259 F4: arrays sized NM_IV_BIG, limit NM_RHCAP = NM_IVCAP with the option: every interval stays checked) */   /* w60_242 R7: = NM_IV_N (was 4096: later intervals were never checked) */
 static u32 g_nm_nrh; static u64 g_nm_rh_ep = ~0ull;

static u64 g_nm_rlog[16][4]; static u32 g_nm_nrlog;   /* first changed ranges: lo, bytes, kind (6 / 7 E6, 0 CPU), flip */
static void rc_peek(u64 a, u64 n, int on); static void rc_rel(u64 a, u64 n, u32 ci);   /* w47 gd3d (--ngf-mem-cpuread only) */
static void nm_ramchk(u64 ep) {
    if (!g_ngf_mem_ramchk || ep == g_nm_rh_ep) return;
    g_nm_rh_ep = ep;
    c5_lock(); u32 n = g_nm_niv < (g_ngf_p1cr ? (u32)NM_RHCAP : 4096u) ? g_nm_niv : (g_ngf_p1cr ? (u32)NM_RHCAP : 4096u); for (u32 i = 0; i < n; i++) { g_nm_rc_lo[i] = g_nm_ivl[i]; g_nm_rc_hi[i] = g_nm_ivh[i]; }
    u32 nwf = g_nm_nwf, wfo = g_nm_wfovf; static u64 wl[NM_WF_N], wh[NM_WF_N]; if (nwf > NM_WF_N) { nwf = NM_WF_N; wfo = 1; } for (u32 i = 0; i < nwf; i++) { wl[i] = g_nm_wfl[i]; wh[i] = g_nm_wfh[i]; } g_nm_nwf = 0; g_nm_wfovf = 0; c5_unlock();
    u32 j = 0, ncut = 0; u64 cl[64], ch[64];
    for (u32 i = 0; i < n; i++) {
        u64 lo = g_nm_rc_lo[i], hi = g_nm_rc_hi[i]; g_nm_rc_h[i] = 0; g_nm_rc_k[i] = 0;
        if (hi <= lo || !nsh_rd_ok(lo, hi - lo)) continue;
        if (g_w47_rc) rc_peek(lo, hi - lo, 1);
        g_nm_rc_h[i] = c5_hash((const u8 *)lo, hi - lo); nm_cnt(NM_RCK, 1); nm_cnt(NM_RCKB, hi - lo);
        if (g_w47_rc) rc_peek(lo, hi - lo, 0);
        while (j < g_nm_nrh && g_nm_rh_lo[j] < lo) j++;
        if (j < g_nm_nrh && g_nm_rh_lo[j] == lo && g_nm_rh_hi[j] == hi && g_nm_rh_h[j] && g_nm_rh_h[j] != g_nm_rc_h[i]) {
            u32 k = c5_d1_class(lo, hi - lo); g_nm_rc_k[i] = (u8)(k ? k : 1);
            if (k) { nm_cnt(NM_RCE, 1); nm_cnt(NM_RCEB, hi - lo); } else { nm_cnt(NM_RCC, 1); nm_cnt(NM_RCCB, hi - lo); }
            if (g_nm_nrlog < 16) { g_nm_rlog[g_nm_nrlog][0] = lo; g_nm_rlog[g_nm_nrlog][1] = hi - lo; g_nm_rlog[g_nm_nrlog][2] = k; g_nm_rlog[g_nm_nrlog][3] = ep; g_nm_nrlog++; }
            int nw = 0; if (g_ngf_mem_ramchk == 4) { nw = !wfo; for (u32 w = 0; w < nwf && nw; w++) if (wl[w] < hi && lo < wh[w]) nw = 0; if (nw) { nm_cnt(NM_RCNW, 1); nm_cnt(NM_RCNWB, hi - lo); } }   /* w60_206: changed, NGF did not write it since the last check */
            if ((g_ngf_mem_ramchk == 2 && !k) || g_ngf_mem_ramchk == 3 || nw) { if (ncut < 64) { cl[ncut] = lo; ch[ncut] = hi; ncut++; } }
        }
    }
    for (u32 i = 0; i < n; i++) { g_nm_rh_lo[i] = g_nm_rc_lo[i]; g_nm_rh_hi[i] = g_nm_rc_hi[i]; g_nm_rh_h[i] = g_nm_rc_h[i]; } g_nm_nrh = n;
    if (ncut) { c5_lock(); for (u32 c = 0; c < ncut; c++) { g_nm_cutsite = 3; nm_iv_cut(cl[c], ch[c]); nm_cnt(NM_RCUT, ch[c] - cl[c]); } h_memset(g_nm_dd, 0, sizeof g_nm_dd); c5_unlock(); }
}
/* w60_207 (--ngf-mem-wt, dev, off; P1e pulled into P1c): the production form of ramchk 4. ngf_mem subscribes to the
   write-tracking service (e3_platform.h wt_*): pages the OS reports written - from the journal of every resetting query
   since the last check, plus the not-yet-reset watch over each GPU-written range - are the only candidates. Each candidate page
   piece inside a GPU-written range is hashed and compared with its baseline (hash when NGF last knew the RAM bytes); a changed
   piece whose range NGF did not write since the last check was written by another writer (the game's CPU) -> cut from the
   written list (the next read takes RAM). Unchanged pieces (a page shared with other data) are kept. Baselines are made for new
   GPU-written pages at the check (one hash per page, once). */
static u8 *g_nm_wbs;   /* w60_249: write-back snapshot bytes (see NmWb) */
static int nm_wbs_cut(u64 lo, u64 hi, int nw, u64 *cl, u64 *ch, u32 *ncut, u64 *ncb);
static int nm_w50_wbpend(u64 lo, u64 hi);
enum { W50_SH_N = 1 << 16 };
static u64 g_w50_shk[W50_SH_N]; static u8 *g_w50_shp[W50_SH_N]; static u32 g_w50_shn; static u64 g_w50_shseed;
static int nm_w50_shslot(u64 pg, int make, int *created) {   /* page-keyed shadow slot; -1 none / full */
    u32 h = (u32)((pg * 0x9E3779B97F4A7C15ull) >> 48); *created = 0;
    for (u32 k = 0; k < 32; k++) { u32 x = (h + k) & (W50_SH_N - 1); if (g_w50_shk[x] == pg) return (int)x;
        if (!g_w50_shk[x]) { if (!make || g_w50_shn >= W50_SH_N / 2) return -1; u8 *b = (u8 *)malloc(4096); if (!b) return -1; g_w50_shk[x] = pg; g_w50_shp[x] = b; g_w50_shn++; if (mem_ok(pg, 4096)) mem_copy(b, (const void *)pg, 4096); else h_memset(b, 0, 4096); *created = 1; return (int)x; } }
    return -1; }
static void nm_w50_shseed(u64 a, u64 e) {   /* w50 CPUWORDS: a range becomes GPU-written: the CPU's bytes of its pages are the reference for the first change */
    if (!g_w50_cpwd || e <= a || e - a > (1u << 20)) return; int c; for (u64 pg = a & ~4095ull; pg < e; pg += 4096) { nm_w50_shslot(pg, 1, &c); if (c) g_w50_shseed++; } }
static int nm_w50_shdiff(u64 lo, u64 hi, u64 *rl, u64 *rh, u32 *nr) {   /* w50 CPUWORDS: 1 = a shadow existed (runs valid); the shadow's [lo, hi) is refreshed to RAM now */
    *nr = 0; if (hi <= lo || hi - lo > 4096) return 0;
    u64 pg = lo & ~4095ull; if (((hi - 1) & ~4095ull) != pg) return 0;
    int c; int sl = nm_w50_shslot(pg, 1, &c); if (sl < 0 || c) return 0;
    const u8 *r = (const u8 *)lo; u8 *sh = g_w50_shp[sl] + (lo - pg); u64 n = hi - lo; int in = 0; u64 a0 = 0;
    for (u64 o = 0; o < n; o += 4) { u64 e = o + 4 < n ? o + 4 : n; int d = 0; for (u64 x = o; x < e; x++) if (r[x] != sh[x]) { d = 1; break; }
        if (d && !in) { in = 1; a0 = lo + o; } else if (!d && in) { in = 0; if (*nr < 64) { rl[*nr] = a0; rh[*nr] = lo + o; (*nr)++; } else { rh[63] = lo + o; } } }
    if (in) { if (*nr < 64) { rl[*nr] = a0; rh[*nr] = hi; (*nr)++; } else rh[63] = hi; }
    mem_copy(sh, r, n); return 1; }
/* n492 (agent OWNER): the baseline table is no longer fixed. NM_PB_N = its present slot count (131,072 at the start as before); with OW_GROW() it doubles when it is half full or
   a probe run is full, so it follows the number of GPU-owned page pieces. Only the submit thread grows it (nm_wt_check), under c5_lock; the readers (nm_wb_rebase / nm_wbs_rebase) hold
   c5_lock. Bound 2^24 slots (8 M pieces = 32 GB of 4 KB pages) or no memory: reported (LIM_WTSLOT / LIM_WTBASE) and the piece is UNKNOWN (stays GPU-owned). */
enum { NM_CAND_N = 1 << 16 };
static u64 g_nm_pbk0[1 << 17], g_nm_pbh0[1 << 17], *g_nm_pbk = g_nm_pbk0, *g_nm_pbh = g_nm_pbh0; static u32 g_nm_pbn = 1 << 17, g_nm_pbsh = 47, g_nm_pbgr, g_nm_pbini; static u64 g_nm_pbunk; static u32 g_nm_npb;
#define NM_PB_N g_nm_pbn   /* page -> baseline hash (0: none) */
static u64 *g_nm_cand; static u32 g_nm_candc, g_nm_candpk, g_nm_ncand, g_nm_candovf; static u64 g_nm_wt_ep = ~0ull;
static u64 g_nm_hw_pbin;   /* w60_252 R26 instrument: peak key count INSIDE a check (before any prune) */
static u32 g_nm_pbodn = ~0u;   /* w60_252 R26 (wtrecl): key count after this check's last on-demand prune (~0u: none yet) */
static u32 nm_pb_home(u64 pg) { return (u32)((pg * 0x9E3779B97F4A7C15ull) >> g_nm_pbsh) & (NM_PB_N - 1); }
static u32 nm_pb_slot(u64 pg, int make) {   /* open addressing; ~0u: none / full */
    u32 h = nm_pb_home(pg);
    for (u32 k = 0; k < 64; k++) { u32 s = (h + k) & (NM_PB_N - 1);
        if (g_nm_pbk[s] == pg) return s;
        if (!g_nm_pbk[s]) { if (!make || g_nm_npb >= NM_PB_N / 2) return ~0u; g_nm_pbk[s] = pg; g_nm_pbh[s] = 0; g_nm_npb++; if (g_nm_npb > g_nm_hw_pbin) g_nm_hw_pbin = g_nm_npb; return s; } }
    return ~0u;
}
static int nm_pb_set(u32 n) {   /* under c5_lock, submit thread: a table of n slots (a power of two), every key and baseline carried over; the old arrays are freed (readers hold c5_lock) */
    u64 *k1 = (u64 *)calloc(n, 8), *h1 = (u64 *)calloc(n, 8), *k0 = g_nm_pbk, *h0 = g_nm_pbh; if (!k1 || !h1) { free(k1); free(h1); return 0; }
    u32 n0 = g_nm_pbn, sh = 64; for (u32 x = n; x > 1; x >>= 1) sh--;
    g_nm_pbk = k1; g_nm_pbh = h1; g_nm_pbn = n; g_nm_pbsh = sh; g_nm_npb = 0;
    for (u32 i = 0; i < n0; i++) if (k0[i]) { u32 s = nm_pb_slot(k0[i], 1); if (s != ~0u) h1[s] = h0[i]; }   /* (half as full as before: a key that does not fit gets a new baseline later) */
    if (k0 != g_nm_pbk0) { free(k0); free(h0); }
    return 1; }
static int nm_pb_grow(void) {   /* not under c5_lock */
    if (!OW_GROW() || g_ngf_c5_probeps == 0x8e2 || g_nm_pbn >= (1u << 24)) return 0;
    c5_lock(); int ok = nm_pb_set(g_nm_pbn * 2); c5_unlock(); if (ok) { g_nm_pbgr++; say("  n492 BASELINES: table grown to "); say_dec((i64)g_nm_pbn); say(" slots, keys "); say_dec((i64)g_nm_npb); say(", flip "); say_dec((i64)g_ngf_flips); say("\n"); } return ok; }
/* w60_252 R26 (--ngf-mem-wtrecl): delete the key in slot i - backward-shift deletion for linear probing, no tombstones. Every
   later key of the same run whose home is NOT cyclically in (i, j] moves into the hole (it only moves closer to its home, so the
   64-probe bound of nm_pb_slot still holds and no lookup chain is broken); the run ends at the first empty slot. */
static void nm_pb_del(u32 i) {
    if (i >= NM_PB_N || !g_nm_pbk[i]) return;
    for (u32 j = i;;) { j = (j + 1) & (NM_PB_N - 1); u64 k = g_nm_pbk[j]; if (!k) break;
        u32 hm = nm_pb_home(k);
        if (i < j ? (hm > i && hm <= j) : (hm > i || hm <= j)) continue;   /* home in (i, j]: stays */
        g_nm_pbk[i] = k; g_nm_pbh[i] = g_nm_pbh[j]; i = j; }
    g_nm_pbk[i] = 0; g_nm_pbh[i] = 0; g_nm_npb--;
}
/* w60_242 R5 prune (under c5_lock): keep only keys inside a current GPU-written range. w60_252 R26 tight (--ngf-mem-wtrecl):
   keep only keys that are a CURRENT piece start (inside a range and the range start or a page start) - a key inside a range that
   is no longer a piece start (the range grew below it) is never looked up again (nm_wt_check / nm_wb_rebase / nm_wbs_rebase key
   by max(range start, page)) but R5 kept it for the life of the range. Returns the keys removed. Instrument (both): dead keys. */
static u32 nm_pb_prune(int tight) {
    static u64 *tk, *th; static u32 tn; u32 nk = 0, rem = 0, dz = 0, di = 0;
    if (tn < NM_PB_N) { free(tk); free(th); tk = (u64 *)calloc(NM_PB_N, 8); th = (u64 *)calloc(NM_PB_N, 8); tn = tk && th ? NM_PB_N : 0; if (!tn) { free(tk); free(th); tk = th = 0; return 0; } }   /* n492: sized with the table */
    for (u32 sx = 0; sx < NM_PB_N; sx++) { u64 k = g_nm_pbk[sx]; if (!k) continue; u32 f2 = nm_iv_first(k);
        int in = f2 < g_nm_niv && g_nm_ivl[f2] <= k, ps = in && (k == g_nm_ivl[f2] || !(k & 4095));
        if (!g_nm_pbh[sx]) dz++; if (in && !ps) di++;
        if (tight ? ps : in) { if (nk < NM_PB_N / 2) { tk[nk] = k; th[nk] = g_nm_pbh[sx]; nk++; } else if (tight) nm_cnt(NM_WTCONS, 1); else { nm_cnt(NM_WTFULL, 1); nm_cnt(NM_WTFC, 1); nm_cnt(NM_PBCAP, 1); } } else rem++; }
    h_memset(g_nm_pbk, 0, (u64)NM_PB_N * 8); h_memset(g_nm_pbh, 0, (u64)NM_PB_N * 8); g_nm_npb = 0;
    for (u32 j = 0; j < nk; j++) { u32 sl = nm_pb_slot(tk[j], 1); if (sl != ~0u) g_nm_pbh[sl] = th[j]; else if (tight) nm_cnt(NM_WTCONS, 1); else { nm_cnt(NM_WTFULL, 1); nm_cnt(NM_WTFC, 1); } }
    nm_cnt(NM_PBDZ, dz); nm_cnt(NM_PBDI, di);
    return rem;
}
/* w60_252 R26 (--ngf-mem-wtrecl): an insert failed (cap reached or a 64-probe run full) -> prune now, inside the check, and retry.
   Again in the same check only after 8192 more keys (bounded cost). Not under c5_lock (takes it). */
static u32 nm_pb_slot_odp(u64 lo) {
    if (nm_pb_grow()) { u32 s_ = nm_pb_slot(lo, 1); if (s_ != ~0u) return s_; }   /* n492 */
    if (g_nm_pbodn != ~0u && g_nm_npb < g_nm_pbodn + NM_PB_N / 16) return ~0u;
    c5_lock(); u32 rem = nm_pb_prune(1); g_nm_pbodn = g_nm_npb; c5_unlock();
    nm_cnt(NM_WTODP, 1); nm_cnt(NM_PBPR, rem);
    return nm_pb_slot(lo, 1);
}
/* w60_252 R26 (--ngf-mem-wtrecl): the cut list is full -> apply it now and start a new one (was: the cut was dropped). Not under c5_lock. */
static void nm_wt_flush(u64 *cl, u64 *ch, u32 *ncut) {
    c5_lock(); for (u32 c = 0; c < *ncut; c++) { g_nm_cutsite = 4; nm_iv_cut(cl[c], ch[c]); nm_cnt(NM_WTCUT, ch[c] - cl[c]); } h_memset(g_nm_dd, 0, sizeof g_nm_dd); c5_unlock();
    *ncut = 0; nm_cnt(NM_WTCLF, 1);
}
static void nm_wt_add(void *ctx, u64 pg) { (void)ctx; pg &= ~4095ull; static const NmGa g[] = {{(void **)&g_nm_cand, 8}};
    if ((OW_GROW() || g_nm_ncand < NM_CAND_N) && nm_gl(g, 1, &g_nm_candc, g_nm_ncand + 1, NM_CMAX, 3)) { g_nm_cand[g_nm_ncand++] = pg; if (g_nm_ncand > g_nm_candpk) g_nm_candpk = g_nm_ncand; } else g_nm_candovf = 1; }
static void nm_u64sort(u64 *a, u32 n) {   /* heap sort (no CRT qsort) */
    for (u32 s = n / 2; s-- > 0; ) { u32 r = s; for (;;) { u32 c = 2 * r + 1; if (c >= n) break; if (c + 1 < n && a[c] < a[c + 1]) c++; if (a[r] >= a[c]) break; u64 t = a[r]; a[r] = a[c]; a[c] = t; r = c; } }
    for (u32 e = n; e-- > 1; ) { u64 t = a[0]; a[0] = a[e]; a[e] = t; u32 r = 0; for (;;) { u32 c = 2 * r + 1; if (c >= e) break; if (c + 1 < e && a[c] < a[c + 1]) c++; if (a[r] >= a[c]) break; t = a[r]; a[r] = a[c]; a[c] = t; r = c; } }
}
/* w50 WTPAR (--ngf-mem-wtpar N, dev, OFF): the write-tracking check's per-piece hashes (c5_hash of each dirty GPU-written page piece)
   are computed by N dedicated worker threads plus the submit thread BEFORE the (order-dependent) decision loop, which then reads
   them in the same piece order. Decisions are unchanged; only where the hashing runs. Work is handed out in chunks of 16 pieces
   through one 64-bit word (total << 24 | next index), so a late worker can never take a piece of a newer check. Native NGF; no E6. */
enum { W50_WP_N = 1 << 18, W50_WP_CH = 16 };
static u32 g_w50_wtp; static void *g_w50_wtpe[8]; static u64 *g_w50_wplo, *g_w50_wphi, *g_w50_wph;
static volatile u64 g_w50_wpw; static volatile u32 g_w50_wpd; static volatile u64 g_w50_wpn[5];   /* [0] checks, [1] pieces, [2] by workers, [3] submit-thread wait us, [4] pieces over the cap (inline) */
static void w50_wp_run(int wk) {
    for (;;) { u64 w = __atomic_fetch_add(&g_w50_wpw, W50_WP_CH, __ATOMIC_ACQ_REL); u32 tot = (u32)(w >> 24) & 0xFFFFFFu, i = (u32)w & 0xFFFFFFu;
        if (i >= tot) return;
        u32 e = i + W50_WP_CH < tot ? i + W50_WP_CH : tot;
        for (u32 k = i; k < e; k++) g_w50_wph[k] = c5_hash((const u8 *)g_w50_wplo[k], g_w50_wphi[k] - g_w50_wplo[k]) | 1;
        if (wk) __atomic_add_fetch(&g_w50_wpn[2], e - i, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_w50_wpd, e - i, __ATOMIC_ACQ_REL); } }
static u32 __stdcall w50_wp_worker(void *arg) { void *ev = arg; for (;;) { WaitForSingleObject(ev, 0xFFFFFFFFu); w50_wp_run(1); } return 0; }
static void w50_wp_start(u32 n) {
    if (g_w50_wtp) return;
    if (!n) { u32 nc = plat_ncpu(); n = nc < 6 ? 1 : nc < 12 ? 2 : nc < 24 ? 3 : 4; } if (n > 8) n = 8;
    g_w50_wplo = (u64 *)calloc(W50_WP_N, 8); g_w50_wphi = (u64 *)calloc(W50_WP_N, 8); g_w50_wph = (u64 *)calloc(W50_WP_N, 8);
    if (!g_w50_wplo || !g_w50_wphi || !g_w50_wph) return;
    for (u32 i = 0; i < n; i++) { g_w50_wtpe[i] = CreateEventA(0, 0, 0, 0); if (!g_w50_wtpe[i]) { n = i; break; } CreateThread(0, 1u << 20, (void *)w50_wp_worker, g_w50_wtpe[i], 0, 0); }
    g_w50_wtp = n;
}
/* the submit thread: hash pieces [0, tot) with the workers; returns when all are done */
static void w50_wp_hash(u32 tot) {
    __atomic_add_fetch(&g_w50_wpn[0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w50_wpn[1], tot, __ATOMIC_RELAXED);
    __atomic_store_n(&g_w50_wpd, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_w50_wpw, (u64)tot << 24, __ATOMIC_RELEASE);
    if (tot > 4 * W50_WP_CH) for (u32 i = 0; i < g_w50_wtp; i++) SetEvent(g_w50_wtpe[i]);
    w50_wp_run(0);
    u64 t0 = plat_ticks(); int wt = 0;
    while (__atomic_load_n(&g_w50_wpd, __ATOMIC_ACQUIRE) < tot) { __builtin_ia32_pause(); wt = 1; }
    if (wt) __atomic_add_fetch(&g_w50_wpn[3], (plat_ticks() - t0) * 1000000ull / plat_ticks_per_sec(), __ATOMIC_RELAXED);
}
static void ow_ring_cut(void) {   /* n483 rule (r): no GPU-written interval inside the game's dynamic ring outlives its frame (counted always, applied with OW_RR) */
    ow_ring_upd(); if (!g_ow_rb[0] && !g_ow_rb[1]) return;
    u64 cl[64], ch[64]; u32 n; c5_lock(); do { n = 0;   /* n494: repeated until no piece is left (was: 64 per check) */
    for (u32 i = 0; i < g_nm_niv && n < 64; i++) for (u32 p = 0; p < 2; p++) { if (!g_ow_rb[p]) continue; u64 re = g_ow_rb[p] + g_ow_rl[p] + 0x10000, lo = g_nm_ivl[i] > g_ow_rb[p] ? g_nm_ivl[i] : g_ow_rb[p], hi = g_nm_ivh[i] < re ? g_nm_ivh[i] : re;
        if (lo < hi && n < 64) { cl[n] = lo; ch[n] = hi; n++; } }
    for (u32 k = 0; k < n; k++) { g_ow_t[58]++; g_ow_t[59] += ch[k] - cl[k]; if (OW_RR()) { g_nm_cutsite = 4; nm_iv_cut(cl[k], ch[k]); } }
    if (n && OW_RR()) h_memset(g_nm_dd, 0, sizeof g_nm_dd); } while (n == 64 && OW_RR());
    c5_unlock();
}
static void nm_wt_check(u64 ep) {
    if (!g_ngf_mem_wt || ep == g_nm_wt_ep) return;
    g_nm_wt_ep = ep; nm_cnt(NM_WTCK, 1);
    if (ow_on()) ow_ring_cut();   /* n483 */
    u64 t0_ = g_w50_sp ? __builtin_ia32_rdtsc() : 0;
    if (!g_nm_pbini) { g_nm_pbini = 1; if (g_ngf_c5_probeps == 0x8e1 || g_ngf_c5_probeps == 0x8e2) { c5_lock(); nm_pb_set(1024); c5_unlock(); say("  n492 BASELINES (test): table started at 1,024 slots\n"); } }
    int rc = g_ngf_mem_wtrecl && g_ngf_p1cr; g_nm_pbodn = ~0u;   /* w60_252 R26 */
    c5_lock(); u32 n = g_nm_niv < (g_ngf_p1cr ? (u32)NM_RHCAP : 4096u) ? g_nm_niv : (g_ngf_p1cr ? (u32)NM_RHCAP : 4096u); for (u32 i = 0; i < n; i++) { g_nm_rc_lo[i] = g_nm_ivl[i]; g_nm_rc_hi[i] = g_nm_ivh[i]; }
    u32 nwf = g_nm_nwf, wfo = g_nm_wfovf; for (u32 i = 0; i < nwf; i++) { g_nm_wl2[i] = g_nm_wfl[i]; g_nm_wh2[i] = g_nm_wfh[i]; } g_nm_nwf = 0; g_nm_wfovf = 0; c5_unlock();
    int wfs = g_w50_wtf && nwf > 16;   /* w50 WTFAST (--ngf-mem-wtfast, dev, OFF): the NGF-wrote-this-range test by binary search over the write list sorted by start + prefix max of ends (same answer as the linear scan) */
    if (wfs) { u64 *key = g_nm_wk1, *sl = g_nm_wk2, *pm = g_nm_wk3; for (u32 i = 0; i < nwf; i++) key[i] = (g_nm_wl2[i] << 20) | i; nm_u64sort(key, nwf);
        u64 mx = 0; for (u32 i = 0; i < nwf; i++) { u32 x = (u32)(key[i] & (NM_WMAX - 1u)); sl[i] = g_nm_wl2[x]; if (g_nm_wh2[x] > mx) mx = g_nm_wh2[x]; pm[i] = mx; }
        for (u32 i = 0; i < nwf; i++) { g_nm_wl2[i] = sl[i]; g_nm_wh2[i] = pm[i]; } }   /* wl2 = sorted starts, wh2 = prefix max of ends */
    g_nm_ncand = 0; g_nm_candovf = 0;
    int ovf = 0;
    if (g_wts_on) {   /* w60_220 (P1e): client 1 of the one service - a resetting query per GPU-written range (other clients keep their pages) */
        static u32 ov0s_; u32 ov0 = g_wts_safe ? ov0s_ : g_wts_ovf[1];   /* n268 WTSSAFE: overflows since the last check count too */
        for (u32 i = 0; i < n && !ovf; i++) { u64 lo = g_nm_rc_lo[i] & ~4095ull, hi = (g_nm_rc_hi[i] + 4095) & ~4095ull;
            static void *pg[65536]; i64 r;
            do { r = wts_dirty(1, (void *)lo, hi - lo, pg, 65536); if (r < 0) { ovf = 1; break; } for (i64 k = 0; k < r; k++) nm_wt_add(0, (u64)pg[k]); } while (r == 65536); }
        if (g_wts_ovf[1] != ov0) ovf = 1;
        ov0s_ = g_wts_ovf[1];
    } else ovf = wt_read(&g_nm_wtcur, nm_wt_add, 0);
    for (u32 i = 0; i < n && !ovf && !g_wts_on; i++) {   /* pages written since the last reset, not yet reported by a resetting query */
        u64 lo = g_nm_rc_lo[i] & ~4095ull, hi = (g_nm_rc_hi[i] + 4095) & ~4095ull;
        static void *pg[65536]; i64 r = plat_dirty_list((void *)lo, hi - lo, pg, 65536);
        if (r < 0 || r >= 65536) { ovf = 1; break; }
        for (i64 k = 0; k < r; k++) nm_wt_add(0, (u64)pg[k]);
    }
    if (ovf || g_nm_candovf) {   /* journal overtaken / too many: every GPU-written page is a candidate (the hash decides) */
        nm_cnt(NM_WTOVF, 1); g_nm_ncand = 0; g_nm_candovf = 0;
        for (u32 i = 0; i < n; i++) for (u64 p = g_nm_rc_lo[i] & ~4095ull; p < g_nm_rc_hi[i]; p += 4096) nm_wt_add(0, p);
        if (g_nm_candovf) lim_note(LIM_OWNCAP, 3, g_nm_ncand + 1, g_nm_ncand); }   /* n494: pages of this check that nobody looks at (was silent) */
    W50_SP(12);
    nm_u64sort(g_nm_cand, g_nm_ncand);
    W50_SP(13);
    pt_wtc_note(ovf);   /* w60_248 wbself */
    u32 wpn = 0, wpk = 0; int wpo = g_w50_wtp && !g_w47_rc && g_w50_wph;   /* w50 WTPAR: same piece walk as the loop below, readable pieces hashed in parallel */
    if (wpo) { u64 pv = ~0ull; u32 jj0 = 0;
        for (u32 c = 0; c < g_nm_ncand; c++) { u64 p = g_nm_cand[c]; if (p == pv) continue; pv = p;
            while (jj0 < n && g_nm_rc_hi[jj0] <= p) jj0++;
            if (jj0 >= n) break;
            for (u32 jj = jj0; jj < n && g_nm_rc_lo[jj] < p + 4096; jj++) {
                u64 lo = g_nm_rc_lo[jj] > p ? g_nm_rc_lo[jj] : p, hi = g_nm_rc_hi[jj] < p + 4096 ? g_nm_rc_hi[jj] : p + 4096;
                if (lo >= hi) continue;
                if (wpn >= W50_WP_N) { __atomic_add_fetch(&g_w50_wpn[4], 1, __ATOMIC_RELAXED); continue; }
                if (!nsh_rd_ok(lo, hi - lo)) { g_w50_wplo[wpn] = lo; g_w50_wphi[wpn] = lo; }   /* unreadable: marked by an empty range (hash not used) */
                else { g_w50_wplo[wpn] = lo; g_w50_wphi[wpn] = hi; }
                wpn++; } }
        w50_wp_hash(wpn); }
    static u64 cl[4096], ch[4096]; u32 ncut = 0; u64 prev = ~0ull; u32 j = 0;
    for (u32 c = 0; c < g_nm_ncand; c++) { u64 p = g_nm_cand[c]; if (p == prev) continue; prev = p;
        while (j < n && g_nm_rc_hi[j] <= p) j++;
        if (j >= n) break;
        /* w60_213: EVERY GPU-written range piece in the page (w60_207 checked only the first: small buffers sharing a page with
           another range - N367 / N374 cave runs darker with wt, not with ramchk 4). Baselines are keyed by the piece start. */
        for (u32 jj = j; jj < n && g_nm_rc_lo[jj] < p + 4096; jj++) {
        u64 lo = g_nm_rc_lo[jj] > p ? g_nm_rc_lo[jj] : p, hi = g_nm_rc_hi[jj] < p + 4096 ? g_nm_rc_hi[jj] : p + 4096;
        if (lo >= hi) continue;
        nm_cnt(NM_WTDP, 1);
        u64 h;
        if (wpo && wpk < wpn) { u32 k_ = wpk++; if (g_w50_wplo[k_] != lo) { wpo = 0; __atomic_add_fetch(&g_w50_wpn[4], 1ull << 32, __ATOMIC_RELAXED); goto w50_wp_inl; }   /* (walk mismatch: never expected; inline from here) */
            if (g_w50_wphi[k_] == lo) continue; h = g_w50_wph[k_]; }
        else { w50_wp_inl:
        if (!nsh_rd_ok(lo, hi - lo)) continue;
        if (g_w47_rc) rc_peek(lo, hi - lo, 1);
        h = c5_hash((const u8 *)lo, hi - lo) | 1; }
        u32 s = nm_pb_slot(lo, 1);
        u32 w50r = 0; static u64 w50rl[64], w50rh[64]; int w50sh = 0;   /* w50 CPUWORDS: runs of 4-byte words the CPU changed since the last check (RAM vs shadow) */
        if (g_w50_cpwd) w50sh = nm_w50_shdiff(lo, hi, w50rl, w50rh, &w50r);
        if (g_w47_rc) rc_peek(lo, hi - lo, 0);
        if (s == ~0u && rc) s = nm_pb_slot_odp(lo);   /* w60_252 R26: prune inside this check, retry */
        if (s == ~0u && !rc) { nm_cnt(NM_WTFULL, 1); nm_cnt(NM_WTFA, 1); continue; }
        u64 b = 0; if (s != ~0u) { b = g_nm_pbh[s]; g_nm_pbh[s] = h; }
        int nw = !wfo;
        if (nw && wfs) { u64 H = g_nm_rc_hi[jj], L = g_nm_rc_lo[jj]; u32 lo_ = 0, hi_ = nwf; while (lo_ < hi_) { u32 m = (lo_ + hi_) >> 1; if (g_nm_wl2[m] < H) lo_ = m + 1; else hi_ = m; } if (lo_ && g_nm_wh2[lo_ - 1] > L) nw = 0; }   /* w50 WTFAST */
        else for (u32 w = 0; w < nwf && nw; w++) if (g_nm_wl2[w] < g_nm_rc_hi[jj] && g_nm_rc_lo[jj] < g_nm_wh2[w]) nw = 0;   /* NGF wrote this range since the last check? */
        if (s != ~0u) {
            if (!b) { nm_cnt(NM_WTNOB, 1); if (ow_on()) { int wp_ = nm_w50_wbpend(lo, hi); ow_path(wp_ ? 0 : 1, hi - lo); if (!wp_ && ow_nb(lo, hi)) { g_ow_t[57] += hi - lo; if (OW_RA()) { nm_cnt(NM_WTSAME, 1); continue; } } } if (!g_w50_wtnb && !(g_w50_cpw && !nm_w50_wbpend(lo, hi))) continue; g_w50_wtnbn++; }   /* w50 CPUWINS v2: a first change without a baseline is CHANGED when no write-back of the piece is pending */   /* no baseline yet: this hash becomes it; w50 WTNOBASE (--ngf-mem-wt-nobase, dev, OFF): handled as CHANGED (unknown) like R26's no-slot case - CPU bytes win unless NGF wrote the range since the last check */
            if (b == h) { nm_cnt(NM_WTSAME, 1); continue; }
            nm_cnt(NM_WTCHG, 1);
            if (ow_on() && !nm_w50_wbpend(lo, hi)) { u64 d0_ = g_ow_t[55]; if (ow_nb(lo, hi)) { g_ow_t[61] += hi - lo; if (OW_RR()) { nm_cnt(NM_WTSAME, 1); continue; } } else if (g_ow_t[55] != d0_) g_ow_t[62] += hi - lo; } }   /* n483 rule (a2) */
        else { int nr_ = ow_noslot(lo);   /* n492: no tracking slot (the table could not grow): the owner is decided by evidence, never by the missing slot */
            if (OW_GROW()) { lim_note(LIM_WTSLOT, lo & ~4095ull, NM_PB_N / 2, NM_PB_N / 2);
                if (nr_ == 1) continue;   /* RAM still holds NGF's own write-back: nobody else wrote */
                if (nr_ < 0) { lim_note(LIM_WTUNK, lo & ~4095ull, NM_PB_N / 2, NM_PB_N / 2); g_nm_pbunk++; continue; }   /* unresolved: reported as a loss */
                nm_cnt(NM_WTCONS, 1); }   /* RAM differs from NGF's last write-back: another writer, the CPU's bytes count (rules below) */
            else { nm_cnt(NM_WTCONS, 1); lim_note(LIM_WTSLOT, lo & ~4095ull, NM_PB_N / 2, NM_PB_N / 2); } }
        /* w60_252 R26 (wtrecl), fixed table: a dirty piece without a slot is handled as CHANGED - the rules below, CPU bytes win */
        { u64 cb = 0; if (g_nm_wbs && nm_wbs_cut(lo, hi, nw, cl, ch, &ncut, &cb)) { if (!cb) { nm_cnt(NM_WTKEEP, 1); ow_path(2, hi - lo); } else if (cb >= hi - lo && s != ~0u) { if (rc) { nm_pb_del(s); nm_cnt(NM_WTRECL, 1); } else g_nm_pbh[s] = 0; } continue; } }   /* w60_249 (w45 f4 / BUG 2): words, not pieces */
        if (!nw && g_w50_cpwd) {   /* w50 CPUWORDS (--ngf-mem-wt-cpuwords, dev, OFF): NGF also wrote the range -> cut exactly the words the CPU changed since the last check (shadow diff); none known -> keep (old rule) */
            if (!w50sh || !w50r) { nm_cnt(NM_WTKEEP, 1); continue; }
            for (u32 q = 0; q < w50r; q++) { if (ncut && ch[ncut - 1] == w50rl[q]) ch[ncut - 1] = w50rh[q]; else { if (ncut >= 4096 && rc) nm_wt_flush(cl, ch, &ncut); if (ncut < 4096) { cl[ncut] = w50rl[q]; ch[ncut] = w50rh[q]; ncut++; } else nm_cnt(NM_WTCOVF, 1); } g_w50_cpwdb += w50rh[q] - w50rl[q]; }
            g_w50_cpwdn++; continue; }
        if (!nw && !(g_w50_cpw && !nm_w50_wbpend(lo, hi))) { nm_cnt(NM_WTKEEP, 1); ow_path(3, hi - lo); continue; }   /* w50 CPUWINS (--ngf-mem-wt-cpuwins, dev, OFF): NGF wrote the range since the last check, the CPU changed
           the piece too, and NO write-back of it is pending / deferred / retried (RAM already holds the GPU's bytes) -> RAM is the newest copy of every byte: cut (the CPU's words reach the GPU) */
        if (!nw) g_w50_cpwn++;
        ow_cut(lo, hi, 0);   /* n480 */
        if (ncut && ch[ncut - 1] == lo) ch[ncut - 1] = hi;
        else { if (ncut >= 4096 && rc) nm_wt_flush(cl, ch, &ncut);   /* w60_252 R26 */
            if (ncut < 4096) { cl[ncut] = lo; ch[ncut] = hi; ncut++; } else nm_cnt(NM_WTCOVF, 1); }
        if (s != ~0u) { if (rc) { nm_pb_del(s); nm_cnt(NM_WTRECL, 1); } else g_nm_pbh[s] = 0; }   /* cut: no longer GPU-owned (a new baseline when NGF writes it again); w60_252 wtrecl: the key goes too */
        }
    }
    if (rc) {   /* w60_252 R26: apply the cuts first, then take the ranges again - loop 2 keys only pieces still GPU-owned (a cut piece got a fresh key + baseline here before) */
        c5_lock(); if (ncut) { for (u32 c = 0; c < ncut; c++) { g_nm_cutsite = 4; nm_iv_cut(cl[c], ch[c]); nm_cnt(NM_WTCUT, ch[c] - cl[c]); } h_memset(g_nm_dd, 0, sizeof g_nm_dd); } ncut = 0;
        n = g_nm_niv < (u32)NM_RHCAP ? g_nm_niv : (u32)NM_RHCAP; for (u32 i = 0; i < n; i++) { g_nm_rc_lo[i] = g_nm_ivl[i]; g_nm_rc_hi[i] = g_nm_ivh[i]; } c5_unlock(); }
    /* baselines for GPU-written pages that have none (new ranges): once per page */
    for (u32 i = 0; i < n; i++) for (u64 p = g_nm_rc_lo[i] & ~4095ull; p < g_nm_rc_hi[i]; p += 4096) {
        u64 lo = g_nm_rc_lo[i] > p ? g_nm_rc_lo[i] : p, hi = g_nm_rc_hi[i] < p + 4096 ? g_nm_rc_hi[i] : p + 4096;   /* w60_213: keyed by piece start */
        u32 s = nm_pb_slot(lo, 1); if (s == ~0u && rc) s = nm_pb_slot_odp(lo);   /* w60_252 R26 */
        if (s == ~0u) { lim_note(LIM_WTBASE, lo & ~4095ull, NM_PB_N / 2, NM_PB_N / 2); if (rc) { nm_cnt(NM_WTCONS, 1); continue; } nm_cnt(NM_WTFULL, 1); nm_cnt(NM_WTFB, 1); break; }   /* wtrecl: no baseline -> its next dirty check takes the conservative path (site A), never skipped */
        if (g_nm_pbh[s]) continue;
        if (nsh_rd_ok(lo, hi - lo)) g_nm_pbh[s] = c5_hash((const u8 *)lo, hi - lo) | 1; }
    if (ncut) { c5_lock(); for (u32 c = 0; c < ncut; c++) { g_nm_cutsite = 4; nm_iv_cut(cl[c], ch[c]); nm_cnt(NM_WTCUT, ch[c] - cl[c]); } h_memset(g_nm_dd, 0, sizeof g_nm_dd); c5_unlock(); }
    static u32 pbnx = (1u << 17) * 3 / 8; if (OW_GROW() && pbnx < NM_PB_N * 3 / 8) pbnx = NM_PB_N * 3 / 8; if (NM_PB_N < 1u << 17 && pbnx > NM_PB_N * 3 / 8) pbnx = NM_PB_N * 3 / 8; static u64 pbep = ~0ull;
    if (g_ngf_p1cr && g_nm_npb >= pbnx && g_c5_ep != pbep) { pbep = g_c5_ep;   /* w60_242 R5: keep only baselines inside current GPU-written ranges; w60_243 (review L5) */
        c5_lock(); u32 rem = nm_pb_prune(rc);   /* w60_252: body moved to nm_pb_prune (unchanged without wtrecl; piece starts only with it) */
        { u32 nx = g_nm_npb + NM_PB_N / 16; if (nx < NM_PB_N * 3 / 8) nx = NM_PB_N * 3 / 8; if (nx > NM_PB_N / 2 - 1) nx = NM_PB_N / 2 - 1; pbnx = nx; }
        c5_unlock(); nm_cnt(NM_PBPR, rem); }
    if (g_nm_npb > g_nm_hw_pb) g_nm_hw_pb = g_nm_npb;
    ow_tick();   /* n480 */
    W50_SP(14);
}
/* w60_221 (P1d, --ngf-mem-wb, dev, off; P1_PLAN s3.4; user decision 2 Dec 2026: EVERY GPU-written range is written back).
   GPU -> CPU write-back with native Vulkan and Windows memory operations only:
   - At the end of each executed frame (c5_execute, before its FLUSH) the game ranges written by the frame's records that live in
     spans are copied GPU -> host ring (UDR_OP_COPY_TO_HOST: buffer barrier, vkCmdCopyBuffer, transfer -> host barrier), in the
     frame's own submission: no wait, no extra submission. Per 4 KB page piece the RAM bytes at that moment are hashed (snapshot).
   - When the frame's marker has completed (udr_marker_done: its fence signalled), the submit thread (nm_submit) writes each page
     piece into game memory, ONLY the GPU-written bytes (unrelated data in the same page is never touched), and only when the
     RAM bytes still equal the snapshot: if the CPU (or any other writer) changed them after the submission, it wrote last and is
     kept. Equal bytes are not written (no needless dirty pages). Executable or non-writable pages are never written.
   - After a write, the write-tracking baselines of the pieces are renewed (our own write is not a CPU write).
   - Interim sync point: the next game submit after completion (P2 moves it to the game's own fence / label waits).
   No PS4 memory / hardware model; inputs are the game's buffer descriptors and its own memory. Nothing from E6. */
enum { NM_WB_MAX = 65536, NM_WBP_MAX = 1 << 19 }; static u32 g_nm_wbcap = 16384, g_nm_wbpcap = 1 << 17;   /* w47 F1: 16,384 entries / 131,072 pages as before; 65,536 / 524,288 with --ngf-mem-full (set before the first entry, c5_tier_decide) */
#define NM_WB_N g_nm_wbcap
#define NM_WBP_N g_nm_wbpcap
 enum { NM_WBP_E6 = 2, NM_WBP_UNMAP = 4, NM_WBP_GD = 6 };   /* w47 G-DIFF: page of a diff piece (no emit snapshot) */   /* w60_256 R31: piece cancelled by an unmap (--ngf-mem-wbupto) */   /* w60_249: piece hash marker (real hashes are odd): page E6-held at emit */
typedef struct { u64 a, n, hoff, rend; u32 tag, p0, np, pad; u32 sf, sfr; u32 wg, wgr; u64 gws; u32 org, org_pad; u32 gd, gd_pad; u64 ko; } NmWb; static u32 g_w50_ewb_et;
/* n408 PERF (switch 0x7f8 skip / 0x7f9 verify; experimental): a write-back emit pass leaves out the GPU-written ranges of the records before the last
   split-point write-back of the SAME frame that placed every piece (g_pf_wbk records, frame serial g_pf_wbtag): those ranges were copied at the split and
   no record since declared them written, so the GPU bytes are the ones already queued (same tag; the labels wait for them as before). Deferred / retry
   pieces are never left out. 0x7f9 emits everything as today and marks (NmWb.sfr) the pieces 0x7f8 would leave out; the drain counts the marked pages
   the GPU compare flags as changed and those that change game memory (must be 0). */
static u32 g_pf_wbk, g_pf_wbtag, g_pf_wbmark; static u64 g_pf_wb[12];   /* [0] ranges left out [1] bytes [2] marked pieces [3] bytes [4] marked pages drained [5] flagged changed [6] changed game memory (MISMATCH) [7] bytes [8] pieces placed (all) [9] marked pages not fitting the arena [10] passes using the rule [11] passes where it was dropped (old pieces / overflow) */
   /* w50 EARLYLBL: org_pad = early tag of an entry emitted at a split (0 none) */   /* w47 G-DIFF: gd = diff piece, ko = its kept-region offset */   /* w60_260: org = origin serial (== tag unless F2 / re-emitted deferred bytes) */   /* w60_249: sf = snapshot bytes kept (g_nm_wbs) */
/* w60_250: wg = write-tracking check generation at the emit (ngf_pt.c g_pt_wsg; a write after the emit is harvested by a later
   check); gws = E6's GPU-write log position at the emit, writes still in flight included (E6 coexistence only, removed with E6).
   A retry keeps its first snapshot: wg = gws = 0 (anything in the window counts as seen / E6 log overrun -> strict). */
static u32 g_pt_wsg;
#ifndef UD_NO_E6
static u64 e6_gw_low(void); static u64 e6_gw_pos(void); static int e6_gw_hit(u64 since, u64 lo, u64 hi);
#endif
#ifdef UD_NO_E6
#define NM_E6GW_LOW() 0ull
#define NM_E6GW_HIT(a, b, c) 0
#define NM_E6GW_POS() 0ull
#else
#define NM_E6GW_LOW() e6_gw_low()
#define NM_E6GW_HIT(a, b, c) e6_gw_hit(a, b, c)
#define NM_E6GW_POS() e6_gw_pos()
#endif
/* w60_249 (w45 BUG 2 / f4; --ngf-p1cr only): the emit-time RAM bytes of every write-back piece, kept in a CPU-side ring parallel
   to the host ring (same offsets: an entry's bytes live and die with its host-ring copy; no own accounting, no budget change;
   64 MB of address space = UDR_HOST_RING_BYTES, only the in-flight part is ever touched). With them:
   - the drain merges per 4-byte word: a word still equal to its snapshot takes the GPU's bytes, a word the CPU changed after the
     snapshot keeps the CPU's (never overwritten); the GPU's other words of the piece are no longer lost;
   - write tracking finds exactly which words the CPU changed in a piece that still has a pending write-back (RAM vs the newest
     pending snapshot) and cuts only those, so the next record that binds them takes the CPU's bytes and the GPU's pending bytes
     elsewhere in the piece stay GPU-owned (this replaces the WTKEEP keep whenever a pending snapshot covers the piece);
   - our own write renews later pending snapshots word by word (not a CPU write). */

static NmWb g_nm_wb[NM_WB_MAX]; static u32 g_nm_wbh, g_nm_wbt;   /* FIFO of copies (monotonic indices) */
static u64 g_nm_wbp[NM_WBP_MAX]; static u32 g_nm_wbph, g_nm_wbpt; static u32 g_nm_hw_wbp, g_nm_hw_nrt;   /* w60_254 R29: high-water of the piece hashes / retry list */
static u32 g_nm_tud0, g_nm_tudhw;   /* w60_254 R29: tess / GS user-data slot counter at the flip, most slots taken in one flip (ngf_c5.c) */   /* page-piece snapshot hashes (FIFO; 0 = not readable) */
static u64 g_nm_wbrh, g_nm_wbrt;   /* host ring bytes (monotonic head / tail) */
static volatile int g_nm_wbdl; static u64 g_nm_wbtk;
static void nm_pair_sort(u64 *a, u64 *b, u32 n) {   /* heap sort by a, b follows */
    for (u32 s = n / 2; s-- > 0; ) { u32 r = s; for (;;) { u32 c = 2 * r + 1; if (c >= n) break; if (c + 1 < n && a[c] < a[c + 1]) c++; if (a[r] >= a[c]) break; u64 t = a[r]; a[r] = a[c]; a[c] = t; t = b[r]; b[r] = b[c]; b[c] = t; r = c; } }
    for (u32 e = n; e-- > 1; ) { u64 t = a[0]; a[0] = a[e]; a[e] = t; t = b[0]; b[0] = b[e]; b[e] = t; u32 r = 0;
        for (;;) { u32 c = 2 * r + 1; if (c >= e) break; if (c + 1 < e && a[c] < a[c + 1]) c++; if (a[r] >= a[c]) break; t = a[r]; a[r] = a[c]; a[c] = t; t = b[r]; b[r] = b[c]; b[c] = t; r = c; } }
}
/* w60_225 (N395 hang): the write-back never reads a game page that would fault. nsh_rd_ok accepts any mapped game page
   (mem_ok), including one E6 coherence holds PAGE_NOACCESS while its GPU write is pending (e6_vk.c coh_*): reading it from
   the game's submit, under c5_lock, entered E6's fault handler (copy-back under g_coh_m) and deadlocked the submit. Here
   only the page's CURRENT protection counts (VirtualQuery: committed, readable, not guard / no-access). While E6 still
   renders, a held page is E6's to write back; the piece is skipped and counted (NM_WBHELD / NM_WBRO). */
/* w60_226 (N400: a / b / c still stopped at the window start; NM_WBHELD 0): every page piece cost one or two VirtualQuery
   calls (plat_readable / plat_query_prot), and VirtualQuery on the game's large reservations costs milliseconds (e6_vk.c
   coh_fault notes ~11 ms) -> ~12k pieces per frame = minutes inside the game's submit. Now one query per REGION of equal
   protection (plat_query_span returns where the answer stops holding), cached for the current emit / drain pass only
   (nm_pc_reset at each pass start: protection may change between passes). Same rule as w60_225: only the current
   protection counts (committed, readable, never guard / no-access). Native Windows memory query only. */
static u64 g_nm_pc_lo, g_nm_pc_hi; static u32 g_nm_pc_pr;
static void nm_pc_reset(void) { g_nm_pc_lo = g_nm_pc_hi = 0; g_nm_pc_pr = 0; }
/* w60_228 (--ngf-mem-wb2): the answer from state the runtime owns - game memory (mem_ok: the runtime's registry of the
   game's mappings), committed (lazily reserved granules: g_lz), and the protection this program set last (ptab). No Windows
   query. E6 coherence's no-access holds are visible here because E6 also changes protection only through plat_protect
   (TEMPORARY dependency: those pages are E6's to write back; removed with E6 in P4, NGF_NATIVE_AUDIT). */
static u32 nm_prot_tab(u64 a) {
    nm_cnt(NM_WBTAB, 1);
    if (!ptab_known(a) || !mem_ok(a & ~4095ull, 4096)) return 0;
    { int i = lz_find(a); if (i >= 0) { LzReg *L = &g_lz[i]; if (!__atomic_load_n(&L->cm[lz_g(L, a)], __ATOMIC_ACQUIRE)) { nm_cnt(NM_WBLZ, 1); return 0; } } }
    u32 p = ptab_get(a); return p ? p : g_data_prot;   /* (ptab keeps both data protections as 0; w42_p5 M5: 0x04 under --nx-data) */
}
static u32 nm_prot(u64 a) {
    if (g_ngf_mem_wb2) return nm_prot_tab(a);
    if (a >= g_nm_pc_lo && a < g_nm_pc_hi) return g_nm_pc_pr;
    u64 t0 = plat_ticks(), e = 0; u32 p = plat_query_span(a, &e);
    nm_cnt(NM_WBVQ, 1); nm_cnt(NM_WBVQUS, (plat_ticks() - t0) * 1000000 / plat_ticks_per_sec());
    u64 lo = a & ~4095ull; if (!p || e <= a) { p = 0; e = lo + 4096; }
    g_nm_pc_lo = lo; g_nm_pc_hi = e; g_nm_pc_pr = p; return p;
}
static int nm_rd_nofault(u64 a, u64 n) {
    if (a <= 0x10000 || !n || a + n < a) return 0;
    for (u64 p = a & ~4095ull; p < a + n; p += 4096) { u32 pr = nm_prot(p); if (!pr || (pr & 0x101) || !(pr & 0xEE)) return 0; }
    return 1;
}
/* w60_259 N15 INTERIM (NGF_NATIVE_AUDIT N15 stays OPEN): the ONE place P1 asks E6's coherence state. E6 running (its mask exists)
   -> coh_held4k as before (identical); E6 not running (NGF-only: mask NULL, Q16 AV) -> 0. Removed with E6 (P4); never extended. */
#if defined(UD_NO_E6) && !defined(NM_SRC_TAG)
#define nm_e6_held(p) 0   /* w50 N1 (N15 CLOSED in the production build): no E6, so no E6 coherence state to ask; the write-back owns every GPU-written page */
#elif defined(NM_SRC_TAG)
static int nm_e6_held(u64 p) { return coh_held4k(p); }   /* host harness: its simulated E6 holds (no coherence mask) */
#else
static int nm_e6_held(u64 p) { return coh_on() && coh_held4k(p); }
#endif
enum { NM_WBD_N = 16384 };
static u64 g_nm_wbdl_[NM_WBD_N], g_nm_wbdh_[NM_WBD_N]; static u32 g_nm_nwbd;   /* w60_228: deferred pieces (under c5_lock) */
/* w47 gd3 (--ngf-mem-gdiff-arena, dev, OFF; user 10.64 / 10.65, coordinator 9 Dec): the diff pieces of one write-back pass share ONE arena in the host
   ring (at most a quarter of the ring, at most what is free) instead of each reserving its full size; the GPU compare gives each changed page a slot
   (counter ci in the flags buffer). FIFO order of the ring is kept: every arena entry but the newest ends at the arena START, the newest at its END, so
   the ring tail passes the arena only when its last entry is drained. A page that does not fit is flagged 3: not written, shadow / mirror untouched,
   deferred like a ring-full piece today (same F2 path). */
static u32 g_w50_ar2; static u64 g_w50_ar2n[2];   /* w50 ARENA2: [0] worst-case arenas, [1] predicted (free ring short) */
static int g_w47_aro; static u64 g_w47_ar_s, g_w47_ar_e, g_w47_ar_ho; static u32 g_w47_ar_pg, g_w47_ar_ci, g_w47_ar_last, g_w47_ar_hl;
static int w47_ar_open(void) {   /* under c5_lock */
    const volatile u32 *F0 = (const volatile u32 *)udr_gdiff_flags(g_nr_vk); u64 dm = 0; if (F0) for (u32 q = 4; q < 20; q++) { u32 c = F0[NM_WBP_N + ((g_w47_ar_ci - q) & 2047)]; if (c > dm) dm = c; }   /* GPU-measured demand (changed pages) of recent completed arenas */
    u64 est = (dm << 13) + (1ull << 20); if (est < (4ull << 20)) est = 4ull << 20; g_w47_ga[6] = dm;   /* twice the recent peak + 1 MB, at least 4 MB */
    u64 fr = NM_HRING - (g_nm_wbrh - g_nm_wbrt), cap = g_w47_ar_need && g_w47_ar_need < est ? g_w47_ar_need : est, a = fr < cap ? fr : cap, ho = g_nm_wbrh % NM_HRING, skip = 0;
    if (g_w50_ar2 && g_w47_ar_need) { u64 hf = (fr / 2) & ~4095ull, c3 = est > hf ? est : hf, nd = g_w47_ar_need + 4096; cap = nd < c3 ? nd : c3; a = fr < cap ? fr : cap; g_w50_ar2n[cap == nd ? 0 : 1]++; }   /* w50 ARENA3 (n148; --ngf-mem-gdiff-arena2, dev, OFF): the arena takes the REMAINING worst case of the pass (placed pieces are subtracted, so an arena reopened after a non-diff piece does not take it again), at most max(prediction, half the free ring) */   /* w50 ARENA2 (--ngf-mem-gdiff-arena2, dev, OFF): the arena takes the WHOLE worst case (every page of every piece) when the free ring holds it - no prediction, so no page of a normal pass can miss the arena; else the predicted size as gd3 */
    if (ho + a > NM_HRING) { u64 tl = NM_HRING - ho; if (fr > tl && fr - tl >= 4096) { skip = tl; a = fr - tl < cap ? fr - tl : cap; ho = 0; } else a = tl; }
    a &= ~4095ull; if (a < 4096) return 0;
    g_nm_wbrh += skip; g_w47_ar_s = g_nm_wbrh; g_nm_wbrh += a; g_w47_ar_e = g_nm_wbrh; g_w47_ar_ho = ho; g_w47_ar_pg = (u32)(a >> 12);
    if (g_nm_wbrh - g_nm_wbrt > g_nm_hw_hr) g_nm_hw_hr = g_nm_wbrh - g_nm_wbrt;
    g_w47_ar_ci = (g_w47_ar_ci + 1) & 2047; { volatile u32 *F = (volatile u32 *)udr_gdiff_flags(g_nr_vk); if (F) F[NM_WBP_N + g_w47_ar_ci] = 0; }   /* reused only 2048 arenas later */
    g_w47_ar_hl = 0; g_w47_aro = 1; g_w47_ga[0]++; g_w47_ga[1] += a; g_w47_ga[5] += g_w47_ar_need; return 1;
}
/* w50 GDSHADOW (--ngf-mem-gdshadow, dev, OFF; review Finding 3 / FL13-FL14 Beth white flash): an upload of game memory into the kept region
   used to make the G-DIFF shadow of its pages 'not valid' (renderer gd_inval), so the next write-back of such a page copied it WHOLE into game
   memory - every word the GPU did not write went back as it was at the upload, undoing CPU writes made since. Now, when no write-back piece of
   those pages is still waiting for its drain (so the mirror's order with the drain stays exact), the uploaded bytes are copied into the RAM
   mirror here and into the GPU shadow by the renderer (UdrBufferWrite.pad = GDSH_MAGIC): the pages stay valid and their later write-back merges
   only the words the GPU changed. Uploads and write-back entries are both made on the submit thread (checked; another thread -> invalidate). */
enum { GDSH_MAGIC = 0x47445348u };
static u32 nm_gsh_up(u64 ro, const u8 *src, u64 sn, u64 bytes) {   /* 1 = consistent (pad GDSH_MAGIC), 0 = invalidate as before */
    if (!g_w50_gsh || !g_w47_gd || !g_w47_gm || !g_w50_gsl) return 0;
    if (ro + bytes > C5_PERMR || !bytes) { __atomic_add_fetch(&g_w50_gsn[4], 1, __ATOMIC_RELAXED); return 0; }
    if (g_w50_gsth && GetCurrentThreadId() != g_w50_gsth) { __atomic_add_fetch(&g_w50_gsn[3], 1, __ATOMIC_RELAXED); return 0; }
    c5_lock();
    u32 t = g_nm_wbt; int ok = 1;
    for (u64 q = ro >> 12; q <= (ro + bytes - 1) >> 12 && ok; q++) { u32 l = g_w50_gsl[q]; if (l && (int)(l - 1 - t) >= 0) ok = 0; }
    if (ok) { mem_copy(g_w47_gm + ro, src, sn); if (bytes > sn) h_memset(g_w47_gm + ro + sn, 0, bytes - sn); }
    c5_unlock();
    __atomic_add_fetch(&g_w50_gsn[ok ? 0 : 1], 1, __ATOMIC_RELAXED); if (ok) __atomic_add_fetch(&g_w50_gsn[2], bytes, __ATOMIC_RELAXED);
    return ok ? GDSH_MAGIC : 0;
}
/* w50 WBGO (--ngf-mem-wb-gpuonly, dev, OFF): a span piece inside a direct mapping the game made WITHOUT any CPU access bit
   (sceKernelMapDirectMemory prot & 7 == 0: GPU-only on the PS4, the CPU cannot read it) is not copied to the host or written back
   - no CPU reader exists. Counters by class always (bytes): [0] GPU-only, [1] CPU-accessible, [2] not a direct mapping / table busy. */
static u32 g_w50_wbgo; static u64 g_w50_wbc[4];
static int w50_wb_gpuonly(u64 x, u64 e) {
    static int last = -1; int cls = 2;
    if (pm_trylock(&g_dmap_lock) != 0) return 2;
    int i = last; if (!(i >= 0 && i < g_ndmap && x >= g_dmap[i].va && e <= g_dmap[i].va + g_dmap[i].len)) { i = -1; for (int j = 0; j < g_ndmap; j++) if (x >= g_dmap[j].va && x < g_dmap[j].va + g_dmap[j].len) { i = j; break; } }
    if (i >= 0 && e <= g_dmap[i].va + g_dmap[i].len) { last = i; cls = (g_dmap[i].prot & 7) ? 1 : 0; }
    pm_unlock(&g_dmap_lock); return cls;
}
static int nm_wb_put(u64 x, u64 e, int k, u32 tag, u64 hfix) {   /* w60_246: one span piece -> host-ring copy + write-back entry (under c5_lock); 0 = no room */
    { int cl = w50_wb_gpuonly(x, e); g_w50_wbc[cl] += e - x; if (cl == 0 && g_w50_wbgo && !hfix) { g_w50_wbc[3] += e - x; return 1; } }   /* w50 WBGO */
    u64 off = g_nm_so[k] + (x & (NM_SPAN - 1)), len = e - x;
    u32 np = (u32)(((e + 4095) >> 12) - (x >> 12));
    int ar = g_w47_gda && g_w47_gd && !hfix && udr_gdiff_flags(g_nr_vk);   /* w47 gd3 */
    if (!ar) g_w47_aro = 0;   /* anything else placed in the ring closes the arena (order kept) */
    else if (!g_w47_aro && !w47_ar_open()) ar = 0;   /* no room for an arena: the old full-size reservation (defers as today) */
    u64 ho = g_nm_wbrh % NM_HRING, skip = ho + len > NM_HRING ? NM_HRING - ho : 0;
    if (ar) { if (g_nm_wbh - g_nm_wbt >= NM_WB_N || g_nm_wbph - g_nm_wbpt + np > NM_WBP_N) return 0; ho = g_w47_ar_ho; skip = 0; }
    else {
    if (g_nm_wbrh + skip + len - g_nm_wbrt > NM_HRING || g_nm_wbh - g_nm_wbt >= NM_WB_N || g_nm_wbph - g_nm_wbpt + np > NM_WBP_N) return 0;
    if (skip) { g_nm_wbrh += skip; ho = 0; } }
    NmWb *w = &g_nm_wb[g_nm_wbh % NM_WB_N]; w->a = x; w->n = len; w->hoff = ho; w->tag = tag; w->p0 = g_nm_wbph; w->np = np; w->pad = 0; w->org = g_nm_porg && (int)(g_nm_porg - tag) < 0 ? g_nm_porg : tag; w->org_pad = g_w50_ewb_et; if (w->org != tag) { g_nm_wborgn++; nm_cnt(NM_F2ORG, 1); }   /* w60_260 */   /* w60_248: pad marks extent entries */
    if (g_ngf_p1cr && !g_nm_wbs) { static int tried; if (!tried) { tried = 1; g_nm_wbs = (u8 *)malloc(NM_HRING); } }   /* w60_249 */
    w->sf = g_ngf_p1cr && g_nm_wbs && !hfix; w->sfr = hfix ? 0 : g_pf_wbmark; g_pf_wb[8]++; if (w->sfr) { g_pf_wb[2]++; g_pf_wb[3] += len; } w->gd = g_w47_gd && !hfix; w->gd_pad = (u32)ar; w->ko = off; if (w->gd) w->sf = 0; if (w->sf && !w->pad) { g_w47_sfhi = g_nm_wbh; g_w47_sfany = 1; }   /* w47 WBRENEW: newest sf entry */   /* w47 G-DIFF */   /* a retry keeps its FIRST snapshot hash only: no bytes (old whole-piece rule) */
    w->wg = hfix ? 0 : g_pt_wsg; w->wgr = 0; w->gws = (hfix || !g_ngf_p1cr || NOE6_ON) ? 0 : NM_E6GW_LOW();   /* w60_250 */
    if (g_ngf_p1cr) { if (g_nm_spq[k] < 0xFFFF) g_nm_spq[k]++; if (g_ngf_mem_wbcold) nm_cnt(NM_WCSU, 1); else g_nm_su[k] = g_c5_ep; g_nm_sx[k] = tag; }   /* w60_242 R1 / R10: the copy reads the span this frame; w60_258 wbcold: fence tag + in-flight count only, not a record use */
    for (u64 p = x & ~4095ull; p < e; p += 4096) { u64 lo = x > p ? x : p, hi = e < p + 4096 ? e : p + 4096;
        if (w->gd) { (void)lo; (void)hi; g_nm_wbp[g_nm_wbph % NM_WBP_N] = NM_WBP_GD; g_nm_wbph++;
            if (g_w50_gsl) { u64 q = (off + (p > x ? p - x : 0)) >> 12; if (q < (C5_PERMR >> 12)) g_w50_gsl[q] = g_nm_wbh + 1; if (!g_w50_gsth) g_w50_gsth = GetCurrentThreadId(); }   /* w50 GDSHADOW */
            continue; }   /* w47 G-DIFF: the GPU finds the changed pages; the drain merges per word with the mirror */
        if (g_ngf_p1cr && nm_e6_held(lo & ~4095ull)) { nm_cnt(NM_WBE6OWN, 1); g_nm_wbp[g_nm_wbph % NM_WBP_N] = NM_WBP_E6; g_nm_wbph++; continue; }   /* w60_249 C1 / N13: E6 coexistence only, removed with E6 -
           E6 holds a page only because E6 wrote it and delivers its own result to RAM: no NGF write-back, no snapshot, no retry */
        int ok = nm_rd_nofault(lo, hi - lo); if (!ok) nm_cnt(NM_WBHELD, 1);
        if (w->sf && ok) mem_copy(g_nm_wbs + ho + (lo - x), (const void *)lo, hi - lo);   /* w60_249: the bytes; the hash is taken of this copy */
        u64 hs = ok ? (hfix ? hfix : (c5_hash(w->sf ? g_nm_wbs + ho + (lo - x) : (const u8 *)lo, hi - lo) | 1)) : 0;   /* a retry (np == 1) keeps its first snapshot (w60_249: the w60_247f held branch is gone - held pages are E6's, above) */
        if (ok && hfix) nm_cnt(NM_RSUSE, 1);
        g_nm_wbp[g_nm_wbph % NM_WBP_N] = hs; g_nm_wbph++; }
    if (g_nm_wbph - g_nm_wbpt > g_nm_hw_wbp) g_nm_hw_wbp = g_nm_wbph - g_nm_wbpt;   /* w60_254 R29 */
    if (ar && g_w50_ar2) { u64 u_ = ((u64)np << 12) + 4096; g_w47_ar_need = g_w47_ar_need > u_ ? g_w47_ar_need - u_ : 0; }   /* w50 ARENA3: remaining worst case */
    if (ar) { if (g_w47_ar_hl) g_nm_wb[g_w47_ar_last % NM_WB_N].rend = g_w47_ar_s; w->rend = g_w47_ar_e; g_w47_ar_last = g_nm_wbh; g_w47_ar_hl = 1; g_nm_wbh++; }   /* w47 gd3: the newest arena entry frees the arena */
    else { g_nm_wbrh += len; w->rend = g_nm_wbrh; g_nm_wbh++; } if (g_nm_wbrh - g_nm_wbrt > g_nm_hw_hr) g_nm_hw_hr = g_nm_wbrh - g_nm_wbrt;   /* w60_263 */
    UdrCopyToHost ch; h_memset(&ch, 0, sizeof ch); ch.buffer = g_c5_ring; ch.offset = off; ch.bytes = len; ch.host_off = ho;
    if (w->gd) ch.pad = 1u | ((w->p0 % NM_WBP_N) << 1);   /* w47 G-DIFF */
    if (ar) { ch.pad |= (1u << 20) | (g_w47_ar_ci << 21); ch.host_off = g_w47_ar_ho | ((u64)g_w47_ar_pg << 32); }   /* w47 gd3: arena base | arena pages, counter ci */
    c5_emit_rec(UDR_OP_COPY_TO_HOST, &ch, sizeof ch); nm_cnt(NM_WBR, 1); nm_cnt(NM_WBEB, len);
    if (g_ngf_mem_wbupto) nr_note(NR_WB_PIECE, 1, 0, g_nm_wbh - g_nm_wbt);   /* w60_256 R31: WB_PIECE (drain-style kind) */
    return 1;
}
/* w60_249: write tracking found piece [lo, hi) (<= one page) changed since its baseline. If pending write-back snapshots cover it,
   cut exactly the 4-byte words whose RAM differs from the newest covering snapshot (the CPU wrote them after that emit); words no
   snapshot covers follow the old rule (cut when NGF did not write the range since the last check: nw). 0 = no covering snapshot,
   or the piece also has deferred / retry write-back (no bytes kept): the caller applies the old rule. *ncb = bytes cut. */
static int nm_w50_wbpend(u64 lo, u64 hi) {   /* w50 CPUWINS: any write-back of [lo, hi) still pending (FIFO), deferred or retried */
    int r = 0; c5_lock();
    for (u32 i = 0; i < g_nm_nrt && !r; i++) if (g_nm_rtl[i] < hi && lo < g_nm_rth[i]) r = 1;
    for (u32 i = 0; i < g_nm_nwbd && !r; i++) if (g_nm_wbdl_[i] < hi && lo < g_nm_wbdh_[i]) r = 1;
    for (u32 t = g_nm_wbt; t != g_nm_wbh && !r; t++) { const NmWb *w = &g_nm_wb[t % NM_WB_N]; if (w->a < hi && lo < w->a + w->n) r = 1; }
    c5_unlock(); return r; }
static int nm_wbs_cut(u64 lo, u64 hi, int nw, u64 *cl, u64 *ch, u32 *ncut, u64 *ncb) {
    *ncb = 0; if (!g_nm_wbs || !g_ngf_p1cr || hi <= lo || hi - lo > 4096) return 0;
    static u8 ns[4096], cv[4096]; u64 nb = hi - lo, p = lo & ~4095ull; int any = 0;
    c5_lock();
    for (u32 i = 0; i < g_nm_nrt; i++) if (g_nm_rtl[i] < hi && lo < g_nm_rth[i]) { c5_unlock(); return 0; }
    for (u32 i = 0; i < g_nm_nwbd; i++) if (g_nm_wbdl_[i] < hi && lo < g_nm_wbdh_[i]) { c5_unlock(); return 0; }
    h_memset(cv, 0, nb);
    for (u32 t = g_nm_wbt; t != g_nm_wbh; t++) { const NmWb *w = &g_nm_wb[t % NM_WB_N]; if (w->pad || !w->sf) continue;   /* oldest -> newest: the newest wins */
        u64 e = w->a + w->n; if (w->a >= hi || e <= lo) continue;
        u32 j = (u32)((p - (w->a & ~4095ull)) >> 12); if (j >= w->np || !(g_nm_wbp[(w->p0 + j) % NM_WBP_N] & 1)) continue;   /* piece not readable at emit: no bytes */
        u64 a0 = w->a > lo ? w->a : lo, a1 = e < hi ? e : hi;
        mem_copy(ns + (a0 - lo), g_nm_wbs + w->hoff + (a0 - w->a), a1 - a0); h_memset(cv + (a0 - lo), 1, a1 - a0); any = 1; }
    c5_unlock();   /* (the drain runs on this thread: the entries read above stay live until it advances) */
    if (!any) return 0;
    const u8 *r = (const u8 *)lo; u64 rl = 0; int inr = 0; u32 ow_rk = 0;
    for (u64 wd = lo & ~3ull; wd < hi + 4; wd += 4) { u64 s0 = wd > lo ? wd : lo, s1 = wd + 4 < hi ? wd + 4 : hi; int c = 0;
        if (wd < hi) for (u64 x = s0; x < s1; x++) { u64 o = x - lo; if (cv[o] ? r[o] != ns[o] : (nw || g_w50_cpw)) { c = 1; break; } }   /* w50 CPUWINS v2: words no pending write-back covers -> RAM is their newest copy (deferred / retried pieces returned 0 above) */
        if (c && !inr) { rl = s0; inr = 1; ow_rk = cv[s0 - lo] ? 1 : 2; }
        else if (!c && inr) { u64 rh = s0 < hi ? s0 : hi; inr = 0; *ncb += rh - rl; ow_cut(rl, rh, ow_rk);   /* n480 */
            if (*ncut && ch[*ncut - 1] == rl) ch[*ncut - 1] = rh;
            else { if (*ncut >= 4096 && g_ngf_mem_wtrecl) nm_wt_flush(cl, ch, ncut);   /* w60_252 R26: split the cut work, never drop */
                if (*ncut < 4096) { cl[*ncut] = rl; ch[*ncut] = rh; (*ncut)++; } else { nm_cnt(NM_WTFULL, 1); nm_cnt(NM_WTFD, 1); return 0; } } }
        if (wd >= hi) break; }
    return 1;
}
/* w60_249: after our own write of [lo, hi) in page p (old = the bytes before it), later pending snapshots that held the old bytes of
   a word take the new bytes (our write is not a CPU write); their piece hashes follow. Under c5_lock. */
static volatile u64 g_w47_wbrn[6];   /* w47 WBRENEW: 0 calls, 1 scans skipped, 2 entries not scanned, 3 entries scanned, 4 verify: sf past the bound (must be 0), 5 verify: entries the bound skips */
static void nm_wbs_renew_t(u32 t0, u64 p, u64 lo, u64 hi, const u8 *old) {   /* w60_256: from FIFO index t0 (the drain: the entries after the one it writes) */
    if (!g_nm_wbs) return;
    u32 tend = g_nm_wbh;
    if (g_w47_wbr) { g_w47_wbrn[0]++; u32 b = !g_w47_sfany || (int)(g_w47_sfhi - t0) < 0 ? t0 : (int)(g_w47_sfhi + 1 - g_nm_wbh) < 0 ? g_w47_sfhi + 1 : g_nm_wbh;   /* first index the bound excludes */
        if (g_w47_wbrv) { for (u32 t = b; t != g_nm_wbh; t++) { const NmWb *w = &g_nm_wb[t % NM_WB_N]; if (w->sf && !w->pad) g_w47_wbrn[4]++; } g_w47_wbrn[5] += g_nm_wbh - b; }
        else { if (b == t0) g_w47_wbrn[1]++; g_w47_wbrn[2] += g_nm_wbh - b; g_w47_wbrn[3] += b - t0; tend = b; } }
    for (u32 t = t0; t != tend; t++) { NmWb *w = &g_nm_wb[t % NM_WB_N]; if (w->pad || !w->sf) continue;
        u64 e = w->a + w->n; if (w->a >= hi || e <= lo) continue;
        u32 j = (u32)((p - (w->a & ~4095ull)) >> 12); if (j >= w->np) continue; u32 ix = (w->p0 + j) % NM_WBP_N; if (!(g_nm_wbp[ix] & 1)) continue;   /* (0: none; NM_WBP_E6: E6's) */
        u64 l2 = w->a > p ? w->a : p, h2 = e < p + 4096 ? e : p + 4096, a0 = l2 > lo ? l2 : lo, a1 = h2 < hi ? h2 : hi; u8 *s2 = g_nm_wbs + w->hoff + (l2 - w->a); int chg = 0;
        for (u64 wd = a0 & ~3ull; wd < a1; wd += 4) { u64 s0 = wd > a0 ? wd : a0, s1 = wd + 4 < a1 ? wd + 4 : a1; int eq = 1, df = 0;
            for (u64 x = s0; x < s1; x++) { if (s2[x - l2] != old[x - lo]) eq = 0; if (old[x - lo] != *(const u8 *)x) df = 1; }
            if (eq && df) { for (u64 x = s0; x < s1; x++) s2[x - l2] = *(const u8 *)x; chg = 1; } }
        if (chg) g_nm_wbp[ix] = c5_hash(s2, h2 - l2) | 1; }
}
static void nm_wbs_renew(u64 p, u64 lo, u64 hi, const u8 *old) { nm_wbs_renew_t(g_nm_wbt + 1, p, lo, hi, old); }
static int nm_wbs_inp(u64 x, const u64 *pl, const u64 *ph, u32 n) { for (u32 i = 0; i < n; i++) if (x >= pl[i] && x < ph[i]) return 1; return 0; }
/* w60_249: the drain's write of one piece with its snapshot: per 4-byte word, a word equal to its snapshot (mrg: else every word)
   takes the GPU's bytes (only measured parts with wext); a word the CPU changed keeps the CPU's. Returns bytes written; *kept = 1
   if a CPU word was kept. */
static u64 nm_wbs_write(u8 *dst, const u8 *src, const u8 *sn, u64 lo, u64 nb, int mrg, int ptf, const u64 *pl, const u64 *ph, u32 pn, int *kept) {
    u64 wb = 0; *kept = 0;
    for (u64 wd = lo & ~3ull; wd < lo + nb; wd += 4) { u64 s0 = (wd > lo ? wd : lo) - lo, s1 = (wd + 4 < lo + nb ? wd + 4 : lo + nb) - lo;
        if (mrg) { int c = 0; for (u64 o = s0; o < s1; o++) if (dst[o] != sn[o]) { c = 1; break; } if (c) { *kept = 1; continue; } }
        for (u64 o = s0; o < s1; o++) if (dst[o] != src[o] && (!ptf || nm_wbs_inp(lo + o, pl, ph, pn))) { dst[o] = src[o]; wb++; } }
    return wb;
}
/* w60_251 A13 (--ngf-mem-wbage, dev, off; needs --ngf-p1cr): write-back order and pacing for the 64 MB host ring. No ring, kept
   region or budget change; same pieces, same bytes per copy, same snapshot / word-merge rules; no PS4 state, nothing from E6.
   Evidence (w45 a / s257 / wbs traces, w36 NOTES w60_251): the ring is FIFO and frees a frame's copies only after that frame
   completed, so it carries lag + 1 frames of copies (~21.8 MB / frame at lag 2). w60_250 filled it in address order: (1) one pass
   took the whole ring and the next two emitted nothing (lumps); (2) what did not fit was deferred and merged back into address
   order, so ranges above the working set (a load burst, a large binding written once) lost to the working set's re-written ranges
   every pass; their spans kept deferred / in-flight copies, could not be released, the kept region filled -> records dropped.
   With the option, the merged ranges of a pass go out in this order:
     T1 stable: ranges holding deferred bytes this frame did not write again, oldest not-superseded bytes first (one copy makes
        the span clean and releasable);
     T2 cold: new ranges whose spans have no earlier copy pending or deferred (first / rare writes);
     T3 hot: ranges re-written while an earlier copy is still pending or deferred - their spans stay in use, and a deferred piece
        merges with the next re-write, so superseded versions are not copied. Longest-deferred first (bounded latency, wbs WBLAG).
   Each deferred piece carries two tags (g_nm_wbdt_): the pass that first deferred it (never reset; T3 order) and the pass of its
   oldest bytes not superseded since (reset when a new copy of the frame covers it; T1 order).
   While pieces are deferred (congestion), one pass takes at most 1 / g_nm_wbpace of the ring (pacing: every pass gets ring space,
   no lumps). Pressure release (nm_span_gc_m pr) may also free spans of the last executed frame once its fence-backed marker
   completed (they were kept one more frame before). */
static u64 g_nm_wbdt_[NM_WBD_N];   /* w60_251 (wbage): ages of a deferred piece: (tag of the pass that first deferred it << 32) | tag of its oldest bytes not superseded since */
enum { NM_WBAGE_MAX = 8 }; static u32 g_nm_wbpace = 3;
static u32 nm_age_find(const u64 *rl, const u64 *rh, u32 m, u64 x) {   /* the merged range [rl, rh) holding x (sorted, disjoint); ~0u none */
    u32 lo = 0, hi = m; while (lo < hi) { u32 md = (lo + hi) / 2; if (rh[md] <= x) lo = md + 1; else hi = md; } return lo < m && rl[lo] <= x ? lo : ~0u; }
static void nm_wb_age(u64 *rl, u64 *rh, u32 *rdt, u32 *re, u32 m, const u64 *dl, const u64 *dh, const u64 *dt, u32 nd, u64 *nwl, u64 *nwh, u32 nnw, u32 tag) {   /* under c5_lock */
    static u64 ol[16384], oh[16384]; static u32 ot[16384], oe[16384]; static u8 pf[16384], hn[16384]; u32 k = 0, nt0 = 0, nt1 = 0, nt2 = 0;
    for (u32 r = 0; r < m; r++) { rdt[r] = 0; re[r] = 0; hn[r] = 0; }   /* rdt: oldest first-deferral tag (never reset: bounded latency); re: the same over pieces not superseded */
    for (u32 i = 0; i < nnw; i++) { u32 r = nm_age_find(rl, rh, m, nwl[i]); if (r != ~0u) hn[r] = 1; }
    nm_pair_sort(nwl, nwh, nnw);   /* the frame's new ranges, merged: an old piece wholly inside one is superseded (its age ends) */
    { u32 q = 0; for (u32 i = 0; i < nnw; i++) { if (q && nwl[i] <= nwh[q - 1]) { if (nwh[i] > nwh[q - 1]) nwh[q - 1] = nwh[i]; } else { nwl[q] = nwl[i]; nwh[q] = nwh[i]; q++; } } nnw = q; }
    for (u32 i = 0; i < nd; i++) { u32 r = nm_age_find(rl, rh, m, dl[i]), d1 = (u32)(dt[i] >> 32), d2 = (u32)dt[i]; if (r == ~0u || !d1) continue;
        if (!rdt[r] || (int)(d1 - rdt[r]) < 0) rdt[r] = d1;
        u32 c = nm_age_find(nwl, nwh, nnw, dl[i]); if (c != ~0u && nwh[c] >= dh[i]) continue;   /* superseded by this frame's copy */
        if (d2 && (!re[r] || (int)(d2 - re[r]) < 0)) re[r] = d2; }
    for (u32 r = 0; r < m; r++) {
        if (re[r] && !hn[r]) { pf[r] = 1; nt2++; continue; }   /* T1: stable deferred bytes, oldest first */
        int hot = !hn[r]; for (u64 si = rl[r] >> NM_SH; si <= (rh[r] - 1) >> NM_SH && !hot; si++) { int q = nm_slot(si, 0); if (q >= 0 && (g_nm_spq[q] || (g_nm_sfl[q] & NM_SF_DEF))) hot = 1; }
        pf[r] = hot ? 3 : 2; nt1 += !hot; if (hot && rdt[r] && (int)(tag - rdt[r]) >= NM_WBAGE_MAX) nt0++; }   /* T2 cold (no earlier copy pending in its spans) / T3 hot (re-written while pending; a superseded retry) */
    nm_cnt(NM_WBAGEOLD, nt0); nm_cnt(NM_WBAGE, nt1); nm_cnt(NM_WBAGE2, nt2);
    for (u32 a = NM_WBAGE_MAX + 1; a-- > 0; ) for (u32 r = 0; r < m; r++) if (pf[r] == 1 && (tag - re[r] < NM_WBAGE_MAX ? tag - re[r] : NM_WBAGE_MAX) == a) { ol[k] = rl[r]; oh[k] = rh[r]; ot[k] = rdt[r]; oe[k] = re[r]; k++; }   /* T1 oldest first */
    for (u32 r = 0; r < m; r++) if (pf[r] == 2) { ol[k] = rl[r]; oh[k] = rh[r]; ot[k] = rdt[r]; oe[k] = re[r]; k++; }
    for (u32 a = NM_WBAGE_MAX + 1; a-- > 0; ) for (u32 r = 0; r < m; r++) if (pf[r] == 3 && (!rdt[r] ? 0 : tag - rdt[r] < NM_WBAGE_MAX ? tag - rdt[r] : NM_WBAGE_MAX) == a) { ol[k] = rl[r]; oh[k] = rh[r]; ot[k] = rdt[r]; oe[k] = re[r]; k++; }   /* T3: longest-deferred first (bounded latency) */
    for (u32 r = 0; r < m; r++) { rl[r] = ol[r]; rh[r] = oh[r]; rdt[r] = ot[r]; re[r] = oe[r]; }
}
/* ---------------------------------------------------------------- w50 RMIR (--ngf-mem-rmir [MB], dev, OFF; user approval 15 Dec 08:21)
   NGF-native read mirror: a read-only storage binding (span-table binding number) is NOT copied at the draw call; at submission it is
   served from the kept-region SPANS (the same 64 KB spans, span tables and fence rules GPU-written memory uses). A span page (4 KB)
   that holds the game's bytes is VALID and is not uploaded again; at each submission, before any binding is resolved, the pages the
   CPU wrote since the last check (write-tracking client 2, the one service's resetting query) lose VALID, so the next binding that
   reads them uploads them then: the GPU sees the memory as it is at the submit (PS4 order: the GPU reads after the submit).
   - GPU-written memory: a binding that overlaps a GPU-written interval takes the existing span path (complement upload); a page
     that touches a GPU-written interval is never VALID (its RAM part is uploaded for each use, as before).
   - A span that moved / was reused / was not checked at the last submission loses all VALID pages (rmk / rmo / rmc stamps).
   - Budget: mirrored spans at most the option's MB (default: a quarter of the kept region) - lives INSIDE the kept region, no
     extra VRAM; over budget -> the old record-time copy. Not served at submission (no room) -> the record is dropped (counted).
   Native allocation descriptors + Windows write watch only; no PS4 memory model, no PM4, nothing from E6. */
static u32 g_w50_rmq; static u64 g_w50_rmcap, g_w50_rmmb;   /* (g_w50_rm: tentative definition in ngf_own.c, n485) */
static u16 g_w50_rmv[NM_MAP_MAX]; static u64 g_w50_rmk[NM_MAP_MAX], g_w50_rmo[NM_MAP_MAX]; static u32 g_w50_rmc[NM_MAP_MAX]; static u32 g_w50_rmser = 1; static volatile u32 g_w50_rmnsp;
static volatile u64 g_w50_rmn[16];   /* [0] bindings marked at the draw call, [1] over budget (copied), [2] served at submit, [3] not served (dropped), [4] page hits, [5] pages uploaded, [6] partial uploads, [7] bytes uploaded,
                                        [8] checks, [9] spans checked, [10] pages invalidated, [11] spans dropped (stale), [12] check us, [13] not watchable, [14] upload writes */
static u64 g_w50_rmvk[65536]; static u32 g_w50_rmvf[65536]; static volatile u64 g_w50_rmvn;
static u64 g_w50_rmbn;   /* v4 barriers */
typedef struct { u64 off, src, n; } W50RmU; static W50RmU g_w50_rmu[16384]; static u32 g_w50_rmun;
static u32 g_w7_rvs; static volatile u64 g_w7_rvsn;   /* audit w7 VOLSUB (--ngf-mem-rmir-volsub, dev, OFF): volatile spans stay on the submit-time mirror path; bindings so served */
/* n284 RMIR ISOLATION (dev, OFF unless given): --ngf-mem-rmir-cat MASK - which bindings RMIR serves (the rest take the draw-call copy, as with
   RMIR off): bits 0-2 graphics-stage bindings <= 4 KB / 4-64 KB / > 64 KB, bits 3-5 compute-stage bindings <= 4 KB / 4-64 KB / > 64 KB (n285).
   Default 63 = all (n283). --ngf-mem-rmir-novalid: no page stays VALID between uses (every served page uploaded at each submission). Counters [0..5]
   = served by category: gfx small/mid/large, cs small/mid/large; [6] refused by the mask. */
static u32 g_n284_rmcat = 63, g_n284_rmnv; static volatile u64 g_n284_rmcn[8];
#include "ngf_vmap.c"   /* n356: the resource-version map (shadow mode) */
static int ow_vm_wn(u64 a) { int r = -1; if (!g_vm_h || g_vm_off) return r; vm_lock(); { VmBlk *b = vm_blk(a >> 16, 0); if (b) r = (int)b->wn[(a >> 12) & 15]; } vm_unlock(); return r; }   /* n480 */
static int w50_rm_want0(u64 base, u64 bytes, int cs) {   /* record time (any thread): mirror this read? (n250: cs = a compute-stage binding) */
    if (OW_CAP()) { if (bytes > C5_BUF_CAP || (base & 3)) return 0;
        if (OW_ORA() && ow_ce(base, bytes)) { __atomic_add_fetch(&g_ow_or[16], 1, __ATOMIC_RELAXED); if (OW_PD()) return 0; }   /* n488 0x8d7: a constant-engine dump destination is per-draw memory - the copy at its draw call is the only right one */
        __atomic_add_fetch(&g_ow_cc[0], 1, __ATOMIC_RELAXED); return 1; }   /* n482 OWNER CAPTURE: every class, RMIR on or off */
    if (!g_w50_rm || bytes > C5_BUF_CAP || (base & 3)) return 0;
    { u32 sz_ = bytes <= 4096 ? 0 : bytes <= 65536 ? 1 : 2;
      /* n358 (experiment, 24 Dec; resource-version map finding of n357): on the lodge every draw-call copy above 4 KB that is written
         after its record and before the submit is a COMPUTE-stage binding (53,248 bytes x2,262, 6,720 x1,952, 32,892 x39, 35,840 x16
         per run). The category mask refuses compute bindings of 4-64 KB before the n351 rule can see them. Compute bindings of
         16 KB or more now pass the mask and are read at submission (smaller ones keep the mask's decision). */
      if (!(g_n284_rmcat & (1u << ((cs ? 3 : 0) + sz_))) && !(cs && bytes >= (g_ngf_c5_probeps == 0x87f ? 16384u : 4096u))) {   /* n371: compute inputs from 4 KB read at submission (RECON: per-frame ring memory; 6,720-byte wind buffer) */ __atomic_add_fetch(&g_n284_rmcn[6], 1, __ATOMIC_RELAXED); return 0; }
      __atomic_add_fetch(&g_n284_rmcn[(cs ? 3 : 0) + sz_], 1, __ATOMIC_RELAXED); }
    if (!g_w50_rmcap) { u64 kr = C5_PERMR, c = g_w50_rmmb ? g_w50_rmmb << 20 : kr / 4; if (c > kr / 2) c = kr / 2; g_w50_rmcap = c; }   /* inside the kept region (sized by the VRAM tier): no extra VRAM */
    if ((u64)__atomic_load_n(&g_w50_rmnsp, __ATOMIC_RELAXED) * NM_SPAN >= g_w50_rmcap) { __atomic_add_fetch(&g_w50_rmn[1], 1, __ATOMIC_RELAXED); return 0; }
    if (g_w50_dgxa) { u64 key_ = base | ((bytes & 0xFFFFFFull) << 40), h_ = ((base >> 4) ^ bytes * 0x9E37u) & 65535; if (__atomic_load_n(&g_w50_dgxa[h_], __ATOMIC_RELAXED) == key_) { __atomic_add_fetch(&g_w50_dgn[cs ? 3 : 2], 1, __ATOMIC_RELAXED); if (!(cs && g_w50_dggfx)) return 0; } }   /* n251 exact: only this (address, size) takes the draw-call copy */
    else if (g_w50_dgk) { for (u64 si = base >> NM_SH; si <= (base + bytes - 1) >> NM_SH; si++) if (__atomic_load_n(&g_w50_dgk[si & 65535], __ATOMIC_RELAXED) == si + 1) { __atomic_add_fetch(&g_w50_dgn[cs ? 3 : 2], 1, __ATOMIC_RELAXED); if (cs && g_w50_dggfx) break; return 0; } }   /* n250: learned-span hits counted per stage; --ngf-mem-rmir-dgen-gfx keeps compute bindings on the submission read */   /* n248 RMIR-DGEN: learned span -> the draw-call copy (the bytes the game holds at this draw call) */
    { u64 si = base >> NM_SH; u32 h = (u32)(si & 65535); if (__atomic_load_n(&g_w50_rmvk[h], __ATOMIC_RELAXED) == si + 1 && (u32)g_c5_ep - __atomic_load_n(&g_w50_rmvf[h], __ATOMIC_RELAXED) < 120u) {
        /* n351 (experiment, 24 Dec; dark frame after camera cuts D12, n349 finding): a binding of 16 KB or more on a volatile span is not a
           per-draw scratch constant block. n349 listed 6,070 draw-call copies whose game bytes changed between the draw call and the
           submit in one lodge run; 5,996 of them were buffers of 32,892 / 35,840 / 53,248 bytes, in bursts right after camera cuts: the
           game completes them after recording the draw and before its submit, and the console GPU reads them after the submit. Copying
           them again at the submit (--ngf-c5-recopy-vb 16384:262144) removed the dark frame in 3 of 3 lodge runs (accepted: 3 of 3 have
           it). Here they are read at submission through the mirror instead (only written pages are uploaded). Smaller volatile
           bindings keep the draw-call copy. */
        if (g_w7_rvs || bytes >= 16384) { __atomic_add_fetch(&g_w7_rvsn, 1, __ATOMIC_RELAXED); return 1; }   /* audit w7 VOLSUB: a span the CPU rewrites every few uses is exactly the data the game may still be writing after the
           draw call - it is read at submission (each written page uploaded again, the same bytes a draw-call copy would move) instead of being copied at the draw call */
        __atomic_add_fetch(&g_w50_rmvn, 1, __ATOMIC_RELAXED); return 0; } }   /* volatile span (rewritten every few uses): the draw-call copy for 120 flips */
    return 1;
}
/* n356: the existing decision, reported to the resource-version map (shadow mode; the decision itself is unchanged) */
/* REGRESSION GUARD RM2: pages marked valid though never uploaded. Cause: valid bits set before a call that failed. Fixed: n228. Check lodge_cut before changing this (guards.py). */
static int w50_rm_want(u64 base, u64 bytes, int cs) { int r = w50_rm_want0(base, bytes, cs); vmap_note(base, bytes, cs, r); return r; }
static u8 g_w50_rmh[NM_MAP_MAX]; static u32 g_w50_rmvy; static u32 *g_w50_rmph; static u64 g_w50_rmva[32]; static volatile u64 g_w50_rmvyn[3];   /* w50 RMIR VERIFY (--ngf-mem-rmir-verify, dev): VALID pages hashed against RAM at use: [0] checked, [1] MISMATCH (a CPU write the tracking missed), [2] hash bytes */   /* w50 RMIR v2: per span the last 8 checks (bit = CPU wrote a VALID page); volatile spans (direct-mapped by span index: key + 1, flip) */
static void *g_w50_rmpg[4096 + 64];
static u32 g_w50_rmpb; static u64 g_w50_rmpbn;   /* n218 RMIRPB (g_w50_rmnew: ngf_submit.c) */
static u32 g_w50_rmb, g_w50_rmlf; static u32 g_w50_rmbq[NM_MAP_MAX]; static u8 g_w50_rmbh[NM_MAP_MAX]; static volatile u64 g_w50_rbn[8];   /* n205 RMIRB (--ngf-mem-rmir-batch G, dev, OFF): one coalesced client-2 query per submission over the VALID spans (runs joined across gaps <= G spans); [0] batches [1] runs [2] spans [3] spans walked [4] pages [5] uses served [6] LOST invalidations seen (page written, span already checked this submission) [7] of them applied (--ngf-mem-rmir-lostfix or batch) */
static u32 g_w50_rmsf; static volatile u64 g_w50_rmsfn;   /* n224 SPANFAST (--ngf-mem-rmir-spanfast, dev, OFF): spans served whole */
static volatile u64 g_w50_rmvbk;   /* n228 RMVALID: VALID bits taken back on a failed call */
/* REGRESSION GUARD RM1: UI missing for single frames. Cause: no barrier before mirror uploads. Fixed: RMIR v4. Check menu_hill before changing this (guards.py). */
/* REGRESSION GUARD RM2: pages marked valid though never uploaded. Cause: valid bits set before a call that failed. Fixed: n228. Check lodge_cut before changing this (guards.py). */
static int w50_rm_pages(u64 a, u64 e, u64 s0, const u64 *so) {   /* under c5_lock (submit thread): VALID test per page, uploads queued; 0 = too many */
    g_w50_rmun = 0;
    u64 s1 = (e - 1) >> NM_SH;
    {   /* v2: one write-tracking query for the binding's spans, at most once per span per submission (client 2 keeps every write since its last query of a page) */
        int need = 0;
        for (u64 si = s0; si <= s1; si++) { int m = nm_slot(si, 0); if (m < 0) return 0;
            if (g_w50_rmk[m] != si + 1 || g_w50_rmo[m] != g_nm_so[m]) { if (g_w50_rmk[m] != si + 1) __atomic_add_fetch(&g_w50_rmnsp, 1, __ATOMIC_RELAXED); if (g_w50_rmv[m]) g_w50_rmn[11]++; g_w50_rmv[m] = 0; g_w50_rmh[m] = 0; g_w50_rmk[m] = si + 1; g_w50_rmo[m] = g_nm_so[m]; g_w50_rmc[m] = 0; g_w50_rmbq[m] = 0; g_w50_rmbh[m] = 0; }
            if (g_w50_rmc[m] != g_w50_rmser && g_w50_rmbq[m] == g_w50_rmser) {   /* n205 RMIRB: this submission's batch already queried the span (VALID at the batch) */
                g_w50_rmc[m] = g_w50_rmser; u8 hit = g_w50_rmbh[m]; g_w50_rmbh[m] = 0; g_w50_rbn[5]++;
                g_w50_rmh[m] = (u8)((g_w50_rmh[m] << 1) | hit);
                if (__builtin_popcount(g_w50_rmh[m] & 0x0F) >= 3) { u32 h = (u32)(si & 65535); g_w50_rmvk[h] = si + 1; g_w50_rmvf[h] = (u32)g_c5_ep; g_w50_rmh[m] = 0; g_w50_rmn[12]++; } }
            if (g_w50_rmc[m] != g_w50_rmser) { if (g_w50_rmv[m]) need = 1; else g_w50_rmc[m] = g_w50_rmser; } }
        if (need) { u64 nsp = s1 - s0 + 1; i64 r = nsp * 16 <= 4096 ? wts_dirty(2, (void *)(s0 << NM_SH), nsp << NM_SH, g_w50_rmpg, 4096) : -1; g_w50_rmn[9]++;
            for (u64 si = s0; si <= s1; si++) { int m = nm_slot(si, 0);
                if (g_w50_rmc[m] == g_w50_rmser) { if (r > 0) for (i64 k = 0; k < r; k++) { u64 pp = (u64)g_w50_rmpg[k]; if ((pp >> NM_SH) != si) continue; u16 bit = (u16)(1u << ((pp >> 12) & 15));   /* n205: pages of a span already checked in this submission (written since) */
                        if (g_w50_rmv[m] & bit) { g_w50_rbn[6]++; if (g_w50_rmlf) { g_w50_rmv[m] &= (u16)~bit; g_w50_rbn[7]++; } } }
                    continue; }
                g_w50_rmc[m] = g_w50_rmser; u8 hit = 0;
                if (r < 0) { if (g_w50_rmv[m]) { g_w50_rmv[m] = 0; hit = 1; } g_w50_rmn[13]++; }
                else for (i64 k = 0; k < r; k++) { u64 pp = (u64)g_w50_rmpg[k]; if ((pp >> NM_SH) != si) continue; u16 bit = (u16)(1u << ((pp >> 12) & 15)); if (g_w50_rmv[m] & bit) { g_w50_rmv[m] &= (u16)~bit; g_w50_rmn[10]++; hit = 1; } }
                g_w50_rmh[m] = (u8)((g_w50_rmh[m] << 1) | hit);
                if (__builtin_popcount(g_w50_rmh[m] & 0x0F) >= 3) { u32 h = (u32)(si & 65535); g_w50_rmvk[h] = si + 1; g_w50_rmvf[h] = (u32)g_c5_ep; g_w50_rmh[m] = 0; g_w50_rmn[12]++; } } } }   /* rewritten at 3 of the last 4 uses: volatile (copied at the draw call again for a while) */
    static int set_m_[4096]; static u16 set_b_[4096]; u32 nset_ = 0;   /* n228 RMVALID: bits set by THIS call (taken back if the call fails: the record is dropped, its queued uploads discarded) */
    u64 msi_ = ~0ull; int mm_ = -1;   /* n224 SPANFAST: the span's slot looked up once per span, not per page */
    for (u64 p = a & ~4095ull; p < e; p += 4096) {
        u64 si = p >> NM_SH; int m;
        if (g_w50_rmsf && !g_n284_rmnv) { if (si != msi_) { msi_ = si; mm_ = nm_slot(si, 0); if (mm_ < 0) goto rm_fail;
                if (!g_w50_rmvy) {   /* every page of the binding in this span VALID -> the same outcome as the page loop (no upload), counted alike */
                    u64 se_ = (si + 1) << NM_SH, pe_ = e < se_ ? e : se_; u32 pf_ = (u32)((p >> 12) & 15), pl_ = (u32)(((pe_ - 1) >> 12) & 15);
                    u16 mk_ = (u16)(((1u << (pl_ + 1)) - 1) & ~((1u << pf_) - 1));
                    if ((g_w50_rmv[mm_] & mk_) == mk_) { g_w50_rmn[4] += (u64)__builtin_popcount(mk_); g_w50_rmsfn++; p = ((pe_ + 4095) & ~4095ull) - 4096; continue; } } }
            m = mm_; }
        else { m = nm_slot(si, 0); if (m < 0) goto rm_fail; }
        u16 bit = (u16)(1u << ((p >> 12) & 15));
        u32 pix = (u32)m * 16 + (u32)((p >> 12) & 15);
        if ((g_w50_rmv[m] & bit) && g_w50_rmvy && g_w50_rmph && nsh_rd_ok(p, 4096)) { g_w50_rmvyn[0]++; g_w50_rmvyn[2] += 4096;
            if ((u32)(c5_hash((const u8 *)p, 4096) | 1) != g_w50_rmph[pix]) { u64 k = g_w50_rmvyn[1]++; if (k < 32) g_w50_rmva[k] = p; g_w50_rmv[m] &= (u16)~bit; } }   /* stale: upload again */
        if (g_n284_rmnv) g_w50_rmv[m] &= (u16)~bit;   /* n284 --ngf-mem-rmir-novalid: never reuse a page */
        if (g_w50_rmv[m] & bit) { g_w50_rmn[4]++; continue; }
        u32 f = nm_iv_first(p); int gw = f < g_nm_niv && g_nm_ivl[f] < p + 4096;
        int full = !gw && nsh_rd_ok(p, 4096);
        u64 lo = full ? p : (p > a ? p : a), hi = full ? p + 4096 : (p + 4096 < e ? p + 4096 : e);
        if (full) { if (!(g_w50_rmv[m] & bit) && nset_ < 4096) { set_m_[nset_] = m; set_b_[nset_++] = bit; } else if (!(g_w50_rmv[m] & bit)) goto rm_fail; g_w50_rmv[m] |= bit; g_w50_rmn[5]++; if (g_w50_rmvy && g_w50_rmph) g_w50_rmph[pix] = (u32)(c5_hash((const u8 *)p, 4096) | 1); } else g_w50_rmn[6]++;
        u64 off = so[si - s0] + (lo & (NM_SPAN - 1));
        if (g_w50_rmun && g_w50_rmu[g_w50_rmun - 1].src + g_w50_rmu[g_w50_rmun - 1].n == lo && g_w50_rmu[g_w50_rmun - 1].off + g_w50_rmu[g_w50_rmun - 1].n == off) g_w50_rmu[g_w50_rmun - 1].n += hi - lo;
        else { if (g_w50_rmun >= 16384) goto rm_fail; g_w50_rmu[g_w50_rmun].off = off; g_w50_rmu[g_w50_rmun].src = lo; g_w50_rmu[g_w50_rmun].n = hi - lo; g_w50_rmun++; }
        g_w50_rmn[7] += hi - lo; }
    return 1;
rm_fail:
    for (u32 q_ = 0; q_ < nset_; q_++) g_w50_rmv[set_m_[q_]] &= (u16)~set_b_[q_];   /* n228 RMVALID: no page stays VALID whose upload never happened */
    g_w50_rmvbk += nset_;
    return 0;
}
static void w50_rm_emit(void) {   /* outside c5_lock: the queued page uploads (RAM -> span), in IR order before the record */
    static u32 bar_ser;   /* v4: ONE full barrier per submission before its first mirror upload - a span page may still be read by the previous
                             submission's draws on the GPU (write-after-read across submissions; the scoped barriers track one command buffer) */
    if (g_w50_rmun && bar_ser != g_w50_rmser) { bar_ser = g_w50_rmser; nr_room_wait(64); UdrBarrier b_ = {UDR_BARRIER_ALL, 0}; nr_emit(UDR_OP_BARRIER, &b_, sizeof b_, 0, 0); g_w50_rmbn++; }
    for (u32 i = 0; i < g_w50_rmun; i++) { const W50RmU *u = &g_w50_rmu[i];
        for (u64 d = 0; d < u->n; ) { u64 n = u->n - d > (4u << 20) ? (4u << 20) : u->n - d;
            nr_room_wait(n + 64);
            UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = u->off + d; bw.bytes = n;
            bw.pad = nm_gsh_up(bw.offset, (const u8 *)(u->src + d), n, n);   /* w50 GDSHADOW (0 when off) */
            __atomic_add_fetch(&g_w50_bws[5], n, __ATOMIC_RELAXED); nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, (const void *)(u->src + d), n);
            nm_cnt(NM_UPB, n); nm_cnt(NM_UPN, 1); g_w50_rmn[14]++; d += n; } }
    g_w50_rmun = 0;
}
static u64 g_w50_rmbk[NM_MAP_MAX];
static void w50_rm_batch(void) {   /* n205 RMIRB, under c5_lock at the submission start: the client-2 query of every VALID span, coalesced into runs */
    u32 n = 0; g_w50_rbn[0]++;
    for (u32 m = 0; m < NM_MAP_N; m++) if (g_w50_rmv[m] && g_w50_rmk[m] && g_w50_rmk[m] == g_nm_sk[m] && g_w50_rmo[m] == g_nm_so[m]) g_w50_rmbk[n++] = ((g_w50_rmk[m] - 1) << 15) | m;
    if (!n) return;
    nm_u64sort(g_w50_rmbk, n); g_w50_rbn[2] += n;
    for (u32 i = 0; i < n; ) { u64 a = g_w50_rmbk[i] >> 15, b = a; u32 j = i + 1;
        while (j < n && (g_w50_rmbk[j] >> 15) - b <= (u64)g_w50_rmb) { b = g_w50_rmbk[j] >> 15; j++; }
        g_w50_rbn[1]++; g_w50_rbn[3] += b - a + 1;
        i64 r; int bad = 0;
        do { r = wts_dirty(2, (void *)(a << NM_SH), (b - a + 1) << NM_SH, g_w50_rmpg, 4096); if (r < 0) { bad = 1; break; } g_w50_rbn[4] += (u64)r;
            for (i64 k = 0; k < r; k++) { u64 pp = (u64)g_w50_rmpg[k], si = pp >> NM_SH; int m = nm_slot(si, 0); if (m < 0 || g_w50_rmk[m] != si + 1) continue;
                u16 bit = (u16)(1u << ((pp >> 12) & 15)); if (g_w50_rmv[m] & bit) { g_w50_rmv[m] &= (u16)~bit; g_w50_rmn[10]++; g_w50_rmbh[m] = 1; if (g_w50_rmc[m] == g_w50_rmser) { g_w50_rbn[6]++; g_w50_rbn[7]++; } } } } while (r == 4096);
        for (u32 q = i; q < j; q++) { u32 m = (u32)(g_w50_rmbk[q] & 32767); if (bad) { if (g_w50_rmv[m]) { g_w50_rmv[m] = 0; g_w50_rmbh[m] = 1; } g_w50_rmn[13]++; } g_w50_rmbq[m] = g_w50_rmser; }
        i = j; }
}
static void w50_rm_check(void) {   /* nm_submit, before any binding is resolved: a new submission (each span is queried at its first use in it) */
    if (!g_w50_rm || !g_wts_on) return;
    static int sub; static u32 ov0; if (!sub) { sub = 1; wts_clear(2); ov0 = g_wts_ovf[2]; }   /* client 2 subscribes */
    c5_lock();
    if (g_wts_ovf[2] != ov0) { ov0 = g_wts_ovf[2]; h_memset(g_w50_rmv, 0, sizeof g_w50_rmv); g_w50_rmn[11]++; }   /* the service lost marks of client 2: nothing is VALID */
    if (!g_w50_rmpb || __atomic_exchange_n(&g_w50_rmnew, 0, __ATOMIC_ACQ_REL)) { g_w50_rmser++; if (!g_w50_rmser) g_w50_rmser = 1; } else g_w50_rmpbn++;   /* n218 RMIRPB (--ngf-mem-rmir-perbatch, dev, OFF): one query per span per execution batch (game submit call / PROGEXEC partial), not per submitted chunk */
    if (g_w50_rmb) w50_rm_batch();   /* n205 RMIRB (dev, OFF) */
    { static u64 rep = ~0ull; if (g_c5_ep != rep) { rep = g_c5_ep; u32 c = 0; for (u32 m = 0; m < NM_MAP_N; m++) if (g_w50_rmk[m] && g_w50_rmk[m] == g_nm_sk[m]) c++; else g_w50_rmk[m] = 0; __atomic_store_n(&g_w50_rmnsp, c, __ATOMIC_RELAXED); } }   /* mirrored spans still held (once per flip) */
    c5_unlock(); g_w50_rmn[8]++;
}
static void w50_rm_unmap(const u64 *vl, u32 n, int all) {   /* under c5_lock; vl = (va, len) pairs */
    for (u32 m = 0; m < NM_MAP_N; m++) { if (!g_w50_rmv[m]) continue; u64 lo = (g_w50_rmk[m] - 1) << NM_SH, hi = lo + NM_SPAN; int hit = all;
        for (u32 i = 0; i < n && !hit; i++) if (vl[2 * i] < hi && lo < vl[2 * i] + vl[2 * i + 1]) hit = 1;
        if (hit) { g_w50_rmv[m] = 0; g_w50_rmn[15]++; } }
}
#include "ngf_r3.c"   /* n486 R3, n492: the independent page store and its GPU-side check */
static void w50_rm_report(void) {
    r3_report();
    if (g_n284_rmcat != 63 || g_n284_rmnv) { say("  n284 RMIR ISOLATION: categories "); say_dec(g_n284_rmcat); say(g_n284_rmnv ? ", NOVALID (no page reuse)" : ""); say(" | marked gfx <=4K / 4-64K / >64K "); say_dec((i64)g_n284_rmcn[0]); say(" / "); say_dec((i64)g_n284_rmcn[1]); say(" / "); say_dec((i64)g_n284_rmcn[2]);
      say(", cs "); say_dec((i64)g_n284_rmcn[3]); say(" / "); say_dec((i64)g_n284_rmcn[4]); say(" / "); say_dec((i64)g_n284_rmcn[5]); say(", refused by the mask (draw-call copy) "); say_dec((i64)g_n284_rmcn[6]); say("\n"); }
    else { say("  n284 RMIR categories marked: gfx "); say_dec((i64)g_n284_rmcn[0]); say(" / "); say_dec((i64)g_n284_rmcn[1]); say(" / "); say_dec((i64)g_n284_rmcn[2]); say(", cs "); say_dec((i64)g_n284_rmcn[3]); say(" / "); say_dec((i64)g_n284_rmcn[4]); say(" / "); say_dec((i64)g_n284_rmcn[5]); say("\n"); }
    if (!g_w50_rm) return;
    if (g_w50_rmpb) { say("  n218 RMIRPB: chunk checks without a new query serial "); say_dec((i64)g_w50_rmpbn); say("\n"); }
    say("  n205 RMIRB / lost invalidations: batch "); say(g_w50_rmb ? "ON gap " : "off"); if (g_w50_rmb) say_dec((i64)g_w50_rmb); say(", batches "); say_dec((i64)g_w50_rbn[0]); say(", runs "); say_dec((i64)g_w50_rbn[1]); say(", spans "); say_dec((i64)g_w50_rbn[2]);
    say(", spans walked "); say_dec((i64)g_w50_rbn[3]); say(", pages "); say_dec((i64)g_w50_rbn[4]); say(", uses served "); say_dec((i64)g_w50_rbn[5]); say("; LOST invalidations (VALID page written, span already checked this submission) "); say_dec((i64)g_w50_rbn[6]); say(", applied "); say_dec((i64)g_w50_rbn[7]); say(g_w50_rmlf ? " (lostfix ON)\n" : "\n");
    say("  n228 RMVALID: VALID bits taken back on failed calls "); say_dec((i64)g_w50_rmvbk); say("\n");
    say("  w50 RMIR (--ngf-mem-rmir, dev): budget "); say_dec((i64)(g_w50_rmcap >> 20)); say(" MB, spans held "); say_dec((i64)g_w50_rmnsp); say("; bindings not copied at the draw call "); say_dec((i64)g_w50_rmn[0]);
    say(" (over budget, copied "); say_dec((i64)g_w50_rmn[1]); say("), served from spans "); say_dec((i64)g_w50_rmn[2]); say(", NOT served (dropped) "); say_dec((i64)g_w50_rmn[3]);
    say("; pages valid (no upload) "); say_dec((i64)g_w50_rmn[4]); say(", uploaded "); say_dec((i64)g_w50_rmn[5]); say(" + partial "); say_dec((i64)g_w50_rmn[6]); say(", bytes "); say_dec((i64)(g_w50_rmn[7] >> 20)); say(" MB in "); say_dec((i64)g_w50_rmn[14]);
    say(" writes; submissions "); say_dec((i64)g_w50_rmn[8]); say(", volatile spans marked "); say_dec((i64)g_w50_rmn[12]); say(" (bindings copied at the draw call for them "); say_dec((i64)g_w50_rmvn); say(", audit w7 VOLSUB: served at submission instead "); say_dec((i64)g_w7_rvsn); say("), write-tracking queries "); say_dec((i64)g_w50_rmn[9]); say(", pages invalidated (CPU writes) "); say_dec((i64)g_w50_rmn[10]);
    say(", spans reset (moved / unchecked) "); say_dec((i64)g_w50_rmn[11]); say(", not watchable "); say_dec((i64)g_w50_rmn[13]); say(", spans reset by unmaps "); say_dec((i64)g_w50_rmn[15]); say(", submission barriers before uploads "); say_dec((i64)g_w50_rmbn); say("\n");
    if (g_w50_rmvy) { say("  w50 RMIR VERIFY: VALID pages hashed at use "); say_dec((i64)g_w50_rmvyn[0]); say(", MISMATCH (RAM changed, tracking did not report it) "); say_dec((i64)g_w50_rmvyn[1]); say(" - first pages:");
        for (u64 i = 0; i < g_w50_rmvyn[1] && i < 32; i++) { say(" "); say_hex(g_w50_rmva[i]); } say("\n"); } }
#include "ngf_pt.c"   /* w60_248 P1c-R (c) span tables, (d) written extent, GPU time */
static int nm_wb_bp_l(u64 x, u64 e, u32 tag); static int g_nm_bpoff;   /* w60_256 R31 */
static void nm_wb_emit(u32 nrec);
/* w50 EARLYLBL level 3 (dev): the write-back of the records before a split point, emitted AT the split (same entries, same checks, tagged
   with the frame's serial as always + the early tag in org_pad): the drain takes such an entry as soon as the split's submission has
   completed (udr_early_done); the frame's own pass at the end emits these ranges again (unchanged bytes are not written twice).
   1 = every piece was placed in the host ring (no deferral): the early labels may wait for these entries only. */
static u32 nm_wb_drain_b(u32 d);
static int nm_wb_emit_early(u32 k, u32 et) {
    if (g_ngf_mem != 1 || !g_ngf_mem_wb || !g_nm_ba) return 1;
    if (g_pt_wx) return 0;   /* the written-extent read-back pass is per frame: not split */
    u64 d0 = g_nm_n[NM_WBDEF] + g_nm_n[NM_WBFULL] + g_nm_n[NM_WBDEFOVF];
    g_w50_ewb_et = et; nm_wb_emit(k); g_w50_ewb_et = 0;
    int ok_ = g_nm_n[NM_WBDEF] + g_nm_n[NM_WBFULL] + g_nm_n[NM_WBDEFOVF] == d0;
    if (ok_ && !g_w47_emit_over) { g_pf_wbk = k; g_pf_wbtag = g_nm_xser + 1; }   /* n408 PERF: every range of records [0, k) is queued with this frame's serial */
    return ok_; }
/* S4 completion thread: 1 = no write-back entry of early tag <= et is still pending (drained into game memory here when complete) */
static int nm_wb_early_done(u32 et) {
    if (g_ngf_mem != 1 || !g_ngf_mem_wb) return 1;
    if (!__atomic_exchange_n(&g_nm_wbdl, 1, __ATOMIC_ACQUIRE)) { c5_lock(); nm_unmap_apply(); c5_unlock(); nm_wb_drain_b(udr_marker_done(g_nr_vk)); __atomic_store_n(&g_nm_wbdl, 0, __ATOMIC_RELEASE); }
    int pend = 0; c5_lock(); for (u32 t = g_nm_wbt; t != g_nm_wbh; t++) { const NmWb *w = &g_nm_wb[t % NM_WB_N]; if (w->org_pad && (int)(w->org_pad - et) <= 0) { pend = 1; break; } } c5_unlock();
    return !pend; }
static void nm_wb_emit(u32 nrec) {
    if (g_ngf_mem != 1 || !g_ngf_mem_wb || !g_nm_ba) return;
    u64 t0 = plat_ticks(); nm_pc_reset(); u64 vq0 = g_nm_n[NM_WBVQ]; g_nm_bpoff = 0;   /* w60_256 R31: back-pressure budget of this pass */
    g_w47_aro = 0;   /* w47 gd3: one arena per pass (opened by its first diff piece) */
    g_w47_sptag = 0; g_w47_spf = 0;   /* w47 gd3 C3' */
    int ptw = g_pt_wx ? pt_wx_emit(nrec) : -1;   /* w60_248 wext: the extent read-back first */
    static u64 rl[16384], rh[16384]; u32 nr = 0; static u64 rdt0[16384]; static u32 rdt[16384], rre[16384];   /* w60_251: age of the pieces older passes left (index nr0..nr) / of the merged ranges */
    static u64 tl[NM_RT_N], th[NM_RT_N], ths[NM_RT_N]; u32 nt = 0, nrt = 0;   /* w60_246: retry pieces kept whole (first snapshot) */
    int pfm = (g_ngf_c5_probeps == 0x7f8 || g_ngf_c5_probeps == 0x7f9) && g_pf_wbk && g_pf_wbtag == g_nm_xser + 1 && ptw < 0 ? (g_ngf_c5_probeps == 0x7f8 ? 1 : 2) : 0;   /* n408 PERF */
    u32 pfk = pfm ? (g_pf_wbk < nrec ? g_pf_wbk : nrec) : 0; static u64 pl[16384], ph[16384]; u32 pn = 0; if (pfm) g_pf_wb[10]++;
    for (u32 k = 0; k < nrec; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1];
        int nx = X->nmd || (u64)X->ep < g_c5_fep;   /* w60_246: dropped at submission / stale - never executed, the GPU wrote none of its ranges */
        for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j; u64 a = g_nm_ba[i]; if (!a || !(g_nm_bl[i] >> 31)) continue;
            u64 n = g_nm_bl[i] & 0x7FFFFFFFu; if (!n) continue;
            if (nx) { nm_cnt(NM_WBSKDROP, 1); continue; }
            if (pfm == 1 && k < pfk) { g_pf_wb[0]++; g_pf_wb[1] += n; continue; }   /* n408 PERF 0x7f8: copied at the split, no writer since */
            if (pfm == 2 && k >= pfk) { if (pn < 16384) { pl[pn] = a; ph[pn] = a + n; pn++; } else { pfm = 0; g_pf_wb[11]++; } }   /* 0x7f9: the ranges 0x7f8 would emit */
            if (nr < 16384) { rl[nr] = a; rh[nr] = a + n; if (ptw >= 0) pt_wb_win(i, &rl[nr], &rh[nr]); if (rh[nr] > rl[nr]) nr++; } else g_w47_emit_over++; } }   /* w60_248: measured window */   /* w47 R2: a range beyond the 16,384 of one pass is now COUNTED (was silent) */
    u32 nr0 = nr;
    if (g_ngf_mem_wb2 && !g_w50_ewb_et) { c5_lock(); u32 nd = g_nm_nwbd, keep = 0;   /* (w50 EARLYLBL: an early pass leaves older deferred pieces to the frame's pass) */
      if (g_ngf_p1cr) { static u64 dl[NM_WBD_N], dh[NM_WBD_N], dt[NM_WBD_N]; for (u32 i = 0; i < nd; i++) { dl[i] = g_nm_wbdl_[i]; dh[i] = g_nm_wbdh_[i]; dt[i] = g_nm_wbdt_[i]; }   /* w60_243 (review M2); w60_251 dt */
        for (u32 i = 0; i < nd; i++) { u64 l = dl[i], hh = dh[i], in = 0;
            for (u32 f2 = nm_iv_first(l); f2 < g_nm_niv && g_nm_ivl[f2] < hh; f2++) { u64 l2 = g_nm_ivl[f2] > l ? g_nm_ivl[f2] : l, h2 = g_nm_ivh[f2] < hh ? g_nm_ivh[f2] : hh; if (h2 <= l2) continue; in += h2 - l2;
                if (nr < 16384) { rdt0[nr] = dt[i]; rl[nr] = l2; rh[nr] = h2; nr++; } else if (keep < NM_WBD_N) { g_nm_wbdl_[keep] = l2; g_nm_wbdh_[keep] = h2; g_nm_wbdt_[keep] = dt[i]; keep++; } else nm_cnt(NM_WBDEFOVF, 1); }
            if (hh - l > in) nm_cnt(NM_WBRDROP, hh - l - in); }
        nrt = g_nm_nrt; g_nm_nrt = 0;   /* w60_246: retry list */
        for (u32 i = 0; i < nrt; i++) { u64 l = g_nm_rtl[i], hh = g_nm_rth[i], in = 0; int whole = 0;
            for (u32 f2 = nm_iv_first(l); f2 < g_nm_niv && g_nm_ivl[f2] < hh; f2++) { u64 l2 = g_nm_ivl[f2] > l ? g_nm_ivl[f2] : l, h2 = g_nm_ivh[f2] < hh ? g_nm_ivh[f2] : hh; if (h2 <= l2) continue;
                if (l2 == l && h2 == hh) { whole = 1; in = hh - l; break; }
                in += h2 - l2; nm_cnt(NM_RTCLIP, 1); if (nr < 16384) { rdt0[nr] = 1ull << 32 | 1; rl[nr] = l2; rh[nr] = h2; nr++; } else nm_cnt(NM_WBDEFOVF, 1); }   /* (w60_251: a clipped retry counts as old) */
            if (whole) { tl[nt] = l; th[nt] = hh; ths[nt] = g_nm_rths[i]; nt++; }
            if (hh - l > in) nm_cnt(NM_WBRDROP, hh - l - in); } }
      else for (u32 i = 0; i < nd; i++) { if (nr < 16384) { rl[nr] = g_nm_wbdl_[i]; rh[nr] = g_nm_wbdh_[i]; nr++; } else { g_nm_wbdl_[keep] = g_nm_wbdl_[i]; g_nm_wbdh_[keep] = g_nm_wbdh_[i]; keep++; } }
        g_nm_nwbd = keep; c5_unlock(); }   /* w60_228: last pass's deferred pieces join this pass (what does not fit stays deferred) */
    if (pfm == 2) { for (u32 i = nr0; i < nr; i++) { if (pn < 16384) { pl[pn] = rl[i]; ph[pn] = rh[i]; pn++; } else pfm = 0; } if (nt) pfm = 0; if (!pfm) g_pf_wb[11]++;   /* n408 PERF 0x7f9: old pieces are always emitted */
        if (pfm) { nm_pair_sort(pl, ph, pn); u32 m_ = 0; for (u32 i = 0; i < pn; i++) { if (m_ && pl[i] <= ph[m_ - 1]) { if (ph[i] > ph[m_ - 1]) ph[m_ - 1] = ph[i]; } else { pl[m_] = pl[i]; ph[m_] = ph[i]; m_++; } } pn = m_; } }
    if (ptw >= 0) pt_wx_addn(ptw, rl, rh, nr0, nr, tl, th, nt);   /* w60_248: deferred / retry pieces are never filtered */
    if (!nr && !nt) { g_nm_wbtk += plat_ticks() - t0; return; }
    static u64 dl0[16384], dh0[16384], nw0[16384], nwh0[16384], dt0[16384]; u32 nd0 = 0, nnw = 0;   /* w60_251 A13: the pieces older passes left (deferred / clipped retries) with their age; the frame's new ranges */
    if (g_ngf_mem_wbage && g_ngf_p1cr) { for (u32 i = nr0; i < nr; i++) { dl0[nd0] = rl[i]; dh0[nd0] = rh[i]; dt0[nd0] = rdt0[i]; nd0++; } for (u32 i = 0; i < nr0; i++) { nw0[nnw] = rl[i]; nwh0[nnw] = rh[i]; nnw++; } }
    u32 m = 0;
    for (int pass = 0; pass < 2; pass++) {
        nm_pair_sort(rl, rh, nr);
        m = 0; for (u32 i = 0; i < nr; i++) { if (m && rl[i] <= rh[m - 1]) { if (rh[i] > rh[m - 1]) rh[m - 1] = rh[i]; } else { rl[m] = rl[i]; rh[m] = rh[i]; m++; } }
        nr = m; if (pass || !nt) break;
        u32 keep = 0, add = 0;   /* w60_246: a retry piece overlapping a newer range of this frame is superseded (the newer copy carries those bytes) */
        for (u32 i = 0; i < nt; i++) { u32 lo = 0, hi = m; while (lo < hi) { u32 md = (lo + hi) / 2; if (rh[md] <= tl[i]) lo = md + 1; else hi = md; }
            if (lo < m && rl[lo] < th[i]) { nm_cnt(NM_RTSUP, 1); if (nr < 16384) { rl[nr] = tl[i]; rh[nr] = th[i]; nr++; add++; } else nm_cnt(NM_WBDEFOVF, 1); }
            else { tl[keep] = tl[i]; th[keep] = th[i]; ths[keep] = ths[i]; keep++; } }
        nt = keep; if (!add) break; }
    c5_lock(); u32 tag = g_nm_xser + 1;
    if (g_w47_gda) { u64 nd = 0; for (u32 r = 0; r < m; r++) nd += (((rh[r] - 1) >> 12) - (rl[r] >> 12) + 1 + ((rh[r] - rl[r]) >> NM_SH) + 1) << 12; g_w47_ar_need = nd; }   /* w47 gd3 C4: every page of every piece (+ one page per span boundary): the most this pass can need */   /* the marker nm_frame_done emits right after this frame's FLUSH */
    int age = g_ngf_mem_wbage && g_ngf_p1cr; if (age) nm_wb_age(rl, rh, rdt, rre, m, dl0, dh0, dt0, nd0, nw0, nwh0, nnw, tag);   /* w60_251 A13 */
    for (u32 i = 0; i < nt; i++) { int k = nm_slot(tl[i] >> NM_SH, 0);   /* w60_246: retries, each with its first snapshot */
        if (k < 0) { nm_cnt(NM_WBNOSPP, 1); nm_cnt(NM_WBNOSP, th[i] - tl[i]); continue; }
        if (g_ngf_mem_wbupto) g_nm_porg = 1;   /* w60_260 (w60_261: with wbupto): a retry's origin is unknown - every older label waits for it */
        int okr = nm_wb_put(tl[i], th[i], k, tag, ths[i]); g_nm_porg = 0;
        if (!okr) { if (g_nm_nrt < NM_RT_N) { g_nm_rtl[g_nm_nrt] = tl[i]; g_nm_rth[g_nm_nrt] = th[i]; g_nm_rths[g_nm_nrt] = ths[i]; g_nm_nrt++; if (g_nm_nrt > g_nm_hw_nrt) g_nm_hw_nrt = g_nm_nrt; nm_cnt(NM_WBDEF, 1); } else nm_cnt(NM_WBDEFOVF, 1); } }
    u64 pace = age && nd0 && g_nm_wbpace && !g_ngf_mem_wbnopace ? NM_HRING / g_nm_wbpace : ~0ull, pb0 = g_nm_wbrh;   /* w60_251 A13: per-pass ring share while congested (w60_259 F1: none with --ngf-mem-wbnopace) */
    if (g_ngf_mem_wbnopace && age && nd0 && g_nm_wbpace) nm_cnt(NM_NPPASS, 1);
    int cfx = g_ngf_mem_capfix && g_ngf_mem_capfix_wb && g_ngf_p1cr;   /* w60_257: pass 0 = pieces of cold spans (not used in the recording epoch), unpaced; pass 1 = the rest */
    int wco = g_ngf_mem_wbcold && age && !cfx;   /* w60_258 D1: passes -2 / -1 / 0 = cold-old + overdue / cold-1 / the rest, ONE shared pacing share (pb0 kept) */
    if (wco) nm_cnt(NM_WCPASS, 1);
    for (int cp = cfx ? 0 : wco ? -2 : 1; cp < (wco ? 1 : 2); cp++) { if (cp == 1 && cfx) pb0 = g_nm_wbrh;   /* (cold bytes do not use the pacing share) */
    for (u32 r = 0; r < m; r++) for (u64 x = rl[r]; x < rh[r]; ) {
        u64 se = ((x >> NM_SH) + 1) << NM_SH, e = rh[r] < se ? rh[r] : se, len = e - x;   /* one span piece */
        int k = nm_slot(x >> NM_SH, 0);
        if (g_w47_sptag) tag = g_w47_sptag;   /* w47 gd3 C3': after a split the rest of this frame belongs to the next part (its marker comes later, still this frame's) */
        if (wco) { int od = rdt[r] && (int)(tag - rdt[r]) >= NM_WBAGE_MAX;
            int c = k < 0 ? 2 : od ? 0 : g_nm_su[k] + 2 <= g_c5_ep ? 0 : g_nm_su[k] < g_c5_ep ? 1 : 2;
            if (c != cp + 2) { x = e; continue; }
            if (c < 2) { nm_cnt(NM_WCP, 1); nm_cnt(NM_WCB, len); if (od) nm_cnt(NM_WCO, 1); } }
        if (cfx) { int cold = k >= 0 && g_nm_su[k] < g_c5_ep; if (cold != !cp) { x = e; continue; }
            if (cold) { nm_cnt(NM_CFCOLD, 1); nm_cnt(NM_CFCOLDB, len); if (g_nm_wbrh - pb0 + len > pace) nm_cnt(NM_CFPACEX, 1);
                if (g_nm_sw[k]) { u64 lg = (u64)(u32)(tag - g_nm_sw[k]); nm_cnt(NM_CFLAGN, 1); nm_cnt(NM_CFLAGS, lg); if (lg > g_nm_cf_lagmax) g_nm_cf_lagmax = lg; } } }
        if (k < 0) { nm_cnt(NM_WBNOSPP, 1); nm_cnt(NM_WBNOSP, len); x = e; continue; }   /* w60_246: pieces (gate) and bytes (detail) */
        if (g_ngf_mem_wbupto) { if (age) { u32 o = rdt[r], o2 = rre[r]; if (o2 && (!o || (int)(o2 - o) < 0)) o = o2; g_nm_porg = o; } else if (nr > nr0) g_nm_porg = 1; }   /* w60_260 (w60_261: with wbupto): deferred bytes keep their origin; without wbage a pass carrying old pieces is conservative */
        g_pf_wbmark = 0; if (pfm == 2) { u32 lo_ = 0, hi_ = pn; while (lo_ < hi_) { u32 md_ = (lo_ + hi_) / 2; if (ph[md_] <= x) lo_ = md_ + 1; else hi_ = md_; } g_pf_wbmark = !(lo_ < pn && pl[lo_] < e); }   /* n408 PERF 0x7f9: no later range touches this piece */
        if ((!(cfx && !cp) && g_nm_wbrh - pb0 + len > pace && (nm_cnt(NM_WBPACE, 1), 1)) || (!nm_wb_put(x, e, k, tag, 0) && !(g_ngf_mem_wbupto && nm_wb_bp_l(x, e, tag)))) {   /* w60_256 R31: ring full -> back-pressure before deferral */ if (g_ngf_mem_wb2) { u64 at = (u64)(age && rdt[r] ? rdt[r] : tag) << 32 | (age && rre[r] ? rre[r] : tag);   /* w60_251: both ages */
              if (g_nm_nwbd && g_nm_wbdl_[g_nm_nwbd - 1] <= x && g_nm_wbdh_[g_nm_nwbd - 1] >= x) {   /* w60_251: only an adjacent / overlapping LOWER piece (wbage emits out of address order) */ if (e > g_nm_wbdh_[g_nm_nwbd - 1]) g_nm_wbdh_[g_nm_nwbd - 1] = e; { u64 o = g_nm_wbdt_[g_nm_nwbd - 1]; u32 a1 = (int)((u32)(at >> 32) - (u32)(o >> 32)) < 0 ? (u32)(at >> 32) : (u32)(o >> 32), a2 = (int)((u32)at - (u32)o) < 0 ? (u32)at : (u32)o; g_nm_wbdt_[g_nm_nwbd - 1] = (u64)a1 << 32 | a2; } nm_cnt(NM_WBDEF, 1); }
              else if (g_nm_nwbd < NM_WBD_N) { if (g_nm_nwbd && g_nm_wbdl_[g_nm_nwbd - 1] > x) nm_cnt(NM_WBDEFX, 1); g_nm_wbdl_[g_nm_nwbd] = x; g_nm_wbdh_[g_nm_nwbd] = e; g_nm_wbdt_[g_nm_nwbd] = at; g_nm_nwbd++; nm_cnt(NM_WBDEF, 1); } else nm_cnt(NM_WBDEFOVF, 1); }
          else nm_cnt(NM_WBFULL, 1); }
        x = e; } }   /* (w60_257 cp loop) */
    g_nm_porg = 0;   /* w60_260 */
    g_pf_wbmark = 0;
    if (g_ngf_p1cr) { for (u32 h = 0; h < NM_MAP_N; h++) g_nm_sfl[h] &= ~(u32)NM_SF_DEF;   /* w60_242 R10: spans with deferred pieces */
        for (u32 i = 0; i < g_nm_nwbd; i++) for (u64 si = g_nm_wbdl_[i] >> NM_SH; si <= (g_nm_wbdh_[i] - 1) >> NM_SH; si++) { int k2 = nm_slot(si, 0); if (k2 >= 0) g_nm_sfl[k2] |= NM_SF_DEF; }
        for (u32 i = 0; i < g_nm_nrt; i++) { int k2 = nm_slot(g_nm_rtl[i] >> NM_SH, 0); if (k2 >= 0) g_nm_sfl[k2] |= NM_SF_DEF; }   /* w60_246 */
        if (g_nm_wbh - g_nm_wbt > g_nm_hw_wbq) g_nm_hw_wbq = g_nm_wbh - g_nm_wbt; if (g_nm_nwbd > g_nm_hw_wbd) g_nm_hw_wbd = g_nm_nwbd; }
    c5_unlock();
    g_nm_wbtk += plat_ticks() - t0;
    g_nm_emtk += plat_ticks() - t0; g_nm_emn++; if (wco) nm_cnt(NM_WCTK, plat_ticks() - t0);   /* w60_258: emit-only CPU time (both modes, host A/B) */
    { static u32 nlog; if (nlog < 12) { nlog++; say("    w60_226 wb emit: "); say_dec((i64)((plat_ticks() - t0) * 1000000 / plat_ticks_per_sec())); say(" us, ranges ");
        say_dec((i64)m); say(", VirtualQuery calls "); say_dec((i64)(g_nm_n[NM_WBVQ] - vq0)); say("\n"); } }
}
/* w60_224: game data is mapped PAGE_EXECUTE_READWRITE today (plat_reserve / plat_commit 0x40; audit M5, P5), so w60_221's
   "never executable" rule refused every game page. Rule now: a committed, writable page (READWRITE / WRITECOPY /
   EXECUTE_READWRITE / EXECUTE_WRITECOPY; never guard or no-access) that is NOT inside a loaded module image (eboot, prx: the
   game's code and its static data stay untouched). Once M5 maps data non-executable, the execute variants never occur here. */
static int nm_wb_okpage(u64 a) {
    u64 p = a & ~4095ull; u32 pr = nm_prot(p);   /* w60_226: cached region query */
    if (!(pr & 0xCC) || (pr & 0x101)) return 0;
    if (g_nx_data && (pr & 0xF0)) return 0;   /* w42_p5 M5: with --nx-data game data is never executable - an executable page is code */
    if (g_eboot.base && p >= (u64)g_eboot.base && p < (u64)g_eboot.base + g_eboot.size) return 0;
    if (g_prx.base && p >= (u64)g_prx.base && p < (u64)g_prx.base + g_prx.size) return 0;
    return 1;
}
static void nm_wb_rebase(u64 p) {   /* renew the write-tracking baselines of the GPU-written pieces in page p (after our write) */
    if (!g_ngf_mem_wt) return;
    c5_lock();
    for (u32 i = nm_iv_first(p); i < g_nm_niv && g_nm_ivl[i] < p + 4096; i++) { if (g_nm_ivh[i] <= p) continue;
        u64 lo = g_nm_ivl[i] > p ? g_nm_ivl[i] : p, hi = g_nm_ivh[i] < p + 4096 ? g_nm_ivh[i] : p + 4096;
        u32 s = nm_pb_slot(lo, 0); if (s == ~0u || !g_nm_pbh[s]) continue;
        if (nm_rd_nofault(lo, hi - lo)) { g_nm_pbh[s] = c5_hash((const u8 *)lo, hi - lo) | 1; nm_cnt(NM_WBREB, 1); } }
    c5_unlock();
}
/* w60_249: nm_wb_rebase, exact: a write-tracking baseline of a GPU-written piece in page p is renewed only if it still describes
   the bytes from just before our write of [lo, hi) (old). A piece the CPU changed since its baseline keeps it, so write tracking
   still sees that change (nm_wb_rebase renewed every piece of the page and hid CPU writes next to our write: w45 g). */
static void nm_wbs_rebase(u64 p, u64 lo, u64 hi, const u8 *old) {
    if (!g_ngf_mem_wt) return;
    static u8 tb[4096];
    c5_lock();
    for (u32 i = nm_iv_first(p); i < g_nm_niv && g_nm_ivl[i] < p + 4096; i++) { if (g_nm_ivh[i] <= p) continue;
        u64 l = g_nm_ivl[i] > p ? g_nm_ivl[i] : p, h = g_nm_ivh[i] < p + 4096 ? g_nm_ivh[i] : p + 4096;
        if (h <= lo || l >= hi) continue;   /* our write did not touch it */
        u32 s = nm_pb_slot(l, 0); if (s == ~0u || !g_nm_pbh[s]) continue;
        if (!nm_rd_nofault(l, h - l)) continue;
        mem_copy(tb, (const void *)l, h - l); { u64 a0 = l > lo ? l : lo, a1 = h < hi ? h : hi; mem_copy(tb + (a0 - l), old + (a0 - lo), a1 - a0); }
        if ((c5_hash(tb, h - l) | 1) != g_nm_pbh[s]) continue;   /* the CPU changed it since the baseline: keep */
        g_nm_pbh[s] = c5_hash((const u8 *)l, h - l) | 1; nm_cnt(NM_WBREB, 1); }
    c5_unlock();
}
static void nm_wb_rolog(u64 lo, const u8 *src, const u8 *dst, u64 nb, u64 q) {   /* w60_246: GPU-changed bytes on a page we may not write - first 32 logged */
    static u32 nl; if (nl >= 32) return; nl++;
    u64 nd = 0; for (u64 i = q; i < nb; i++) if (src[i] != dst[i]) nd++;
    u64 p = lo & ~4095ull; const char *mod = (g_eboot.base && p >= (u64)g_eboot.base && p < (u64)g_eboot.base + g_eboot.size) ? "eboot image" :
        (g_prx.base && p >= (u64)g_prx.base && p < (u64)g_prx.base + g_prx.size) ? "prx image" : "no module";
    char t[20]; nsh_hex16(t, lo); say("    w60_246 WB-RO LOSS: piece 0x"); say(t); say(" bytes "); say_dec((i64)nb); say(", protection 0x"); nsh_hex16(t, nm_prot(p)); say(t);
    say(", "); say(mod); say(", bytes the GPU changed "); say_dec((i64)nd); say(", first at +"); say_dec((i64)q); say(" gpu");
    for (u64 i = q; i < nb && i < q + 8; i++) { say(" "); say_dec((i64)src[i]); } say(" ram"); for (u64 i = q; i < nb && i < q + 8; i++) { say(" "); say_dec((i64)dst[i]); } say("\n");
}
static void nm_wb_faillog(u64 lo, u64 hi, u64 h0, u32 tag) {   /* w60_247c diagnostic: a write-back piece not readable at drain */
    static u32 nl; if (nl >= 48) return; nl++;
    u64 pg = lo & ~4095ull; int kn = ptab_known(pg), ok = mem_ok(pg, 4096), lzi = lz_find(pg), lzc = -1;
    if (lzi >= 0) { LzReg *L = &g_lz[lzi]; lzc = (int)__atomic_load_n(&L->cm[lz_g(L, pg)], __ATOMIC_ACQUIRE); }
    char t[20]; nsh_hex16(t, lo); say("    w60_247c WB-FAIL: piece 0x"); say(t); say(" bytes "); say_dec((i64)(hi - lo));
    say(", snapshot "); say(h0 ? "yes" : "NONE"); say(", ptab_known "); say_dec(kn); say(", mem_ok "); say_dec(ok);
    say(", ptab 0x"); nsh_hex16(t, kn ? ptab_get(pg) : 0); say(t); say(", data prot 0x"); nsh_hex16(t, g_data_prot); say(t);
    say(", lazy region "); say_dec(lzi); say(" committed "); say_dec(lzc); say(", prot_tab 0x"); nsh_hex16(t, nm_prot_tab(pg)); say(t);
    say(", tag "); say_dec((i64)tag); say(", xser "); say_dec((i64)g_nm_xser); say(", flip "); say_dec((i64)g_flips); say("\n");
}
/* w60_250: a write-back piece whose RAM no longer matches its emit snapshot (WBCPU) - who wrote it. Seen by write tracking after
   the emit (ngf_pt.c pt_wt_seen): a CPU write, the skip / word merge is right. Not seen: E6 coexistence only (removed with E6) -
   E6's GPU writes into imported game memory are GPU DMA the OS write watch cannot see (host test wwgpu); if E6's own GPU-write log
   has a write overlapping the piece since the emit, E6 wrote it (NM_WBE6GW; E6 delivers its own result, as for held pages, C1 /
   N13). Anything else stays wbself (gate). First 32 cases logged with the evidence. */
static void nm_wbcpu_why(const NmWb *w, u64 p, u64 lo, u64 hi, const u8 *sn, const u8 *src) {
    g_pt_wsct = 0; int s = pt_wt_seen(p, w->wg), e = 0;
    if (s == 3) nm_cnt(NM_WBWTOLD, 1);
    if (s == 4) { nm_cnt(NM_WBCT, 1); if (g_pt_wsct) nm_cnt(NM_WBCTO, 1); }   /* w60_254 R29: 'cannot tell' is treated as seen (not wbself) - counted, GATE line */
    if (!s) { e = NOE6_ON ? 0 : NM_E6GW_HIT(w->gws, lo, hi); if (e == 1) nm_cnt(NM_WBE6GW, 1); else { nm_cnt(NM_WBSELF, 1); if (e == 2) nm_cnt(NM_WBSELFC, 1); } }
    static u32 nl; if ((s && s != 3) || nl >= 32) return; nl++;
    u64 nb = hi - lo, nd = 0, ng = 0; const u8 *r = (const u8 *)lo; if (sn) for (u64 i = 0; i < nb; i++) if (r[i] != sn[i]) { nd++; if (src && r[i] == src[i]) ng++; }
    char t[20]; nsh_hex16(t, lo); say("    w60_250 WBCPU-WHY: ");
    say(s ? "CPU write seen only by a check older than the last 4 (w60_248: wbself)" : e == 1 ? "E6 GPU write into RAM (e6gw)" : e == 2 ? "WBSELF - E6 wrote the 64 KB page (log overrun, not exact)" : "WBSELF - no writer found");
    say(", piece 0x"); say(t); say(" bytes "); say_dec((i64)nb); say(", tag "); say_dec((i64)w->tag); say(", check at emit "); say_dec((i64)w->wg); say(" now "); say_dec((i64)g_pt_wsg);
    say(", page last harvested at check "); say_dec((i64)pt_ws_get(p)); say(", E6 GPU-write log at emit "); say_dec((i64)w->gws); say(" now "); say_dec((i64)(NOE6_ON ? 0 : NM_E6GW_POS()));
    say(", bytes changed vs snapshot "); if (sn) say_dec((i64)nd); else say("(no snapshot)"); say(", of them equal to NGF's GPU copy "); say_dec((i64)ng); say("\n");
}
static u32 g_nm_wbup_li, g_nm_wbup_lt;   /* w60_256 R31: index / tag of the last drained entry (order check) */
/* w47 G-DIFF (--ngf-mem-gdiff, dev, OFF; user 10.64 / 10.65): one page of a diff piece. Flag from the GPU: 0 = the kept region equals its shadow
   (= what was last written back or put there by us): nothing changed, nothing to write. 1 = changed: per 4-byte word, a word the GPU changed
   (host copy != mirror) is written; a word it did not change keeps game memory's value (the CPU's, if it wrote one). 2 = the shadow was not
   valid (our own upload / move / first use): the page is written whole, as without the option. The mirror always follows the shadow. */
/* w47 RC (--ngf-mem-cpuread, dev, OFF; DIAGNOSTIC, user 10.71 route C; coordinator 9 Dec): how many GPU-written pages the CPU genuinely reads / writes.
   Today's write-back stays as is (data correct). After the drain wrote a WHOLE 4 KB page the GPU changed (G-DIFF flag 1 / 2), the page is protected
   NO-ACCESS - only if --nx-data is active AND its current protection is exactly PAGE_READWRITE (anything with execute, or anything else, is REFUSED
   and counted: never page protection on an executable page). The first access by anyone faults once: counted (read / write; game code vs our
   runtime by the faulting instruction's address), the page is made PAGE_READWRITE again, the access continues. No data dependency: a page is
   readable again after one fault. Our next write-back of the page faults as a runtime write = 'not read by the game before it changed again'.
   Cost of the measurement itself is counted (fault time, protect time). Limits: an OS call (file I/O) on a protected buffer gets an error instead
   of a fault (none expected on GPU-written buffers; any game misbehaviour in a run with this option is reported against it). */
enum { RC_N = 1u << 20, RC_PROBE = 8 };
static u64 *g_rc_pg; static u32 *g_rc_sp; static volatile u32 g_rc_lk; static u64 g_rc_ib0, g_rc_ib1;
static volatile u64 g_rc_n[24];   /* gd3d: 16 race retries, 17 block-copy pages not watched, 18 released at block-copy issue, 19 RAM-check peeks, 20 released before NGF label stores */
static u64 g_rc_rr[64]; static volatile u32 g_rc_rri; static u8 *g_rc_ever; static u64 g_rc_orf[16]; static u32 g_rc_orff[16];   /* gd3d: bitmap of every page ever watched (by hash); first orphan restores (address, flip) */   /* gd3d: the last 64 pages released by a fault (a second thread faulting on the same page retries) */
static u64 g_rc_gfa[48], g_rc_gfr[48]; static u32 g_rc_gff[48], g_rc_gfw[48]; static volatile u32 g_rc_gfn;   /* gd3d: the first 48 GAME faults (address, eboot offset, flip, write) - no lock, printed later */
static int w47_rc_inrl(u64 a);   /* ngf_c5.c: inside a block-copy (RELOC) job source / destination */ static u64 g_rc_rip[8], g_rc_ripn[8];   /* the runtime code that faulted on watched pages (first 8 sites, image offsets) */   /* 0 protected, 1 refused (execute), 2 refused (other protection), 3 game reads, 4 game writes, 5 runtime reads, 6 runtime writes,
                                     7 fault ticks, 8 max fault ticks, 9 protect ticks, 10 table full, 11 VirtualProtect failed, 12 partial pages not watched, 13 live, 14 released for an OS call */
static u32 *g_rc_sr, *g_rc_ls;   /* game reads per span slot (NM_MAP_N), last printed */
static void rc_lock(void) { while (__atomic_exchange_n(&g_rc_lk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static void rc_unlock(void) { __atomic_store_n(&g_rc_lk, 0, __ATOMIC_RELEASE); }
static u32 rc_h(u64 pg) { u64 x = (pg >> 12) * 0x9E3779B97F4A7C15ull; return (u32)(x >> 44) & (RC_N - 1); }
static int rc_fault(u64 a, int wr, u64 rip) {
    u64 pg = a & ~4095ull, t0 = __builtin_ia32_rdtsc(); u32 h = rc_h(pg), hit = 0, sp = 0;
    rc_lock();
    for (u32 i = 0; i < RC_PROBE; i++) { u32 s = (h + i) & (RC_N - 1); if (g_rc_pg[s] == pg) { g_rc_pg[s] = 0; sp = g_rc_sp[s]; hit = 1; break; } }
    if (hit) { u32 old; if (!VirtualProtect((void *)pg, 4096, 0x04, &old)) g_rc_n[11]++; g_rc_n[13]--; g_rc_rr[__atomic_fetch_add(&g_rc_rri, 1, __ATOMIC_RELAXED) & 63] = pg; }
    rc_unlock();
    if (!hit) {   /* gd3d: another thread released this page between this fault and the look-up: the page is readable now - retry, never fall through */
        for (u32 i = 0; i < 64; i++) if (__atomic_load_n(&g_rc_rr[i], __ATOMIC_RELAXED) == pg) { if (plat_query_prot(pg) == 0x04) { __atomic_add_fetch(&g_rc_n[16], 1, __ATOMIC_RELAXED); return 1; } break; }
        /* gd3d (P46 us: an unclaimed fault on a NO-ACCESS game page in the heap-watch scan): a page this option ever protected, still NO-ACCESS but no
           longer in the table, is restored (counted + logged) - the option never leaves a page it protected unreadable */
        if (g_rc_ever && (g_rc_ever[h >> 3] & (1u << (h & 7))) && plat_query_prot(pg) == 0x01) { u32 old; if (VirtualProtect((void *)pg, 4096, 0x04, &old)) {
            u64 q = __atomic_fetch_add(&g_rc_n[21], 1, __ATOMIC_RELAXED); if (q < 16) { g_rc_orf[q] = pg; g_rc_orff[q] = (u32)g_plat_frame; } return 1; } }
        return 0; }
    int rt = rip >= g_rc_ib0 && rip < g_rc_ib1;
    __atomic_add_fetch(&g_rc_n[rt ? (wr ? 6 : 5) : (wr ? 4 : 3)], 1, __ATOMIC_RELAXED);
    if (!rt && !wr && sp < NM_MAP_N) __atomic_add_fetch(&g_rc_sr[sp], 1, __ATOMIC_RELAXED);
    if (!rt) { u32 q = __atomic_fetch_add(&g_rc_gfn, 1, __ATOMIC_RELAXED); if (q < 48) { g_rc_gfa[q] = a; g_rc_gfr[q] = rip - (u64)g_eboot.base; g_rc_gff[q] = (u32)g_plat_frame; g_rc_gfw[q] = (u32)wr; } }
    if (rt) { u64 o = rip - g_rc_ib0; for (u32 i = 0; i < 8; i++) { if (g_rc_rip[i] == o) { g_rc_ripn[i]++; break; } if (!g_rc_rip[i]) { g_rc_rip[i] = o; g_rc_ripn[i] = 1; break; } } }
    u64 dt = __builtin_ia32_rdtsc() - t0; __atomic_add_fetch(&g_rc_n[7], dt, __ATOMIC_RELAXED); if (dt > g_rc_n[8]) g_rc_n[8] = dt;
    return 1;
}
static void rc_watch(u64 lo, u64 hi) {   /* after the drain wrote [lo, hi) of one page */
    if (lo & 4095 || hi - lo != 4096) { g_rc_n[12]++; return; }
    u32 pr = plat_query_prot(lo);
    if (pr != 0x04) { g_rc_n[(pr & 0xF0) ? 1 : 2]++; return; }   /* 0x10 / 0x20 / 0x40 / 0x80 = execute: refused (never protected) */
    if (w47_rc_inrl(lo)) { g_rc_n[17]++; return; }   /* gd3d: block-copy (RELOC) source / destination: never watched (P45 ul1 / P46 ul1 failed at the first ~100 MB copy) */
    u64 t0 = __builtin_ia32_rdtsc(); u32 h = rc_h(lo), sl = ~0u; int k = nm_slot(lo >> NM_SH, 0);
    rc_lock();
    for (u32 i = 0; i < RC_PROBE; i++) { u32 s = (h + i) & (RC_N - 1); if (g_rc_pg[s] == lo) { sl = ~1u; break; } if (!g_rc_pg[s] && sl == ~0u) sl = s; }
    if (sl == ~0u) g_rc_n[10]++;
    else if (sl != ~1u) { u32 old; if (VirtualProtect((void *)lo, 4096, 0x01, &old)) { g_rc_ever[h >> 3] |= (u8)(1u << (h & 7)); g_rc_pg[sl] = lo; g_rc_sp[sl] = k >= 0 ? (u32)k : ~0u; g_rc_n[0]++; g_rc_n[13]++; } else g_rc_n[11]++; }
    rc_unlock();
    g_rc_n[9] += __builtin_ia32_rdtsc() - t0;
}
static int rc_has(u64 pg) {   /* lock-free look-up (a stale answer only skips or reads one page once) */
    u32 h = rc_h(pg); for (u32 i = 0; i < RC_PROBE; i++) if (__atomic_load_n(&g_rc_pg[(h + i) & (RC_N - 1)], __ATOMIC_RELAXED) == pg) { g_rc_n[15]++; return 1; }
    return 0;
}
static void rc_rel(u64 a, u64 n, u32 ci) {   /* gd3d: watched pages in [a, a + n) become PAGE_READWRITE and leave the table (counted in g_rc_n[ci]) */
    if (!g_w47_rc || !g_rc_pg || !n || a + n < a) return;
    for (u64 pg = a & ~4095ull; pg < a + n; pg += 4096) { u32 h = rc_h(pg); int hit = 0;
        if (!rc_has(pg)) continue; g_rc_n[15]--;   /* (rc_has counted a heap-watch skip) */
        rc_lock();
        for (u32 i = 0; i < RC_PROBE; i++) { u32 s = (h + i) & (RC_N - 1); if (g_rc_pg[s] == pg) { g_rc_pg[s] = 0; hit = 1; break; } }
        if (hit) { u32 old; if (!VirtualProtect((void *)pg, 4096, 0x04, &old)) g_rc_n[11]++; g_rc_n[13]--; g_rc_n[ci]++; }
        rc_unlock(); }
}
static void rc_peek(u64 a, u64 n, int on) {   /* gd3d: the RAM check hashes watched pages through a short PAGE_READWRITE window (pages stay in the table; a game access in the window is missed) */
    if (!g_w47_rc || !g_rc_pg || !n || a + n < a) return;
    for (u64 pg = a & ~4095ull; pg < a + n; pg += 4096) { u32 h = rc_h(pg);
        if (!rc_has(pg)) continue; g_rc_n[15]--;
        rc_lock();
        for (u32 i = 0; i < RC_PROBE; i++) { u32 s = (h + i) & (RC_N - 1); if (g_rc_pg[s] == pg) { u32 old; if (!VirtualProtect((void *)pg, 4096, on ? 0x04 : 0x01, &old)) g_rc_n[11]++; else if (on) g_rc_n[19]++; break; } }
        rc_unlock(); }
}
static void rc_ens(u64 a, u64 n) {   /* an OS call is about to get [a, a + n): watched pages there become PAGE_READWRITE first (counted: runtime OS access) */
    if (!n || a + n < a) return;
    for (u64 pg = a & ~4095ull; pg < a + n; pg += 4096) { u32 h = rc_h(pg); int hit = 0;
        rc_lock();
        for (u32 i = 0; i < RC_PROBE; i++) { u32 s = (h + i) & (RC_N - 1); if (g_rc_pg[s] == pg) { g_rc_pg[s] = 0; hit = 1; break; } }
        if (hit) { u32 old; if (!VirtualProtect((void *)pg, 4096, 0x04, &old)) g_rc_n[11]++; g_rc_n[13]--; g_rc_n[14]++; }
        rc_unlock(); }
}
static int w47_rc_setup(void) {
    if (!g_w47_rc) return 0;
    if (!g_nx_data || !g_w47_gd) { say("  w47 CPUREAD (--ngf-mem-cpuread): NOT ACTIVE - needs --nx-data (game data non-executable) and --ngf-mem-gdiff active\n"); g_w47_rc = 0; return 0; }
    g_rc_pg = (u64 *)VirtualAlloc(0, (u64)RC_N * 8, 0x3000, 0x04); g_rc_sp = (u32 *)VirtualAlloc(0, (u64)RC_N * 4, 0x3000, 0x04); g_rc_sr = (u32 *)VirtualAlloc(0, (u64)NM_MAP_N * 4, 0x3000, 0x04); g_rc_ls = (u32 *)VirtualAlloc(0, (u64)NM_MAP_N * 4, 0x3000, 0x04);
    g_rc_ever = (u8 *)VirtualAlloc(0, RC_N / 8, 0x3000, 0x04);
    if (!g_rc_pg || !g_rc_sp || !g_rc_sr || !g_rc_ls || !g_rc_ever) { say("  w47 CPUREAD: NOT ACTIVE - table allocation failed\n"); g_w47_rc = 0; return 0; }
    { extern char __ImageBase; const u8 *ib = (const u8 *)&__ImageBase; u32 nt = *(const u32 *)(ib + 0x3C); g_rc_ib0 = (u64)ib; g_rc_ib1 = (u64)ib + *(const u32 *)(ib + nt + 0x50); }
    g_w47_rc_fn = rc_fault; g_w47_rc_ens = rc_ens; g_w47_rc_has = rc_has;
    say("  w47 CPUREAD (--ngf-mem-cpuread, dev, DIAGNOSTIC, route C): ACTIVE - whole data pages the GPU changed are protected after their write-back (only PAGE_READWRITE pages under --nx-data;"
        " execute refused and counted); first CPU access counted (game / runtime, read / write) and unprotected; table 1M pages\n");
    return 1;
}
/* w47 --ngf-mem-gpuclass (dev, OFF, MEASUREMENT ONLY; user 10 Dec route C: "conservative resource classification"): per 64 KB span the bytes the
   G-DIFF drain wrote into game memory and the words the CPU had changed (kept), classified on the 25-flip line by the PS4 protection the game
   gave the direct mapping holding the span (h_map_direct, g_dmap): no CPU read / write bit (0x03) = memory the original CPU could not access
   at all (provably GPU-only); a CPU bit = CPU-accessible; not a direct mapping (pools / flexible memory) = CPU-accessible. Nothing changes. */
static u64 g_w47_gcb[NM_MAP_MAX], g_w47_gcw[NM_MAP_MAX], g_w47_gcbl[NM_MAP_MAX], g_w47_gcwl[NM_MAP_MAX], g_w47_gct[3][3];   /* totals [class][bytes, words, spans] */
static void w50_wbgo_say(void) { say("  w50 WBGO (--ngf-mem-wb-gpuonly, dev): write-back span bytes by PS4 mapping - GPU-only (no CPU bit) "); say_dec((i64)(g_w50_wbc[0] >> 20)); say(" MB, CPU-accessible "); say_dec((i64)(g_w50_wbc[1] >> 20)); say(" MB, not a direct mapping / table busy "); say_dec((i64)(g_w50_wbc[2] >> 20)); say(" MB; skipped (not copied / written back) "); say_dec((i64)(g_w50_wbc[3] >> 20)); say(g_w50_wbgo ? " MB (ACTIVE)\n" : " MB (off)\n"); }
static void w47_gc_line(void) {
    if (!g_w47_gc) return;
    if (pm_trylock(&g_dmap_lock) != 0) { say(" | GPUCLASS: (mapping table busy)"); return; }
    u64 c[3][3] = {{0}}; u32 pv[8] = {0}; u64 pb[8] = {0}; u32 npv = 0; u64 rlb = 0, rlw = 0; static u64 rlt;
    for (u32 k = 0; k < NM_MAP_N && k < NM_MAP_MAX; k++) { u64 sk = g_nm_sk[k]; if (!sk) continue; u64 db = g_w47_gcb[k] - g_w47_gcbl[k], dw = g_w47_gcw[k] - g_w47_gcwl[k]; if (!db && !dw) continue;
        g_w47_gcbl[k] = g_w47_gcb[k]; g_w47_gcwl[k] = g_w47_gcw[k];
        u64 a = (sk - 1) << NM_SH; int pr = -1; for (int i = 0; i < g_ndmap; i++) if (a >= g_dmap[i].va && a < g_dmap[i].va + g_dmap[i].len) { pr = g_dmap[i].prot; break; }
        u32 cl = pr < 0 ? 2 : (pr & 0x03) ? 1 : 0; c[cl][0] += db; c[cl][1] += dw; c[cl][2]++;
        if (w47_rc_inrl(a)) { rlb += db; rlw += dw; }   /* inside a game GPU block copy (RELOC job) source / destination: relocated data, CPU-needed */
        if (pr >= 0) { u32 z = 0; for (; z < npv; z++) if (pv[z] == (u32)pr) break; if (z == npv && npv < 8) pv[npv++] = (u32)pr; if (z < 8) pb[z] += db; } }
    pm_unlock(&g_dmap_lock);
    for (u32 x = 0; x < 3; x++) for (u32 y = 0; y < 3; y++) g_w47_gct[x][y] += c[x][y];
    static const char *cn[3] = {"GPU-ONLY on PS4 (no CPU bit)", "CPU-accessible (CPU bit)", "not a direct mapping"};
    say(" | GPUCLASS (written back by the G-DIFF drain; this line / whole run):");
    for (u32 x = 0; x < 3; x++) { say(" "); say(cn[x]); say(" "); say_dec((i64)(c[x][0] >> 10)); say(" KB / "); say_dec((i64)(g_w47_gct[x][0] >> 20)); say(" MB in "); say_dec((i64)c[x][2]);
        say(" spans, CPU-changed words "); say_dec((i64)c[x][1]); say(" / "); say_dec((i64)g_w47_gct[x][1]); say(";"); }
    rlt += rlb; say(" of all classes in GAME BLOCK-COPY ranges (relocated data, kept CPU-visible): "); say_dec((i64)(rlb >> 10)); say(" KB / "); say_dec((i64)(rlt >> 20)); say(" MB, CPU-changed words "); say_dec((i64)rlw); say(";");
    say(" PS4 protections seen (KB):"); for (u32 z = 0; z < npv; z++) { say(" "); say_hex(pv[z]); say(":"); say_dec((i64)(pb[z] >> 10)); }
}
static void w47_gd_page(const NmWb *w, u32 j, u64 p, u64 lo, u64 hi, u64 h0, const u8 *hr) {
    const volatile u32 *F = udr_gdiff_flags(g_nr_vk); u32 fv = F ? F[(w->p0 + j) % NM_WBP_N] : (w->gd_pad ? 3u : 2u), fl = w->gd_pad ? (fv & 3) : fv; u64 nb = hi - lo;
    if (w->sfr) { g_pf_wb[4]++; if (fl) g_pf_wb[5]++; if (fl == 3) g_pf_wb[9]++; }   /* n408 PERF 0x7f9 */
    if (!fl) { g_w47_gdn[0]++; g_w47_gdn[1] += nb; return; }
    if (fl == 3) {   /* w47 gd3: did not fit in the arena - not copied; deferred like a ring-full piece (origin kept); shadow / mirror untouched */
        g_w47_ga[3]++; g_w47_ga[4] += nb; u64 at = (u64)w->org << 32 | w->org;
        c5_lock();
        if (g_nm_nwbd && g_nm_wbdh_[g_nm_nwbd - 1] == lo) g_nm_wbdh_[g_nm_nwbd - 1] = hi;
        else if (g_nm_nwbd < NM_WBD_N) { g_nm_wbdl_[g_nm_nwbd] = lo; g_nm_wbdh_[g_nm_nwbd] = hi; g_nm_wbdt_[g_nm_nwbd] = at; g_nm_nwbd++; }
        else nm_cnt(NM_WBDEFOVF, 1);
        nm_cnt(NM_WBDEF, 1); c5_unlock(); return; }
    const u8 *src = w->gd_pad ? hr + w->hoff + ((u64)((fv >> 2) - 1) << 12) + (lo & 4095) : hr + w->hoff + (lo - w->a); u8 *mm = g_w47_gm + w->ko + (lo - w->a);
    if (w->gd_pad) g_w47_ga[2]++;
    if (h0 == NM_WBP_UNMAP || (g_nr_life_on && nm_um_pending_hit(lo, hi))) { nm_cnt(NM_WBUNMAP, 1); g_w47_gdn[5]++; }
    else if (!nm_rd_nofault(lo, nb) || !nm_wb_okpage(lo)) g_w47_gdn[6]++;
    else { static u8 ob[4096]; mem_copy(ob, (const void *)lo, nb); u64 wb = 0;
        const u32 *s4 = (const u32 *)src, *m4 = (const u32 *)mm; u32 *d4 = (u32 *)lo;
        u64 kw0 = g_w47_gdn[7];
        if (fl == 1) { for (u64 i = 0; i < nb / 4; i++) { if (s4[i] == m4[i]) { if (d4[i] != m4[i]) g_w47_gdn[7]++; continue; } if (d4[i] != s4[i]) { d4[i] = s4[i]; wb += 4; } } g_w47_gdn[2]++; }
        else { for (u64 i = 0; i < nb / 4; i++) if (d4[i] != s4[i]) { d4[i] = s4[i]; wb += 4; } g_w47_gdn[3]++; }
        if (w->sfr && wb) { g_pf_wb[6]++; g_pf_wb[7] += wb; static u32 nl_; if (nl_ < 8) { nl_++; say("  n408 PERF WBVERIFY MISMATCH: marked page "); say_hex(lo); say(" flag "); say_dec(fl); say(" bytes "); say_dec((i64)wb); say(" tag "); say_dec(w->tag); say("\n"); } }
        g_w47_gdn[4] += wb; nm_cnt(NM_WBW, 1); nm_cnt(NM_WBB, wb); if (wb) w50_nj_note(lo, lo + nb);   /* n263 NGFW */
        if (g_w47_gc) { int k = nm_slot(lo >> NM_SH, 0); if (k >= 0 && k < NM_MAP_MAX) { g_w47_gcb[k] += wb; g_w47_gcw[k] += g_w47_gdn[7] - kw0; } }   /* w47 --ngf-mem-gpuclass */
        if (wb) { c5_lock(); nm_wbs_renew(p, lo, hi, ob); c5_unlock(); if (g_nm_wbs) nm_wbs_rebase(p, lo, hi, ob); else nm_wb_rebase(p); ow_wbh(p); }   /* n481 */
        if (g_w47_rc) rc_watch(lo, hi); }   /* w47 RC (diagnostic): after the page is in game memory */
    mem_copy(mm, src, nb);
}
/* n465 (agent GROUND, switch 0x87e): the n463 observations kept in memory (no log line during the run), printed with the exit report */
enum { N465_N = 16384, N465_S = 256 }; typedef struct { u32 flip, lights, kept, expect, nz, cut, mxtag, stale, lbl, lh; u64 pixsum, us; } N465R;
static u32 g_n465_p[N465_N][3]; static N465R g_n465_r[N465_N]; static volatile u32 g_n465_n, g_n465_mx, g_n465_mxprev, g_n465_stale, g_n465_lbl, g_n465_new[2], g_n465_sf[N465_S], g_n465_first = 1;
static u64 g_n463_A, g_n463_L; static u32 g_n463_wbn;   /* n463 (agent GROUND, switch 0x87d, dev log): light statistics buffer address, address of its label (set at every flip), write-back landings so far */
static u32 g_w50_wbf;   /* w50 WBFAST (--ngf-mem-wbfast, dev, OFF) */
static u32 nm_wb_drain_b(u32 d) {   /* completed copies -> game memory: entries with tag <= d, oldest first (w60_256: the caller owns g_nm_wbdl) */
    u64 t0 = plat_ticks(); const u8 *hr = (const u8 *)udr_host_ring(g_nr_vk);
    w50_ev(27, d, 0);   /* w50 TIMELINE: write-back drain begin (a = up to serial) */
    nm_pc_reset(); u64 vq0 = g_nm_n[NM_WBVQ], nent = 0; u32 dpass = ++g_nm_dpass;   /* w60_247f */
    for (;;) {
        c5_lock(); if (g_nm_wbt == g_nm_wbh) { c5_unlock(); break; } NmWb w = g_nm_wb[g_nm_wbt % NM_WB_N]; u32 wi = g_nm_wbt; c5_unlock();
        if ((int)(w.tag - d) > 0 && !(w.org_pad && g_nr_vk && (int)(w.org_pad - udr_early_done(g_nr_vk)) <= 0)) break;   /* its frame has not completed on the GPU yet (w50 EARLYLBL: an early entry - its split's submission has) */
        if (g_ngf_mem_wbupto) { if (wi == g_nm_wbup_li + 1 && (int)(w.tag - g_nm_wbup_lt) < 0) nm_cnt(NM_WBUPORD, 1); g_nm_wbup_li = wi; g_nm_wbup_lt = w.tag; }   /* w60_256 R31 */
        if (w.pad == PT_WXMAGIC) { pt_wx_drain(&w, hr); c5_lock(); g_nm_wbt++; g_nm_wbpt = w.p0; g_nm_wbrt = w.rend; c5_unlock(); nent++; continue; }   /* w60_248 wext */
        int wbad = !hr;   /* w60_236 */
        int ptcs = 0;   /* w60_248 (w45): a piece skipped as CPU-written - this entry does not advance the spans written-back tag */
        u64 fpl[24], fph[24], fhs[24]; u32 nfp = 0;   /* w60_242 R10: failed pieces of this entry */
        if (!hr) nm_cnt(NM_WBNOHR, 1);
        else for (u32 j = 0; j < w.np; j++) {
            u64 p = (w.a & ~4095ull) + ((u64)j << 12), lo = w.a > p ? w.a : p, e = w.a + w.n, hi = e < p + 4096 ? e : p + 4096;
            u64 h0 = g_nm_wbp[(w.p0 + j) % NM_WBP_N];
            if (g_n463_A && N420_REC() && lo < g_n463_A + 7168 && hi > g_n463_A) {   /* n465: newest frame tag whose statistics write-back has reached this drain */
                if (!g_n465_mx || (int)(w.tag - g_n465_mx) > 0) { g_n465_mx = w.tag; g_n465_new[w.org_pad ? 0 : 1]++; } }
            if (g_n463_A && g_ngf_c5_probeps == 0x87d && lo < g_n463_A + 7168 && hi > g_n463_A && plat_readable(g_n463_A, 7168)) {   /* n463 (dev log, from n457): every write-back page that touches the light statistics */
                u64 hb_ = c5_hash((const u8 *)g_n463_A, 768);
                if (w.gd) w47_gd_page(&w, j, p, lo, hi, h0, hr);
                g_n463_wbn++; say("n463 LSWB flip "); say_dec((i64)g_ngf_flips); say(" tag "); say_dec((i64)w.tag); say(" done "); say_dec((i64)d); say(" early "); say_dec((i64)w.org_pad); say(" earlydone "); say_dec((i64)(g_nr_vk ? udr_early_done(g_nr_vk) : 0));
                say(" gd "); say_dec((i64)w.gd); say(" wbn "); say_dec((i64)g_n463_wbn); say(" lo "); say_hex(lo); say(" n "); say_dec((i64)(hi - lo)); say(" before "); say_hex(hb_); say(" after "); say_hex(c5_hash((const u8 *)g_n463_A, 768)); say(" us "); say_dec((i64)(plat_ticks() * 1000000ull / plat_ticks_per_sec())); say(w.gd ? "\n" : " (not gd: written below)\n");
                if (w.gd) continue; }
            if (w.gd) { w47_gd_page(&w, j, p, lo, hi, h0, hr); continue; }   /* w47 G-DIFF */
            if (h0 == NM_WBP_UNMAP) { nm_cnt(NM_WBUNMAP, 1); continue; }
            if (g_w47_rl && !g_nr_life_on && h0 && h0 != NM_WBP_E6 && nm_um_pending_hit(lo, hi)) { if (!g_w47_um[6]++) g_w47_um[7] = lo; }   /* w47 R3 (count only): this page is written although the game has released it and the release is not applied yet */
            if (g_nr_life_on && h0 && h0 != NM_WBP_E6 && nm_um_pending_hit(lo, hi)) { nm_cnt(NM_WBUNMAP, 1); g_nr_li_wbpend++; continue; }   /* w46_m9_16: released, the release not applied yet - never written */   /* w60_256 R31: the game released the page after the emit - never written (cleared as written back) */
            if (h0 == NM_WBP_E6 || (g_ngf_p1cr && h0 && nm_e6_held(p))) { if (h0 != NM_WBP_E6) nm_cnt(NM_WBE6OWN, 1); continue; }   /* w60_249 C1 / N13: E6 coexistence only, removed with
                 E6 - the page is E6-held (at emit or now): E6 wrote it and delivers its own result. Skipped for NGF write-back, cleared as
                 written back (the span can be released); no retry entry, no re-send, no attempt used (replaces w60_247e / 247f) */
            if (h0 && nm_e6_held(p)) { nm_cnt(NM_WBHELD, 1); wbad = 1; if (nfp < 24) { fpl[nfp] = lo; fph[nfp] = hi; fhs[nfp] = h0; nfp++; } continue; }   /* (without --ngf-p1cr: never retried) */
            if (!h0 || !nm_rd_nofault(lo, hi - lo)) { nm_cnt(NM_WBRO, 1); wbad = 1; nm_wb_faillog(lo, hi, h0, w.tag);   /* w60_247c: why (first 48 logged) */ if (nfp < 24) { fpl[nfp] = lo; fph[nfp] = hi; fhs[nfp] = h0; nfp++; } continue; }
            const u8 *sn = g_nm_wbs && w.sf && !w.pad ? g_nm_wbs + w.hoff + (lo - w.a) : 0; int mrg = 0;   /* w60_249: the emit-time bytes */
            if ((c5_hash((const u8 *)lo, hi - lo) | 1) != h0) { nm_cnt(NM_WBCPU, 1); ow_wb(lo, hi, 2); if (g_ngf_p1cr && g_ngf_mem_wt) nm_wbcpu_why(&w, p, lo, hi, sn, hr + w.hoff + (lo - w.a));   /* w60_250 */
                if (!sn || (c5_hash(sn, hi - lo) | 1) != h0) { ptcs = 1; continue; }
                mrg = 1; }   /* w60_249 (w45 BUG 2): merge per word below - CPU-changed words stay, the GPU's other words are written */   /* w60_248 wbself (w45 WBSELF) */   /* the CPU wrote these bytes after the submission */
            const u8 *src = hr + w.hoff + (lo - w.a); u8 *dst = (u8 *)lo; u64 nb = hi - lo, q = 0;
            if (g_w50_wbf) { while (q + 8 <= nb) { u64 x_, y_; __builtin_memcpy(&x_, src + q, 8); __builtin_memcpy(&y_, dst + q, 8); if (x_ != y_) break; q += 8; } }   /* w50 WBFAST (--ngf-mem-wbfast, dev, OFF): 8 bytes per step, then bytes - the same first differing index */
            while (q < nb && src[q] == dst[q]) q++;
            int okp = nm_wb_okpage(lo);   /* w60_246: decided by evidence - the GPU copy vs RAM, byte for byte */
            u64 ptl[8], pth[8]; u32 ptn = 0; int ptf = g_pt_wx && q < nb && pt_flt_piece(&w, lo, hi, ptl, pth, &ptn);   /* w60_248 wext: only measured written bytes */
            if (ptf && !pt_parts_differ(src, dst, lo, ptl, pth, ptn)) { ow_wb(lo, hi, 0); nm_cnt(NM_WXSKB, nb); if (!okp) nm_cnt(NM_WBROSAME, 1); nm_cnt(NM_WBSAME, 1); continue; }
            if (q == nb) { ow_wb(lo, hi, 0); if (!okp) nm_cnt(NM_WBROSAME, 1); nm_cnt(NM_WBSAME, 1); continue; }   /* the GPU did not change these bytes: nothing to write */
            if (!okp) { nm_cnt(NM_WBRO, 1); nm_cnt(NM_WBROLOSS, 1); nm_wb_rolog(lo, src, dst, nb, q); wbad = 1; if (nfp < 24) { fpl[nfp] = lo; fph[nfp] = hi; fhs[nfp] = h0; nfp++; } continue; }
            { u32 rb[64], rr[64]; u64 rlo[64], rhi[64]; u32 nrb = 0, nrr = 0;   /* w60_247b (w45 fix1, scenario w): later queued entries' snapshots of this page were taken
                 before this write; without renewing them they read as a CPU write (WBCPU skip) and their newer GPU data was lost */
              c5_lock(); for (u32 t2 = g_nm_wbt + 1; t2 != g_nm_wbh && nrb < 64; t2++) { const NmWb *w2 = &g_nm_wb[t2 % NM_WB_N];
                  { u64 pb = w2->a & ~4095ull; if (p < pb || p >= w2->a + w2->n || (g_nm_wbs && w2->sf && !w2->pad)) continue;   /* w60_249: nm_wbs_renew */ u32 j2 = (u32)((p - pb) >> 12); u64 p2 = p;   /* w60_247d (w45 fix2): the piece directly */
                      u64 e2 = w2->a + w2->n, l2 = w2->a > p2 ? w2->a : p2, h2 = e2 < p2 + 4096 ? e2 : p2 + 4096; u32 ix = (w2->p0 + j2) % NM_WBP_N;
                      if (g_nm_wbp[ix] && ((l2 == lo && h2 == hi) ? g_nm_wbp[ix] == h0 : (c5_hash((const u8 *)l2, h2 - l2) | 1) == g_nm_wbp[ix])) { rb[nrb] = ix; rlo[nrb] = l2; rhi[nrb] = h2; nrb++; } } }
                  for (u32 i2 = 0; i2 < g_nm_nrt; i2++) { u64 l2 = g_nm_rtl[i2], h2 = g_nm_rth[i2];   /* w60_247b: retry pieces' first snapshots too */
                      if ((l2 & ~4095ull) == p && g_nm_rths[i2] && (c5_hash((const u8 *)l2, h2 - l2) | 1) == g_nm_rths[i2] && nrr < 64) rr[nrr++] = i2; }
              ow_wb(lo, hi, 1); static u8 ob[4096]; int kept = 0; if (g_nm_wbs) mem_copy(ob, dst, nb);   /* w60_249: the bytes before our write */
              if (sn) { u64 wbb = nm_wbs_write(dst, src, sn, lo, nb, mrg, ptf, ptl, pth, ptn, &kept); nm_cnt(NM_WBW, 1); nm_cnt(NM_WBB, wbb); if (ptf) nm_cnt(NM_WXSKB, nb - wbb); }
              else if (ptf) { u64 ptwb = 0; for (u32 k2 = 0; k2 < ptn; k2++) { mem_copy(dst + (ptl[k2] - lo), src + (ptl[k2] - lo), pth[k2] - ptl[k2]); ptwb += pth[k2] - ptl[k2]; }   /* w60_248 */
                  nm_cnt(NM_WXSKB, nb - ptwb); nm_cnt(NM_WBW, 1); nm_cnt(NM_WBB, ptwb); }
              else { mem_copy(dst, src, nb); nm_cnt(NM_WBW, 1); nm_cnt(NM_WBB, nb); }
              if (g_ngf_mem_wbjournal) { hw_note(lo, nb, 6); g_nm_wbj_n++; }   /* w46_m9_15 */
              w50_nj_note(lo, lo + nb);   /* n263 NGFW: GPU bytes written back into game memory */
              { u64 hn = 0; for (u32 q2 = 0; q2 < nrb; q2++) { if (rlo[q2] == lo && rhi[q2] == hi) { if (!hn) hn = c5_hash((const u8 *)lo, hi - lo) | 1; g_nm_wbp[rb[q2]] = hn; } else g_nm_wbp[rb[q2]] = c5_hash((const u8 *)rlo[q2], rhi[q2] - rlo[q2]) | 1; } }
              for (u32 q2 = 0; q2 < nrr; q2++) g_nm_rths[rr[q2]] = c5_hash((const u8 *)g_nm_rtl[rr[q2]], g_nm_rth[rr[q2]] - g_nm_rtl[rr[q2]]) | 1;
              nm_wbs_renew(p, lo, hi, ob);   /* w60_249 */
              c5_unlock();
              if (g_nm_wbs) { nm_wbs_rebase(p, lo, hi, ob); (void)kept; ow_wbh(p); continue; } }   /* w60_249 */
            nm_wb_rebase(p); ow_wbh(p); }
#ifndef NMH_SRC   /* w46_m9_4d HOOK: not in the w45 host harness */
        if (g_ngf_stale || g_ngf_cbdump) w46_stl_wb(w.a, w.n, w.tag, wbad, ptcs);   /* w46_m9_4d HOOK (one line, --ngf-stale, dev, OFF; measurement only): entry applied (no lock held) */
#endif
        c5_lock(); g_nm_wbt++; g_nm_wbpt = w.p0 + w.np; g_nm_wbrt = w.rend; if (w.org != w.tag && g_nm_wborgn) g_nm_wborgn--;   /* w60_260 */
        if (g_ngf_p1cr) { int k = nm_slot(w.a >> NM_SH, 0);   /* w60_242 R10 */
            if (k >= 0) { if (g_nm_spq[k]) g_nm_spq[k]--;
                if (wbad) { u32 inc = g_nm_sdp[k] == dpass ? 0u : 1u; if (inc) g_nm_sdp[k] = dpass; u32 r = (g_nm_sfl[k] & 0xFFu) + inc;   /* w60_247f: once per drain pass */ if (w.tag > g_nm_swf[k]) g_nm_swf[k] = w.tag;
                    if (r > 8 || !hr || nfp >= 24) { if (!(g_nm_sfl[k] & NM_SF_PIN)) nm_cnt(NM_WBGIVEUP, 1); g_nm_sfl[k] |= NM_SF_PIN; }
                    else { g_nm_sfl[k] = (g_nm_sfl[k] & ~0xFFu) | r;
                        for (u32 q = 0; q < nfp; q++) { if (g_nm_nrt < NM_RT_N) { g_nm_rtl[g_nm_nrt] = fpl[q]; g_nm_rth[g_nm_nrt] = fph[q]; g_nm_rths[g_nm_nrt] = fhs[q]; g_nm_nrt++; if (g_nm_nrt > g_nm_hw_nrt) g_nm_hw_nrt = g_nm_nrt; nm_cnt(NM_WBRETRY, 1); } else nm_cnt(NM_WBDEFOVF, 1); }   /* w60_246: retry list */
                        g_nm_sfl[k] |= NM_SF_DEF; } }
                else { if (!ptcs && w.tag > g_nm_swb[k]) g_nm_swb[k] = w.tag;   /* w60_248 (w45): a CPU-skip is not a write-back (gc must not evict on it) */
                    if (g_nm_swf[k] && !(g_nm_sfl[k] & (NM_SF_DEF | NM_SF_PIN)) && !g_nm_spq[k]) { g_nm_swf[k] = 0; g_nm_sfl[k] &= ~0xFFu; nm_cnt(NM_WBCLR, 1); } } } }
        else if (g_ngf_mem_evict) { int k = nm_slot(w.a >> NM_SH, 0); if (k >= 0) { if (wbad) { if (w.tag > g_nm_swf[k]) g_nm_swf[k] = w.tag; } else if (w.tag > g_nm_swb[k]) g_nm_swb[k] = w.tag; } }   /* w60_236 (an entry is one span piece) */
        c5_unlock(); nent++;
    }
    g_nm_wbtk += plat_ticks() - t0;
    w50_ev(28, nent, (plat_ticks() - t0) * 1000000ull / plat_ticks_per_sec());   /* w50 TIMELINE: drain end (a = entries, b = us) */
    if (nent) { static u32 nlog; if (nlog < 12) { nlog++; say("    w60_226 wb drain: "); say_dec((i64)((plat_ticks() - t0) * 1000000 / plat_ticks_per_sec())); say(" us, entries ");
        say_dec((i64)nent); say(", VirtualQuery calls "); say_dec((i64)(g_nm_n[NM_WBVQ] - vq0)); say("\n"); } }
    if (g_ngf_mem_wbupto && nent) nr_note(NR_WB_PIECE, 0, nent, 0);
    return (u32)nent;
}
static void nm_wb_drain(void) {   /* the submit thread (and pressure): completed copies -> game memory; another drainer busy = return */
    if (g_ngf_mem != 1 || !g_ngf_mem_wb) return;
    if (__atomic_exchange_n(&g_nm_wbdl, 1, __ATOMIC_ACQUIRE)) return;
    nm_wb_drain_b(udr_marker_done(g_nr_vk));
    __atomic_store_n(&g_nm_wbdl, 0, __ATOMIC_RELEASE);
}
/* ---- w60_256 R31 (P1CR_PLAN R31; w46 P1 INTERFACE REQUEST, w46_p2p3 tree_k ngf_s4.c header; P2_DESIGN s3 / s5; NGF_RETIRE_DESIGN
   kind WB_PIECE; dev option --ngf-mem-wbupto, OFF, needs --ngf-p1cr). The write-back FIFO is the WB_PIECE queue: entries carry the
   serial (tag) of the execution that wrote them and are emitted in serial order, so 'drain exactly the pieces with tag <= v' is the
   FIFO prefix. Exclusion = today's: g_nm_wbdl (one drainer at a time) + c5_lock (FIFO, snapshots, baselines). New with the option:
   - nm_wb_drain_upto(v) from any thread (the S4 completion thread): applies pending unmaps first, then drains the prefix with
     tag <= min(v, completed serial); never waits (another drainer = 0, the caller retries); returns 1 once no entry <= v is pending.
   - the submit thread OWNS the drain (bounded wait for another drainer, counted) across its drain AND the write-tracking check, so a
     drain on another thread never writes RAM while write tracking compares RAM with its baselines (the old drain ran on the submit
     thread before that check: same order). Timeout = GATE (NM_WBHOLDTO); the check then runs as before (never skipped).
   - unmap cancel: nm_unmap_apply marks every pending piece in a released range NM_WBP_UNMAP; the drain skips it (NM_WBUNMAP) - fixes
     the P2_DESIGN s3 gap (only the snapshot hash protected a remapped page; equal bytes, e.g. zero fill, were written over).
   - own-write note nm_own_write(a, src, n): NGF's own label / data store, made under the drain ownership with the old bytes kept, then
     the write-tracking baselines and the later pending snapshots are renewed exactly as the drain does for its own writes (our store
     is not read as a CPU write by write tracking or by the write-back's CPU-wrote-last skip).
   - ring back-pressure: when a piece does not fit the host ring (not a pacing deferral), the emit waits (bounded, no lock held) for
     the oldest EMITTED serial in the FIFO (never this frame's own), drains, and retries; not placed = deferred as before (w60_228, never
     dropped under --ngf-p1cr: pieces <= intervals + spans < NM_WBD_N), counted NM_WBBPF. A pass whose wait timed out stops waiting.
     nm_wb_drain_upto(v) also answers 0 while a deferred / retry piece may hold bytes of serial <= v (they are not even copied yet):
     origin serial from the wbage ages, conservative (any deferred piece) without wbage, any retry piece.
   Option off: nm_wb_drain is the old function (same body, same exclusion), nm_wb_drain_upto drains nothing (read-only answer),
   nm_own_write is a plain copy. Native Windows code; no PS4 state, no command words, nothing from E6. */
enum { NM_WBHOLD_MS = 2000, NM_WBBP_MS = 200 };
static int nm_wb_hold(u32 max_ms) {   /* own the drain (g_nm_wbdl), bounded; caller holds NO lock. 1 = owned (release with nm_wb_unhold) */
    if (!__atomic_exchange_n(&g_nm_wbdl, 1, __ATOMIC_ACQUIRE)) return 1;
    nm_cnt(NM_WBHOLDW, 1); u64 t0 = plat_ticks(), lim = plat_ticks_per_sec() * max_ms / 1000;
    for (;;) { plat_sleep_ms(1); if (!__atomic_exchange_n(&g_nm_wbdl, 1, __ATOMIC_ACQUIRE)) return 1; if (plat_ticks() - t0 >= lim) return 0; }
}
static void nm_wb_unhold(void) { __atomic_store_n(&g_nm_wbdl, 0, __ATOMIC_RELEASE); }
static int nm_wb_def_upto_l(u32 v) {   /* under c5_lock: a deferred / retry piece whose bytes may come from serial <= v (not yet in the FIFO) */
    if (g_nm_nrt) return 1;   /* retries carry no serial: conservative */
    for (u32 i = 0; i < g_nm_nwbd; i++) { if (!g_ngf_mem_wbage) return 1;   /* without wbage a re-deferred piece takes the new pass's tag: origin unknown -> conservative */
        u32 hi = (u32)(g_nm_wbdt_[i] >> 32), lo = (u32)g_nm_wbdt_[i], o = (int)(hi - lo) < 0 ? hi : lo; if ((int)(o - v) <= 0) return 1; }
    return 0;
}
static int nm_wb_org_upto_l(u32 v) {   /* w60_260 (under c5_lock): a FIFO entry whose origin <= v (scanned only while such entries exist) */
    if (!g_nm_wborgn) return 0;
    for (u32 t = g_nm_wbt; t != g_nm_wbh; t++) { const NmWb *w = &g_nm_wb[t % NM_WB_N]; if (!w->pad && w->org != w->tag && (int)(w->org - v) <= 0) return 1; }
    return 0;
}
static int nm_wb_pend_upto_w(u32 v, u32 *why) { c5_lock(); int pend = g_nm_wbt != g_nm_wbh && (int)(g_nm_wb[g_nm_wbt % NM_WB_N].tag - v) <= 0;
    if (!pend && g_ngf_mem_wbupto) pend = nm_wb_org_upto_l(v);   /* w60_260 (w60_261: with wbupto): an F2 / re-emitted entry (tag > v) carrying bytes of serial <= v */
    int def = !pend && g_ngf_mem_wbupto && nm_wb_def_upto_l(v); c5_unlock();
    if (def) nm_cnt(NM_WBUPDEF, 1); *why = pend ? 2 : def ? 3 : 0; return pend || def; }
static int nm_wb_pend_upto(u32 v) { u32 why; return nm_wb_pend_upto_w(v, &why); }
static int nm_wb_flush(u32 v);
/* w60_260 (design s6, for w46 S4's counter split): why = 0 done, 1 BUSY (another drainer), 2 PENDING-FIFO (an entry with tag or origin
   <= v not completed / drained), 3 PENDING-DEFERRED (deferred / retry piece <= v not yet copied), 4 F2 batch emitted now (pending). */
static int nm_wb_drain_upto_why(u32 v, u32 *why) {   /* 1 = every write-back entry with tag <= v applied / accounted; 0 = some pending (not complete, or another drainer) */
    *why = 0;
    if (g_ngf_mem != 1 || !g_ngf_mem_wb) { nm_cnt(NM_WBUPNA, 1); return 1; }   /* nothing to drain (visibility n/a) */
    if (!g_ngf_mem_wbupto) { nm_cnt(NM_WBUPNA, 1); return !nm_wb_pend_upto_w(v, why); }   /* option off: the submit thread drains; read-only answer */
    nm_cnt(NM_WBUP, 1);
    c5_lock(); nm_unmap_apply(); c5_unlock();   /* unmaps the game made before now are applied before any write */
    if (__atomic_exchange_n(&g_nm_wbdl, 1, __ATOMIC_ACQUIRE)) { nm_cnt(NM_WBUPBUSY, 1); *why = 1; return 0; }
    u32 d = nr_serial_done(), lim = g_ngf_mem_wbflush || __atomic_load_n(&g_nm_wborgn, __ATOMIC_RELAXED) || (int)(v - d) > 0 ? d : v;   /* w60_262b: up to the completed serial while origin-tracked entries exist
       (a re-emitted / F2 entry's tag is > v) or with F2; otherwise the exact R31 prefix tag <= v (r31o) */
    nm_cnt(NM_WBUPE, nm_wb_drain_b(lim));
    nm_wb_unhold();
    if (nm_wb_pend_upto_w(v, why)) { nm_cnt(NM_WBUPPEND, 1); if (*why == 3 && g_ngf_mem_wbflush && nm_wb_flush(v)) *why = 4; return 0; }
    return 1;
}
static int nm_wb_drain_upto(u32 v) { u32 why; return nm_wb_drain_upto_why(v, &why); }
/* w60_260 F2: one copy-only write-back batch of the deferred / retry pieces (caller holds NO lock; never waits). 1 = a batch was appended.
   Under g_nm_exlk (try) + c5_lock in ONE section: no record submitted-but-not-executed (g_c5_nord == 0), previous batch completed, then
   BARRIER + one COPY_TO_HOST per span piece (nm_wb_put, tag s = g_nm_xser + 1, origin = the piece's A13 age) while the ring has room;
   the rest stays deferred with its age (split, never dropped); g_nm_xser = s; after c5_lock: FLUSH + MARKER(s) (still under g_nm_exlk). */
static int nm_wb_flush(u32 v) {
    if (!nm_exlk_try()) { nm_cnt(NM_F2BUSY, 1); return 0; }
    c5_lock(); g_w47_aro = 0;   /* w47 gd3: the F2 batch opens its own arena */
    if (g_w47_gda) { u64 nd = 0; for (u32 i = 0; i < g_nm_nwbd; i++) nd += (((g_nm_wbdh_[i] - 1) >> 12) - (g_nm_wbdl_[i] >> 12) + 1 + ((g_nm_wbdh_[i] - g_nm_wbdl_[i]) >> NM_SH) + 1) << 12; g_w47_ar_need = nd; }   /* w47 gd3 C4: sized from the deferred pieces */
    int go = 1;
    if (g_c5_nord) { nm_cnt(NM_F2ORD, 1); go = 0; }
    else if (g_nm_f2ser && (int)(nr_serial_done() - g_nm_f2ser) < 0) { nm_cnt(NM_F2INFL, 1); go = 0; }
    else if (!nm_wb_def_upto_l(v)) go = 0;
    if (!go) { c5_unlock(); nm_exlk_drop(); return 0; }
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }   /* every earlier command's writes before the copies */
    u32 s = g_nm_xser + 1, np = 0; u64 nb = 0; int full = 0;
    static u64 kl[NM_WBD_N], kh[NM_WBD_N], kt[NM_WBD_N]; u32 nk = 0;   /* what stays deferred */
    #define NM_F2KEEP(l_, h_, t_) do { if (nk < NM_WBD_N) { kl[nk] = (l_); kh[nk] = (h_); kt[nk] = (t_); nk++; } else nm_cnt(NM_WBDEFOVF, 1); } while (0)
    /* retries first (their pages failed once; each <= one page): whole -> first snapshot kept; clipped -> parts as deferred, origin 1 */
    u32 nrt = g_nm_nrt, krt = 0;
    for (u32 i = 0; i < nrt; i++) { u64 l = g_nm_rtl[i], hh = g_nm_rth[i], hs = g_nm_rths[i], in = 0; int whole = 0;
        for (u32 f2 = nm_iv_first(l); f2 < g_nm_niv && g_nm_ivl[f2] < hh; f2++) { u64 l2 = g_nm_ivl[f2] > l ? g_nm_ivl[f2] : l, h2 = g_nm_ivh[f2] < hh ? g_nm_ivh[f2] : hh; if (h2 <= l2) continue;
            if (l2 == l && h2 == hh) { whole = 1; in = hh - l; break; }
            in += h2 - l2; nm_cnt(NM_RTCLIP, 1); NM_F2KEEP(l2, h2, 1ull << 32 | 1); }
        if (hh - l > in) nm_cnt(NM_WBRDROP, hh - l - in);
        if (!whole) continue;
        int k = nm_slot(l >> NM_SH, 0); if (k < 0) { nm_cnt(NM_WBNOSPP, 1); nm_cnt(NM_WBNOSP, hh - l); continue; }
        g_nm_porg = 1; int ok = !full && nm_wb_put(l, hh, k, s, hs); g_nm_porg = 0;
        if (ok) { np++; nb += hh - l; } else { full = 1; g_nm_rtl[krt] = l; g_nm_rth[krt] = hh; g_nm_rths[krt] = hs; krt++; } }
    g_nm_nrt = krt;
    /* deferred pieces in list order, clipped to the written-interval list (as the emit), put per span piece */
    u32 nd = g_nm_nwbd;
    for (u32 i = 0; i < nd; i++) { u64 l = g_nm_wbdl_[i], hh = g_nm_wbdh_[i], at = g_nm_wbdt_[i], in = 0;
        u32 a1 = (u32)(at >> 32), a2 = (u32)at, o = (int)(a1 - a2) < 0 ? a1 : a2;
        for (u32 f2 = nm_iv_first(l); f2 < g_nm_niv && g_nm_ivl[f2] < hh; f2++) { u64 l2 = g_nm_ivl[f2] > l ? g_nm_ivl[f2] : l, h2 = g_nm_ivh[f2] < hh ? g_nm_ivh[f2] : hh; if (h2 <= l2) continue;
            in += h2 - l2;
            for (u64 x = l2; x < h2; ) { u64 se = ((x >> NM_SH) + 1) << NM_SH, e = h2 < se ? h2 : se;
                if (full) { NM_F2KEEP(x, h2, at); break; }   /* the rest of this part stays deferred (split) */
                int k = nm_slot(x >> NM_SH, 0); if (k < 0) { nm_cnt(NM_WBNOSPP, 1); nm_cnt(NM_WBNOSP, e - x); x = e; continue; }
                g_nm_porg = o ? o : 1; int ok = nm_wb_put(x, e, k, s, 0); g_nm_porg = 0;
                if (!ok) { full = 1; continue; }   /* (x unchanged: kept above) */
                np++; nb += e - x; x = e; } }
        if (hh - l > in) nm_cnt(NM_WBRDROP, hh - l - in); }
    #undef NM_F2KEEP
    for (u32 i = 0; i < nk; i++) { g_nm_wbdl_[i] = kl[i]; g_nm_wbdh_[i] = kh[i]; g_nm_wbdt_[i] = kt[i]; } g_nm_nwbd = nk;
    for (u32 h = 0; h < NM_MAP_N; h++) g_nm_sfl[h] &= ~(u32)NM_SF_DEF;   /* (as the emit) spans that still have deferred / retry pieces */
    for (u32 i = 0; i < g_nm_nwbd; i++) for (u64 si = g_nm_wbdl_[i] >> NM_SH; si <= (g_nm_wbdh_[i] - 1) >> NM_SH; si++) { int k2 = nm_slot(si, 0); if (k2 >= 0) g_nm_sfl[k2] |= NM_SF_DEF; }
    for (u32 i = 0; i < g_nm_nrt; i++) { int k2 = nm_slot(g_nm_rtl[i] >> NM_SH, 0); if (k2 >= 0) g_nm_sfl[k2] |= NM_SF_DEF; }
    if (g_nm_wbh - g_nm_wbt > g_nm_hw_wbq) g_nm_hw_wbq = g_nm_wbh - g_nm_wbt;
    if (np) g_nm_xser = s;   /* the batch's serial (markers stay strictly increasing in stream order: g_nm_exlk) */
    c5_unlock();
    if (np) { c5_emit_rec(UDR_OP_FLUSH, 0, 0); if (g_n280_inj) { UdrBarrier b_ = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b_, sizeof b_); g_n280_injn++; } UdrMarker m = {s}; c5_emit_rec(UDR_OP_MARKER, &m, sizeof m);
        g_nm_f2ser = s; nm_cnt(NM_F2B, 1); nm_cnt(NM_F2P, np); nm_cnt(NM_F2BY, nb); }
    else nm_cnt(NM_F2NOROOM, 1);
    nm_exlk_drop();
    return np != 0;
}
static void nm_wb_unmap_l(const u64 *va, const u64 *len, u32 stride, u32 n) {   /* under c5_lock: cancel pending pieces in the released ranges */
    for (u32 t = g_nm_wbt; t != g_nm_wbh; t++) { const NmWb *w = &g_nm_wb[t % NM_WB_N]; if (w->pad || !w->np) continue;
        u64 e = w->a + w->n; int hit = 0; for (u32 i = 0; i < n && !hit; i++) { u64 l = va[i * stride], h = l + len[i * stride]; if (len[i * stride] && l < e && w->a < h) hit = 1; }
        if (!hit) continue;
        for (u32 j = 0; j < w->np; j++) { u64 p = (w->a & ~4095ull) + ((u64)j << 12), lo = w->a > p ? w->a : p, hi = e < p + 4096 ? e : p + 4096; u32 ix = (w->p0 + j) % NM_WBP_N;
            if (g_nm_wbp[ix] == NM_WBP_UNMAP) continue;
            for (u32 i = 0; i < n; i++) { u64 l = va[i * stride], h = l + len[i * stride]; if (len[i * stride] && l < hi && lo < h) { g_nm_wbp[ix] = NM_WBP_UNMAP; nm_cnt(NM_WBUNMAPM, 1); break; } } } }
}
static void n463_lbl(u64 a, const void *src, u32 n) {   /* the label the game's SortDeferredLight waits for is being written: what do the statistics in RAM hold at this moment? */
    if (N420_REC() && g_n463_L && a == g_n463_L) {   /* n465: a label write with no new statistics landing since the previous label write */
        if (!g_n465_first && g_n465_mx == g_n465_mxprev) { u32 s_ = g_n465_stale++; if (s_ < N465_S) g_n465_sf[s_] = (u32)g_ngf_flips; }
        g_n465_first = 0; g_n465_mxprev = g_n465_mx; g_n465_lbl++; return; }
    if (g_ngf_c5_probeps != 0x87d || !g_n463_L || a != g_n463_L || !g_n463_A || !plat_readable(g_n463_A, 7168)) return;
    say("n463 LBL flip "); say_dec((i64)g_ngf_flips); say(" val "); say_dec((i64)(n >= 4 ? *(const u32 *)src : 0)); say(" n "); say_dec((i64)n); say(" wbn "); say_dec((i64)g_n463_wbn);
    say(" done "); say_dec((i64)(g_nr_vk ? udr_marker_done(g_nr_vk) : 0)); say(" earlydone "); say_dec((i64)(g_nr_vk ? udr_early_done(g_nr_vk) : 0));
    say(" h768 "); say_hex(c5_hash((const u8 *)g_n463_A, 768)); say(" us "); say_dec((i64)(plat_ticks() * 1000000ull / plat_ticks_per_sec())); say("\n");
}
static void nm_own_write(u64 a, const void *src, u32 n) {   /* NGF's own store into game memory (labels / writeData, S4); caller checked mem_ok */
    n463_lbl(a, src, n);
    if (g_w47_rc) rc_rel(a, n, 20);   /* w47 gd3d: a completion value is never written into a watched page through a fault */
    if (g_ngf_mem_wbjournal) { hw_note(a, n, 7); g_nm_wbj_n++; }   /* w46_m9_15 */
    w50_nj_note(a, a + n);   /* n263 NGFW */
    if (g_w50_ngfw && n) { c5_lock(); u32 f_ = nm_iv_first(a); u64 ob_ = 0; for (u32 v_ = f_; v_ < g_nm_niv && g_nm_ivl[v_] < a + n; v_++) { u64 l_ = g_nm_ivl[v_] > a ? g_nm_ivl[v_] : a, h_ = g_nm_ivh[v_] < a + n ? g_nm_ivh[v_] : a + n; if (h_ > l_) ob_ += h_ - l_; } c5_unlock();   /* n264 diag: NGF stores INTO GPU-written (span-resident) memory */
        if (ob_) { __atomic_add_fetch(&g_w50_owiv[0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w50_owiv[1], ob_, __ATOMIC_RELAXED); } __atomic_add_fetch(&g_w50_owiv[2], 1, __ATOMIC_RELAXED); }
    if (!g_ngf_mem_wbupto || g_ngf_mem != 1 || !g_ngf_mem_wb || !n) { mem_copy((void *)a, src, n); return; }
    nm_cnt(NM_OWNW, 1);
    int own = nm_wb_hold(NM_WBHOLD_MS); if (!own) nm_cnt(NM_OWNTO, 1);
    const u8 *s = (const u8 *)src; u8 ob[4096];
    for (u64 x = a; x < a + n; ) { u64 p = x & ~4095ull, e = a + n < p + 4096 ? a + n : p + 4096, nb = e - x;
        c5_lock(); mem_copy(ob, (const void *)x, nb); mem_copy((void *)x, s + (x - a), nb); nm_wbs_renew_t(g_nm_wbt, p, x, e, ob); c5_unlock();   /* every pending entry (none is being written) */
        if (g_nm_wbs) nm_wbs_rebase(p, x, e, ob); else nm_wb_rebase(p);
        x = e; }
    if (own) nm_wb_unhold();
}
static int nm_wb_bp_l(u64 x, u64 e, u32 tag) {   /* under c5_lock (released while waiting): 1 = the piece was put */
    if (g_nm_bpoff) return 0;
    nm_cnt(NM_WBBP, 1);
    for (int tries = 0; tries < 4; tries++) {
        u32 old = g_nm_wbt != g_nm_wbh ? g_nm_wb[g_nm_wbt % NM_WB_N].tag : 0;
        if (g_nm_wbt != g_nm_wbh && (int)(old - g_nm_xser) > 0 && g_w47_sp && old == tag) {
            if (g_w47_spf >= 32) { g_w47_spcap++; break; }   /* counted: must stay 0 in normal play */
            /* w47 gd3 C3' (user 10.67 / 10.68): the ring is full of THIS frame's own pieces (no earlier submission to wait for). Called from nm_wb_emit at the
               end of c5_execute_b, after the frame's last pass was closed (END_PASS) and its final barrier: every record of this frame is already in the
               stream, no render pass is open, so a split never cuts a pass; the next part needs no re-recorded or re-bound state (it holds only buffer
               copies, each bound by the renderer itself; render-target contents live in images, untouched by a submission boundary; the renderer's
               barrier before the copies is recorded per op). The game's command buffers are not involved (the game recorded and submitted them
               before NGF executes the frame). Split: FLUSH (submits the recorded part) + MARKER(s). Pieces already placed carry s (= xser + 1); the rest
               of the frame takes s + 1 ... up to the frame's own marker (nm_frame_done after the frame's FLUSH): never tagged past it; FIFO order kept.
               Markers stay strictly increasing (g_nm_exlk held by c5_execute). The wait below is on s, already emitted (nr_wait_k refuses a serial not
               emitted), bounded (NM_WBBP_MS; a timeout -> deferral as before, counted). */
            u32 s = ++g_nm_xser; g_w47_spf++; g_w47_spn++; g_w47_sptag = tag = g_nm_xser + 1; g_w47_aro = 0;   /* an open C4 arena belongs to part s */
            c5_unlock(); c5_emit_rec(UDR_OP_FLUSH, 0, 0); if (g_n280_inj) { UdrBarrier b_ = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b_, sizeof b_); g_n280_injn++; } { UdrMarker m = {s}; c5_emit_rec(UDR_OP_MARKER, &m, sizeof m); } c5_lock();
            continue; }
        if (g_nm_wbt == g_nm_wbh || (int)(old - g_nm_xser) > 0) break;   /* nothing older and already emitted to wait for (never this frame's own serial) */
        int w47sp = g_w47_spf != 0;   /* w47 gd3 C3': a wait inside a split frame */
        c5_unlock(); u64 w47t0 = plat_ticks(); g_w47_bpn++;   /* w47 F1c (count) */
        int ok = nr_wait_k(NR_WB_PIECE, old, NM_WBBP_MS), dr = 0;
        if (ok && nm_wb_hold(NM_WBBP_MS)) { nm_wb_drain_b(nr_serial_done()); nm_wb_unhold(); dr = 1; }
        c5_lock(); g_w47_bpt += plat_ticks() - w47t0;
        if (w47sp) { u64 dt = plat_ticks() - w47t0; g_w47_spw++; g_w47_spt += dt; if (dt > g_w47_spmax) g_w47_spmax = dt; if (!ok) g_w47_spto++; else if (!dr) g_w47_spnd++; }
        if (!ok) { g_nm_bpoff = 1; break; }   /* the GPU is behind: no more waiting in this pass (deferral as before) */
        int k = nm_slot(x >> NM_SH, 0); if (k < 0) break;
        if (nm_wb_put(x, e, k, tag, 0)) { nm_cnt(NM_WBBPOK, 1); return 1; } }
    nm_cnt(NM_WBBPF, 1); return 0;
}
static void nm_split(u32 k) {   /* submit thread, no lock held: execute records [0, k), wait for them, release what they used */
    g_nm_spl[0]++; g_nm_spl[1] += k;
    if (k) c5_split_exec(k);
    u64 t0 = plat_ticks(), lim = plat_ticks_per_sec() * 20;
    while ((int)(udr_marker_done(g_nr_vk) - __atomic_load_n(&g_nm_xser, __ATOMIC_ACQUIRE)) < 0) {
        if (plat_ticks() - t0 > lim) { say("  n614 FATAL: the GPU did not complete the split segment in 20 s\n"); plat_exit(79); }
        plat_sleep_ms(1); }
    nm_ring_check();
    nm_wb_drain();
    c5_lock(); u64 g0 = g_nm_n[NM_GCSP]; nm_span_gc_m(2); u64 rel = g_nm_n[NM_GCSP] - g0; c5_unlock();
    if (OW_CAP()) g_ow_capser++;
    g_nm_spl[2] += plat_ticks() - t0;
    if (g_nm_spl[0] <= 40 || !(g_nm_spl[0] & 255)) { say("  n614 SPLIT "); say_dec((i64)g_nm_spl[0]); say(" flip "); say_dec((i64)g_c5_fl); say(": records executed early "); say_dec(k); say(", spans released "); say_dec((i64)rel);
        say(", early records total "); say_dec((i64)g_nm_spl[1]); say(", wait total ms "); say_dec((i64)(g_nm_spl[2] * 1000 / plat_ticks_per_sec())); say("\n"); }
}
static void nm_submit(u32 k0, u32 k1) {
    g_nm_shift = 0;
    if (g_ngf_mem != 1 || !g_nm_ba || k0 >= k1) return;
    g_nm_subser++;   /* n265 DDSUB */
    w50_lu_build(k0, k1);   /* n267 LASTSUB */
    u64 t0_ = g_w50_sp ? __builtin_ia32_rdtsc() : 0;
    c5_lock(); nm_unmap_apply(); c5_unlock();   /* w60_203 (P1c) */
    int wbhold = 0; if (g_ngf_mem_wbupto && g_ngf_mem_wb) { wbhold = nm_wb_hold(NM_WBHOLD_MS); if (!wbhold) nm_cnt(NM_WBHOLDTO, 1); }   /* w60_256 R31: own the drain across drain + checks */
    if (wbhold) nm_wb_drain_b(udr_marker_done(g_nr_vk)); else
    nm_wb_drain();   /* w60_221 (P1d): before the write-tracking check (its baselines are renewed by our writes) */
    W50_SP(8);
    if (g_ngf_mem_ramchk) nm_ramchk(g_c5_x[g_c5_ord[k0] - 1].ep);   /* w60_205 diagnostic */
    if (g_ngf_mem_wt) nm_wt_check(g_c5_x[g_c5_ord[k0] - 1].ep);   /* w60_207: write-tracking subscriber */
    w50_rm_check();   /* w50 RMIR (no-op when off) */
    r3_check();   /* n486 */ r3_ck_begin(k0); if (g_r3_vf && !k0 && R3_CT()) r3_drive();   /* n603 test */
    if (OW_CAP()) { if (g_w50_rm) g_ow_capser = g_w50_rmser; else if (__atomic_exchange_n(&g_w50_rmnew, 0, __ATOMIC_ACQ_REL)) g_ow_capser++; }   /* n482: one capture batch per game submit call / partial execution */
    W50_SP(9);
    if (wbhold) nm_wb_unhold();
    if (g_ngf_retire) nr_retire_poll(NR_POLL_SUBMIT);   /* w60_256: contract rule 3 (b), once per submission (no lock held) */
    { static u64 cdep = ~0ull; u64 ep = g_c5_x[g_c5_ord[k0] - 1].ep; if (g_ngf_mem_capdiag && ep != cdep) { cdep = ep; nm_cd_line(g_nm_xser); } }   /* w60_255 capdiag: one line per epoch, before its gc */
    { static u64 gep = ~0ull; u64 ep = g_c5_x[g_c5_ord[k0] - 1].ep; if (g_ngf_mem_gc && ep != gep) { gep = ep; if (g_r3_vf) nr_room_wait(1u << 16); c5_lock(); nm_span_gc(); c5_unlock(); } }   /* w60_222 */
    if (g_ngf_p1cr && k0 == 0) { c5_lock(); nm_compact(); c5_unlock(); }   /* w60_242 R9; w60_243 (review H1): only while no record is resolved but not executed (its
                                                                            orphan copies then run before every record that can use the moved spans) */
    W50_SP(10);
    if (g_ngf_p1cr) g_nm_tsub = GetCurrentThreadId();
    u64 t0 = plat_ticks();
    for (u32 k = k0; k < k1; k++) {
        NgfX *X = &g_c5_x[g_c5_ord[k] - 1];
        if ((u64)X->ep < g_c5_fep || X->nmd) continue;
        if (g_w50_el && k < g_w50_elfw) for (u32 j = 0; j < X->nb; j++) if (g_nm_ba[X->b0 + j] && (g_nm_bl[X->b0 + j] >> 31)) { w50_el_fwset(k); break; }   /* w50 EARLYLBL: first record with a written span binding */
        if (g_pt_on) { g_w50_curk = k;
            if (!(g_ngf_p1cr && OW_R3() && g_ngf_s3) || X->nb > NM_SPL_NB) { nm_pt_rec(X); continue; }   /* w60_248 (c) span tables */
            static UdrBinding sb[NM_SPL_NB]; static u64 ssrc[NM_SPL_NB]; static u32 ssrn[NM_SPL_NB]; NgfX sx = *X;   /* n614: what a failed attempt may change */
            for (u32 j = 0; j < sx.nb; j++) { sb[j] = g_c5_b[sx.b0 + j]; ssrc[j] = g_c5_bsrc[sx.b0 + j]; ssrn[j] = g_c5_bsrn[sx.b0 + j]; }
            u32 tries = 0;
            for (;;) { g_nm_canretry = 1; g_nm_retry = 0; nm_pt_rec(X); g_nm_canretry = 0;
                if (!g_nm_retry) break;
                if (tries == 3) { say("  n614 FATAL: flip "); say_dec((i64)g_c5_fl); say(" record needs more kept memory than the budget holds even when empty (bindings "); say_dec(sx.nb); say("). Nothing is discarded: the run ends here.\n"); plat_exit(79); }
                *X = sx; for (u32 j = 0; j < sx.nb; j++) { g_c5_b[sx.b0 + j] = sb[j]; g_c5_bsrc[sx.b0 + j] = ssrc[j]; g_c5_bsrn[sx.b0 + j] = ssrn[j]; }
                r3_ck_forget(k);
                if (nm_grow()) continue;
                if (tries >= 2 && nm_grow_need()) continue;   /* n641: two flushes did not make room - the record needs the memory */
                nm_split(k); k1 -= k; g_nm_shift += k; k = 0; g_w50_curk = 0; tries++; }
            if (tries) g_nm_spl[3]++;
            continue; }
        u32 t[64]; h_memset(t, 0, sizeof t); int anyb = 0, drop = 0; u32 bj = ~0u;
        nm_cnt(NM_SUBR, 1);
        for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j; UdrBinding *b = &g_c5_b[i];
            u64 a = g_nm_ba[i];
            if (!a) { if (b->binding == G2S_BIAS_BINDING && b->type == UDR_BIND_STORAGE_BUFFER) bj = j; continue; }
            u64 n = g_nm_bl[i] & 0x7FFFFFFFu; int wr = (g_nm_bl[i] >> 31) != 0; u64 bo = 0, br = 0; u32 bz = 0;
            nm_cnt(NM_SUBB, 1);
#ifndef NMH_SRC   /* w46_m9_4d HOOK: not in the w45 host harness (ngf_stale.c is part of the game build only) */
            if (g_ngf_stale) w46_stl_bind(k + 1, X->kind, X->ps, X->ep, a, n, wr);   /* w46_m9_4d HOOK (one line, --ngf-stale, dev, OFF; measurement only) */
#endif
            int bov = 0;
            if (nm_bind_i(&X->ncpb, X->cpb0, X->cpbn, a, n, wr, &bo, &br, &bz, &bov)) {
                if (b->type == UDR_BIND_UNIFORM_BUFFER) {   /* w60_242 R6 (p1cr only): GPU-written memory -> the record's own aligned copy, in order before it */
                    u64 b4u = (n + 3) & ~3ull, dso = c5_circ_take(b4u); int okc = 0;   /* w60_243 (review M1): a private slice, never the shared c5_copy slot */
                    if (dso != ~0ull) { c5_lock(); okc = nm_xcp_l(&X->ncpb, X->cpb0, X->cpbn, bo + bz, dso, b4u); c5_unlock(); }
                    if (!okc) { nm_cnt(NM_RSTF, 1); drop = 1; break; } b->id = g_c5_ring; b->offset = dso; g_c5_bsrc[i] = 0; g_c5_bsrn[i] = 0; nm_cnt(NM_RSTU, 1); continue; }
                b->id = g_c5_ring; b->offset = bo; b->range = br; g_c5_bsrc[i] = 0; g_c5_bsrn[i] = 0;   /* (w47 HOSTIMPORT: b->id named too - an in-place binding moves to the ring) served by the span: no RAM re-copy into the old copy */
                if (bz && b->binding < G2S_BIAS_BINDING) { t[b->binding] = bz; anyb = 1; }
                if (wr) c5_wr_note(a, n, bo + bz);
            } else if (g_ngf_p1cr && (wr || bov)) { nm_cnt(NM_OVB, 1); drop = 1; break;   /* w60_242 R2 / R6: never a permanent copy, never a stale RAM read */
            } else if (wr) {   /* not served: the per-binding copy as without --ngf-mem (seeded from RAM, kept for the window) */
                u32 why = 0; u64 off = c5_copy(a, n, &why, 1);
                if (off == ~0ull) { drop = 1; break; }
                b->id = g_c5_ring; b->offset = off; b->range = (n + 3) & ~3ull; c5_wr_note(a, n, off); nm_cnt(NM_WFB, 1);
            }
        }
        if (!drop && g_ngf_p1cr && X->ibase && X->ibytes && X->kind <= 2) {   /* w60_242 R6: index data inside GPU-written memory */
            u64 bo = 0, br = 0; u32 bz = 0; int iov = 0;
            if (!(X->ibase & 3)) { if (nm_bind_i(&X->ncpb, X->cpb0, X->cpbn, X->ibase, X->ibytes, 0, &bo, &br, &bz, &iov)) {
                    u64 b4i = ((u64)X->ibytes + 3) & ~3ull, dsi = c5_circ_take(b4i); int okc = 0;   /* w60_243 (review M1) */
                    if (dsi != ~0ull) { c5_lock(); okc = nm_xcp_l(&X->ncpb, X->cpb0, X->cpbn, bo + bz, dsi, b4i); c5_unlock(); }
                    if (okc) { X->ioff = dsi; X->w47ib = 0; nm_cnt(NM_RSTU, 1); } else { nm_cnt(NM_RSTF, 1); drop = 1; } }   /* (w47 IMMUT: w47ib = 0 - the copy is in the ring) */
                else if (iov) { nm_cnt(NM_OVB, 1); drop = 1; } }
            else if (nsh_rd_ok(X->ibase, X->ibytes) && nm_ovl(X->ibase, X->ibytes)) nm_cnt(NM_RSTALE, 1); }
        if (!drop && anyb) { u64 off = bj == ~0u ? ~0ull : nm_tb_get(t); if (off == ~0ull) drop = 1; else g_c5_b[X->b0 + bj].offset = off; }
        if (drop) { X->nmd = 1; nm_cnt(NM_DROP, 1); }
    }
    __atomic_add_fetch(&g_nm_tk, plat_ticks() - t0, __ATOMIC_RELAXED);
    W50_SP(11);
}
static void nm_wb_final(void) {   /* w60_228: the window is over - wait (bounded, 3 s) for the last frames' copies and write them back */
    if (g_ngf_mem != 1 || !g_ngf_mem_wb || !g_ngf_mem_wb2) return;
    u64 t0 = plat_ticks(), lim = plat_ticks_per_sec() * 3; u32 h0 = g_nm_wbt;
    for (;;) { nm_wb_drain(); c5_lock(); int left = g_nm_wbt != g_nm_wbh; c5_unlock(); if (!left) break; if (plat_ticks() - t0 > lim) break; plat_sleep_ms(1); }
    nm_cnt(NM_WBFINW, g_nm_wbt - h0); c5_lock(); nm_cnt(NM_WBFINLEFT, g_nm_wbh - g_nm_wbt); c5_unlock();
}
static void c5_say_reasons(void);
static u64 nm_r31_hard(void) { return nr_hard() + g_nm_n[NM_WBUPORD] + g_nm_n[NM_WBHOLDTO] + g_nm_n[NM_OWNTO] + g_nm_n[NM_CFBAD]; }   /* w60_256: GATE (0 without the options) */
static const char *nm_ff_check(u64 *val) {   /* w60_246: the definitive P1c-R gate counters, in gate-line order */
    u64 v;
    if ((v = g_nm_n[NM_DROP])) { *val = v; return "records dropped"; }
    if ((v = g_nm_n[NM_UMOV] + g_nm_n[NM_WTFULL] + g_nm_n[NM_WBDEFOVF] + g_nm_n[NM_PCF] + g_nm_n[NM_RETF] + g_nm_n[NM_WBNOSPP] + g_nm_n[NM_WTCOVF])) { *val = v; return "silent losses"; }
    if ((v = g_nm_n[NM_RSTALE])) { *val = v; return "stale-risk reads"; }
    if ((v = g_nm_n[NM_WBGIVEUP])) { *val = v; return "write-back given up"; }
    if ((v = g_nm_n[NM_ORPH])) { *val = v; return "orphans"; }
    if ((v = g_p1cr_wrnc)) { *val = v; return "written bindings refused at record time"; }
    if ((v = g_nm_n[NM_WBROLOSS])) { *val = v; return "write-back bytes changed by the GPU on a non-writable page"; }
    if ((v = g_nm_n[NM_WBSELF])) { *val = v; return "write-back pieces skipped as CPU-written with no CPU write seen (wbself)"; }   /* w60_248 */
    if ((v = g_nm_n[NM_WXOVFL])) { *val = v; return "wext writes beyond the mapped extent after learning"; }   /* w60_248 */
    if ((v = g_nm_n[NM_PTTBF])) { *val = v; return "span table not placed (circular ring full / table too big)"; }   /* w60_248 */
    if ((v = g_nm_n[NM_PTFXNP])) { *val = v; return "span table not placed after the table slab and the bounded wait (ptfix)"; }   /* w60_253 R27 */
    if ((v = g_c5_n[C5R_P1REGSKIP])) { *val = v; return "P1REGSKIP"; }
    if ((v = nm_r31_hard())) { *val = v; return "w60_256 retire / R31 hard failures"; }
    if ((v = g_c5_n[C5R_P1ORDF])) { *val = v; return "P1ORDF"; }
    if ((v = g_c5_n[C5R_P1DQF])) { *val = v; return "P1DQF"; }
    return 0;
}
/* w60_255 P1C-CAP step 1 (--ngf-mem-capdiag): the per-epoch line (s = executed frames) and the trace file. Never under c5_lock while printing. */
static void nm_cd_line(u32 s) {
    if (!g_ngf_mem_capdiag) return;
    if (g_nm_cdfbn && !g_nm_cdfbp) { g_nm_cdfbp = 1; say(g_nm_cdfb); }
    g_nm_cdlines++; if (g_nm_cdlines > 300 && g_nm_cdlines % 10) return;
    static u64 pv[24]; u64 cv[24]; NmCdC c; u32 d;
    c5_lock(); nm_cd_cls(&c); d = udr_marker_done(g_nr_vk); nm_cd_ev(9, c.live, c.gw, c.gwb);
    cv[0] = g_nm_cdal_top; cv[1] = g_nm_cdal_re; cv[2] = g_nm_cdfr[0]; cv[3] = g_nm_cdfr[1]; cv[4] = g_nm_cdfr[2]; cv[5] = g_nm_n[NM_PRESS]; cv[6] = g_nm_cdpr_tk;
    cv[7] = g_nm_cdfail; for (u32 i = 0; i < 6; i++) cv[8 + i] = g_nm_cdask[i]; cv[14] = g_nm_n[NM_UPB]; cv[15] = g_nm_n[NM_SUBR]; cv[16] = g_nm_n[NM_DROP];
    cv[17] = g_nm_n[NM_RWAIT] + g_nm_n[NM_RWTO]; cv[18] = g_nm_n[NM_MOVE] + g_nm_n[NM_CMPSP]; cv[19] = g_nm_n[NM_PRESSEV];
    u64 wbq = g_nm_wbh - g_nm_wbt, wbd = g_nm_nwbd, ep = g_c5_ep;
    c5_unlock();
    u64 dv[24]; for (u32 i = 0; i < 20; i++) { dv[i] = cv[i] - pv[i]; pv[i] = cv[i]; }
    say("    CAPDIAG ep "); say_dec((i64)ep); say(" x "); say_dec((i64)s); say(" done "); say_dec((i64)d); say(" top "); say_dec((i64)(c.top >> 10)); say(" live "); say_dec((i64)c.live);
    say(" gw "); say_dec((i64)c.gw); say("/"); say_dec((i64)(c.gwb >> 10)); say("K cpu "); say_dec((i64)c.cpu); say(" use0/1/2/3-5/6+ ");
    for (u32 i = 0; i < 5; i++) { if (i) say("/"); say_dec((i64)c.ag[i]); } say(" wage "); for (u32 i = 0; i < 6; i++) { if (i) say("/"); say_dec((i64)c.wa[i]); }
    say(" keep yg/pr/nt/nwb/wf/pin/q/rel "); for (u32 i = 0; i < 8; i++) { if (i) say("/"); say_dec((i64)c.why[i]); }
    say(" slots "); say_dec((i64)c.rdy); say("/"); say_dec((i64)c.pend); say("/"); say_dec((i64)c.big);
    say(" | alloc "); say_dec((i64)dv[0]); say("+"); say_dec((i64)dv[1]); say(" rel "); say_dec((i64)dv[2]); say("/"); say_dec((i64)dv[3]); say("/"); say_dec((i64)dv[4]);
    say(" press "); say_dec((i64)dv[5]); say("/"); say_dec((i64)(dv[6] * 1000 / plat_ticks_per_sec())); say("ms ev "); say_dec((i64)dv[19]); say(" fail "); say_dec((i64)dv[7]);
    say(" ask "); for (u32 i = 0; i < 6; i++) { if (i) say("/"); say_dec((i64)dv[8 + i]); } say(" upK "); say_dec((i64)(dv[14] >> 10)); say(" rec "); say_dec((i64)dv[15]);
    say(" drop "); say_dec((i64)dv[16]); say(" rw "); say_dec((i64)dv[17]); say(" mv "); say_dec((i64)dv[18]); say(" wbq "); say_dec((i64)wbq); say(" wbd "); say_dec((i64)wbd); say("\n");
}
static void nm_cd_write(void) {   /* window end: the trace -> Logs\captures\capdiag_trace.csv (host test: capdiag_trace.csv) */
    if (!g_ngf_mem_capdiag || !g_nm_cdev) return;
    say("    w60_255 capdiag: trace events "); say_dec((i64)g_nm_ncdev); say(" (lost, buffer full "); say_dec((i64)g_nm_cdovf); say("), failures "); say_dec((i64)g_nm_cdfail);
    say(", pressure "); say_dec((i64)g_nm_cdpr_n); say(" (max "); say_dec((i64)(g_nm_cdpr_mx * 1000 / plat_ticks_per_sec())); say(" ms), CAPDIAG lines "); say_dec((i64)g_nm_cdlines); say(" -> capdiag_trace.csv\n");
#ifdef NM_SRC_TAG
    FILE *f = fopen(getenv("NMH_CD_TRACE") ? getenv("NMH_CD_TRACE") : "capdiag_trace.csv", "w"); if (!f) return;
    fputs("k,ep,xs,sl,si,x\n", f);
    for (u32 i = 0; i < g_nm_ncdev; i++) { const NmCdEv *e = &g_nm_cdev[i]; fprintf(f, "%u,%u,%u,%u,%llu,%llu\n", e->k, e->ep, e->xs, e->sl, (unsigned long long)e->si, (unsigned long long)e->x); }
    fclose(f);
#else
    void *f = cap_open("capdiag_trace.csv"); if (!f) return;
    static char buf[1 << 16]; u32 n = 0; const char *hd = "k,ep,xs,sl,si,x\n"; while (*hd) buf[n++] = *hd++;
    for (u32 i = 0; i < g_nm_ncdev; i++) { const NmCdEv *e = &g_nm_cdev[i]; u64 v[6] = {e->k, e->ep, e->xs, e->sl, e->si, e->x};
        for (u32 j = 0; j < 6; j++) { char b[24]; int m = 0; u64 q = v[j]; do { b[m++] = (char)('0' + q % 10); q /= 10; } while (q); while (m) buf[n++] = b[--m]; buf[n++] = j < 5 ? ',' : '\n'; }
        if (n > sizeof buf - 160) { plat_write_bin(f, buf, n); n = 0; } }
    if (n) plat_write_bin(f, buf, n); plat_close(f);
#endif
}
/* w60_263: every pool in one line (capacity / high-water / demand / refusals / waits, MB or counts); NMSOAK (soak = 1) and the exit report.
   kept: spans in use + asks at failures; circular: in-flight + refused ask; bulk: cache (a miss copies into the circular part, not a loss);
   host write-back ring: bytes in flight (the CPU snapshot ring mirrors it); span tables: slab (ptfix) waits / not placed. */
static void nm_pool_say(int soak) {
#ifdef NM_HAVE_C5POOL
    u64 circ = g_ngf_c5_bulk ? g_c5_circ0 - C5_BULK : g_c5_circ0;
#endif
    say(soak ? " pool kept " : "    w60_263 POOLS (cap / high-water / demand peak, MB; refusals; waits): kept "); say_dec((i64)(C5_PERMR >> 20)); say("/"); say_dec((i64)(g_nm_hw_top >> 20)); say("/"); say_dec((i64)(g_nm_kdem >> 20));
    say(soak ? "/f" : " fail "); say_dec((i64)g_nm_kfail); say(soak ? "/pr" : " pressure "); say_dec((i64)g_nm_n[NM_PRESS]);
#ifdef NM_HAVE_C5POOL
    say(soak ? " circ " : " | circular "); say_dec((i64)(circ >> 20)); say("/"); say_dec((i64)(g_c5_cpeak >> 20)); say("/"); say_dec((i64)(g_c5_cdem >> 20));
#endif
#ifdef NM_HAVE_C5POOL
    say(soak ? "/r" : " draws not recorded "); say_dec((i64)g_nm_n[NM_RFLOST]); say(soak ? "/w" : " waits "); say_dec((i64)g_nm_n[NM_RFXW]);
#endif
#ifdef NM_HAVE_C5POOL
    say(soak ? " bulk " : " | bulk "); say_dec((i64)(g_ngf_c5_bulk ? C5_BULK >> 20 : 0)); say("/"); say_dec((i64)(g_c5_bkpeak >> 20)); say(soak ? "/m" : " no free block (cache miss) "); say_dec((i64)g_c5_n[C5R_BKFULL]);
#endif
    say(soak ? " hring " : " | host write-back ring "); say_dec((i64)(NM_HRING >> 20)); say("/"); say_dec((i64)(g_nm_hw_hr >> 20));
    say(soak ? "/d" : " deferred pieces "); say_dec((i64)g_nm_n[NM_WBDEF]); say(soak ? "/bp" : " back-pressure waits "); say_dec((i64)g_nm_n[NM_WBBP]); say(soak ? "/bpf" : " (not placed "); say_dec((i64)g_nm_n[NM_WBBPF]); if (!soak) say(")");
    say(soak ? " snap " : " | CPU snapshot ring "); say_dec((i64)(g_nm_wbs ? NM_HRING >> 20 : 0)); say("/"); say_dec((i64)(g_nm_wbs ? g_nm_hw_hr >> 20 : 0));
#ifdef NM_HAVE_C5POOL
    { udr_u64 hu[16], hb[16]; udr_u32 dl = 0; int nh = g_nr_vk ? udr_vram_heaps(g_nr_vk, 16, hu, hb, &dl) : 0;   /* w60_264: VK_EXT_memory_budget per heap, MB use/budget, d = device-local */
      say(soak ? " vram" : " | VRAM per heap (VK_EXT_memory_budget, MB use/budget, d = device-local):");
      if (!nh) say(" n/a");
      for (int i = 0; i < nh; i++) { say(" h"); say_dec((i64)i); if (dl >> i & 1) say("d"); say(" "); say_dec((i64)(hu[i] >> 20)); say("/"); say_dec((i64)(hb[i] >> 20)); } }
#endif
    say(soak ? " tbl " : " | span tables: slab waits "); say_dec((i64)g_nm_n[NM_PTFXW]); say(soak ? "/" : " not placed "); say_dec((i64)(g_nm_n[NM_PTFXNP] + g_nm_n[NM_PTTBFR] + g_nm_n[NM_PTTBFW] + g_nm_n[NM_PTTBFP]));
    if (!soak) say("\n");
}
static void nm_soak(u32 s) {
    if (g_ngf_mem_capdiag) { c5_lock(); nm_cd_ev(8, 0, 0, udr_marker_done(g_nr_vk)); c5_unlock(); }   /* w60_255 capdiag */
    if (g_ngf_p1cr) pt_gt_poll();   /* w60_248 */
    if (g_ngf_p1cr) {   /* w60_242 R11: high-water marks every frame, a soak line every 100 executed frames */
        u64 ffv = 0; const char *ff = (g_ngf_failfast && !g_nm_ffdone) ? nm_ff_check(&ffv) : 0;
        if (ff && __atomic_exchange_n(&g_nm_ffdone, 1, __ATOMIC_ACQ_REL)) ff = 0;
        c5_lock(); u32 d = udr_marker_done(g_nr_vk); u64 rdy = 0, run = 0, big = 0;
        if (g_nm_niv > g_nm_hw_iv) g_nm_hw_iv = g_nm_niv; { u64 cq = (u32)(g_nm_ncp - g_nm_cpt); if (cq > g_nm_hw_cp) g_nm_hw_cp = cq; }
        if (g_nm_nspan > g_nm_hw_sp) g_nm_hw_sp = g_nm_nspan; if (g_c5_perm > g_nm_hw_top) g_nm_hw_top = g_c5_perm;
        int line = s % 100 == 0 || ff != 0; if (line) for (u64 sl = 0; sl < NM_SLOTSR; sl++) { if (nm_fr_ok(sl, d)) { rdy++; if (++run > big) big = run; } else run = 0; }
        u64 v[16] = {g_c5_ep, g_nm_nspan, g_c5_perm >> 10, rdy, big, g_nm_niv, (u32)(g_nm_ncp - g_nm_cpt), g_nm_ntb, g_nm_npb, g_nm_wbh - g_nm_wbt, g_nm_nwbd, 0, 0, 0, 0, 0};
        c5_unlock();
        if (line) { v[11] = g_nm_n[NM_DROP]; v[12] = g_nm_n[NM_UMOV] + g_nm_n[NM_WTFULL] + g_nm_n[NM_WBDEFOVF] + g_nm_n[NM_PCF] + g_nm_n[NM_RETF] + g_nm_n[NM_WBNOSPP] + g_nm_n[NM_WTCOVF] + g_nm_n[NM_WBGIVEUP];
            v[13] = g_nm_n[NM_RSTALE]; v[14] = g_nm_n[NM_PRESSEV]; v[15] = g_nm_n[NM_CMPSP];
            static const char *const nm_[16] = {"NMSOAK ep ", " live ", " top ", " rdy ", " bigrun ", " iv ", " cp ", " tb ", " pb ", " wbq ", " wbd ", " drops ", " silent ", " stale ", " evp ", " cmp "};
            say("    "); for (u32 i = 0; i < 16; i++) { say(nm_[i]); say_dec((i64)v[i]); } say(" xser "); say_dec((i64)s); say(" done "); say_dec((i64)d); say(" wrnc "); say_dec((i64)g_p1cr_wrnc); say(" wbself "); say_dec((i64)g_nm_n[NM_WBSELF]); say(" wbselfc "); say_dec((i64)g_nm_n[NM_WBSELFC]); say(" wbwtold "); say_dec((i64)g_nm_n[NM_WBWTOLD]); say(" e6gw "); say_dec((i64)g_nm_n[NM_WBE6GW]);   /* w60_251: wbselfc / wbwtold (user telemetry) */
            say(" pbpk "); say_dec((i64)g_nm_hw_pbin); say(" wtf "); say_dec((i64)g_nm_n[NM_WTFA]); say("/"); say_dec((i64)g_nm_n[NM_WTFB]); say("/"); say_dec((i64)g_nm_n[NM_WTFC]); say("/"); say_dec((i64)g_nm_n[NM_WTFD]); say("/"); say_dec((i64)g_nm_n[NM_WTCOVF]);   /* w60_252 R26 instrument: peak keys in a check, NM_WTFULL sites A/B/C/D + cut dropped */
            if (g_ngf_mem_wtrecl) { say(" wtrecl "); say_dec((i64)g_nm_n[NM_WTRECL]); say("/"); say_dec((i64)g_nm_n[NM_WTODP]); say("/"); say_dec((i64)g_nm_n[NM_WTCONS]); say("/"); say_dec((i64)g_nm_n[NM_WTCLF]); }   /* w60_252 R26: reclaimed / on-demand prunes / conservative / cut flushes */
            if (g_ngf_mem_wbage) { say(" wbage "); say_dec((i64)g_nm_n[NM_WBAGE2]); say("/"); say_dec((i64)g_nm_n[NM_WBAGE]); say("/"); say_dec((i64)g_nm_n[NM_WBAGEOLD]); say(" pace "); say_dec((i64)g_nm_n[NM_WBPACE]); }   /* w60_251 A13 */
            if (g_pt_on) { say(" pttbf "); say_dec((i64)g_nm_n[NM_PTTBFR]); say("/"); say_dec((i64)g_nm_n[NM_PTTBFW]); say("/"); say_dec((i64)g_nm_n[NM_PTTBFP]);   /* w60_253 R27: NM_PTTBF by site (ring full / MAXW / put) */
                if (g_ngf_mem_ptfix) { say(" ptfix "); say_dec((i64)g_nm_n[NM_PTFXS]); say("/"); say_dec((i64)g_nm_n[NM_PTFXW]); say("/"); say_dec((i64)g_nm_n[NM_PTFXNP]); } }   /* slab tables / waits / not placed */
            say(" r29 wbp "); say_dec((i64)g_nm_hw_wbp); say(" nrt "); say_dec((i64)g_nm_hw_nrt);   /* w60_254 R29: high-water marks (piece hashes / retry list / extent queue / extent slots / tess-GS slots per flip) */
            if (g_pt_wx) { say(" wq "); say_dec((i64)g_pt_hw_wq); say(" wxs "); say_dec((i64)pt_wx_inuse()); say("/"); say_dec((i64)g_pt_hw_wxs); }
            say(" tud "); say_dec((i64)g_nm_tudhw); say("/"); say_dec((i64)g_nm_n[NM_TUDLIVE]); say("/"); say_dec((i64)g_nm_n[NM_TUDWRAP]); say(" wsovf "); say_dec((i64)g_nm_n[NM_WSOVF]); say("/"); say_dec((i64)g_nm_n[NM_WSCLR]);
            say(" wbct "); say_dec((i64)g_nm_n[NM_WBCT]); say(" wxrbf "); say_dec((i64)g_nm_n[NM_WXRBF]);
            nm_pool_say(1);   /* w60_263 */
            say(" rf "); say_dec((i64)g_nm_n[NM_RFWIN]); say("/"); say_dec((i64)g_nm_n[NM_RFLOST]); say(" rfa "); say_dec((i64)(g_nm_n[NM_RFASK] >> 20));   /* w60_264: MB asked at refusals */   /* w60_254 R30: draws not recorded (circular part full): in the window / whole run */
            if (g_ngf_c5_ringfix) { say(" rfx "); say_dec((i64)g_nm_n[NM_RFXADV]); say("/"); say_dec((i64)g_nm_n[NM_RFXW]); say("/"); say_dec((i64)g_nm_n[NM_RFXOK]); }   /* early moves / waits / retaken */
            if (g_ngf_mem_wbupto) { say(" wbup "); say_dec((i64)g_nm_n[NM_WBUP]); say("/"); say_dec((i64)g_nm_n[NM_WBUPE]); say("/"); say_dec((i64)g_nm_n[NM_WBUPBUSY]); say("/"); say_dec((i64)g_nm_n[NM_WBHOLDW]);
                say(" wbunmap "); say_dec((i64)g_nm_n[NM_WBUNMAP]); say(" wbbp "); say_dec((i64)g_nm_n[NM_WBBP]); say("/"); say_dec((i64)g_nm_n[NM_WBBPF]); say(" own "); say_dec((i64)g_nm_n[NM_OWNW]); }   /* w60_256 R31 */
            if (g_ngf_retire) nr_soak();   /* w60_256: pending / waits / hard failures */
            pt_gt_soak();   /* w60_250 e6gw */ say("\n"); }   /* w60_248 */
        if (ff) { say("  w60_246 FAIL-FAST (--ngf-failfast): first non-zero gate counter: "); say(ff); say(" = "); say_dec((i64)ffv); say(" at flip ep "); say_dec((i64)g_c5_ep);
            say(", executed frame "); say_dec((i64)s); say(", process flip "); say_dec((i64)g_flips); say(" - full report follows\n");
            c5_say_reasons();
            say("  w60_246 FAIL-FAST: run stopped at the first definitive failure - exit code 79 (a gate failure, not a crash)\n>>> stopping: fail-fast gate\n");
#ifndef NMH_SRC   /* w46_m9_3 HOOK: not in the w45 host harness (nm_harness.h defines NMH_SRC; it has no w46 exit blocks) */
            w46_ff_reports();   /* w46_m9_3 HOOK (one line, coordinator 6 Dec): S4 / S3 / NGF-only R4 proof / NGF frame log also on fail-fast (ngf_only_chk.c) */
#endif
            plat_exit(79); } }
}
static void nm_report(void) {
    ow_report(1);   /* n480 */
    if (!g_c5_fatal) nm_wb_final();   /* w60_259 F5: no write-back into game RAM after a crash / fatal stop */
    nm_cd_write();   /* w60_255 capdiag */
    if (!g_ngf_mem) return;
    say(g_ngf_mem == 2 ? "  NGF P1a memory (--ngf-mem-bias-only: bias tables only, NO spans - measurement):\n" : "  NGF P1a memory (--ngf-mem: buffers by game address, spans + byte bias):\n");
    for (u32 r = 0; r < NM_N; r++) { say("    "); say_dec((i64)g_nm_n[r]); say("  "); say(g_nm_nm[r]); say("\n"); }
    say("    spans in use "); say_dec((i64)g_nm_nspan); say(", written intervals "); say_dec((i64)g_nm_niv); say(", bias tables "); say_dec((i64)g_nm_ntb);
    say(", kept region used "); say_dec((i64)(g_c5_perm >> 10)); say(" KB of "); say_dec((i64)(C5_PERMR >> 10)); say(" KB (spans in use ");
    say_dec((i64)((u64)g_nm_nspan * NM_SPAN >> 10)); say(" KB, GPU-written ranges "); { u64 wb = 0; for (u32 i = 0; i < g_nm_niv; i++) wb += g_nm_ivh[i] - g_nm_ivl[i]; say_dec((i64)(wb >> 10)); } say(" KB)\n");
    nm_pool_say(0);   /* w60_263 */
    if (g_nm_nmvlog) { say("    first moves (game span index: range s0-s1 -> moved cluster u0-u1 + headroom h):\n");
        for (u32 i = 0; i < g_nm_nmvlog; i++) { say("      "); say_hex(g_nm_mvlog[i].s0); say("-"); say_hex(g_nm_mvlog[i].s1); say(" -> "); say_hex(g_nm_mvlog[i].u0); say("-"); say_hex(g_nm_mvlog[i].u1); say(g_nm_mvlog[i].h >> 63 ? " + below " : " + "); say_dec((i64)(g_nm_mvlog[i].h & ~(1ull << 63))); say("\n"); } }
    if (g_nm_nrlog) { say("    w60_205 ramchk: first ranges whose RAM changed under GPU ownership (base, bytes, kind 6/7 = E6, 0 = CPU, flip):\n");
        for (u32 i = 0; i < g_nm_nrlog; i++) { say("      "); say_hex(g_nm_rlog[i][0]); say(" "); say_dec((i64)g_nm_rlog[i][1]); say(" kind "); say_dec((i64)g_nm_rlog[i][2]); say(" flip "); say_dec((i64)g_nm_rlog[i][3]); say("\n"); } }
    say("    retired spans waiting "); say_dec((i64)g_nm_nfr); say(", frame markers emitted "); say_dec((i64)g_nm_xser); say(", completed on the GPU "); say_dec((i64)udr_marker_done(g_nr_vk)); say("\n");
    { u64 vu = 0, vb = 0; say("    VRAM (VK_EXT_memory_budget, this process, device-local heaps; w60_203 P1c): ");   /* P1c gate: memory within budget */
      if (udr_vram_usage(g_nr_vk, &vu, &vb) && vb) { say_dec((i64)(vu >> 20)); say(" MB used of "); say_dec((i64)(vb >> 20)); say(" MB budget ("); say_dec((i64)(vu * 100 / vb));
          say(" %); kept region "); say_dec((i64)(C5_PERMR >> 20)); say(" MB = "); say_dec((i64)((u64)C5_PERMR * 1000 / vb)); say(" per mille of the budget"); }
      else say("not available (extension absent)"); say("\n"); }
    say("    CPU time in the memory management (recording + submit threads, all calls): "); say_dec((i64)(g_nm_tk * 1000000 / plat_ticks_per_sec())); say(" us\n");
    if (g_nsh_bias_full) { say("    pipelines without room for the bias binding: "); say_dec((i64)g_nsh_bias_full); say("\n"); }
    if (g_ngf_mem_wb) { say("    w60_221 write-back: copies still pending at exit "); say_dec((i64)(g_nm_wbh - g_nm_wbt)); say(", host ring "); say(udr_host_ring(g_nr_vk) ? "made" : "not made");
        say(", CPU time (emit + drain) "); say_dec((i64)(g_nm_wbtk * 1000000 / plat_ticks_per_sec())); say(" us\n"); }
    if (g_ngf_mem_fit) { say("    w60_237 fit (--ngf-mem-fit): whole-run allocations "); say_dec((i64)g_nm_fit_runs); say(", top spans reclaimed "); say_dec((i64)g_nm_fit_top);
        say(", whole-run allocations without room "); say_dec((i64)g_nm_fit_fail); say(", kept top at exit "); say_dec((i64)(g_c5_perm >> 10)); say(" KB, retired spans free "); say_dec((i64)g_nm_nfr); say("\n"); }
    if (g_ngf_p1cr) { say("    w60_242 P1c-R (--ngf-p1cr): high-water - spans "); say_dec((i64)g_nm_hw_sp); say(", kept top KB "); say_dec((i64)(g_nm_hw_top >> 10)); say(", intervals "); say_dec((i64)g_nm_hw_iv);
        say(" / "); say_dec((i64)NM_IVCAP); say(", copy ring "); say_dec((i64)g_nm_hw_cp); say(" / "); say_dec((i64)NM_CP_N); say(", bias tables "); say_dec((i64)g_nm_hw_tb); say(" / "); say_dec((i64)NM_TBS_N);
        say(", baselines "); say_dec((i64)g_nm_hw_pb); say(" / "); say_dec((i64)(NM_PB_N / 2)); say(", write-back queue "); say_dec((i64)g_nm_hw_wbq); say(" / "); say_dec((i64)NM_WB_N); say(", deferred "); say_dec((i64)g_nm_hw_wbd); say(" / "); say_dec((i64)NM_WBD_N); say("\n");
        say("    w60_242 P1c-R GATE: records dropped "); say_dec((i64)g_nm_n[NM_DROP]); say(", silent losses "); say_dec((i64)(g_nm_n[NM_UMOV] + g_nm_n[NM_WTFULL] + g_nm_n[NM_WBDEFOVF] + g_nm_n[NM_PCF] + g_nm_n[NM_RETF] + g_nm_n[NM_WBNOSPP] + g_nm_n[NM_WTCOVF]));
        say(", stale-risk reads "); say_dec((i64)g_nm_n[NM_RSTALE]); say(", write-back given up "); say_dec((i64)g_nm_n[NM_WBGIVEUP]); say(", orphans "); say_dec((i64)g_nm_n[NM_ORPH]);
        say(", written bindings refused at record time "); say_dec((i64)g_p1cr_wrnc);
        say(", span tables not placed (of the drops) "); say_dec((i64)g_nm_n[NM_PTTBF]); say(" (ptfix not placed "); say_dec((i64)g_nm_n[NM_PTFXNP]); say(")");   /* w60_253 R27 */
        say(" | wbself "); say_dec((i64)g_nm_n[NM_WBSELF]); say(" wbselfc "); say_dec((i64)g_nm_n[NM_WBSELFC]); say(" wbwtold "); say_dec((i64)g_nm_n[NM_WBWTOLD]);   /* w60_251: telemetry on the exit gate line (wbself is also a gate counter; wbselfc / wbwtold are detail) */
        say(" wbct "); say_dec((i64)g_nm_n[NM_WBCT]);   /* w60_254 R29: write-back 'cannot tell' (treated as seen: a wbself could hide here) */
        say(" | R30 ring-full draws not recorded in window "); say_dec((i64)g_nm_n[NM_RFWIN]); say(" (run "); say_dec((i64)g_nm_n[NM_RFLOST]); say(")");   /* w60_254 R30 (C5 circular part full at record time) */
        if (g_ngf_retire || g_ngf_mem_wbupto) { say(" | w60_256 retire / R31 hard failures "); say_dec((i64)nm_r31_hard()); }
        if (g_ngf_mem_capfix) { say(" | w60_257 capfix alloc failures "); say_dec((i64)g_nm_n[NM_CFFAIL]); say(" used<=2ep GW at failure max "); say_dec((i64)(g_nm_cf_rubmax >> 20));
            say(" MB (STOP >120 MB: "); say_dec((i64)g_nm_n[NM_CFSTOP]); say(")"); }   /* w60_257 (only with the option) */   /* only with the options (off: the line is unchanged) */
        say(g_ngf_mem_wb ? "\n" : " (WARNING: --ngf-mem-wb not set: GPU-written spans can never be released)\n");
        if (g_ngf_mem_wbage) { say("    w60_251 A13 write-back order (--ngf-mem-wbage): T1 stable ranges "); say_dec((i64)g_nm_n[NM_WBAGE2]); say(", T2 cold ranges "); say_dec((i64)g_nm_n[NM_WBAGE]); say(", T3 hot ranges deferred >= "); say_dec((i64)NM_WBAGE_MAX); say(" passes "); say_dec((i64)g_nm_n[NM_WBAGEOLD]);
            say(", pieces deferred by pacing (1 / "); say_dec((i64)g_nm_wbpace); say(" of the ring per pass) "); say_dec((i64)g_nm_n[NM_WBPACE]);
            say(", deferred pieces appended out of order "); say_dec((i64)g_nm_n[NM_WBDEFX]); say(", deferred high-water "); say_dec((i64)g_nm_hw_wbd); say("\n"); }
        say("    w60_243 P1c-R detail: stale-risk reads by other binding types "); say_dec((i64)g_nm_n[NM_RSTNB]); say(", baselines over cap "); say_dec((i64)g_nm_n[NM_PBCAP]);
        say(", deferred write-back bytes no longer GPU-written (dropped) "); say_dec((i64)g_nm_n[NM_WBRDROP]); say(", retries with first snapshot "); say_dec((i64)g_nm_n[NM_RSUSE]);
        say(", compaction spans skipped "); say_dec((i64)g_nm_n[NM_CMPSKIP]); say(", pressure skipped (unfixable) "); say_dec((i64)g_nm_n[NM_PRSKIP]);
        say(", flips on another thread than submit "); say_dec((i64)g_nm_n[NM_THRX]); say("\n");
        say("    n492 BASELINES: slots now "); say_dec((i64)NM_PB_N); say(", grown "); say_dec((i64)g_nm_pbgr); say(" times, UNRESOLVED pieces (kept GPU-owned, ledger L) "); say_dec((i64)g_nm_pbunk); say(OW_GROW() ? " (growth on)\n" : " (fixed table)\n");
        say("    w60_252 R26 write tracking: baselines peak inside a check "); say_dec((i64)g_nm_hw_pbin); say(" / "); say_dec((i64)(NM_PB_N / 2)); say(", NM_WTFULL by site A (dirty, no slot) "); say_dec((i64)g_nm_n[NM_WTFA]);
        say(", B (new range, no slot) "); say_dec((i64)g_nm_n[NM_WTFB]); say(", C (prune cap / re-insert) "); say_dec((i64)g_nm_n[NM_WTFC]); say(", D (word cut list full) "); say_dec((i64)g_nm_n[NM_WTFD]);
        say(", cuts dropped (cut list full, uncounted before) "); say_dec((i64)g_nm_n[NM_WTCOVF]); say(", dead keys at prunes: outside every range "); say_dec((i64)g_nm_n[NM_PBPR]);
        say(", no baseline "); say_dec((i64)g_nm_n[NM_PBDZ]); say(", inside a range but not a piece start "); say_dec((i64)g_nm_n[NM_PBDI]);
        say(g_ngf_mem_wtrecl ? " | --ngf-mem-wtrecl: keys reclaimed at once " : " | (--ngf-mem-wtrecl off) reclaimed "); say_dec((i64)g_nm_n[NM_WTRECL]); say(", on-demand prunes "); say_dec((i64)g_nm_n[NM_WTODP]);
        say(", handled conservatively (no baseline, CPU bytes win; not silent) "); say_dec((i64)g_nm_n[NM_WTCONS]); say(", cut-list flushes "); say_dec((i64)g_nm_n[NM_WTCLF]); say("\n");
        say("    w60_246 P1c-R write-back: pieces with no span "); say_dec((i64)g_nm_n[NM_WBNOSPP]); say(" ("); say_dec((i64)g_nm_n[NM_WBNOSP]); say(" bytes)");
        say(", written ranges of never-executed records skipped "); say_dec((i64)g_nm_n[NM_WBSKDROP]); say(", non-writable / module pieces unchanged by the GPU "); say_dec((i64)g_nm_n[NM_WBROSAME]);
        say(", CHANGED by the GPU (loss) "); say_dec((i64)g_nm_n[NM_WBROLOSS]); say(", retries superseded "); say_dec((i64)g_nm_n[NM_RTSUP]); say(", clipped "); say_dec((i64)g_nm_n[NM_RTCLIP]);
        say(", CPU-written skips with no CPU write seen (wbself) "); say_dec((i64)g_nm_n[NM_WBSELF]); say(" (of them E6 wrote the 64 KB page, not exact "); say_dec((i64)g_nm_n[NM_WBSELFC]);
        say("), changed by E6's GPU writes into RAM (e6gw, E6 coexistence) "); say_dec((i64)g_nm_n[NM_WBE6GW]); say(", CPU writes seen only by a check older than the last 4 "); say_dec((i64)g_nm_n[NM_WBWTOLD]); say("\n");   /* w60_248 / w60_250 */
        pt_report();
        say("    w60_254 R29 capacity: write-back piece hashes high-water "); say_dec((i64)g_nm_hw_wbp); say(" / "); say_dec((i64)NM_WBP_N); say(", retry list "); say_dec((i64)g_nm_hw_nrt); say(" / "); say_dec((i64)NM_RT_N);
        say(", extent queue "); say_dec((i64)g_pt_hw_wq); say(" / "); say_dec((i64)PT_WQ_N); say(", extent slots in use (sampled) "); say_dec((i64)pt_wx_inuse()); say(" (high-water "); say_dec((i64)g_pt_hw_wxs); say(") / "); say_dec((i64)PT_WX_N);
        say(", extent read-backs not possible (diagnostic) "); say_dec((i64)g_nm_n[NM_WXRBF]); say("; tess / GS user-data slots in one flip high-water "); say_dec((i64)g_nm_tudhw); say(" / 4096, live-slot reuse ");
        say_dec((i64)g_nm_n[NM_TUDLIVE]); say(", slots beyond 4096 in a flip "); say_dec((i64)g_nm_n[NM_TUDWRAP]); say("; wbself page table: generations not recorded "); say_dec((i64)g_nm_n[NM_WSOVF]);
        say(", cleared early "); say_dec((i64)g_nm_n[NM_WSCLR]); say(", write-back 'cannot tell' "); say_dec((i64)g_nm_n[NM_WBCT]); say(" (from the table "); say_dec((i64)g_nm_n[NM_WBCTO]); say(")\n");
        nm_rf_report();
        if (g_ngf_mem_wbupto) { say("    w60_256 R31 (--ngf-mem-wbupto): drain_upto calls "); say_dec((i64)g_nm_n[NM_WBUP]); say(", entries drained by it "); say_dec((i64)g_nm_n[NM_WBUPE]);
            say(", busy (another drainer) "); say_dec((i64)g_nm_n[NM_WBUPBUSY]); say(", returned pending "); say_dec((i64)g_nm_n[NM_WBUPPEND]); say(", out of tag order "); say_dec((i64)g_nm_n[NM_WBUPORD]);
            say(" | submit-thread waits for another drainer "); say_dec((i64)g_nm_n[NM_WBHOLDW]); say(", timed out "); say_dec((i64)g_nm_n[NM_WBHOLDTO]);
            say(" | unmap: pieces cancelled "); say_dec((i64)g_nm_n[NM_WBUNMAPM]); say(", skipped at drain "); say_dec((i64)g_nm_n[NM_WBUNMAP]);
            say(", pending for deferred / retry pieces "); say_dec((i64)g_nm_n[NM_WBUPDEF]);
            say(" | ring back-pressure "); say_dec((i64)g_nm_n[NM_WBBP]); say(" (placed "); say_dec((i64)g_nm_n[NM_WBBPOK]); say(", deferred "); say_dec((i64)g_nm_n[NM_WBBPF]);
            say(") | own writes "); say_dec((i64)g_nm_n[NM_OWNW]); say(" (without ownership "); say_dec((i64)g_nm_n[NM_OWNTO]); say(")\n"); } }
    if (g_nm_n[NM_UMOV]) { say("    w60_257 NM_UMOV (GPU-written list dropped whole) "); say_dec((i64)g_nm_n[NM_UMOV]); say(": unmap queue overflow "); say_dec((i64)g_nm_n[NM_UMOVQ]);
        say(", interval split with the list full "); say_dec((i64)g_nm_n[NM_UMOVS]); say(" | first: site "); say_dec((i64)g_nm_umov1[0]); say(" intervals "); say_dec((i64)g_nm_umov1[1]);
        say(" o/n "); say_dec((i64)g_nm_umov1[2]); say(" ep "); say_dec((i64)g_nm_umov1[3]); say(" xser "); say_dec((i64)g_nm_umov1[4]); say(" cut caller "); say_dec((i64)g_nm_umov1[5]); say("\n"); }
    if (g_ngf_mem_capfix) { say("    w60_257 capfix (--ngf-mem-capfix): slots via SPAN_SLOT "); say_dec((i64)g_nm_n[NM_CFQ]); say(" (released "); say_dec((i64)g_nm_n[NM_CFREL]);
        say(", refused at cap -> old path "); say_dec((i64)g_nm_n[NM_CFQF]); say(", bad releases "); say_dec((i64)g_nm_n[NM_CFBAD]); say(") | cold pieces first "); say_dec((i64)g_nm_n[NM_CFCOLD]);
        say(" ("); say_dec((i64)(g_nm_n[NM_CFCOLDB] >> 20)); say(" MB; pacing exempt "); say_dec((i64)g_nm_n[NM_CFPACEX]); say("), emit lag frames avg x100 ");
        say_dec((i64)(g_nm_n[NM_CFLAGN] ? g_nm_n[NM_CFLAGS] * 100 / g_nm_n[NM_CFLAGN] : 0)); say(" max "); say_dec((i64)g_nm_cf_lagmax);
        say(" | pressure: cold spans write-back incomplete after gc sum "); say_dec((i64)g_nm_n[NM_CFNWB]); say(" max "); say_dec((i64)g_nm_cf_nwbmax);
        say(" | alloc failures "); say_dec((i64)g_nm_n[NM_CFFAIL]); say(", GPU-written bytes used within 2 epochs at failure: last "); say_dec((i64)(g_nm_cf_rublast >> 10));
        say(" KB max "); say_dec((i64)(g_nm_cf_rubmax >> 10)); say(" KB, over 120 MB "); say_dec((i64)g_nm_n[NM_CFSTOP]); say("\n"); }
    if (g_ngf_retire || g_ngf_mem_wbupto) nr_report();   /* w60_256 */
    say("    w60_258 wbcold: "); say(g_ngf_mem_wbcold ? "ON" : "off"); say(" | emit passes "); say_dec((i64)g_nm_emn); say(", emit us total "); say_dec((i64)(g_nm_emtk * 1000000 / plat_ticks_per_sec()));
    say(" (per pass "); say_dec((i64)(g_nm_emn ? g_nm_emtk * 1000000 / plat_ticks_per_sec() / g_nm_emn : 0)); say(")");
    if (g_ngf_mem_wbcold) { say(" | cold pieces "); say_dec((i64)g_nm_n[NM_WCP]); say(" ("); say_dec((i64)(g_nm_n[NM_WCB] >> 20)); say(" MB, overdue "); say_dec((i64)g_nm_n[NM_WCO]);
        say("), copies without use refresh "); say_dec((i64)g_nm_n[NM_WCSU]); }
    say("\n");
    if (g_ngf_mem_wbjournal) { say("    w46 WBJOURNAL (--ngf-mem-wbjournal, dev, w46_m9_15, measurement only): ACTIVE - NGF writes into game memory journalled for --watch-heap "); say_dec((i64)g_nm_wbj_n); say("\n"); }
    say("    w60_259 F1 wbnopace: "); say(g_ngf_mem_wbnopace ? "ON" : "off"); say(" (passes without the share "); say_dec((i64)g_nm_n[NM_NPPASS]); say(", deferred by pacing "); say_dec((i64)g_nm_n[NM_WBPACE]);
    say(") | F4 umbig: "); say(g_ngf_mem_umbig ? "ON" : "off"); say(" (queue "); say_dec(g_ngf_mem_umbig ? NM_UM_BIG : g_ngf_p1cr ? NM_UM_N : 256); say(", merged "); say_dec((i64)g_nm_n[NM_UMMRG]); say(", written-interval list "); say_dec((i64)NM_IVCAP); say(", split-site drops "); say_dec((i64)g_nm_n[NM_UMOVS]);
    say(", overflows NM_UMOV "); say_dec((i64)g_nm_n[NM_UMOV]); say(") | F5 crash-path sections skipped "); say_dec((i64)g_nm_n[NM_C5TRYF]); say("\n");
    say("    w60_261 origin tracking: "); say(g_ngf_mem_wbupto ? "ON (wbupto)" : "off"); say("\n");
    say("    w60_260 F2 wbflush: "); say(g_ngf_mem_wbflush ? "ON" : "off"); say(" (batches "); say_dec((i64)g_nm_n[NM_F2B]); say(", pieces "); say_dec((i64)g_nm_n[NM_F2P]); say(", MB "); say_dec((i64)(g_nm_n[NM_F2BY] >> 20));
    say("; not emitted: frame executing "); say_dec((i64)g_nm_n[NM_F2BUSY]); say(", records unexecuted "); say_dec((i64)g_nm_n[NM_F2ORD]); say(", previous in flight "); say_dec((i64)g_nm_n[NM_F2INFL]); say(", ring full "); say_dec((i64)g_nm_n[NM_F2NOROOM]);
    say("; executions that waited "); say_dec((i64)g_nm_n[NM_F2XW]); say(", origin-tracked entries "); say_dec((i64)g_nm_n[NM_F2ORG]); say(", deferred overflow NM_WBDEFOVF "); say_dec((i64)g_nm_n[NM_WBDEFOVF]); say(")\n");
    if (g_ngf_mem_lasttag) { say("    w60_241 last-use tag (--ngf-mem-lasttag): gc retirements "); say_dec((i64)g_nm_lt_n); say(", tagged with an older frame than the current "); say_dec((i64)g_nm_lt_old); say("\n"); }
    if (g_ngf_mem_fit && g_nm_nfl) { say("    w60_238 span-allocation failures (first "); say_dec((i64)g_nm_nfl); say(", more "); say_dec((i64)g_nm_fl_more);
        say("): epoch, bytes asked (spans), written, kept top KB, retired / ready spans, largest ready run, live spans\n");
        for (u32 i = 0; i < g_nm_nfl; i++) { say("      ep "); say_dec((i64)g_nm_fl[i].ep); say(" bytes "); say_dec((i64)g_nm_fl[i].bytes); say(" ("); say_dec((i64)((g_nm_fl[i].bytes + NM_SPAN - 1) >> NM_SH));
            say(" spans) wr "); say_dec((i64)g_nm_fl[i].wr); say(" top "); say_dec((i64)(g_nm_fl[i].top >> 10)); say(" free "); say_dec((i64)g_nm_fl[i].nfr); say(" / "); say_dec((i64)g_nm_fl[i].rdy);
            say(" largest run "); say_dec((i64)g_nm_fl[i].big); say(" live "); say_dec((i64)g_nm_fl[i].live); say("\n"); } }
    if (g_ngf_mem_evict) { say("    w60_236 evict (--ngf-mem-evict): GPU-written spans released after write-back "); say_dec((i64)g_nm_ev_sp); say(", GPU-written bytes released ");
        say_dec((i64)g_nm_ev_b); say(", checks of held spans unused 6 flips (per gc pass) "); say_dec((i64)g_nm_ev_cand); say(", skipped (interval list near full) "); say_dec((i64)g_nm_ev_skip);
        say(g_ngf_mem_wb ? "\n" : " (write-back OFF: nothing can be released)\n"); }
    /* w60_232: the write-tracking service report moved to e3_platform.h wts_report (end summary: E6-only runs print it too) */
}
