/* w1_diag_io.c - W1 DIAG writer (development only; every part OFF by default; never in a player build). Shared by NGF
   (w1_diag.c, --ngf-diag-tiles / --ngf-diag-raw / --ngf-diag-draw) and the E6 development reference (e6_vk.c xc2_e6_pass,
   --e6-diag-tiles / --e6-diag-raw). Included by e5_gpu.c right after w50_xc2.c. No PM4, no E6 symbol, no NGF symbol.

   WHAT: exact, full-resolution, full-precision fingerprints and dumps of one image aspect / mip / layer. The texel BYTES are
   hashed / written exactly as vkCmdCopyImageToBuffer produced them (rows tightly packed). Nothing is decoded, converted,
   clamped, tone-mapped, averaged, sampled or downscaled here: two records compare equal only if every texel bit is equal.
     - depth aspect: D16 = 2 bytes / texel, D32 and the depth of D32_S8 = 4 bytes (Vulkan copy rules); stencil = 1 byte / texel,
       written as its own record (aspect 2, fmt W1IO_FMT_S8).
     - block-compressed formats: elements are 4 x 4 blocks (bw x bh elements of ebytes bytes).
   FILES (captures/):
     w1d_tiles_<ngf|e6>.bin  records: W1dHdr (magic W1T1) + ntx * nty u64 tile hashes (raster order)
     w1d_raw_<side>_f<frame>_p<pass>_d<draw>_s<slot>_a<aspect>_m<mip>_l<layer>_<ga>.udraw: W1dHdr (magic W1R1) + rh rows of rw * ebytes
   TILE HASH (w1 rawcmp.py implements the same): the aspect / mip / layer image of bw x bh elements is padded with zero bytes to a
   multiple of T elements in x and y; each T x T tile is T rows of T * ebytes bytes = T * ebytes / 8 little-endian u64 words
   (T in 8, 16, 32, 64, so T * ebytes is a multiple of 8). h = 0x9E3779B97F4A7C15; per word w in row order:
   h = (h ^ w) * 0xFF51AFD7ED558CCD; h ^= h >> 29; at the end h ^= h >> 32. full = 0xCBF29CE484222325, per tile hash t in raster
   order: full = (full ^ t) * 0x100000001B3. */
enum { W1IO_MAGIC_T = 0x31543157u, W1IO_MAGIC_R = 0x31523157u, W1IO_VER = 1, W1IO_FMT_S8 = 200 };
enum { W1IO_A_COLOR = 0, W1IO_A_DEPTH = 1, W1IO_A_STENCIL = 2 };
typedef struct { u32 magic, ver, side, frame, pass, draw, order, slot, aspect, fmt, w, h, mip, layer, nlayers, ebytes, bw, bh, tile, ntx, nty,
                 x0, y0, rw, rh, pad; u64 ga, img, ps, full; } W1dHdr;   /* 136 bytes; rawcmp.py '<26I4Q' */
