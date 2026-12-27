/* ngf_prepui.c (n652) - the shader preparation screen, native. Included by ngf_shader.c. Design and font reader reused from the earlier
   preparation screen (e6_prep.c, ours); no E6 code is called. The typeface (MelbourneUD) is read from the player's own game files at run
   time; nothing of it is shipped, copied or written except as pixels on the screen. Drawn on the CPU, shown with GDI. No input is read:
   there is no way to skip. */
typedef struct { u32 sz; i32 w, h; u16 planes, bits; u32 comp, img, xp, yp, used, imp; } NuiBmi;
static u32 nui_rd16(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8; }
static u32 nui_rd32(const u8 *p) { return nui_rd16(p) | nui_rd16(p + 2) << 16; }
static int nui_memeq(const void *a, const void *b, u64 n) { const u8 *x = (const u8 *)a, *y = (const u8 *)b; for (u64 i = 0; i < n; i++) if (x[i] != y[i]) return 0; return 1; }
static void nui_num(Sb *b, u64 v) { char t[24]; fmt_dec(t, v); sb_s(b, t); }
static const char *const g_nui_font[][8] = {   /* 5 x 7, ours */
    {" ", "00000", "00000", "00000", "00000", "00000", "00000", "00000"},
    {"A", "01110", "10001", "10001", "11111", "10001", "10001", "10001"}, {"B", "11110", "10001", "10001", "11110", "10001", "10001", "11110"},
    {"C", "01110", "10001", "10000", "10000", "10000", "10001", "01110"}, {"D", "11110", "10001", "10001", "10001", "10001", "10001", "11110"},
    {"E", "11111", "10000", "10000", "11110", "10000", "10000", "11111"}, {"F", "11111", "10000", "10000", "11110", "10000", "10000", "10000"},
    {"G", "01110", "10001", "10000", "10111", "10001", "10001", "01111"}, {"H", "10001", "10001", "10001", "11111", "10001", "10001", "10001"},
    {"I", "01110", "00100", "00100", "00100", "00100", "00100", "01110"}, {"J", "00111", "00010", "00010", "00010", "00010", "10010", "01100"},
    {"K", "10001", "10010", "10100", "11000", "10100", "10010", "10001"}, {"L", "10000", "10000", "10000", "10000", "10000", "10000", "11111"},
    {"M", "10001", "11011", "10101", "10101", "10001", "10001", "10001"}, {"N", "10001", "10001", "11001", "10101", "10011", "10001", "10001"},
    {"O", "01110", "10001", "10001", "10001", "10001", "10001", "01110"}, {"P", "11110", "10001", "10001", "11110", "10000", "10000", "10000"},
    {"Q", "01110", "10001", "10001", "10001", "10101", "10010", "01101"}, {"R", "11110", "10001", "10001", "11110", "10100", "10010", "10001"},
    {"S", "01111", "10000", "10000", "01110", "00001", "00001", "11110"}, {"T", "11111", "00100", "00100", "00100", "00100", "00100", "00100"},
    {"U", "10001", "10001", "10001", "10001", "10001", "10001", "01110"}, {"V", "10001", "10001", "10001", "10001", "10001", "01010", "00100"},
    {"W", "10001", "10001", "10001", "10101", "10101", "10101", "01010"}, {"X", "10001", "10001", "01010", "00100", "01010", "10001", "10001"},
    {"Y", "10001", "10001", "01010", "00100", "00100", "00100", "00100"}, {"Z", "11111", "00001", "00010", "00100", "01000", "10000", "11111"},
    {"0", "01110", "10001", "10011", "10101", "11001", "10001", "01110"}, {"1", "00100", "01100", "00100", "00100", "00100", "00100", "01110"},
    {"2", "01110", "10001", "00001", "00010", "00100", "01000", "11111"}, {"3", "11111", "00010", "00100", "00010", "00001", "10001", "01110"},
    {"4", "00010", "00110", "01010", "10010", "11111", "00010", "00010"}, {"5", "11111", "10000", "11110", "00001", "00001", "10001", "01110"},
    {"6", "00110", "01000", "10000", "11110", "10001", "10001", "01110"}, {"7", "11111", "00001", "00010", "00100", "01000", "01000", "01000"},
    {"8", "01110", "10001", "10001", "01110", "10001", "10001", "01110"}, {"9", "01110", "10001", "10001", "01111", "00001", "00010", "01100"},
    {".", "00000", "00000", "00000", "00000", "00000", "01100", "01100"}, {",", "00000", "00000", "00000", "00000", "01100", "00100", "01000"},
    {":", "00000", "01100", "01100", "00000", "01100", "01100", "00000"}, {"%", "11000", "11001", "00010", "00100", "01000", "10011", "00011"},
    {"/", "00000", "00001", "00010", "00100", "01000", "10000", "00000"}, {"(", "00010", "00100", "01000", "01000", "01000", "00100", "00010"},
    {")", "01000", "00100", "00010", "00010", "00010", "00100", "01000"}, {"-", "00000", "00000", "00000", "11111", "00000", "00000", "00000"},
    {"'", "00100", "00100", "01000", "00000", "00000", "00000", "00000"}, {"!", "00100", "00100", "00100", "00100", "00100", "00000", "00100"},
    {"?", "01110", "10001", "00001", "00010", "00100", "00000", "00100"}};
