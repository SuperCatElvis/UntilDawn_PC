/* ngf_bindrb.c - w46_m9_8 T16 targeted check (coordinator GO 6 Dec ~23:20): --ngf-bindrb LIST (development, default OFF; class C,
   measurement only - nothing executed or written to game memory changes). Included by ngf_rtrb.c; called at the end of every executed
   NGF frame from w46_rtdump (ngf_rtdump.c, after the frame's FLUSH, before its records leave the order list).
   Q39: every buffer binding into the 0x225c..0x2261 ring (the first light draw's binding 6 among them) read ALL-ZERO GAME memory in
   NGF-only. This answers whether NGF's GPU buffer behind such a binding is zero too, and where NGF sourced it.
   For a listed NGF frame, every uniform / storage buffer binding of the executed records whose GAME memory over its bound bytes
   (<= 64 KB) is all zero NOW is read back from NGF's GPU buffer (UDR_OP_READBACK_BUFFER of the binding's buffer id / offset / range;
   at most BRB_MAX per frame), and one row goes to Logs\captures\ngf_bindrb.tsv (n242: one file, all frames):
     frame, rec (= cbdump / rtdump row), kind, vs, ps, binding, type, wr, origin, game addr, bytes, src (copy = NGF's record-time copy of
     game memory into its ring; span / span-wr = P1's game-memory span buffer; other), gpu buffer id, offset, range, game nz bytes,
     game hash, gpu nz bytes, gpu hash, gpu first 64 bytes.
   origin = where the binding's address came from, seen from the record's 32 user-data words (VS 0-15, PS 16-31, = what the game set
   through its user-data API calls): 'ud_ptr@k' (a 64-bit pointer in words k, k+1 - NGF binds C5_TBL_BYTES = 4096 of game memory
   there), 'ud_vsharp@k' (a buffer descriptor whose base is in words k / k+1), 'nested' (neither: loaded from memory by the shader).
   LIMIT (said): the readback runs after the frame's work, so a ring region reused before it would show later bytes (the ring is 768 MB,
   circular; reuse needs a wrap within the recording lead). Native code only. */
enum { BRB_MAX = 512, BRB_TAG = 0x4E3C0000, BRB_FL = 16, BRB_RING = 4 * BRB_MAX };   /* n242 (w50 diag fix): entries live in a ring of BRB_RING owned slots; a slot's tag is its ring index, so an asynchronous read-back always finds the record it was emitted for (was: per-frame index reused -> the previous frame's read-back was written under the next frame's name) */
typedef struct { u32 st, fl, rec, kind, binding, type, wr, gnz, id, ok, psm, img, bm, mc, idx, i32, icnt, gmax; u64 vs, ps, a, n, off, range, gh; char org[16], src[8]; } BrbE;   /* w46_m9_16: idx = the record's INDEX data (binding 999) */
static u32 brb_imax(const u8 *p, u64 n, u32 i32, u32 cnt) { u32 m = 0; if (i32) { for (u32 i = 0; i < cnt && (u64)i * 4 + 4 <= n; i++) { u32 v; mem_copy(&v, p + (u64)i * 4, 4); if (v != 0xFFFFFFFFu && v > m) m = v; } } else { for (u32 i = 0; i < cnt && (u64)i * 2 + 2 <= n; i++) { u16 v; mem_copy(&v, p + (u64)i * 2, 2); if (v != 0xFFFF && v > m) m = v; } } return m; }
static u32 g_brb_fl[BRB_FL], g_brb_done[BRB_FL], g_brb_said; static BrbE *g_brb_e; static u32 g_brb_n;
static u32 g_brb_head; static volatile u64 g_brb_full, g_brb_stray;   /* n242: ring head (submit thread), slots still pending when needed (skipped, never overwritten), deliveries for a free slot */
static BrbE *brb_take(void) { BrbE *e = &g_brb_e[g_brb_head % BRB_RING]; if (__atomic_load_n(&e->st, __ATOMIC_ACQUIRE)) { g_brb_full++; return 0; } h_memset(e, 0, sizeof *e); g_brb_head++; return e; }
static void brb_pub(BrbE *e) { __atomic_store_n(&e->st, 1, __ATOMIC_RELEASE); }   /* before the read-back that delivers it is emitted */
static u32 brb_tag(const BrbE *e) { return BRB_TAG + (u32)(e - g_brb_e); }
static void *g_brb_fh; static u32 g_brb_fhfl; static u64 g_brb_rows;
static void brb_parse(const char *q) {   /* N | A,B,... (at most 4 frames) */
    while (*q && g_ngf_bindrb < BRB_FL) { u64 v = 0; while (*q >= '0' && *q <= '9') v = v * 10 + (u64)(*q++ - '0'); if (v) g_brb_fl[g_ngf_bindrb++] = (u32)v; while (*q && *q != ',') q++; if (*q) q++; }
}
/* w46_m9_12 (dev, default OFF; measurement only): --ngf-bindrb-ps HEX. In the --ngf-bindrb frames (now at most 16), EVERY buffer binding
   (<= 64 KB) of the records whose pixel shader is HEX is read back too (not only zero-reading ones); its GPU bytes go to
   captures/ngf_bindrb_F_rR_bB.gpu.bin and the GAME bytes at frame end to ...game.bin (game memory is only READ). Answers T19 / T20:
   are the stretched-polygon draw's vertex bytes in NGF's buffer the game's bytes (then the game built them so), or not (copy fault). */
