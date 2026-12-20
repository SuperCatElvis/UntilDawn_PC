/* udr_desc.c - native decoding of the game's resource descriptor data (see udr_desc.h). Ours.
 * Freestanding, pure functions. Extracted from udr_prod.c (v0.6.0 P0, 30 Nov 2026) with the same results bit for bit:
 * the format table, the texture / sampler / colour-target field decoding. */
#include "udr_desc.h"
typedef udr_u32 u32; typedef udr_u64 u64; typedef udr_f32 f32;
static void d_set(void *d, int v, u64 n) { unsigned char *a = (unsigned char *)d; while (n--) *a++ = (unsigned char)v; }

/* ---------------------------------------------------------------- formats (the game's data / number format codes -> UdrFormat) */
static u32 fmt_bpe(u32 f) {
    switch (f) { case 1: return 8; case 2: case 3: case 16: case 17: case 19: return 16; case 4: case 5: case 6: case 7: case 8: case 9: case 10: return 32;
                 case 11: case 12: return 64; case 13: return 96; case 14: return 128; case 35: case 38: return 64; case 36: case 37: case 39: case 40: case 41: return 128; }
    return 32;
}
static int fmt_is_bc(u32 f) { return f >= 35 && f <= 41; }
/* data format + number format (T#: nfmt 9 srgb; CB number type 6 srgb is passed as 9) */
static u32 udr_fmt(u32 f, u32 nt) {
    int srgb = nt == 9, un = nt == 0 || srgb, sn = nt == 1, ui = nt == 4, si = nt == 5, fl = nt == 7;
    switch (f) {
    case 1: return un ? UDR_FMT_R8_UNORM : sn ? UDR_FMT_R8_SNORM : ui ? UDR_FMT_R8_UINT : si ? UDR_FMT_R8_SINT : UDR_FMT_R8_UNORM;
    case 2: return fl ? UDR_FMT_R16_FLOAT : un ? UDR_FMT_R16_UNORM : sn ? UDR_FMT_R16_SNORM : ui ? UDR_FMT_R16_UINT : UDR_FMT_R16_SINT;
    case 3: return un ? UDR_FMT_R8G8_UNORM : sn ? UDR_FMT_R8G8_SNORM : ui ? UDR_FMT_R8G8_UINT : UDR_FMT_R8G8_SINT;
    case 4: return fl ? UDR_FMT_R32_FLOAT : ui ? UDR_FMT_R32_UINT : si ? UDR_FMT_R32_SINT : UDR_FMT_R32_FLOAT;
    case 5: return fl ? UDR_FMT_R16G16_FLOAT : un ? UDR_FMT_R16G16_UNORM : sn ? UDR_FMT_R16G16_SNORM : ui ? UDR_FMT_R16G16_UINT : UDR_FMT_R16G16_SINT;
    case 6: case 7: return UDR_FMT_R11G11B10_FLOAT;
    case 8: case 9: return ui ? UDR_FMT_A2B10G10R10_UINT : UDR_FMT_A2B10G10R10_UNORM;
    case 10: return srgb ? UDR_FMT_R8G8B8A8_SRGB : sn ? UDR_FMT_R8G8B8A8_SNORM : ui ? UDR_FMT_R8G8B8A8_UINT : si ? UDR_FMT_R8G8B8A8_SINT : UDR_FMT_R8G8B8A8_UNORM;
    case 11: return fl ? UDR_FMT_R32G32_FLOAT : ui ? UDR_FMT_R32G32_UINT : UDR_FMT_R32G32_FLOAT;
    case 12: return fl ? UDR_FMT_R16G16B16A16_FLOAT : un ? UDR_FMT_R16G16B16A16_UNORM : sn ? UDR_FMT_R16G16B16A16_SNORM : ui ? UDR_FMT_R16G16B16A16_UINT : UDR_FMT_R16G16B16A16_SINT;
    case 13: return UDR_FMT_R32G32B32_FLOAT;
    case 14: return fl ? UDR_FMT_R32G32B32A32_FLOAT : ui ? UDR_FMT_R32G32B32A32_UINT : si ? UDR_FMT_R32G32B32A32_SINT : UDR_FMT_R32G32B32A32_FLOAT;
    case 16: return UDR_FMT_R5G6B5_UNORM;
    case 17: return UDR_FMT_A1R5G5B5_UNORM;
    case 19: return UDR_FMT_R4G4B4A4_UNORM;
    case 35: return srgb ? UDR_FMT_BC1_SRGB : UDR_FMT_BC1_UNORM;
    case 36: return srgb ? UDR_FMT_BC2_SRGB : UDR_FMT_BC2_UNORM;
    case 37: return srgb ? UDR_FMT_BC3_SRGB : UDR_FMT_BC3_UNORM;
    case 38: return sn ? UDR_FMT_BC4_SNORM : UDR_FMT_BC4_UNORM;
    case 39: return sn ? UDR_FMT_BC5_SNORM : UDR_FMT_BC5_UNORM;
    case 40: return sn ? UDR_FMT_BC6H_SFLOAT : UDR_FMT_BC6H_UFLOAT;
    case 41: return srgb ? UDR_FMT_BC7_SRGB : UDR_FMT_BC7_UNORM;
    }
    return UDR_FMT_UNDEFINED;
}
/* colour target: the info word of the game's render-target argument (dword 4): format, number type, component order (8_8_8_8 with swap 1 is BGRA) */
static u32 cb_fmt(u32 info) {
    u32 f = (info >> 2) & 0x1F, nt = (info >> 8) & 7, swap = (info >> 11) & 3;
    if (f == 10 && (nt == 0 || nt == 6) && swap == 1) return nt == 6 ? UDR_FMT_B8G8R8A8_SRGB : UDR_FMT_B8G8R8A8_UNORM;
    return udr_fmt(f, nt == 6 ? 9 : nt);
}
udr_u32 udr_cb_format(udr_u32 info) { return cb_fmt(info); }
/* a texture description decoded (pure: the words only) */
int udr_tsharp_decode(const udr_u32 *T, UdrTexDesc *o) {
    u32 dfmt = (T[1] >> 20) & 0x3F, nfmt = (T[1] >> 26) & 0xF, type = T[3] >> 28;
    o->base = ((u64)T[0] << 8) | ((u64)(T[1] & 0x3F) << 40);
    o->dfmt = dfmt; o->nfmt = nfmt; o->type_code = type; o->fmt = 0;
    if (!o->base || !dfmt || type < 8) return 1;
    o->w = (T[2] & 0x3FFF) + 1; o->h = ((T[2] >> 14) & 0x3FFF) + 1;
    o->tile_mode = (T[3] >> 20) & 0x1F; o->pitch = ((T[4] >> 13) & 0x3FFF) + 1; o->depth = (T[4] & 0x1FFF) + 1;
    o->is3d = type == 10;
    o->layers = (type == 11) ? 6 : (type == 12 || type == 13) ? (((T[5] >> 13) & 0x1FFF) + 1) : 1;
    o->arrayed = type == 11 || type == 12 || type == 13 || type == 15;
    o->msaa = type == 14 || type == 15;
    o->img_type = o->is3d ? UDR_IMG_3D : type == 11 ? UDR_IMG_CUBE : UDR_IMG_2D;
    o->depth_or_layers = o->is3d ? o->depth : o->layers;
    o->fmt = udr_fmt(dfmt, nfmt);
    if (o->fmt == UDR_FMT_UNDEFINED) return 2;
    o->bpe = fmt_bpe(dfmt); o->bc = fmt_is_bc(dfmt);
    o->base_level = (T[3] >> 12) & 0xF; o->pow2pad = (T[3] >> 25) & 1;
    u32 last_level = (T[3] >> 16) & 0xF, nlev = 1;
    if (last_level > 0) { u32 mx = 1, big = o->w > o->h ? o->w : o->h; if (o->is3d && o->depth > big) big = o->depth; while ((big >> mx) && mx < 16) mx++; nlev = last_level + 1; if (nlev > mx) nlev = mx; }
    o->nlev = nlev;
    o->min_lod_level = ((T[1] >> 8) & 0xFFF) >> 8;
    return 0;
}

