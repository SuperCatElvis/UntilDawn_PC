/* ngf_phash.c - w46_m9_7 T16 divergence search (coordinator 6 Dec ~22:10, user priority: the EARLIEST pass whose NGF-only output differs
   from the shadow reference, comparing inputs AND outputs): --ngf-phash LIST (development, default OFF; class C, measurement only -
   nothing executed or written to game memory changes; each listed frame costs one synchronous read-back per target per pass).
   Included by ngf_rtrb.c (hooks shared with --ngf-rt-readback: ngf_c5.c c5_pass_rb + ngf_c5_readback, record-time note in c5_end_t).
   For every NGF pass executed in a listed NGF frame (C5 flip, the same frame numbering as --ngf-rtdump / --ngf-cbdump; NGF-only and
   shadow runs alike) each colour target and the depth target are read back after the pass (UDR_OP_READBACK = the backend's
   synchronous copy, outside the pass) and one row goes to Logs\captures\ngf_phash_F.tsv:
     frame, pass (ordinal in the frame), tgt (c0..c7 / d), image id, game base (record-time note of the colour target; 0 = not noted),
     w, h, format, hash (FNV-1a over 64-bit words of all bytes), nz (non-zero texels per mille), bad (NaN / Inf texels), m0..m3
     (per-channel mean x 1000), g00..g33 (4x4 grid of the mean of the first three channels x 1000).
   Means / grid / nz / bad are over a regular sample of at most ~65536 texels (every s-th texel and row); the hash covers every byte.
   Formats not decoded here (block-compressed, integer) get the hash only ('-'). Native code only: no PS4 register or command words.
   w46_m9_10 --ngf-phash-draw HEX (dev, default OFF, measurement only; needs --ngf-phash): in every listed frame, after EVERY draw whose
   colour target 0 is the game target at base HEX (record-time note), the open pass is ended, target 0 read back, and the pass begun
   again (all loads are LOAD, as the solo / feedback splits) -> extra rows in ngf_phash_F.tsv (columns draw = running number in the
   frame, order = k + 1 in the executed order (as rtdump / cbdump rec), ps; pass-end rows have draw 0) + one row per such draw in
   ngf_phdraw_F.tsv: pass, draw, order, kind, count, instances, vs, ps, blend / depth state, the 32 user-data dwords and the bindings.
   At most PD_MAX draws per frame. Given without --ngf-phash -> exit 82; no draw matched in any listed frame -> '***' line + exit 82. */
