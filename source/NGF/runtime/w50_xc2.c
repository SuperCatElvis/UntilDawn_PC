/* w50 XC2 (development only; never enabled in a player build): first-divergence capture shared by NGF's own pass readbacks
   (--ngf-diag-xc2) and by the E6 development reference (--e6-xc2). Each side writes one binary record per render-pass target
   (every colour target and the depth target) to captures/xc2_<side>.bin: per-channel R, G, B, A means on a G x G grid
   (G = 8, 16, 32 or 64), the target's game address, the pass's last pixel shader, the format, and - inside a detail window - a
   point-sampled RGBA image of the whole target for pixel-level heatmaps. Formats this decoder cannot read are written as a
   record with the UNSUPPORTED flag (never silently skipped). Comparison, alignment, heatmaps, temporal checks and summaries are
   done offline by bench\agents\w50_orig\tools\xc2.py. This file reads nothing of the game and changes nothing it renders:
   the decoder and the writer only. No PM4, no E6 symbol (E6 calls in with its own pixels). Format codes = UdrFormat. */
enum { XC2_U8 = 0 };
enum { XF_R8 = 1, XF_RG8 = 2, XF_RGBA8 = 3, XF_RGBA8S = 4, XF_BGRA8 = 5, XF_BGRA8S = 6, XF_R16F = 7, XF_RG16F = 8, XF_RGBA16F = 9,
       XF_R16 = 10, XF_RG16 = 11, XF_RGBA16 = 12, XF_R32F = 13, XF_RG32F = 14, XF_RGBA32F = 15, XF_R32U = 16, XF_RG32U = 17, XF_RGBA32U = 18,
       XF_R11G11B10F = 19, XF_A2B10G10R10 = 20, XF_R5G6B5 = 21, XF_D16 = 22, XF_D32F = 23, XF_D32FS8 = 24 };
typedef struct { u32 magic; u16 side, slot; u32 flip, pass, draws, w, h, fmt, grid, flags, nonfin; u64 ga, lastps, img; u32 detw, deth; } Xc2Hdr;   /* 80 bytes */
enum { XC2_UNSUP = 1, XC2_DETAIL = 2, XC2_DEPTH = 4 };
static volatile u32 g_w50_cam_shot; static void (*g_w50_cam_cb)(u32 shot, u32 flip); static u32 g_w50_cam_mm;   /* w50 SHOT CAMTRACK (dev, OFF; w50_shot.c / e3_loader.c cam_probe) */
static u32 g_xc2_grid = 16, g_xc2_det_a, g_xc2_det_b, g_xc2_detw = 256; static void *g_xc2_fh[2]; static u64 g_xc2_nrec[2], g_xc2_nuns[2];
static float xc2_h(u32 h, u32 *nf) { u32 e = (h >> 10) & 31, m = h & 1023; float v; if (e == 31) { (*nf)++; return 0; }
    if (!e) v = (float)m * (1.0f / 16777216.0f); else { union { u32 u; float f; } c; c.u = ((e + 112) << 23) | (m << 13); v = c.f; } return (h & 0x8000) ? -v : v; }
static float xc2_f11(u32 x, u32 mb, u32 *nf) { u32 e = (x >> mb) & 31, m = x & ((1u << mb) - 1); if (e == 31) { (*nf)++; return 0; } union { u32 u; float f; } v;
    if (!e) return (float)m / (float)(1u << mb) * (1.0f / 16384.0f); v.u = ((e + 112) << 23) | (m << (23 - mb)); return v.f; }
static float xc2_f32(u32 u, u32 *nf) { if (((u >> 23) & 255) == 255) { (*nf)++; return 0; } union { u32 u; float f; } c; c.u = u; return c.f; }
static u32 xc2_bpp(u32 f) {
    switch (f) { case XF_R8: return 1; case XF_RG8: case XF_R16F: case XF_R16: case XF_D16: case XF_R5G6B5: return 2;
    case XF_RGBA8: case XF_RGBA8S: case XF_BGRA8: case XF_BGRA8S: case XF_RG16F: case XF_RG16: case XF_R32F: case XF_R32U: case XF_R11G11B10F: case XF_A2B10G10R10: case XF_D32F: return 4;
    case XF_RGBA16F: case XF_RGBA16: case XF_RG32F: case XF_RG32U: case XF_D32FS8: return 8; case XF_RGBA32F: case XF_RGBA32U: return 16; default: return 0; } }
