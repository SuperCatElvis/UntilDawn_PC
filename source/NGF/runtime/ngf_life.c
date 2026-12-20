/* ngf_life.c - w46_m9_22 --ngf-life [LIST] (development, default OFF; class C, MEASUREMENT ONLY: nothing executed changes).
   User direction 8 Dec (SESSION_START_v060 10.26): trace the lifecycle / dependency chain of rendering resources and report BROKEN
   CONNECTIONS automatically (the unfilled 120 x 68 tile depth, R27, was found by luck).
   Hook: nr_emit (ngf_res.c) = the one place every NGF operation enters the IR stream (registry uploads, C5 passes / copies / clears,
   ngf_mem). Per IMAGE id: creation, every write (upload, buffer-to-image / image copy, clear, pass target, storage binding) and every
   read (sampled binding, pass target loaded, copy source, present) with flip + pass + running operation number.
   Verdicts at each READ, counted for the whole run (exit report) and named per image (first NL_SAY images per verdict in the log):
     RBW   read before write: no level of the image was ever written since IMAGE_CREATE;
     INC   incomplete: the bound level range holds a level that was never written (others were);
     VIEW  the binding's view format differs from the image's format (one part of 'wrong consumer'; the declared-dimension part needs the
           shader's declaration = the game-leg join, tools_m9);
     OVW   unnecessary copy: a full-level upload / copy into a single-layer 2D image is overwritten by the next full-level write of that
           level, or the image is destroyed, before anything read it.
   Listed frames (LIST as --ngf-rtdump: N | A,B | A:B:S, process flips): Logs\captures\ngf_life_F.tsv, one row per image touched in that
   flip (id, type, format, size, mips, usage, created flip, creator kind, writes / reads in the flip, first writer / reader pass, last
   writer kind, written-level mask, verdicts, first reading pipeline id).
   NOT detected (by design of the hook): partial coverage (a pass counts as a write of the target level); what a shader reads inside a
   written image; STALE content (needs the game-memory side: existing alias / re-resolve counters); buffers (one id holds many spans);
   reads by the game's CPU of written-back memory; storage-image bindings are counted as writes (the access is in the pipeline).
   Order = the order of nr_emit calls (a staged pass is published as one piece; concurrent uploads may be seen slightly early).
   Native: reads only NGF's own IR records. No E6 symbol, no PS4 register or command word. Cost counter: ticks spent in the hook. */
enum { NL_N = 32768, NL_SAY = 24, NL_MAXFL = 16,
       NL_W_UPLOAD = 1, NL_W_COPY, NL_W_CLEAR, NL_W_PASS, NL_W_STORAGE,
       NL_V_RBW = 1, NL_V_INC = 2, NL_V_VIEW = 4, NL_V_OVW = 8 };
typedef struct { u32 id, fmt, w, h, mips, usage, type, layers; u32 cr_flip; u32 wmask, unread, full; u32 lw_flip, lw_pass; u8 lw_kind, cr_kind, vall, vfl;
                 u32 tf, fw, fr, fwp, frp, fpipe; } NlImg;
