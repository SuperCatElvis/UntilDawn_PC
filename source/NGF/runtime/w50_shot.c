/* w50_shot.c - w50 SHOT (development only, every part OFF by default): scene- and camera-based capture for NGF and the
   E6 reference, so captures land on the same shot in every configuration instead of on fixed flip numbers.
   Included by ngf_c5.c (needs the C5 flip counter, the XC2 / present-shot windows and c5_bmp32).

   1. CAMTRACK (--cam-track [MM], e3_loader.c cam_probe): the game's own camera position, read where its post-process
      effector manager is updated with it (eboot+0xd707f0, the same site as atmosphere probe 9; rsi = the camera
      position, 01.03 eboot). Once per game frame (CPU update, before that frame's GPU work is submitted). A jump of
      more than MM millimetres (default 500) between consecutive frames is a CAMERA CUT: the shot counter advances.
      captures/camtrack.csv: flip, C5 flip, shot, x y z (mm), jump (mm), cut flag. Renderer-independent: the same shot
      numbers and positions in NGF-only, hybrid and E6 runs (tools/shots.py aligns runs by them).
   2. SHOT WINDOWS (--shot-win S:A:B, up to 8; S = shot number, * = every cut): when shot S starts, every capture window
      given on the command line (--ngf-diag-xc2, --xc2-detail, --ngf-present-shots-win, E6 --e6-xc) is moved to frames
      [start + A, start + B) of its own counter. A >= 0 (the cut is seen before its first frame is rendered).
   3. SHOT RING (--ngf-shot-ring K[:L], needs --ngf-present-win): every presented frame is read back (downscaled 2x)
      into a ring of K frames; nothing is written until a TRIGGER: a camera cut (frames before and after it) or the
      frame detector (one frame whose mean level or lower-third sharpness differs from BOTH neighbours while they agree:
      a flash, a dark dip, a focus / exposure toggle). Then the K frames before and L after (default K / 2) are written as
      captures/ring_<flip>_<reason>.bmp and listed in captures/shot_events.csv. The readback of every frame costs time:
      development runs only, never benchmarks. */