/* one texel -> RGBA floats (missing channels: G = B = 0, A = 1; depth in R). 0 = unsupported format */
static int xc2_px(u32 f, const u8 *s, float o[4], u32 *nf) {
    const u16 *h = (const u16 *)s; const u32 *w = (const u32 *)s; o[0] = o[1] = o[2] = 0; o[3] = 1;
    switch (f) {
    case XF_R8: o[0] = s[0] / 255.0f; return 1;
    case XF_RG8: o[0] = s[0] / 255.0f; o[1] = s[1] / 255.0f; return 1;
    case XF_RGBA8: case XF_RGBA8S: o[0] = s[0] / 255.0f; o[1] = s[1] / 255.0f; o[2] = s[2] / 255.0f; o[3] = s[3] / 255.0f; return 1;
    case XF_BGRA8: case XF_BGRA8S: o[0] = s[2] / 255.0f; o[1] = s[1] / 255.0f; o[2] = s[0] / 255.0f; o[3] = s[3] / 255.0f; return 1;
    case XF_R16F: o[0] = xc2_h(h[0], nf); return 1;
    case XF_RG16F: o[0] = xc2_h(h[0], nf); o[1] = xc2_h(h[1], nf); return 1;
    case XF_RGBA16F: for (u32 c = 0; c < 4; c++) o[c] = xc2_h(h[c], nf); return 1;
    case XF_R16: case XF_D16: o[0] = h[0] / 65535.0f; return 1;
    case XF_RG16: o[0] = h[0] / 65535.0f; o[1] = h[1] / 65535.0f; return 1;
    case XF_RGBA16: for (u32 c = 0; c < 4; c++) o[c] = h[c] / 65535.0f; return 1;
    case XF_R32F: case XF_D32F: case XF_D32FS8: o[0] = xc2_f32(w[0], nf); return 1;
    case XF_RG32F: o[0] = xc2_f32(w[0], nf); o[1] = xc2_f32(w[1], nf); return 1;
    case XF_RGBA32F: for (u32 c = 0; c < 4; c++) o[c] = xc2_f32(w[c], nf); return 1;
    case XF_R32U: o[0] = (float)w[0]; return 1;
    case XF_RG32U: o[0] = (float)w[0]; o[1] = (float)w[1]; return 1;
    case XF_RGBA32U: for (u32 c = 0; c < 4; c++) o[c] = (float)w[c]; return 1;
    case XF_R11G11B10F: o[0] = xc2_f11(w[0] & 0x7FF, 6, nf); o[1] = xc2_f11((w[0] >> 11) & 0x7FF, 6, nf); o[2] = xc2_f11(w[0] >> 22, 5, nf); return 1;
    case XF_A2B10G10R10: o[0] = (w[0] & 1023) / 1023.0f; o[1] = ((w[0] >> 10) & 1023) / 1023.0f; o[2] = ((w[0] >> 20) & 1023) / 1023.0f; o[3] = (w[0] >> 30) / 3.0f; return 1;
    case XF_R5G6B5: o[0] = (h[0] & 31) / 31.0f; o[1] = ((h[0] >> 5) & 63) / 63.0f; o[2] = (h[0] >> 11) / 31.0f; return 1;
    default: return 0; } }
static void xc2_open(u32 side) {
    if (g_xc2_fh[side]) return; char p[400]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, side ? "/xc2_e6.bin" : "/xc2_ngf.bin");
    g_xc2_fh[side] = plat_open_write(p); }
