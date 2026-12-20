/* w1_diag.c - W1 DIAG, NGF side (development only, every option OFF by default; never in a player build). Included by ngf_c5.c
   after w50_shot.c. Uses only NGF's own pass records and UDR read-backs (UDR_OP_READBACK = the backend's vkCmdCopyImageToBuffer
   of one mip / layer, or of every layer + the stencil aspect with layer UDR_READBACK_ALL; UDR_OP_READBACK_BUFFER). Writer:
   w1_diag_io.c (exact bytes, no conversion). Answers what XC2 / PHASH / PLUM cannot: WHERE two runs / frames differ, at texel
   level, at full resolution and full precision (HDR, depth, stencil, every layer).
   OPTIONS (frames = NGF C5 flips, as --ngf-diag-xc2 / --ngf-phash):
     --ngf-diag-tiles A:B[:T[:M]]  frames [A, B): at every pass end, each target of the pass (filtered by --ngf-diag-ga when given) is
                                   read back and fingerprinted per T x T tile (T 8 / 16 / 32 / 64, default 16) -> w1d_tiles_ngf.bin.
                                   M (default 3): 1 colour targets, 2 depth, 4 stencil too (+ every layer: UDR_READBACK_ALL), 8 every
                                   layer of layered targets, 16 per-draw mode: sampled-image inputs, 32 per-draw mode: buffer inputs.
     --ngf-diag-ga HEX[,HEX..]     game bases of the targets / images of interest (at most 8); required by -raw and -draw.
     --ngf-diag-raw A:B[:X:Y:W:H]  frames [A, B): the --ngf-diag-ga targets are also written raw (header + bytes, rectangle in texels).
     --ngf-diag-draw F[-G][:K0:K1] NGF frames F..G (at most 8): after every draw (executed order K0..K1 when given; order = rtdump 'rec') of a pass
                                   that renders into a --ngf-diag-ga target, the pass is ended, its targets read back (tiles, + raw when F
                                   is in the -raw window), the draw's inputs written to w1d_draws_F.tsv (+ input images / buffers per M),
                                   and the pass begun again (all loads are LOAD, as --ngf-phash-draw). The split perturbs the frame:
                                   compare per-draw records only with per-draw records of the same split.
   REPORT: 'w1 DIAG (NGF, dev): ...' counters (pass-end read-backs, draw splits, rows, ring full, stray, filtered) + the IO line. */
#define W1D_TAG 0x4E5D0000u
enum { W1D_N = 4096, W1D_CN = 64 };
enum { W1D_K_IMG = 0, W1D_K_BUF = 1 };
typedef struct { volatile u32 st; u32 kind, frame, pass, draw, order, slot, aspect, mip, layer, all, raw; u64 ga, id, ps, bn, gh; } W1dE;
static u32 g_w1d_ta, g_w1d_tb, g_w1d_T = 16, g_w1d_m = 3, g_w1d_ra, g_w1d_rb, g_w1d_df, g_w1d_df2, g_w1d_k0, g_w1d_k1, g_w1d_said, g_w1d_dffl = ~0u;
static W1dE g_w1d_e[W1D_N]; static u32 g_w1d_head;
static u32 g_w1d_fl = ~0u, g_w1d_pn, g_w1d_dip; static void *g_w1d_dfh;
static struct { u32 id; u64 ga; } g_w1d_c[W1D_CN]; static u32 g_w1d_cfl = ~0u;
static struct { u32 id, mip, layer; } g_w1d_seen[256]; static u32 g_w1d_nseen;
static volatile u64 g_w1d_n[10];   /* 0 pass-end read-backs, 1 draw splits, 2 draw rows, 3 ring full, 4 stray / stale deliveries, 5 filtered (ga),
                                      6 input image read-backs, 7 input buffer read-backs, 8 buffer rows, 9 layer / size mismatches */
