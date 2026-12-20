/* ud_hrwait.h - w46 M7 item 3 (--pace-hrtimer, development, default OFF): a precise relative time wait for the flip pacer
   (ud_videoout.c vo_pace) on a high-resolution waitable timer: CreateWaitableTimerExW(CREATE_WAITABLE_TIMER_HIGH_RESOLUTION),
   Windows 10 1803+. Detected at run time (GetProcAddress + a test create); where it is missing, ud_hrwait_us returns 0 and the
   caller keeps today's Sleep path (counted). Why: Sleep's resolution follows the process timer resolution, which Windows 11 ignores
   for power-throttled (EcoQoS: hidden / minimised / background) processes - M6 item 3 measured the throttled flip interval p95 at
   ~30 ms vs 21 ms normal; a high-resolution timer is not coalesced to the 15.6 ms tick.
   Several threads may pace (the game's flip call, the S4 completion thread): each wait takes a timer handle from a one-slot cache
   (atomic exchange) or creates one, and puts it back afterwards (a second concurrent waiter closes its own). No game state, no
   E6 / PS4 model. Shared by the game and tests\pace_hr_host_test.c. */
#ifndef UD_HRWAIT_H
#define UD_HRWAIT_H
typedef void *(WINAPI *UdHrCreate)(void *, const unsigned short *, u32, u32);
typedef int (WINAPI *UdHrSet)(void *, const long long *, int, void *, void *, int);
static UdHrCreate g_hrw_create; static UdHrSet g_hrw_set;
static int g_hrw_state;   /* 0 not probed, 1 available, -1 not available */
static void *volatile g_hrw_cache;
static volatile u64 g_hrw_waits, g_hrw_wait_us, g_hrw_errs, g_hrw_fallbacks, g_hrw_creates;
enum { UD_HRW_FLAG = 2u /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, UD_HRW_ACCESS = 0x1F0003u /* TIMER_ALL_ACCESS */ };
/* start-up (one thread): 1 = the high-resolution timer exists on this Windows */
static int ud_hrwait_probe(void) {
    if (g_hrw_state) return g_hrw_state > 0;
    void *k = GetModuleHandleA("kernel32.dll");
    g_hrw_create = k ? (UdHrCreate)GetProcAddress(k, "CreateWaitableTimerExW") : 0;
    g_hrw_set = k ? (UdHrSet)GetProcAddress(k, "SetWaitableTimer") : 0;
    void *t = g_hrw_create && g_hrw_set ? g_hrw_create(0, 0, UD_HRW_FLAG, UD_HRW_ACCESS) : 0;   /* fails (invalid parameter) before 1803 */
    if (t) { g_hrw_cache = t; g_hrw_creates++; }
    g_hrw_state = t ? 1 : -1;
    return t != 0;
}
/* wait us microseconds (relative). 1 = waited on the timer; 0 = not available / failed: the caller sleeps as before */
static int ud_hrwait_us(u64 us) {
    if (g_hrw_state <= 0 || !us) { if (us) __atomic_add_fetch(&g_hrw_fallbacks, 1, __ATOMIC_RELAXED); return 0; }
    void *t = __atomic_exchange_n(&g_hrw_cache, (void *)0, __ATOMIC_ACQ_REL);
    if (!t) { t = g_hrw_create(0, 0, UD_HRW_FLAG, UD_HRW_ACCESS); if (!t) { __atomic_add_fetch(&g_hrw_errs, 1, __ATOMIC_RELAXED); return 0; } __atomic_add_fetch(&g_hrw_creates, 1, __ATOMIC_RELAXED); }
    long long due = -(long long)(us * 10);   /* 100 ns units, negative = relative */
    int ok = g_hrw_set(t, &due, 0, 0, 0, 0) && WaitForSingleObject(t, 1000u) == 0;
    if (ok) { __atomic_add_fetch(&g_hrw_waits, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_hrw_wait_us, us, __ATOMIC_RELAXED); }
    else __atomic_add_fetch(&g_hrw_errs, 1, __ATOMIC_RELAXED);
    void *exp = 0;
    if (!__atomic_compare_exchange_n(&g_hrw_cache, &exp, t, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) CloseHandle(t);
    return ok;
}
#endif