enum { PH_MAX = 16, PH_N = 8192, PH_TAG = 0x4E3B0000, PD_MAX = 512, PD_EXIT = 82 };
typedef struct { u32 fl, pass, slot, id; u64 base; u32 draw, order; u64 ps; } PhE;
static u32 g_pd_fl, g_pd_n, g_pd_said, g_pd_chk, g_pd_fhfl = ~0u; static u64 g_pd_tot; static void *g_pd_fh;
static u32 g_ph_fl[PH_MAX], g_ph_nfl; static PhE g_ph_e[PH_N]; static u32 g_ph_head, g_ph_curfl, g_ph_pass, g_ph_said;
static void *g_ph_fh; static u32 g_ph_fhfl; static u64 g_ph_rows, g_ph_emit;
static int rtrb_get(u32 id, RtrbNote *o);
static void dd_rb(const PhE *e, u32 w, u32 h, u32 fmt, const void *px, u64 bytes);   /* w46_m9_30 */
static void gb_rb(const PhE *e, u32 w, u32 h, u32 fmt, const void *px, u64 bytes);   /* w46_m9_32 */
static void si_rb(const PhE *e, u32 w, u32 h, u32 fmt, const void *px, u64 bytes);   /* w46_m9_32 */
static void ph_parse(const char *q) {   /* e3_loader.c option parser: N | A,B,... | A:B:S (as --ngf-rtdump) */
    while (*q) { u64 v[3] = {0, 0, 0}; int k = 0;
        for (;;) { while (*q >= '0' && *q <= '9') v[k] = v[k] * 10 + (u64)(*q++ - '0'); if (*q == ':' && k < 2) { q++; k++; continue; } break; }
        if (k == 0) { if (v[0] && g_ph_nfl < PH_MAX) g_ph_fl[g_ph_nfl++] = (u32)v[0]; }
        else { u64 st = k == 2 && v[2] ? v[2] : 1; for (u64 f = v[0]; f && f <= v[1] && g_ph_nfl < PH_MAX; f += st) g_ph_fl[g_ph_nfl++] = (u32)f; }
        while (*q && *q != ',') q++; if (*q) q++; }
    g_ngf_phash = g_ph_nfl;
}
static int ph_listed(u32 fl) { for (u32 j = 0; j < g_ph_nfl; j++) if (g_ph_fl[j] == fl) return 1; return 0; }
static float ph_bits(u32 b) { float f; mem_copy(&f, &b, 4); return f; }
static float ph_h2f(u32 h) {   /* IEEE half -> float */
    u32 s = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023; float v;
    if (!e) v = (float)m * (1.0f / 16777216.0f);
    else if (e == 31) v = ph_bits(0x7F800000u | (m << 13));
    else v = ph_bits(((e - 15 + 127) << 23) | (m << 13));
    return s ? -v : v;
}
static float ph_uf(u32 x, u32 mb) {   /* unsigned 5-bit-exponent float (R11G11B10: mb 6 / 5) */
    u32 e = (x >> mb) & 31, m = x & ((1u << mb) - 1);
    if (!e) return (float)m * (1.0f / 16384.0f) / (float)(1u << mb);
    if (e == 31) return ph_bits(0x7F800000u | (m << (23 - mb)));
    return ph_bits(((e - 15 + 127) << 23) | (m << (23 - mb)));
}
static u32 ph_rd16(const u8 *q) { return (u32)q[0] | (u32)q[1] << 8; }
static u32 ph_rd32(const u8 *q) { return (u32)q[0] | (u32)q[1] << 8 | (u32)q[2] << 16 | (u32)q[3] << 24; }
static u32 ph_dec(u32 fmt, const u8 *q, float *o) {   /* channels decoded (0 = not decoded here) */
    switch (fmt) {
    case UDR_FMT_R8_UNORM: o[0] = q[0] / 255.0f; return 1;
    case UDR_FMT_R8G8_UNORM: o[0] = q[0] / 255.0f; o[1] = q[1] / 255.0f; return 2;
    case UDR_FMT_R8G8B8A8_UNORM: case UDR_FMT_R8G8B8A8_SRGB: for (u32 c = 0; c < 4; c++) o[c] = q[c] / 255.0f; return 4;
    case UDR_FMT_B8G8R8A8_UNORM: case UDR_FMT_B8G8R8A8_SRGB: o[0] = q[2] / 255.0f; o[1] = q[1] / 255.0f; o[2] = q[0] / 255.0f; o[3] = q[3] / 255.0f; return 4;
    case UDR_FMT_R16_FLOAT: o[0] = ph_h2f(ph_rd16(q)); return 1;
    case UDR_FMT_R16G16_FLOAT: for (u32 c = 0; c < 2; c++) o[c] = ph_h2f(ph_rd16(q + 2 * c)); return 2;
    case UDR_FMT_R16G16B16A16_FLOAT: for (u32 c = 0; c < 4; c++) o[c] = ph_h2f(ph_rd16(q + 2 * c)); return 4;
    case UDR_FMT_R16_UNORM: case UDR_FMT_D16_UNORM: o[0] = ph_rd16(q) / 65535.0f; return 1;
    case UDR_FMT_R16G16_UNORM: for (u32 c = 0; c < 2; c++) o[c] = ph_rd16(q + 2 * c) / 65535.0f; return 2;
    case UDR_FMT_R16G16B16A16_UNORM: for (u32 c = 0; c < 4; c++) o[c] = ph_rd16(q + 2 * c) / 65535.0f; return 4;
    case UDR_FMT_R32_FLOAT: case UDR_FMT_D32_FLOAT: case UDR_FMT_D32_FLOAT_S8_UINT: o[0] = ph_bits(ph_rd32(q)); return 1;
    case UDR_FMT_R32G32_FLOAT: for (u32 c = 0; c < 2; c++) o[c] = ph_bits(ph_rd32(q + 4 * c)); return 2;
    case UDR_FMT_R32G32B32A32_FLOAT: for (u32 c = 0; c < 4; c++) o[c] = ph_bits(ph_rd32(q + 4 * c)); return 4;
    case UDR_FMT_R11G11B10_FLOAT: { u32 v = ph_rd32(q); o[0] = ph_uf(v & 0x7FF, 6); o[1] = ph_uf((v >> 11) & 0x7FF, 6); o[2] = ph_uf(v >> 22, 5); return 3; }
    case UDR_FMT_A2B10G10R10_UNORM: { u32 v = ph_rd32(q); o[0] = (v & 1023) / 1023.0f; o[1] = ((v >> 10) & 1023) / 1023.0f; o[2] = ((v >> 20) & 1023) / 1023.0f; o[3] = (v >> 30) / 3.0f; return 4; }
    default: return 0; }
}
static void ph_say_active(void) {
    if (g_ph_said) return; g_ph_said = 1;
    say("  w46 PHASH (--ngf-phash, dev, w46_m9_7): ACTIVE - "); say_dec((i64)g_ph_nfl);
    say(" NGF frames: every pass's colour + depth targets read back after the pass -> captures/ngf_phash_F.tsv (hash, non-zero, means, 4x4 grid)\n");
}
/* pass end (submit thread, c5_pass_rb, outside the pass) */
static void w46_ph_pass(const UdrBeginPass *p) {
    ph_say_active();
    u32 fl = (u32)g_c5_fl; if (!ph_listed(fl)) return;
    if (fl != g_ph_curfl) { g_ph_curfl = fl; g_ph_pass = 0; }
    u32 pass = ++g_ph_pass;
    for (u32 i = 0; i <= 8; i++) {
        u32 id, mip, layer;
        if (i < 8) { if (i >= p->ncolor) continue; id = p->color[i].image; mip = p->color[i].mip; layer = p->color[i].layer; }
        else { id = p->depth.image; mip = p->depth.mip; layer = p->depth.layer; }
        if (!id) continue;
        PhE *e = &g_ph_e[g_ph_head % PH_N]; RtrbNote t;
        e->fl = fl; e->pass = pass; e->slot = i; e->id = id; e->base = i < 8 && rtrb_get(id, &t) ? t.base : 0; e->draw = 0; e->order = 0; e->ps = 0;
        UdrReadback r = {id, mip, layer, PH_TAG + g_ph_head % PH_N}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r);
        g_ph_head++; g_ph_emit++; }
}
/* backend thread (ngf_c5_readback): one row */
static void w46_ph_rb(u32 tag, u32 w, u32 h, u32 fmt, const void *px, u64 bytes) {
    const PhE *e = &g_ph_e[tag - PH_TAG];
    if (e->slot == 9) { dd_rb(e, w, h, fmt, px, bytes); return; }   /* w46_m9_30 --ngf-depth-draw (DD_SLOT) */
    if (e->slot >= 10 && e->slot <= 16) { gb_rb(e, w, h, fmt, px, bytes); return; }   /* w46_m9_32 --ngf-gbuf-dump (GB_SLOT0 + target) */
    if (e->slot == 17) { si_rb(e, w, h, fmt, px, bytes); return; }   /* w46_m9_32 --ngf-simg-dump (SI_SLOT) */
    if (!g_ngf_phash) return;
    if (!g_ph_fh || g_ph_fhfl != e->fl) {
        if (g_ph_fh) plat_close(g_ph_fh);
        char p[300]; Sb sb = {p, 0, sizeof p}; char t[24]; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_phash_"); fmt_dec(t, e->fl); sb_s(&sb, t); sb_s(&sb, ".tsv"); p[sb.n] = 0;
        g_ph_fh = plat_open_write(p); g_ph_fhfl = e->fl;
        say("  w46 PHASH: NGF frame "); say_dec((i64)e->fl); say(" (process flip "); say_dec((i64)g_flips); say(") -> "); say(p); say(g_ph_fh ? "\n" : " - could not open\n");
        if (g_ph_fh) plat_write(g_ph_fh, "frame\tpass\ttgt\tid\tbase\tw\th\tfmt\thash\tnz\tbad\tm0\tm1\tm2\tm3\tg00\tg01\tg02\tg03\tg10\tg11\tg12\tg13\tg20\tg21\tg22\tg23\tg30\tg31\tg32\tg33\tdraw\torder\tps\n"); }
    if (!g_ph_fh) return;
    u32 bpp = udr_format_bytes(fmt); u64 n = (u64)w * h; int ok = px && bpp && n && n * bpp <= bytes;
    u64 hs = 0xcbf29ce484222325ull;
    if (px) { const u8 *b = (const u8 *)px; u64 i = 0; for (; i + 8 <= bytes; i += 8) { u64 v; mem_copy(&v, b + i, 8); hs ^= v; hs *= 0x100000001b3ull; } for (; i < bytes; i++) { hs ^= b[i]; hs *= 0x100000001b3ull; } }
    double ms[4] = {0, 0, 0, 0}, gs[16]; u64 gn[16], ns = 0, nz = 0, bad = 0; u32 nch = 0;
    for (u32 k = 0; k < 16; k++) { gs[k] = 0; gn[k] = 0; }
    if (ok) { u32 s = 1; while ((u64)(w / s + 1) * (h / s + 1) > 65536) s++;
        for (u32 y = 0; y < h; y += s) for (u32 x = 0; x < w; x += s) {
            const u8 *q = (const u8 *)px + ((u64)y * w + x) * bpp; u32 any = 0; for (u32 z = 0; z < bpp; z++) any |= q[z]; ns++; if (any) nz++;
            float o[4] = {0, 0, 0, 0}; u32 c = ph_dec(fmt, q, o); if (!c) continue; nch = c; int nb = 0;
            for (u32 j = 0; j < c; j++) { u32 bb; mem_copy(&bb, &o[j], 4); if ((bb & 0x7F800000u) == 0x7F800000u) nb = 1; }
            if (nb) { bad++; continue; }
            for (u32 j = 0; j < c; j++) ms[j] += o[j];
            u32 c3 = c < 3 ? c : 3; double l = 0; for (u32 j = 0; j < c3; j++) l += o[j]; l /= c3;
            u32 g = (u32)((u64)y * 4 / h) * 4 + (u32)((u64)x * 4 / w); gs[g] += l; gn[g]++; } }
    char L[700]; Sb x = {L, 0, sizeof L - 1};
    c5_dec(&x, e->fl); sb_s(&x, "\t"); c5_dec(&x, e->pass); sb_s(&x, "\t"); if (e->slot < 8) { sb_s(&x, "c"); c5_dec(&x, e->slot); } else sb_s(&x, "d");
    sb_s(&x, "\t"); c5_hex(&x, e->id); sb_s(&x, "\t"); c5_hex(&x, e->base); sb_s(&x, "\t"); c5_dec(&x, w); sb_s(&x, "\t"); c5_dec(&x, h); sb_s(&x, "\t"); c5_dec(&x, fmt);
    sb_s(&x, "\t"); c5_hex(&x, hs); sb_s(&x, "\t");
    if (ok) c5_dec(&x, ns ? (i64)(nz * 1000 / ns) : 0); else sb_s(&x, "-"); sb_s(&x, "\t");
    if (ok && nch) c5_dec(&x, (i64)bad); else sb_s(&x, "-");
    u64 good = ns > bad ? ns - bad : 0;
    for (u32 j = 0; j < 4; j++) { sb_s(&x, "\t"); if (ok && nch > j && good) c5_dec(&x, (i64)(ms[j] / (double)good * 1000.0)); else sb_s(&x, "-"); }
    for (u32 k = 0; k < 16; k++) { sb_s(&x, "\t"); if (ok && nch && gn[k]) c5_dec(&x, (i64)(gs[k] / (double)gn[k] * 1000.0)); else sb_s(&x, "-"); }
    sb_s(&x, "\t"); c5_dec(&x, e->draw); sb_s(&x, "\t"); c5_dec(&x, e->order); sb_s(&x, "\t"); c5_hex(&x, e->ps);
    sb_s(&x, "\n"); L[x.n] = 0; plat_write(g_ph_fh, L); g_ph_rows++;
}
/* ---- w46_m9_10 --ngf-phash-draw ---- */
static void ph_parse_draw(const char *q) { u64 v = 0; if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) q += 2;
    for (;; q++) { char c = *q; int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; if (d < 0) break; v = v * 16 + (u64)d; }
    g_ngf_phdraw = v; }
