/* ngf_pt_core.h - w60_248 P1c-R options (c) --ngf-mem-spantab and (d) --ngf-mem-wext: the pure parts (no globals of the
   runtime, no locks, no GPU), so tests\pt_host_test.c builds them unchanged. Included by ngf_pt.c (unity build: ngf_c5.c ->
   ngf_mem.c -> ngf_pt.c). Needs u8 / u16 / u32 / u64 typedefs before inclusion.
   Design: bench\agents\w36_feas\P1CR_SPANLOOKUP.md.
   Our own per-record allocation descriptors over our own kept-region slots, built from the buffer descriptors the game passes
   (base, size). Not keyed by or shaped like PS4 virtual memory: no address-space table, no PS4 page format, no MMU model. */
#ifndef NGF_PT_CORE_H
#define NGF_PT_CORE_H

enum {
    PT_SPAN_SH = 16,                  /* 64 KB spans = ngf_mem NM_SH */
    PT_HDR_W = 192,                   /* header words: [0,64) kind + entry base | bias, [64,128) count << 16 | a & 0xFFFF, [128,192) wext dword */
    PT_TAB_MAXW = 8192,               /* table words per record (32 KB) */
    PT_ST_SLOT0 = 5,                  /* first kept-region slot after the fixed region (zero region + R3 bias tables, slots 0-4) */
    PT_WX_SLOT = 5,                   /* wext slot slab: kept-region slot 5 (64 KB = 4096 slots of 16 B) */
    PT_SPAN0 = 6,                     /* spans from slot 6 when the option is on (span tables live in the circular part: no slab) */
    PT_DD_N = 8192,                   /* per-epoch table dedupe cache entries */
    PT_WX_N = 4096,                   /* wext slots */
    PT_H_N = 4096,                    /* wext history entries */
    PT_WX_AGE = 8                     /* a wext slot is reusable 8 completed frames after its assignment (and once read back) */
};
#define PT_WX_BYTE0 ((u64)PT_WX_SLOT << PT_SPAN_SH)
#define PT_WX_DW0   ((u32)(PT_WX_BYTE0 >> 2))

/* ---------------------------------------------------------------- the table */
static u32 pt_span_count(u64 a, u64 n) { return n ? (u32)((((a & 0xFFFFull) + n - 1) >> PT_SPAN_SH) + 1) : 0; }   /* 64 KB spans covering [a, a + n) */
/* write one span-table binding into tab (header + entries at word nw). slot1[k] = kept-region slot + 1 of span k (0 = not
   mapped); entries k >= nmapped are written 0. Returns the new word count, 0 = does not fit / bad binding. */
static u32 pt_tab_put(u32 *tab, u32 nw, u32 binding, u64 a, u64 ndecl, const u32 *slot1, u32 nmapped, u32 wxdw) {
    u32 cnt = pt_span_count(a, ndecl);
    if (binding >= 47 || !cnt || cnt > 0xFFFFu || nw < PT_HDR_W || nw + cnt > PT_TAB_MAXW || nw >= (1u << 20)) return 0;
    tab[binding] = 0x80000000u | nw; tab[64 + binding] = (cnt << 16) | (u32)(a & 0xFFFFu); tab[128 + binding] = wxdw;
    for (u32 k = 0; k < cnt; k++) tab[nw + k] = k < nmapped ? slot1[k] : 0;
    return nw + cnt;
}
/* the reference of the translated shader's address math (gcn2spv nat_index_pt): byte offset pa of binding j -> dword index in
   the binding's descriptor; *ok = 0: not mapped (load returns 0, store / atomic skipped). *inr = inside the declared range. */
static u32 pt_addr(const u32 *tab, u32 j, u32 pa, u32 *ok, u32 *inr) {
    u32 h = tab[j];
    if (!(h & 0x80000000u)) { *ok = 1; *inr = 1; return (pa + h) >> 2; }
    u32 h2 = tab[64 + j], x = (h2 & 0xFFFFu) + pa, k = x >> 16;
    u32 in = k < (h2 >> 16) && x >= pa;   /* (x < pa: the 32-bit add wrapped - a negative / huge offset is outside the binding) */
    u32 e = in ? tab[(h & 0xFFFFFu) + k] : 0;
    *inr = in; *ok = e != 0;
    return e ? ((e - 1) << 14) + ((x & 0xFFFFu) >> 2) : 0;
}