/* ---------------------------------------------------------------- samplers */
void udr_ssharp_decode(const udr_u32 *S, UdrSamplerCreate *out, udr_u64 *okey) {
    u32 mag = (S[2] >> 20) & 3, min = (S[2] >> 22) & 3, mip = (S[2] >> 26) & 3, aniso = (S[0] >> 9) & 7, bct = S[3] >> 30;
    u32 qmin = (S[1] & 0xFFF) >> 4, qmax = ((S[1] >> 12) & 0xFFF) >> 4;
    int bias = (int)(S[2] & 0x3FFF); if (bias & 0x2000) bias -= 0x4000;
    if (bias > 15 * 256) bias = 15 * 256; if (bias < -15 * 256) bias = -15 * 256;
    bias = bias / 16 * 16;
    u64 key = (u64)(S[0] & 0x1FF) | (u64)aniso << 9 | (u64)mag << 12 | (u64)min << 14 | (u64)mip << 16 | (u64)bct << 18 | (u64)qmin << 20 | (u64)qmax << 28 | (u64)(u32)(bias + 0x4000) << 36;
    *okey = key;
    /* address modes as E6 maps them: wrap, mirror, clamp-last-texel -> edge, mirror-once -> edge, the border modes -> border */
    static const u32 am[8] = {UDR_ADDR_REPEAT, UDR_ADDR_MIRROR, UDR_ADDR_CLAMP_EDGE, UDR_ADDR_CLAMP_EDGE, UDR_ADDR_CLAMP_BORDER, UDR_ADDR_CLAMP_BORDER, UDR_ADDR_CLAMP_BORDER, UDR_ADDR_CLAMP_EDGE};
    f32 minlod = (f32)qmin / 16.0f, maxlod = (f32)qmax / 16.0f;
    if (mip == 0) maxlod = minlod;
    if (maxlod < minlod) maxlod = minlod;
    u32 maxan = 1u << (aniso > 4 ? 4 : aniso);
    int use_an = (min >= 2 || mag >= 2 || aniso > 0) && maxan > 1;
    UdrSamplerCreate sc; d_set(&sc, 0, sizeof sc);
    sc.mag = (mag & 1) ? UDR_FILTER_LINEAR : UDR_FILTER_NEAREST; sc.min = (min & 1) ? UDR_FILTER_LINEAR : UDR_FILTER_NEAREST;
    sc.mip = mip == 2 ? UDR_FILTER_LINEAR : UDR_FILTER_NEAREST;
    sc.addr_u = am[S[0] & 7]; sc.addr_v = am[(S[0] >> 3) & 7]; sc.addr_w = am[(S[0] >> 6) & 7];
    sc.border = bct == 1 ? UDR_BORDER_OPAQUE_BLACK : bct == 2 ? UDR_BORDER_OPAQUE_WHITE : UDR_BORDER_TRANSPARENT_BLACK;
    sc.max_aniso = use_an ? maxan : 0; sc.lod_bias = (f32)bias / 256.0f; sc.min_lod = minlod; sc.max_lod = maxlod;
    *out = sc;
}
