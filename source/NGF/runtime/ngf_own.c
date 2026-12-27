/* ngf_own.c - n480 (experiment, 25 Dec 2026, agent OWNER; user request 25 Dec 08:23): UNIFIED RESOURCE OWNERSHIP, stage 1 =
   MEASURE THE MISCLASSIFICATION (switch --ngf-c5-probe-ps 0x8d0; nothing is decided, the default path is untouched).
   Every range NGF claims as GPU-written (nm_iv_add at the two binding sites) is remembered with its writer (shader, kind),
   mapped and declared size and flips; every 4 KB page of a claim remembers whether a write-back ever found GPU-changed bytes
   there. At the two take-back points of nm_wt_check ("changed by the CPU", NM_WTCUT) each cut piece is attributed: claim,
   age of the claim, inside the game's per-frame dynamic ring (device +0x1080 / +0x1100, both parities), page ever changed by
   the GPU (write-back evidence), write-back wrote the page this or the previous flip, version-map write count of the page.
   Also counted, by path: pieces without a baseline (owners.md 3b.1), changed pieces kept (3b.2), texture lookups on memory
   claimed by a buffer / written as an image / target of this flip's GPU copies (3a.2, pool moves), buffer reads at an image
   base (3a.1). Native bookkeeping only. */
/* n492 (on n363): 0x8e0 = 0x8d1 + GROUND's 0x869 rule (hair-depth aliases reseeded per flip, forwards pending from the previous flip dropped; DIAGNOSIS of defect B);
   0x8e1 = 0x8d5 (R3 + verify) with the write-tracking baseline table STARTED at 1,024 slots (growth on); 0x8e2 = 0x8d5 with that table FIXED at 1,024 slots (growth forbidden: the
   "unknown" rule is exercised); 0x8e3 = 0x8d1 + the growing table; 0x8e4 = 0x8d5 WITHOUT the generation rule (identity = address + place, as n486-n490);
   0x8e6 = the RMIR mirror (leave --ngf-mem-rmir in) + the declared-size rule only, for a run with --ngf-mem-rmir-cat 63 (evidence, no candidate);
   0x8e5 = 0x8d5 + INJECTED faults: 20 pages after a re-placement are marked resident without their upload (test of the GPU-side check: it must report them). The growing table is also on in 0x8d4 / 0x8d5 / 0x8e0. User direction 25 Dec 16:29: no capacity failure. */
static u64 ow_ps(void) { u64 v = g_ngf_c5_probeps; return v == 0x8e7 || v == 0x8e8 ? 0x8d4 : v == 0x8e0 || v == 0x8e3 ? 0x8d1 : v == 0x8e1 || v == 0x8e2 || v == 0x8e4 || v == 0x8e5 || v == 0x8e9 || v == 0x8ec || v == 0x8ea || v == 0x8ed || v == 0x8eb ? 0x8d5 : v; }
/* n606: 0x8ea = 0x8e5 under CAPACITY PRESSURE (test): span map 4,096 slots (2,048 spans; normal 32,768 slots) and a forced "write-tracking marks lost" full reset every 200 flips */
#define R3_INJ() (g_ngf_c5_probeps == 0x8e5 || g_ngf_c5_probeps == 0x8e9 || g_ngf_c5_probeps == 0x8ec || (g_ngf_c5_probeps == 0x8ea || g_ngf_c5_probeps == 0x8ed) || g_ngf_c5_probeps == 0x8eb)
#define R3_CT() (g_ngf_c5_probeps == 0x8e9 || g_ngf_c5_probeps == 0x8ec)   /* n608: 0x8ec = 0x8e9 + all textures watched + larger check budget + place provenance of every GPU-owned read */   /* n603: controlled relocation / reuse / ownership transitions (test) */
#define OW_GROW() (g_ngf_c5_probeps == 0x8d4 || g_ngf_c5_probeps == 0x8d5 || (g_ngf_c5_probeps >= 0x8e0 && g_ngf_c5_probeps <= 0x8e5) || g_ngf_c5_probeps == 0x8e9 || g_ngf_c5_probeps == 0x8ec || (g_ngf_c5_probeps == 0x8ea || g_ngf_c5_probeps == 0x8ed) || g_ngf_c5_probeps == 0x8eb || g_ngf_c5_probeps == 0x8e7 || g_ngf_c5_probeps == 0x8e8)
enum { OW_TOP = 20 }; static u32 g_ow_cn = 1u << 15, g_ow_pn = 1u << 20; static u32 *g_ow_nsn;   /* n494: both tables double when 3/4 full or a probe run is full (0x8e1 starts them at 256 / 1,024) */
#define OW_CN g_ow_cn
#define OW_PN g_ow_pn
typedef struct { u64 a, sh, cutb, cutb_ring, cutb_never, cutb_wbnear, cutb_age0, cutb_age2, cutb_old, cutb_mapw, wbsame, wbchg, wbcpu; u32 n, nd, f0, fl, ncl, cutn, cutfl, cutflips; u8 kind, live; } OwC;
typedef struct { u64 key, wh; u32 ci, wbfl; u8 fl; } OwP;   /* wh: hash of the whole page right after NGF's last write-back into it */   /* fl: 1 GPU changed the page (write-back wrote it), 2 write-back found it unchanged, 4 cut once */
static OwC *g_ow_c; static OwP *g_ow_p; static volatile u32 g_ow_lk; static u32 g_ow_nc, g_ow_np, g_ow_off, g_ow_said;
static const NgfX *g_ow_X; static u64 g_ow_nd;
static u64 g_ow_t[64]; static u64 g_ow_rb[2], g_ow_rl[2], g_ow_rfl = ~0ull;
static int w10_gpuw(u64 base);
static u32 g_ow_fl[8], g_ow_flmin[2] = {~0u, ~0u}, g_ow_fln;   /* n484: pieces taken back in this flip by owner class (GROUND: hair dissolve) */
static int ow_vm_wn(u64 a);   /* ngf_mem.c, after the map: write count of the page (-1 = the map does not know the block) */
/* n482 switches: 0x8d0 measurement | 0x8d2 rule (a) | 0x8d8 OWNER CAPTURE (the RMIR replacement, step R1) | 0x8d9 capture + rule (a).
   OWNER CAPTURE: every read-only storage binding by pointer (<= 16 MB) is left uncopied at the draw call - whether RMIR is on or off, no category mask, no volatile
   rule, no span budget. Inside the game's submit call, in command order: memory NGF holds as GPU-written -> the span path (GPU bytes in GPU order); everything else is
   CPU-owned -> its bytes are read from game memory NOW into a ring slice, once per (address, size) and execution batch. No state survives the batch: nothing can be
   stale, the mirror (VALID pages, write-tracking client 2) is not used. Correct first; keeping unwritten pages on the GPU is the later speed step (R2). */