static u32 g_w50_sw_n, g_w50_sw_s[8], g_w50_sw_all[8]; static i32 g_w50_sw_a[8], g_w50_sw_b[8];
static u32 g_w50_rl, g_w50_rn; static u8 *g_w50_rbuf; static u32 g_w50_rw, g_w50_rh, g_w50_rfl[64]; static float g_w50_rlum[64], g_w50_rshp[64];
static u64 g_w50_rflush_to; static u32 g_w50_rwritten, g_w50_rtrig; static void *g_w50_rev; static volatile u32 g_w50_rlk;
static void *g_w50_camf;
static void w50_sw_parse(const char *q) {   /* S:A:B */
    if (g_w50_sw_n >= 8) return; u32 k = g_w50_sw_n; int all = 0; u32 s = 0; i32 a = 0, b = 0, neg = 0;
    if (*q == '*') { all = 1; q++; } else while (*q >= '0' && *q <= '9') s = s * 10 + (u32)(*q++ - '0');
    if (*q == ':') q++; if (*q == '-') { neg = 1; q++; } while (*q >= '0' && *q <= '9') a = a * 10 + (*q++ - '0'); if (neg) a = -a; neg = 0;
    if (*q == ':') q++; if (*q == '-') { neg = 1; q++; } while (*q >= '0' && *q <= '9') b = b * 10 + (*q++ - '0'); if (neg) b = -b;
    if (a < 0) a = 0; if (b <= a) b = a + 1;
    g_w50_sw_s[k] = s; g_w50_sw_all[k] = (u32)all; g_w50_sw_a[k] = a; g_w50_sw_b[k] = b; g_w50_sw_n = k + 1;
}
static void w50_ring_trigger(u32 flip, const char *why); static void w50_rl(void); static void w50_ru(void); static void w50_ring_event2(u32 flip, const char *why, float a, float b, i32 tx, i32 ty, u32 run);
/* the camera probe (e3_loader.c) calls this through g_w50_cam_cb at a cut: shot = the new shot's number, flip = the game frame */
static void w50_shot_cut(u32 shot, u32 flip) {
    u64 c5 = g_c5_fl; u64 fid = g_ngf_vo ? __atomic_load_n(&g_vo_frame_id, __ATOMIC_ACQUIRE) : g_c5_fl;
    for (u32 i = 0; i < g_w50_sw_n; i++) { if (!g_w50_sw_all[i] && g_w50_sw_s[i] != shot) continue;
        u32 a = (u32)g_w50_sw_a[i], b = (u32)g_w50_sw_b[i];
        if (g_w50_xc2_b) { g_w50_xc2_a = (u32)c5 + a; g_w50_xc2_b = (u32)c5 + b; }
        if (g_xc2_det_b) { g_xc2_det_a = (u32)c5 + a; g_xc2_det_b = (u32)c5 + b; }
        if (g_w47_psb) { g_w47_psa = fid + a; g_w47_psb = fid + b - 1; }
#ifdef E6XC_SET
        if (g_x6_b) E6XC_SET((u32)g_flips + a, (u32)g_flips + b);
#endif
        say("  w50 SHOT-WIN: shot "); say_dec(shot); say(" starts at game flip "); say_dec(flip); say(" (C5 flip "); say_dec((i64)c5); say("): windows moved to +"); say_dec(a); say(" .. +"); say_dec(b); say("\n"); }
    if (g_w50_rk) { w50_ring_trigger(flip, "cut"); w50_rl(); w50_ring_event2(flip, "cut", 0, 0, -1, -1, 0); w50_ru(); }
}
/* ---- shot ring ---- */
static void w50_rl(void) { while (__atomic_exchange_n(&g_w50_rlk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static void w50_ru(void) { __atomic_store_n(&g_w50_rlk, 0, __ATOMIC_RELEASE); }
static void w50_ring_write(u32 slot, const char *why) {
    char p[300]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ring_"); sb_d(&sb, (i64)g_w50_rfl[slot]); sb_s(&sb, "_"); sb_s(&sb, why); sb_s(&sb, ".bmp");
    if (c5_bmp32(p, g_w50_rw, g_w50_rh, g_w50_rbuf + (u64)slot * g_w50_rw * g_w50_rh * 4)) g_w50_rwritten++;
}
static void w50_ring_event(u32 flip, const char *why, float a, float b) {
    if (!g_w50_rev) { char p[300]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/shot_events.csv"); g_w50_rev = plat_open_write(p); if (g_w50_rev) plat_write(g_w50_rev, "flip,reason,level_x1000,sharp_x1000\n"); }
    if (!g_w50_rev) return; char L[160]; Sb sb = {L, 0, sizeof L}; sb_d(&sb, flip); sb_s(&sb, ","); sb_s(&sb, why); sb_s(&sb, ","); sb_d(&sb, (i64)(a * 1000)); sb_s(&sb, ","); sb_d(&sb, (i64)(b * 1000)); sb_s(&sb, "\n"); L[sb.n < (int)sizeof L ? sb.n : (int)sizeof L - 1] = 0; plat_write(g_w50_rev, L);
}
static void w50_ring_trigger(u32 flip, const char *why) {   /* the frames already in the ring before flip + the next L frames */
    w50_rl(); if (g_w50_rtrig >= 400) { w50_ru(); return; } g_w50_rtrig++;
    for (u32 i = 0; i < g_w50_rk && i < g_w50_rn; i++) { u32 s = i; if (g_w50_rfl[s] + g_w50_rk >= flip && g_w50_rfl[s] <= flip) w50_ring_write(s, why); }
    if (flip + g_w50_rl > g_w50_rflush_to) g_w50_rflush_to = flip + g_w50_rl;
    w50_ru();
}
/* per-frame renderer signals, written at the end of each C5 execution (ngf_c5.c): UI draws, skipped draws */
static u32 g_w50_fs_fl[64], g_w50_fs_ui[64], g_w50_fs_sk[64], g_w50_rper[12]; static void *g_w50_fsf;
static void w50_fstat_put(u32 fl, u32 ui, u32 sk) { u32 k = fl & 63; g_w50_fs_ui[k] = ui; g_w50_fs_sk[k] = sk; g_w50_fs_fl[k] = fl; }
static void w50_stats_row(u32 fb, float lum, float shp, u32 slot) {   /* captures/frame_stats.csv: one row per ring frame (cheap; for whole-run review) */
    (void)slot; if (!g_w50_fsf) { char p[300]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/frame_stats.csv"); g_w50_fsf = plat_open_write(p); if (g_w50_fsf) plat_write(g_w50_fsf, "flip,shot,level_x1000,sharp_x1000,ui_draws,skipped\n"); }
    if (!g_w50_fsf) return; u32 k = fb & 63; char L[160]; Sb sb = {L, 0, sizeof L}; sb_d(&sb, fb); sb_s(&sb, ","); sb_d(&sb, g_w50_cam_shot); sb_s(&sb, ","); sb_d(&sb, (i64)(lum * 1000)); sb_s(&sb, ","); sb_d(&sb, (i64)(shp * 1000));
    sb_s(&sb, ","); sb_d(&sb, g_w50_fs_fl[k] == fb ? (i64)g_w50_fs_ui[k] : -1); sb_s(&sb, ","); sb_d(&sb, g_w50_fs_fl[k] == fb ? (i64)g_w50_fs_sk[k] : -1); sb_s(&sb, "\n"); L[sb.n < (int)sizeof L ? sb.n : (int)sizeof L - 1] = 0; plat_write(g_w50_fsf, L);
}
static void w50_ring_event2(u32 flip, const char *why, float a, float b, i32 tx, i32 ty, u32 run) {
    if (!g_w50_rev) { char p[300]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/shot_events.csv"); g_w50_rev = plat_open_write(p); if (g_w50_rev) plat_write(g_w50_rev, "flip,reason,level_x1000,sharp_x1000\n"); }
    if (!g_w50_rev) return; char L[200]; Sb sb = {L, 0, sizeof L}; sb_d(&sb, flip); sb_s(&sb, ","); sb_s(&sb, why); sb_s(&sb, ","); sb_d(&sb, (i64)(a * 1000)); sb_s(&sb, ","); sb_d(&sb, (i64)(b * 1000));
    sb_s(&sb, ",run "); sb_d(&sb, run); sb_s(&sb, ",shot "); sb_d(&sb, g_w50_cam_shot); if (tx >= 0) { sb_s(&sb, ",tile "); sb_d(&sb, tx); sb_s(&sb, " "); sb_d(&sb, ty); sb_s(&sb, " of 16x9"); } sb_s(&sb, "\n"); L[sb.n < (int)sizeof L ? sb.n : (int)sizeof L - 1] = 0; plat_write(g_w50_rev, L);
}
/* one presented frame (BGRA8 or another 4- / 8-byte format), from the present-shot readback */
/* per ring slot: 16 x 9 tile means of level (0..255), sharpness and UI energy (|final - before the UI| of the frame, -1 unknown) */
enum { W50_TX = 16, W50_TY = 9, W50_NT = 16 * 9, W50_BMAX = 4 };
static float g_w50_tl[64][W50_NT], g_w50_ts[64][W50_NT], g_w50_tu[64][W50_NT];
static float g_w50_uipre[64][W50_NT]; static u32 g_w50_uipre_fl[64], g_w50_uipre_w[64], g_w50_uipre_h[64];
/* the display image just before the frame's first UI draw on it (ngf_c5.c reads it back): tile means of its level */
static void w50_uipre_put(u32 fl, u32 w, u32 h, u32 fmt, u32 bpp, const void *px) {
    u32 k = fl & 63; double acc[W50_NT]; u32 n[W50_NT]; for (u32 t = 0; t < W50_NT; t++) { acc[t] = 0; n[t] = 0; }
    for (u32 y = 0; y < h; y += 4) { const u8 *row = (const u8 *)px + (u64)y * w * bpp; for (u32 x = 0; x < w; x += 4) { const u8 *q = row + (u64)x * bpp; float l;
        if (fmt == UDR_FMT_R16G16B16A16_FLOAT) { u16 c[4]; mem_copy(c, q, 8); l = (float)c5_u8f(c5_half(c[1])); } else l = (float)q[1];
        u32 t = (y * W50_TY / h) * W50_TX + x * W50_TX / w; acc[t] += l; n[t]++; } }
    for (u32 t = 0; t < W50_NT; t++) g_w50_uipre[k][t] = n[t] ? (float)(acc[t] / n[t]) : 0; g_w50_uipre_fl[k] = fl; g_w50_uipre_w[k] = w; g_w50_uipre_h[k] = h;
}
static const char *const W50_RN[12] = {"flash", "dip", "focus", "tile-flash", "tile-dip", "tile-focus", "appear", "vanish", "ui-drop", "ui-pixels", "skip", "cut"};
/* a run of L frames (1..W50_BMAX) that departs from the frames before and after it, which agree: |mean(run) - before/after| > thr, every
   frame of the run on the same side, |before - after| < agree x departure. Returns the departure (signed), 0 if none. */
static float w50_burst(const float *v, u32 L, float thr, float agree) {   /* v[0] before, v[1..L] the run, v[L + 1] after */
    float a = v[0], c = v[L + 1], ref = (a + c) / 2, ac = a > c ? a - c : c - a, mind = 1e30f; int sg = 0;
    for (u32 i = 1; i <= L; i++) { float d = v[i] - ref; int s2 = d > 0 ? 1 : -1; if (!sg) sg = s2; else if (s2 != sg) return 0; float ad = d > 0 ? d : -d; if (ad < mind) mind = ad; }
    if (mind < thr || ac > agree * mind) return 0; return sg > 0 ? mind : -mind;
}
static void w50_ring_put(u32 flip, u32 w, u32 h, u32 fmt, u32 bpp, const void *px) {
    u32 dw = w / 2, dh = h / 2; if (!dw || !dh) return;
    w50_rl();
    if (!g_w50_rbuf) { g_w50_rw = dw; g_w50_rh = dh; g_w50_rbuf = (u8 *)malloc((u64)g_w50_rk * dw * dh * 4); if (!g_w50_rbuf) { g_w50_rk = 0; w50_ru(); return; } }
    if (dw != g_w50_rw || dh != g_w50_rh) { w50_ru(); return; }
    u32 s = g_w50_rn % g_w50_rk; u8 *o = g_w50_rbuf + (u64)s * dw * dh * 4; double sum = 0, shp = 0; u32 ns = 0;
    double tl[W50_NT], tsh[W50_NT]; u32 tn[W50_NT], tsn[W50_NT]; for (u32 t = 0; t < W50_NT; t++) { tl[t] = tsh[t] = 0; tn[t] = tsn[t] = 0; }
    for (u32 y = 0; y < dh; y++) { const u8 *row = (const u8 *)px + (u64)(2 * y) * w * bpp; u8 *d = o + (u64)y * dw * 4;
        for (u32 x = 0; x < dw; x++) { const u8 *q = row + (u64)(2 * x) * bpp; u8 r, g, b;
            if (fmt == UDR_FMT_B8G8R8A8_UNORM || fmt == UDR_FMT_B8G8R8A8_SRGB) { b = q[0]; g = q[1]; r = q[2]; }
            else if (fmt == UDR_FMT_A2B10G10R10_UNORM) { u32 c; mem_copy(&c, q, 4); r = (u8)((c & 0x3FF) >> 2); g = (u8)(((c >> 10) & 0x3FF) >> 2); b = (u8)(((c >> 20) & 0x3FF) >> 2); }
            else if (fmt == UDR_FMT_R16G16B16A16_FLOAT) { u16 c[4]; mem_copy(c, q, 8); r = c5_u8f(c5_half(c[0])); g = c5_u8f(c5_half(c[1])); b = c5_u8f(c5_half(c[2])); }
            else { r = q[0]; g = q[1]; b = q[2]; }
            d[x * 4] = b; d[x * 4 + 1] = g; d[x * 4 + 2] = r; d[x * 4 + 3] = 255; sum += (double)r + g + b; } }
    for (u32 y = 0; y + 2 < dh; y += 2) { const u8 *a = o + (u64)y * dw * 4, *c = a + (u64)dw * 4; u32 ty = y * W50_TY / dh;
        for (u32 x = 0; x + 2 < dw; x += 2) { int l0 = a[x * 4 + 1], l1 = a[x * 4 + 5], l2 = c[x * 4 + 1]; u32 t = ty * W50_TX + x * W50_TX / dw; double e = (double)((l0 > l1 ? l0 - l1 : l1 - l0) + (l0 > l2 ? l0 - l2 : l2 - l0));
            tl[t] += l0; tn[t]++; tsh[t] += e; tsn[t]++; if (y >= dh * 2 / 3) { shp += e; ns++; } } }
    u32 uk = flip & 63; int uiok = g_w50_uipre_fl[uk] == flip && g_w50_uipre_w[uk];
    for (u32 t = 0; t < W50_NT; t++) { g_w50_tl[s][t] = tn[t] ? (float)(tl[t] / tn[t]) : 0; g_w50_ts[s][t] = tsn[t] ? (float)(tsh[t] / tsn[t]) : 0;
        g_w50_tu[s][t] = uiok ? (g_w50_tl[s][t] > g_w50_uipre[uk][t] ? g_w50_tl[s][t] - g_w50_uipre[uk][t] : g_w50_uipre[uk][t] - g_w50_tl[s][t]) : -1; }
    g_w50_rfl[s] = flip; g_w50_rlum[s] = (float)(sum / ((double)dw * dh * 3 * 255)); g_w50_rshp[s] = ns ? (float)(shp / ns / 255.0) : 0; g_w50_rn++;
    if (flip <= g_w50_rflush_to) w50_ring_write(s, "after");
    /* the detectors (n187). Each looks for a RUN of 1..4 frames that departs from the frame before and the frame after it while those two
       agree - a one- or few-frame event; camera cuts, fades and steady motion do not count. The run ends at the frame before this one.
         flash / dip / focus          whole-frame level / lower-third sharpness
         tile-flash / tile-dip        level of one tile of 16 x 9 (local flicker: a lamp, Beth's beanie, a window)
         tile-focus                   sharpness of one tile (regional depth-of-field / focus flicker)
         appear / vanish              (single frame) many pixels much brighter / darker than in both neighbours, small area: streaks,
                                      sparks, stray or missing geometry / textures
         ui-pixels                    UI energy of a tile (|presented - the display just before the first UI draw|) drops for the run:
                                      the UI's pixels are gone even when its draws ran (invisible result)
         ui-drop / skip               renderer signals: far fewer UI draws; skipped draws
       Every hit: shot_events.csv (reason, run length, tile, size), the frames around it; per reason at most 40 events per run. */
    const char *rs = 0; float lv = 0, sv = 0; i32 tx = -1, ty = -1; u32 trig = 0, rl = 0;
    for (u32 L = 1; L <= W50_BMAX && !rs && g_w50_rn >= L + 2 && g_w50_rk >= L + 2; L++) {
        u32 sl[W50_BMAX + 2]; for (u32 i = 0; i < L + 2; i++) sl[i] = (g_w50_rn - (L + 2) + i) % g_w50_rk;   /* sl[0] before .. sl[L + 1] = this frame (after) */
        u32 ok = 1; for (u32 i = 1; i < L + 2; i++) if (g_w50_rfl[sl[i]] != g_w50_rfl[sl[i - 1]] + 1) ok = 0; if (!ok) continue;
        float v[W50_BMAX + 2];
        for (u32 i = 0; i < L + 2; i++) v[i] = g_w50_rlum[sl[i]];
        float dl = w50_burst(v, L, 0.012f, 0.35f), ref = (v[0] + v[L + 1]) / 2; if (dl && (dl > 0 ? dl : -dl) > 0.10f * (ref > 0.02f ? ref : 0.02f)) { rs = W50_RN[dl > 0 ? 0 : 1]; lv = v[1]; sv = ref; }
        if (!rs) { for (u32 i = 0; i < L + 2; i++) v[i] = g_w50_rshp[sl[i]]; ref = (v[0] + v[L + 1]) / 2; float ds = w50_burst(v, L, 0.3f * (ref > 0.004f ? ref : 0.004f), 0.3f); if (ds) { rs = W50_RN[2]; lv = v[1]; sv = ref; } }
        float best = 0;
        if (!rs) for (u32 t = 0; t < W50_NT; t++) {
            for (u32 i = 0; i < L + 2; i++) v[i] = g_w50_tl[sl[i]][t]; ref = (v[0] + v[L + 1]) / 2;
            float d = w50_burst(v, L, 0.25f * (ref > 16 ? ref : 16) + 2, 0.3f); float ad = d > 0 ? d : -d;
            if (d && ad > 6 && ad > best) { best = ad; rs = W50_RN[d > 0 ? 3 : 4]; tx = (i32)(t % W50_TX); ty = (i32)(t / W50_TX); lv = v[1] / 255; sv = ref / 255; } }
        if (!rs) for (u32 t = 0; t < W50_NT; t++) {
            for (u32 i = 0; i < L + 2; i++) v[i] = g_w50_ts[sl[i]][t]; ref = (v[0] + v[L + 1]) / 2;
            float d = w50_burst(v, L, 0.35f * (ref > 2 ? ref : 2), 0.3f); float ad = d > 0 ? d : -d;
            if (d && ad > best) { best = ad; rs = W50_RN[5]; tx = (i32)(t % W50_TX); ty = (i32)(t / W50_TX); lv = v[1] / 255; sv = ref / 255; } }
        if (!rs) for (u32 t = 0; t < W50_NT; t++) { int known = 1; for (u32 i = 0; i < L + 2; i++) { v[i] = g_w50_tu[sl[i]][t]; if (v[i] < 0) known = 0; } if (!known) continue; ref = (v[0] + v[L + 1]) / 2;
            if (ref < 8) continue; float d = w50_burst(v, L, 0.6f * ref, 0.3f); if (d < 0 && -d > best) { best = -d; rs = W50_RN[9]; tx = (i32)(t % W50_TX); ty = (i32)(t / W50_TX); lv = v[1] / 255; sv = ref / 255; } }
        if (rs) { trig = g_w50_rfl[sl[1]]; rl = L; } }
    if (!rs && g_w50_rn >= 3) {   /* single-frame pixel residuals + renderer signals */
        u32 s1 = (g_w50_rn - 2) % g_w50_rk, s0 = (g_w50_rn - 3) % g_w50_rk; u32 fb = g_w50_rfl[s1];
        if (g_w50_rfl[s0] + 1 == fb && fb + 1 == flip) {
            const u8 *A = g_w50_rbuf + (u64)s0 * dw * dh * 4, *B = g_w50_rbuf + (u64)s1 * dw * dh * 4, *Cc = o; u32 pos = 0, neg = 0, n = 0;
            for (u32 y = 0; y < dh; y += 2) for (u32 x = 0; x < dw; x += 2) { u64 q = ((u64)y * dw + x) * 4 + 1; int va = A[q], vb = B[q], vc = Cc[q]; int hi = va > vc ? va : vc, lo = va < vc ? va : vc, ac = va > vc ? va - vc : vc - va; n++;
                if (ac < 12) { if (vb > hi + 40) pos++; else if (vb + 40 < lo) neg++; } }
            if (n && pos > n / 2000 + 20 && pos < n / 10) { rs = W50_RN[6]; lv = (float)pos / n; }
            else if (n && neg > n / 2000 + 20 && neg < n / 10) { rs = W50_RN[7]; lv = (float)neg / n; }
            if (!rs) { u32 ka = (fb - 1) & 63, kb = fb & 63, kc = (fb + 1) & 63;
                if (g_w50_fs_fl[ka] == fb - 1 && g_w50_fs_fl[kb] == fb && g_w50_fs_fl[kc] == fb + 1) { u32 ua = g_w50_fs_ui[ka], ub = g_w50_fs_ui[kb], uc = g_w50_fs_ui[kc];
                    if (ua >= 4 && uc >= 4 && ub * 2 < (ua < uc ? ua : uc) && (ua > uc ? ua - uc : uc - ua) * 4 <= (ua > uc ? ua : uc)) { rs = W50_RN[8]; lv = (float)ub; sv = (float)(ua + uc) / 2; }
                    else if (g_w50_fs_sk[kb] > 0) { rs = W50_RN[10]; lv = (float)g_w50_fs_sk[kb]; } } }
            if (rs) { trig = fb; rl = 1; } } }
    if (rs) { u32 ri = 0; for (u32 k = 0; k < 12; k++) if (W50_RN[k] == rs) { ri = k; break; } if (g_w50_rper[ri] < 40) g_w50_rper[ri]++; else rs = 0; }
    if (g_w50_rn >= 2) w50_stats_row(g_w50_rfl[(g_w50_rn - 2) % g_w50_rk], g_w50_rlum[(g_w50_rn - 2) % g_w50_rk], g_w50_rshp[(g_w50_rn - 2) % g_w50_rk], 0);
    w50_ru();
    if (rs) { w50_ring_trigger(trig, rs); w50_rl(); w50_ring_event2(trig, rs, lv, sv, tx, ty, rl); w50_ru(); }
}
/* ---- 4. CAMCB (--cam-cb [DEG], dev, OFF): the RENDER camera, from the game's own TAA reprojection draw (PS 0x24f32af00; its constant
   buffer holds the view-projection matrices at byte offsets 112 / 176 / 240, w22_upscale NOTES). At its submission (once per C5 flip)
   the current matrix gives the camera's forward direction (the w row) and position (where clip x = y = w = 0). A cut: the forward
   direction turns by more than DEG degrees (default 20) or the position jumps more than --cam-track MM (default 500 mm) in one frame.
   Works in cutscenes (the effector probe of --cam-track only runs in gameplay). Rows go to captures/camtrack.csv with source 'cb'. */
static u32 g_w50_ccb_fl = ~0u, g_w50_ccb_have, g_w50_ccb_n; static float g_w50_ccb_f[3], g_w50_ccb_p[3];
static void *g_w50_ccbf;
static int w50_solve3(const float A[3][3], const float b[3], float x[3]) {
    float d = A[0][0] * (A[1][1] * A[2][2] - A[1][2] * A[2][1]) - A[0][1] * (A[1][0] * A[2][2] - A[1][2] * A[2][0]) + A[0][2] * (A[1][0] * A[2][1] - A[1][1] * A[2][0]);
    if (d > -1e-12f && d < 1e-12f) return 0;
    for (int c = 0; c < 3; c++) { float M[3][3]; for (int r = 0; r < 3; r++) for (int k = 0; k < 3; k++) M[r][k] = k == c ? b[r] : A[r][k];
        x[c] = (M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0]) + M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0])) / d; }
    return 1;
}
static float w50_sqrt(float q) { if (q <= 0) return 0; float r = q > 1 ? q : 1; for (int k = 0; k < 30; k++) r = 0.5f * (r + q / r); return r; }
static void w50_camcb_x(const NgfX *X) {
    if ((u32)g_c5_fl == g_w50_ccb_fl) return;
    u32 cand[64][4]; u32 nc = 0;   /* V#s: in the user data, and (n188) in tables the user data points to (src 2: the reprojection constants are there) */
    #define W50_VSH(v_) (((v_)[3] & 7u) == 4u && (((v_)[1] >> 16) & 0x3FFFu) <= 256u && (v_)[2] && (v_)[2] < (1u << 24) && ((v_)[1] & 0xFFFu) && ((v_)[1] & 0xFFFu) < 0x80u)   /* n191: a buffer V# (dst_sel_x = X, sane stride / records / base) - not only 0x...fac */
    for (u32 k = 0; k + 3 < 32 && nc < 64; k++) if (W50_VSH(&X->push[k])) { for (u32 j = 0; j < 4; j++) cand[nc][j] = X->push[k + j]; nc++; }
    for (u32 k = 0; k + 1 < 32 && nc < 64; k++) { u64 pt = (u64)X->push[k] | ((u64)X->push[k + 1] << 32); if (pt < 0x100000000ull || pt > 0x7FFFFFFFFFull || (pt & 3) || !mem_ok(pt, 64)) continue;
        const u32 *t = (const u32 *)pt; for (u32 j = 0; j + 3 < 16 && nc < 64; j++) if (W50_VSH(&t[j])) { for (u32 q = 0; q < 4; q++) cand[nc][q] = t[j + q]; nc++; } }
    { static u32 s_dump; if (s_dump < 3) { s_dump++; char t[20];   /* n190: layout dump of the first three reprojection draws (dev) */
        say("  w50 CAMCB layout: push"); for (u32 k = 0; k < 32; k++) { nsh_hex16(t, X->push[k]); say(" "); say(t + 8); } say("\n");
        for (u32 ci = 0; ci < nc; ci++) { const u32 *v = cand[ci]; u64 base = (u64)v[0] | ((u64)(v[1] & 0xFFFu) << 32); u32 stride = (v[1] >> 16) & 0x3FFF; u64 size = stride ? (u64)stride * v[2] : v[2];
            say("    V# base 0x"); nsh_hex16(t, base); say(t + 4); say(" bytes "); say_dec((i64)size);
            if (base && size >= 64 && mem_ok(base, size > 320 ? 320 : size)) { const float *fv = (const float *)base; u32 nf = (u32)((size > 320 ? 320 : size) / 4); say(" floats x1000:"); for (u32 q = 0; q < nf; q++) { say(" "); say_dec((i64)(fv[q] * 1000)); } }
            say("\n"); } } }
    for (u32 ci = 0; ci < nc; ci++) { const u32 *v = cand[ci];
        u64 base = (u64)v[0] | ((u64)(v[1] & 0xFFFu) << 32); u32 stride = (v[1] >> 16) & 0x3FFF; u64 size = stride ? (u64)stride * v[2] : v[2];
        if (size < 304 || !base || !mem_ok(base, 304)) continue;
        float m[16]; mem_copy(m, (const void *)(base + 112), 64);
        int ok = 1; for (int i = 0; i < 16; i++) if (!(m[i] == m[i]) || m[i] > 1e7f || m[i] < -1e7f) ok = 0; if (!ok) continue;
        /* row-major or column-major: take the layout whose w row is a direction (its xyz length > 0) with rows 0, 1, 3 solvable */
        float R[4][4]; for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) R[r][c] = m[r * 4 + c];
        float best[3] = {0, 0, 0}, pos[3] = {0, 0, 0}; int got = 0;
        for (int t = 0; t < 2 && !got; t++) { float Q[4][4]; for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) Q[r][c] = t ? R[c][r] : R[r][c];
            float A[3][3] = {{Q[0][0], Q[0][1], Q[0][2]}, {Q[1][0], Q[1][1], Q[1][2]}, {Q[3][0], Q[3][1], Q[3][2]}}, b[3] = {-Q[0][3], -Q[1][3], -Q[3][3]};
            float L = w50_sqrt(Q[3][0] * Q[3][0] + Q[3][1] * Q[3][1] + Q[3][2] * Q[3][2]);
            if (L > 1e-6f && w50_solve3(A, b, pos)) { for (int c = 0; c < 3; c++) best[c] = Q[3][c] / L; got = 1; } }
        if (!got) continue;
        g_w50_ccb_fl = (u32)g_c5_fl; g_w50_ccb_n++;
        float dp = 0, ang = 0; if (g_w50_ccb_have) { float dx = pos[0] - g_w50_ccb_p[0], dy = pos[1] - g_w50_ccb_p[1], dz = pos[2] - g_w50_ccb_p[2]; dp = w50_sqrt(dx * dx + dy * dy + dz * dz);
            float dot = best[0] * g_w50_ccb_f[0] + best[1] * g_w50_ccb_f[1] + best[2] * g_w50_ccb_f[2]; if (dot > 1) dot = 1; if (dot < -1) dot = -1; ang = w50_sqrt(2.0f * (1.0f - dot)) * 57.2958f; }   /* chord angle, close to degrees below ~60 */
        int cut = g_w50_ccb_have && (ang > (float)g_w50_camcb || dp * 1000.0f > (float)(g_w50_cam_mm ? g_w50_cam_mm : 500));
        g_w50_ccb_have = 1; for (int c = 0; c < 3; c++) { g_w50_ccb_p[c] = pos[c]; g_w50_ccb_f[c] = best[c]; }
        if (cut) { g_w50_cam_shot++; say("  w50 CAMCB: cut -> shot "); say_dec(g_w50_cam_shot); say(" at C5 flip "); say_dec((i64)g_c5_fl); say(" (turn "); say_dec((i64)ang); say(" deg, jump "); say_dec((i64)(dp * 1000)); say(" mm)\n"); w50_shot_cut(g_w50_cam_shot, (u32)g_plat_frame); }
        if (!g_w50_ccbf) { char p[300]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/camtrack_cb.csv"); g_w50_ccbf = plat_open_write(p); if (g_w50_ccbf) plat_write(g_w50_ccbf, "flip,c5flip,shot,x_mm,y_mm,z_mm,jump_mm,cut,fx_x1000,fy_x1000,fz_x1000,turn_deg\n"); }
        if (g_w50_ccbf) { char L[240]; Sb sb = {L, 0, sizeof L}; sb_d(&sb, (i64)g_plat_frame); sb_s(&sb, ","); sb_d(&sb, (i64)g_c5_fl); sb_s(&sb, ","); sb_d(&sb, g_w50_cam_shot);
            for (int c = 0; c < 3; c++) { sb_s(&sb, ","); sb_d(&sb, (i64)(pos[c] * 1000)); } sb_s(&sb, ","); sb_d(&sb, (i64)(dp * 1000)); sb_s(&sb, cut ? ",1" : ",0");
            for (int c = 0; c < 3; c++) { sb_s(&sb, ","); sb_d(&sb, (i64)(best[c] * 1000)); } sb_s(&sb, ","); sb_d(&sb, (i64)ang); sb_s(&sb, "\n"); L[sb.n < (int)sizeof L ? sb.n : (int)sizeof L - 1] = 0; plat_write(g_w50_ccbf, L); }
        return; }
}
static void w50_shot_report(void) {
    if (g_w50_xc2_b) { say("  w50 XC2 (--ngf-diag-xc2, dev; SCREENING ONLY - sampled grid means): records NGF "); say_dec((i64)g_xc2_nrec[0]); say(" (unsupported "); say_dec((i64)g_xc2_nuns[0]); say("), read-backs NOT made because the metadata slot was still in flight "); say_dec((i64)g_w50_xc2_busy); say("\n"); }   /* w1 F4 (needs patch_W1F4_xc2_inflight.diff) */
    if (g_w50_camf || g_w50_sw_n || g_w50_rk || g_w50_camcb) { say("  w50 SHOT (dev): render-camera frames (CAMCB) "); say_dec(g_w50_ccb_n); say(", camera cuts "); say_dec((i64)g_w50_cam_shot); say(", ring frames seen "); say_dec((i64)g_w50_rn); say(", triggers "); say_dec((i64)g_w50_rtrig); say(", ring frames written "); say_dec((i64)g_w50_rwritten); say("\n"); }
}
