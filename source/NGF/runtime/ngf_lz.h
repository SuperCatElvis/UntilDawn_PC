/* ngf_lz.h - NGF's own general-purpose LZ77 byte compressor (v0.6.0 SP-1 pack store; NGF_C3_SHADERPREP.md 9.2).
   Written for NGF from scratch: no code from E6 / spvz or any other project. Freestanding (no CRT), single header.
   Format (one block, no framing; the caller stores the raw size):
     sequence = token, [literal length extension], literals, [offset u16 LE, [match length extension]]
     token: high nibble = literal count (15 = extended), low nibble = match length - 4 (15 = extended)
     extension: bytes of 255 added until a byte < 255 (that byte is added too)
     the last sequence has literals only (no offset): it ends the block
   Matches: offset 1..65535 back in the output, length >= 4, may overlap (copied byte by byte).
   Decoder: every length / offset is bounds-checked; a malformed block returns 0, it never reads or writes outside the
   buffers. */
#ifndef NGF_LZ_H
#define NGF_LZ_H

enum { NGF_LZ_HBITS = 16, NGF_LZ_MINM = 4, NGF_LZ_WIN = 65535 };

static unsigned long long ngf_lz_bound(unsigned long long n) { return n + n / 255 + 32; }

static unsigned ngf_lz_h4(const unsigned char *p) {
    unsigned v = (unsigned)p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 | (unsigned)p[3] << 24;
    return (v * 2654435761u) >> (32 - NGF_LZ_HBITS);
}
static unsigned char *ngf_lz_putlen(unsigned char *o, unsigned long long n) { while (n >= 255) { *o++ = 255; n -= 255; } *o++ = (unsigned char)n; return o; }

/* in[0..n) -> out (capacity >= ngf_lz_bound(n)); tab = (1 << NGF_LZ_HBITS) u32 of scratch. Returns the compressed size. */
static unsigned long long ngf_lz_compress(const unsigned char *in, unsigned long long n, unsigned char *out, unsigned *tab) {
    for (unsigned i = 0; i < (1u << NGF_LZ_HBITS); i++) tab[i] = 0xFFFFFFFFu;
    unsigned char *o = out; unsigned long long anchor = 0, i = 0;
    const unsigned long long lim = n >= 12 ? n - 12 : 0;   /* the last bytes are always literals (simple decoder bounds) */
    while (i < lim) {
        unsigned h = ngf_lz_h4(in + i); unsigned cand = tab[h]; tab[h] = (unsigned)i;
        if (cand != 0xFFFFFFFFu && i - cand <= NGF_LZ_WIN && in[cand] == in[i] && in[cand + 1] == in[i + 1] && in[cand + 2] == in[i + 2] && in[cand + 3] == in[i + 3]) {
            unsigned long long m = NGF_LZ_MINM; const unsigned long long mmax = n - 5 - i;   /* keep >= 5 trailing literal bytes */
            while (m < mmax && in[cand + m] == in[i + m]) m++;
            while (i > anchor && cand > 0 && in[cand - 1] == in[i - 1] && m < mmax) { i--; cand--; m++; }   /* extend backwards */
            unsigned long long lit = i - anchor, ml = m - NGF_LZ_MINM;
            *o++ = (unsigned char)((lit >= 15 ? 15 : lit) << 4 | (ml >= 15 ? 15 : ml));
            if (lit >= 15) o = ngf_lz_putlen(o, lit - 15);
            for (unsigned long long k = 0; k < lit; k++) *o++ = in[anchor + k];
            unsigned off = (unsigned)(i - cand); *o++ = (unsigned char)off; *o++ = (unsigned char)(off >> 8);
            if (ml >= 15) o = ngf_lz_putlen(o, ml - 15);
            for (unsigned long long k = 1; k < m && i + k + 4 <= n; k += 3) tab[ngf_lz_h4(in + i + k)] = (unsigned)(i + k);   /* sparse insert inside the match */
            i += m; anchor = i; continue;
        }
        i++;
    }
    unsigned long long lit = n - anchor;
    *o++ = (unsigned char)((lit >= 15 ? 15 : lit) << 4);
    if (lit >= 15) o = ngf_lz_putlen(o, lit - 15);
    for (unsigned long long k = 0; k < lit; k++) *o++ = in[anchor + k];
    return (unsigned long long)(o - out);
}

/* in[0..n) -> out[0..cap). Returns the decoded size (must equal the stored raw size), 0 on a malformed block. */
static unsigned long long ngf_lz_decompress(const unsigned char *in, unsigned long long n, unsigned char *out, unsigned long long cap) {
    unsigned long long ip = 0, op = 0;
    for (;;) {
        if (ip >= n) return 0;
        unsigned t = in[ip++]; unsigned long long lit = t >> 4;
        if (lit == 15) { unsigned b; do { if (ip >= n) return 0; b = in[ip++]; lit += b; } while (b == 255); }
        if (lit > n - ip || lit > cap - op) return 0;
        for (unsigned long long k = 0; k < lit; k++) out[op + k] = in[ip + k];
        ip += lit; op += lit;
        if (ip == n) return (t & 15) ? 0 : op;   /* the last sequence: literals only */
        if (n - ip < 2) return 0;
        unsigned off = (unsigned)in[ip] | (unsigned)in[ip + 1] << 8; ip += 2;
        unsigned long long m = (t & 15);
        if (m == 15) { unsigned b; do { if (ip >= n) return 0; b = in[ip++]; m += b; } while (b == 255); }
        m += NGF_LZ_MINM;
        if (!off || off > op || m > cap - op) return 0;
        const unsigned char *s = out + op - off;
        for (unsigned long long k = 0; k < m; k++) out[op + k] = s[k];   /* (overlap allowed: byte order) */
        op += m;
    }
}
/* word pre-pass for 32-bit word streams (SPIR-V: most words are small ids / literals): each word as a little-endian base-128
   varint (1-5 bytes), then LZ. ngf_vw_enc: out capacity >= 5 * nw; returns bytes. ngf_vw_dec: returns words decoded
   (must equal the stored count), 0 on malformed input. */
static unsigned long long ngf_vw_enc(const unsigned *w, unsigned long long nw, unsigned char *out) {
    unsigned char *o = out;
    for (unsigned long long i = 0; i < nw; i++) { unsigned v = w[i]; while (v >= 0x80) { *o++ = (unsigned char)(v | 0x80); v >>= 7; } *o++ = (unsigned char)v; }
    return (unsigned long long)(o - out);
}
static unsigned long long ngf_vw_dec(const unsigned char *in, unsigned long long n, unsigned *w, unsigned long long cap) {
    unsigned long long ip = 0, k = 0;
    while (ip < n) {
        if (k >= cap) return 0;
        unsigned v = 0; int sh = 0;
        for (;;) { if (ip >= n || sh > 28) return 0; unsigned b = in[ip++]; if (sh == 28 && (b & 0x70)) return 0; v |= (b & 0x7F) << sh; if (!(b & 0x80)) break; sh += 7; }
        w[k++] = v;
    }
    return k;
}
#endif
