/* ngf_only.c - w46 M9 (NGF_ONLY_PLAN M9, ROADMAP_v060 0.18 R4): the E6-off switch --ngf-only. Development only, default OFF.
 * Included by e5_gpu.c before the PM4 front end. NOT RUN IN THE GAME until P1c-R passes (it implies M10 / M11; first runs = short
 * fail-fast rungs, R5). CLASS C: the E6-skip branches and this switch disappear with E6 (in P4 the NGF path is the only path).
 * With --ngf-only:
 *   - sceVideoOutOpen does not start E6's renderer (vkr_init) or its pipeline preparation; NGF's device presents into the game window
 *     (ngf_res.c nr_vk_start, the P3 present path);
 *   - sceGnmSubmitCommandBuffers / SubmitAndFlip / RequestFlip do not queue (aq_put) or run (submit_impl) E6's command processor;
 *   - the flip does not call E6's present (vkr_flip): NGF presents the frame it executed (ngf_c5.c c5_pwin_present);
 *   - FAIL-FAST (exit 78, never silent): any entry into vkr_init, vkr_flip, pm4_parse, submit_impl or aq_put; a read of E6 state on the
 *     NGF path (audit N2: vk_early_vram / g_sim_vram, heap watch, g_opt_halloween); a flip after the NGF frame window (continuous NGF
 *     execution = M10 / M11); missing prerequisites at start.
 *   - PROOF (R4): every guarded entry counts before it stops the run, so a run that reaches its end printed
 *     "NGF-only R4 proof: ... all 0" - vkr_init / pm4_parse / vkr_flip never ran. */
static int g_ngf_only;
enum { NO_VKR_INIT, NO_VKR_FLIP, NO_PM4_PARSE, NO_SUBMIT_IMPL, NO_AQ_PUT, NO_E6_STATE, NO_NO_FRAME, NO_PREREQ, NO_CQ_DOORBELL, NO_N };
static const char *const g_no_name[NO_N] = {"vkr_init (E6 renderer start)", "vkr_flip (E6 present)", "pm4_parse (PM4 command parsing)", "submit_impl (E6 command processor)",
    "aq_put (E6 submission queue)", "E6 state read on the NGF path (audit N2)", "flip without an NGF frame (after the NGF frame window: needs --ngf-s3)", "missing prerequisite",
    "compute-queue doorbell (sceGnmDingDong): no native compute-queue path"};
static volatile u64 g_no_hit[NO_N]; static volatile u32 g_no_tripped;
static u64 g_no_flips_pre;   /* flips before the NGF frame window (nothing rendered; counted, not a failure) */
static void ngf_only_trip(int k, const char *detail) {
    __atomic_add_fetch(&g_no_hit[k], 1, __ATOMIC_ACQ_REL);
    if (__atomic_exchange_n(&g_no_tripped, 1, __ATOMIC_ACQ_REL)) { for (;;) plat_sleep_ms(1000); }   /* one report; other threads wait for the exit */
    say("\n*** NGF-ONLY FAIL-FAST (--ngf-only, R4): "); say(g_no_name[k]); if (detail) { say(": "); say(detail); }
    say("\n*** the run is INVALID as an NGF-only run - exit code 78 (a gate failure, not a crash)\n>>> stopping: ngf-only fail-fast\n");
    plat_exit(78);
}
static void ngf_only_start(void); static void ngf_only_report(void);   /* ngf_only_chk.c (end of ngf_c5.c: every NGF flag is declared there) */
/* w46 milestone 3, item 2 (M12 compute doorbells; NOTES 5 Dec "COMPUTE DOORBELLS"): the game rang 0 compute-queue doorbells in all 12
   measured scenes (N22: book, cave, ch1, chair, menu_ep, pro_early, pro_lodge, stranger; N29: ep2, ep6, ep9, ep10; E6 counter "compute
   doorbells"), and every frame is one SubmitAndFlip (submits == flips). The doorbell's arguments are only (queue, ring write position):
   the work itself is in the ring's command words, which NGF never reads (ROADMAP 0.10-0.12). A native path would be an argument hook on
   the library function that queues a dispatch buffer (P2_DESIGN 2.1), approved only where S0 proves the need (ruling s10.2) - S0
   proves the opposite. So under --ngf-only a doorbell is a loud, distinct fail-fast (never E6's pm4_parse, never silent). */
static volatile u64 g_no_cq_maps, g_no_cq_bells;
static void ngf_cq_map_note(u32 pipe, u32 queue) { (void)pipe; (void)queue; __atomic_add_fetch(&g_no_cq_maps, 1, __ATOMIC_RELAXED); }
static void ngf_cq_doorbell(u32 vq, u32 next) {
    (void)vq; (void)next; __atomic_add_fetch(&g_no_cq_bells, 1, __ATOMIC_RELAXED);
    ngf_only_trip(NO_CQ_DOORBELL, "S0 measured 0 doorbells in 12 scenes; a native path needs an argument hook on the library's queue-submit entry + a user ruling (s10.2) - the ring's words are never read");
}
/* w46 M6 item 4 (dep 4, bookkeeping part; audit N10 / C3 / N2; --ngf-cq-native, dev, default OFF, honoured only with --ngf-only):
   sceGnmMapComputeQueue / UnmapComputeQueue / DingDong keep their queue table here instead of e5_gpu.c's g_cq (the E6 command
   processor's table, which also holds the ring pointer that E6's pm4_parse reads). This table keeps only (pipe, queue, rptr, used):
   the ring address and size are NOT stored, so nothing on the NGF path can read the ring. Same results as the old table: the first
   free slot of 64, id = slot + 1, *rptr = 0 at map, 0x80D17000 when all 64 are in use, unmap of 1..64 frees the slot, a doorbell on an
   id that is not mapped is ignored. A doorbell on a mapped queue is still the R4 fail-fast (ngf_cq_doorbell). No PM4 is read,
   produced or translated here; no register write. (tests\cq_native_host_test.py compares it with the old table.) */
static int g_ngf_cq_native;
typedef struct { u32 *rptr; u32 pipe, queue; int used; } NgfCq;
static NgfCq g_ngf_cq[64];
static int ngf_cq_map(u32 pipe, u32 queue, u32 *rptr) {
    for (int i = 0; i < 64; i++) if (!g_ngf_cq[i].used) {
        g_ngf_cq[i].used = 1; g_ngf_cq[i].pipe = pipe; g_ngf_cq[i].queue = queue; g_ngf_cq[i].rptr = rptr;
        if (rptr) *rptr = 0;
        return i + 1;
    }
    return (int)0x80D17000;
}
static void ngf_cq_unmap(u32 vq) { if (vq >= 1 && vq <= 64) g_ngf_cq[vq - 1].used = 0; }
static int ngf_cq_mapped(u32 vq) { return vq >= 1 && vq <= 64 && g_ngf_cq[vq - 1].used; }