static u64 g_brb_ps; static u32 g_brb_ra, g_brb_rb, g_brb_nobin;   /* n225 (dev): --ngf-bindrb-range A:B (every NGF frame in A..B, one pass per frame), --ngf-bindrb-nobin (rows / hashes only: no .bin files, no image read-backs) */
/* w46_mc2 (dev, default OFF; measurement only; spikes on Sam's hair, coordinator 12 Dec): --ngf-bindrb-vb MIN:MAX. In the --ngf-bindrb
   frames, records with a buffer binding of MIN..MAX source bytes are treated like --ngf-bindrb-ps records: every buffer binding up to
   1 MB (GPU bytes + game bytes) and the index data are read back, plus one log line per such draw (count, instances, index bytes,
   bindings in range) so offline tools can compare the vertex / index range the draw reads with the buffer size. At most BRB_VBR
   records per frame. */
enum { BRB_VBR = 32 };
static u32 g_brb_vb0, g_brb_vb1, g_brb_vbs, g_brb_vbrec, g_brb_vbb;
static void brb_parse_vb(const char *p) { u32 a = 0, b = 0; while (*p >= '0' && *p <= '9') a = a * 10 + (u32)(*p++ - '0'); if (*p == ':') p++; while (*p >= '0' && *p <= '9') b = b * 10 + (u32)(*p++ - '0'); g_brb_vb0 = a; g_brb_vb1 = b; }
static int brb_vbm(const NgfX *X) { if (!g_brb_vb1 || !g_c5_bsrn) return 0; for (u32 j = 0; j < X->nb; j++) { u32 n = g_c5_bsrn[X->b0 + j]; if (n >= g_brb_vb0 && n <= g_brb_vb1) return 1; } return 0; }
static void brb_parse_ps(const char *q) { u64 v = 0; if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) q += 2;
    for (;; q++) { char c = *q; int dg = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; if (dg < 0) break; v = v * 16 + (u64)dg; }
    g_brb_ps = v; }