/* ---------------------------------------------------------------- tables: per-epoch content dedupe (the tables themselves live in the
   circular part of the ring, like every per-record copy: reclaimed by epoch, C5_LEAD + 1 flips after the frame that wrote them) */
static u64 pt_hash(const u32 *t, u32 nw) {
    u64 h = 0x9E3779B97F4A7C15ull ^ ((u64)nw << 32);
    for (u32 i = 0; i < nw; i++) { h ^= t[i]; h *= 0xff51afd7ed558ccdull; h ^= h >> 29; }
    h ^= h >> 31; h *= 0xC2B2AE3D27D4EB4Full; h ^= h >> 33; return h | 1;
}
typedef struct { u64 h, off, ep; u32 nw, pad; } PtDd;
static u64 pt_dd_find(const PtDd *d, u64 h, u32 nw, u64 ep) { const PtDd *e = &d[(h >> 40) & (PT_DD_N - 1)]; return e->h == h && e->nw == nw && e->ep == ep ? e->off : ~0ull; }
static void pt_dd_put(PtDd *d, u64 h, u32 nw, u64 ep, u64 off) { PtDd *e = &d[(h >> 40) & (PT_DD_N - 1)]; e->h = h; e->nw = nw; e->ep = ep; e->off = off; }

/* ---------------------------------------------------------------- written extent: slots, history, merge */
typedef struct { u64 a, nd; u32 nmap, atag, rbp, used; } PtWx;   /* one 16-byte GPU slot {min, max end, overflow, 0} */
typedef struct { PtWx s[PT_WX_N]; u32 cur; u32 ktag; u32 kmap[PT_WX_N]; u64 kk[PT_WX_N]; u64 kn[PT_WX_N]; } PtWxPool;   /* kmap: this tag's (a, nd) -> slot + 1 */
static void pt_wx_init(PtWxPool *p) { u8 *q = (u8 *)p; for (u64 i = 0; i < sizeof *p; i++) q[i] = 0; }
/* the slot of range (a, nd) for frame tag (shared by the frame's records); *fresh = 1 when newly assigned (the caller uploads
   the initial values). ~0 = no free slot (the binding is not measured). */
static u32 pt_wx_take(PtWxPool *p, u64 a, u64 nd, u32 nmap, u32 tag, u32 done, int *fresh) {
    *fresh = 0;
    if (p->ktag != tag) { for (u32 i = 0; i < PT_WX_N; i++) p->kmap[i] = 0; p->ktag = tag; }
    u32 h = (u32)(((a ^ (nd * 0x9E3779B97F4A7C15ull)) * 0xC2B2AE3D27D4EB4Full) >> 40) & (PT_WX_N - 1);
    for (u32 n = 0; n < PT_WX_N; n++, h = (h + 1) & (PT_WX_N - 1)) {
        if (!p->kmap[h]) break;
        if (p->kk[h] == a && p->kn[h] == nd) { PtWx *w = &p->s[p->kmap[h] - 1]; if (nmap > w->nmap) w->nmap = nmap; return p->kmap[h] - 1; } }
    if (p->kmap[h]) return ~0u;
    for (u32 n = 0; n < PT_WX_N; n++) { u32 i = (p->cur + n) % PT_WX_N; PtWx *w = &p->s[i];
        if (w->used && (w->rbp || w->atag + PT_WX_AGE > done)) continue;
        w->used = 1; w->a = a; w->nd = nd; w->nmap = nmap; w->atag = tag; w->rbp = 0; p->cur = (i + 1) % PT_WX_N;
        p->kmap[h] = i + 1; p->kk[h] = a; p->kn[h] = nd; *fresh = 1; return i; }
    return ~0u;
}
typedef struct { u64 a, nd; u32 lo, hi, seen, pad; } PtH;   /* history: union of measured extents (relative bytes), measurements */
typedef struct { PtH e[PT_H_N]; u32 n; } PtHist;
static PtH *pt_h_get(PtHist *t, u64 a, u64 nd, int make) {
    u32 h = (u32)(((a ^ (nd * 0x9E3779B97F4A7C15ull)) * 0xC2B2AE3D27D4EB4Full) >> 40) & (PT_H_N - 1);
    for (u32 n = 0; n < PT_H_N; n++, h = (h + 1) & (PT_H_N - 1)) {
        PtH *e = &t->e[h]; if (e->seen && e->a == a && e->nd == nd) return e;
        if (!e->seen) { if (!make || t->n >= PT_H_N / 2) return 0; e->a = a; e->nd = nd; e->lo = 0xFFFFFFFFu; e->hi = 0; return e; } }
    return 0;
}
/* a measured slot {mn, mx} -> window [*lo, *hi) relative to a; 0 = nothing written */
static int pt_ext_decode(u32 mn, u32 mx, u32 *lo, u32 *hi) { if (!mx || mn == 0xFFFFFFFFu || mn >= mx) { *lo = *hi = 0; return 0; } *lo = mn & ~3u; *hi = (mx + 3) & ~3u; return 1; }
static void pt_h_merge(PtHist *t, PtH *e, int any, u32 lo, u32 hi) {
    if (!e->seen) t->n++;
    e->seen++; if (any) { if (lo < e->lo) e->lo = lo; if (hi > e->hi) e->hi = hi; }
}
/* the mapped size of a binding of declared size nd (cap = the old 16 MB truncation): declared when <= cap; first time 2 x cap;
   then measured hi + 25 % rounded up to 1 MB; never below cap, never above declared */