typedef struct { u8 *px; u32 w, h; } NuiCanvas;
#define NUI_FONT_LUMP "localcachepink/lumps/assets_description.application_concreteasset.core"
typedef struct { u8 *tag; u32 len; u32 ng, ot; const u8 *wide_codes; u16 *code; short *adv; u32 *so, *se; i32 asc, desc; int ok; } NuiFont;
static NuiFont g_nuif;
/* t: the tag (long header: u16 code/length 0x12FF, u32 length) */
static int nui_font_parse(NuiFont *F, u8 *t, u32 n) {
    if (n < 6 + 20 || (nui_rd16(t) >> 6) != 75 || (nui_rd16(t) & 63) != 63) return 0;
    u32 tl = nui_rd32(t + 2); if (6 + tl > n) return 0;
    const u8 *b = t + 6; u32 flags = b[2], nl = b[4];
    if (!(flags & 0x80) || !(flags & 0x04) || 5 + nl + 2 > tl) return 0;   /* (layout and 16-bit codes: as the game's) */
    u32 ng = nui_rd16(b + 5 + nl), ot = 5 + nl + 2, wide = flags & 8, ow = wide ? 4 : 2;
    if (!ng || ng > 4096 || ot + (ng + 1) * ow > tl) return 0;
    #define OFS(k) (wide ? nui_rd32(b + ot + (k) * 4) : nui_rd16(b + ot + (k) * 2))
    u32 co = OFS(ng);
    if (ot + co + 2 * ng + 6 + 2 * ng > tl) return 0;
    F->code = (u16 *)calloc(ng, 2); F->adv = (short *)calloc(ng, 2); F->so = (u32 *)calloc(ng, 4); F->se = (u32 *)calloc(ng, 4);
    if (!F->code || !F->adv || !F->so || !F->se) return 0;
    for (u32 k = 0; k < ng; k++) { u32 a = OFS(k), e = k + 1 < ng ? OFS(k + 1) : co; if (a > e || ot + e > tl) return 0; F->so[k] = 6 + ot + a; F->se[k] = 6 + ot + e; }
    #undef OFS
    const u8 *ct = b + ot + co; for (u32 k = 0; k < ng; k++) F->code[k] = (u16)nui_rd16(ct + 2 * k);
    const u8 *ly = ct + 2 * ng; F->asc = (short)nui_rd16(ly); F->desc = (short)nui_rd16(ly + 2);
    for (u32 k = 0; k < ng; k++) F->adv[k] = (short)nui_rd16(ly + 6 + 2 * k);
    F->tag = t; F->len = n; F->ng = ng; F->ok = F->asc > 0;
    return F->ok;
}
static int nui_glyph(const NuiFont *F, u32 ch) { for (u32 k = 0; k < F->ng; k++) if (F->code[k] == ch) return (int)k; return -1; }
/* the outline of glyph g as line segments (curves in 8 steps), in font units; returns the count */
typedef struct { float x0, y0, x1, y1; } NuiSeg;
static u32 nui_bits(const u8 *p, u64 end, u64 *bp, u32 n) { u32 v = 0; for (u32 i = 0; i < n; i++) { u64 by = *bp >> 3; if (p + by >= p + end) return v; v = v << 1 | ((p[by] >> (7 - (*bp & 7))) & 1); (*bp)++; } return v; }
static i32 nui_sbits(const u8 *p, u64 end, u64 *bp, u32 n) { if (!n) return 0; u32 v = nui_bits(p, end, bp, n); if (v & (1u << (n - 1))) v |= ~0u << n; return (i32)v; }
static u32 nui_outline(const NuiFont *F, int g, NuiSeg *sg, u32 cap) {
    const u8 *p = F->tag + F->so[g]; u64 end = F->se[g] - F->so[g], bp = 0; u32 n = 0;
    if (!end) return 0;
    u32 nfb = nui_bits(p, end, &bp, 4), nlb = nui_bits(p, end, &bp, 4);
    float x = 0, y = 0, sx = 0, sy = 0; int open = 0;
    while ((bp >> 3) < end) {
        if (!nui_bits(p, end, &bp, 1)) {   /* style change / end */
            u32 fl = nui_bits(p, end, &bp, 5); if (!fl) break;
            if (fl & 1) { u32 mb = nui_bits(p, end, &bp, 5); i32 dx = nui_sbits(p, end, &bp, mb), dy = nui_sbits(p, end, &bp, mb);
                if (open && (x != sx || y != sy) && n < cap) { sg[n].x0 = x; sg[n].y0 = y; sg[n].x1 = sx; sg[n].y1 = sy; n++; }   /* (close the contour) */
                x = sx = (float)dx; y = sy = (float)dy; open = 1; }
            if (fl & 2) nui_bits(p, end, &bp, nfb);
            if (fl & 4) nui_bits(p, end, &bp, nfb);
            if (fl & 8) nui_bits(p, end, &bp, nlb);
            if (fl & 16) break;   /* (new styles: not in glyphs) */
        } else if (nui_bits(p, end, &bp, 1)) {   /* straight edge */
            u32 nb = nui_bits(p, end, &bp, 4) + 2; i32 dx = 0, dy = 0;
            if (nui_bits(p, end, &bp, 1)) { dx = nui_sbits(p, end, &bp, nb); dy = nui_sbits(p, end, &bp, nb); }
            else if (nui_bits(p, end, &bp, 1)) dy = nui_sbits(p, end, &bp, nb); else dx = nui_sbits(p, end, &bp, nb);
            if (n < cap) { sg[n].x0 = x; sg[n].y0 = y; sg[n].x1 = x + dx; sg[n].y1 = y + dy; n++; }
            x += dx; y += dy;
        } else {   /* curved edge (quadratic) */
            u32 nb = nui_bits(p, end, &bp, 4) + 2;
            float cx = x + nui_sbits(p, end, &bp, nb), cy = y + nui_sbits(p, end, &bp, nb); float ax = cx + nui_sbits(p, end, &bp, nb), ay = cy + nui_sbits(p, end, &bp, nb);
            float px = x, py = y;
            for (int k = 1; k <= 8 && n < cap; k++) { float t = k / 8.0f, u = 1 - t, qx = u * u * x + 2 * u * t * cx + t * t * ax, qy = u * u * y + 2 * u * t * cy + t * t * ay;
                sg[n].x0 = px; sg[n].y0 = py; sg[n].x1 = qx; sg[n].y1 = qy; n++; px = qx; py = qy; }
            x = ax; y = ay;
        }
    }
    if (open && (x != sx || y != sy) && n < cap) { sg[n].x0 = x; sg[n].y0 = y; sg[n].x1 = sx; sg[n].y1 = sy; n++; }
    return n;
}
/* draw a glyph with its origin (baseline) at pixel (ox, oy), em size em px: coverage from 4 x 4 samples, even-odd fill */
static void nui_glyph_draw(NuiCanvas *C, const NuiFont *F, int g, float ox, float oy, float em, u8 cr, u8 cg, u8 cb) {
    static NuiSeg sg[4096]; u32 n = nui_outline(F, g, sg, 4096); if (!n) return;
    float sc = em / 20480.0f, minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
    for (u32 i = 0; i < n; i++) { sg[i].x0 = ox + sg[i].x0 * sc; sg[i].x1 = ox + sg[i].x1 * sc; sg[i].y0 = oy + sg[i].y0 * sc; sg[i].y1 = oy + sg[i].y1 * sc;
        float a = sg[i].x0 < sg[i].x1 ? sg[i].x0 : sg[i].x1, b = sg[i].x0 < sg[i].x1 ? sg[i].x1 : sg[i].x0, c = sg[i].y0 < sg[i].y1 ? sg[i].y0 : sg[i].y1, d = sg[i].y0 < sg[i].y1 ? sg[i].y1 : sg[i].y0;
        if (a < minx) minx = a; if (b > maxx) maxx = b; if (c < miny) miny = c; if (d > maxy) maxy = d; }
    i32 x0 = (i32)minx - 1, x1 = (i32)maxx + 2, y0 = (i32)miny - 1, y1 = (i32)maxy + 2;
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > (i32)C->w) x1 = (i32)C->w; if (y1 > (i32)C->h) y1 = (i32)C->h;
    if (x1 <= x0 || y1 <= y0 || x1 - x0 > 1024) return;
    static u16 cov[1024]; static float xs[512];
    for (i32 py = y0; py < y1; py++) {
        for (i32 i = 0; i < x1 - x0; i++) cov[i] = 0;
        for (int sy = 0; sy < 4; sy++) {
            float yy = py + (sy + 0.5f) / 4; int nx = 0;
            for (u32 i = 0; i < n && nx < 512; i++) { float a = sg[i].y0, b = sg[i].y1; if ((a <= yy && b > yy) || (b <= yy && a > yy)) xs[nx++] = sg[i].x0 + (yy - a) * (sg[i].x1 - sg[i].x0) / (b - a); }
            for (int i = 1; i < nx; i++) { float v = xs[i]; int j = i - 1; while (j >= 0 && xs[j] > v) { xs[j + 1] = xs[j]; j--; } xs[j + 1] = v; }
            for (int i = 0; i + 1 < nx; i += 2) {   /* samples at x + (k + 0.5) / 4 inside [xs[i], xs[i+1]) */
                i32 s0 = (i32)((xs[i] - x0) * 4 - 0.5f + 0.9999f), s1 = (i32)((xs[i + 1] - x0) * 4 - 0.5f + 0.9999f);
                if (s0 < 0) s0 = 0; if (s1 > (x1 - x0) * 4) s1 = (x1 - x0) * 4;
                for (i32 k = s0; k < s1; k++) cov[k >> 2]++;
            }
        }
        u8 *q = C->px + 4ull * ((u64)py * C->w + (u32)x0);
        for (i32 i = 0; i < x1 - x0; i++, q += 4) if (cov[i]) { u32 a = cov[i] >= 16 ? 256 : cov[i] * 16;
            q[0] = (u8)((q[0] * (256 - a) + cr * a) >> 8); q[1] = (u8)((q[1] * (256 - a) + cg * a) >> 8); q[2] = (u8)((q[2] * (256 - a) + cb * a) >> 8); }
    }
}
static float nui_ftext_w(const NuiFont *F, const char *s, float em) { float w = 0; for (; *s; s++) { int g = nui_glyph(F, (u8)*s); if (g >= 0) w += F->adv[g] * em / 20480.0f; } return w; }
/* a line centred at baseline y; a smaller size when it would not fit */
static void nui_ftext_c(NuiCanvas *C, const NuiFont *F, const char *s, float y, float em, u8 v) {
    while (em > 8 && nui_ftext_w(F, s, em) > C->w * 0.94f) em *= 0.95f;
    float x = (C->w - nui_ftext_w(F, s, em)) / 2;
    for (; *s; s++) { int g = nui_glyph(F, (u8)*s); if (g < 0) continue; nui_glyph_draw(C, F, g, x, y, em, v, v, v); x += F->adv[g] * em / 20480.0f; }
}
static void nui_rect(NuiCanvas *C, i32 x0, i32 y0, i32 x1, i32 y1, u8 r, u8 g, u8 b) {
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > (i32)C->w) x1 = (i32)C->w; if (y1 > (i32)C->h) y1 = (i32)C->h;
    for (i32 y = y0; y < y1; y++) { u8 *q = C->px + 4ull * ((u64)y * C->w + (u32)x0); for (i32 x = x0; x < x1; x++, q += 4) { q[0] = r; q[1] = g; q[2] = b; q[3] = 255; } }
}
static i32 nui_text_w(const char *s, i32 sc) { i32 n = 0; while (s[n]) n++; return n ? n * 6 * sc - sc : 0; }
static void nui_text(NuiCanvas *C, const char *s, i32 x, i32 y, i32 sc, u8 v) {
    for (; *s; s++, x += 6 * sc) {
        char ch = *s >= 'a' && *s <= 'z' ? (char)(*s - 32) : *s;
        int g = -1; for (u32 k = 0; k < sizeof g_nui_font / sizeof g_nui_font[0]; k++) if (g_nui_font[k][0][0] == ch) { g = (int)k; break; }
        if (g < 0) continue;
        for (int r = 0; r < 7; r++) for (int c = 0; c < 5; c++) if (g_nui_font[g][1 + r][c] == '1') nui_rect(C, x + c * sc, y + r * sc, x + (c + 1) * sc, y + (r + 1) * sc, v, v, v);
    }
}
static void nui_text_c(NuiCanvas *C, const char *s, i32 y, i32 sc, u8 v) {   /* centred; a smaller scale when the line would not fit */
    while (sc > 1 && nui_text_w(s, sc) > (i32)C->w * 94 / 100) sc--;
    nui_text(C, s, ((i32)C->w - nui_text_w(s, sc)) / 2, y, sc, v); }
