/* ngf_tlsf.c - C port of OffsetAllocator (c) 2023 Sebastian Aaltonen, MIT licence (full notice + list of our changes in ngf_tlsf.h).
 * w46_p2p3 milestone 4. No CRT, no heap, no globals: everything lives in the caller's Tlsf + storage. Not thread-safe. */
#include "ngf_tlsf.h"

#define NT_USED 1u
#define NT_LIVE 2u
#define NT_MANT_BITS 3u
#define NT_MANT_VAL  (1u << NT_MANT_BITS)
#define NT_MANT_MASK (NT_MANT_VAL - 1u)

static inline unsigned int nt_clz(unsigned int v) { return (unsigned int)__builtin_clz(v); }   /* v != 0 */
static inline unsigned int nt_ctz(unsigned int v) { return (unsigned int)__builtin_ctz(v); }   /* v != 0 */

/* SmallFloat: 3-bit mantissa + exponent bins (upstream SmallFloat::uintToFloatRoundUp / RoundDown / floatToUint) */
unsigned int tlsf_bin_round_up(unsigned int size)
{
    unsigned int e = 0, m;
    if (size < NT_MANT_VAL) m = size;
    else {
        unsigned int hb = 31u - nt_clz(size), ms = hb - NT_MANT_BITS;
        e = ms + 1u; m = (size >> ms) & NT_MANT_MASK;
        if (size & ((1u << ms) - 1u)) m++;
    }
    return (e << NT_MANT_BITS) + m;   /* + lets a mantissa round-up carry into the exponent */
}
unsigned int tlsf_bin_round_down(unsigned int size)
{
    unsigned int e = 0, m;
    if (size < NT_MANT_VAL) m = size;
    else {
        unsigned int hb = 31u - nt_clz(size), ms = hb - NT_MANT_BITS;
        e = ms + 1u; m = (size >> ms) & NT_MANT_MASK;
    }
    return (e << NT_MANT_BITS) | m;
}
unsigned int tlsf_bin_to_size(unsigned int bin)
{
    unsigned int e = bin >> NT_MANT_BITS, m = bin & NT_MANT_MASK;
    return e == 0 ? m : (m | NT_MANT_VAL) << (e - 1u);
}

static inline unsigned int nt_lowest_after(unsigned int mask, unsigned int start)
{
    if (start >= 32u) return TLSF_NONE;                 /* upstream: 1 << 32 (undefined) */
    unsigned int bits = mask & ~((1u << start) - 1u);
    return bits ? nt_ctz(bits) : TLSF_NONE;
}

static inline unsigned int nt_pop(Tlsf *t) { return t->free_stack[t->free_top--]; }
static inline void nt_push(Tlsf *t, unsigned int i) { t->free_stack[++t->free_top] = i; t->nodes[i].flags = 0; }

/* take a node from the free stack, make it a FREE live node [off, off+size) at the head of its bin; neighbours left unset */
static unsigned int nt_insert_bin(Tlsf *t, unsigned int size, unsigned int off)
{
    unsigned int bin = tlsf_bin_round_down(size), top = bin >> 3, leaf = bin & 7u;
    if (t->bin_head[bin] == TLSF_NONE) { t->used_leaf[top] |= (unsigned char)(1u << leaf); t->used_top |= 1u << top; }
    unsigned int head = t->bin_head[bin], i = nt_pop(t);
    TlsfNode *n = &t->nodes[i];
    n->off = off; n->size = size; n->bin_prev = TLSF_NONE; n->bin_next = head; n->nb_prev = TLSF_NONE; n->nb_next = TLSF_NONE; n->flags = NT_LIVE;
    if (head != TLSF_NONE) t->nodes[head].bin_prev = i;
    t->bin_head[bin] = i;
    t->free_units += size;
    return i;
}