static u64 pt_nmap(u64 nd, u64 cap, const PtH *e) {
    if (nd <= cap) return nd;
    u64 m = (!e || !e->seen || !e->hi) ? 2 * cap : (u64)e->hi + (u64)e->hi / 4;
    m = (m + (1ull << 20) - 1) & ~((1ull << 20) - 1);
    if (m < cap) m = cap; if (m > nd) m = nd; return m;
}

/* ---------------------------------------------------------------- interval helpers (sorted, merged [lo, hi)) */
static void pt_iv_sort(u64 *l, u64 *h, u32 n) { for (u32 i = 1; i < n; i++) { u64 a = l[i], b = h[i]; u32 j = i; while (j && l[j - 1] > a) { l[j] = l[j - 1]; h[j] = h[j - 1]; j--; } l[j] = a; h[j] = b; } }
static u32 pt_iv_merge(u64 *l, u64 *h, u32 n) {   /* sort + merge touching / overlapping; empty dropped */
    pt_iv_sort(l, h, n); u32 m = 0;
    for (u32 i = 0; i < n; i++) { if (h[i] <= l[i]) continue; if (m && l[i] <= h[m - 1]) { if (h[i] > h[m - 1]) h[m - 1] = h[i]; } else { l[m] = l[i]; h[m] = h[i]; m++; } }
    return m;
}
/* [lo, hi) minus (K minus A): the parts of a write-back piece that may be written to RAM. K = byte ranges of measured written
   bindings, A = their measured windows plus the whole range of unmeasured ones (both merged). Returns the number of parts. */
static u32 pt_keep(u64 lo, u64 hi, const u64 *kl, const u64 *kh, u32 nk, const u64 *al, const u64 *ah, u32 na, u64 *ol, u64 *oh, u32 cap) {
    u32 n = 0; u64 x = lo;
    while (x < hi) {
        int inK = 0, inA = 0; u64 nxt = hi;
        for (u32 i = 0; i < nk; i++) { if (kl[i] <= x && x < kh[i]) { inK = 1; if (kh[i] < nxt) nxt = kh[i]; } else if (kl[i] > x && kl[i] < nxt) nxt = kl[i]; }
        for (u32 i = 0; i < na; i++) { if (al[i] <= x && x < ah[i]) { inA = 1; if (ah[i] < nxt) nxt = ah[i]; } else if (al[i] > x && al[i] < nxt) nxt = al[i]; }
        int keep = !inK || inA;
        if (keep) { if (n && oh[n - 1] == x) oh[n - 1] = nxt; else if (n < cap) { ol[n] = x; oh[n] = nxt; n++; } else return ~0u; }
        x = nxt;
    }
    return n;
}
/* [lo, hi) minus the merged list (al, ah): the bytes not covered (for cuts / mispredictions) */
static u32 pt_minus(u64 lo, u64 hi, const u64 *al, const u64 *ah, u32 na, u64 *ol, u64 *oh, u32 cap) {
    u32 n = 0; u64 x = lo;
    for (u32 i = 0; i < na && x < hi; i++) { if (ah[i] <= x) continue; if (al[i] >= hi) break;
        if (al[i] > x) { if (n >= cap) return ~0u; ol[n] = x; oh[n] = al[i]; n++; } if (ah[i] > x) x = ah[i]; }
    if (x < hi) { if (n >= cap) return ~0u; ol[n] = x; oh[n] = hi; n++; }
    return n;
}
#endif
