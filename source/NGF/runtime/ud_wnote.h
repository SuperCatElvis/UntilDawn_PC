/* ud_wnote.h - w46 M7 item 2 (--ud-wnote, development, default OFF): the native journal hub for writes the runtime itself makes
   into game memory (file reads into game buffers = kind 2, zero fills of fresh / reused mappings = kind 3; e3_hle.c).
   A fixed list of consumers is registered once at start-up (ud_wnote_add, then ud_wnote_seal, before the first game thread);
   every note goes to each of them in registration order. The hub holds no state about game memory, reads nothing, and
   contains no E6 / PS4 hardware model: it only fans a (address, bytes, kind) note out and counts it.
   Consumers today (registration in e3_loader.c ud_wnote_setup): the shader-translation memo (gcn2spv g2s_memo_wrote, native)
   and, only when E6 or a dev diagnostic needs it, hw_note_e6 (e6_heapwatch.c: feas journal / late-write check / E6's
   cpu_wrote_note / heap watch). ngf_mem does not subscribe: the OS write watch sees kernel-mode file reads (w36 hwnote
   ww_kernel_test, Win11 26300); the one blind spot (--zero-decommit: decommit + recommit) is refused under --ngf-only.
   Option OFF: e3_hle.c calls hw_note directly, exactly as before (UD_WNOTE macro). */
#ifndef UD_WNOTE_H
#define UD_WNOTE_H
enum { UD_WN_FILE = 2, UD_WN_ZERO = 3, UD_WN_KINDS = 4, UD_WNOTE_MAX = 8 };
typedef void (*UdWnFn)(u64 a, u64 n, int kind);
static int g_ud_wnote;   /* --ud-wnote */
static UdWnFn g_udwn_fn[UD_WNOTE_MAX];
static const char *g_udwn_name[UD_WNOTE_MAX];
static u32 g_udwn_n, g_udwn_refused;
static int g_udwn_sealed;
static volatile u64 g_udwn_calls[UD_WN_KINDS], g_udwn_bytes[UD_WN_KINDS], g_udwn_early;
/* start-up only (single thread): 1 = registered; 0 = refused (after the seal, null, duplicate or the list is full; counted) */
static int ud_wnote_add(UdWnFn f, const char *name) {
    if (__atomic_load_n(&g_udwn_sealed, __ATOMIC_ACQUIRE) || !f || g_udwn_n >= UD_WNOTE_MAX) { g_udwn_refused++; return 0; }
    for (u32 i = 0; i < g_udwn_n; i++) if (g_udwn_fn[i] == f) { g_udwn_refused++; return 0; }
    g_udwn_name[g_udwn_n] = name; g_udwn_fn[g_udwn_n] = f; g_udwn_n++;
    return 1;
}
static void ud_wnote_seal(void) { __atomic_store_n(&g_udwn_sealed, 1, __ATOMIC_RELEASE); }
static void ud_wnote(u64 a, u64 n, int kind) {
    u32 k = (u32)kind < UD_WN_KINDS ? (u32)kind : 0u;
    __atomic_add_fetch(&g_udwn_calls[k], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_udwn_bytes[k], n, __ATOMIC_RELAXED);
    if (!__atomic_load_n(&g_udwn_sealed, __ATOMIC_ACQUIRE)) { __atomic_add_fetch(&g_udwn_early, 1, __ATOMIC_RELAXED); return; }   /* (never expected: setup runs before the game thread) */
    for (u32 i = 0; i < g_udwn_n; i++) g_udwn_fn[i](a, n, kind);
}
static void ud_wnote_say(void) {   /* exit report line (only with the option) */
    if (!g_ud_wnote) return;
    say("  ud_wnote hub (--ud-wnote, dev): consumers "); say_dec((i64)g_udwn_n);
    for (u32 i = 0; i < g_udwn_n; i++) { say(i ? ", " : " ("); say(g_udwn_name[i] ? g_udwn_name[i] : "?"); if (i + 1 == g_udwn_n) say(")"); }
    say("; file reads "); say_dec((i64)g_udwn_calls[UD_WN_FILE]); say(" / "); say_dec((i64)(g_udwn_bytes[UD_WN_FILE] >> 20)); say(" MB");
    say(", zero fills "); say_dec((i64)g_udwn_calls[UD_WN_ZERO]); say(" / "); say_dec((i64)(g_udwn_bytes[UD_WN_ZERO] >> 20)); say(" MB");
    say(", other kinds "); say_dec((i64)(g_udwn_calls[0] + g_udwn_calls[1])); say(", before setup "); say_dec((i64)g_udwn_early); say(", refused registrations "); say_dec((i64)g_udwn_refused); say("\n");
}
#endif
