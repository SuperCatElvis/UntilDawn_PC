/* ngf_rtdump.c - w46_m9_3 T16 diagnostic (--ngf-rtdump N, development, default OFF; class C, measurement only: nothing executed changes).
   Why: the NGF-only gameplay image (Q29) is blurred everywhere, characters unlit, exposure varies run to run; the C5 per-draw table
   (ngf_frame_N_draws.tsv, c5_write_tsv) exists only for the C5 WINDOW frame, which in NGF-only mode is frame 4 (logos). This writes the
   SAME table for one chosen frame of the continuous (S3 history) execution, so an NGF-only gameplay frame can be compared row by row
   with a shadow run's ngf_frame_N_draws.tsv of the same scene / flip (columns 1-45 identical; m9\rtcmp.py aligns the two).
   File: Logs\captures\ngf_rtdump_N.tsv, one row per record EXECUTED in NGF frame N (C5 flip count; the log line names the process
   flip), in execution order. Columns 1-45 = c5_write_tsv's (row .. zs; reason = why the record was made, from its diagnostic row;
   rt0-3 = colour target bases, st = registry state of each base (ngf_res_rt_image: 0 not in hash, 1 placeholder, 2 registered without
   image, 3 image, 4 re-based, + 8 * family; -2 none), want / have = wanted / registered format, depth / dst / dwant / dhave likewise,
   pw / ph = pass size, id0 / id1 / did = the images NGF bound, rid0-2 = the registry's images of rt0 / rt1 / depth (id != rid ->
   a C5 alias or depth twin was used), rt0_w / rt0_h = the registry T# size), then w46 columns: x_kind, x_ncol, x_col0..3, x_dep
   (image ids of the executed pass), x_pw, x_ph, x_vp (viewport w x h), x_twf (image copied into the depth twin first), x_dg (0 = the
   diagnostic row was recycled: columns 2-45 are then '-'). A last line 'present' = the display buffer base, its registry state and
   image (id, format, size) = the source of the frame NGF presents. Rows of a recycled diagnostic ring are marked, never guessed. */
static void rtd_x(Sb *b, const NgfX *X) {
    sb_s(b, "\t"); c5_dec(b, X->kind); sb_s(b, "\t"); c5_dec(b, X->ncol);
    for (u32 k = 0; k < 4; k++) { sb_s(b, "\t"); c5_hex(b, k < 8 ? X->col[k] : 0); }
    sb_s(b, "\t"); c5_hex(b, X->dep); sb_s(b, "\t"); c5_dec(b, X->pw); sb_s(b, "\t"); c5_dec(b, X->ph);
    sb_s(b, "\t"); c5_dec(b, (i64)X->vp.w); sb_s(b, "x"); c5_dec(b, (i64)(X->vp.h < 0 ? -X->vp.h : X->vp.h)); sb_s(b, "\t"); c5_hex(b, X->twf); sb_s(b, "\t"); c5_dec(b, X->dg);
}
static void rtd_dg(Sb *b, const C5Dg *d) {   /* the 44 columns after 'row', as c5_write_tsv writes them */
    sb_s(b, "\t"); sb_s(b, d->reason < C5R_N ? g_c5_rn[d->reason] : "?"); sb_s(b, "\t"); c5_dec(b, d->xi); sb_s(b, "\t"); c5_dec(b, d->order); sb_s(b, "\t"); c5_dec(b, d->pass);
    sb_s(b, "\t"); c5_dec(b, d->pipe); sb_s(b, "\t"); c5_dec(b, d->kind); sb_s(b, "\t"); c5_dec(b, d->count); sb_s(b, "\t"); c5_dec(b, d->ncol);
    for (u32 k = 0; k < 4; k++) { sb_s(b, "\t"); c5_hex(b, d->rt[k]); sb_s(b, "\t"); c5_dec(b, d->st[k]); if (k < 2) { sb_s(b, "\t"); c5_dec(b, d->want[k]); sb_s(b, "\t"); c5_dec(b, d->have[k]); } }
    sb_s(b, "\t"); c5_hex(b, d->dep); sb_s(b, "\t"); c5_dec(b, d->dst); sb_s(b, "\t"); c5_dec(b, d->dwant); sb_s(b, "\t"); c5_dec(b, d->dhave);
    sb_s(b, "\t"); c5_dec(b, d->pw); sb_s(b, "\t"); c5_dec(b, d->ph);
    for (u32 k = 0; k < 4; k++) { sb_s(b, "\t"); c5_dec(b, (i64)d->vp[k]); }
    for (u32 k = 0; k < 2; k++) { sb_s(b, "\t"); c5_hex(b, d->cid[k]); } sb_s(b, "\t"); c5_hex(b, d->did); sb_s(b, "\t"); c5_dec(b, d->fbk);
    for (u32 k = 0; k < 3; k++) { sb_s(b, "\t"); c5_hex(b, d->rid[k]); } sb_s(b, "\t"); c5_hex(b, d->miss); sb_s(b, "\t"); c5_dec(b, d->mst); sb_s(b, "\t"); c5_dec(b, d->rtw); sb_s(b, "\t"); c5_dec(b, d->rth);
    sb_s(b, "\t"); c5_hex(b, d->vsa); sb_s(b, "\t"); c5_hex(b, d->psa); sb_s(b, "\t"); c5_dec(b, d->zs);
}
/* w46_m9_4b (coordinator 6 Dec, Q32): several frames per run. --ngf-rtdump takes a comma list of NGF frames and / or A:B:S ranges
   (every S-th frame from A to B), up to RTD_MAX dumps in all, e.g. --ngf-rtdump 2750:3150:50 or 2800,2850,3000. One file per frame.
   Also works in an E6 + NGF shadow run: the history frames of a --ngf-c5-frames K window (K-1 frames before --ngf-c5-frame N) pass
   through the same branch, so both sides can be dumped in the same format. g_ngf_rtdump = number of frames listed (0 = off). */