static void pd_row(const NgfX *X, u32 k, u32 fl, u32 pass, u32 d) {   /* submit thread (c5_execute_b) */
    if (!g_pd_fh || g_pd_fhfl != fl) {
        if (g_pd_fh) plat_close(g_pd_fh);
        char p[300]; Sb sb = {p, 0, sizeof p}; char t[24]; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_phdraw_"); fmt_dec(t, fl); sb_s(&sb, t); sb_s(&sb, ".tsv"); p[sb.n] = 0;
        g_pd_fh = plat_open_write(p); g_pd_fhfl = fl;
        if (g_pd_fh) plat_write(g_pd_fh, "frame\tpass\tdraw\torder\tkind\tcount\tinst\tvs\tps\tpipe\tblend0\tdepth\tpush\tbindings\n"); }
    if (!g_pd_fh) return;
    static char L[6000]; Sb x = {L, 0, sizeof L - 2};
    c5_dec(&x, fl); sb_s(&x, "\t"); c5_dec(&x, pass); sb_s(&x, "\t"); c5_dec(&x, d); sb_s(&x, "\t"); c5_dec(&x, k + 1); sb_s(&x, "\t"); c5_dec(&x, X->kind); sb_s(&x, "\t"); c5_dec(&x, X->count); sb_s(&x, "\t"); c5_dec(&x, X->ninst);
    sb_s(&x, "\t"); c5_hex(&x, X->vs); sb_s(&x, "\t"); c5_hex(&x, X->ps); sb_s(&x, "\t"); c5_dec(&x, X->pipe); sb_s(&x, "\t");
    const UdrPipelineCreate *pc = !X->irp && X->pipe < NSH_PIPE_N ? g_nsh_pipe[X->pipe].xpc : 0;
    if (pc && pc->ncolor) { const UdrBlend *bl = &pc->blend[0]; sb_s(&x, "en "); c5_dec(&x, bl->enable); sb_s(&x, " c "); c5_dec(&x, bl->src_color); sb_s(&x, "/"); c5_dec(&x, bl->dst_color); sb_s(&x, "/"); c5_dec(&x, bl->op_color);
        sb_s(&x, " a "); c5_dec(&x, bl->src_alpha); sb_s(&x, "/"); c5_dec(&x, bl->dst_alpha); sb_s(&x, "/"); c5_dec(&x, bl->op_alpha); sb_s(&x, " mask "); c5_dec(&x, bl->write_mask); sb_s(&x, " fmt "); c5_dec(&x, pc->color_format[0]); }
    else sb_s(&x, "-");
    sb_s(&x, "\t"); if (pc) { sb_s(&x, "test "); c5_dec(&x, pc->depth_test); sb_s(&x, " write "); c5_dec(&x, pc->depth_write); sb_s(&x, " cmp "); c5_dec(&x, pc->depth_compare); sb_s(&x, " cull "); c5_dec(&x, pc->cull); sb_s(&x, " topo "); c5_dec(&x, pc->topology); } else sb_s(&x, "-");
    sb_s(&x, "\t"); for (u32 i = 0; i < 32; i++) { char t[20]; nsh_hex16(t, X->push[i]); if (i) sb_s(&x, i == 16 ? "|" : " "); sb_s(&x, t + 8); }
    sb_s(&x, "\t");
    for (u32 j = 0; j < X->nb && x.n + 120 < x.cap; j++) { u32 i = X->b0 + j; const UdrBinding *b = &g_c5_b[i]; if (j) sb_s(&x, ";");
        c5_dec(&x, b->binding); sb_s(&x, ":"); c5_dec(&x, b->type); sb_s(&x, ":"); c5_hex(&x, b->id);
        if (nsh_use_of(b->type) == 2) { sb_s(&x, ":"); c5_dec(&x, (i64)b->offset); sb_s(&x, "+"); c5_dec(&x, (i64)b->range); sb_s(&x, "@"); c5_hex(&x, g_c5_bsrc ? g_c5_bsrc[i] : 0); } }
    if (!X->nb) sb_s(&x, "-");
    sb_s(&x, "\n"); L[x.n] = 0; plat_write(g_pd_fh, L);
}
static void w46_ph_draw(const void *xp, u32 k, const void *cp) {   /* c5_execute_b after a draw inside the open pass (submit thread) */
    const NgfX *X = (const NgfX *)xp; const UdrBeginPass *cur = (const UdrBeginPass *)cp;
    u32 fl = (u32)g_c5_fl; if (!ph_listed(fl) || !cur->ncolor || !cur->color[0].image) return;
    RtrbNote t; if (!rtrb_get(cur->color[0].image, &t) || t.base != g_ngf_phdraw) return;
    if (fl != g_pd_fl) { g_pd_fl = fl; g_pd_n = 0; }
    if (g_pd_n >= PD_MAX) return;
    u32 pass = (g_ph_curfl == fl ? g_ph_pass : 0) + 1, d = ++g_pd_n; g_pd_tot++;
    pd_row(X, k, fl, pass, d);
    c5_emit_rec(UDR_OP_END_PASS, 0, 0);
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    PhE *e = &g_ph_e[g_ph_head % PH_N];
    e->fl = fl; e->pass = pass; e->slot = 0; e->id = cur->color[0].image; e->base = t.base; e->draw = d; e->order = k + 1; e->ps = X->ps;
    UdrReadback r = {e->id, cur->color[0].mip, cur->color[0].layer, PH_TAG + g_ph_head % PH_N}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r);
    g_ph_head++; g_ph_emit++;
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    c5_emit_rec(UDR_OP_BEGIN_PASS, cur, sizeof *cur);
}
/* ---- w46_m9_30 --ngf-depth-draw F[:N[:A:B]] (dev, default OFF, measurement only; coordinator 8 Dec 22:55, spec w47 23:00, T21) ----
   In NGF frame F only, in every pass with 6 colour targets and a 1920x1080 depth target (the main pass): after every N-th draw of that
   pass (default 64), after EVERY draw whose executed order (k + 1 = the 'rec' of rtdump / geodump) lies in A..B, and at the pass end,
   the depth target is read back (the pass is ended and begun again around it; every load is LOAD, as the solo / feedback splits) ->
   one row in captures/ngf_ddraw_F.tsv: order of the last draw executed, its running number in the pass, the depth image, samples,
   cov = samples below 1.0 (per 10000), zero = samples equal 0 (per 10000), min / max / mean x 1e6 and the 4x4 grid of the mean x 1e6
   (the phash sampling: at most ~65536 texels). Needs no --ngf-phash. Native state only: no PS4 register or command words. */