/* n483: 0x8d3 = rule (a) + (a2) the same test on the path WITH a baseline + (r) THE RING RULE; 0x8da = capture + all three rules.
   (r): the game's per-frame dynamic ring is CPU memory by construction (buffers.md). A write binding there (seen: ShadowConstants 35,840 bytes bound writable by
   compute shader 0x24f31a700) makes NGF hold CPU ring memory as GPU-written. A claim inside the ring never outlives its frame: at the first check of every flip,
   before any binding of the new frame is resolved, every GPU-written interval inside either ring is released. */
/* n484 (on the n420 base): 0x8db = 0x8d0 + the light record; 0x8dc = 0x8da + the light record */
#define OW_RA() (ow_ps() == 0x8df || ow_ps() == 0x8d1 || ow_ps() == 0x8d6 || ow_ps() == 0x8d7 || ow_ps() == 0x8d4 || ow_ps() == 0x8d5 || ow_ps() == 0x8d2 || ow_ps() == 0x8d3 || ow_ps() == 0x8d9 || ow_ps() == 0x8da || ow_ps() >= 0x8dc)
#define OW_RR() (ow_ps() == 0x8d4 || ow_ps() == 0x8d5 || ow_ps() == 0x8d3 || ow_ps() == 0x8da || ow_ps() >= 0x8dc)
#define OW_CAP() (ow_ps() == 0x8df || ow_ps() == 0x8d1 || ow_ps() == 0x8d6 || ow_ps() == 0x8d7 || ow_ps() == 0x8d4 || ow_ps() == 0x8d5 || ow_ps() == 0x8d8 || ow_ps() == 0x8d9 || ow_ps() == 0x8da || ow_ps() == 0x8dc || ow_ps() == 0x8dd || ow_ps() == 0x8de)
/* n485 R2 (0x8dd; 0x8de = with the light record; BOTH NEED the span page cache alive = run WITH --ngf-mem-rmir in the option set): the decision is the owner's, the storage for
   STATIC CPU memory is the span page cache (a page stays on the GPU until the write watch reports a write - the part of the mirror that RMIR VERIFY proved exact, 78 M page
   uses, 0 mismatches). CPU memory inside the game's per-frame ring is never cached and never queried: it is new every frame, so it is uploaded once per batch as in R1.
   GPU-owned memory: spans, as in R1. No category mask, no volatile rule, no span budget, no draw-call copy. Without --ngf-mem-rmir the switch behaves as R1 (0x8da). */
/* n486 R3 (0x8d4; 0x8d5 = R3 + byte-level verify; ONLY with RMIR OFF: "--ngf-accepted-minus --ngf-mem-rmir"): THE INDEPENDENT PAGE STORE (code: ngf_mem.c "n486 R3").
   R1 + rules a / a2 / r, and static CPU memory (not in the game's ring, not overlapping a GPU-written interval) stays GPU-resident per 4 KB page in the kept-region spans with the
   store's OWN state: valid bits, span stamps, write-tracking client 2 (free when RMIR is off), upload queue, barrier. No RMIR function is executed. A page loses its place when
   the write watch reports a write, when its span moved, when the range is unmapped, and when a GPU-written interval is added or removed over it (r3_inval). */
#define OW_R3() ((ow_ps() == 0x8d4 || ow_ps() == 0x8d5) && !g_w50_rm)
#define OW_R3V() (ow_ps() == 0x8d5)
/* n492: the state of the page store, one entry per mapped 64 KB span (user direction 25 Dec 16:58). A page is valid only while ALL of these are unchanged: the address (key), the game's allocation
   generation (ag), the store's placement (place so + placement generation pg), the owner (every added / removed GPU-written interval clears the page: r3_inval) and the content (the write watch
   reports a write: page cleared). rs = why the page was last invalidated: 1 its place held other bytes before (re-placed), 2 allocation released, 4 owner change, 32 first use of a place. */
typedef struct { u64 key, so, pg, ag; u32 c; u16 v; u8 rs[16]; u32 ph[16]; } R3S;
static R3S g_r3s[NM_MAP_MAX]; static u32 g_r3_sub, g_r3_vf, g_r3_curk;
static u32 g_ow_r3q; static void r3_inval(u64 lo, u64 hi);
#define OW_R2() ((ow_ps() == 0x8dd || ow_ps() == 0x8de) && g_w50_rm)
enum { OW_MN = 1 << 13 };
typedef struct { u64 a, so; u32 n, ser; } OwM; static OwM g_ow_m[OW_MN]; static u32 g_ow_capser = 1; static u64 g_ow_cc[12]; static u32 g_w50_rm;
static u64 ow_cap_get(u64 a, u32 n) { OwM *m = &g_ow_m[(u32)(((a ^ (u64)n * 0x9E3779B97F4A7C15ull) * 0xC2B2AE3D27D4EB4Full) >> 44) & (OW_MN - 1)]; return m->a == a && m->n == n && m->ser == g_ow_capser ? m->so : ~0ull; }
static void ow_cap_put(u64 a, u32 n, u64 so) { OwM *m = &g_ow_m[(u32)(((a ^ (u64)n * 0x9E3779B97F4A7C15ull) * 0xC2B2AE3D27D4EB4Full) >> 44) & (OW_MN - 1)]; m->a = a; m->n = n; m->so = so; m->ser = g_ow_capser; }
/* n488 ORACLE (0x8d6 = R1 exactly as 0x8d9 + the compare; 0x8d7 = R1 + per-draw memory keeps the draw-call copy). GROUND 25 Dec: R1 (everything read at the submit)
   shows the hair faults again, plain RMIR off (a copy per draw call) does not. The real oracle is therefore the plain per-draw path: at the draw call the bytes of every
   binding left to the submit are hashed (first 64 KB); when R1 reads that binding inside the submit call the hash is taken again. A difference = this binding's memory
   was rewritten between ITS draw call and the submit, so "read at the submit" gives it another draw's bytes. Counted by class: inside a constant-engine dump destination,
   inside the game's ring, compute / graphics, size; the shaders and sizes with most differences are listed. */