static void nui_font_load(void) {
    static int tried; if (tried || !g_game_dir) return; tried = 1;
    char path[1200]; path_join(path, g_game_dir, NUI_FONT_LUMP);
    u64 n = 0, total = 0; u8 *f = (u8 *)plat_read_file(path, &n); if (!f) return;
    u8 *all = nsh_fl_core(f, n, &total); plat_free_pages(f); if (!all) return;
    static const u8 nm[13] = {12, 'M', 'e', 'l', 'b', 'o', 'u', 'r', 'n', 'e', 'U', 'D', 0};   /* the DefineFont3 with glyphs named MelbourneUD */
    for (u64 i = 10; i + 15 < total && !g_nuif.ok; i++) {
        if (all[i] != 12 || !nui_memeq(all + i, nm, 13) || !nui_rd16(all + i + 13)) continue;
        u64 t0 = i - 10; u32 tl = nui_rd32(all + t0 + 2);
        if ((nui_rd16(all + t0) >> 6) != 75 || t0 + 6 + tl > total || tl > (4u << 20)) continue;
        u8 *t = (u8 *)malloc(6 + tl); if (!t) break;
        mem_copy(t, all + t0, 6 + tl);
        if (!nui_font_parse(&g_nuif, t, 6 + tl)) free(t);
    }
    plat_free_pages(all);
}
static void nui_line(NuiCanvas *C, const char *s, float fy, float em, i32 by, i32 sc, u8 v) {
    if (g_nuif.ok) nui_ftext_c(C, &g_nuif, s, fy, em, v); else nui_text_c(C, s, by, sc, v); }