static u32 g_ngf_life; static NlImg g_nl_tab[NL_N]; static NlImg *g_nl; static volatile u32 g_nl_lk;   /* zero-initialised table, pages touched on use */
static u32 g_nl_fl[NL_MAXFL], g_nl_nfl, g_nl_pass, g_nl_curfl = ~0u, g_nl_pipe, g_nl_said[4], g_nl_coll;
static u64 g_nl_ops, g_nl_ticks, g_nl_rd, g_nl_wr, g_nl_n[4], g_nl_img[4], g_nl_created, g_nl_destroyed, g_nl_ovw_destroy, g_nl_storage, g_nl_unknown, g_nl_rows;
static const char *const g_nl_wk[6] = {"none", "upload", "copy", "clear", "pass", "storage"};
static const char *const g_nl_vn[4] = {"READ BEFORE WRITE", "INCOMPLETE", "VIEW FORMAT DIFFERS", "UNNECESSARY COPY"};
static void nl_parse(const char *q) {   /* e3_loader.c option parser: optional frame list */
    g_ngf_life = 1;
    while (q && *q) { u64 v[3] = {0, 0, 0}; int k = 0;
        for (;;) { while (*q >= '0' && *q <= '9') v[k] = v[k] * 10 + (u64)(*q++ - '0'); if (*q == ':' && k < 2) { q++; k++; continue; } break; }
        if (k == 0) { if (v[0] && g_nl_nfl < NL_MAXFL) g_nl_fl[g_nl_nfl++] = (u32)v[0]; }
        else { u64 st = k == 2 && v[2] ? v[2] : 1; for (u64 f = v[0]; f && f <= v[1] && g_nl_nfl < NL_MAXFL; f += st) g_nl_fl[g_nl_nfl++] = (u32)f; }
        while (*q && *q != ',') q++; if (*q) q++; }
}
static int nl_listed(u32 fl) { for (u32 j = 0; j < g_nl_nfl; j++) if (g_nl_fl[j] == fl) return 1; return 0; }
static NlImg *nl_get(u32 id) { if (!id || !g_nl) return 0; NlImg *e = &g_nl[id & (NL_N - 1)]; return e->id == id ? e : 0; }
static void nl_touch(NlImg *e, u32 fl) { if (e->tf != fl + 1) { e->tf = fl + 1; e->fw = e->fr = e->fwp = e->frp = e->fpipe = 0; e->vfl = 0; } }
static void nl_verdict(NlImg *e, u32 v, u32 fl, const char *how, u32 binding) {
    u32 k = v == NL_V_RBW ? 0 : v == NL_V_INC ? 1 : v == NL_V_VIEW ? 2 : 3;
    g_nl_n[k]++; e->vfl |= (u8)v;
    if (e->vall & v) return;
    e->vall |= (u8)v; g_nl_img[k]++;
    if (g_nl_said[k]++ >= NL_SAY) return;
    say("  w46 LIFE "); say(g_nl_vn[k]); say(": image "); say_hex(e->id); say(" format "); say_dec((i64)e->fmt); say(" "); say_dec((i64)e->w); say("x"); say_dec((i64)e->h);
    say(" mips "); say_dec((i64)e->mips); say(" usage "); say_hex(e->usage); say(", created flip "); say_dec((i64)e->cr_flip); say(", written levels "); say_hex(e->wmask);
    say(" (last writer "); say(g_nl_wk[e->lw_kind < 6 ? e->lw_kind : 0]); say("); first seen flip "); say_dec((i64)fl); say(" pass "); say_dec((i64)g_nl_pass); say(" as "); say(how);
    if (binding != ~0u) { say(" binding "); say_dec((i64)binding); say(" of pipeline "); say_hex(g_nl_pipe); }
    say("\n");
}
static void nl_write(u32 id, u32 mip, u32 kind, int fulllevel, u32 fl) {
    NlImg *e = nl_get(id); if (!e) { g_nl_unknown++; return; }
    u32 b = 1u << (mip & 31); g_nl_wr++; nl_touch(e, fl); if (!e->fw++) e->fwp = g_nl_pass;
    int single = e->type == UDR_IMG_2D && e->layers <= 1;
    if (single && fulllevel && (e->unread & b) && (e->full & b)) nl_verdict(e, NL_V_OVW, fl, kind == NL_W_UPLOAD ? "an upload overwritten unread" : "a copy / target write over an unread copy", ~0u);
    if ((kind == NL_W_UPLOAD || kind == NL_W_COPY) && single) { e->unread |= b; if (fulllevel) e->full |= b; else e->full &= ~b; }
    else { e->unread &= ~b; e->full &= ~b; }
    e->wmask |= b; e->lw_kind = (u8)kind; e->lw_flip = fl; e->lw_pass = g_nl_pass;
}
static void nl_read(u32 id, u32 m0, u32 mc, const char *how, u32 binding, u32 fl) {
    NlImg *e = nl_get(id); if (!e) { g_nl_unknown++; return; }
    g_nl_rd++; nl_touch(e, fl); if (!e->fr++) { e->frp = g_nl_pass; e->fpipe = binding != ~0u ? g_nl_pipe : 0; }
    u32 n = e->mips ? e->mips : 1; if (m0 >= n) m0 = n - 1; if (!mc || m0 + mc > n) mc = n - m0;
    u32 want = (mc >= 32 ? ~0u : ((1u << mc) - 1)) << m0;
    if (!e->wmask) nl_verdict(e, NL_V_RBW, fl, how, binding);
    else if ((e->wmask & want) != want) nl_verdict(e, NL_V_INC, fl, how, binding);
    e->unread &= ~want;
}
static void ngf_res_dump_reg(u32 fl); static void c5_dump_alias(u32 fl);   /* w46_m9_25: ngf_c5.c */   /* w46_m9_23: ngf_res.c (defined after this file is included) */
static void nl_dump(u32 fl) {
    char p[300]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_life_"); sb_d(&sb, (i64)fl); sb_s(&sb, ".tsv");
    void *fh = plat_open_write(p); say("  w46 LIFE: process flip "); say_dec((i64)fl); say(" -> "); say(p); say(fh ? "\n" : " - could not open\n"); if (!fh) return;
    plat_write(fh, "id\ttype\tfmt\tw\th\tmips\tusage\tcreated_flip\tcreator\twrites\treads\tfirst_writer_pass\tfirst_reader_pass\tlast_writer\twritten_mask\tverdicts_flip\tverdicts_run\tfirst_reader_pipeline\n");
    for (u32 i = 0; i < NL_N; i++) { NlImg *e = &g_nl[i]; if (!e->id || e->tf != fl + 1) continue;
        char L[400]; Sb x = {L, 0, sizeof L - 1};
        sb_x(&x, e->id); sb_s(&x, "\t"); sb_d(&x, e->type); sb_s(&x, "\t"); sb_d(&x, e->fmt); sb_s(&x, "\t"); sb_d(&x, e->w); sb_s(&x, "\t"); sb_d(&x, e->h); sb_s(&x, "\t"); sb_d(&x, e->mips);
        sb_s(&x, "\t"); sb_x(&x, e->usage); sb_s(&x, "\t"); sb_d(&x, e->cr_flip); sb_s(&x, "\t"); sb_s(&x, "create"); sb_s(&x, "\t"); sb_d(&x, e->fw); sb_s(&x, "\t"); sb_d(&x, e->fr);
        sb_s(&x, "\t"); sb_d(&x, e->fwp); sb_s(&x, "\t"); sb_d(&x, e->frp); sb_s(&x, "\t"); sb_s(&x, g_nl_wk[e->lw_kind < 6 ? e->lw_kind : 0]); sb_s(&x, "\t"); sb_x(&x, e->wmask);
        for (u32 pass = 0; pass < 2; pass++) { u32 v = pass ? e->vall : e->vfl; sb_s(&x, "\t"); if (!v) sb_s(&x, "-");
            if (v & NL_V_RBW) sb_s(&x, "RBW "); if (v & NL_V_INC) sb_s(&x, "INC "); if (v & NL_V_VIEW) sb_s(&x, "VIEW "); if (v & NL_V_OVW) sb_s(&x, "OVW "); }
        sb_s(&x, "\t"); sb_x(&x, e->fpipe); sb_s(&x, "\n"); plat_write(fh, L); g_nl_rows++; }
    plat_close(fh);
    ngf_res_dump_reg(fl); c5_dump_alias(fl);   /* w46_m9_23: id -> game address, for naming the producer of an unwritten image */
}
static void nl_op(u32 op, const void *fixed, u32 fb, const void *var, u64 vb) {
    if (!fixed) return;
    switch (op) {   /* cheap filter before the lock */
    case UDR_OP_IMAGE_CREATE: case UDR_OP_DESTROY: case UDR_OP_IMAGE_WRITE: case UDR_OP_IMAGE_COPY: case UDR_OP_IMAGE_CLEAR: case UDR_OP_IMAGE_TO_BUFFER: case UDR_OP_BUFFER_TO_IMAGE:
    case UDR_OP_BEGIN_PASS: case UDR_OP_BIND_PIPELINE: case UDR_OP_BIND_RESOURCES: case UDR_OP_PRESENT: break;
    default: return; }
    u64 t0 = plat_ticks();
    while (__atomic_exchange_n(&g_nl_lk, 1, __ATOMIC_ACQUIRE)) { }
    if (!g_nl) g_nl = g_nl_tab;
    u32 fl = (u32)g_flips;
    if (fl != g_nl_curfl) { if (g_nl_curfl != ~0u && nl_listed(g_nl_curfl)) nl_dump(g_nl_curfl); g_nl_curfl = fl; g_nl_pass = 0; }
    g_nl_ops++;
    switch (op) {
    case UDR_OP_IMAGE_CREATE: { if (fb < sizeof(UdrImageCreate)) break; const UdrImageCreate *c = (const UdrImageCreate *)fixed; NlImg *e = &g_nl[c->id & (NL_N - 1)];
        if (e->id && e->id != c->id) g_nl_coll++;
        h_memset(e, 0, sizeof *e); e->id = c->id; e->fmt = c->format; e->w = c->width; e->h = c->height; e->mips = c->mips; e->usage = c->usage; e->type = c->type; e->layers = c->depth_or_layers; e->cr_flip = fl;
        g_nl_created++; break; }
    case UDR_OP_DESTROY: { const UdrDestroy *d = (const UdrDestroy *)fixed; NlImg *e = nl_get(d->id); if (!e) break;
        if (e->unread & e->full) { g_nl_ovw_destroy++; nl_touch(e, fl); nl_verdict(e, NL_V_OVW, fl, "an upload / copy destroyed unread", ~0u); }
        g_nl_destroyed++; e->id = 0; break; }
    case UDR_OP_IMAGE_WRITE: { const UdrImageWrite *w = (const UdrImageWrite *)fixed; NlImg *e = nl_get(w->image); u32 lw = e ? (e->w >> (w->mip & 31)) : 0; if (!lw) lw = 1;
        nl_write(w->image, w->mip, NL_W_UPLOAD, w->x == 0 && w->y == 0 && w->w >= lw, fl); break; }
    case UDR_OP_BUFFER_TO_IMAGE: { const UdrImageToBuffer *w = (const UdrImageToBuffer *)fixed; NlImg *e = nl_get(w->image); u32 lw = e ? (e->w >> (w->mip & 31)) : 0; if (!lw) lw = 1;
        nl_write(w->image, w->mip, NL_W_COPY, w->w >= lw, fl); break; }
    case UDR_OP_IMAGE_TO_BUFFER: { const UdrImageToBuffer *w = (const UdrImageToBuffer *)fixed; nl_read(w->image, w->mip, 1, "a copy source", ~0u, fl); break; }
    case UDR_OP_IMAGE_COPY: { const UdrImageCopy *c = (const UdrImageCopy *)fixed; nl_read(c->src, c->src_mip, 1, "a copy source", ~0u, fl);
        NlImg *e = nl_get(c->dst); u32 lw = e ? (e->w >> (c->dst_mip & 31)) : 0; if (!lw) lw = 1; nl_write(c->dst, c->dst_mip, NL_W_COPY, c->dx == 0 && c->dy == 0 && c->w >= lw, fl); break; }
    case UDR_OP_IMAGE_CLEAR: { const UdrImageClear *c = (const UdrImageClear *)fixed; nl_write(c->image, c->mip, NL_W_CLEAR, 1, fl); break; }
    case UDR_OP_PRESENT: { const UdrPresent *p = (const UdrPresent *)fixed; nl_read(p->image, 0, 1, "the presented image", ~0u, fl); break; }
    case UDR_OP_BIND_PIPELINE: g_nl_pipe = ((const UdrBindPipeline *)fixed)->pipeline; break;
    case UDR_OP_BEGIN_PASS: { const UdrBeginPass *p = (const UdrBeginPass *)fixed; g_nl_pass++;
        for (u32 i = 0; i < p->ncolor && i < UDR_MAX_TARGETS; i++) { const UdrColorTarget *c = &p->color[i]; if (!c->image) continue;
            if (c->load == UDR_LOAD_LOAD) nl_read(c->image, c->mip, 1, "a colour target loaded by its pass", ~0u, fl);
            nl_write(c->image, c->mip, c->load == UDR_LOAD_CLEAR ? NL_W_CLEAR : NL_W_PASS, c->load == UDR_LOAD_CLEAR, fl); }
        if (p->depth.image) { const UdrDepthTarget *d = &p->depth;
            if (d->load == UDR_LOAD_LOAD) nl_read(d->image, d->mip, 1, "a depth target loaded by its pass", ~0u, fl);
            if (!d->read_only) nl_write(d->image, d->mip, d->load == UDR_LOAD_CLEAR ? NL_W_CLEAR : NL_W_PASS, d->load == UDR_LOAD_CLEAR, fl); }
        break; }
    case UDR_OP_BIND_RESOURCES: { const UdrBindResources *r = (const UdrBindResources *)fixed; const UdrBinding *b = (const UdrBinding *)var; u64 have = vb;
        if (!b) { b = (const UdrBinding *)(r + 1); have = fb > sizeof *r ? fb - sizeof *r : 0; }   /* C5 emits header + bindings as one fixed block */
        if (have < (u64)r->count * sizeof(UdrBinding)) break;
        for (u32 i = 0; i < r->count; i++) {
            if (b[i].type == UDR_BIND_SAMPLED_IMAGE || b[i].type == UDR_BIND_COMBINED) { nl_read(b[i].id, b[i].base_mip, b[i].mip_count, "a sampled image,", b[i].binding, fl);
                NlImg *e = nl_get(b[i].id); if (e && b[i].view_format != UDR_FMT_UNDEFINED && b[i].view_format != e->fmt) nl_verdict(e, NL_V_VIEW, fl, "a sampled image,", b[i].binding); }
            else if (b[i].type == UDR_BIND_STORAGE_IMAGE) { g_nl_storage++; nl_write(b[i].id, b[i].base_mip, NL_W_STORAGE, 0, fl); } }
        break; }
    default: break; }
    g_nl_ticks += plat_ticks() - t0;
    __atomic_store_n(&g_nl_lk, 0, __ATOMIC_RELEASE);
}
static void nl_report(void) {
    if (!g_ngf_life) return;
    if (g_nl && g_nl_curfl != ~0u && nl_listed(g_nl_curfl)) nl_dump(g_nl_curfl);
    u64 tps = plat_ticks_per_sec(); u64 us = tps ? g_nl_ticks * 1000000ull / tps : 0; u64 fl = g_flips ? g_flips : 1;
    say("  w46 LIFE (--ngf-life, dev, w46_m9_22, measurement only): ACTIVE - operations seen "); say_dec((i64)g_nl_ops); say(", images created "); say_dec((i64)g_nl_created);
    say(" (destroyed "); say_dec((i64)g_nl_destroyed); say(", table collisions "); say_dec((i64)g_nl_coll); say(", operations on unknown images "); say_dec((i64)g_nl_unknown);
    say("), image writes "); say_dec((i64)g_nl_wr); say(" (storage bindings counted as writes "); say_dec((i64)g_nl_storage); say("), image reads "); say_dec((i64)g_nl_rd); say("\n");
    for (u32 k = 0; k < 4; k++) { say("  w46 LIFE verdict "); say(g_nl_vn[k]); say(": "); say_dec((i64)g_nl_n[k]); say(" events on "); say_dec((i64)g_nl_img[k]); say(" images");
        if (k == 3) { say(" (of them destroyed unread "); say_dec((i64)g_nl_ovw_destroy); say(")"); } say("\n"); }
    say("  w46 LIFE cost: "); say_dec((i64)us); say(" us in the hook over the run = "); say_dec((i64)(us / fl)); say(" us per flip; table "); say_dec((i64)((u64)NL_N * sizeof(NlImg) / 1024)); say(" KB; frame tables "); say_dec((i64)g_nl_rows); say(" rows\n");
}
