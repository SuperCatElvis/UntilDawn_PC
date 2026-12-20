/* w46_m9_11 --ngf-tess-log F0:F1[:PSLO:PSHI] (dev, default OFF; class C, measurement only: no read-back, no draw changed, no game memory written).
   T25 (Hannah's hair absent in the NGF-only main view): which tessellated draws the game ISSUES in NGF flips F0..F1 and what became of
   each one (the reasons c5_tcnt counts for that draw: recorded / translation pending / user-data copy failed / ...), instead of the
   whole-run census. Optional PSLO:PSHI (hex): also every non-tessellated draw whose PS lies in that range (e.g. a hair PS issued
   without its tessellation stages), with its stage set.
   Output: <capture dir>/ngf_tesslog.tsv  frame, seq, tid, path, stages, kind, count, inst, ls, hs, vs, ps, outcomes
   (path T = tessellated (ngf_c5_tdraw), O = other stage set / PS in range (no outcome tracked here; recorded draws are in rtdump / phdraw)).
   Hooks (one line each, reported): ngf_shader.c nsh_dc_draw (2: other-path note; pre / post around ngf_c5_tdraw), ngf_c5.c c5_tcnt (1),
   ngf_rtdump.c w46_rtdump frame end (1), ngf_rtrb.c w46_rtrb_report (1), e3_loader.c option (1). */
enum { TL_T = 128, TL_R = 24 };
typedef struct { u32 tid, on, nr; u8 r[TL_R]; u64 seq; u32 fl, kind, count, inst, stages; u64 ls, hs, vs, ps; } TlCur;
static TlCur g_tl_cur[TL_T]; static volatile u32 g_tl_nt, g_tl_lk;
static u32 g_tl_f0, g_tl_f1, g_tl_said, g_tl_chk; static u64 g_tl_plo, g_tl_phi, g_tl_seq, g_tl_rows, g_tl_tess, g_tl_rec, g_tl_oth, g_tl_trunc, g_tl_nos;
static u64 g_tl_ff_seen, g_tl_ff_rec; static u32 g_tl_ff = ~0u;   /* the frame being summarised */
static void *g_tl_fh;
static u64 tl_hex(const char **pq) { const char *q = *pq; u64 v = 0; if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) q += 2;
    for (;; q++) { char c = *q; int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; if (d < 0) break; v = v * 16 + (u64)d; }
    *pq = q; return v; }
static void tl_parse(const char *q) {
    u64 a = 0, b = 0; while (*q >= '0' && *q <= '9') a = a * 10 + (u64)(*q++ - '0');
    if (*q == ':') { q++; while (*q >= '0' && *q <= '9') b = b * 10 + (u64)(*q++ - '0'); } else b = a;
    if (*q == ':') { q++; g_tl_plo = tl_hex(&q); if (*q == ':') { q++; g_tl_phi = tl_hex(&q); } else g_tl_phi = g_tl_plo; }
    if (a && b >= a) { g_tl_f0 = (u32)a; g_tl_f1 = (u32)b; g_ngf_tl = 1; } }
static int tl_in(void) { u32 fl = (u32)g_c5_fl; return fl >= g_tl_f0 && fl <= g_tl_f1; }
static TlCur *tl_slot(int make) {   /* this thread's slot (made under the lock on first use) */
    u32 tid = GetCurrentThreadId(), n = __atomic_load_n(&g_tl_nt, __ATOMIC_ACQUIRE);
    for (u32 i = 0; i < n; i++) if (g_tl_cur[i].tid == tid) return &g_tl_cur[i];
    if (!make) return 0;
    feas_lock(&g_tl_lk); n = g_tl_nt; TlCur *c = 0;
    for (u32 i = 0; i < n; i++) if (g_tl_cur[i].tid == tid) c = &g_tl_cur[i];
    if (!c && n < TL_T) { c = &g_tl_cur[n]; c->tid = tid; __atomic_store_n(&g_tl_nt, n + 1, __ATOMIC_RELEASE); }
    if (!c) g_tl_nos++;
    feas_unlock(&g_tl_lk); return c; }
static void tl_open(void) {   /* under g_tl_lk */
    if (g_tl_fh) return;
    char p[300]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_tesslog.tsv"); p[sb.n] = 0;
    g_tl_fh = plat_open_write(p);
    if (g_tl_fh) plat_write(g_tl_fh, "frame\tseq\ttid\tpath\tstages\tkind\tcount\tinst\tls\ths\tvs\tps\toutcomes\n"); }
static void tl_row(const TlCur *c, char path) {   /* under g_tl_lk */
    tl_open(); if (!g_tl_fh) return;
    char L[1400]; Sb x = {L, 0, sizeof L - 2}; char t[2] = {path, 0};
    c5_dec(&x, c->fl); sb_s(&x, "\t"); c5_dec(&x, (i64)c->seq); sb_s(&x, "\t"); c5_hex(&x, c->tid); sb_s(&x, "\t"); sb_s(&x, t); sb_s(&x, "\t"); c5_hex(&x, c->stages);
    sb_s(&x, "\t"); c5_dec(&x, c->kind); sb_s(&x, "\t"); c5_dec(&x, c->count); sb_s(&x, "\t"); c5_dec(&x, c->inst);
    sb_s(&x, "\t"); c5_hex(&x, c->ls); sb_s(&x, "\t"); c5_hex(&x, c->hs); sb_s(&x, "\t"); c5_hex(&x, c->vs); sb_s(&x, "\t"); c5_hex(&x, c->ps); sb_s(&x, "\t");
    if (path != 'T') sb_s(&x, "-");
    else if (!c->nr) sb_s(&x, "(none counted)");
    else for (u32 i = 0; i < c->nr && i < TL_R; i++) { if (i) sb_s(&x, ";"); sb_s(&x, c->r[i] < C5T_N ? g_c5_tnm[c->r[i]] : "?"); }
    if (c->nr > TL_R) sb_s(&x, ";(more)");
    sb_s(&x, "\n"); L[x.n] = 0; plat_write(g_tl_fh, L); g_tl_rows++; }
