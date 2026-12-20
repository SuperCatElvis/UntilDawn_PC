/* w50 TIMELINE (--ngf-timeline A:B, dev, measurement only): per event (time, kind, a, b) for flips A..B -> captures/ngf_timeline.csv
   kinds: 1 game submit begin (a = submit count, b = with flip) / 2 end; 3 main yield-wait streak begin (a = call site) / 4 end;
   5 execution begin / 6 end (a = marker serial after); 7 S4 store into the game's fence-label array (a = slot, b = value);
   8 GPU completion observed (a = marker done); 9 flip. */
static void w50_ev(unsigned k, unsigned long long a, unsigned long long b) {
    if (!g_w50_tl_b) return; unsigned long long f = g_w50_tl_flip; if (f < g_w50_tl_a || f > g_w50_tl_b) return;
    if (!g_w50_ev) return; unsigned i = __atomic_fetch_add(&g_w50_evn, 1, __ATOMIC_RELAXED); if (i >= W50_EV_N) return;
    W50Ev *e = &g_w50_ev[i]; e->t = plat_ticks(); e->k = k; e->a = a; e->b = b; e->f = (unsigned)f; }
static u64 w50_fence_arr(void) { u64 g = (u64)g_eboot.base + 0xd636c18; if (!mem_ok(g, 8)) return 0; u64 R = *(const u64 *)g; if (!R || !mem_ok(R + 0xf8008, 8)) return 0; return *(const u64 *)(R + 0xf8008); }
static void w50_tl_dump(void) {
    if (!g_w50_ev || !g_w50_evn) return; u32 n = g_w50_evn < W50_EV_N ? g_w50_evn : W50_EV_N;
    char p[300]; u32 m = 0; for (const char *q = g_cap_dir; *q && m < 250; q++) p[m++] = *q; for (const char *q = "/ngf_timeline.csv"; *q; q++) p[m++] = *q; p[m] = 0;
    void *h = plat_open_write(p); if (!h) return; u64 tps = plat_ticks_per_sec(); if (!tps) tps = 1;
    plat_write(h, "us,flip,kind,a,b\n"); u64 t0 = g_w50_ev[0].t;
    for (u32 i = 0; i < n; i++) { const W50Ev *e = &g_w50_ev[i]; char L[128]; u32 k = 0; u64 v[5] = {(e->t - t0) * 1000000ull / tps, e->f, e->k, e->a, e->b};
        for (int j = 0; j < 5; j++) { char d[24]; int dn = 0; u64 x = v[j]; do { d[dn++] = (char)('0' + x % 10); x /= 10; } while (x); while (dn) L[k++] = d[--dn]; L[k++] = j < 4 ? ',' : '\n'; }
        L[k] = 0; plat_write(h, L); }
    plat_close(h); say("  w50 TIMELINE: "); say_dec((i64)n); say(" events -> captures/ngf_timeline.csv\n"); }