/* n489 (0x8d1 = R1 + DECLARED SIZE): the oracle found 0 differences in 34.2 M CPU-owned bindings (w09a), so R1's CPU side equals the plain per-draw path. What differs is
   the size of a marked binding: ngf_c5.c records cw->nl = bytes (the RAM copy size, capped at 16 MB) for a binding left to the submit, where the plain path records nbytes
   (= the declared size for a read-only binding above 16 MB of GPU-written memory, w47ro). A marked reader of the hair Fragments (165.9 MB) / Links (82.9 MB) lists is
   therefore bound to the first 16 MB only - with the mirror and with R1 alike. 0x8d1 records the declared size for those; a CPU-owned read stays capped at 16 MB. */
/* n490: the declared-size rule is part of R3 as well (0x8d4 / 0x8d5); 0x8d9 / 0x8da / 0x8d6 / 0x8d7 stay as they were (evidence of the 16 MB fault) */
#define OW_DS() (g_ngf_c5_probeps == 0x8e6 || ow_ps() == 0x8df || ow_ps() == 0x8d1 || ow_ps() == 0x8d4 || ow_ps() == 0x8d5)
#define OW_ORA() (ow_ps() == 0x8d6 || ow_ps() == 0x8d7 || ow_ps() == 0x8df)   /* n491: 0x8df = 0x8d1 (R1 + declared size) + the whole-binding oracle */
#define OW_PD() (ow_ps() == 0x8d7)
typedef struct { u64 sh, n, a0; u32 nd, kind, f0, ce, ring; } OwO; static OwO g_ow_ot[24]; static u64 g_ow_or[24]; static u32 g_ow_orl;
/* n491: the oracle hash covers the WHOLE binding up to 192 KB and three 64 KB samples (start, middle, end) above that; and the list of distinct ranges above 16 MB
   with reader program and declared size (LIMITS_AUDIT rows 1-2): every size cap on this line is reported, none is silent. */