/* the whole picture: title, bar (#104169), real counts, time left, first-start note */
static void nui_screen(NuiCanvas *C, const char *what, u64 done, u64 total, u64 compiled, u64 phase_ms) {
    nui_rect(C, 0, 0, (i32)C->w, (i32)C->h, 10, 10, 14);
    i32 s = (i32)C->h / 270; if (s < 1) s = 1; i32 cy = (i32)C->h / 2; float u = C->h / 1080.0f;
    nui_line(C, "PREPARING SHADERS", cy - 46 * u, 64 * u, cy - 30 * s, 2 * s, 235);
    if (g_nuif.ok) { }   /* (the typeface draws capitals and small letters as given) */
    i32 bw = (i32)C->w * 6 / 10, bh = 4 * s, bx = ((i32)C->w - bw) / 2, by = cy - bh / 2;
    nui_rect(C, bx - s, by - s, bx + bw + s, by + bh + s, 70, 70, 76);
    nui_rect(C, bx, by, bx + bw, by + bh, 24, 24, 28);
    if (done > total) done = total;
    nui_rect(C, bx, by, bx + (total ? (i32)((u64)bw * done / total) : 0), by + bh, 0x10, 0x41, 0x69);   /* #104169 */
    char t[160]; Sb b = {t, 0, sizeof t};
    if (total) { nui_num(&b, done); sb_s(&b, " OF "); nui_num(&b, total); sb_s(&b, " ("); nui_num(&b, done * 100 / total); sb_s(&b, "%)"); if (compiled) { sb_s(&b, " - "); nui_num(&b, compiled); sb_s(&b, " COMPILED"); } }
    else sb_s(&b, what);
    t[b.n < sizeof t ? b.n : sizeof t - 1] = 0;
    nui_line(C, t, by + bh + 52 * u, 34 * u, by + bh + 8 * s, s, 200);
    Sb e = {t, 0, sizeof t}; sb_s(&e, what);
    if (total && phase_ms > 1500 && done > total / 20 && done < total) { u64 left = phase_ms * (total - done) / done / 1000 + 1; sb_s(&e, " - ABOUT "); if (left >= 60) { nui_num(&e, left / 60); sb_s(&e, " MIN "); } nui_num(&e, left % 60); sb_s(&e, " S LEFT"); }
    t[e.n < sizeof t ? e.n : sizeof t - 1] = 0;
    nui_line(C, t, by + bh + 100 * u, 30 * u, by + bh + 22 * s, s, 170);
    nui_line(C, "IT MAY TAKE LONGER ON THE FIRST STARTUP", C->h - 116 * u, 26 * u, (i32)C->h - 32 * s, s, 150);
}
/* REGRESSION GUARD PERF-PREPWIN (one window, user 27 Dec 12:28 / 12:36 / 14:56): the preparation screen is drawn INTO THE GAME WINDOW - one
   window, one taskbar entry, the same as in play. It is never topmost and never touches the focus or the minimised state, so Alt+Tab, other
   windows, minimising and the configured display mode behave as for the game itself. No input is read (no skip). Closing the window quits:
   the driver pipeline cache is saved first (safe while the workers compile), so the next launch carries on; cache files are written whole
   and renamed, so ending the process leaves none half written. UD_PREPWIN_TEST = shot | min | away | close (test hook, with
   UD_PREPWIN_CLOSE_MS): does what a user would do, once, and checks what the window shows. */
