/* ngf_s2.c - w46_p2p3, v0.6.0 P2 S2 sync LOG mode (NGF_ONLY_PLAN M3, ROADMAP 0.18 R2; dev option --ngf-sync-log, default OFF;
   log only: nothing the game sees changes). Included at the end of ngf_c5.c (needs C5, udr and the P1 write-back ring, read only).
   NGF half (class A, becomes the S4 completion path): typed records taken at the game's library call from the API arguments only
     LABEL  writeAtEndOfPipe (sel 1 = low 32 bits of the immediate, 2 = 64-bit immediate, 3 / 4 = GPU / system clock at completion)
            and writeAtEndOfShader (32-bit value),
     DATA   writeData (first dword + dword count; the payload is the game's own memory),
     WAIT   waitOnAddress (address, mask, compare function, reference),
     BARRIER lib entry 0x13640 (full GPU barrier: the E6 "register waits", w46 NOTES 4 Dec),
     FLIP   the flip call (NGF-side frame id),
   bound to the command-buffer chunk they were written into; at the game's submit of that chunk each gets the submission serial;
   chunks NGF executes in the C5 window get the NGF GPU marker of the executed frame (c5_async_mark). A completion thread stamps
   - DONE when udr_marker_done covers the marker: the earliest point NGF may make the write visible (COMPLETION POINT);
   - VISIBLE when NGF's write-back of GPU-written ranges of frames <= that marker has drained (MEMORY VISIBILITY: S4 must not
     publish the label before it; needs --ngf-mem + write-back, else "n/a");
   - for a WAIT at DONE: whether NGF's own earlier producers (in completion order) satisfy it (would-write value table).
   E6 half (class C, deleted with E6): every fake-GPU memory write (gpu_write: EOP / EOS labels at E6's completion, CPU-path
   writeData) and every GPU-path WRITE_DATA (at parse) with its time, while the log is armed (the C5 capture).
   Both logs -> <capture dir>/s2_ngf.tsv, s2_e6.tsv at exit; tests\s2_parity.py computes VALUE / ORDER / COMPLETION POINT /
   MEMORY VISIBILITY parity per kind. Bounded rings (overflow counted, never blocks the game). */
