/* ngf_rtrb.c - w46_m9_6 T16 (coordinator GO 6 Dec ~20:15; owner w46): --ngf-rt-readback N (development, default OFF; needs --ngf-only
   --ngf-s4). Included at the end of ngf_cbdump.c (ngf_c5.c unity part: C5, ngf_res registry, ngf_mem P1 API, S4).
   WHAT: NGF renders a colour target into its own GPU image; when the game reads that target's memory through the CPU (Q38: a 32x8
   R16_FLOAT target at 0x24f572700 / 0x24f572900, double-buffered per frame, written to game memory by E6 in shadow runs and NEVER by
   NGF-only), the game memory keeps stale bytes. This copies such targets back to game memory at GPU completion, before the label the
   game waits on.
   RULE (cheap, general): every colour target of an executed NGF pass whose game memory size (pitch x height x texel bytes of the
   game's format, from setRenderTarget) is <= N bytes (option value, default 4096, max 65536) and whose base is a registered surface
   (the registry knows its tile mode / pitch). CPU reads cannot be observed (no page protection, by rule), so size is the proxy:
   readback / reduction targets are tiny; the scene, bloom and shadow targets are far larger.
   PATH (P1 write-back API as a CALLER only, no change inside ngf_mem.c):
     1. record (c5_end_t hook): image id -> game base / size / format note (my table).
     2. pass end (c5_pass_rb hook, submit thread, outside the pass): UDR_OP_READBACK of the image with my tag; the entry carries the
        execution serial (g_nm_xser + 1 = the marker after this frame's FLUSH, the same tag as P1's write-back pieces).
     3. backend thread (ngf_c5_readback hook): the linear bytes -> the entry (no lock but the entry state).
     4. S4 thread (s4_wb_upto, my file): after P1's nm_wb_drain_upto(v) answered 1, entries with serial <= v are re-tiled to the game's
        layout (udr_retile, registry tile mode / pitch) and stored with nm_own_write (P1's own-store note: write tracking renews its
        baselines) BEFORE S4 writes the labels of v. An entry not yet delivered holds S4 (answer 0, counted 'late'); an entry whose
        frame marker completed > 200 ms ago without a delivery is 'lost' (counted, never blocks; nothing is marked complete by it).
   Native Windows / Vulkan only: no PS4 register words, command words or E6 state. */
