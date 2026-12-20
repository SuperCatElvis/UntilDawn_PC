/* ngf_pwin.c - w46 P3 M8 (--ngf-present-win, development only, default OFF). Included by ngf_res.c.
 * CLASS C (E6_COEXISTENCE_TRIAGE C6 proposal; NGF_NATIVE_AUDIT N13): temporary, DELETED TOGETHER WITH E6. While E6 owns the game
 * window, NGF presents the frames it executes (the C5 window, --ngf-c5-frame / --ngf-c5-frames) into this SECOND window through the
 * P3 present path in udr (UDR_CFG_P3_PRESENT: present mode, acquire timeout skip, OUT_OF_DATE / minimised recovery, asynchronous
 * present with --ngf-async). No E6 code or state is touched. When NGF owns the game window (--ngf-only, P4) this window is not needed.
 * Options: --ngf-present-win, --ngf-present-mode fifo|mailbox|immediate|relaxed, --ngf-acquire-ms N, --ngf-present-shots K
 * (every K-th NGF frame id: what reached the window -> Logs\captures\ngf_shot_<frame id>.bmp; --shot / --shots frame ids too). */
static int g_ngf_pwin; static u32 g_ngf_pwin_mode, g_ngf_pwin_acq_ms, g_ngf_pwin_shots;
#ifdef _WIN32
static void *volatile g_npw_hwnd; static void *g_npw_inst; static volatile int g_npw_fail;
static WINAPI i64 npw_proc(void *h, u32 m, u64 w, i64 l) {
    if (m == 0x0010u) return 0;   /* WM_CLOSE ignored: the surface lives as long as NGF's device (the game ends the process) */
    return DefWindowProcA(h, m, w, l);
}
static WINAPI u32 npw_thread(void *arg) {
    (void)arg; g_npw_inst = GetModuleHandleA(0);
    struct { u32 cb, style; void *proc; int ce, we; void *inst, *icon, *cursor, *brush; const char *menu, *cls; void *sm; } wc;
    h_memset(&wc, 0, sizeof wc); wc.cb = sizeof wc; wc.style = 3; wc.proc = (void *)npw_proc; wc.inst = g_npw_inst; wc.cursor = LoadCursorA(0, (const char *)32512); wc.cls = "UD_NGF_PWIN";
    RegisterClassExA(&wc);
    i32 r[4] = {0, 0, 960, 540}; AdjustWindowRect(r, 0x00CF0000u, 0);
    void *hw = CreateWindowExA(0, "UD_NGF_PWIN", "NGF present (development window, --ngf-present-win)", 0x10CF0000u /* WS_OVERLAPPEDWINDOW | WS_VISIBLE */,
                               60, 60, r[2] - r[0], r[3] - r[1], 0, 0, g_npw_inst, 0);
    if (!hw) { g_npw_fail = 1; return 0; }
    __atomic_store_n(&g_npw_hwnd, hw, __ATOMIC_RELEASE);
    u8 msg[64];
    for (;;) { while (PeekMessageA(msg, 0, 0, 0, 1)) { TranslateMessage(msg); DispatchMessageA(msg); } plat_sleep_ms(5); }
    return 0;
}
static void *npw_open(void) {   /* the window on its own thread (its message loop); 0 = none */
    g_fs_host_h[2] = CreateThread(0, 0x100000, (void *)npw_thread, 0, 0, 0);
    for (int i = 0; i < 300 && !__atomic_load_n(&g_npw_hwnd, __ATOMIC_ACQUIRE) && !g_npw_fail; i++) plat_sleep_ms(10);
    return __atomic_load_n(&g_npw_hwnd, __ATOMIC_ACQUIRE);
}
#else
static void *g_npw_inst;
static void *npw_open(void) { return 0; }
#endif