static void *g_w1io_fh[2]; static volatile u32 g_w1io_lk; static u8 g_w1io_tb[64 * 64 * 16];
static volatile u64 g_w1io_n[2][6];   /* per side: 0 tile records, 1 raw files, 2 bytes hashed, 3 raw bytes, 4 size mismatches, 5 file failures */
static u64 g_w1io_ga[8]; static u32 g_w1io_nga;   /* --ngf-diag-ga: game bases selected (shared with E6) */
static u32 g_w1io_rx, g_w1io_ry, g_w1io_rw, g_w1io_rh;   /* --ngf-diag-raw / --e6-diag-raw rectangle (texels; 0 x 0 = whole image) */
static u32 g_w1io_e6t, g_w1io_e6m, g_w1io_e6raw;   /* --e6-diag-tiles T[:M] (E6 reference, with --e6-xc A B), --e6-diag-raw */
static int w1io_ga_sel(u64 ga) { if (!g_w1io_nga) return 1; for (u32 i = 0; i < g_w1io_nga; i++) if (g_w1io_ga[i] == ga) return 1; return 0; }
static int w1io_ga_listed(u64 ga) { for (u32 i = 0; i < g_w1io_nga; i++) if (g_w1io_ga[i] == ga) return 1; return 0; }
static void w1io_lock(void) { while (__atomic_exchange_n(&g_w1io_lk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static void w1io_unlock(void) { __atomic_store_n(&g_w1io_lk, 0, __ATOMIC_RELEASE); }
static void w1io_parse_ga(const char *q) {   /* HEX[,HEX...] (0x optional), at most 8 */
    while (*q && g_w1io_nga < 8) { u64 v = 0; if (q[0] == '0' && (q[1] | 32) == 'x') q += 2;
        for (;; q++) { char c = *q; int d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; if (d < 0) break; v = v * 16 + (u64)d; }
        if (v) g_w1io_ga[g_w1io_nga++] = v; while (*q && *q != ',') q++; if (*q) q++; }
}
static void w1io_parse_rect(const char *q) {   /* X:Y:W:H (decimal texels) */
    u32 v[4] = {0, 0, 0, 0}; for (u32 k = 0; k < 4 && *q; k++) { while (*q >= '0' && *q <= '9') v[k] = v[k] * 10 + (u32)(*q++ - '0'); if (*q == ':') q++; }
    g_w1io_rx = v[0]; g_w1io_ry = v[1]; g_w1io_rw = v[2]; g_w1io_rh = v[3];
}
static u64 w1io_tile_hash(const u8 *p, u64 stride, u32 rows, u32 rowbytes) {   /* rowbytes: multiple of 8 */
    u64 h = 0x9E3779B97F4A7C15ull;
    for (u32 r = 0; r < rows; r++) { const u8 *q = p + (u64)r * stride;
        for (u32 j = 0; j < rowbytes; j += 8) { u64 w; mem_copy(&w, q + j, 8); h = (h ^ w) * 0xFF51AFD7ED558CCDull; h ^= h >> 29; } }
    return h ^ (h >> 32);
}
/* one aspect / mip / layer image: px = bh rows of bw * ebytes bytes. H: the caller's fields (side .. ps); returns the full hash */
static u64 w1io_tiles(W1dHdr *H, const u8 *px, u64 bytes) {
    u32 T = H->tile, eb = H->ebytes, side = H->side & 1; if (T != 8 && T != 16 && T != 32 && T != 64) T = 16;
    H->magic = W1IO_MAGIC_T; H->ver = W1IO_VER; H->tile = T; H->x0 = H->y0 = 0; H->rw = H->bw; H->rh = H->bh;
    if (!px || !eb || eb > 16 || !H->bw || !H->bh || (u64)H->bw * H->bh * eb > bytes) { __atomic_add_fetch(&g_w1io_n[side][4], 1, __ATOMIC_RELAXED); return 0; }
    u32 ntx = (H->bw + T - 1) / T, nty = (H->bh + T - 1) / T; H->ntx = ntx; H->nty = nty;
    u64 *th = (u64 *)malloc((u64)ntx * nty * 8); if (!th) { __atomic_add_fetch(&g_w1io_n[side][5], 1, __ATOMIC_RELAXED); return 0; }
    u64 stride = (u64)H->bw * eb, full = 0xCBF29CE484222325ull; u32 rb = T * eb;
    w1io_lock();   /* the edge-tile buffer and the file (deliveries may come from the backend and the S4 thread at once) */
    for (u32 ty = 0; ty < nty; ty++) for (u32 tx = 0; tx < ntx; tx++) {
        u32 cw = H->bw - tx * T < T ? H->bw - tx * T : T, ch = H->bh - ty * T < T ? H->bh - ty * T : T; const u8 *o = px + (u64)ty * T * stride + (u64)tx * T * eb; u64 t;
        if (cw == T && ch == T) t = w1io_tile_hash(o, stride, T, rb);
        else { h_memset(g_w1io_tb, 0, (u64)T * rb); for (u32 r = 0; r < ch; r++) mem_copy(g_w1io_tb + (u64)r * rb, o + (u64)r * stride, (u64)cw * eb); t = w1io_tile_hash(g_w1io_tb, rb, T, rb); }
        th[(u64)ty * ntx + tx] = t; full = (full ^ t) * 0x100000001B3ull; }
    H->full = full;
    if (!g_w1io_fh[side]) { char p[400]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, side ? "/w1d_tiles_e6.bin" : "/w1d_tiles_ngf.bin"); g_w1io_fh[side] = plat_open_write(p); }
    if (g_w1io_fh[side]) { plat_write_bin(g_w1io_fh[side], H, sizeof *H); plat_write_bin(g_w1io_fh[side], th, (u64)ntx * nty * 8);
        __atomic_add_fetch(&g_w1io_n[side][0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w1io_n[side][2], (u64)H->bw * H->bh * eb, __ATOMIC_RELAXED); }
    else __atomic_add_fetch(&g_w1io_n[side][5], 1, __ATOMIC_RELAXED);
    w1io_unlock(); free(th); return full;
}
/* the same image, raw: the rectangle (texels; g_w1io_r* when rw == 0 in H) of the elements, no conversion */
static void w1io_raw(W1dHdr *H, const u8 *px, u64 bytes) {
    u32 eb = H->ebytes, side = H->side & 1, blk = H->bw && H->w > H->bw ? (H->w + H->bw - 1) / H->bw : 1; if (!blk) blk = 1;
    if (!px || !eb || !H->bw || !H->bh || (u64)H->bw * H->bh * eb > bytes) { __atomic_add_fetch(&g_w1io_n[side][4], 1, __ATOMIC_RELAXED); return; }
    u32 x0 = g_w1io_rx / blk, y0 = g_w1io_ry / blk, rw = g_w1io_rw ? (g_w1io_rw + blk - 1) / blk : H->bw, rh = g_w1io_rh ? (g_w1io_rh + blk - 1) / blk : H->bh;
    if (x0 >= H->bw || y0 >= H->bh) { __atomic_add_fetch(&g_w1io_n[side][4], 1, __ATOMIC_RELAXED); return; }
    if (rw > H->bw - x0) rw = H->bw - x0; if (rh > H->bh - y0) rh = H->bh - y0;
    H->magic = W1IO_MAGIC_R; H->ver = W1IO_VER; H->x0 = x0; H->y0 = y0; H->rw = rw; H->rh = rh; H->ntx = H->nty = 0;
    char p[400], t[24]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, side ? "/w1d_raw_e6_f" : "/w1d_raw_ngf_f"); sb_d(&sb, H->frame); sb_s(&sb, "_p"); sb_d(&sb, H->pass);
    sb_s(&sb, "_d"); sb_d(&sb, H->draw); sb_s(&sb, "_s"); sb_d(&sb, H->slot); sb_s(&sb, "_a"); sb_d(&sb, H->aspect); sb_s(&sb, "_m"); sb_d(&sb, H->mip); sb_s(&sb, "_l"); sb_d(&sb, H->layer);
    sb_s(&sb, "_"); fmt_hex(t, H->ga); sb_s(&sb, t); sb_s(&sb, ".udraw");
    w1io_lock();
    void *f = plat_open_write(p);
    if (f) { plat_write_bin(f, H, sizeof *H); u64 stride = (u64)H->bw * eb;
        for (u32 y = 0; y < rh; y++) plat_write_bin(f, px + (u64)(y0 + y) * stride + (u64)x0 * eb, (u64)rw * eb);
        plat_close(f); __atomic_add_fetch(&g_w1io_n[side][1], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w1io_n[side][3], (u64)rw * rh * eb, __ATOMIC_RELAXED); }
    else __atomic_add_fetch(&g_w1io_n[side][5], 1, __ATOMIC_RELAXED);
    w1io_unlock();
}
static void w1io_close(void) { w1io_lock(); for (u32 s = 0; s < 2; s++) if (g_w1io_fh[s]) { plat_close(g_w1io_fh[s]); g_w1io_fh[s] = 0; } w1io_unlock(); }
static void w1io_report(const char *side_name, u32 side) {
    say("  w1 DIAG IO ("); say(side_name); say(", dev): tile records "); say_dec((i64)g_w1io_n[side][0]); say(", raw files "); say_dec((i64)g_w1io_n[side][1]);
    say(", MB hashed "); say_dec((i64)(g_w1io_n[side][2] >> 20)); say(", raw KB "); say_dec((i64)(g_w1io_n[side][3] >> 10)); say(", size mismatches "); say_dec((i64)g_w1io_n[side][4]);
    say(", file / memory failures "); say_dec((i64)g_w1io_n[side][5]); say("\n");
}