static void *g_w1d_bfh;
static int w1d_on(void) { return g_w1d_tb || g_w1d_rb || g_w1d_df; }
static int w1d_draw_on(void) { return g_w1d_df != 0; }
static void w1d_parse_tiles(const char *q) { u32 v[4] = {0, 0, 0, 0}; for (u32 k = 0; k < 4 && *q; k++) { while (*q >= '0' && *q <= '9') v[k] = v[k] * 10 + (u32)(*q++ - '0'); if (*q == ':') q++; }
    g_w1d_ta = v[0]; g_w1d_tb = v[1] > v[0] ? v[1] : v[0] + 1; if (v[2]) g_w1d_T = v[2]; if (v[3]) g_w1d_m = v[3]; }
static void w1d_parse_raw(const char *q) { u32 a = 0, b = 0; while (*q >= '0' && *q <= '9') a = a * 10 + (u32)(*q++ - '0'); if (*q == ':') q++; while (*q >= '0' && *q <= '9') b = b * 10 + (u32)(*q++ - '0'); if (*q == ':') q++;
    g_w1d_ra = a; g_w1d_rb = b > a ? b : a + 1; if (*q) w1io_parse_rect(q); }
static void w1d_parse_draw(const char *q) {   /* F[-G][:K0:K1] */
    u32 f = 0, g = 0, a = 0, b = 0; while (*q >= '0' && *q <= '9') f = f * 10 + (u32)(*q++ - '0');
    if (*q == '-') { q++; while (*q >= '0' && *q <= '9') g = g * 10 + (u32)(*q++ - '0'); }
    if (*q == ':') { q++; while (*q >= '0' && *q <= '9') a = a * 10 + (u32)(*q++ - '0'); if (*q == ':') q++; while (*q >= '0' && *q <= '9') b = b * 10 + (u32)(*q++ - '0'); }
    g_w1d_df = f; g_w1d_df2 = g >= f ? g : f; if (g_w1d_df2 > f + 7) g_w1d_df2 = f + 7; g_w1d_k0 = a; g_w1d_k1 = b; }   /* at most 8 frames (each one is split at every selected draw) */
