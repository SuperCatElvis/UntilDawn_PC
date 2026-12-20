/* udr_desc.h - native decoding of the game's resource descriptor data (v0.6.0 P0, 30 Nov 2026). Ours.
 * Pure functions: the game supplies its texture / sampler / colour-target descriptions as packed words (in its draw-time
 * data and API arguments); these decode the words into native Vulkan-terms descriptions (formats, sizes, filters, address
 * modes). Data-format conversion only: no GPU, register-file or memory model, no producer state, no memory access.
 * Extracted from udr_prod.c (E6-era IR producer) so the native renderer (NGF) does not depend on it. */
#ifndef UDR_DESC_H
#define UDR_DESC_H
#include "udr_ir.h"

/* a texture description (8 words) decoded */
typedef struct {
    udr_u64 base;                                                   /* address (word 0 << 8 | word 1 bits 0-5 << 40) */
    udr_u32 dfmt, nfmt, type_code, fmt;                             /* the game's data / number format and type codes, UdrFormat (0 = none) */
    udr_u32 w, h, depth, layers, depth_or_layers, img_type;         /* img_type: UDR_IMG_* */
    udr_u32 tile_mode, pitch, nlev, base_level, min_lod_level, bpe, bc, pow2pad;   /* bpe: bits per element (per 4x4 block for BC) */
    int is3d, arrayed, msaa;
} UdrTexDesc;
/* 0 = ok, 1 = no address / format / not a texture type, 2 = format not mapped (dfmt / nfmt filled for the report) */
int udr_tsharp_decode(const udr_u32 *T, UdrTexDesc *out);
/* a colour target's format from its info word (the render-target argument's dword 4): UdrFormat, 0 = not mapped */
udr_u32 udr_cb_format(udr_u32 info);
/* a sampler description (4 words) decoded; sc->id is not touched; *key identifies equal samplers */
void udr_ssharp_decode(const udr_u32 *S, UdrSamplerCreate *sc, udr_u64 *key);
#endif
