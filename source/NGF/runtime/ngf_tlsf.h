/* ngf_tlsf.h - O(1) TLSF-style out-of-band offset allocator for NGF internal regions (w46_p2p3 milestone 4, P1CR_PLAN S3).
 *
 * C port of OffsetAllocator by Sebastian Aaltonen, github.com/sebbbi/OffsetAllocator commit 3610a7377088b1e8c8f1525f458c96038a4e6fc0
 * (MIT licence, notice below; copy in bench\agents\w46_p2p3\third_party\offsetallocator_3610a73\LICENSE, sha256 in third_party\MANIFEST.md).
 *
 *   MIT License
 *   Copyright (c) 2023 Sebastian Aaltonen
 *   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files
 *   (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify,
 *   merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is
 *   furnished to do so, subject to the following conditions:
 *   The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 *   MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
 *   FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 *   CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * Differences from upstream (all ours, documented here):
 *  - plain C, no CRT, no heap: the caller passes node storage (tlsf_storage_bytes(max_nodes)); nothing is allocated here.
 *  - sizes / offsets are in caller-chosen UNITS (u32): e.g. 256 B units cover 1 TB, 4 KB units 16 TB. Byte conversion is the caller's.
 *  - tlsf_alloc takes a power-of-two alignment (in units); the front pad is split off as a FREE node (no waste), not kept in the allocation.
 *  - optional exact-fit fallback (TLSF_F_EXACT): when the O(1) good-fit search finds nothing, scan the one round-down bin of the request
 *    (bounded by TLSF_EXACT_SCAN nodes) for a node that still fits. Upstream fails such requests (bin rounding, up to 12.5%).
 *  - guard for requests >= 2^31 units / top-bin overflow (upstream shifts by 32: undefined behaviour).
 *  - node "live" bit + tlsf_check() full consistency walk (tests / debug only, O(nodes)); counters (allocs, frees, fails, merges).
 *  - the node free-list keeps upstream's rule: one node is always held in reserve, so max_nodes - 1 nodes are usable.
 *  - size 0 is treated as 1 (upstream creates a zero-size used node).
 * Not thread-safe: callers serialise (NGF: under c5_lock). Not wired into ngf_mem.c (P1 owner decides).
 */
#ifndef NGF_TLSF_H
#define NGF_TLSF_H

#define TLSF_NONE        0xffffffffu
#define TLSF_TOP_BINS    32u
#define TLSF_LEAF_BINS   (TLSF_TOP_BINS * 8u)
#define TLSF_F_EXACT     1u            /* flags for tlsf_init */
#define TLSF_EXACT_SCAN  64u           /* bound of the exact-fit fallback scan */

typedef struct TlsfNode {
    unsigned int off, size;            /* units */
    unsigned int bin_prev, bin_next;   /* free-bin list (free nodes only) */
    unsigned int nb_prev, nb_next;     /* address neighbours (live nodes) */
    unsigned int flags;                /* bit0 used, bit1 live */
    unsigned int pad_;
} TlsfNode;

typedef struct TlsfStats {
    unsigned long long allocs, frees, fails, fails_nodes, merges, exact_hits, pad_splits;
    unsigned int live_allocs, live_allocs_hw, used_units, used_units_hw;
} TlsfStats;

typedef struct Tlsf {
    unsigned int size, max_nodes, free_units, flags;
    unsigned int used_top;
    unsigned char used_leaf[TLSF_TOP_BINS];
    unsigned int bin_head[TLSF_LEAF_BINS];
    TlsfNode *nodes;
    unsigned int *free_stack;
    unsigned int free_top;             /* index of the top free-stack entry */
    TlsfStats st;
} Tlsf;

typedef struct TlsfAlloc { unsigned int off, h; } TlsfAlloc;   /* off = TLSF_NONE on failure; h = handle for tlsf_free */

/* storage for max_nodes nodes (8-byte aligned). max_nodes >= 2. */
static inline unsigned long long tlsf_storage_bytes(unsigned int max_nodes) { return (unsigned long long)max_nodes * (sizeof(TlsfNode) + 4u); }

int          tlsf_init(Tlsf *t, unsigned int size_units, unsigned int max_nodes, void *storage, unsigned long long storage_bytes, unsigned int flags);
void         tlsf_reset(Tlsf *t);                             /* whole range free again; all handles invalid */
TlsfAlloc    tlsf_alloc(Tlsf *t, unsigned int size_units, unsigned int align_units);   /* align: power of two, 0 or 1 = none */
int          tlsf_free(Tlsf *t, unsigned int h);              /* 0 ok, -1 bad / double free (counted, nothing changed) */
unsigned int tlsf_alloc_size(const Tlsf *t, unsigned int h);
unsigned int tlsf_largest_free(const Tlsf *t);                /* lower bound: round-down size of the largest non-empty bin */
unsigned int tlsf_largest_free_exact(const Tlsf *t);          /* exact, O(nodes in the top bin) */
unsigned int tlsf_free_units(const Tlsf *t);
int          tlsf_check(const Tlsf *t, char *why, unsigned int why_n);   /* 0 ok; O(nodes); tests / debug */

/* size-class helpers (exposed for tests) */
unsigned int tlsf_bin_round_up(unsigned int size);
unsigned int tlsf_bin_round_down(unsigned int size);
unsigned int tlsf_bin_to_size(unsigned int bin);

#endif