static int w1d_blockfmt(u32 f) { return (f >= UDR_FMT_BC1_UNORM && f <= UDR_FMT_BC7_SRGB) || f == UDR_FMT_BC4_SNORM || f == UDR_FMT_BC5_SNORM || f == UDR_FMT_BC6H_SFLOAT; }
static int w1d_has_stencil(u32 f) { return f == UDR_FMT_D32_FLOAT_S8_UINT || f == UDR_FMT_D16_UNORM_S8_UINT; }
static int w1d_is_depth(u32 f) { return f == UDR_FMT_D16_UNORM || f == UDR_FMT_D32_FLOAT || w1d_has_stencil(f); }
static u64 w1d_fnv(const void *p, u64 n) { const u8 *b = (const u8 *)p; u64 h = 0xcbf29ce484222325ull; for (u64 i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001b3ull; } return h; }
/* the game base of an NGF image id, as XC2 finds it (registry way, colour alias, depth twin); cached per frame (submit thread) */
static u64 w1d_ga(u32 id) {
    if (!id) return 0;
    if ((u32)g_c5_fl != g_w1d_cfl) { g_w1d_cfl = (u32)g_c5_fl; h_memset(g_w1d_c, 0, sizeof g_w1d_c); }
    u32 s = (id * 2654435761u) >> 26; if (g_w1d_c[s].id == id) return g_w1d_c[s].ga;
    u64 ga = 0, sf_ = 0, tb_ = 0; u32 v_[8];
    if (!ngf_res_img_info(id, &sf_, &ga, &tb_, v_)) { ga = 0; for (u32 k = 0; k < g_c5_nca; k++) if (g_c5_ca[k].id == id) { ga = g_c5_ca[k].base; break; } }
    if (!ga) for (u32 k = 0; k < g_c5_ntw; k++) if (g_c5_tw[k].id == id) { ga = g_c5_tw[k].base; break; }
    g_w1d_c[s].id = id; g_w1d_c[s].ga = ga; return ga;
}
static void w1d_active(void) {
    if (g_w1d_said) return; g_w1d_said = 1;
    say("  w1 DIAG (NGF, dev): ACTIVE - tiles frames "); say_dec(g_w1d_ta); say(".."); say_dec(g_w1d_tb); say(" T "); say_dec(g_w1d_T); say(" mask "); say_dec(g_w1d_m);
    say(", raw frames "); say_dec(g_w1d_ra); say(".."); say_dec(g_w1d_rb); say(", per-draw frames "); say_dec(g_w1d_df); say(".."); say_dec(g_w1d_df2); say(" orders "); say_dec(g_w1d_k0); say(".."); say_dec(g_w1d_k1);
    say(", game bases "); say_dec(g_w1io_nga); for (u32 i = 0; i < g_w1io_nga; i++) { say(" "); say_hex(g_w1io_ga[i]); } say(" (exact bytes, no conversion: captures/w1d_*)\n");
    if ((g_w1d_rb || g_w1d_df) && !g_w1io_nga) say("*** w1 DIAG: --ngf-diag-raw / --ngf-diag-draw need --ngf-diag-ga (no target selected: nothing raw / per-draw is captured)\n");
}
/* submit thread, outside a pass: one read-back with its record (0 = ring full) */
static int w1d_emit(u32 kind, u32 id, u32 mip, u32 layer, u32 all, u32 slot, u32 aspect, u32 draw, u32 order, u64 ps, u64 ga, u32 raw, u64 boff, u64 bn, u64 gh) {
    u32 q = g_w1d_head % W1D_N; W1dE *e = &g_w1d_e[q];
    if (__atomic_load_n(&e->st, __ATOMIC_ACQUIRE)) { g_w1d_n[3]++; return 0; }   /* not delivered yet: never overwritten (no mislabelled record) */
    e->kind = kind; e->frame = (u32)g_c5_fl; e->pass = g_w1d_pn + 1; e->draw = draw; e->order = order; e->slot = slot; e->aspect = aspect; e->mip = mip; e->layer = layer; e->all = all;
    e->raw = raw; e->ga = ga; e->id = id; e->ps = ps; e->bn = bn; e->gh = gh;
    __atomic_store_n(&e->st, 1, __ATOMIC_RELEASE);   /* published before the read-back that delivers it is queued */
    if (kind == W1D_K_BUF) { UdrReadbackBuffer r = {id, W1D_TAG + q, boff, bn}; c5_emit_rec(UDR_OP_READBACK_BUFFER, &r, sizeof r); }
    else { UdrReadback r = {id, mip, all ? UDR_READBACK_ALL : layer, W1D_TAG + q}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r); }
    g_w1d_head++; return 1;
}
/* the targets of a pass (pass end, or a per-draw split): colour (M & 1), depth (M & 2; + stencil / every layer with M & 4) */
static void w1d_targets(const UdrBeginPass *p, u32 draw, u32 order, u64 ps, int need_ga, int raw_on, u64 *nemit) {
    for (u32 i = 0; i <= UDR_MAX_TARGETS; i++) {
        int dep = i == UDR_MAX_TARGETS; u32 id = dep ? p->depth.image : (i < p->ncolor ? p->color[i].image : 0);
        if (!id || (dep ? !(g_w1d_m & 2) : !(g_w1d_m & 1))) continue;
        u64 ga = w1d_ga(id); if (need_ga && !w1io_ga_sel(ga)) { g_w1d_n[5]++; continue; }
        u32 mip = dep ? p->depth.mip : p->color[i].mip, layer = dep ? p->depth.layer : p->color[i].layer, all = (g_w1d_m & 8) || (dep && (g_w1d_m & 4));
        if (w1d_emit(W1D_K_IMG, id, mip, layer, all, dep ? 8 : i, dep ? W1IO_A_DEPTH : W1IO_A_COLOR, draw, order, ps, ga, raw_on && w1io_ga_listed(ga), 0, 0, 0)) (*nemit)++; }
}
/* c5_pass_rb (submit thread, the pass has ended) */
static void w1d_pass(const UdrBeginPass *p, u32 ndraw) {
    (void)ndraw; if (!w1d_on()) return; w1d_active();
    u32 fl = (u32)g_c5_fl; if (fl != g_w1d_fl) { g_w1d_fl = fl; g_w1d_pn = 0; }
    int tw = g_w1d_tb && fl >= g_w1d_ta && fl < g_w1d_tb, rw = g_w1d_rb && fl >= g_w1d_ra && fl < g_w1d_rb && g_w1io_nga;
    if (tw || rw) w1d_targets(p, 0, 0, g_w50_plum_lps, !tw || g_w1io_nga, rw, (u64 *)&g_w1d_n[0]);
    g_w1d_pn++; g_w1d_dip = 0; g_w1d_nseen = 0;
}
static void w1d_row(const NgfX *X, u32 k, u32 d) {   /* the draw's inputs (submit thread; game memory read NOW, as --ngf-cbdump) */
    if (g_w1d_dfh && g_w1d_dffl != (u32)g_c5_fl) { plat_close(g_w1d_dfh); g_w1d_dfh = 0; }
    if (!g_w1d_dfh) { char p[300]; g_w1d_dffl = (u32)g_c5_fl; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/w1d_draws_"); sb_d(&sb, (i64)g_c5_fl); sb_s(&sb, ".tsv"); g_w1d_dfh = plat_open_write(p);
        if (g_w1d_dfh) plat_write(g_w1d_dfh, "frame\tpass\tdraw\torder\tkind\tcount\tinst\tidx32\tvs\tps\tvs_key\tps_key\tudr_pipe\tpc_hash\tdepth\tbias\tstencil\traster\tblend0\tvp\tsc\tdyn\tdbounds\tpush_hash\tpush\tbindings\n"); }
    if (!g_w1d_dfh) return;
    static char L[12000]; Sb b = {L, 0, sizeof L - 2};
    c5_dec(&b, (i64)g_c5_fl); sb_s(&b, "\t"); c5_dec(&b, g_w1d_pn + 1); sb_s(&b, "\t"); c5_dec(&b, d); sb_s(&b, "\t"); c5_dec(&b, k + 1); sb_s(&b, "\t"); c5_dec(&b, X->kind);
    sb_s(&b, "\t"); c5_dec(&b, X->count); sb_s(&b, "\t"); c5_dec(&b, X->ninst); sb_s(&b, "\t"); c5_dec(&b, X->idx32); sb_s(&b, "\t"); c5_hex(&b, X->vs); sb_s(&b, "\t"); c5_hex(&b, X->ps);
    const NshPipe *np = X->kind <= 2 && !X->irp && X->pipe < NSH_PIPE_N ? &g_nsh_pipe[X->pipe] : 0; const UdrPipelineCreate *pc = np ? np->xpc : 0;
    sb_s(&b, "\t"); if (np && np->vs_var < NSH_VAR_N) c5_hex(&b, g_nsh_var[np->vs_var].key); else sb_s(&b, "-");
    sb_s(&b, "\t"); if (np && np->has_ps && np->ps_var < NSH_VAR_N) c5_hex(&b, g_nsh_var[np->ps_var].key); else sb_s(&b, "-");
    sb_s(&b, "\t"); if (pc) c5_hex(&b, pc->id); else if (X->irp) { sb_s(&b, "irp:"); c5_dec(&b, X->pipe); } else sb_s(&b, "-");
    sb_s(&b, "\t"); if (pc) c5_hex(&b, w1d_fnv(pc, sizeof *pc)); else sb_s(&b, "-");   /* every fixed-function field of the pipeline */
    if (pc) { u32 u;
        sb_s(&b, "\ttest "); c5_dec(&b, pc->depth_test); sb_s(&b, " write "); c5_dec(&b, pc->depth_write); sb_s(&b, " cmp "); c5_dec(&b, pc->depth_compare); sb_s(&b, " clamp "); c5_dec(&b, pc->depth_clamp); sb_s(&b, " fmt "); c5_dec(&b, pc->depth_format);
        sb_s(&b, "\tflags "); c5_dec(&b, pc->depth_bias); mem_copy(&u, &pc->bias_constant, 4); sb_s(&b, " const "); c5_hex(&b, u); mem_copy(&u, &pc->bias_slope, 4); sb_s(&b, " slope "); c5_hex(&b, u); mem_copy(&u, &pc->bias_clamp, 4); sb_s(&b, " clamp "); c5_hex(&b, u);
        sb_s(&b, "\ttest "); c5_dec(&b, pc->stencil_test); sb_s(&b, " f "); c5_dec(&b, pc->stencil_front.fail); sb_s(&b, "/"); c5_dec(&b, pc->stencil_front.depth_fail); sb_s(&b, "/"); c5_dec(&b, pc->stencil_front.pass); sb_s(&b, "/"); c5_dec(&b, pc->stencil_front.compare); sb_s(&b, "/"); c5_hex(&b, pc->stencil_front.read_mask); sb_s(&b, "/"); c5_hex(&b, pc->stencil_front.write_mask);
        sb_s(&b, " b "); c5_dec(&b, pc->stencil_back.fail); sb_s(&b, "/"); c5_dec(&b, pc->stencil_back.depth_fail); sb_s(&b, "/"); c5_dec(&b, pc->stencil_back.pass); sb_s(&b, "/"); c5_dec(&b, pc->stencil_back.compare); sb_s(&b, "/"); c5_hex(&b, pc->stencil_back.read_mask); sb_s(&b, "/"); c5_hex(&b, pc->stencil_back.write_mask);
        sb_s(&b, "\ttopo "); c5_dec(&b, pc->topology); sb_s(&b, " cull "); c5_dec(&b, pc->cull); sb_s(&b, " ccw "); c5_dec(&b, pc->front_ccw);
        sb_s(&b, "\t"); if (pc->ncolor) { const UdrBlend *bl = &pc->blend[0]; c5_dec(&b, bl->enable); sb_s(&b, " "); c5_dec(&b, bl->src_color); sb_s(&b, "/"); c5_dec(&b, bl->dst_color); sb_s(&b, "/"); c5_dec(&b, bl->op_color); sb_s(&b, " "); c5_dec(&b, bl->src_alpha); sb_s(&b, "/"); c5_dec(&b, bl->dst_alpha); sb_s(&b, "/"); c5_dec(&b, bl->op_alpha); sb_s(&b, " m "); c5_hex(&b, bl->write_mask); sb_s(&b, " f "); c5_dec(&b, pc->color_format[0]); } else sb_s(&b, "-"); }
    else sb_s(&b, "\t-\t-\t-\t-\t-");
    { const float *v = &X->vp.x; sb_s(&b, "\t"); for (u32 i = 0; i < 6; i++) { u32 u; mem_copy(&u, &v[i], 4); if (i) sb_s(&b, ","); c5_hex(&b, u); } }   /* float bits: exact */
    sb_s(&b, "\t"); c5_dec(&b, X->sc.x); sb_s(&b, ","); c5_dec(&b, X->sc.y); sb_s(&b, ","); c5_dec(&b, X->sc.w); sb_s(&b, ","); c5_dec(&b, X->sc.h);
    { sb_s(&b, "\tbc"); for (u32 i = 0; i < 4; i++) { u32 u; mem_copy(&u, &X->dyn.blend_const[i], 4); sb_s(&b, " "); c5_hex(&b, u); } sb_s(&b, " ref "); c5_dec(&b, X->dyn.st_ref); sb_s(&b, " op "); c5_dec(&b, X->dyn.st_opval); sb_s(&b, " set "); c5_dec(&b, X->dyn.set); }
    { u32 u0, u1; mem_copy(&u0, &X->dbn, 4); mem_copy(&u1, &X->dbm, 4); sb_s(&b, "\t"); c5_dec(&b, X->dbx); sb_s(&b, " "); c5_hex(&b, u0); sb_s(&b, " "); c5_hex(&b, u1); }
    sb_s(&b, "\t"); c5_hex(&b, w1d_fnv(X->push, sizeof X->push)); sb_s(&b, "\t"); for (u32 i = 0; i < 32; i++) { char t[20]; nsh_hex16(t, X->push[i]); if (i) sb_s(&b, i == 16 ? "|" : " "); sb_s(&b, t + 8); }
    sb_s(&b, "\t"); if (!X->nb) sb_s(&b, "-");
    for (u32 j = 0; j < X->nb && b.n + 200 < b.cap; j++) { u32 i = X->b0 + j; const UdrBinding *q = &g_c5_b[i]; if (j) sb_s(&b, ";");
        c5_dec(&b, q->binding); sb_s(&b, ":"); c5_dec(&b, q->type); sb_s(&b, ":"); c5_hex(&b, q->id);
        if (q->type == UDR_BIND_UNIFORM_BUFFER || q->type == UDR_BIND_STORAGE_BUFFER) {
            u64 a = g_nm_ba && g_nm_ba[i] ? g_nm_ba[i] : g_c5_bsrc ? g_c5_bsrc[i] : 0, n = g_nm_ba && g_nm_ba[i] ? (g_nm_bl[i] & 0x7FFFFFFFu) : g_c5_bsrn ? g_c5_bsrn[i] : 0;
            sb_s(&b, ":"); c5_dec(&b, (i64)q->offset); sb_s(&b, "+"); c5_dec(&b, (i64)q->range); sb_s(&b, ":"); c5_hex(&b, a); sb_s(&b, "+"); c5_dec(&b, (i64)n);
            sb_s(&b, ":"); if (a && n && n <= (16u << 20) && mem_ok(a, n)) c5_hex(&b, w1d_fnv((const void *)a, n)); else sb_s(&b, "-"); }
        else if (q->type != UDR_BIND_SAMPLER) { sb_s(&b, ":"); c5_hex(&b, w1d_ga(q->id)); sb_s(&b, ":m"); c5_dec(&b, q->base_mip); sb_s(&b, "+"); c5_dec(&b, q->mip_count); sb_s(&b, ":l"); c5_dec(&b, q->base_layer); sb_s(&b, "+"); c5_dec(&b, q->layer_count); sb_s(&b, ":vf"); c5_dec(&b, q->view_format); sb_s(&b, ":sw"); c5_hex(&b, q->swizzle); }
        else { sb_s(&b, ":s"); c5_hex(&b, q->sampler); } }
    sb_s(&b, "\n"); L[b.n] = 0; plat_write(g_w1d_dfh, L); g_w1d_n[2]++;
}
/* c5_execute_b, right after a draw was emitted inside the open pass (submit thread) */
static void w1d_draw(const NgfX *X, u32 k, const UdrBeginPass *cur) {
    if (!g_w1d_df || (u32)g_c5_fl < g_w1d_df || (u32)g_c5_fl > g_w1d_df2 || X->kind > 2) return;
    w1d_active(); u32 fl = (u32)g_c5_fl; if (fl != g_w1d_fl) { g_w1d_fl = fl; g_w1d_pn = 0; g_w1d_dip = 0; g_w1d_nseen = 0; }
    u32 d = ++g_w1d_dip;
    if (g_w1d_k1 && (k + 1 < g_w1d_k0 || k + 1 > g_w1d_k1)) return;
    int hit = 0; for (u32 i = 0; i < cur->ncolor && i < UDR_MAX_TARGETS && !hit; i++) if (cur->color[i].image && w1io_ga_listed(w1d_ga(cur->color[i].image))) hit = 1;
    if (!hit && cur->depth.image && w1io_ga_listed(w1d_ga(cur->depth.image))) hit = 1;
    if (!hit) return;
    w1d_row(X, k, d);
    c5_emit_rec(UDR_OP_END_PASS, 0, 0);
    { UdrBarrier bb = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &bb, sizeof bb); }   /* the draw's writes are visible to the copy */
    u64 ne = 0; int rw = g_w1d_rb && fl >= g_w1d_ra && fl < g_w1d_rb;
    w1d_targets(cur, d, k + 1, X->ps, 0, rw, &ne);
    for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j; const UdrBinding *q = &g_c5_b[i];
        if ((g_w1d_m & 16) && q->id && (q->type == UDR_BIND_SAMPLED_IMAGE || q->type == UDR_BIND_COMBINED)) {   /* the sampled level / layer, once per (image, level, layer) per pass */
            int seen = 0; for (u32 s = 0; s < g_w1d_nseen; s++) if (g_w1d_seen[s].id == q->id && g_w1d_seen[s].mip == q->base_mip && g_w1d_seen[s].layer == q->base_layer) seen = 1;
            if (seen || g_w1d_nseen >= 256) continue;
            g_w1d_seen[g_w1d_nseen].id = q->id; g_w1d_seen[g_w1d_nseen].mip = q->base_mip; g_w1d_seen[g_w1d_nseen].layer = q->base_layer; g_w1d_nseen++;
            u64 ga = w1d_ga(q->id); if (w1d_emit(W1D_K_IMG, q->id, q->base_mip, q->base_layer, (g_w1d_m & 8) ? 1 : 0, 16 + q->binding, W1IO_A_COLOR, d, k + 1, X->ps, ga, rw && w1io_ga_listed(ga), 0, 0, 0)) g_w1d_n[6]++; }
        else if ((g_w1d_m & 32) && q->id && (q->type == UDR_BIND_UNIFORM_BUFFER || q->type == UDR_BIND_STORAGE_BUFFER)) {   /* NGF's GPU bytes of the binding (<= 1 MB) */
            u64 a = g_nm_ba && g_nm_ba[i] ? g_nm_ba[i] : g_c5_bsrc ? g_c5_bsrc[i] : 0, n = g_nm_ba && g_nm_ba[i] ? (g_nm_bl[i] & 0x7FFFFFFFu) : g_c5_bsrn ? g_c5_bsrn[i] : 0;
            u64 rg = q->range ? q->range : n; if (!rg || rg > (1u << 20)) continue;
            u64 gh = a && n && n <= (1u << 20) && mem_ok(a, n) ? w1d_fnv((const void *)a, n) : 0;
            if (w1d_emit(W1D_K_BUF, q->id, 0, 0, 0, 64 + q->binding, 0, d, k + 1, X->ps, a, 0, q->offset, rg, gh)) g_w1d_n[7]++; } }
    { UdrBarrier bb = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &bb, sizeof bb); }   /* the copies are done before the pass writes again */
    c5_emit_rec(UDR_OP_BEGIN_PASS, cur, sizeof *cur);   /* every load of the NGF pass record is LOAD (c5_execute_b) */
    g_w1d_n[1]++;
}
/* backend thread (or the S4 thread through udr_poll_arb): the bytes of one read-back. Image: w x h texels of the level; with
   UDR_READBACK_ALL every layer (or 3D slice), then the stencil bytes of every layer. Buffer: w = h = 0. */