static void brb_bin(const BrbE *e, const char *suf, const void *p, u64 n) {
    char f[320]; Sb sb = {f, 0, sizeof f}; char t[24]; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_bindrb_"); fmt_dec(t, e->fl); sb_s(&sb, t); sb_s(&sb, "_r"); fmt_dec(t, e->rec); sb_s(&sb, t);
    sb_s(&sb, "_b"); fmt_dec(t, e->binding); sb_s(&sb, t); sb_s(&sb, suf); f[sb.n] = 0;
    void *h = plat_open_write(f); if (h) { plat_write_bin(h, p, n); plat_close(h); }
}
static void brb_origin(const u32 *push, u64 a, char *o) {
    u32 lo = (u32)a, hi = (u32)(a >> 32);
    for (u32 k = 0; k + 1 < 32; k++) if (push[k] == lo && push[k + 1] == hi) { mem_copy(o, "ud_ptr@", 7); fmt_dec(o + 7, k); return; }
    for (u32 k = 0; k + 1 < 32; k++) if (push[k] == lo && (push[k + 1] & 0xFFF) == (hi & 0xFFF)) { mem_copy(o, "ud_vsharp@", 10); fmt_dec(o + 10, k); return; }
    mem_copy(o, "nested", 7);
}
static int brb_zero(u64 a, u64 n) { const u8 *p = (const u8 *)a; for (u64 i = 0; i < n; i++) if (p[i]) return 0; return 1; }
/* frame end (submit thread) */
static void w46_brb_frame(u32 n) {
    if (!g_ngf_bindrb) return;
    if (!g_brb_said) { g_brb_said = 1; g_brb_e = (BrbE *)calloc(BRB_RING, sizeof(BrbE));
        say("  w46 BINDRB (--ngf-bindrb, dev, w46_m9_8): ACTIVE - "); say_dec((i64)g_ngf_bindrb); say(" NGF frame(s): buffer bindings that read all-zero game memory -> NGF's GPU buffer read back -> captures/ngf_bindrb.tsv (one file, frame column; n242)\n");
        if (!g_brb_e) { say("  w46 BINDRB: no memory - option OFF\n"); g_ngf_bindrb = 0; return; }
        if (g_brb_vb1) { say("  w46 BRBVB START (w46_mc2): ACTIVE - records with a buffer binding of "); say_dec((i64)g_brb_vb0); say(".."); say_dec((i64)g_brb_vb1); say(" bytes: every buffer binding up to 1 MB + index data read back in the --ngf-bindrb frames\n"); } }
    if (g_brb_rb) { static u64 lfl_ = ~0ull; if ((u32)g_c5_fl < g_brb_ra || (u32)g_c5_fl > g_brb_rb || lfl_ == g_c5_fl) return; lfl_ = g_c5_fl; }   /* n225 range mode */
    else { u32 j = 0; while (j < g_ngf_bindrb && (g_brb_fl[j] != (u32)g_c5_fl || g_brb_done[j])) j++;
    if (j >= g_ngf_bindrb) return;
    g_brb_done[j] = 1; } u32 ne = 0, nz = 0, nall = 0; void *ifh = 0; u32 h0_ = g_brb_head;
    c5_lock();
    u32 nvr = 0, nvb = 0;   /* w46_mc2: records / bindings taken by --ngf-bindrb-vb this frame */
    for (u32 k = 0; k < n && k < g_c5_nord && ne < BRB_MAX; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1];
        int vbm = nvr < BRB_VBR && brb_vbm(X); int pr = (g_brb_ps && X->ps == g_brb_ps) || vbm;   /* w46_mc2 */
        if (g_brb_ps && !pr) continue;   /* w50 (14 Dec): with --ngf-bindrb-ps only that shader's records (the zero-reading rows of other records filled the 512 cap first) */
        if (vbm) { nvr++; say("  w46 BRBVB draw: NGF frame "); say_dec((i64)g_c5_fl); say(" rec "); say_dec((i64)(k + 1)); say(" kind "); say_dec((i64)X->kind); { char t[20]; nsh_hex16(t, X->vs); say(" vs 0x"); say(t); nsh_hex16(t, X->ps); say(" ps 0x"); say(t); }
            say(" count "); say_dec((i64)X->count); say(" inst "); say_dec((i64)X->ninst); say(" idx32 "); say_dec((i64)X->idx32); say(" ibytes "); say_dec((i64)X->ibytes); say(" immut-idx "); say_dec((i64)(X->w47ib != 0)); say(" bindings");
            for (u32 j = 0; j < X->nb; j++) { const UdrBinding *bd = &g_c5_b[X->b0 + j]; if (bd->type != UDR_BIND_UNIFORM_BUFFER && bd->type != UDR_BIND_STORAGE_BUFFER) continue; say(" b"); say_dec((i64)bd->binding); say("="); say_dec((i64)(g_c5_bsrn ? g_c5_bsrn[X->b0 + j] : 0)); say("/"); say_dec((i64)bd->range); }
            say("\n"); }
        if (pr && X->kind <= 1 && X->ibase && X->ibytes && X->ibytes <= (8u << 20) && (g_c5_ring || X->w47ib)) {   /* w46_m9_16 (measurement only): the draw's index bytes - NGF's ring copy read back, the game's bytes at frame end, the largest index of each */
            BrbE *e = brb_take(); if (!e) break;
            e->fl = (u32)g_c5_fl; e->rec = k + 1; e->kind = X->kind; e->vs = X->vs; e->ps = X->ps; e->binding = 999; e->type = 0; e->id = g_c5_ring; e->psm = 1; e->idx = 1; e->i32 = X->idx32; e->icnt = X->count;
            e->a = X->ibase; e->n = X->ibytes; e->off = X->ioff; e->range = X->ibytes; mem_copy(e->org, "index", 6); mem_copy(e->src, "copy", 5);
            if (mem_ok(X->ibase, X->ibytes)) { e->gh = cbd_fnv((const u8 *)X->ibase, X->ibytes); e->gmax = brb_imax((const u8 *)X->ibase, X->ibytes, X->idx32, X->count); if (!g_brb_nobin) brb_bin(e, ".game.bin", (const void *)X->ibase, X->ibytes); }
            e->id = X->w47ib ? X->w47ib : g_c5_ring;   /* w46_mc2: index data in the IMMUT pool when w47ib is set */
            brb_pub(e); UdrReadbackBuffer r = {e->id, brb_tag(e), X->ioff, X->ibytes}; c5_emit_rec(UDR_OP_READBACK_BUFFER, &r, sizeof r); ne++; }
        for (u32 q = 0; q < X->nb && ne < BRB_MAX; q++) { u32 i = X->b0 + q; const UdrBinding *bd = &g_c5_b[i];
            if (!g_brb_nobin && g_brb_ps && X->ps == g_brb_ps && bd->id && (bd->type == UDR_BIND_SAMPLED_IMAGE || bd->type == UDR_BIND_COMBINED)) {   /* w46_m9_13: the level the draw samples first */
                BrbE *e = brb_take(); if (!e) break;
                e->fl = (u32)g_c5_fl; e->rec = k + 1; e->kind = X->kind; e->vs = X->vs; e->ps = X->ps; e->binding = bd->binding; e->type = bd->type; e->id = bd->id; e->psm = 1; e->img = 1; e->bm = bd->base_mip; e->mc = bd->mip_count;
                mem_copy(e->org, "image", 6); mem_copy(e->src, "image", 6);
                brb_pub(e); UdrReadback r = {bd->id, bd->base_mip, bd->base_layer, brb_tag(e)};   /* w1 F3: the layer the draw samples (was always layer 0) */ c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); ne++; continue; }
            if (bd->type != UDR_BIND_UNIFORM_BUFFER && bd->type != UDR_BIND_STORAGE_BUFFER) continue;
            int span = g_nm_ba && g_nm_ba[i]; u64 a = span ? g_nm_ba[i] : g_c5_bsrc ? g_c5_bsrc[i] : 0, nb = span ? (g_nm_bl[i] & 0x7FFFFFFFu) : g_c5_bsrn ? g_c5_bsrn[i] : 0;
            nall++;
            u64 cap = pr ? (1u << 20) : 65536;   /* w46_mc2: 1 MB for --ngf-bindrb-ps / -vb records */
            if (!a || !nb || nb > cap || !mem_ok(a, nb)) continue;
            int psm = pr; if (!psm && !brb_zero(a, nb)) continue;
            nz++;
            if (!bd->id) continue;
            u64 rg = bd->range ? bd->range : nb; if (rg > cap) rg = cap; if (vbm) nvb++;
            BrbE *e = brb_take(); if (!e) break;
            e->fl = (u32)g_c5_fl; e->rec = k + 1; e->kind = X->kind; e->vs = X->vs; e->ps = X->ps; e->binding = bd->binding; e->type = bd->type; e->wr = span && (g_nm_bl[i] >> 31);
            e->a = a; e->n = nb; e->id = bd->id; e->off = bd->offset; e->range = rg; e->gh = cbd_fnv((const u8 *)a, nb); e->gnz = 0; e->psm = (u32)psm; if (psm) if (!g_brb_nobin) brb_bin(e, ".game.bin", (const void *)a, nb);
            brb_origin((const u32 *)X->push, a, e->org);
            mem_copy(e->src, span ? (e->wr ? "span-wr" : "span") : g_c5_bsrc && g_c5_bsrc[i] ? "copy" : "other", 8);
            brb_pub(e); UdrReadbackBuffer r = {bd->id, brb_tag(e), bd->offset, rg}; c5_emit_rec(UDR_OP_READBACK_BUFFER, &r, sizeof r);
            ne++; } }
    c5_unlock();
    for (u32 q3 = 0; q3 < g_brb_head - h0_; q3++) { const BrbE *e = &g_brb_e[(h0_ + q3) % BRB_RING]; if (!e->img || e->fl != (u32)g_c5_fl) continue;   /* w46_m9_13: registry record of each sampled image (outside the C5 lock) */
                { u64 sf = 0, mm = 0, tb = 0; u32 v[8] = {0}; int ok = ngf_res_img_info(e->id, &sf, &mm, &tb, v); char L[400]; Sb x = {L, 0, sizeof L - 1};   /* registry record -> the frame's _img.tsv */
                  if (!ifh) { char f[320]; Sb sb = {f, 0, sizeof f}; char t[24]; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_bindrb_"); fmt_dec(t, (u32)g_c5_fl); sb_s(&sb, t); sb_s(&sb, "_img.tsv"); f[sb.n] = 0; ifh = plat_open_write(f);
                      if (ifh) plat_write(ifh, "rec\tbinding\tid\tbase_mip\tmip_count\tregistry\tsurf\tmem\ttb\tfamily\tfirst\tlevels\tmask\tw\th\tfmt\tsd\n"); }
                  c5_dec(&x, e->rec); sb_s(&x, "\t"); c5_dec(&x, e->binding); sb_s(&x, "\t"); c5_hex(&x, e->id); sb_s(&x, "\t"); c5_dec(&x, e->bm); sb_s(&x, "\t"); c5_dec(&x, e->mc); sb_s(&x, "\t"); c5_dec(&x, ok);
                  sb_s(&x, "\t"); c5_hex(&x, sf); sb_s(&x, "\t"); c5_hex(&x, mm); sb_s(&x, "\t"); c5_hex(&x, tb); for (u32 q2 = 0; q2 < 8; q2++) { sb_s(&x, "\t"); if (q2 == 3) c5_hex(&x, v[q2]); else c5_dec(&x, v[q2]); }
                  sb_s(&x, "\n"); L[x.n] = 0; if (ifh) plat_write(ifh, L); } }
    if (ifh) plat_close(ifh);
    g_brb_n = ne;
    say("  w46 BINDRB: NGF frame "); say_dec((i64)g_c5_fl); say(" (process flip "); say_dec((i64)g_flips); say("): buffer bindings "); say_dec((i64)nall);
    say(", reading all-zero game memory "); say_dec((i64)nz); say(", GPU read-backs emitted "); say_dec((i64)ne); say(ne >= BRB_MAX ? " (cap)" : ""); say(", ring skips "); say_dec((i64)g_brb_full); say(", stray deliveries "); say_dec((i64)g_brb_stray); say("\n");
    if (g_brb_vb1) { g_brb_vbrec += nvr; g_brb_vbb += nvb; say("  w46 BRBVB USE: NGF frame "); say_dec((i64)g_c5_fl); say(": records with a binding in range "); say_dec((i64)nvr); say(", their buffer bindings read back "); say_dec((i64)nvb); say(", total records "); say_dec((i64)g_brb_vbrec); say("\n"); }
}
/* backend thread (ngf_c5_readback via w46_rtrb_rb): one row */
static void w46_brb_rb(u32 tag, u32 rw, u32 rh, u32 rfmt, const void *px, u64 bytes) {
    if (!g_brb_e || tag - BRB_TAG >= BRB_RING) return;
    BrbE *e = &g_brb_e[tag - BRB_TAG];
    if (__atomic_load_n(&e->st, __ATOMIC_ACQUIRE) != 1) { __atomic_add_fetch(&g_brb_stray, 1, __ATOMIC_RELAXED); return; }   /* n242: never written under another record's identity */
    if (!g_brb_fh) {   /* n242: ONE file for every frame (was one per frame, re-opened - and truncated - whenever deliveries of two frames interleaved) */
        char p[300]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_bindrb.tsv"); p[sb.n] = 0;
        g_brb_fh = plat_open_write(p); g_brb_fhfl = e->fl;
        say("  w46 BINDRB: rows -> "); say(p); say(g_brb_fh ? "\n" : " - could not open\n");
        if (g_brb_fh) plat_write(g_brb_fh, "frame\trec\tkind\tvs\tps\tbinding\ttype\twr\torigin\taddr\tbytes\tsrc\tgpu_id\toffset\trange\tgame_nz\tgame_hash\tgpu_nz\tgpu_hash\tgpu_first64\n"); }
    if (!g_brb_fh) { __atomic_store_n(&e->st, 0, __ATOMIC_RELEASE); return; }
    if (e->img) { e->off = ((u64)rw << 32) | rh; e->range = bytes; e->a = ((u64)rfmt << 32) | ((u64)e->bm << 8) | e->mc; e->n = bytes; }   /* row: addr = fmt<<32 | base_mip<<8 | mip_count, offset = w<<32 | h */
    if (e->psm && px && !g_brb_nobin) brb_bin(e, e->img ? ".img.bin" : ".gpu.bin", px, bytes);
    const u8 *b = (const u8 *)px; u64 nn = 0; if (b) for (u64 i = 0; i < bytes; i++) if (b[i]) nn++;
    char L[900]; Sb x = {L, 0, sizeof L - 1};
    c5_dec(&x, e->fl); sb_s(&x, "\t"); c5_dec(&x, e->rec); sb_s(&x, "\t"); c5_dec(&x, e->kind); sb_s(&x, "\t"); c5_hex(&x, e->vs); sb_s(&x, "\t"); c5_hex(&x, e->ps);
    sb_s(&x, "\t"); c5_dec(&x, e->binding); sb_s(&x, "\t"); sb_s(&x, e->idx ? (e->i32 ? "idx32" : "idx16") : e->img ? "img" : e->type == UDR_BIND_UNIFORM_BUFFER ? "ubo" : "ssbo"); sb_s(&x, "\t"); c5_dec(&x, e->idx ? e->icnt : e->wr);
    sb_s(&x, "\t"); sb_s(&x, e->org); sb_s(&x, "\t"); c5_hex(&x, e->a); sb_s(&x, "\t"); c5_dec(&x, (i64)e->n); sb_s(&x, "\t"); sb_s(&x, e->src);
    sb_s(&x, "\t"); c5_hex(&x, e->id); sb_s(&x, "\t"); c5_dec(&x, (i64)e->off); sb_s(&x, "\t"); c5_dec(&x, (i64)e->range);
    if (e->idx) { sb_s(&x, "\t"); c5_dec(&x, e->gmax); sb_s(&x, "\t"); if (b) nn = brb_imax(b, bytes, e->i32, e->icnt); } else sb_s(&x, "\t0\t");   /* w46_m9_16: index rows - game_nz / gpu_nz columns = the LARGEST INDEX of the game's / NGF's bytes, wr = index count */
    c5_hex(&x, e->gh); sb_s(&x, "\t");
    if (b) { c5_dec(&x, (i64)nn); sb_s(&x, "\t"); c5_hex(&x, cbd_fnv(b, bytes)); sb_s(&x, "\t"); cbd_hexb(&x, b, (u32)(bytes < 64 ? bytes : 64)); } else sb_s(&x, "-\t-\t-");
    sb_s(&x, "\n"); L[x.n] = 0; plat_write(g_brb_fh, L); g_brb_rows++;
    __atomic_store_n(&e->st, 0, __ATOMIC_RELEASE);   /* n242: slot free again */
}