enum { DD_SLOT = 9 };
static u32 g_dd_n = 64, g_dd_a, g_dd_b, g_dd_np, g_dd_emit, g_dd_said, g_dd_done, g_dd_lasto, g_dd_lastid; static u64 g_dd_rows; static void *g_dd_fh;
static void dd_parse(const char *q) { u64 v[4] = {0, 0, 0, 0}; int k = 0;
    for (;;) { while (*q >= '0' && *q <= '9') v[k] = v[k] * 10 + (u64)(*q++ - '0'); if (*q == ':' && k < 3) { q++; k++; continue; } break; }
    g_ngf_ddraw = (u32)v[0]; if (v[1]) g_dd_n = (u32)v[1]; g_dd_a = (u32)v[2]; g_dd_b = (u32)v[3]; }
static int dd_main(const UdrBeginPass *p) { return (u32)g_c5_fl == g_ngf_ddraw && p->ncolor == 6 && p->depth.image && p->width == 1920 && p->height == 1080; }
static void dd_emit(const UdrBeginPass *p, u32 order, u32 nd, u32 end) {   /* submit thread, OUTSIDE a pass */
    PhE *e = &g_ph_e[g_ph_head % PH_N];
    e->fl = (u32)g_c5_fl; e->pass = end; e->slot = DD_SLOT; e->id = p->depth.image; e->base = 0; e->draw = nd; e->order = order; e->ps = 0;
    UdrReadback r = {e->id, p->depth.mip, p->depth.layer, PH_TAG + g_ph_head % PH_N}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r);
    g_ph_head++; g_dd_emit++;
}
static void w46_dd_draw(u32 k, const void *cp) {   /* c5_execute_b after a draw inside the open pass (submit thread) */
    const UdrBeginPass *cur = (const UdrBeginPass *)cp; if (!dd_main(cur)) return;
    u32 nd = ++g_dd_np, o = k + 1; g_dd_lasto = o; g_dd_lastid = cur->depth.image;
    if (!(nd % g_dd_n == 0 || (g_dd_a && o >= g_dd_a && o <= g_dd_b)) || g_dd_emit >= PH_N / 2) return;
    c5_emit_rec(UDR_OP_END_PASS, 0, 0);
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    dd_emit(cur, o, nd, 0);
    { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
    c5_emit_rec(UDR_OP_BEGIN_PASS, cur, sizeof *cur);
}
static void w46_dd_pass(const void *pv) {   /* c5_pass_rb: the pass has ended (submit thread) */ const UdrBeginPass *p = (const UdrBeginPass *)pv;
    if (!dd_main(p) || g_dd_lastid != p->depth.image || !g_dd_np) return;
    dd_emit(p, g_dd_lasto, g_dd_np, 1);
}
static void dd_rb(const PhE *e, u32 w, u32 h, u32 fmt, const void *px, u64 bytes) {   /* backend thread: one row */
    if (!g_dd_fh) { char p[300]; Sb sb = {p, 0, sizeof p}; char t[24]; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_ddraw_"); fmt_dec(t, e->fl); sb_s(&sb, t); sb_s(&sb, ".tsv"); p[sb.n] = 0;
        g_dd_fh = plat_open_write(p); say("  w46 DEPTH-DRAW: NGF frame "); say_dec((i64)e->fl); say(" -> "); say(p); say(g_dd_fh ? "\n" : " - could not open\n");
        if (g_dd_fh) plat_write(g_dd_fh, "frame\torder\tdraw_in_pass\tpass_end\tid\tw\th\tfmt\tsamples\tcov\tzero\tmin\tmax\tmean\tg00\tg01\tg02\tg03\tg10\tg11\tg12\tg13\tg20\tg21\tg22\tg23\tg30\tg31\tg32\tg33\n"); }
    if (!g_dd_fh) return;
    u32 bpp = udr_format_bytes(fmt); u64 n = (u64)w * h; int ok = px && bpp && n && n * bpp <= bytes;
    double ms = 0, gs[16], mn = 1e30, mx = -1e30; u64 gn[16], ns = 0, lt = 0, ze = 0;
    for (u32 k = 0; k < 16; k++) { gs[k] = 0; gn[k] = 0; }
    if (ok) { u32 s = 1; while ((u64)(w / s + 1) * (h / s + 1) > 65536) s++;
        for (u32 y = 0; y < h; y += s) for (u32 x = 0; x < w; x += s) {
            float o[4] = {0, 0, 0, 0}; if (!ph_dec(fmt, (const u8 *)px + ((u64)y * w + x) * bpp, o)) { ok = 0; break; }
            double v = o[0]; ns++; if (v < 1.0) lt++; if (v == 0.0) ze++; if (v < mn) mn = v; if (v > mx) mx = v; ms += v;
            u32 g = (u32)((u64)y * 4 / h) * 4 + (u32)((u64)x * 4 / w); gs[g] += v; gn[g]++; } }
    char L[700]; Sb x = {L, 0, sizeof L - 1};
    c5_dec(&x, e->fl); sb_s(&x, "\t"); c5_dec(&x, e->order); sb_s(&x, "\t"); c5_dec(&x, e->draw); sb_s(&x, "\t"); c5_dec(&x, e->pass); sb_s(&x, "\t"); c5_hex(&x, e->id);
    sb_s(&x, "\t"); c5_dec(&x, w); sb_s(&x, "\t"); c5_dec(&x, h); sb_s(&x, "\t"); c5_dec(&x, fmt); sb_s(&x, "\t"); c5_dec(&x, (i64)ns);
    if (ok && ns) { sb_s(&x, "\t"); c5_dec(&x, (i64)(lt * 10000 / ns)); sb_s(&x, "\t"); c5_dec(&x, (i64)(ze * 10000 / ns)); sb_s(&x, "\t"); c5_dec(&x, (i64)(mn * 1e6)); sb_s(&x, "\t"); c5_dec(&x, (i64)(mx * 1e6));
        sb_s(&x, "\t"); c5_dec(&x, (i64)(ms / (double)ns * 1e6)); for (u32 k = 0; k < 16; k++) { sb_s(&x, "\t"); if (gn[k]) c5_dec(&x, (i64)(gs[k] / (double)gn[k] * 1e6)); else sb_s(&x, "-"); } }
    else for (u32 k = 0; k < 21; k++) sb_s(&x, "\t-");
    sb_s(&x, "\n"); L[x.n] = 0; plat_write(g_dd_fh, L); g_dd_rows++;
}
static void w46_dd_frame(void) {   /* frame end (w46_ph_frame) */
    if (!g_dd_said) { g_dd_said = 1;
        say("  w46 DEPTH-DRAW (--ngf-depth-draw, dev, w46_m9_30, measurement only): ACTIVE - NGF frame "); say_dec((i64)g_ngf_ddraw); say(", main pass (6 colour targets + 1920x1080 depth): depth read back after every ");
        say_dec((i64)g_dd_n); say(" draws"); if (g_dd_a) { say(" and after every draw of order "); say_dec((i64)g_dd_a); say(" - "); say_dec((i64)g_dd_b); } say(" and at the pass end -> captures/ngf_ddraw_F.tsv\n"); }
    if (g_dd_done || (u32)g_c5_fl < g_ngf_ddraw) return; g_dd_done = 1;
    say("  w46 DEPTH-DRAW: NGF frame "); say_dec((i64)g_ngf_ddraw); say(": main-pass draws "); say_dec((i64)g_dd_np); say(", depth read-backs emitted "); say_dec((i64)g_dd_emit);
    say(" (0 = NOT exercised); the pass was ended and resumed with LOAD at each one, so this frame's picture is not a reference\n");
    if (!g_dd_emit) { say("*** w46 DEPTH-DRAW: no main pass matched in the listed frame - the option never engaged (the run goes on)\n"); }
}
/* w46_m9_32 --ngf-gbuf-dump LIST (development, default OFF; MEASUREMENT ONLY; coordinator 9 Dec 01:45, user question 10.31 skin transition).
   LIST as --ngf-rtdump (N | A,B | A:B:S, NGF frames, at most GB_FL). In a listed frame, at the END of each pass with 6 colour targets (the
   first GB_PP such passes of the frame): the six colour targets and the depth target are read back and written as raw linear texels to
   captures/ngf_gbuf_<frame>_p<pass>_t<target 0-5, 6 = depth>_f<UdrFormat>_<w>x<h>.raw (converted to pictures off line). Nothing drawn changes:
   the read-backs are emitted after the pass has ended. Native state only (NGF's own pass record and Vulkan images): no E6 symbol, no PS4
   register or command word. */
enum { GB_SLOT0 = 10, GB_FL = 24, GB_PP = 3 };
static u32 g_gb_fl[GB_FL], g_gb_nfl, g_gb_emit, g_gb_files, g_gb_fail, g_gb_said, g_gb_cur = ~0u, g_gb_pass, g_gb_frames;
static void gb_parse(const char *q) {
    g_ngf_gbuf = 1;
    while (q && *q) { u64 v[3] = {0, 0, 0}; int k = 0;
        for (;;) { while (*q >= '0' && *q <= '9') v[k] = v[k] * 10 + (u64)(*q++ - '0'); if (*q == ':' && k < 2) { q++; k++; continue; } break; }
        if (k == 0) { if (v[0] && g_gb_nfl < GB_FL) g_gb_fl[g_gb_nfl++] = (u32)v[0]; }
        else { u64 st = k == 2 && v[2] ? v[2] : 1; for (u64 f = v[0]; f && f <= v[1] && g_gb_nfl < GB_FL; f += st) g_gb_fl[g_gb_nfl++] = (u32)f; }
        while (*q && *q != ',') q++; if (*q) q++; }
}
static void w46_gb_pass(const void *pv) {   /* c5_pass_rb: the pass has ended (submit thread, outside a pass) */
    const UdrBeginPass *p = (const UdrBeginPass *)pv; u32 fl = (u32)g_c5_fl, hit = 0;
    if (p->ncolor != 6) return;
    for (u32 j = 0; j < g_gb_nfl; j++) if (g_gb_fl[j] == fl) hit = 1;
    if (!hit) return;
    if (g_gb_cur != fl) { g_gb_cur = fl; g_gb_pass = 0; g_gb_frames++; }
    if (g_gb_pass >= GB_PP) return;
    for (u32 i = 0; i < 7; i++) {
        u32 id = i < 6 ? p->color[i].image : p->depth.image, mip = i < 6 ? p->color[i].mip : p->depth.mip, layer = i < 6 ? p->color[i].layer : p->depth.layer;
        if (!id) continue;
        PhE *e = &g_ph_e[g_ph_head % PH_N];
        e->fl = fl; e->pass = g_gb_pass; e->slot = GB_SLOT0 + i; e->id = id; e->base = 0; e->draw = 0; e->order = 0; e->ps = 0;
        UdrReadback r = {id, mip, layer, PH_TAG + g_ph_head % PH_N}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r);
        g_ph_head++; g_gb_emit++; }
    g_gb_pass++;
}
static void gb_rb(const PhE *e, u32 w, u32 h, u32 fmt, const void *px, u64 bytes) {   /* backend thread: one file */
    u32 bpp = udr_format_bytes(fmt); u64 n = (u64)w * h * bpp; if (!px || !n || n > bytes) n = px ? bytes : 0;
    char p[320]; Sb sb = {p, 0, sizeof p - 1};
    sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_gbuf_"); sb_d(&sb, (i64)e->fl); sb_s(&sb, "_p"); sb_d(&sb, (i64)e->pass); sb_s(&sb, "_t"); sb_d(&sb, (i64)(e->slot - GB_SLOT0));
    sb_s(&sb, "_f"); sb_d(&sb, (i64)fmt); sb_s(&sb, "_"); sb_d(&sb, (i64)w); sb_s(&sb, "x"); sb_d(&sb, (i64)h); sb_s(&sb, ".raw"); p[sb.n] = 0;
    void *f = n ? plat_open_write(p) : 0; if (!f) { g_gb_fail++; return; }
    plat_write_bin(f, px, n); plat_close(f); g_gb_files++;
}
static void w46_gb_frame(void) {   /* frame end (w46_ph_frame) */
    if (!g_gb_said) { g_gb_said = 1;
        say("  w46 GBUF-DUMP (--ngf-gbuf-dump, dev, w46_m9_32, measurement only): ACTIVE - "); say_dec((i64)g_gb_nfl); say(" listed NGF frames; at the end of each pass with 6 colour targets (first 3 per frame) the colour targets and the depth target are read back -> captures/ngf_gbuf_<frame>_p<pass>_t<target>_f<format>_<w>x<h>.raw\n"); }
    if (!g_gb_nfl || (u32)g_c5_fl != g_gb_fl[g_gb_nfl - 1] + 2) return;
    say("  w46 GBUF-DUMP: listed frames with a 6-target pass "); say_dec((i64)g_gb_frames); say(" of "); say_dec((i64)g_gb_nfl); say(", read-backs emitted "); say_dec((i64)g_gb_emit);
    say(" (0 = NOT exercised), files written "); say_dec((i64)g_gb_files); say(", not written "); say_dec((i64)g_gb_fail); say("\n");
    if (!g_gb_emit) say("*** w46 GBUF-DUMP: no pass with 6 colour targets in any listed frame - the option never engaged (the run goes on)\n");
}
/* w46_m9_32 --ngf-simg-dump F:A:B (development, default OFF; MEASUREMENT ONLY; T21 hand-over from w47 9 Dec 01:55: the covering draws are
   tree meshes whose vertex shader displaces the position from sampled images). In NGF frame F, after each draw of executed order A..B inside
   an open pass: one row per sampled-image binding in captures/ngf_simg_F.tsv (binding, image, view fields, and the image's format / size from
   the --ngf-life table, which must be active) and, for every image not block-compressed and not dumped before (at most SI_MAX), a read-back
   of its bound base level / base layer -> captures/ngf_simg_<F>_o<order>_b<binding>_f<format>_<w>x<h>.raw. The pass is ended and resumed
   with LOAD around the read-backs of a draw (as --ngf-depth-draw). Native state only: no E6 symbol, no PS4 register or command word. */
