/* ngf_retire.c - w60_256 (P1 implementer, NGF_RETIRE_DESIGN.md = the binding contract; brief NGF_RETIRE_IMPL.md): the shared
   GPU-completion release module. CLASS A native code: one clock (the NGF completion serial = udr_marker_done, fence-backed), per-kind
   FIFO rings of {serial, a, b}; an item is handed to its kind's free callback only once the completed serial >= its serial
   (rule 1: nothing reused before done). No PS4 state, no command words, nothing from E6. Included by ngf_mem.c (needs g_nm_xser,
   g_nr_vk, udr_marker_done, plat_ticks / plat_sleep_ms, say).
   Dev options (OFF): --ngf-retire turns the module on (counters, submit-thread poll); --ngf-retire-kinds <list> (comma separated:
   span, circ, bulk, slab, bias, staging, vk, wb, test) switches kinds over one by one. w60_257: SPAN_SLOT has a user (ngf_mem.c
   --ngf-mem-capfix turns the module and that kind on itself; kept-region slots released by completion serial). In w60_256 NO real kind was migrated: only the
   TEST kind (host tests) enqueues; WB_PIECE is the R31 drain-style kind (--ngf-mem-wbupto, ngf_mem.c nm_wb_drain_upto: its items stay
   in the write-back FIFO, which is already ordered by serial; this module gives it the clock, the counters and the bounded wait).

   DESIGN NOTE (the contract's two open questions, settled here):
   (1) Per-kind ring vs one global queue. Measured (retire\nr_test.c 'bench', 8 kinds, 2^20 items, serials non-decreasing, release in
       batches of 256 as the submit-thread poll does; numbers in NOTES w60_256): per-kind rings and one global FIFO with a per-item kind
       dispatch cost the same order of magnitude per item (both O(1): serials are globally non-decreasing, so even one queue needs no
       heap). Per-kind rings are kept because (a) each kind's release takes its own region lock once per batch, not once per item
       (lock_cb), (b) a kind whose region lock is busy (lock_cb refuses) does not block every other kind (head-of-line), (c) counters,
       high-water and the cap are per kind (contract rule 5) and (d) each kind switches over separately (rule 6). Cost: NR_KINDS x
       one small header; rings are allocated on first use and grow by doubling (monitored) up to NR_CAP_MAX items.
   (2) CIRC_RANGE granularity under --ngf-s3. The module is serial-agnostic: an item carries whatever serial its caller records, so
       sub-frame granularity costs nothing here. Rule for the CIRC_RANGE migration: enqueue one item per (submission, contiguous range
       of the circular part taken for it) with that submission's serial (nr_serial_next() = the per-submit mark mk under --ngf-s3, the
       frame marker g_nm_xser + 1 otherwise); the circular tail then advances to the oldest range whose serial is not done. A per-frame
       item would hold every submit-time take of a frame until the frame's last submission completes (what R30 removed). Item count =
       submissions per frame (tens to a few hundred) -> far below the ring cap; not measured in the game yet (no S3 game run).
   Locking (contract rules 2 / 4): each kind has a leaf spin lock. free_cb runs with the kind lock held (order of release preserved);
   it may take only its own region lock, and if that region lock is c5_lock it must be given as lock_cb, which the poller takes
   BEFORE the kind lock (c5_lock -> kind lock; never the reverse). Pollers try-lock (a busy kind is skipped and counted). nr_retire
   may wait (bounded) at the cap: its caller holds NO lock; nr_retire_l is the variant for a caller that holds a lock: never waits,
   refuses at the cap (returns 0: the caller keeps the resource - never released early, never silently dropped; counted, GATE). */