enum { RTRB_N = 256, RTRB_TAG = 0x4E3A0000, RTRB_NOTE_N = 4096 };
enum { RTE_FREE = 0, RTE_EMIT = 1, RTE_READY = 2, RTE_DONE = 3 };   /* n230: DONE = stored into game memory early (EAGER) */
static u32 g_rtrb_eager; static volatile int g_rtrb_alk; static volatile u64 g_rtrb_en[2];   /* n230 RTRB EAGER (--ngf-rtrb-eager, dev): store at delivery / count stored early, stored at frame completion */
typedef struct { u64 base; u32 w, h, fmt, bytes; } RtrbNote;   /* id -> game target */
typedef struct { volatile u32 st; u32 serial, id, w, h, fmt, nb, iw, ih, ifmt, fl; u64 base, t_pend; } RtrbE;   /* fl: the NGF frame (C5 flip) of the pass (w46_m9_6b trace) */
static void rtrb_trace(const RtrbE *e, const char *what, u64 sz, const u8 *b); static void rtrb_apply(RtrbE *e, u32 slot);
static u32 g_rtrb_nid[RTRB_NOTE_N]; static RtrbNote g_rtrb_note[RTRB_NOTE_N]; static volatile int g_rtrb_nlk;
static RtrbE g_rtrb_e[RTRB_N]; static u8 *g_rtrb_buf; static u32 g_rtrb_head, g_rtrb_tail;   /* head: submit thread; tail: S4 thread */
static u64 g_rtrb_emit, g_rtrb_appl, g_rtrb_bytes, g_rtrb_late, g_rtrb_lost, g_rtrb_full, g_rtrb_nolay, g_rtrb_fmtx, g_rtrb_big, g_rtrb_stray, g_rtrb_rbfail, g_rtrb_waits, g_rtrb_lin, g_rtrb_over;
static u32 g_rtrb_fser, g_rtrb_fn, g_rtrb_fmax, g_rtrb_fbmax; static u64 g_rtrb_frames, g_rtrb_fb; static u32 g_rtrb_logn, g_rtrb_said;
#include "ngf_phash.c"
#include "ngf_cefill.c"   /* w46_m9_9 --ngf-cefill (hooks: ngf_c5.c note / commit x2 / submit, ngf.c write / init / dump, ngf_rtdump.c frame end) */
static void w47_cw_cfdrop(NgfC5W *cw) {   /* hi4: a returned block's draw is over (committed: its CEFILL notes are already gone; abandoned: they must never
                                            reach a later draw, which a reused calloc address could also cause) -> drop any pending notes keyed by it */
    if (!g_ngf_cefill || !g_cf_ref) return;
    u32 h0 = (u32)(((u64)cw >> 4) * 2654435761u) & (CF_PN - 1); int f = 0;
    for (u32 n = 0; n < CF_PN && !f; n++) if (__atomic_load_n(&g_cf_p[(h0 + n) & (CF_PN - 1)].cw, __ATOMIC_ACQUIRE) == cw) f = 1;   /* (only this thread adds notes for its own block) */
    if (!f) return;
    cf_lock(); for (u32 n = 0; n < CF_PN; n++) { CfPend *c = &g_cf_p[(h0 + n) & (CF_PN - 1)]; if (c->cw == cw) { c->cw = 0; c->nj = 0; } } cf_unlock();
    __atomic_add_fetch(&g_w47_cwc[2], 1, __ATOMIC_RELAXED);
}
#include "ngf_tesslog.c"   /* w46_m9_11 --ngf-tess-log (hooks: ngf_shader.c nsh_dc_draw x2, ngf_c5.c c5_tcnt, ngf_rtdump.c frame end, w46_rtrb_report) */
#include "ngf_bindrb.c"   /* w46_m9_8 --ngf-bindrb (frame-end hook in ngf_rtdump.c, read-back tags routed below) */
//   /* w46_m9_7 --ngf-phash (shares the hooks below) */
static void rtrb_parse(const char *s) {
    u64 v = 0; while (*s >= '0' && *s <= '9') v = v * 10 + (u64)(*s++ - '0');
    if (!v) v = 4096; if (v > 65536) v = 65536; g_ngf_rtrb = (u32)v;
}
static void rtrb_nlock(void) { while (__atomic_exchange_n(&g_rtrb_nlk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static void rtrb_nunlock(void) { __atomic_store_n(&g_rtrb_nlk, 0, __ATOMIC_RELEASE); }
static int rtrb_active(void) {
    if (!g_ngf_rtrb) return 0;
    if (!g_rtrb_said) { g_rtrb_said = 1;
        if (!g_ngf_only || !g_ngf_s4) { say("  w46 RT-READBACK (--ngf-rt-readback, dev): NOT active - needs --ngf-only and --ngf-s4 (the copy is applied on S4's completion path)\n"); g_ngf_rtrb = 0; return 0; }
        g_rtrb_buf = (u8 *)calloc(RTRB_N, g_ngf_rtrb);
        if (!g_rtrb_buf) { say("  w46 RT-READBACK: no memory - option OFF\n"); g_ngf_rtrb = 0; return 0; }
        say("  w46 RT-READBACK (--ngf-rt-readback, dev, w46_m9_6): ACTIVE (m9_6c: exact game footprint) - colour targets <= "); say_dec((i64)g_ngf_rtrb);
        say(" bytes of game memory are read back after their pass and stored to game memory (re-tiled) on S4's completion path before the labels of their frame\n"); }
    return 1;
}
/* 1. record: id -> game target (any record thread) */
static void w46_rtrb_note(u32 id, u64 base, u32 w, u32 h, u32 fmt) {
    if (!id || !base || !w || !h || !fmt) return;
    if (!g_rtrb_buf && !g_ngf_phash) return;   /* activated by the submit thread's first pass end (w46_rtrb_pass) */
    u64 nb = (u64)w * h * udr_format_bytes(fmt); if (!nb || (nb > g_ngf_rtrb && !g_ngf_phash)) return;   /* m9_7: --ngf-phash notes every size (the base column) */
    u32 k = (id * 2654435761u) >> 20 & (RTRB_NOTE_N - 1);
    rtrb_nlock();
    for (u32 n = 0; n < RTRB_NOTE_N; n++, k = (k + 1) & (RTRB_NOTE_N - 1))
        if (!g_rtrb_nid[k] || g_rtrb_nid[k] == id) { g_rtrb_nid[k] = id; RtrbNote *t = &g_rtrb_note[k]; t->base = base; t->w = w; t->h = h; t->fmt = fmt; t->bytes = (u32)nb; break; }
    rtrb_nunlock();
}
static int rtrb_get(u32 id, RtrbNote *o) {
    u32 k = (id * 2654435761u) >> 20 & (RTRB_NOTE_N - 1); int r = 0;
    rtrb_nlock();
    for (u32 n = 0; n < RTRB_NOTE_N; n++, k = (k + 1) & (RTRB_NOTE_N - 1)) { if (!g_rtrb_nid[k]) break; if (g_rtrb_nid[k] == id) { *o = g_rtrb_note[k]; r = 1; break; } }
    rtrb_nunlock(); return r;
}
/* 2. pass end (submit thread, inside c5_execute_b, the pass already ended) */
static void w46_rtrb_pass(const void *pv) {
    if (g_ngf_phash) w46_ph_pass((const UdrBeginPass *)pv);   /* w46_m9_7 */
    if (!g_ngf_rtrb) return;
    if (!g_rtrb_said) rtrb_active();   /* one thread: the submit thread */
    if (!g_rtrb_buf) return;
    const UdrBeginPass *p = (const UdrBeginPass *)pv;
    for (u32 i = 0; i < p->ncolor && i < 8; i++) { u32 id = p->color[i].image; RtrbNote t; if (!id || !rtrb_get(id, &t) || t.bytes > g_ngf_rtrb) continue;
        c5_lock(); u32 ser = g_nm_xser + 1; c5_unlock();
        if (ser != g_rtrb_fser) { if (g_rtrb_fn) { g_rtrb_frames++; if (g_rtrb_fn > g_rtrb_fmax) g_rtrb_fmax = g_rtrb_fn; if (g_rtrb_fb > g_rtrb_fbmax) g_rtrb_fbmax = (u32)g_rtrb_fb; } g_rtrb_fser = ser; g_rtrb_fn = 0; g_rtrb_fb = 0; }
        RtrbE *e = &g_rtrb_e[g_rtrb_head % RTRB_N];
        if (g_rtrb_head - __atomic_load_n(&g_rtrb_tail, __ATOMIC_ACQUIRE) >= RTRB_N || __atomic_load_n(&e->st, __ATOMIC_ACQUIRE) != RTE_FREE) { g_rtrb_full++; continue; }
        e->serial = ser; e->fl = (u32)g_c5_fl; e->id = id; e->base = t.base; e->w = t.w; e->h = t.h; e->fmt = t.fmt; e->nb = 0; e->t_pend = 0;
        __atomic_store_n(&e->st, RTE_EMIT, __ATOMIC_RELEASE);
        UdrReadback r = {id, 0, 0, RTRB_TAG + g_rtrb_head % RTRB_N}; c5_emit_rec(UDR_OP_READBACK, &r, sizeof r);
        __atomic_store_n(&g_rtrb_head, g_rtrb_head + 1, __ATOMIC_RELEASE);
        g_rtrb_emit++; g_rtrb_fn++; g_rtrb_fb += t.bytes; }
}
/* 3. backend thread: the image's bytes (linear, rows tightly packed) */
static int w46_rtrb_rb(u32 tag, u32 w, u32 h, u32 fmt, const void *px, u64 bytes) {
    if (tag >= BRB_TAG && tag < BRB_TAG + BRB_RING) { if (g_ngf_bindrb) w46_brb_rb(tag, w, h, fmt, px, bytes); return 1; }   /* w46_m9_8 */
    if (tag >= PH_TAG && tag < PH_TAG + PH_N) { if (g_ngf_phash | g_ngf_ddraw | g_ngf_gbuf | g_ngf_simg) w46_ph_rb(tag, w, h, fmt, px, bytes); return 1; }   /* w46_m9_7 */
    if (tag < RTRB_TAG || tag >= RTRB_TAG + RTRB_N) return 0;
    RtrbE *e = &g_rtrb_e[tag - RTRB_TAG];
    if (!g_rtrb_buf || __atomic_load_n(&e->st, __ATOMIC_ACQUIRE) != RTE_EMIT) { g_rtrb_stray++; return 1; }
    if (!px || bytes > g_ngf_rtrb) { g_rtrb_big++; e->nb = 0; }
    else { mem_copy(g_rtrb_buf + (u64)(tag - RTRB_TAG) * g_ngf_rtrb, px, bytes); e->nb = (u32)bytes; }
    e->iw = w; e->ih = h; e->ifmt = fmt;
    if (g_rtrb_eager) {   /* n230 EAGER: on PS4 the GPU's colour writes land in game memory when the pass ends; store as soon as the bytes arrive
                             (backend thread, right after the GPU finished the pass's work), not at the frame's completion */
        while (__atomic_exchange_n(&g_rtrb_alk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
        rtrb_apply(e, tag - RTRB_TAG); g_rtrb_en[0]++;
        __atomic_store_n(&g_rtrb_alk, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&e->st, RTE_DONE, __ATOMIC_RELEASE); return 1; }
    __atomic_store_n(&e->st, RTE_READY, __ATOMIC_RELEASE);
    return 1;
}
/* the registry's layout of the game surface at base (tile mode, pitch, element bits); 0 = not registered at this exact base */
static int rtrb_layout(u64 base, u32 *tm, u32 *pitch, u32 *bpe, u32 *h) {
    int ok = 0; if (!g_nr_mh || !g_nr_t) return 0;
    nr_lock();
    u32 hh = NR_HASH(base) & (2 * NR_N - 1);
    for (u32 n = 0; n < 2 * NR_N; n++, hh = (hh + 1) & (2 * NR_N - 1)) { NrMh *m = &g_nr_mh[hh]; if (!m->key) break;
        if (m->key == base) { NrImg *c = &g_nr_t[m->slot]; if (c->surf <= 1 || c->d.base != base) continue;
            *tm = c->d.tile_mode; *pitch = c->d.pitch; *bpe = c->d.bpe; *h = c->d.h; ok = 1; break; } }
    nr_unlock(); return ok;
}
/* w50 X1 (exposure flash, dev diagnostic with --ngf-rt-readback): what the game's CPU can see at each flip - the first 16 bytes and a hash of
   every read-back target's game memory, with the serial / NGF frame of the last store into it -> captures/ngf_rtrb_flip.tsv */
enum { RTRB_SB = 4 };
static struct { u64 base; u32 serial, fl, n; } g_rtrb_sb[RTRB_SB];
static void *g_rtrb_ffh; static u32 g_rtrb_fft;
static void rtrb_sb_note(const RtrbE *e) {
    for (u32 i = 0; i < RTRB_SB; i++) if (g_rtrb_sb[i].base == e->base || !g_rtrb_sb[i].base) { g_rtrb_sb[i].base = e->base; g_rtrb_sb[i].serial = e->serial; g_rtrb_sb[i].fl = e->fl; g_rtrb_sb[i].n++; return; }
}
static void rtrb_flip_snap(u64 flip) {
    if (!g_ngf_rtrb || !g_rtrb_buf || !g_rtrb_sb[0].base) return;
    if (!g_rtrb_fft) { g_rtrb_fft = 1; char p[300]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_rtrb_flip.tsv"); p[sb.n] = 0;
        g_rtrb_ffh = plat_open_write(p); if (g_rtrb_ffh) plat_write(g_rtrb_ffh, "flip\tusec\ttarget\tlast_serial\tlast_frame\tstores\thash512\tfirst16\n"); }
    if (!g_rtrb_ffh) return;
    u64 us = plat_ticks() * 1000000ull / plat_ticks_per_sec();
    if (g_rtrb_watch && mem_ok(g_rtrb_watch, 64)) { char L[300]; Sb x = {L, 0, sizeof L - 1};   /* w50 --ngf-rtrb-watch: 64 bytes, serial / frame 0 */
        c5_dec(&x, (i64)flip); sb_s(&x, "\t"); c5_dec(&x, (i64)us); sb_s(&x, "\twatch "); c5_hex(&x, g_rtrb_watch); sb_s(&x, "\t0\t0\t0\t"); c5_hex(&x, cbd_fnv((const u8 *)g_rtrb_watch, 64)); sb_s(&x, "\t");
        cbd_hexb(&x, (const u8 *)g_rtrb_watch, 64); sb_s(&x, "\n"); L[x.n] = 0; plat_write(g_rtrb_ffh, L); }
    for (u32 i = 0; i < RTRB_SB && g_rtrb_sb[i].base; i++) { u64 b = g_rtrb_sb[i].base; if (!mem_ok(b, 512)) continue;
        char L[300]; Sb x = {L, 0, sizeof L - 1};
        c5_dec(&x, (i64)flip); sb_s(&x, "\t"); c5_dec(&x, (i64)us); sb_s(&x, "\t"); c5_hex(&x, b); sb_s(&x, "\t"); c5_dec(&x, g_rtrb_sb[i].serial); sb_s(&x, "\t");
        c5_dec(&x, g_rtrb_sb[i].fl); sb_s(&x, "\t"); c5_dec(&x, g_rtrb_sb[i].n); sb_s(&x, "\t"); c5_hex(&x, cbd_fnv((const u8 *)b, 512)); sb_s(&x, "\t");
        cbd_hexb(&x, (const u8 *)b, 16); sb_s(&x, "\n"); L[x.n] = 0; plat_write(g_rtrb_ffh, L); }
}
/* w50 X1: draws / dispatches that bind the read-back targets' game memory as a texture or buffer (counted; first 12 logged) */
static volatile u64 g_rtrb_bn[2]; static volatile u32 g_rtrb_bl;
static void rtrb_bind_note(const u32 *w, u32 dw, u32 type) {
    if (!g_rtrb_sb[0].base) return;
    u64 b = 0; int tex = 0;
    if (dw >= 8 && (type == UDR_BIND_SAMPLED_IMAGE || type == UDR_BIND_COMBINED || type == UDR_BIND_STORAGE_IMAGE)) { UdrTexDesc d; if (udr_tsharp_decode(w, &d) || !d.base) return; b = d.base; tex = 1; }
    else if (type == UDR_BIND_UNIFORM_BUFFER || type == UDR_BIND_STORAGE_BUFFER) b = (u64)w[0] | ((u64)(w[1] & 0xFFF) << 32);
    else return;
    for (u32 i = 0; i < RTRB_SB && g_rtrb_sb[i].base; i++) if (b >= g_rtrb_sb[i].base - 0x1000 && b < g_rtrb_sb[i].base + 0x1000) {
        __atomic_add_fetch(&g_rtrb_bn[tex], 1, __ATOMIC_RELAXED);
        if (__atomic_add_fetch(&g_rtrb_bl, 1, __ATOMIC_RELAXED) <= 12) { char t[20]; say("  w50 X1: read-back target memory bound as "); say(tex ? "TEXTURE" : "BUFFER"); say(" base 0x"); nsh_hex16(t, b); say(t);
            say(" (target 0x"); nsh_hex16(t, g_rtrb_sb[i].base); say(t); say(") type "); say_dec((i64)type); say(" flip "); say_dec((i64)g_ngf_flips); say("\n"); }
        return; }
}
static void rtrb_apply(RtrbE *e, u32 slot) {
    if (!e->nb) { g_rtrb_rbfail++; return; }
    u32 tm = 0, pitch = 0, bpe = 0, lh = 0;
    if (!rtrb_layout(e->base, &tm, &pitch, &bpe, &lh)) { g_rtrb_nolay++; return; }
    u32 ib = udr_format_bytes(e->ifmt);
    if (!ib || bpe != ib * 8 || (u64)e->iw * e->ih * ib > e->nb) { g_rtrb_fmtx++; return; }
    /* w46_m9_6c (Q40a: m9_6b stored 1024 B into the 512 B 16(32)x8 R16F target - udr_tiled_size pads a LINEAR_ALIGNED pitch to 64
       elements; the rows landed at a 128 B stride and ran into the other double buffer + the SSBO at +0x500): the game surface is
       exactly setRenderTarget pitch x height x texel bytes (e->w, e->h, e->fmt); nothing outside it is ever written. */
    u32 gp = e->w, gb = udr_format_bytes(e->fmt); u64 fp = (u64)gp * e->h * gb;   /* game footprint */
    if (!gb || gb != ib || !fp || fp > g_ngf_rtrb || !mem_ok(e->base, fp)) { g_rtrb_big++; return; }
    u32 h = e->h < e->ih ? e->h : e->ih, w = gp < e->iw ? gp : e->iw;   /* the image's texels that the game surface holds */
    if (lh && lh < h) h = lh;
    static u8 lin[65536], til[262144];
    const u8 *src = g_rtrb_buf + (u64)slot * g_ngf_rtrb;
    u64 sz = fp;
    if (tm == 8 || tm >= 27) {   /* linear: rows at the GAME pitch; only the image's texels of each row are written */
        for (u32 y = 0; y < h; y++) nm_own_write(e->base + (u64)y * gp * gb, src + (u64)y * e->iw * ib, (u32)((u64)w * ib));   /* P1 API: NGF's own store */
        g_rtrb_lin++;
    } else {   /* tiled: only when the tiled layout of the game pitch fits the game footprint exactly-or-less */
        u64 ts = udr_tiled_size(tm, bpe, gp, e->h, 1);
        if (!ts || ts > fp) { g_rtrb_over++; return; }
        for (u32 y = 0; y < h; y++) mem_copy(lin + (u64)y * w * ib, src + (u64)y * e->iw * ib, (u64)w * ib);   /* the image rows -> w x h */
        mem_copy(til, (const void *)e->base, ts);   /* bytes the tiling does not cover stay as they are */
        udr_retile(lin, til, ts, w, h, 1, bpe, tm, gp);
        nm_own_write(e->base, til, (u32)ts);   /* P1 API: NGF's own store (write-tracking baselines renewed) */
        (void)pitch; }
    mem_copy(til, (const void *)e->base, sz);   /* the game memory as stored (trace / cbdump) */
    if (g_ngf_cbdump) w46_cbd_g2r(4, e->base, sz, til);
    g_rtrb_appl++; g_rtrb_bytes += sz; rtrb_trace(e, "stored", sz, til);
    rtrb_sb_note(e);   /* w50 X1 */
    if (g_rtrb_logn < 8) { g_rtrb_logn++; char t[20];
        say("  w46 RT-READBACK: serial "); say_dec((i64)e->serial); say(" target 0x"); nsh_hex16(t, e->base); say(t); say(" "); say_dec((i64)w); say("x"); say_dec((i64)h);
        say(" format "); say_dec((i64)e->ifmt); say(" tile mode "); say_dec((i64)tm); say(" pitch "); say_dec((i64)pitch); say(", "); say_dec((i64)sz); say(" bytes stored; first 16 bytes");
        for (u32 q = 0; q < 16 && q < sz; q++) { static const char hx[] = "0123456789abcdef"; char c3[4] = {' ', hx[til[q] >> 4], hx[til[q] & 15], 0}; say(c3); } say("\n"); }
}
/* w46_m9_6b (coordinator T17, 6 Dec): one line per entry in captures/ngf_rtrb.tsv (S4 thread): NGF frame, serial, state, target,
   bytes stored, FNV hash and the first 16 bytes of the stored game memory - the state of each copy-back by frame (menu flash check). */
static void *g_rtrb_fh; static u32 g_rtrb_fht;
static void rtrb_trace(const RtrbE *e, const char *what, u64 sz, const u8 *b) {
    if (!g_rtrb_fht) { g_rtrb_fht = 1; char p[300]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_rtrb.tsv"); p[sb.n] = 0;
        g_rtrb_fh = plat_open_write(p); if (g_rtrb_fh) plat_write(g_rtrb_fh, "frame\tserial\tstate\ttarget\tw\th\tfmt\tbytes\thash\tfirst16\n"); }
    if (!g_rtrb_fh) return;
    char L[300]; Sb x = {L, 0, sizeof L - 1};
    c5_dec(&x, e->fl); sb_s(&x, "\t"); c5_dec(&x, e->serial); sb_s(&x, "\t"); sb_s(&x, what); sb_s(&x, "\t"); c5_hex(&x, e->base); sb_s(&x, "\t");
    c5_dec(&x, e->iw); sb_s(&x, "\t"); c5_dec(&x, e->ih); sb_s(&x, "\t"); c5_dec(&x, e->ifmt); sb_s(&x, "\t"); c5_dec(&x, (i64)sz); sb_s(&x, "\t");
    if (b && sz) { c5_hex(&x, cbd_fnv(b, sz)); sb_s(&x, "\t"); cbd_hexb(&x, b, (u32)(sz < 16 ? sz : 16)); } else sb_s(&x, "-\t-");
    sb_s(&x, "\n"); L[x.n] = 0; plat_write(g_rtrb_fh, L);
}
/* 4. S4 thread: 1 = every entry with serial <= v is stored (or lost); 0 = one is still on its way (S4 retries).
   n234 ELRTRB (audit w5 F1): by_idx = 1 -> instead of the serial limit, every entry with ring index < ilim (the entries emitted before an EARLYLBL split). */
static int rtrb_upto_l(u32 v, int by_idx, u32 ilim) {
    if (!g_ngf_rtrb || !g_rtrb_buf) return 1;
    for (;;) { u32 t = g_rtrb_tail; if (t == __atomic_load_n(&g_rtrb_head, __ATOMIC_ACQUIRE)) return 1;
        if (by_idx && (int)(t - ilim) >= 0) return 1;   /* audit w5 F1: emitted after the split */
        RtrbE *e = &g_rtrb_e[t % RTRB_N]; u32 st = __atomic_load_n(&e->st, __ATOMIC_ACQUIRE);
        if (st == RTE_FREE) return 1;   /* (being filled by the submit thread: head not yet advanced) */
        if (!by_idx && (int)(e->serial - v) > 0) return 1;
        if (st == RTE_EMIT && udr_async_readback && g_nr_vk) { udr_poll_arb(g_nr_vk); st = __atomic_load_n(&e->st, __ATOMIC_ACQUIRE); }   /* w50 ARB poll */
        if (st == RTE_EMIT) {
            u32 done = g_nr_vk ? udr_marker_done(g_nr_vk) : 0;
            if (!e->t_pend) { e->t_pend = plat_ticks(); g_rtrb_late++; }
            g_rtrb_waits++;
            if ((int)(done - e->serial) < 0 || plat_ticks() - e->t_pend < plat_ticks_per_sec() / 5) return 0;
            g_rtrb_lost++; rtrb_trace(e, "LOST", 0, 0); }   /* marker done > 200 ms ago, nothing delivered: the readback failed - counted, never blocks */
        else if (st == RTE_READY) { while (__atomic_exchange_n(&g_rtrb_alk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); rtrb_apply(e, t % RTRB_N); g_rtrb_en[1]++; __atomic_store_n(&g_rtrb_alk, 0, __ATOMIC_RELEASE); }   /* (RTE_DONE: already stored early by EAGER) */
        __atomic_store_n(&e->st, RTE_FREE, __ATOMIC_RELEASE);
        __atomic_store_n(&g_rtrb_tail, t + 1, __ATOMIC_RELEASE); }
}
static int w46_rtrb_upto(u32 v) { return rtrb_upto_l(v, 0, 0); }
/* n234 ELRTRB (audit w5 F1; --ngf-early-label-rtrb, dev, OFF) (EARLYLBL x RT-READBACK): an early label (w50 EARLYLBL, sc_step_early) completes with its split's tag, not with the frame's
   marker, so s4_wb_upto -> w46_rtrb_upto never ran before it: the small colour targets the game reads with the CPU (Q38 exposure target)
   were stored only at the FRAME's completion, after the early label the game waits on -> the CPU read the previous contents.
   Split side (c5_execute_b, before the early MARKER): the ring head = every read-back emitted so far (the passes before the split).
   S4 side (s4_cb_early_wb): those entries are stored before the early label. A slot overwritten by a later split (more than RTRB_ETN
   splits pending) falls back to the current head: everything emitted so far (later, never earlier). */
enum { RTRB_ETN = 64 };
static volatile u64 g_rtrb_eth[RTRB_ETN];   /* (et << 32) | ring head at split et (submit / flip thread writes, S4 thread reads) */
static void w46_rtrb_split(u32 et) {
    if (!g_ngf_rtrb || !g_rtrb_buf) return;
    __atomic_store_n(&g_rtrb_eth[et & (RTRB_ETN - 1)], (u64)et << 32 | __atomic_load_n(&g_rtrb_head, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
}
static int w46_rtrb_early(u32 et) {   /* S4 thread: 1 = every read-back emitted before split et is stored (or lost) */
    if (!g_ngf_rtrb || !g_rtrb_buf) return 1;
    u64 x = __atomic_load_n(&g_rtrb_eth[et & (RTRB_ETN - 1)], __ATOMIC_ACQUIRE);
    u32 lim = (u32)(x >> 32) == et ? (u32)x : __atomic_load_n(&g_rtrb_head, __ATOMIC_ACQUIRE);
    u32 t0 = g_rtrb_tail; int r = rtrb_upto_l(0, 1, lim);
    g_n234_elr_n[0]++; if (g_rtrb_tail != t0) g_n234_elr_n[1]++; if (!r) g_n234_elr_n[2]++;   /* n234 ELRTRB: [checks, of them stored read-backs first, of them held the label] */
    return r;
}
static void w46_rtrb_report(void) {   /* from s4_report (exit + fail-fast) */
    say("  n234 ELRTRB: "); say(g_ngf_el_rtrb ? "ON" : "off"); say(" - early-label checks of split read-backs "); say_dec((i64)g_n234_elr_n[0]); say(", of them read-backs stored first "); say_dec((i64)g_n234_elr_n[1]); say(", label held (retry) "); say_dec((i64)g_n234_elr_n[2]); say("\n");   /* n234 (audit w5 F1) */
    say("  n230 RTRB EAGER: "); say(g_rtrb_eager ? "ON" : "off"); say(" - stored at delivery "); say_dec((i64)g_rtrb_en[0]); say(", stored at frame completion "); say_dec((i64)g_rtrb_en[1]); say("\n");
    w46_tl_report();   /* w46_m9_11 --ngf-tess-log (dev, OFF): prints nothing when off */
    if (!g_rtrb_said || !g_rtrb_buf) return;
    say("  w46 RT-READBACK (--ngf-rt-readback "); say_dec((i64)g_ngf_rtrb); say(", dev): targets read back "); say_dec((i64)g_rtrb_emit); say(", stored "); say_dec((i64)g_rtrb_appl);
    say(" ("); say_dec((i64)g_rtrb_bytes); say(" bytes), frames with read-backs "); say_dec((i64)g_rtrb_frames); say(" (most per frame "); say_dec((i64)g_rtrb_fmax); say(" targets / "); say_dec((i64)g_rtrb_fbmax);
    say(" bytes); late (S4 waited for the delivery) "); say_dec((i64)g_rtrb_late); say(" ("); say_dec((i64)g_rtrb_waits); say(" waits), LOST "); say_dec((i64)g_rtrb_lost);
    say("; skipped: no registry layout "); say_dec((i64)g_rtrb_nolay); say(", format mismatch "); say_dec((i64)g_rtrb_fmtx); say(", too big "); say_dec((i64)g_rtrb_big); say(", tiled layout over the target "); say_dec((i64)g_rtrb_over); say(" (linear rows at the game pitch "); say_dec((i64)g_rtrb_lin); say(")");
    say(", w50 X1 binds of the targets' memory: textures "); say_dec((i64)g_rtrb_bn[1]); say(" buffers "); say_dec((i64)g_rtrb_bn[0]);
    say(", empty read-back "); say_dec((i64)g_rtrb_rbfail); say(", ring full "); say_dec((i64)g_rtrb_full); say(", stray "); say_dec((i64)g_rtrb_stray); say("\n");
}
