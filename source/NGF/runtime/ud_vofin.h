/* ud_vofin.h - w46_m9_3 (coordinator GO 6 Dec): the frame-limit exit is NOT run on the NGF S4 completion thread.
   Why: with --ngf-s4 the flip completes on S4's completion thread (s4_cb_flip -> do_flip -> do_flip_at). The frame-limit check at
   the end of do_flip_at called e5_finish there, and e5_finish never returns (exit reports, then plat_exit). No flip completed after
   it, so the game thread's next flip call waited its full 2000 ms and counted an S4 validation failure (Q28 a1 / a2).
   Now: on the completion thread (its id is set by s4_thread) the FIRST request starts a dedicated exit thread that runs the same
   e5_finish, and the completion thread returns at once and keeps completing flips during the exit; later requests return. Any other
   thread (every run without --ngf-s4, the window-closed path, crash reports) calls e5_finish directly, exactly as before. If the exit
   thread cannot start, the call falls back to the direct call (the old behaviour). e5_finish itself (its exit watchdog included) is
   unchanged, so the exit happens within the same watchdog limits. Header-only, so the host test (tests\vofin_host_test.c) runs it. */
#ifndef UD_VOFIN_H
#define UD_VOFIN_H
typedef void (*VoFinFn)(const char *why);
static volatile u32 g_vofin_cthr, g_vofin_req; static VoFinFn volatile g_vofin_fn; static const char *volatile g_vofin_why;
static volatile u64 g_vofin_handoffs, g_vofin_direct, g_vofin_repeat;
static void vofin_set_cthr(void) {   /* the S4 completion thread, at its start */
#ifdef _WIN32
    __atomic_store_n(&g_vofin_cthr, GetCurrentThreadId(), __ATOMIC_RELEASE);
#endif
}
#ifdef _WIN32
static WINAPI u32 vofin_thread(void *a) { (void)a; VoFinFn fn = __atomic_load_n(&g_vofin_fn, __ATOMIC_ACQUIRE); fn(g_vofin_why); return 0; }
#endif
/* 0 = called directly (returns only if fn returns), 1 = handed to the exit thread, 2 = already handed off (nothing done) */
static int vofin_call(VoFinFn fn, const char *why) {
#ifdef _WIN32
    u32 c = __atomic_load_n(&g_vofin_cthr, __ATOMIC_ACQUIRE);
    if (c && GetCurrentThreadId() == c) {
        if (__atomic_exchange_n(&g_vofin_req, 1, __ATOMIC_ACQ_REL)) { __atomic_add_fetch(&g_vofin_repeat, 1, __ATOMIC_RELAXED); return 2; }
        g_vofin_why = why; __atomic_store_n(&g_vofin_fn, fn, __ATOMIC_RELEASE);
        if (CreateThread(0, 1u << 20, (void *)vofin_thread, 0, 0, 0)) { __atomic_add_fetch(&g_vofin_handoffs, 1, __ATOMIC_RELAXED); return 1; }
    }
#endif
    __atomic_add_fetch(&g_vofin_direct, 1, __ATOMIC_RELAXED); fn(why); return 0;
}
#endif