/* one pass target: side 0 NGF, 1 E6; slot 0..7 colour target, 8 depth. px: w x h texels of bpp bytes (row pitch w * bpp) */
static void xc2_put(u32 side, u32 flip, u32 pass, u32 draws, u32 slot, u64 ga, u64 lastps, u64 img, u32 w, u32 h, u32 fmt, const void *px, u64 bytes) {
    xc2_open(side); if (!g_xc2_fh[side]) return;
    u32 G = g_xc2_grid; if (G != 8 && G != 16 && G != 32 && G != 64) G = 16;
    Xc2Hdr H; h_memset(&H, 0, sizeof H); H.magic = 0x52324358u; H.side = (u16)side; H.slot = (u16)slot; H.flip = flip; H.pass = pass; H.draws = draws; H.w = w; H.h = h; H.fmt = fmt; H.grid = G;
    H.ga = ga; H.lastps = lastps; H.img = img; if (slot == 8) H.flags |= XC2_DEPTH;
    if (fmt == XF_D32FS8 && (u64)w * h * 4 <= bytes && (u64)w * h * 8 > bytes) fmt = XF_D32F;   /* a depth-aspect readback of D32_S8 (4 bytes a texel) */
    H.fmt = fmt;
    u32 bpp = xc2_bpp(fmt); float t4[4]; u32 nf = 0;
    if (!bpp || !w || !h || (u64)w * h * bpp > bytes || !xc2_px(fmt, (const u8 *)px, t4, &nf)) { H.flags |= XC2_UNSUP; plat_write_bin(g_xc2_fh[side], &H, sizeof H); g_xc2_nuns[side]++; g_xc2_nrec[side]++; return; }
    nf = 0;
    u32 sx = w / 480 ? w / 480 : 1, sy = h / 270 ? h / 270 : 1; if (sx > sy) sy = sx; else sx = sy;
    u32 nc = G * G; double *acc = (double *)malloc(sizeof(double) * nc * 4); u32 *cnt = (u32 *)malloc(sizeof(u32) * nc);
    if (!acc || !cnt) { free(acc); free(cnt); return; }
    for (u32 i = 0; i < nc * 4; i++) acc[i] = 0; for (u32 i = 0; i < nc; i++) cnt[i] = 0;
    for (u32 y = sy / 2; y < h; y += sy) { u32 gy = (u32)((u64)y * G / h); for (u32 x = sx / 2; x < w; x += sx) { float o[4]; xc2_px(fmt, (const u8 *)px + ((u64)y * w + x) * bpp, o, &nf);
            u32 gi = gy * G + (u32)((u64)x * G / w); for (u32 c = 0; c < 4; c++) { float v = o[c]; if (v > 64.0f) v = 64.0f; if (v < -64.0f) v = -64.0f; acc[gi * 4 + c] += v; } cnt[gi]++; } }
    float *gm = (float *)malloc(sizeof(float) * nc * 4); if (!gm) { free(acc); free(cnt); return; }
    for (u32 i = 0; i < nc; i++) for (u32 c = 0; c < 4; c++) gm[i * 4 + c] = cnt[i] ? (float)(acc[i * 4 + c] / cnt[i]) : -1.0f;
    H.nonfin = nf;
    u32 dw = 0, dh = 0; float *det = 0;
    if (g_xc2_det_b && flip >= g_xc2_det_a && flip < g_xc2_det_b) { dw = g_xc2_detw ? g_xc2_detw : 256; if (dw > w) dw = w; dh = (u32)((u64)h * dw / w); if (!dh) dh = 1;
        det = (float *)malloc(sizeof(float) * 4 * dw * dh);
        if (det) { for (u32 y = 0; y < dh; y++) for (u32 x = 0; x < dw; x++) { u32 X = (u32)(((u64)x * 2 + 1) * w / (2ull * dw)), Y = (u32)(((u64)y * 2 + 1) * h / (2ull * dh)); u32 dn = 0;
                    xc2_px(fmt, (const u8 *)px + ((u64)Y * w + X) * bpp, det + 4ull * (y * dw + x), &dn); }
            H.flags |= XC2_DETAIL; H.detw = dw; H.deth = dh; } }
    plat_write_bin(g_xc2_fh[side], &H, sizeof H); plat_write_bin(g_xc2_fh[side], gm, sizeof(float) * nc * 4);
    if (det) plat_write_bin(g_xc2_fh[side], det, sizeof(float) * 4 * dw * dh);
    g_xc2_nrec[side]++; free(det); free(gm); free(acc); free(cnt); }
static void xc2_close(void) { for (u32 s = 0; s < 2; s++) if (g_xc2_fh[s]) { plat_close(g_xc2_fh[s]); g_xc2_fh[s] = 0; } }
/* "A:B[:G[:mask]]" and "A:B[:W]" option parsing (decimal) */
static u32 xc2_num(const char **a) { u32 x = 0; while (**a >= '0' && **a <= '9') x = x * 10 + (u32)(*(*a)++ - '0'); if (**a == ':') (*a)++; return x; }