/* unlink a FREE node from its bin list (node stays live; caller decides) */
static void nt_unlink_bin(Tlsf *t, unsigned int i)
{
    TlsfNode *n = &t->nodes[i];
    if (n->bin_prev != TLSF_NONE) {
        t->nodes[n->bin_prev].bin_next = n->bin_next;
        if (n->bin_next != TLSF_NONE) t->nodes[n->bin_next].bin_prev = n->bin_prev;
    } else {
        unsigned int bin = tlsf_bin_round_down(n->size), top = bin >> 3, leaf = bin & 7u;
        t->bin_head[bin] = n->bin_next;
        if (n->bin_next != TLSF_NONE) t->nodes[n->bin_next].bin_prev = TLSF_NONE;
        if (t->bin_head[bin] == TLSF_NONE) {
            t->used_leaf[top] &= (unsigned char)~(1u << leaf);
            if (t->used_leaf[top] == 0) t->used_top &= ~(1u << top);
        }
    }
    n->bin_prev = n->bin_next = TLSF_NONE;
    t->free_units -= n->size;
}

void tlsf_reset(Tlsf *t)
{
    t->free_units = 0; t->used_top = 0;
    for (unsigned int i = 0; i < TLSF_TOP_BINS; i++) t->used_leaf[i] = 0;
    for (unsigned int i = 0; i < TLSF_LEAF_BINS; i++) t->bin_head[i] = TLSF_NONE;
    for (unsigned int i = 0; i < t->max_nodes; i++) { t->free_stack[i] = t->max_nodes - i - 1u; t->nodes[i].flags = 0; }
    t->free_top = t->max_nodes - 1u;                    /* stack is LIFO: node 0 pops first */
    nt_insert_bin(t, t->size, 0);                       /* whole range = one free node */
    TlsfStats z = {0}; t->st = z;
}

int tlsf_init(Tlsf *t, unsigned int size_units, unsigned int max_nodes, void *storage, unsigned long long storage_bytes, unsigned int flags)
{
    if (!t || !storage || size_units == 0 || max_nodes < 4 || storage_bytes < tlsf_storage_bytes(max_nodes)) return -1;
    if (((unsigned long long)storage & 7u) != 0) return -1;
    t->size = size_units; t->max_nodes = max_nodes; t->flags = flags;
    t->nodes = (TlsfNode *)storage;
    t->free_stack = (unsigned int *)((char *)storage + (unsigned long long)max_nodes * sizeof(TlsfNode));
    tlsf_reset(t);
    return 0;
}

static inline unsigned int nt_fits(const TlsfNode *n, unsigned int size, unsigned int align)
{
    unsigned long long a = ((unsigned long long)n->off + align - 1u) & ~(unsigned long long)(align - 1u);
    return a + size <= (unsigned long long)n->off + n->size;
}