__declspec(dllimport) int WINAPI ShowWindow(void *, int);
__declspec(dllimport) int WINAPI IsIconic(void *);
__declspec(dllimport) int WINAPI IsWindowVisible(void *);
__declspec(dllimport) void *WINAPI GetForegroundWindow(void);
__declspec(dllimport) int WINAPI SetForegroundWindow(void *);
__declspec(dllimport) void *WINAPI GetShellWindow(void);
__declspec(dllimport) int WINAPI GetWindowLongA(void *, int);
__declspec(dllimport) int WINAPI PostMessageA(void *, u32, u64, i64);
__declspec(dllimport) int WINAPI EnumWindows(int (WINAPI *)(void *, i64), i64);
__declspec(dllimport) u32 WINAPI GetWindowThreadProcessId(void *, u32 *);
__declspec(dllimport) int WINAPI PrintWindow(void *, void *, u32);
__declspec(dllimport) void *WINAPI CreateCompatibleDC(void *);
__declspec(dllimport) void *WINAPI CreateCompatibleBitmap(void *, int, int);
__declspec(dllimport) void *WINAPI SelectObject(void *, void *);
__declspec(dllimport) int WINAPI GetDIBits(void *, void *, u32, u32, void *, void *, u32);
__declspec(dllimport) int WINAPI DeleteObject(void *);
__declspec(dllimport) int WINAPI DeleteDC(void *);
__declspec(dllimport) int WINAPI TerminateProcess(void *, u32);
__declspec(dllimport) void *WINAPI GetCurrentProcess(void);
static u8 *g_nui_px, *g_nui_bgr; static u64 g_nui_cap; static u32 g_nui_w, g_nui_h; static u64 g_nui_t0, g_nui_pt; static const char *g_nui_what;
static int g_nui_shot, g_nui_shown, g_nui_done, g_nui_checked; static volatile int g_nui_quit; static u64 g_nui_close_at, g_nui_nfront, g_nui_naway, g_nui_nmin;
static char g_nui_shot_path[1100], g_nui_test[8];
static int WINAPI nui_count_cb(void *h, i64 l) { u32 pid = 0; GetWindowThreadProcessId(h, &pid); if (pid == GetCurrentProcessId() && IsWindowVisible(h)) ++*(int *)(u64)l; return 1; }
static void nui_state(const char *when) {
    void *fg = GetForegroundWindow(), *g = g_win.hwnd; int n = 0; EnumWindows(nui_count_cb, (i64)(u64)&n);
    say("  PREPWIN "); say(when); say(": visible top-level windows "); say_dec(n); say(", window minimised "); say_dec(g ? IsIconic(g) != 0 : 0);
    say(", topmost "); say_dec(g ? (GetWindowLongA(g, -20) & 8) != 0 : 0); say(", foreground is "); say(!fg ? "none" : fg == g ? "the game window" : "another window"); say("\n");
    say("  PREPWIN geometry "); say(when); say(": "); plat_win_report(); say("\n");   /* mode, size and monitor of the one window: the same at every state (user 15:20) */
}
static void nui_quit(void) {
    say("  PREPWIN closed by the user before the game started: saving the driver pipeline cache, then exiting\n");
    if (g_win.hwnd) ShowWindow(g_win.hwnd, 0 /* SW_HIDE */);
    nsh_pc_save();
    plat_log_flush(0, 3000, 1);
    say("  PREPWIN exit\n");
    TerminateProcess(GetCurrentProcess(), 0);
}
static void nui_ask_quit(void) { g_nui_quit = 1; }   /* the window thread: the preparation thread acts on it */
/* before preparation: closing the window is noticed from now on (the runtime installs its own handler when the game starts) */
static void nui_begin(void) {
    g_on_window_close = nui_ask_quit;
    GetEnvironmentVariableA("UD_PREPWIN_TEST", g_nui_test, sizeof g_nui_test);
}
static void nui_test_hook(void) {
    if (!g_nui_test[0]) return;
    say("  PREPWIN TEST hook: "); say(g_nui_test); say("\n");
    if (g_nui_test[0] == 'm') ShowWindow(g_win.hwnd, 6 /* SW_MINIMIZE */);
    else if (g_nui_test[0] == 'a') SetForegroundWindow(GetShellWindow());
    else if (g_nui_test[0] == 'c') { char t[12]; u32 k = GetEnvironmentVariableA("UD_PREPWIN_CLOSE_MS", t, sizeof t), ms = 0; for (u32 i = 0; i < k && i < sizeof t && t[i] >= '0' && t[i] <= '9'; i++) ms = ms * 10 + (u32)(t[i] - '0');
        g_nui_close_at = plat_ticks() + (u64)ms * plat_ticks_per_sec() / 1000 + 1; }
}
/* test only: what the window itself holds (as the taskbar preview shows it) compared with the picture drawn */
static void nui_check_window(const NuiBmi *bi) {
    void *hw = g_win.hwnd; void *dc = GetDC(hw); if (!dc) return;
    void *md = CreateCompatibleDC(dc), *bm = CreateCompatibleBitmap(dc, (int)g_nui_w, (int)g_nui_h); u8 *got = (u8 *)plat_alloc_rw(4ull * g_nui_w * g_nui_h);
    if (md && bm && got) { void *old = SelectObject(md, bm); int ok = PrintWindow(hw, md, 3 /* client area, full content */); SelectObject(md, old);
        NuiBmi b2 = *bi; int lines = GetDIBits(md, bm, 0, g_nui_h, got, &b2, 0);
        u64 same = 0, n = (u64)g_nui_w * g_nui_h;
        for (u64 i = 0; i < n; i++) if (got[4 * i] == g_nui_bgr[4 * i] && got[4 * i + 1] == g_nui_bgr[4 * i + 1] && got[4 * i + 2] == g_nui_bgr[4 * i + 2]) same++;
        say("  PREPWIN window content check: captured "); say_dec(ok && lines); say(", pixels equal to the drawn screen "); say_dec((i64)(same * 1000 / n)); say(" per mille\n");
        if (g_nui_shot_path[0]) { u8 h[54]; mem_fill(h, 0, sizeof h); u32 sz = 4 * g_nui_w * g_nui_h; h[0] = 'B'; h[1] = 'M'; *(u32 *)(h + 2) = 54 + sz; *(u32 *)(h + 10) = 54; mem_copy(h + 14, bi, 40);
            char p[1120]; u32 k = 0; while (g_nui_shot_path[k]) { p[k] = g_nui_shot_path[k]; k++; } k -= 4; const char *x = "_window.bmp"; while (*x) p[k++] = *x++; p[k] = 0;
            nsh_file_write2(p, h, 54, got, sz); } }
    if (bm) DeleteObject(bm); if (md) DeleteDC(md); ReleaseDC(hw, dc);
}
static void nui_tick(const char *what, u64 done, u64 total, u64 compiled) {
    u64 now = plat_ticks(), f = plat_ticks_per_sec();
    if (!g_nui_t0) g_nui_t0 = now;
    if (what != g_nui_what) { g_nui_what = what; g_nui_pt = now; }
    if (g_nui_quit) nui_quit();
    if (now - g_nui_t0 < f * 7 / 10 || !g_win.hwnd) return;
    if (!g_nui_shown) { g_nui_shown = 1; nui_font_load(); nui_state("screen shown"); nui_test_hook(); }
    if (g_nui_close_at && now >= g_nui_close_at) { g_nui_close_at = 0; PostMessageA(g_win.hwnd, 0x0010u, 0, 0); }
    if (IsIconic(g_win.hwnd)) { g_nui_nmin++; return; }   /* preparation goes on; the next update after restoring draws it */
    if (GetForegroundWindow() == g_win.hwnd) g_nui_nfront++; else g_nui_naway++;
    i32 rc[4]; if (!GetClientRect(g_win.hwnd, rc) || rc[2] < 320 || rc[3] < 180) return;
    if (4ull * (u32)rc[2] * (u32)rc[3] > g_nui_cap) {   /* (the window was made larger: new buffers; the old ones are small and left) */
        g_nui_cap = 4ull * (u32)rc[2] * (u32)rc[3]; g_nui_px = (u8 *)plat_alloc_rw(g_nui_cap); g_nui_bgr = (u8 *)plat_alloc_rw(g_nui_cap); }
    if (!g_nui_px || !g_nui_bgr) return;
    g_nui_w = (u32)rc[2]; g_nui_h = (u32)rc[3];
    NuiCanvas C = {g_nui_px, g_nui_w, g_nui_h};
    nui_screen(&C, what, done, total, compiled, (now - g_nui_pt) * 1000 / f);
    for (u64 i = 0, n = 4ull * g_nui_w * g_nui_h; i < n; i += 4) { g_nui_bgr[i] = g_nui_px[i + 2]; g_nui_bgr[i + 1] = g_nui_px[i + 1]; g_nui_bgr[i + 2] = g_nui_px[i]; g_nui_bgr[i + 3] = 0; }
    NuiBmi bi = {40, (i32)g_nui_w, -(i32)g_nui_h, 1, 32, 0, 0, 0, 0, 0, 0};
    void *dc = GetDC(g_win.hwnd); if (dc) { StretchDIBits(dc, 0, 0, (int)g_nui_w, (int)g_nui_h, 0, 0, (int)g_nui_w, (int)g_nui_h, g_nui_bgr, &bi, 0, 0x00CC0020u /* SRCCOPY */); ReleaseDC(g_win.hwnd, dc); }
    if (total && done * 2 >= total) {
        if (!g_nui_shot && g_nui_shot_path[0]) { g_nui_shot = 1;   /* one picture of our own screen, for checking (cache folder, this machine) */
            u8 h[54]; mem_fill(h, 0, sizeof h); u32 sz = 4 * g_nui_w * g_nui_h; h[0] = 'B'; h[1] = 'M'; *(u32 *)(h + 2) = 54 + sz; *(u32 *)(h + 10) = 54; mem_copy(h + 14, &bi, 40);
            nsh_file_write2(g_nui_shot_path, h, 54, g_nui_bgr, sz); }
        if (g_nui_test[0] && !g_nui_checked) { g_nui_checked = 1; nui_check_window(&bi); }
    }
}
static void nui_close(void) {
    if (g_nui_quit) nui_quit();
    g_on_window_close = nui_quit;   /* from here the window thread quits directly, until the runtime installs its own handler */
    if (!g_nui_shown) return;
    say("  PREPWIN preparation finished: progress updates in front "); say_dec((i64)g_nui_nfront); say(", unfocused "); say_dec((i64)g_nui_naway); say(", minimised "); say_dec((i64)g_nui_nmin); say("\n");
    nui_state("preparation finished"); g_nui_done = 1;
    if (!IsIconic(g_win.hwnd)) { void *dc = GetDC(g_win.hwnd); if (dc) { PatBlt(dc, 0, 0, (int)g_nui_w, (int)g_nui_h, 0x00000042 /* BLACKNESS */); ReleaseDC(g_win.hwnd, dc); } }
}
