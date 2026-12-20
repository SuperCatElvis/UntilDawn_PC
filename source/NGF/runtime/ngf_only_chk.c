/* ngf_only_chk.c - w46 M9 (--ngf-only, dev, OFF; class C): start checks and the R4 proof line. Included at the end of ngf_c5.c. */
/* start: everything --ngf-only needs, checked before the first frame (vo_open; ngf_c5_install - and so s3 / s4_install - ran at start-up) */
static void ngf_only_start(void) {
    if (!g_ngf_only) return;
    say("  NGF-ONLY (--ngf-only, development, NOT validated: R4 / R5 fail-fast rungs only): E6 renderer, command processor and present are not started\n");
    const char *miss = !g_ngf_res ? "--ngf-res" : !g_ngf_shaders ? "--ngf-shaders" : !g_ngf_desc ? "--ngf-desc" : !g_ngf_c5_frame ? "--ngf-c5-frame N (NGF's frame execution)" : !g_ngf_vo ? "--ngf-vo (NGF frame id)" : !g_nr_vk ? "NGF's Vulkan device" : !g_nr_pwin_on ? "NGF present into the game window" :
        !__atomic_load_n(&g_s3_on, __ATOMIC_ACQUIRE) ? "--ngf-s3 (continuous NGF execution, M10)" : !__atomic_load_n(&g_s4_on, __ATOMIC_ACQUIRE) ? "--ngf-s4 (NGF writes labels / data / flip state, M11)" : 0;   /* w46 milestone 3 */
    if (miss) ngf_only_trip(NO_PREREQ, miss);
    if (g_opt_halloween) ngf_only_trip(NO_E6_STATE, "--halloween-hunt (g_opt_halloween is E6 state, e6_state.c)");
    if (g_sim_vram) ngf_only_trip(NO_E6_STATE, "--sim-vram-gb (g_sim_vram is E6 state, e6_vk.c)");
    if (g_rnative) ngf_only_trip(NO_PREREQ, "--renderer native is the PM4 front end (e7_native.c)");
    if (g_opt_zero_decommit) ngf_only_trip(NO_PREREQ, "--zero-decommit (decommit + recommit zeroing is invisible to the OS write watch that NGF's memory journal reads; w46 M7 item 2, w36 hwnote ww_kernel_test)");
}
static void ngf_only_report(void) {
    if (!g_ngf_only) return;
    u64 any = 0; for (int k = 0; k < NO_N; k++) any |= g_no_hit[k];
    say("  NGF-only R4 proof: entries into vkr_init "); say_dec((i64)g_no_hit[NO_VKR_INIT]); say(", vkr_flip "); say_dec((i64)g_no_hit[NO_VKR_FLIP]); say(", pm4_parse "); say_dec((i64)g_no_hit[NO_PM4_PARSE]);
    say(", submit_impl "); say_dec((i64)g_no_hit[NO_SUBMIT_IMPL]); say(", aq_put "); say_dec((i64)g_no_hit[NO_AQ_PUT]); say(", E6 state reads "); say_dec((i64)g_no_hit[NO_E6_STATE]);
    say(", flips without an NGF frame "); say_dec((i64)g_no_hit[NO_NO_FRAME]); say(", compute doorbells "); say_dec((i64)g_no_hit[NO_CQ_DOORBELL]); say(any ? " - NOT PROVEN\n" : " - all 0: no E6 / emulation path ran\n");
    say("  NGF-only: flips before the NGF frame window (not rendered) "); say_dec((i64)g_no_flips_pre); say(", compute queues mapped "); say_dec((i64)g_no_cq_maps); say("\n");
    if (g_ngf_vo_native || g_ngf_cq_native) { say("  NGF-only M6 item 4 (dev): --ngf-vo-native "); say(g_ngf_vo_native ? "on" : "off"); say(", flips completed on video out's own lock "); say_dec((i64)g_vo_native_flips);
        say("; --ngf-cq-native "); say(g_ngf_cq_native ? "on (queue table in ngf_only.c, ring not kept)" : "off"); say("\n"); }
}
/* w46_m9_3 (coordinator 6 Dec, Q29): the fail-fast stop (ngf_mem.c w60_246, plat_exit 79) printed none of the w46 exit blocks; this runs them there (each one returns at once when its option is off). A run killed from outside (harness timeout) cannot print: the frame log's rows up to the last 64-flip batch stay on disk. */
static void w46_ff_reports(void) {
    say("  w46_m9_3 fail-fast: the w46 exit blocks follow (NGF-only R4 proof, S4, S3, NGF frame log)\n");
    SAY_ATOMIC(ngf_only_report()); SAY_ATOMIC(s4_report()); SAY_ATOMIC(s3_report()); SAY_ATOMIC(nfl_report());   /* w46_m9_5d: one write each */
}