enum { SI_SLOT = 17, SI_MAX = 64 };
static u32 g_si_a, g_si_b, g_si_ids[SI_MAX], g_si_nid, g_si_emit, g_si_rows, g_si_files, g_si_fail, g_si_draws, g_si_said, g_si_done; static void *g_si_fh;
static void si_parse(const char *q) { u64 v[3] = {0, 0, 0}; int k = 0;
    for (;;) { while (*q >= '0' && *q <= '9') v[k] = v[k] * 10 + (u64)(*q++ - '0'); if (*q == ':' && k < 2) { q++; k++; continue; } break; }
    g_ngf_simg = (u32)v[0]; g_si_a = (u32)v[1]; g_si_b = v[2] ? (u32)v[2] : (u32)v[1]; }
static int si_bc(u32 f) { return (f >= UDR_FMT_BC1_UNORM && f <= UDR_FMT_BC7_SRGB) || f == UDR_FMT_BC4_SNORM || f == UDR_FMT_BC5_SNORM || f == UDR_FMT_BC6H_SFLOAT; }
static void w46_si_draw(const void *xp, u32 k, const void *cp) {   /* c5_execute_b after a draw inside the open pass (submit thread) */
    const NgfX *X = (const NgfX *)xp; const UdrBeginPass *cur = (const UdrBeginPass *)cp; u32 o = k + 1, fl = (u32)g_c5_fl, split = 0;
    if (fl != g_ngf_simg || o < g_si_a || o > g_si_b || !X->nb) return;
    if (!g_si_fh) { char p[300]; Sb sb = {p, 0, sizeof p - 1}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_simg_"); sb_d(&sb, (i64)fl); sb_s(&sb, ".tsv"); p[sb.n] = 0;
        g_si_fh = plat_open_write(p); if (!g_si_fh) return;
        plat_write(g_si_fh, "frame\torder\tbinding\ttype\tid\tbase_mip\tmip_count\tbase_layer\tlayer_count\tview_format\tswizzle\timg_type\timg_fmt\timg_w\timg_h\timg_mips\timg_usage\tcreated_flip\tdumped\n"); }
    g_si_draws++;
    for (u32 j = 0; j < X->nb; j++) { const UdrBinding *b = &g_c5_b[X->b0 + j];
        if (b->type != UDR_BIND_SAMPLED_IMAGE && b->type != UDR_BIND_COMBINED) continue;
        NlImg *m = nl_get(b->id); u32 dump = 0, seen = 0;
        for (u32 i = 0; i < g_si_nid; i++) if (g_si_ids[i] == b->id) seen = 1;
        if (m && !seen && !si_bc(m->fmt) && g_si_nid < SI_MAX && b->id) { dump = 1; g_si_ids[g_si_nid++] = b->id; }
        char L[400]; Sb x = {L, 0, sizeof L - 1};
        c5_dec(&x, fl); sb_s(&x, "\t"); c5_dec(&x, o); sb_s(&x, "\t"); c5_dec(&x, b->binding); sb_s(&x, "\t"); c5_dec(&x, b->type); sb_s(&x, "\t"); c5_hex(&x, b->id);
        sb_s(&x, "\t"); c5_dec(&x, b->base_mip); sb_s(&x, "\t"); c5_dec(&x, b->mip_count); sb_s(&x, "\t"); c5_dec(&x, b->base_layer); sb_s(&x, "\t"); c5_dec(&x, b->layer_count);
        sb_s(&x, "\t"); c5_dec(&x, b->view_format); sb_s(&x, "\t"); c5_hex(&x, b->swizzle);
        if (m) { sb_s(&x, "\t"); c5_dec(&x, m->type); sb_s(&x, "\t"); c5_dec(&x, m->fmt); sb_s(&x, "\t"); c5_dec(&x, m->w); sb_s(&x, "\t"); c5_dec(&x, m->h); sb_s(&x, "\t"); c5_dec(&x, m->mips);
            sb_s(&x, "\t"); c5_hex(&x, m->usage); sb_s(&x, "\t"); c5_dec(&x, m->cr_flip); }
        else sb_s(&x, "\t-\t-\t-\t-\t-\t-\t-");
        sb_s(&x, "\t"); c5_dec(&x, dump); sb_s(&x, "\n"); L[x.n] = 0; plat_write(g_si_fh, L); g_si_rows++;
        if (!dump) continue;
        if (!split) { split = 1; c5_emit_rec(UDR_OP_END_PASS, 0, 0); { UdrBarrier bb = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &bb, sizeof bb); } }
        PhE *e = &g_ph_e[g_ph_head % PH_N];
        e->fl = fl; e->pass = b->binding; e->slot = SI_SLOT; e->id = b->id; e->base = 0; e->draw = 0; e->order = o; e->ps = 0;
        UdrReadback r = {b->id, b->base_mip, b->base_layer, PH_TAG + g_ph_head % PH_N}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r);
        g_ph_head++; g_si_emit++; }
    if (split) { { UdrBarrier bb = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &bb, sizeof bb); } c5_emit_rec(UDR_OP_BEGIN_PASS, cur, sizeof *cur); }
}
static void si_rb(const PhE *e, u32 w, u32 h, u32 fmt, const void *px, u64 bytes) {   /* backend thread: one file */
    u32 bpp = udr_format_bytes(fmt); u64 n = (u64)w * h * bpp; if (!px || !n || n > bytes) n = px ? bytes : 0;
    char p[320]; Sb sb = {p, 0, sizeof p - 1};
    sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_simg_"); sb_d(&sb, (i64)e->fl); sb_s(&sb, "_o"); sb_d(&sb, (i64)e->order); sb_s(&sb, "_b"); sb_d(&sb, (i64)e->pass);
    sb_s(&sb, "_f"); sb_d(&sb, (i64)fmt); sb_s(&sb, "_"); sb_d(&sb, (i64)w); sb_s(&sb, "x"); sb_d(&sb, (i64)h); sb_s(&sb, ".raw"); p[sb.n] = 0;
    void *f = n ? plat_open_write(p) : 0; if (!f) { g_si_fail++; return; }
    plat_write_bin(f, px, n); plat_close(f); g_si_files++;
}
static void w46_si_frame(void) {   /* frame end (w46_ph_frame) */
    if (!g_si_said) { g_si_said = 1;
        say("  w46 SIMG-DUMP (--ngf-simg-dump, dev, w46_m9_32, measurement only): ACTIVE - NGF frame "); say_dec((i64)g_ngf_simg); say(", draws of executed order "); say_dec((i64)g_si_a); say(" - "); say_dec((i64)g_si_b);
        say(": sampled-image bindings -> captures/ngf_simg_F.tsv, uncompressed images read back once each"); say(g_nl ? "\n" : " - *** --ngf-life is NOT active: no image is dumped\n"); }
    if (g_si_done || (u32)g_c5_fl < g_ngf_simg + 2) return; g_si_done = 1;
    say("  w46 SIMG-DUMP: NGF frame "); say_dec((i64)g_ngf_simg); say(": draws in the range "); say_dec((i64)g_si_draws); say(", binding rows "); say_dec((i64)g_si_rows); say(", read-backs emitted "); say_dec((i64)g_si_emit);
    say(" (0 = NOT exercised), files written "); say_dec((i64)g_si_files); say(", not written "); say_dec((i64)g_si_fail); say("; the pass was split at those draws, so this frame's picture is not a reference\n");
    if (g_si_fh) { plat_close(g_si_fh); g_si_fh = 0; }
}
static void w46_ph_frame(u32 n) {   /* ngf_rtdump.c w46_rtdump, frame end */
    if (g_ngf_simg) w46_si_frame();   /* w46_m9_32 */
    if (g_ngf_ddraw) w46_dd_frame();   /* w46_m9_30 */
    if (g_ngf_gbuf) w46_gb_frame();   /* w46_m9_32 */
    (void)n; if (!g_ngf_phdraw) return;
    if (!g_pd_said) { g_pd_said = 1;
        say("  w46 PHASH-DRAW (--ngf-phash-draw, dev, w46_m9_10, measurement only): ACTIVE - colour target 0 read back after every draw into game target base "); say_hex(g_ngf_phdraw);
        say(" in the --ngf-phash frames -> ngf_phash_F.tsv (draw > 0 rows) + ngf_phdraw_F.tsv\n");
        if (!g_ngf_phash) { say("*** w46 PHASH-DRAW: needs --ngf-phash (the frames) - stopping\n"); plat_log_flush(0, 2000, 1); plat_exit(PD_EXIT); return; } }
    if (g_pd_fl == (u32)g_c5_fl && g_pd_n) { say("  w46 PHASH-DRAW: NGF frame "); say_dec((i64)g_c5_fl); say(": "); say_dec((i64)g_pd_n); say(" draw(s) read back\n"); }
    if (!g_pd_chk) { u32 mx = 0; for (u32 j = 0; j < g_ph_nfl; j++) if (g_ph_fl[j] > mx) mx = g_ph_fl[j];
        if ((u32)g_c5_fl > mx) { g_pd_chk = 1;
            if (!g_pd_tot) { say("*** w46 PHASH-DRAW: no draw into base "); say_hex(g_ngf_phdraw); say(" in any listed frame - the option never engaged, stopping\n"); plat_log_flush(0, 2000, 1); plat_exit(PD_EXIT); } } }
}