static void tl_say(void) {
    if (g_tl_said) return; g_tl_said = 1;
    say("  w46 TESS-LOG (--ngf-tess-log, dev, w46_m9_11, measurement only): ACTIVE - NGF flips "); say_dec((i64)g_tl_f0); say(".."); say_dec((i64)g_tl_f1);
    say(", every tessellated draw issued + its outcome"); if (g_tl_plo) { say(", and other draws with PS "); say_hex(g_tl_plo); say(".."); say_hex(g_tl_phi); } say(" -> ngf_tesslog.tsv\n"); }
static u32 w46_tl_pre(const void *sp, u8 kind, u32 count) {   /* ngf_shader.c nsh_dc_draw, before ngf_c5_tdraw (game draw thread) */
    if (!g_ngf_tl || !tl_in()) return 0;
    const NgfSt *s = (const NgfSt *)sp; TlCur *c = tl_slot(1); if (!c) return 0;
    c->on = 1; c->nr = 0; c->seq = __atomic_add_fetch(&g_tl_seq, 1, __ATOMIC_RELAXED); c->fl = (u32)g_c5_fl; c->kind = kind; c->count = count; c->inst = s->ninst; c->stages = s->tess.stages;
    c->ls = s->tess.ls; c->hs = s->tess.hs; c->vs = s->vs; c->ps = s->ps; return 1; }
static void w46_tl_why(u32 r) {   /* ngf_c5.c c5_tcnt: a reason counted for the current tessellated draw of this thread */
    if (!g_ngf_tl) return; TlCur *c = tl_slot(0); if (!c || !c->on) return;
    if (c->nr < TL_R) c->r[c->nr] = (u8)r; c->nr++; }
static void w46_tl_post(void) {   /* after ngf_c5_tdraw */
    TlCur *c = tl_slot(0); if (!c || !c->on) return; c->on = 0;
    int rec = 0; for (u32 i = 0; i < c->nr && i < TL_R; i++) if (c->r[i] == C5T_REC) rec = 1;
    feas_lock(&g_tl_lk); tl_say(); tl_row(c, 'T'); g_tl_tess++; if (rec) g_tl_rec++; if (c->nr > TL_R) g_tl_trunc++;
    if (c->fl != g_tl_ff) { g_tl_ff = c->fl; g_tl_ff_seen = 0; g_tl_ff_rec = 0; } g_tl_ff_seen++; if (rec) g_tl_ff_rec++;
    feas_unlock(&g_tl_lk); }
static void w46_tl_other(const void *sp, u8 kind, u32 count) {   /* nsh_dc_draw: a draw NOT on the tessellation path: logged if it has extra stages or its PS is in range */
    if (!g_ngf_tl || !tl_in()) return;
    const NgfSt *s = (const NgfSt *)sp;
    if (!s->tess.stages && !(g_tl_plo && s->ps >= g_tl_plo && s->ps <= g_tl_phi)) return;
    TlCur c; mem_fill(&c, 0, sizeof c); c.tid = GetCurrentThreadId(); c.seq = __atomic_add_fetch(&g_tl_seq, 1, __ATOMIC_RELAXED); c.fl = (u32)g_c5_fl; c.kind = kind; c.count = count; c.inst = s->ninst;
    c.stages = s->tess.stages; c.ls = s->tess.ls; c.hs = s->tess.hs; c.vs = s->vs; c.ps = s->ps;
    feas_lock(&g_tl_lk); tl_say(); tl_row(&c, 'O'); g_tl_oth++; feas_unlock(&g_tl_lk); }
static void w46_tl_frame(u32 n) {   /* ngf_rtdump.c w46_rtdump, frame end */
    (void)n; if (!g_ngf_tl) return;
    u32 fl = (u32)g_c5_fl;
    feas_lock(&g_tl_lk);
    if (g_tl_ff != ~0u && g_tl_ff >= g_tl_f0 && g_tl_ff <= g_tl_f1 && g_tl_ff_seen) {
        say("  w46 TESS-LOG: NGF frame "); say_dec((i64)g_tl_ff); say(": tessellated draws issued "); say_dec((i64)g_tl_ff_seen); say(", recorded "); say_dec((i64)g_tl_ff_rec); say("\n"); g_tl_ff_seen = 0; }
    if (!g_tl_chk && fl > g_tl_f1) { g_tl_chk = 1;
        if (!g_tl_rows) say("*** w46 TESS-LOG: no draw logged in the listed frames (no tessellated draw issued there, or the option never engaged)\n");
        if (g_tl_fh) { plat_close(g_tl_fh); g_tl_fh = 0; } }
    feas_unlock(&g_tl_lk); }
static void w46_tl_report(void) {   /* ngf_rtrb.c w46_rtrb_report (exit + fail-fast) */
    if (!g_ngf_tl) return;
    say("  w46 TESS-LOG (--ngf-tess-log "); say_dec((i64)g_tl_f0); say(":"); say_dec((i64)g_tl_f1); say(", dev): rows "); say_dec((i64)g_tl_rows); say(", tessellated draws "); say_dec((i64)g_tl_tess);
    say(" (recorded "); say_dec((i64)g_tl_rec); say("), other draws logged "); say_dec((i64)g_tl_oth); say(", outcome lists truncated "); say_dec((i64)g_tl_trunc); say(", threads without a slot "); say_dec((i64)g_tl_nos); say("\n"); }