_Static_assert(K_FULLBAR < 64, "NGF_KB masks are 64-bit");   /* S2_* kinds: ngf_s0.c */
enum { S2_N = 1u << 18, S2_E6N = 1u << 18, S2_LT = 1u << 16 };
enum { S2_REC, S2_SUBOUT, S2_SUBWIN, S2_MARK, S2_DONE, S2_VIS, S2_NOSUB };   /* record state */
typedef struct {
    u64 addr, val, chunk, t_call, t_sub, t_done, t_vis;
    u32 kind, sel, mask, ref, n, ser, mk, flip, ep, st, wres, pad;
} S2Rec;
typedef struct { u64 addr, val, t; u32 n, src, flip, pad; } S2E6;
static S2Rec *g_s2; static S2E6 *g_s2e; static volatile u32 g_s2_lk, g_s2_run, g_s2_armed;
static u32 g_s2_h, g_s2_plo, g_s2_dlo, g_s2_ser, g_s2_eh; static u64 g_s2_t0, g_s2_flip, g_s2_endf;
static u64 g_s2_lost, g_s2_e6lost, g_s2_k[8], g_s2_vis_na, g_s2_wres[4], g_s2_nomk, g_s2_lt_full;
static u64 *g_s2_lta, *g_s2_ltv;   /* would-write value table (completion thread only): address -> NGF value */
static void s2_lock(void) { while (__atomic_exchange_n(&g_s2_lk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static void s2_unlock(void) { __atomic_store_n(&g_s2_lk, 0, __ATOMIC_RELEASE); }
static int s2_on(void) { u32 a = __atomic_load_n(&g_s2_armed, __ATOMIC_ACQUIRE); return a == 1 || a == 2; }   /* 1 = C5 capture, 2 = 60 flips after the window (late completions / E6 writes), 3 = off */
static u64 s2_us(u64 t) { u64 f = plat_ticks_per_sec(); if (!t || !f || t < g_s2_t0) return 0; t -= g_s2_t0; return t / f * 1000000ull + t % f * 1000000ull / f; }

/* ngf.c hook (game threads): one typed record at the library call */
static void s2_ngf(u32 kind, u64 cb, u64 addr, u64 val, u32 sel, u32 mask, u32 ref, u32 n) {
    if (!g_s2 || !s2_on()) return;
    u64 chunk = w50_cbr_ok(cb) ? w50_cbr(cb, 0) : 0, t = plat_ticks();   /* the cb object's +0 = the chunk being written (ngf_on_submit matches it) */
    s2_lock();
    if (g_s2_h - g_s2_dlo >= S2_N) { g_s2_lost++; s2_unlock(); return; }
    S2Rec *r = &g_s2[g_s2_h % S2_N]; h_memset(r, 0, sizeof *r);
    r->kind = kind; r->addr = addr; r->val = val; r->sel = sel; r->mask = mask; r->ref = ref; r->n = n; r->chunk = chunk; r->t_call = t;
    r->flip = (u32)g_s2_flip; r->st = S2_REC; g_s2_h++; if (kind < 8) g_s2_k[kind]++;
    s2_unlock();
}
/* ngf_submit.c: the game submitted chunk dcb (in_window = its draws were recorded into the C5 window) */
static void s2_submit(u64 dcb) {
    if (!g_s2 || !s2_on()) return;
    int win = __atomic_load_n(&g_c5_sub, __ATOMIC_ACQUIRE) != 0; u64 t = plat_ticks();
    s2_lock(); u32 s = ++g_s2_ser;
    for (u32 i = g_s2_plo; i != g_s2_h; i++) { S2Rec *r = &g_s2[i % S2_N];
        if (r->st == S2_REC && r->chunk == dcb) { r->st = win ? S2_SUBWIN : S2_SUBOUT; r->ser = s; r->t_sub = t; r->ep = (u32)g_c5_ep; }
        else if (r->st == S2_REC && g_s2_flip - r->flip > 120) r->st = S2_NOSUB;   /* never submitted (as ngf_age) */ }
    while (g_s2_plo != g_s2_h && g_s2[g_s2_plo % S2_N].st != S2_REC) g_s2_plo++;
    s2_unlock();
}
/* ngf_c5.c c5_execute: the executed history frame's marker (every SUBWIN record so far executes in it, in submission order) */
static void s2_mark(u32 mk) {
    if (!g_s2) return;
    s2_lock(); for (u32 i = g_s2_dlo; i != g_s2_h; i++) { S2Rec *r = &g_s2[i % S2_N]; if (r->st == S2_SUBWIN) { r->st = S2_MARK; r->mk = mk; } } s2_unlock();
}
/* ngf_c5_flip: the flip call (NGF-side frame id = the game's flip count seen by C5) */
static void s2_flip(u64 f) {
    if (!g_s2) return;
    g_s2_flip = f;
    if (__atomic_load_n(&g_c5_cap, __ATOMIC_ACQUIRE) == 1 && !__atomic_load_n(&g_s2_armed, __ATOMIC_ACQUIRE)) { g_s2_t0 = plat_ticks(); __atomic_store_n(&g_s2_armed, 1, __ATOMIC_RELEASE); }
    s2_ngf(S2_FLIP, 0, 0, f, 0, 0, 0, 0);
    if (g_c5_done && __atomic_load_n(&g_s2_armed, __ATOMIC_ACQUIRE) == 1) { g_s2_endf = f; __atomic_store_n(&g_s2_armed, 2, __ATOMIC_RELEASE); }   /* window over: 60 more flips (late completions, E6 writes) */
    else if (__atomic_load_n(&g_s2_armed, __ATOMIC_ACQUIRE) == 2 && f > g_s2_endf + 60) __atomic_store_n(&g_s2_armed, 3, __ATOMIC_RELEASE);
}
/* e5_gpu.c (E6): a fake-GPU memory write (src 0 = gpu_write, at E6's completion for EOP / EOS) or a GPU-path WRITE_DATA (src 1, at parse) */
static void s2_e6(u32 src, u64 addr, const void *p, u64 n) {
    if (!g_s2e || !s2_on()) return;
    u64 v = 0; if (p && n) h_memcpy(&v, p, n < 8 ? n : 8);
    s2_lock(); if (g_s2_eh >= S2_E6N) { g_s2_e6lost++; s2_unlock(); return; }
    S2E6 *e = &g_s2e[g_s2_eh++]; e->addr = addr; e->val = v; e->n = (u32)n; e->src = src; e->flip = (u32)g_s2_flip; e->t = plat_ticks();
    s2_unlock();
}
static u32 s2_lt_slot(u64 a) { u32 h = (u32)(((a >> 2) * 0x9E3779B97F4A7C15ull) >> 48), i;
    for (i = 0; i < S2_LT; i++, h = (h + 1) & (S2_LT - 1)) if (!g_s2_lta[h] || g_s2_lta[h] == a) return h; return ~0u; }
static int s2_cmp(u32 f, u32 v, u32 ref) { switch (f & 7) { case 0: return 1; case 1: return v < ref; case 2: return v <= ref; case 3: return v == ref; case 4: return v != ref; case 5: return v >= ref; case 6: return v > ref; } return 0; }
static void s2_thread(void) {   /* completion thread: DONE / VISIBLE stamps, in record order */
    while (__atomic_load_n(&g_s2_run, __ATOMIC_ACQUIRE)) {
        u32 d = g_nr_vk ? udr_marker_done(g_nr_vk) : 0; u64 t = plat_ticks();
        int wb = g_ngf_mem == 1 && g_ngf_mem_wb; u32 pend = 0; int has = 0;
        if (wb) { c5_lock(); if (g_nm_wbt != g_nm_wbh) { pend = g_nm_wb[g_nm_wbt % NM_WB_N].tag; has = 1; } c5_unlock(); }   /* oldest write-back still to drain (FIFO in frame order) */
        s2_lock();
        for (u32 i = g_s2_dlo; i != g_s2_h; i++) { S2Rec *r = &g_s2[i % S2_N];
            if (r->st == S2_MARK && (int)(d - r->mk) >= 0) { r->st = S2_DONE; r->t_done = t;
                if (r->kind == S2_LABEL_EOP && (r->sel == 3 || r->sel == 4)) r->val = game_tsc();   /* clock labels: the value NGF would write at completion */
                if (r->kind == S2_WAIT) { u32 h = s2_lt_slot(r->addr); r->wres = h == ~0u || !g_s2_lta[h] ? 3 : s2_cmp(r->sel, (u32)g_s2_ltv[h] & r->mask, r->ref) ? 1 : 2; g_s2_wres[r->wres]++; }
                else if (r->kind == S2_LABEL_EOP || r->kind == S2_LABEL_EOS || r->kind == S2_DATA) { u32 h = s2_lt_slot(r->addr);
                    if (h == ~0u) g_s2_lt_full++; else { g_s2_lta[h] = r->addr; g_s2_ltv[h] = r->kind == S2_LABEL_EOP && r->sel == 1 ? (u32)r->val : r->val; } } }
            if (r->st == S2_DONE) { if (!wb) { r->st = S2_VIS; r->wres |= 0x100; g_s2_vis_na++; } else if (!has || (int)(pend - r->mk) > 0) { r->st = S2_VIS; r->t_vis = t; } }
        }
        while (g_s2_dlo != g_s2_h) { u32 st = g_s2[g_s2_dlo % S2_N].st; if (st == S2_VIS || st == S2_SUBOUT || st == S2_NOSUB) g_s2_dlo++; else break; }   /* finished records leave the live range (stay in the ring for the dump) */
        s2_unlock();
        plat_sleep_ms(1);
    }
}
static void s2_install(void) {   /* ngf_c5_install */
    if (!g_ngf_sync_log) return;
    if (!g_ngf_c5_frame) { say("  NGF S2 (--ngf-sync-log): needs the C5 configuration (--ngf-c5-frame ...) - off\n"); g_ngf_sync_log = 0; return; }
    g_s2 = (S2Rec *)calloc(S2_N, sizeof(S2Rec)); g_s2e = (S2E6 *)calloc(S2_E6N, sizeof(S2E6)); g_s2_lta = (u64 *)calloc(S2_LT, 8); g_s2_ltv = (u64 *)calloc(S2_LT, 8);
    if (!g_s2 || !g_s2e || !g_s2_lta || !g_s2_ltv) { say("  NGF S2 (--ngf-sync-log): no memory - off\n"); g_s2 = 0; g_s2e = 0; g_ngf_sync_log = 0; return; }
    __atomic_store_n(&g_s2_run, 1, __ATOMIC_RELEASE);
    if (!CreateThread(0, 1u << 20, (void *)s2_thread, 0, 0, 0)) { say("  NGF S2: completion thread could not start - off\n"); __atomic_store_n(&g_s2_run, 0, __ATOMIC_RELEASE); g_s2 = 0; g_s2e = 0; g_ngf_sync_log = 0; return; }
    say("  NGF S2 (--ngf-sync-log, dev, log only): typed sync records + completion thread armed for the C5 capture\n");
}
static void s2_out(void *h, Sb *s, int last) { if (s->n && (last || s->n > (LW_RING / 8) + 64)) { plat_write(h, s->b); s->n = 0; s->b[0] = 0; } }
static void s2_report(void) {   /* exit: summary + the two logs */
    if (!g_s2) return;
    for (int i = 0; i < 200 && g_s2_armed; i++) { u32 open = 0; s2_lock(); for (u32 j = g_s2_dlo; j != g_s2_h; j++) if (g_s2[j % S2_N].st == S2_MARK || g_s2[j % S2_N].st == S2_DONE) open++; s2_unlock(); if (!open) break; plat_sleep_ms(10); }   /* <= 2 s for the last completions */
    __atomic_store_n(&g_s2_armed, 0, __ATOMIC_RELEASE); __atomic_store_n(&g_s2_run, 0, __ATOMIC_RELEASE); plat_sleep_ms(5);
    u64 st[8] = {0}; s2_lock(); u32 h = g_s2_h, n = h > S2_N ? S2_N : h; for (u32 i = h - n; i != h; i++) { u32 v = g_s2[i % S2_N].st; if (v < 8) st[v]++; } s2_unlock();
    say("NGF S2 sync log (--ngf-sync-log, dev): records "); say_dec((i64)h); say(" (EOP "); say_dec((i64)g_s2_k[S2_LABEL_EOP]); say(", EOS "); say_dec((i64)g_s2_k[S2_LABEL_EOS]);
    say(", writeData "); say_dec((i64)g_s2_k[S2_DATA]); say(", waitOnAddress "); say_dec((i64)g_s2_k[S2_WAIT]); say(", full barrier "); say_dec((i64)g_s2_k[S2_BARRIER]); say(", flips "); say_dec((i64)g_s2_k[S2_FLIP]);
    say("), lost (ring full) "); say_dec((i64)g_s2_lost); say("\n    states: unsubmitted "); say_dec((i64)st[S2_REC]); say(", outside window "); say_dec((i64)st[S2_SUBOUT]); say(", in window no marker "); say_dec((i64)st[S2_SUBWIN]);
    say(", marker pending "); say_dec((i64)st[S2_MARK]); say(", done (write-back pending) "); say_dec((i64)st[S2_DONE]); say(", visible "); say_dec((i64)st[S2_VIS]); say(" (visibility n/a: "); say_dec((i64)g_s2_vis_na); say("), never submitted "); say_dec((i64)st[S2_NOSUB]);
    say("\n    waits at completion: satisfied by NGF's own earlier producers "); say_dec((i64)g_s2_wres[1]); say(", producer value does not satisfy "); say_dec((i64)g_s2_wres[2]); say(", no NGF producer "); say_dec((i64)g_s2_wres[3]);
    say("; value table full "); say_dec((i64)g_s2_lt_full); say("; E6 writes logged "); say_dec((i64)g_s2_eh); say(" (lost "); say_dec((i64)g_s2_e6lost); say(")\n");
    char p[300]; Sb ps = {p, 0, sizeof p}; static char buf[(LW_RING / 8) + 4096]; Sb s = {buf, 0, sizeof buf};
    plat_mkdir(g_cap_dir); sb_s(&ps, g_cap_dir); sb_s(&ps, "/s2_ngf.tsv"); void *f = plat_open_write(p);
    if (f) { sb_s(&s, "idx\tkind\tsel\taddr\tval\tn\tmask\tref\tser\tep\tmk\tst\twres\tflip\tt_call_us\tt_sub_us\tt_done_us\tt_vis_us\n");
        for (u32 i = h - n; i != h; i++) { const S2Rec *r = &g_s2[i % S2_N];
            sb_d(&s, i); sb_s(&s, "\t"); sb_d(&s, r->kind); sb_s(&s, "\t"); sb_d(&s, r->sel); sb_s(&s, "\t"); sb_x(&s, r->addr); sb_s(&s, "\t"); sb_x(&s, r->val); sb_s(&s, "\t"); sb_d(&s, r->n); sb_s(&s, "\t");
            sb_x(&s, r->mask); sb_s(&s, "\t"); sb_x(&s, r->ref); sb_s(&s, "\t"); sb_d(&s, r->ser); sb_s(&s, "\t"); sb_d(&s, r->ep); sb_s(&s, "\t"); sb_d(&s, r->mk); sb_s(&s, "\t"); sb_d(&s, r->st); sb_s(&s, "\t"); sb_d(&s, r->wres); sb_s(&s, "\t"); sb_d(&s, r->flip); sb_s(&s, "\t");
            sb_d(&s, (i64)s2_us(r->t_call)); sb_s(&s, "\t"); sb_d(&s, (i64)s2_us(r->t_sub)); sb_s(&s, "\t"); sb_d(&s, (i64)s2_us(r->t_done)); sb_s(&s, "\t"); sb_d(&s, (i64)s2_us(r->t_vis)); sb_s(&s, "\n"); s2_out(f, &s, 0); }
        s2_out(f, &s, 1); plat_close(f); say("    -> "); say(p); say("\n"); } else { say("    could not write "); say(p); say("\n"); }
    ps.n = 0; sb_s(&ps, g_cap_dir); sb_s(&ps, "/s2_e6.tsv"); f = plat_open_write(p);
    if (f) { sb_s(&s, "idx\tsrc\taddr\tval\tn\tflip\tt_us\n");
        for (u32 i = 0; i < g_s2_eh; i++) { const S2E6 *e = &g_s2e[i]; sb_d(&s, i); sb_s(&s, "\t"); sb_d(&s, e->src); sb_s(&s, "\t"); sb_x(&s, e->addr); sb_s(&s, "\t"); sb_x(&s, e->val); sb_s(&s, "\t"); sb_d(&s, e->n); sb_s(&s, "\t"); sb_d(&s, e->flip); sb_s(&s, "\t"); sb_d(&s, (i64)s2_us(e->t)); sb_s(&s, "\n"); s2_out(f, &s, 0); }
        s2_out(f, &s, 1); plat_close(f); say("    -> "); say(p); say("\n"); } else { say("    could not write "); say(p); say("\n"); }
}
