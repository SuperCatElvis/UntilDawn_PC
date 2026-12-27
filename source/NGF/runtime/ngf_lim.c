/* ngf_lim.c - n363 (25 Dec 2026, coordinator; user request 25 Dec 16:21): PERMANENT DEVELOPER DIAGNOSTIC "LIMITS LEDGER".
   Every place where NGF cuts, refuses, degrades or cannot verify something because of a size, a capacity or an unsupported case
   notes it here: site, count, up to LIM_EX distinct examples (key, largest size asked, limit, first / last flip), printed at exit.
   Cost: nothing on the normal path (called only where something was already refused); per note one atomic add, and an example search
   for the first LIM_DETAIL notes of a site only. It decides nothing and changes no picture. RULE: a new limit needs a site here. */
enum { LIM_BUFMARK, LIM_BUFCUT, LIM_UBO, LIM_TWB_NOIMG, LIM_TWB_FMT, LIM_TWB_BIG, LIM_TWF_FMT, LIM_TWF_BIG, LIM_DYN_BIG, LIM_DYN_RD, LIM_DYN_FULL,
       LIM_QUADBIG, LIM_QUADIDX, LIM_WTSLOT, LIM_WTBASE, LIM_UNS, LIM_BFW, LIM_SAMPLED, LIM_WTUNK, LIM_TEXW, LIM_OWNCAP, LIM_N };
enum { LIM_EX = 6, LIM_DETAIL = 4096 };
/* class: L = data or drawing lost, D = replaced by an assumption, V = not verified completely */
static const struct { char cl; const char *name; } g_lim_nm[LIM_N] = {
    {'L', "storage buffer left to the submit bound shorter than declared (key base)"},
    {'L', "storage buffer bound shorter than declared, other paths (key base)"},
    {'L', "uniform buffer cut at 64 KB (key base)"},
    {'D', "depth twin not copied back: the depth memory has no registered sampled image (key base)"},
    {'D', "depth twin not copied back: the sampled image has another format (key base; asked = its format)"},
    {'L', "depth twin not copied back: staging buffer too small (key base)"},
    {'D', "depth twin not filled from the last writer: format or size (key base)"},
    {'L', "depth twin not filled from the last writer: staging buffer too small (key base)"},
    {'L', "texture not made from game memory: too large (key base)"},
    {'L', "texture not made from game memory: unreadable (key base)"},
    {'L', "texture not made from game memory: table full or every copy in use (key base)"},
    {'L', "quad list left as plain triangles: more quads than the index table (key PS; asked = quads)"},
    {'L', "INDEXED quad list drawn as plain triangles (key PS; asked = indices)"},
    {'D', "GPU-owned piece without a tracking slot treated as changed by the CPU (key page)"},
    {'V', "GPU-owned piece without a tracking slot: no baseline taken (key page)"},
    {'V', "list of unsynchronised depth aliases full: one mark overwritten (key image id)"},
    {'L', "buffer to image forward refused (key base)"},
    {'V', "texture change watch: only samples of the level compared (key address; asked = bytes)"},
    {'L', "GPU-owned piece written in RAM, no tracking slot and no record of NGF's own write-back: owner UNRESOLVED, kept GPU-owned (key page)"},
    {'V', "texture change watch: list full, the oldest watched level is no longer compared"},
    {'L', "ownership list could not grow (key address; 1 = written ranges, 2 = releases, 3 = dirty pages not checked)"}};
typedef struct { u64 key, n, ask, lim, ps; u32 f0, f1, nfl, line; } LimE;   /* nfl = distinct flips seen (repeats); ps = pixel / compute shader = the pass, where known; line = source line of the decision */
static struct { volatile u64 n; volatile u32 lk; u32 ne; u64 other, amax; volatile u64 lost; LimE e[LIM_EX]; } g_lim[LIM_N];   /* lost = example not recorded: another thread held the site */
extern volatile unsigned g_g2s_loops_over;   /* gcn2spv.c (own object): backward branches beyond MAXLOOP */
#define lim_note(s, key, ask, lim) lim_note_l(s, key, ask, lim, 0, __LINE__)
#define lim_note_p(s, key, ask, lim, ps) lim_note_l(s, key, ask, lim, ps, __LINE__)
static __attribute__((noinline, cold)) void lim_note_l(u32 s, u64 key, u64 ask, u64 lim, u64 ps, u32 line) {
    if (__atomic_add_fetch(&g_lim[s].n, 1, __ATOMIC_RELAXED) > LIM_DETAIL) return;
    if (__atomic_exchange_n(&g_lim[s].lk, 1, __ATOMIC_ACQUIRE)) { __atomic_add_fetch(&g_lim[s].lost, 1, __ATOMIC_RELAXED); return; }   /* another thread notes this site: the count is kept, the example is not waited for */
    if (ask > g_lim[s].amax) g_lim[s].amax = ask;
    u32 i = 0; for (; i < g_lim[s].ne; i++) if (g_lim[s].e[i].key == key) break;
    if (i == g_lim[s].ne && i < LIM_EX) { g_lim[s].ne++; g_lim[s].e[i].key = key; g_lim[s].e[i].f0 = (u32)g_c5_fl; }
    if (i < LIM_EX) { LimE *e = &g_lim[s].e[i]; e->n++; e->lim = lim; if (!e->nfl || e->f1 != (u32)g_c5_fl) e->nfl++; e->f1 = (u32)g_c5_fl; e->line = line; if (ps) e->ps = ps; if (ask > e->ask) e->ask = ask; } else g_lim[s].other++;
    __atomic_store_n(&g_lim[s].lk, 0, __ATOMIC_RELEASE);
}
static void lim_gauge(const char *nm, u64 peak, u64 cap) { if (!cap) return;
    say("    capacity "); say(nm); say(": peak "); say_dec((i64)peak); say(" of "); say_dec((i64)cap); say(peak >= cap ? "  FULL\n" : peak * 10 >= cap * 9 ? "  NEAR FULL\n" : "\n"); }