static u32 ow_hsamp(u64 a, u64 n) {
    if (n <= 196608u) return (u32)c5_hash((const u8 *)a, n) | 1u;
    u64 m = (a + n / 2) & ~63ull, z = a + n - 65536u;
    return (u32)(c5_hash((const u8 *)a, 65536u) ^ (c5_hash((const u8 *)m, 65536u) * 0x9E3779B97F4A7C15ull) ^ (c5_hash((const u8 *)z, 65536u) * 0xC2B2AE3D27D4EB4Full)) | 1u;
}
typedef struct { u64 base, sh, n; u32 dbytes, bound, cs, gw; } OwB; static OwB g_ow_big[48]; static volatile u32 g_ow_biglk; static u64 g_ow_bigov;
static void ow_big(u64 base, u64 dbytes, u64 bound, u64 sh, int cs, int gw) {   /* record time, any thread: a read-only storage binding declared above 16 MB */
    while (__atomic_exchange_n(&g_ow_biglk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    u32 t = 0; for (; t < 48; t++) if (!g_ow_big[t].n || (g_ow_big[t].base == base && g_ow_big[t].dbytes == (u32)dbytes && g_ow_big[t].sh == sh)) break;
    if (t < 48) { g_ow_big[t].base = base; g_ow_big[t].dbytes = (u32)dbytes; g_ow_big[t].sh = sh; g_ow_big[t].cs = (u32)cs; g_ow_big[t].bound = (u32)bound; g_ow_big[t].gw = (u32)gw; g_ow_big[t].n++; } else g_ow_bigov++;
    __atomic_store_n(&g_ow_biglk, 0, __ATOMIC_RELEASE);
}
static void ow_big_report(void) {
    if (!g_ow_big[0].n) return;
    say("  n491 LIMITS: read-only storage bindings declared above 16 MB (base, declared bytes, bytes bound, reader, uses; GPUW = memory the GPU has written; others "); say_dec((i64)g_ow_bigov); say("):\n");
    for (u32 t = 0; t < 48 && g_ow_big[t].n; t++) { say("    "); say_hex(g_ow_big[t].base); say(" declared "); say_dec((i64)g_ow_big[t].dbytes); say(" bound "); say_dec((i64)g_ow_big[t].bound); say(g_ow_big[t].bound < g_ow_big[t].dbytes ? " CAPPED" : ""); say(g_ow_big[t].cs ? " cs " : " ps "); say_hex(g_ow_big[t].sh); say(" x"); say_dec((i64)g_ow_big[t].n); say(g_ow_big[t].gw ? " GPUW\n" : " cpu\n"); }
}
static int ow_ce(u64 a, u64 nd) { u64 e = a + (nd < 4096u ? nd : 4096u); for (u64 l = a >> 6; l <= (e - 1) >> 6; l++) if (ngf_cel_slot(l + 1, 0) >= 0) return 1; return 0; }
static void ow_ring_upd(void); static int ow_ring(u64 a);
static void ow_ora(const NgfX *X, u32 i, u64 a, u64 nd) {   /* submit thread, a CPU-owned binding about to be read from game memory */
    u32 hv = g_c5_bsn ? g_c5_bsn[i] : 0; if (!hv) { g_ow_or[0]++; return; }
    if (nd > C5_BUF_CAP || !nsh_rd_ok(a, nd)) return;
    g_ow_or[1]++; if (nd > 65536u) g_ow_or[17]++;
    if (ow_hsamp(a, nd) == hv) return;
    int ce = ow_ce(a, nd), cs = X->kind == 4; ow_ring_upd(); int ring = ow_ring(a); u32 sz = nd <= 4096 ? 0 : nd <= 65536 ? 1 : 2;
    g_ow_or[2]++; g_ow_or[3] += nd; g_ow_or[ce ? 4 : 5]++; g_ow_or[ring ? 6 : 7]++; g_ow_or[8 + (cs ? 3 : 0) + sz]++;
    if (!ce && !ring) g_ow_or[14]++;
    u64 sh = cs ? X->n324_cs : X->ps; u32 t = 0; for (; t < 24; t++) if (!g_ow_ot[t].n || (g_ow_ot[t].sh == sh && g_ow_ot[t].nd == (u32)nd)) break;
    if (t < 24) { if (!g_ow_ot[t].n) { g_ow_ot[t].sh = sh; g_ow_ot[t].nd = (u32)nd; g_ow_ot[t].kind = X->kind; g_ow_ot[t].a0 = a; g_ow_ot[t].f0 = (u32)g_ngf_flips; } g_ow_ot[t].n++; g_ow_ot[t].ce += (u32)ce; g_ow_ot[t].ring += (u32)ring; } else g_ow_or[15]++;
    if (g_ow_orl < 24) { g_ow_orl++; say("  n488 ORACLE: bytes at the submit differ from the bytes at the draw call: flip "); say_dec((i64)g_ngf_flips); say(cs ? " cs " : " ps "); say_hex(sh); say(" base "); say_hex(a); say(" bytes "); say_dec((i64)nd); say(ce ? " CE-DEST" : ""); say(ring ? " RING" : ""); say("\n"); }
}
static void ow_ora_report(void) {
    if (!OW_ORA()) return;
    say("  n488 ORACLE (draw-call bytes against submit bytes, CPU-owned bindings read by R1): compared "); say_dec((i64)g_ow_or[1]); say(" (no draw-call hash "); say_dec((i64)g_ow_or[0]); say("; of them above 64 KB "); say_dec((i64)g_ow_or[17]); say(", whole binding hashed up to 192 KB, 3 samples above"); say("), DIFFERENT "); say_dec((i64)g_ow_or[2]); say(" ("); say_dec((i64)(g_ow_or[3] >> 20));
    say(" MB) | in a constant-engine dump destination "); say_dec((i64)g_ow_or[4]); say(", elsewhere "); say_dec((i64)g_ow_or[5]); say(" | in the game's ring "); say_dec((i64)g_ow_or[6]); say(", outside "); say_dec((i64)g_ow_or[7]); say(" | neither CE nor ring "); say_dec((i64)g_ow_or[14]);
    say(" | graphics <=4K / 4-64K / >64K "); say_dec((i64)g_ow_or[8]); say(" / "); say_dec((i64)g_ow_or[9]); say(" / "); say_dec((i64)g_ow_or[10]); say(", compute "); say_dec((i64)g_ow_or[11]); say(" / "); say_dec((i64)g_ow_or[12]); say(" / "); say_dec((i64)g_ow_or[13]);
    say(OW_PD() ? " | 0x8d7: bindings kept on the draw-call copy (per-draw memory) " : " | per-draw memory rule off; would keep "); say_dec((i64)g_ow_or[16]); say("; table overflow "); say_dec((i64)g_ow_or[15]); say("\n");
    for (u32 t = 0; t < 24 && g_ow_ot[t].n; t++) { say("    "); say(g_ow_ot[t].kind == 4 ? "cs " : "ps "); say_hex(g_ow_ot[t].sh); say(" bytes "); say_dec((i64)g_ow_ot[t].nd); say(" different x"); say_dec((i64)g_ow_ot[t].n); say(" (CE-dest "); say_dec((i64)g_ow_ot[t].ce); say(", ring "); say_dec((i64)g_ow_ot[t].ring); say(") first base "); say_hex(g_ow_ot[t].a0); say(" flip "); say_dec((i64)g_ow_ot[t].f0); say("\n"); }
}
static int ow_on(void) { return ow_ps() >= 0x8d0 && ow_ps() <= 0x8df && !g_ow_off; }
static void ow_lock(void) { while (__atomic_exchange_n(&g_ow_lk, 1, __ATOMIC_ACQUIRE)) { while (__atomic_load_n(&g_ow_lk, __ATOMIC_RELAXED)) __builtin_ia32_pause(); } }
static void ow_unlock(void) { __atomic_store_n(&g_ow_lk, 0, __ATOMIC_RELEASE); }
static int ow_init_l(void) {
    if (g_ow_c) return 1;
    if (g_ngf_c5_probeps == 0x8e1) { g_ow_cn = 256; g_ow_pn = 1024; }
    g_ow_c = (OwC *)calloc(OW_CN, sizeof(OwC)); g_ow_p = (OwP *)calloc(OW_PN, sizeof(OwP));
    if (!g_ow_c || !g_ow_p) { g_ow_off = 1; say("  n480 OWNER: no memory - off\n"); return 0; }
    say("  n480 OWNER stage 1 (rows n484 TB: flip, pieces taken back of fragments / links / heads / tileindices / shadowconst 35840 / pershadow 10240 / tilecounts 32892 / other, F0 first fragment page, L0 first link page; 0x8d0 measurement; 0x8d2 = rule (a): a piece whose page equals NGF's own last write-back is not taken back): claims, take-backs and wrong-owner paths are attributed\n"); return 1;
}
static void ow_ring_upd(void) {
    if (g_ow_rfl == g_ngf_flips) return;
    g_ow_rfl = g_ngf_flips; g_ow_rb[0] = g_ow_rb[1] = 0;
    u64 gp = (u64)g_eboot.base + 0xd636c18ull; if (!mem_ok(gp, 8)) return;
    u64 R = *(const u64 *)gp; if (!R || !mem_ok(R + 0x1000, 0x1c00 + 0x108)) return;
    for (u32 p = 0; p < 2; p++) { g_ow_rb[p] = *(const u64 *)(R + 0x1080 + p * 0x1c00ull); g_ow_rl[p] = *(const u32 *)(R + 0x1100 + p * 0x1c00ull); }
}
static int ow_ring(u64 a) { for (u32 p = 0; p < 2; p++) if (g_ow_rb[p] && a >= g_ow_rb[p] && a < g_ow_rb[p] + g_ow_rl[p] + 0x100000) return 1; return 0; }
static u32 ow_ph(u64 k) { return (u32)((k * 0x9E3779B97F4A7C15ull) >> 36) & (OW_PN - 1); }
static int ow_pgrow(void) {   /* lock held: page table doubled, every record carried over; 0 = memory refused */
    if (!OW_GROW() || OW_PN >= 1u << 27) return 0;
    OwP *o = g_ow_p, *t; u32 on = OW_PN, m = on;
    for (;;) { m *= 2; if (m > 1u << 27) return 0; t = (OwP *)calloc(m, sizeof(OwP)); if (!t) return 0; g_ow_pn = m; u32 i = 0;
        for (; i < on; i++) if (o[i].key) { u32 h = ow_ph(o[i].key), q = 0; while (q < 64 && t[h].key) { h = (h + 1) & (m - 1); q++; } if (q == 64) break; t[h] = o[i]; }
        if (i == on) break; free(t); g_ow_pn = on; }
    g_ow_p = t; free(o); g_nm_ggr[4]++; return 1; }
static OwP *ow_pg(u64 a, int make) {   /* lock held */
    u64 k = (a >> 12) + 1; again:; u32 h = ow_ph(k);
    for (u32 q = 0; q < 64; q++, h = (h + 1) & (OW_PN - 1)) { OwP *p = &g_ow_p[h]; if (p->key == k) return p;
        if (!p->key) { if (!make) return 0; if (g_ow_np >= OW_PN / 4 * 3) { if (ow_pgrow()) goto again; break; } p->key = k; g_ow_np++; return p; } }
    if (make) { if (g_ow_np < OW_PN / 4 * 3 && ow_pgrow()) goto again; g_ow_t[40]++; lim_note(LIM_OWNCAP, a & ~4095ull, g_ow_np, OW_PN / 4 * 3); }
    return 0;
}
static u32 ow_ch(u64 a, u32 n) { return (u32)(((a ^ (u64)n * 0x9E3779B97F4A7C15ull) * 0xC2B2AE3D27D4EB4Full) >> 36) & (OW_CN - 1); }
static int ow_cgrow(void) {   /* lock held: claim table doubled; the page records name their claim by index, so they are renumbered */
    if (!OW_GROW() || OW_CN >= 1u << 24) return 0;
    OwC *o = g_ow_c, *t; u32 on = OW_CN, m = on, *mp = (u32 *)calloc(on, 4), *ns = 0; if (!mp) return 0;
    for (;;) { m *= 2; if (m > 1u << 24 || !(t = (OwC *)calloc(m, sizeof(OwC)))) { g_ow_cn = on; free(mp); return 0; } g_ow_cn = m; u32 i = 0;
        for (; i < on; i++) if (o[i].live) { u32 h = ow_ch(o[i].a, o[i].n), q = 0; while (q < 64 && t[h].live) { h = (h + 1) & (m - 1); q++; } if (q == 64) break; t[h] = o[i]; mp[i] = h; }
        if (i == on) break; free(t); }
    if (g_ow_nsn) { ns = (u32 *)calloc(m, 4); if (ns) for (u32 i = 0; i < on; i++) if (o[i].live) ns[mp[i]] = g_ow_nsn[i]; free(g_ow_nsn); g_ow_nsn = ns; }
    for (u32 i = 0; i < OW_PN; i++) if (g_ow_p[i].key && g_ow_p[i].ci) g_ow_p[i].ci = mp[g_ow_p[i].ci - 1] + 1;
    g_ow_c = t; free(o); free(mp); g_nm_ggr[4]++; return 1; }
static void ow_claim(u64 a, u64 e) {   /* a WRITE binding claims [a, e) (under c5_lock) */
    if (!ow_on()) return;
    if (OW_R3()) r3_inval(a, e);   /* n486: the owner of these pages changes to the GPU */
    ow_lock(); if (!ow_init_l()) { ow_unlock(); return; }
    u32 n = (u32)(e - a), h; OwC *c; int fresh; again:; h = ow_ch(a, n); c = 0; fresh = 0;
    for (u32 q = 0; q < 64; q++, h = (h + 1) & (OW_CN - 1)) { OwC *x = &g_ow_c[h]; if (x->live && x->a == a && x->n == n) { c = x; break; }
        if (!x->live) { if (g_ow_nc >= OW_CN / 4 * 3) break; x->live = 1; x->a = a; x->n = n; x->f0 = (u32)g_ngf_flips; g_ow_nc++; c = x; fresh = 1; break; } }
    if (!c && ow_cgrow()) goto again;
    g_ow_t[0]++; g_ow_t[1] += n;
    if (!c) { g_ow_t[41]++; lim_note(LIM_OWNCAP, a, g_ow_nc, OW_CN / 4 * 3); ow_unlock(); return; }
    const NgfX *X = g_ow_X; c->ncl++; c->fl = (u32)g_ngf_flips; c->nd = (u32)g_ow_nd;
    if (X) { c->kind = (u8)X->kind; c->sh = X->kind == 4 ? X->n324_cs : X->ps; }
    { u32 ci = (u32)(c - g_ow_c) + 1; OwP *p0 = fresh ? 0 : ow_pg(a, 0);
      if (fresh || !p0 || p0->ci != ci) { u64 lim = !OW_GROW() && e - a > (256ull << 20) ? a + (256ull << 20) : e;
          for (u64 x = a & ~4095ull; x < lim; x += 4096) { OwP *p = ow_pg(x, 1); if (p) p->ci = ci; } } }
    ow_unlock();
}
static void ow_cut(u64 lo, u64 hi, u32 via) {   /* via: 0 whole piece (hash path), 1 words differing from a pending write-back snapshot, 2 words no pending write-back covers */   /* nm_wt_check takes [lo, hi) (one page piece) back as "changed by the CPU" */
    if (!ow_on()) return;
    ow_lock(); if (!ow_init_l()) { ow_unlock(); return; }
    ow_ring_upd();
    u64 nb = hi - lo; u32 fl = (u32)g_ngf_flips; OwP *p = ow_pg(lo, 0); OwC *c = p && p->ci ? &g_ow_c[p->ci - 1] : 0;
    int ring = ow_ring(lo), never = !p || !(p->fl & 1), wbnear = p && p->wbfl && fl - p->wbfl <= 1, mw = ow_vm_wn(lo);
    g_ow_t[2]++; g_ow_t[3] += nb; g_ow_t[48 + via] += nb;
    if (ring) g_ow_t[4] += nb;
    if (never) g_ow_t[5] += nb;
    if (wbnear) g_ow_t[6] += nb;
    if (mw > 0) g_ow_t[7] += nb; else if (mw < 0) g_ow_t[8] += nb;
    if (p && (p->fl & 2) && never) g_ow_t[9] += nb;   /* the write-back looked at the page and never found GPU-changed bytes: declared, not written */
    if (p) { if (p->fl & 4) g_ow_t[10] += nb; p->fl |= 4; }
    if (!c) g_ow_t[11] += nb;
    else { u32 age = fl - c->fl; c->cutn++;
        { u32 k_ = c->n == 165888000u ? 0 : c->n == 82944000u ? 1 : c->n == 2073600u ? 2 : c->n == 2088960u ? 3 : c->n == 35840u ? 4 : c->n == 10240u ? 5 : c->n == 32892u ? 6 : 7; g_ow_fl[k_]++; if (k_ < 2 && (lo >> 12) - (c->a >> 12) < g_ow_flmin[k_]) g_ow_flmin[k_] = (u32)((lo >> 12) - (c->a >> 12)); } c->cutb += nb; if (c->cutfl != fl) { c->cutfl = fl; c->cutflips++; }
        if (ring) c->cutb_ring += nb;
        if (never) c->cutb_never += nb;
        if (wbnear) c->cutb_wbnear += nb;
        if (mw > 0) c->cutb_mapw += nb;
        if (age <= 1) { c->cutb_age0 += nb; g_ow_t[12] += nb; } else if (age <= 3) { c->cutb_age2 += nb; g_ow_t[13] += nb; } else { c->cutb_old += nb; g_ow_t[14] += nb; }
        { u32 b = c->n <= 4096 ? 0 : c->n <= 65536 ? 1 : c->n <= (1u << 20) ? 2 : c->n < (16u << 20) ? 3 : 4; g_ow_t[15 + b] += nb; }
        if (c->nd && c->nd != c->n) g_ow_t[20] += nb;
        if (lo - c->a >= c->nd && c->nd) g_ow_t[21] += nb; }
    ow_unlock();
}
/* n611 (verify only): per page, the whole-page hash after the write-back last handled it, and the last flip it skipped CPU-written bytes there. Used by the eviction check (ngf_r3.c). */
enum { R3E_PN = 1 << 18 };
typedef struct { u64 pg, h; u32 cpu; } R3EP; static R3EP g_r3_ep[R3E_PN];
static R3EP *r3_ep(u64 a) { u64 pg = a >> 12; return &g_r3_ep[(u32)((pg * 0x9E3779B97F4A7C15ull) >> 40) & (R3E_PN - 1)]; }
static void r3_ep_note(u64 a, int cpu) {
    if (!g_r3_vf) return; u64 p = a & ~4095ull; if (!nsh_rd_ok(p, 4096)) return; R3EP *e = r3_ep(p);
    if (e->pg != p) { e->pg = p; e->cpu = 0; } if (cpu) e->cpu = (u32)g_ngf_flips + 1; e->h = c5_hash((const u8 *)p, 4096) | 1; }
static void ow_wb(u64 lo, u64 hi, int res) {   /* write-back drain, one page piece: 0 = GPU bytes equal RAM, 1 = written (the GPU changed it), 2 = RAM changed since the emit (CPU) */
    if (res != 1) r3_ep_note(lo, res == 2);   /* n611 */
    if (!ow_on() || !g_ow_c) return;
    ow_lock(); OwP *p = ow_pg(lo, 1); u64 nb = hi - lo; g_ow_t[22 + res] += nb;
    if (p) { if (res == 1) { p->fl |= 1; p->wbfl = (u32)g_ngf_flips; } else if (res == 0) p->fl |= 2;
        if (p->ci) { OwC *c = &g_ow_c[p->ci - 1]; if (res == 0) c->wbsame += nb; else if (res == 1) c->wbchg += nb; else c->wbcpu += nb; } }
    ow_unlock();
}
/* n481: the direct proof for the take-backs. ow_wbh: NGF's write-back has just written into page p - the page's bytes are remembered (hash).
   ow_nb: a dirty piece without a baseline is about to be taken back as "changed by the CPU": 1 = the whole page still holds exactly the bytes it
   had after NGF's own write-back, so nobody else wrote it (the write watch saw NGF's write). Switch 0x8d2 and above: such a piece is NOT taken back. */
static void ow_wbh(u64 p) {
    r3_ep_note(p, 0);   /* n611: after the write */
    if (!ow_on() || !nsh_rd_ok(p, 4096)) return;
    u64 h = c5_hash((const u8 *)p, 4096) | 1;
    ow_lock(); if (ow_init_l()) { OwP *e = ow_pg(p, 1); if (e) { e->wh = h; e->wbfl = (u32)g_ngf_flips; e->fl |= 1; } g_ow_t[51]++; } ow_unlock();
}
static int ow_nb(u64 lo, u64 hi) {
    u64 p = lo & ~4095ull, nb = hi - lo, wh = 0; if (!g_ow_c) return 0;
    ow_lock(); { OwP *e = ow_pg(p, 0); if (e) wh = e->wh; } ow_unlock();
    if (!wh || !nsh_rd_ok(p, 4096)) { __atomic_add_fetch(&g_ow_t[56], nb, __ATOMIC_RELAXED); return 0; }
    if ((c5_hash((const u8 *)p, 4096) | 1) == wh) { __atomic_add_fetch(&g_ow_t[52], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_ow_t[53], nb, __ATOMIC_RELAXED); return 1; }
    __atomic_add_fetch(&g_ow_t[54], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_ow_t[55], nb, __ATOMIC_RELAXED); return 0;
}
/* n492: a dirty piece without a tracking slot. 1 = its page equals NGF's own last write-back (nobody else wrote), 0 = it differs from it (another writer: the CPU), -1 = no record.
   Also attributes every such case to its claim (all 0x8dx / 0x8ex switches). */
static u64 g_ow_nsc[4];
static int ow_noslot(u64 lo) {
    u64 p = lo & ~4095ull, wh = 0; if (!ow_on() || !g_ow_c) return -1;
    ow_lock(); if (!g_ow_nsn) g_ow_nsn = (u32 *)calloc(OW_CN, 4); { OwP *e = ow_pg(p, 0); if (e) { wh = e->wh; if (e->ci && g_ow_nsn) g_ow_nsn[e->ci - 1]++; else g_ow_nsc[3]++; } else g_ow_nsc[3]++; } ow_unlock();
    int r = !wh || !nsh_rd_ok(p, 4096) ? -1 : (c5_hash((const u8 *)p, 4096) | 1) == wh; g_ow_nsc[r < 0 ? 2 : r]++; return r; }
static void ow_noslot_report(void) {
    u64 tot = g_ow_nsc[0] + g_ow_nsc[1] + g_ow_nsc[2]; say("  n492 NO SLOT: dirty GPU-owned pieces without a tracking slot "); say_dec((i64)tot); say(": page equals NGF's own write-back "); say_dec((i64)g_ow_nsc[1]); say(", differs from it (CPU) "); say_dec((i64)g_ow_nsc[0]); say(", no record "); say_dec((i64)g_ow_nsc[2]); say(" | no claim known "); say_dec((i64)g_ow_nsc[3]); say("\n");
    if (!g_ow_nsn) return; u64 pool = 0; for (u32 i = 0; i < OW_CN; i++) if (g_ow_c[i].live && g_ow_c[i].sh == 0x24f245300ull) { pool += g_ow_nsn[i]; g_ow_nsn[i] = 0; }
    say("    n492 NO SLOT by writer: texture-pool copies "); say_dec((i64)pool);
    for (u32 t = 0; t < 12; t++) { u32 b = ~0u; for (u32 i = 0; i < OW_CN; i++) if (g_ow_c[i].live && g_ow_nsn[i] && (b == ~0u || g_ow_nsn[i] > g_ow_nsn[b])) b = i; if (b == ~0u) break;
        say(" | "); say_hex(g_ow_c[b].sh); say(" "); say_dec((i64)g_ow_c[b].n); say(" bytes x"); say_dec((i64)g_ow_nsn[b]); g_ow_nsn[b] = 0; }
    say("\n"); }
static void ow_path(u32 k, u64 nb) { if (ow_on()) { __atomic_add_fetch(&g_ow_t[26 + k * 2], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_ow_t[27 + k * 2], nb, __ATOMIC_RELAXED); } }
/* paths (count, bytes) at g_ow_t[26 + 2k]: 0 piece without baseline, a write-back pending (3b.1) | 1 piece without baseline, none pending | 2 changed piece kept: write-back
   words (nm_wbs_cut) | 3 changed piece kept: NGF wrote the range (3b.2) | 4 texture lookup on memory claimed by a buffer | 5 texture lookup at an image-written base |
   6 buffer read at an image-written base */
static void ow_sayc(const OwC *c) {
    say("    "); say_hex(c->a); say(" mapped "); say_dec((i64)c->n); say(" declared "); say_dec((i64)c->nd); say(c->kind == 4 ? " cs " : " ps "); say_hex(c->sh); say(" claims "); say_dec((i64)c->ncl); say(" flips "); say_dec((i64)c->f0); say("-"); say_dec((i64)c->fl);
    say(" | cut "); say_dec((i64)(c->cutb >> 10)); say(" KB in "); say_dec((i64)c->cutn); say(" pieces on "); say_dec((i64)c->cutflips); say(" flips: claim age <=1 "); say_dec((i64)(c->cutb_age0 >> 10)); say(", 2-3 "); say_dec((i64)(c->cutb_age2 >> 10)); say(", older "); say_dec((i64)(c->cutb_old >> 10));
    say("; in ring "); say_dec((i64)(c->cutb_ring >> 10)); say("; page never GPU-changed "); say_dec((i64)(c->cutb_never >> 10)); say("; write-back within 1 flip "); say_dec((i64)(c->cutb_wbnear >> 10)); say("; map saw CPU write "); say_dec((i64)(c->cutb_mapw >> 10));
    say(" | write-back KB: unchanged "); say_dec((i64)(c->wbsame >> 10)); say(", GPU-changed "); say_dec((i64)(c->wbchg >> 10)); say(", CPU-changed "); say_dec((i64)(c->wbcpu >> 10)); say("\n");
}
static void ow_report(int fin) {
    if (!ow_on() || !g_ow_c) return;
    ow_lock(); ow_ring_upd();
    say(fin ? "  n480 OWNER (0x8d0) FINAL, flip " : "  n480 OWNER (0x8d0) at flip "); say_dec((i64)g_ngf_flips);
    say(": claims "); say_dec((i64)g_ow_t[0]); say(" ("); say_dec((i64)(g_ow_t[1] >> 20)); say(" MB), distinct "); say_dec((i64)g_ow_nc); say(", pages known "); say_dec((i64)g_ow_np);
    say(" | TAKEN BACK as CPU-changed: "); say_dec((i64)g_ow_t[2]); say(" pieces, "); say_dec((i64)(g_ow_t[3] >> 20)); say(" MB; of these MB: inside the dynamic ring "); say_dec((i64)(g_ow_t[4] >> 20));
    say(", page never GPU-changed (write-back evidence) "); say_dec((i64)(g_ow_t[5] >> 20)); say(" [seen unchanged by a write-back "); say_dec((i64)(g_ow_t[9] >> 20)); say("], write-back wrote the page within 1 flip "); say_dec((i64)(g_ow_t[6] >> 20));
    say(", map counted a CPU write "); say_dec((i64)(g_ow_t[7] >> 20)); say(" (map does not know the block "); say_dec((i64)(g_ow_t[8] >> 20)); say("), page cut before "); say_dec((i64)(g_ow_t[10] >> 20)); say(", no claim found "); say_dec((i64)(g_ow_t[11] >> 20));
    say(" | by take-back path MB: whole piece "); say_dec((i64)(g_ow_t[48] >> 20)); say(", words differing from a pending write-back snapshot "); say_dec((i64)(g_ow_t[49] >> 20)); say(", words no pending write-back covers "); say_dec((i64)(g_ow_t[50] >> 20));
    say(" | by claim age MB: <=1 flip "); say_dec((i64)(g_ow_t[12] >> 20)); say(", 2-3 "); say_dec((i64)(g_ow_t[13] >> 20)); say(", older "); say_dec((i64)(g_ow_t[14] >> 20));
    say(" | by mapped size MB: <=4K "); say_dec((i64)(g_ow_t[15] >> 20)); say(", <=64K "); say_dec((i64)(g_ow_t[16] >> 20)); say(", <=1M "); say_dec((i64)(g_ow_t[17] >> 20)); say(", <16M "); say_dec((i64)(g_ow_t[18] >> 20)); say(", >=16M "); say_dec((i64)(g_ow_t[19] >> 20));
    say(" | mapped != declared "); say_dec((i64)(g_ow_t[20] >> 20)); say(", beyond the declared size "); say_dec((i64)(g_ow_t[21] >> 20));
    say(" | write-back MB: unchanged "); say_dec((i64)(g_ow_t[22] >> 20)); say(", GPU-changed "); say_dec((i64)(g_ow_t[23] >> 20)); say(", CPU-changed "); say_dec((i64)(g_ow_t[24] >> 20));
    say(" | ring parity 0 "); say_hex(g_ow_rb[0]); say(" + "); say_dec((i64)g_ow_rl[0]); say(", parity 1 "); say_hex(g_ow_rb[1]); say(" + "); say_dec((i64)g_ow_rl[1]);
    say(" | table overflows: pages "); say_dec((i64)g_ow_t[40]); say(", claims "); say_dec((i64)g_ow_t[41]); say("\n");
    say("  n481 OWNER PROOF: dirty pieces without a baseline whose page still equals NGF's own last write-back (nobody else wrote): "); say_dec((i64)g_ow_t[52]); say(" pieces, "); say_dec((i64)(g_ow_t[53] >> 20));
    say(" MB; page differs from NGF's last write-back (another writer) "); say_dec((i64)g_ow_t[54]); say(" pieces, "); say_dec((i64)(g_ow_t[55] >> 20)); say(" MB; no write-back of the page recorded "); say_dec((i64)(g_ow_t[56] >> 20));
    say(" MB; pages written by write-backs "); say_dec((i64)g_ow_t[51]); say("; with a baseline (a2): equal to the write-back "); say_dec((i64)(g_ow_t[61] >> 20)); say(" MB, differs "); say_dec((i64)(g_ow_t[62] >> 20)); say(" MB; ring rule (r) "); say(OW_RR() ? "ON: released " : "off: would release "); say_dec((i64)g_ow_t[58]); say(" intervals, "); say_dec((i64)(g_ow_t[59] >> 10)); say(" KB");
    say(OW_RA() ? "; RULE (a) ON: NOT taken back " : "; rule (a) off (shadow): would not be taken back "); say_dec((i64)(g_ow_t[57] >> 20)); say(" MB\n");
    ow_ora_report(); ow_big_report(); if (fin) ow_noslot_report();
    if (OW_CAP()) { say("  n482 OWNER CAPTURE (R1): read bindings left to the submit "); say_dec((i64)g_ow_cc[0]); say("; CPU-owned, read from game memory inside the submit call: uploads "); say_dec((i64)g_ow_cc[1]); say(", "); say_dec((i64)(g_ow_cc[2] >> 20));
        say(" MB (in the game's per-frame ring "); say_dec((i64)(g_ow_cc[6] >> 20)); say(" MB, other memory "); say_dec((i64)(g_ow_cc[7] >> 20)); say(" MB), same (address, size) reused in the batch "); say_dec((i64)g_ow_cc[3]); say("; GPU-owned (span path) "); say_dec((i64)g_ow_cc[4]); say("; marked read bindings above 16 MB of GPU-written memory "); say_dec((i64)g_ow_cc[9]); say(OW_DS() ? " (bound at the DECLARED size, 0x8d1)" : " (bound at 16 MB)"); say(", CPU-owned reads capped at 16 MB "); say_dec((i64)g_ow_cc[10]); say("; R2 static memory served by the page cache "); say_dec((i64)g_ow_cc[6 + 2]); say(OW_R2() ? " (R2 ON)" : " (R2 off)"); say("; not served (record dropped) "); say_dec((i64)g_ow_cc[5]); say("; batches "); say_dec((i64)g_ow_capser); say("\n"); }
    say("  n480 OWNER paths (count / KB): no baseline + write-back pending "); say_dec((i64)g_ow_t[26]); say(" / "); say_dec((i64)(g_ow_t[27] >> 10)); say(", no baseline, none pending "); say_dec((i64)g_ow_t[28]); say(" / "); say_dec((i64)(g_ow_t[29] >> 10));
    say(", changed piece kept (write-back words) "); say_dec((i64)g_ow_t[30]); say(" / "); say_dec((i64)(g_ow_t[31] >> 10)); say(", changed piece kept (NGF wrote the range) "); say_dec((i64)g_ow_t[32]); say(" / "); say_dec((i64)(g_ow_t[33] >> 10));
    say(" | texture lookups "); say_dec((i64)g_ow_t[42]); say(": on memory claimed by a buffer "); say_dec((i64)g_ow_t[34]); say(" / "); say_dec((i64)(g_ow_t[35] >> 10)); say(", at an image-written base "); say_dec((i64)g_ow_t[36]); say(" / "); say_dec((i64)(g_ow_t[37] >> 10));
    say(", target of this flip's GPU copies: whole in one copy "); say_dec((i64)g_ow_t[43]); say(", covered by several copies "); say_dec((i64)g_ow_t[44]); say(", partly covered "); say_dec((i64)g_ow_t[45]); say(" (more than 2 copies "); say_dec((i64)g_ow_t[46]);
    say(") | buffer reads at an image-written base "); say_dec((i64)g_ow_t[38]); say(" / "); say_dec((i64)(g_ow_t[39] >> 10)); say("\n");
    { u8 *done = (u8 *)calloc(OW_CN, 1);
      if (done) { h_memset(done, 0, OW_CN); say("  n480 OWNER top claims by bytes taken back:\n");
          for (u32 t = 0; t < OW_TOP; t++) { u32 b = ~0u; for (u32 i = 0; i < OW_CN; i++) if (g_ow_c[i].live && !done[i] && g_ow_c[i].cutb && (b == ~0u || g_ow_c[i].cutb > g_ow_c[b].cutb)) b = i;
              if (b == ~0u) break; done[b] = 1; ow_sayc(&g_ow_c[b]); }
          h_memset(done, 0, OW_CN); say("  n481 OWNER top claims by bytes taken back INSIDE THE DYNAMIC RING (CPU memory claimed as GPU-written):\n");
          for (u32 t = 0; t < 10; t++) { u32 b = ~0u; for (u32 i = 0; i < OW_CN; i++) if (g_ow_c[i].live && !done[i] && g_ow_c[i].cutb_ring && (b == ~0u || g_ow_c[i].cutb_ring > g_ow_c[b].cutb_ring)) b = i;
              if (b == ~0u) break;
              done[b] = 1; ow_sayc(&g_ow_c[b]); }
          if (fin) { h_memset(done, 0, OW_CN); say("  n480 OWNER largest claims never taken back:\n");
              for (u32 t = 0; t < 10; t++) { u32 b = ~0u; for (u32 i = 0; i < OW_CN; i++) if (g_ow_c[i].live && !done[i] && !g_ow_c[i].cutb && (b == ~0u || g_ow_c[i].n > g_ow_c[b].n)) b = i;
                  if (b == ~0u) break; done[b] = 1; ow_sayc(&g_ow_c[b]); } } free(done); } }
    ow_unlock();
}
static void ow_flipline(void) {   /* n484: one line per flip that took back hair-list / tile / shadow pages (first 4000 such flips at or after --ngf-c5-probe-from) */
    u32 any = 0; for (u32 k = 0; k < 7; k++) any |= g_ow_fl[k];
    if (any && g_ngf_flips >= g_w50_probe_from && g_ow_fln < 4000) { g_ow_fln++;
        say("n484 TB "); say_dec((i64)g_ngf_flips); for (u32 k = 0; k < 8; k++) { say(" "); say_dec((i64)g_ow_fl[k]); } say(" F0 "); say_dec(g_ow_flmin[0] == ~0u ? -1 : (i64)g_ow_flmin[0]); say(" L0 "); say_dec(g_ow_flmin[1] == ~0u ? -1 : (i64)g_ow_flmin[1]); say("\n"); }
    for (u32 k = 0; k < 8; k++) g_ow_fl[k] = 0;
    g_ow_flmin[0] = g_ow_flmin[1] = ~0u;
}
static void ow_tick(void) { if (ow_on() && g_ow_c) ow_flipline(); if (ow_on() && g_ow_c && g_ngf_flips && g_ngf_flips % 1000 == 0 && g_ow_said != (u32)g_ngf_flips) { g_ow_said = (u32)g_ngf_flips; ow_report(0); } }