TlsfAlloc tlsf_alloc(Tlsf *t, unsigned int size, unsigned int align)
{
    TlsfAlloc r = { TLSF_NONE, TLSF_NONE };
    if (size == 0) size = 1;
    if (align <= 1) align = 1;
    if (align & (align - 1u)) { t->st.fails++; return r; }
    unsigned long long need64 = (unsigned long long)size + align - 1u;   /* worst-case front pad */
    if (need64 > 0xffffffffull) { t->st.fails++; return r; }
    unsigned int need = (unsigned int)need64;
    if (t->free_top < 2u) { t->st.fails++; t->st.fails_nodes++; return r; }   /* pad + remainder may need 2 nodes */

    unsigned int i = TLSF_NONE;
    unsigned int min_bin = tlsf_bin_round_up(need), min_top = min_bin >> 3, min_leaf = min_bin & 7u, top = min_top, leaf = TLSF_NONE;
    if (min_top < TLSF_TOP_BINS) {
        if (t->used_top & (1u << top)) leaf = nt_lowest_after(t->used_leaf[top], min_leaf);
        if (leaf == TLSF_NONE) {
            top = nt_lowest_after(t->used_top, min_top + 1u);
            if (top != TLSF_NONE) leaf = nt_ctz(t->used_leaf[top]);
        }
        if (leaf != TLSF_NONE && top != TLSF_NONE) i = t->bin_head[(top << 3) | leaf];
    }
    if (i == TLSF_NONE && (t->flags & TLSF_F_EXACT)) {
        /* bounded exact-fit fallback: bins that may hold a fitting node but are below the guaranteed-fit bin */
        unsigned int scanned = 0, b0 = tlsf_bin_round_down(size), b1 = min_bin < TLSF_LEAF_BINS ? min_bin : TLSF_LEAF_BINS;
        for (unsigned int b = b0; b < b1 && i == TLSF_NONE && scanned < TLSF_EXACT_SCAN; b++)
            for (unsigned int k = t->bin_head[b]; k != TLSF_NONE && scanned < TLSF_EXACT_SCAN; k = t->nodes[k].bin_next, scanned++)
                if (nt_fits(&t->nodes[k], size, align)) { i = k; break; }
        if (i != TLSF_NONE) t->st.exact_hits++;
    }
    if (i == TLSF_NONE) { t->st.fails++; return r; }

    nt_unlink_bin(t, i);
    TlsfNode *n = &t->nodes[i];
    unsigned int pad = (unsigned int)((((unsigned long long)n->off + align - 1u) & ~(unsigned long long)(align - 1u)) - n->off);
    if (pad) {   /* split the front pad off as a free node; its left neighbour is used (no two adjacent free nodes) */
        unsigned int p = nt_insert_bin(t, pad, n->off);
        n = &t->nodes[i];
        t->nodes[p].nb_prev = n->nb_prev; t->nodes[p].nb_next = i;
        if (n->nb_prev != TLSF_NONE) t->nodes[n->nb_prev].nb_next = p;
        n->nb_prev = p; n->off += pad; n->size -= pad;
        t->st.pad_splits++;
    }
    unsigned int rem = n->size - size;
    if (rem) {
        unsigned int q = nt_insert_bin(t, rem, n->off + size);
        n = &t->nodes[i];
        t->nodes[q].nb_prev = i; t->nodes[q].nb_next = n->nb_next;
        if (n->nb_next != TLSF_NONE) t->nodes[n->nb_next].nb_prev = q;
        n->nb_next = q;
    }
    n->size = size; n->flags = NT_LIVE | NT_USED;
    t->st.allocs++; t->st.live_allocs++; t->st.used_units += size;
    if (t->st.live_allocs > t->st.live_allocs_hw) t->st.live_allocs_hw = t->st.live_allocs;
    if (t->st.used_units > t->st.used_units_hw) t->st.used_units_hw = t->st.used_units;
    r.off = n->off; r.h = i;
    return r;
}

/* removes a FREE neighbour completely (bin + node returned to the stack) */
static void nt_drop_free(Tlsf *t, unsigned int i) { nt_unlink_bin(t, i); nt_push(t, i); }

int tlsf_free(Tlsf *t, unsigned int h)
{
    if (h >= t->max_nodes || (t->nodes[h].flags & (NT_LIVE | NT_USED)) != (NT_LIVE | NT_USED)) { t->st.fails++; return -1; }
    TlsfNode *n = &t->nodes[h];
    unsigned int off = n->off, size = n->size, used = n->size;
    if (n->nb_prev != TLSF_NONE && !(t->nodes[n->nb_prev].flags & NT_USED)) {
        unsigned int p = n->nb_prev;
        off = t->nodes[p].off; size += t->nodes[p].size;
        n->nb_prev = t->nodes[p].nb_prev;
        nt_drop_free(t, p); t->st.merges++;
    }
    if (n->nb_next != TLSF_NONE && !(t->nodes[n->nb_next].flags & NT_USED)) {
        unsigned int q = n->nb_next;
        size += t->nodes[q].size;
        n->nb_next = t->nodes[q].nb_next;
        nt_drop_free(t, q); t->st.merges++;
    }
    unsigned int nb_next = n->nb_next, nb_prev = n->nb_prev;
    nt_push(t, h);
    unsigned int c = nt_insert_bin(t, size, off);
    t->nodes[c].nb_next = nb_next; t->nodes[c].nb_prev = nb_prev;
    if (nb_next != TLSF_NONE) t->nodes[nb_next].nb_prev = c;
    if (nb_prev != TLSF_NONE) t->nodes[nb_prev].nb_next = c;
    t->st.frees++; t->st.live_allocs--; t->st.used_units -= used;
    return 0;
}

unsigned int tlsf_alloc_size(const Tlsf *t, unsigned int h)
{
    if (h >= t->max_nodes || (t->nodes[h].flags & (NT_LIVE | NT_USED)) != (NT_LIVE | NT_USED)) return 0;
    return t->nodes[h].size;
}

unsigned int tlsf_free_units(const Tlsf *t) { return t->free_units; }