enum { RTD_MAX = 32 };
static u32 g_rtd_fl[RTD_MAX], g_rtd_done[RTD_MAX];
static void rtd_parse(const char *q) {   /* e3_loader.c option parser */
    while (*q) { u64 v[3] = {0, 0, 0}; int k = 0;
        for (;;) { while (*q >= '0' && *q <= '9') v[k] = v[k] * 10 + (u64)(*q++ - '0'); if (*q == ':' && k < 2) { q++; k++; continue; } break; }
        if (k == 0) { if (v[0] && g_ngf_rtdump < RTD_MAX) g_rtd_fl[g_ngf_rtdump++] = (u32)v[0]; }
        else { u64 st = k == 2 && v[2] ? v[2] : 1; for (u64 f = v[0]; f && f <= v[1] && g_ngf_rtdump < RTD_MAX; f += st) g_rtd_fl[g_ngf_rtdump++] = (u32)f; }
        while (*q && *q != ',') q++; if (*q) q++; }
}
/* w46 --ngf-white-catch N (dev, default OFF; measurement only, nothing executed changes). Why: one presented frame comes out with a layer
   white (user, qacn1 flip 700: the background behind Sam white for one frame; P38: white / blue squares for one shot) about once in ~2000
   shots, and no scheduled dump can be aimed at it. With the option, the --ngf-rtdump table of EVERY shot frame (the frames whose window
   pixels are read back: --ngf-present-shots K / --shots) is kept in memory, the last WC_N of them. When a shot's share of white pixels
   (r, g, b all > 235) reaches N per mille while the previous shot's was below N / 2, the kept tables are written as
   ngf_white_<shot>_tbl_<frame>.tsv (same columns as ngf_rtdump_F.tsv; the white frame's own table and the normal ones before it, to
   compare row by row with m9\rtcmp.py) - at most 8 events per run. Lines: 'w46 WHITE CATCH (--ngf-white-catch) ACTIVE' at the first shot,
   one 'w46 WHITE' line per event, and 'w46 WHITE CATCH: shots checked S, tables kept K, events E' every 100 shots. */
