/* ngf_retire_udr.c - w46 M7 item 5 (5 Dec 2026): udr's VK_OBJECT releases (--udr-vma, dev, OFF) through the P1 release module
   ngf_retire.c (w60_256; contract NGF_RETIRE_DESIGN.md), replacing the local stand-in renderer\udr_retire_standin.h (deleted).
   CLASS A native code: no PS4 state, no command words, nothing from E6. Included at the end of ngf_s4.c (after ngf_mem.c, which
   includes ngf_retire.c); also compiled by the udr host tests with a small shim (tests\retire_udr_shim.h).
   - Clock: the module's (contract s1): nr_serial_done = udr_marker_done (fence-backed NGF marker), next = emitted marker + 1. A
     resource destroyed now is released once the NGF marker emitted after its destroy completes; udr executes the stream in order, so
     every use recorded before the destroy is in a submission at or before that marker (conservative: g_nm_xser read on udr's backend
     thread is >= the marker that followed the destroy in the stream).
   - Active only when the module is on AND the kind is listed: --ngf-retire --ngf-retire-kinds vk (plus --udr-vma). Otherwise udr gets
     no ops and keeps its own dead list (freed after the submission completes): never an early free, only later reuse.
   - Threads: udr's tables (rt_res, free list) are single-threaded (backend thread). The kind's lock callback admits only udr's own
     poll (rtu_poll on the backend thread); every other poller (the submit-thread nr_retire_poll) is refused and counted as pollskip by
     the module - so udr_retire_free never runs beside udr.
   - Cap: nr_retire may wait (bounded, contract rule 2: never for a serial not yet emitted) - udr's backend holds no runtime lock.
     A refusal (cap / hard) returns 0: udr moves the resource back and uses its dead list (counted rt_refused + the module's hard).
   - Destroy (device idle): poll, unbind (free_cb 0: later items counted only), udr frees the rest itself. */
static volatile u32 g_rtu_poller;   /* thread id of the running rtu_poll (0 = none) */
static int rtu_lock(int on) { return on ? __atomic_load_n(&g_rtu_poller, __ATOMIC_ACQUIRE) == (u32)GetCurrentThreadId() : 1; }
static int rtu_retire(udr_u64 a, udr_u64 b) { return nr_retire(NR_VK_OBJECT, a, b, nr_serial_next()); }
static udr_u32 rtu_poll(void) {
    __atomic_store_n(&g_rtu_poller, (u32)GetCurrentThreadId(), __ATOMIC_RELEASE);
    u32 n = nr_poll_kind(NR_VK_OBJECT, ~0u);
    __atomic_store_n(&g_rtu_poller, 0, __ATOMIC_RELEASE);
    return n;
}
static void rtu_stats(udr_u64 *enq, udr_u64 *rel, udr_u64 *hw, udr_u64 *waits, udr_u64 *to, udr_u64 *ooo, udr_u64 *hard) {
    const NrKind *K = &g_nr_k[NR_VK_OBJECT]; const NrWait *W = &g_nr_wt[NR_VK_OBJECT];
    *enq = K->enq; *rel = K->rel; *hw = K->hw; *waits = W->n; *to = W->to; *ooo = K->ooo; *hard = K->hard;
}
static void rtu_unbind(void) { nr_retire_kind(NR_VK_OBJECT, "VK_OBJECT (udr VMA, context closed)", 0, rtu_lock); }
static const UdrRetireOps g_rtu_ops = {rtu_retire, rtu_poll, rtu_stats, rtu_unbind};
static const UdrRetireOps *ngf_rtu_ops(void) {   /* ngf_res.c, before udr_create with --udr-vma */
    if (!nr_kind_on(NR_VK_OBJECT)) return 0;
    nr_retire_kind(NR_VK_OBJECT, "VK_OBJECT (udr VMA)", udr_retire_free, rtu_lock);
    return &g_rtu_ops;
}