static void w1d_rb(u32 tag, u32 w, u32 h, u32 fmt, const void *px, u64 bytes) {
    W1dE *e = &g_w1d_e[tag - W1D_TAG];
    if (__atomic_load_n(&e->st, __ATOMIC_ACQUIRE) != 1) { __atomic_add_fetch(&g_w1d_n[4], 1, __ATOMIC_RELAXED); return; }
    if (e->kind == W1D_K_BUF) {
        w1io_lock();
        if (!g_w1d_bfh) { char p[300]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/w1d_bufs.tsv"); g_w1d_bfh = plat_open_write(p); if (g_w1d_bfh) plat_write(g_w1d_bfh, "frame\tpass\tdraw\torder\tbinding\tgpu_id\tgame_addr\tbytes\tgame_hash_at_record\tgpu_hash\n"); }
        if (g_w1d_bfh) { char L[300]; Sb x = {L, 0, sizeof L - 1}; c5_dec(&x, e->frame); sb_s(&x, "\t"); c5_dec(&x, e->pass); sb_s(&x, "\t"); c5_dec(&x, e->draw); sb_s(&x, "\t"); c5_dec(&x, e->order); sb_s(&x, "\t"); c5_dec(&x, e->slot - 64);
            sb_s(&x, "\t"); c5_hex(&x, e->id); sb_s(&x, "\t"); c5_hex(&x, e->ga); sb_s(&x, "\t"); c5_dec(&x, (i64)bytes); sb_s(&x, "\t"); c5_hex(&x, e->gh); sb_s(&x, "\t"); if (px) c5_hex(&x, w1d_fnv(px, bytes)); else sb_s(&x, "-");
            sb_s(&x, "\n"); L[x.n] = 0; plat_write(g_w1d_bfh, L); __atomic_add_fetch(&g_w1d_n[8], 1, __ATOMIC_RELAXED); }
        w1io_unlock(); __atomic_store_n(&e->st, 0, __ATOMIC_RELEASE); return; }
    u32 blk = w1d_blockfmt(fmt) ? 4 : 1, bw = (w + blk - 1) / blk, bh = (h + blk - 1) / blk, eb = udr_format_bytes(fmt);
    int st = e->all && w1d_has_stencil(fmt); u64 lay = (u64)bw * bh * eb, per = lay + (st ? (u64)w * h : 0);
    u32 nl = e->all ? (per ? (u32)(bytes / per) : 0) : 1;
    if (!px || !eb || !nl || (e->all ? (u64)nl * per != bytes : lay > bytes)) { __atomic_add_fetch(&g_w1d_n[9], 1, __ATOMIC_RELAXED); __atomic_store_n(&e->st, 0, __ATOMIC_RELEASE); return; }
    u32 l0 = e->all ? 0 : e->layer, l1 = e->all ? nl : e->layer + 1;
    if (e->all && !(g_w1d_m & 8)) { if (e->layer >= nl) { __atomic_add_fetch(&g_w1d_n[9], 1, __ATOMIC_RELAXED); __atomic_store_n(&e->st, 0, __ATOMIC_RELEASE); return; } l0 = e->layer; l1 = e->layer + 1; }
    for (u32 l = l0; l < l1; l++) for (u32 a = 0; a < (st ? 2u : 1u); a++) {
        W1dHdr H; h_memset(&H, 0, sizeof H);
        H.side = 0; H.frame = e->frame; H.pass = e->pass; H.draw = e->draw; H.order = e->order; H.slot = e->slot; H.mip = e->mip; H.layer = l; H.nlayers = nl;
        H.ga = e->ga; H.img = e->id; H.ps = e->ps; H.w = w; H.h = h; H.tile = g_w1d_T;
        const u8 *src; u64 avail;
        if (!a) { H.aspect = w1d_is_depth(fmt) ? W1IO_A_DEPTH : W1IO_A_COLOR; H.fmt = fmt; H.ebytes = eb; H.bw = bw; H.bh = bh;
            src = (const u8 *)px + (e->all ? (u64)l * lay : 0); avail = lay; }
        else { H.aspect = W1IO_A_STENCIL; H.fmt = W1IO_FMT_S8; H.ebytes = 1; H.bw = w; H.bh = h; H.slot = 9;
            src = (const u8 *)px + (u64)nl * lay + (u64)l * w * h; avail = (u64)w * h; }
        W1dHdr R = H;
        w1io_tiles(&H, src, avail);
        if (e->raw) { R.full = H.full; w1io_raw(&R, src, avail); } }
    __atomic_store_n(&e->st, 0, __ATOMIC_RELEASE);
}
static void w1d_report(void) {
    if (!w1d_on()) return;
    say("  w1 DIAG (NGF, dev): pass-end read-backs "); say_dec((i64)g_w1d_n[0]); say(", draw splits "); say_dec((i64)g_w1d_n[1]); say(", draw rows "); say_dec((i64)g_w1d_n[2]);
    say(", input image / buffer read-backs "); say_dec((i64)g_w1d_n[6]); say(" / "); say_dec((i64)g_w1d_n[7]); say(" (buffer rows "); say_dec((i64)g_w1d_n[8]);
    say("), targets filtered out by --ngf-diag-ga "); say_dec((i64)g_w1d_n[5]); say(", ring full (read-back NOT made) "); say_dec((i64)g_w1d_n[3]); say(", stray deliveries "); say_dec((i64)g_w1d_n[4]);
    say(", layer / size mismatches "); say_dec((i64)g_w1d_n[9]); say(g_w1d_n[0] + g_w1d_n[1] ? "\n" : " - *** NOTHING captured: check the frame window / --ngf-diag-ga\n");
    w1io_report("NGF", 0);
    if (g_w1d_dfh) { plat_close(g_w1d_dfh); g_w1d_dfh = 0; }
    w1io_close();
}