enum { WC_N = 4 };
static struct { u32 fl, rows; char *b; u64 n, cap; } g_wc[WC_N];
static u32 g_wc_next; static int g_wc_mem = -1; static volatile int g_wc_lock; static u64 g_wc_kept, g_wc_shots, g_wc_ev; static u32 g_wc_prev = 1000;
static void rtd_w(void *f, const char *s) {   /* file, or the ring slot being filled */
    if (g_wc_mem < 0) { plat_write(f, s); return; }
    u64 l = 0; while (s[l]) l++;
    if (g_wc[g_wc_mem].n + l + 1 > g_wc[g_wc_mem].cap) {
        u64 nc = (g_wc[g_wc_mem].n + l + 1) * 2; if (nc < (1u << 20)) nc = 1u << 20;
        char *nb = (char *)malloc(nc); if (!nb) return;
        if (g_wc[g_wc_mem].b) { mem_copy(nb, g_wc[g_wc_mem].b, g_wc[g_wc_mem].n); free(g_wc[g_wc_mem].b); }
        g_wc[g_wc_mem].b = nb; g_wc[g_wc_mem].cap = nc;
    }
    mem_copy(g_wc[g_wc_mem].b + g_wc[g_wc_mem].n, s, l); g_wc[g_wc_mem].n += l;
}
static void w46_wc_check(u32 fid, u64 wh, u64 tot) {   /* ngf_c5.c present-window readback, every shot */
    if (!tot) return;
    u32 sh = (u32)(wh * 1000 / tot), prev = g_wc_prev; g_wc_prev = sh;
    if (!g_wc_shots++) { say("  w46 WHITE CATCH (--ngf-white-catch) ACTIVE: threshold "); say_dec((i64)g_ngf_wcatch); say(" per mille of pixels with r, g, b > 235; tables of the last "); say_dec(WC_N); say(" shot frames kept in memory\n"); }
    if (g_wc_shots % 100 == 0) { say("  w46 WHITE CATCH: shots checked "); say_dec((i64)g_wc_shots); say(", tables kept "); say_dec((i64)g_wc_kept); say(", events "); say_dec((i64)g_wc_ev); say("\n"); }
    if (sh < g_ngf_wcatch || prev * 2 >= g_ngf_wcatch || g_wc_ev >= 8) return;
    if (__atomic_exchange_n(&g_wc_lock, 1, __ATOMIC_ACQUIRE)) { say("  w46 WHITE: shot "); say_dec((i64)fid); say(" white but the table ring is being filled - nothing written\n"); return; }
    g_wc_ev++;
    say("  w46 WHITE: shot "); say_dec((i64)fid); say(" white "); say_dec((i64)sh); say(" per mille (previous shot "); say_dec((i64)prev); say("); tables written:");
    for (u32 k = 0; k < WC_N; k++) {
        if (!g_wc[k].b || !g_wc[k].n) continue;
        char p[300]; Sb sb = {p, 0, sizeof p}; char t[24]; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_white_"); fmt_dec(t, fid); sb_s(&sb, t); sb_s(&sb, "_tbl_"); fmt_dec(t, g_wc[k].fl); sb_s(&sb, t); sb_s(&sb, ".tsv"); p[sb.n] = 0;
        void *f = plat_open_write(p); if (!f) { say(" (cannot create "); say(p); say(")"); continue; }
        plat_write_bin(f, g_wc[k].b, g_wc[k].n); plat_close(f);
        say(" frame "); say_dec((i64)g_wc[k].fl); say(" ("); say_dec((i64)g_wc[k].rows); say(" records)");
    }
    say("\n");
    __atomic_store_n(&g_wc_lock, 0, __ATOMIC_RELEASE);
}
static int c5_ps_want(u64 fid);   /* ngf_c5.c */
/* ngf_c5.c c5_execute_b, history-frame branch, before the executed records leave g_c5_ord: disp = the display buffer, n = records executed */
static void w46_stl_frame(u32 n);   /* w46_m9_4d (ngf_stale.c, included below) */
static void w46_cbd_frame(u32 n);   /* w46_m9_5c (ngf_cbdump.c, included by ngf_stale.c) */
static void w47_geo_frame(u32 n);   /* w47 G1 (ngf_geo.c, included by ngf_c5.c after this file) */
static void w46_rtdump(u64 disp, u32 n) {
    w46_stl_frame(n);   /* w46_m9_4d --ngf-stale (dev, OFF): returns at once when off */
    w46_cf_frame(n);   /* w46_m9_9 --ngf-cefill (dev, OFF): returns at once when off */
    w46_ph_frame(n);   /* w46_m9_10 --ngf-phash-draw (dev, OFF): returns at once when off */
    w46_tl_frame(n);   /* w46_m9_11 --ngf-tess-log (dev, OFF): returns at once when off */
    w46_brb_frame(n);   /* w46_m9_8 --ngf-bindrb (dev, OFF): returns at once when off */
    w46_cbd_frame(n);   /* w46_m9_5c --ngf-cbdump (dev, OFF): returns at once when off */
    w47_geo_frame(n);   /* w47 G1 --ngf-geodump (dev, OFF): returns at once when off; its own file for the --ngf-rtdump frames */
    int wc = g_ngf_wcatch && c5_ps_want(g_c5_fl);   /* w46 --ngf-white-catch: every shot frame's table into the memory ring */
    if (!g_ngf_rtdump && !wc) return;
    u32 j = 0; while (j < g_ngf_rtdump && (g_rtd_fl[j] != (u32)g_c5_fl || g_rtd_done[j])) j++;
    int listed = j < g_ngf_rtdump;
    if (!listed && !wc) return;
    char p[300]; void *f = (void *)1;
    if (listed) {
        g_rtd_done[j] = 1;
        Sb sb = {p, 0, sizeof p}; char t[24]; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_rtdump_"); fmt_dec(t, g_rtd_fl[j]); sb_s(&sb, t); sb_s(&sb, ".tsv"); p[sb.n] = 0;
        f = plat_open_write(p); if (!f) { say("  NGF rtdump (--ngf-rtdump, dev): cannot create "); say(p); say("\n"); return; }
    } else {
        while (__atomic_exchange_n(&g_wc_lock, 1, __ATOMIC_ACQUIRE)) { }
        u32 s = g_wc_next++ % WC_N; g_wc[s].fl = (u32)g_c5_fl; g_wc[s].n = 0; g_wc_mem = (int)s;
    }
    rtd_w(f, "row\treason\txi\torder\tpass\tpipe\tkind\tcount\tncol\trt0\tst0\twant0\thave0\trt1\tst1\twant1\thave1\trt2\tst2\trt3\tst3\tdepth\tdst\tdwant\tdhave\tpw\tph\tvp_x\tvp_y\tvp_w\tvp_h\tid0\tid1\tdid\tfbcopy\trid0\trid1\trid2\tmiss\tmiss_st\trt0_w\trt0_h\tvs\tps\tzs"
                  "\tx_kind\tx_ncol\tx_col0\tx_col1\tx_col2\tx_col3\tx_dep\tx_pw\tx_ph\tx_vp\tx_twf\tx_dg\tvs_key\tps_key\tudr_pipe\tbindings\n");   /* w46_m9_22: the last four = the game-leg join (inventory SHADERS.tsv variant keys) + every bound object */
    static char L[8000]; u32 rows = 0, recyc = 0, alias = 0;
    c5_lock();
    for (u32 k = 0; k < n && k < g_c5_nord; k++) {
        const NgfX *X = &g_c5_x[g_c5_ord[k] - 1]; Sb b = {L, 0, sizeof L - 2};
        c5_dec(&b, k + 1);
        const C5Dg *d = X->dg && X->dg <= C5_X_N && g_c5_dg ? &g_c5_dg[X->dg - 1] : 0;
        u32 slot = g_c5_ord[k] - 1;   /* the row is this record's only if its xi = ((generation << 16) | slot) + 1 (c5_end_t; recycled rows fail) */
        if (d && d->xi && ((d->xi - 1) & 0xFFFF) == (slot & 0xFFFF) && (!g_c5_xgen || ((d->xi - 1) >> 16) == g_c5_xgen[slot])) { rtd_dg(&b, d); if ((d->cid[0] && d->rid[0] && d->cid[0] != d->rid[0]) || (d->did && d->rid[2] && d->did != d->rid[2])) alias++; }
        else { for (u32 c = 0; c < 44; c++) sb_s(&b, "\t-"); recyc++; }
        rtd_x(&b, X);
        { const NshPipe *np = X->kind != 3 && X->kind != 4 && !X->irp && X->pipe < NSH_PIPE_N ? &g_nsh_pipe[X->pipe] : 0;   /* w46_m9_22: shader variant keys (draws), udr pipeline id, bindings */
          sb_s(&b, "\t"); if (np && np->vs_var < NSH_VAR_N) c5_hex(&b, g_nsh_var[np->vs_var].key); else sb_s(&b, "-");
          sb_s(&b, "\t"); if (np && np->has_ps && np->ps_var < NSH_VAR_N) c5_hex(&b, g_nsh_var[np->ps_var].key); else sb_s(&b, "-");
          sb_s(&b, "\t"); if (np && np->xpc) c5_hex(&b, np->xpc->id); else sb_s(&b, "-");
          sb_s(&b, "\t"); if (!X->nb) sb_s(&b, "-");
          for (u32 j = 0; j < X->nb && b.n + 140 < b.cap; j++) { const UdrBinding *q = &g_c5_b[X->b0 + j]; if (j) sb_s(&b, ";");   /* binding:type:id then images :base_mip+mip_count:view_format, buffers :offset+range (image format / size: ngf_life_F.tsv by id) */
              c5_dec(&b, q->binding); sb_s(&b, ":"); c5_dec(&b, q->type); sb_s(&b, ":"); c5_hex(&b, q->id);
              if (nsh_use_of(q->type) == 2) { sb_s(&b, ":"); c5_dec(&b, (i64)q->offset); sb_s(&b, "+"); c5_dec(&b, (i64)q->range); }
              else if (q->type != UDR_BIND_SAMPLER) { sb_s(&b, ":"); c5_dec(&b, q->base_mip); sb_s(&b, "+"); c5_dec(&b, q->mip_count); sb_s(&b, ":"); c5_dec(&b, q->view_format); } } }
        sb_s(&b, "\n"); L[b.n] = 0; rtd_w(f, L); rows++;
    }
    c5_unlock();
    { u32 id = 0, fmt = 0, w = 0, h = 0; int st = -1; int ok = disp ? ngf_res_rt_image(disp, &id, &fmt, &w, &h, &st) : 0; Sb b = {L, 0, sizeof L - 2};
      sb_s(&b, "present\tdisplay buffer\t"); c5_hex(&b, disp); sb_s(&b, "\tstate\t"); c5_dec(&b, st); sb_s(&b, "\timage\t"); c5_hex(&b, ok ? id : 0); sb_s(&b, "\tformat\t"); c5_dec(&b, ok ? fmt : 0);
      sb_s(&b, "\tsize\t"); c5_dec(&b, ok ? w : 0); sb_s(&b, "x"); c5_dec(&b, ok ? h : 0); sb_s(&b, "\tdisplay\t"); c5_dec(&b, g_vo_attr.w); sb_s(&b, "x"); c5_dec(&b, g_vo_attr.h); sb_s(&b, "\n"); L[b.n] = 0; rtd_w(f, L); }
    if (!listed) { g_wc[g_wc_mem].rows = rows; g_wc_mem = -1; __atomic_store_n(&g_wc_lock, 0, __ATOMIC_RELEASE); g_wc_kept++; return; }
    plat_close(f);
    say("  NGF rtdump (--ngf-rtdump, dev): NGF frame "); say_dec((i64)g_c5_fl); say(" (process flip "); say_dec((i64)g_flips); say("): "); say(p); say(", records ");
    say_dec((i64)rows); say(" (diagnostic row recycled: "); say_dec((i64)recyc); say("; alias / twin bound instead of the registry image: "); say_dec((i64)alias); say(")\n");
}
#include "ngf_stale.c"   /* w46_m9_4d T16 (--ngf-stale F, dev, default OFF; class C, measurement only) */