unsigned int tlsf_largest_free(const Tlsf *t)
{
    if (!t->used_top) return 0;
    unsigned int top = 31u - nt_clz(t->used_top), leaf = 31u - nt_clz(t->used_leaf[top]);
    return tlsf_bin_to_size((top << 3) | leaf);
}

unsigned int tlsf_largest_free_exact(const Tlsf *t)
{
    if (!t->used_top) return 0;
    unsigned int top = 31u - nt_clz(t->used_top), leaf = 31u - nt_clz(t->used_leaf[top]), best = 0;
    for (unsigned int k = t->bin_head[(top << 3) | leaf]; k != TLSF_NONE; k = t->nodes[k].bin_next)
        if (t->nodes[k].size > best) best = t->nodes[k].size;
    return best;
}

static int nt_bad(char *why, unsigned int n, const char *s)
{
    if (why && n) { unsigned int i = 0; for (; s[i] && i + 1 < n; i++) why[i] = s[i]; why[i] = 0; }
    return -1;
}

int tlsf_check(const Tlsf *t, char *why, unsigned int why_n)
{
    unsigned int live = 0, heads = 0, head = TLSF_NONE;
    unsigned long long free_sum = 0, in_bins = 0;
    for (unsigned int i = 0; i < t->max_nodes; i++) {
        const TlsfNode *n = &t->nodes[i];
        if (!(n->flags & NT_LIVE)) continue;
        live++;
        if (!(n->flags & NT_USED)) free_sum += n->size;
        if (n->nb_prev == TLSF_NONE) { heads++; head = i; }
        if (n->size == 0) return nt_bad(why, why_n, "zero-size node");
    }
    if (live + t->free_top + 1u != t->max_nodes) return nt_bad(why, why_n, "node count: live + free stack != max_nodes");
    if (heads != 1) return nt_bad(why, why_n, "neighbour list: not exactly one head");
    if (free_sum != t->free_units) return nt_bad(why, why_n, "free_units != sum of free nodes");
    unsigned long long expect = 0; unsigned int walked = 0, prev = TLSF_NONE, prev_free = 0;
    for (unsigned int k = head; k != TLSF_NONE; k = t->nodes[k].nb_next) {
        const TlsfNode *n = &t->nodes[k];
        if (!(n->flags & NT_LIVE)) return nt_bad(why, why_n, "neighbour list reaches a dead node");
        if (n->off != expect) return nt_bad(why, why_n, "neighbour list: gap or overlap");
        if (n->nb_prev != prev) return nt_bad(why, why_n, "neighbour list: back link wrong");
        unsigned int is_free = !(n->flags & NT_USED);
        if (is_free && prev_free) return nt_bad(why, why_n, "two adjacent free nodes (missed merge)");
        prev_free = is_free; expect += n->size; prev = k;
        if (++walked > live) return nt_bad(why, why_n, "neighbour list: cycle");
    }
    if (walked != live) return nt_bad(why, why_n, "neighbour list does not reach every live node");
    if (expect != t->size) return nt_bad(why, why_n, "neighbour list does not cover the range");
    for (unsigned int b = 0; b < TLSF_LEAF_BINS; b++) {
        unsigned int top = b >> 3, leaf = b & 7u, has = t->bin_head[b] != TLSF_NONE;
        if (has != !!(t->used_leaf[top] & (1u << leaf))) return nt_bad(why, why_n, "leaf mask disagrees with bin list");
        unsigned int p = TLSF_NONE;
        for (unsigned int k = t->bin_head[b]; k != TLSF_NONE; k = t->nodes[k].bin_next) {
            const TlsfNode *n = &t->nodes[k];
            if ((n->flags & (NT_LIVE | NT_USED)) != NT_LIVE) return nt_bad(why, why_n, "bin holds a used or dead node");
            if (tlsf_bin_round_down(n->size) != b) return nt_bad(why, why_n, "node in the wrong bin");
            if (n->bin_prev != p) return nt_bad(why, why_n, "bin list back link wrong");
            in_bins += n->size; p = k;
        }
    }
    for (unsigned int top = 0; top < TLSF_TOP_BINS; top++)
        if (!!(t->used_top & (1u << top)) != !!t->used_leaf[top]) return nt_bad(why, why_n, "top mask disagrees with leaf masks");
    if (in_bins != free_sum) return nt_bad(why, why_n, "free node missing from the bins");
    return 0;
}