enum { NR_SPAN_SLOT, NR_CIRC_RANGE, NR_BULK_BLOCK, NR_TABLE_SLAB, NR_BIAS_TABLE, NR_STAGING, NR_VK_OBJECT, NR_WB_PIECE, NR_TEST, NR_KINDS };
enum { NR_CAP0 = 1024, NR_CAP_MAX = 1 << 18, NR_CAP_WAIT_MS = 200, NR_POLL_SUBMIT = 1024 };
static const char *const g_nr_kn[NR_KINDS] = {"span", "circ", "bulk", "slab", "bias", "staging", "vk", "wb", "test"};
static const char *const g_nr_kd[NR_KINDS] = {"SPAN_SLOT", "CIRC_RANGE", "BULK_BLOCK", "TABLE_SLAB", "BIAS_TABLE", "STAGING", "VK_OBJECT", "WB_PIECE", "TEST"};
static const u32 g_nr_migrated = 1u << NR_SPAN_SLOT | 1u << NR_WB_PIECE | 1u << NR_TEST;   /* kinds with a user in this build (WB_PIECE: drain-style, R31; SPAN_SLOT: w60_257 --ngf-mem-capfix) */
typedef struct { u32 serial, pad; u64 a, b; } NrItem;
typedef struct {
    volatile int lk; const char *name; void (*free_cb)(u64 a, u64 b); int (*lock_cb)(int on);
    NrItem *q; u32 cap, h, t;   /* ring of cap (power of two) items, monotonic head / tail */
    u32 last;   /* serial of the newest item (out-of-order check) */
    volatile u64 enq, rel, ooo, grow, hard, capw, pollskip, hw;
} NrKind;
typedef struct { volatile u64 n, us, maxus, to, self; } NrWait;
static NrKind g_nr_k[NR_KINDS]; static NrWait g_nr_wt[NR_KINDS + 1];   /* [NR_KINDS] = nr_retire_wait (no kind) */
static int g_ngf_retire; static u32 g_nr_kinds;   /* --ngf-retire, --ngf-retire-kinds (bit per kind) */
static u64 g_nr_misuse;   /* nr_retire on a kind that is not on (refused, counted) */
static int g_nr_bad_list;   /* --ngf-retire-kinds named an unknown kind */
static int nr_kind_on(u32 k) { return g_ngf_retire && k < NR_KINDS && ((g_nr_kinds >> k) & 1u); }
static void nr_klock(NrKind *K) { while (__atomic_exchange_n(&K->lk, 1, __ATOMIC_ACQUIRE)) { while (__atomic_load_n(&K->lk, __ATOMIC_RELAXED)) __builtin_ia32_pause(); } }
static int nr_ktry(NrKind *K) { return !__atomic_exchange_n(&K->lk, 1, __ATOMIC_ACQUIRE); }
static void nr_kunlock(NrKind *K) { __atomic_store_n(&K->lk, 0, __ATOMIC_RELEASE); }
static void nr_max(volatile u64 *m, u64 v) { u64 o = __atomic_load_n(m, __ATOMIC_RELAXED); while (v > o && !__atomic_compare_exchange_n(m, &o, v, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) { } }
/* the clock (contract s1) */
static u32 nr_serial_done(void) { return udr_marker_done(g_nr_vk); }   /* acquire load (udr_vk.c: __atomic_load_n ACQUIRE, null-safe) */
static u32 nr_serial_emitted(void) { return __atomic_load_n(&g_nm_xser, __ATOMIC_ACQUIRE); }   /* markers already emitted (FLUSH + MARKER) */
static u32 nr_serial_next(void) { return nr_serial_emitted() + 1; }   /* the marker the current recording completes under (window frame) */
static int nr_done(u32 serial) { return (int)(nr_serial_done() - serial) >= 0; }   /* wrap-safe */
/* --ngf-retire-kinds a,b,c */
static void nr_parse_kinds(const char *s) {
    g_nr_kinds = 0;
    while (s && *s) { const char *e = s; while (*e && *e != ',') e++; u32 n = (u32)(e - s), k = 0;
        for (; k < NR_KINDS; k++) { const char *m = g_nr_kn[k]; u32 j = 0; while (j < n && m[j] && m[j] == s[j]) j++; if (j == n && !m[j]) break; }
        if (k < NR_KINDS) g_nr_kinds |= 1u << k; else g_nr_bad_list = 1;
        s = *e ? e + 1 : e; }
}
static void nr_retire_kind(u32 kind, const char *name, void (*free_cb)(u64 a, u64 b), int (*lock_cb)(int on)) {
    if (kind >= NR_KINDS) return; NrKind *K = &g_nr_k[kind]; nr_klock(K); K->name = name; K->free_cb = free_cb; K->lock_cb = lock_cb; nr_kunlock(K);
}
static int nr_kgrow(NrKind *K) {   /* under the kind lock; 1 = room made */
    u32 nc = K->cap ? K->cap * 2 : NR_CAP0; if (nc > NR_CAP_MAX) return 0;
    NrItem *nq = (NrItem *)calloc(nc, sizeof(NrItem)); if (!nq) return 0;
    u32 n = K->h - K->t; for (u32 i = 0; i < n; i++) nq[i] = K->q[(K->t + i) & (K->cap - 1)];
    free(K->q); K->q = nq; K->cap = nc; K->t = 0; K->h = n; if (nc > NR_CAP0) K->grow++; return 1;
}
static void nr_put_l(NrKind *K, u64 a, u64 b, u32 serial) {   /* under the kind lock, room exists: FIFO, an older serial is inserted in order */
    u32 i = K->h;
    if (K->h != K->t && (int)(serial - K->last) < 0) { K->ooo++;
        while (i != K->t && (int)(serial - K->q[(i - 1) & (K->cap - 1)].serial) < 0) { K->q[i & (K->cap - 1)] = K->q[(i - 1) & (K->cap - 1)]; i--; } }
    else K->last = serial;
    NrItem *it = &K->q[i & (K->cap - 1)]; it->serial = serial; it->pad = 0; it->a = a; it->b = b; K->h++;
    K->enq++; if (K->h - K->t > K->hw) K->hw = K->h - K->t;
}
static int nr_wait_k(u32 slot, u32 serial, u32 max_ms) {   /* bounded wait for done >= serial; caller holds NO lock; counted */
    NrWait *W = &g_nr_wt[slot];
    if (nr_done(serial)) return 1;
    if ((int)(serial - nr_serial_emitted()) > 0) { __atomic_add_fetch(&W->self, 1, __ATOMIC_RELAXED); return 0; }   /* rule 2: not emitted yet - the waiting thread may have to submit it */
    u64 t0 = plat_ticks(), lim = plat_ticks_per_sec() * max_ms / 1000; int ok = 0;
    for (;;) { if (nr_done(serial)) { ok = 1; break; } if (plat_ticks() - t0 >= lim) break; plat_sleep_ms(1); }
    u64 us = (plat_ticks() - t0) * 1000000 / plat_ticks_per_sec();
    __atomic_add_fetch(&W->n, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&W->us, us, __ATOMIC_RELAXED); nr_max(&W->maxus, us); if (!ok) __atomic_add_fetch(&W->to, 1, __ATOMIC_RELAXED);
    return ok;
}
static int nr_retire_wait(u32 serial, u32 max_ms) { return nr_wait_k(NR_KINDS, serial, max_ms); }
static u32 nr_poll_k(u32 kind, u32 max_items, int held) {   /* releases due items of one kind in serial order; held = the caller holds the kind's region lock (lock_cb not taken) */
    NrKind *K = &g_nr_k[kind]; if (!max_items || __atomic_load_n(&K->h, __ATOMIC_RELAXED) == __atomic_load_n(&K->t, __ATOMIC_RELAXED)) return 0;
    u32 d = nr_serial_done(), n = 0; int lk = K->lock_cb && !held;
    if (lk && !K->lock_cb(1)) { K->pollskip++; return 0; }   /* (pollskip: benign race, diagnostic) */
    if (!nr_ktry(K)) { if (lk) K->lock_cb(0); __atomic_add_fetch(&K->pollskip, 1, __ATOMIC_RELAXED); return 0; }
    while (n < max_items && K->t != K->h && (int)(d - K->q[K->t & (K->cap - 1)].serial) >= 0) {
        NrItem it = K->q[K->t & (K->cap - 1)]; K->t++; if (K->free_cb) K->free_cb(it.a, it.b); K->rel++; n++; }
    nr_kunlock(K); if (lk) K->lock_cb(0);
    return n;
}
static u32 nr_poll_kind(u32 kind, u32 max_items) { return nr_poll_k(kind, max_items, 0); }
static u32 nr_retire_poll_l(u32 kind, u32 max_items) { return nr_kind_on(kind) ? nr_poll_k(kind, max_items, 1) : 0; }   /* w60_257: caller holds the kind's region lock (e.g. c5_lock for SPAN_SLOT) */
static int nr_head(u32 kind, u32 *serial) {   /* w60_257: 1 = items pending; *serial = the oldest one's serial */
    NrKind *K = &g_nr_k[kind]; int r = 0; nr_klock(K); if (K->h != K->t) { *serial = K->q[K->t & (K->cap - 1)].serial; r = 1; } nr_kunlock(K); return r; }
static u64 g_nr_clr[NR_KINDS];   /* w60_257: items dropped by a window restart (the owner reset the resources itself) */
static void nr_kind_clear(u32 kind) { NrKind *K = &g_nr_k[kind]; nr_klock(K); g_nr_clr[kind] += K->h - K->t; K->t = K->h; nr_kunlock(K); }
static u32 nr_retire_poll(u32 max_items) {   /* any thread; contract rule 3 (allocator on failure, submit thread per submission, S4 thread) */
    u32 n = 0; if (!g_ngf_retire) return 0;
    for (u32 k = 0; k < NR_KINDS && n < max_items; k++) if ((g_nr_kinds >> k) & 1u) n += nr_poll_kind(k, max_items - n);
    return n;
}
static int nr_enq(u32 kind, u64 a, u64 b, u32 serial, int may_wait) {
    if (!nr_kind_on(kind)) { __atomic_add_fetch(&g_nr_misuse, 1, __ATOMIC_RELAXED); return 0; }
    NrKind *K = &g_nr_k[kind];
    nr_klock(K);
    if (K->h - K->t >= K->cap && !nr_kgrow(K)) {   /* at the cap */
        K->capw++; u32 s0 = K->cap ? K->q[K->t & (K->cap - 1)].serial : nr_serial_done(); nr_kunlock(K);
        if (!may_wait || !K->cap) { __atomic_add_fetch(&K->hard, 1, __ATOMIC_RELAXED); return 0; }
        nr_wait_k(kind, s0, NR_CAP_WAIT_MS); nr_poll_kind(kind, ~0u);
        nr_klock(K); if (K->h - K->t >= K->cap && !nr_kgrow(K)) { K->hard++; nr_kunlock(K); return 0; } }
    nr_put_l(K, a, b, serial); nr_kunlock(K); return 1;
}
static int nr_retire(u32 kind, u64 a, u64 b, u32 serial) { return nr_enq(kind, a, b, serial, 1); }   /* caller holds no lock: may wait at the cap */
static int nr_retire_l(u32 kind, u64 a, u64 b, u32 serial) { return nr_enq(kind, a, b, serial, 0); }   /* caller holds a lock: never waits */
/* drain-style kinds (WB_PIECE): items live in the owner's own serial-ordered FIFO; counted here */
static void nr_note(u32 kind, u64 enq, u64 rel, u64 pending) { if (kind >= NR_KINDS) return; NrKind *K = &g_nr_k[kind];
    if (enq) __atomic_add_fetch(&K->enq, enq, __ATOMIC_RELAXED); if (rel) __atomic_add_fetch(&K->rel, rel, __ATOMIC_RELAXED); nr_max(&K->hw, pending); }
static u64 nr_hard(void) { u64 h = g_nr_misuse; for (u32 k = 0; k < NR_KINDS; k++) h += g_nr_k[k].hard; return h; }
static u64 nr_pending(void) { u64 p = 0; for (u32 k = 0; k < NR_KINDS; k++) p += g_nr_k[k].h - g_nr_k[k].t; return p; }
static void nr_soak(void) {   /* NMSOAK field (only with --ngf-retire) */
    u64 wn = 0; for (u32 k = 0; k <= NR_KINDS; k++) wn += g_nr_wt[k].n;
    say(" nr "); say_dec((i64)nr_pending()); say("/"); say_dec((i64)wn); say("/"); say_dec((i64)nr_hard());
}
static void nr_say_wait(const NrWait *W) {
    say(" waits "); say_dec((i64)W->n); say(" / "); say_dec((i64)(W->us / 1000)); say(" ms / max "); say_dec((i64)(W->maxus / 1000)); say(" ms / timeouts "); say_dec((i64)W->to);
    say(", own-serial waits refused "); say_dec((i64)W->self);
}
static void nr_report(void) {   /* exit report (nm_report) */
    say("    w60_256 retire (--ngf-retire "); say(g_ngf_retire ? "on" : "off"); say(", kinds");
    for (u32 k = 0; k < NR_KINDS; k++) if ((g_nr_kinds >> k) & 1u) { say(" "); say(g_nr_kn[k]); if (!((g_nr_migrated >> k) & 1u)) say("(not migrated in this build: ignored)"); }
    if (g_nr_bad_list) say(" UNKNOWN NAME IN --ngf-retire-kinds");
    say("): hard failures "); say_dec((i64)nr_hard()); say(" (refused enqueues of kinds that are off "); say_dec((i64)g_nr_misuse); say(")\n");
    for (u32 k = 0; k < NR_KINDS; k++) { NrKind *K = &g_nr_k[k]; if (!K->enq && !K->rel && !g_nr_wt[k].n && !((g_nr_kinds >> k) & 1u)) continue;
        say("      "); say(g_nr_kd[k]); if (K->name) { say(" ("); say(K->name); say(")"); }
        say(": enqueued "); say_dec((i64)K->enq); say(", released "); say_dec((i64)K->rel); say(", pending "); say_dec((i64)(K->h - K->t)); say(", high-water "); say_dec((i64)K->hw);
        say(", out-of-order "); say_dec((i64)K->ooo); say(", ring "); say_dec((i64)K->cap); say(" (grown "); say_dec((i64)K->grow); say(", cap "); say_dec((i64)NR_CAP_MAX);
        say("), at the cap "); say_dec((i64)K->capw); say(", hard failures "); say_dec((i64)K->hard); say(", polls skipped (busy) "); say_dec((i64)K->pollskip); say(","); nr_say_wait(&g_nr_wt[k]); say("\n"); }
    say("      nr_retire_wait (no kind):"); nr_say_wait(&g_nr_wt[NR_KINDS]); say(", completed serial "); say_dec((i64)nr_serial_done()); say(", emitted "); say_dec((i64)nr_serial_emitted()); say("\n");
}
static void nr_reset(void) {   /* host tests: a fresh window (rings kept allocated) */
    for (u32 k = 0; k < NR_KINDS; k++) { NrKind *K = &g_nr_k[k]; K->h = K->t = 0; K->last = 0; K->enq = K->rel = K->ooo = K->grow = K->hard = K->capw = K->pollskip = K->hw = 0; }
    for (u32 k = 0; k <= NR_KINDS; k++) { NrWait *W = &g_nr_wt[k]; W->n = W->us = W->maxus = W->to = W->self = 0; }
    g_nr_misuse = 0;
}
