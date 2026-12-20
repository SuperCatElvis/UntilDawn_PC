/* ngf_stale.c - w46_m9_4d T16 stale-input diagnostic (--ngf-stale F, development, default OFF; class C, measurement only: nothing
   executed or written changes, no wait added). Included at the end of ngf_rtdump.c (no extra include line in ngf_c5.c).
   Why (T16, coordinator 6 Dec): NGF-only gameplay is blurred / unlit / exposure varies run to run, while the shadow run (E6 executes
   the game's GPU work and its results reach game memory) is correct with the same NGF bindings (Q33). Hypothesis b: NGF reads game
   memory whose last writer was an NGF GPU pass before (or without) that result reaching game memory.
   What: for NGF frame F (the flip count of the records / reads), every NGF read of game memory is checked against a table of NGF GPU
   writes (kept from the start of the run while the option is on):
     readers  bind  = a buffer binding at submission (only the bytes NOT covered by the GPU-written interval list, i.e. the bytes the
                      span copy takes from RAM); bindw = the RAM-seeded part of a written binding (same rule);
              dyntex / fresh = a texture made from game memory at record time (ngf_c5.c c5_dyntex call sites);
              res0..3 = a registry texture level uploaded from game memory (ngf_res.c nr_upload_from: 0 lump, 1 default, 2 streamed, 3 SetBase).
     writers  buf   = a written buffer binding (ngf_mem.c submit loop), written back by P1's write-back (tag = execution serial);
              rt / depth = a colour / depth target base of an executed record (from its diagnostic row; bytes = pw * ph * texel size of the
                      registered format (w46_m9_5b; was * 4); tiling padding ignored);
              stor  = a storage-image base C5 noted this flip (g_c5_lw; size unknown -> matched on the base only).
   State at the read (newest overlapping writer):
     delivered = P1's write-back applied a piece with tag >= the write's tag before the read (RAM had that GPU result);
     stale     = the newest write was not written back yet, an OLDER NGF write of the range was (RAM holds an older GPU result);
     pending   = not written back yet, no older delivery either;
     never     = no write-back path (rt / depth / stor: NGF never writes images to game memory) or the write-back failed (P1 wbad);
     cpu       = the write-back skipped it because the CPU wrote those bytes later (RAM = the CPU's data, the game's own order).
   Final (at the dump, F + 8 flips): late = stale / pending at the read but delivered afterwards; never = still not delivered.
   File: Logs\captures\ngf_stale_F.tsv (one row per read with an NGF writer; header lists the columns) + a summary line in the log
   (reads checked, bytes, rows per state). The writer table is a ring (STL_WN entries), page-indexed (64 KB pages, STL_PK newest
   per bucket): very old writers can be missed -> 'pending' / 'never' are upper bounds only in that sense; counted (stl_lost).
   Hooks (w46_m9_4d, one line each, reported): ngf_mem.c submit loop (w46_stl_bind) and write-back drain (w46_stl_wb), both under
   #ifndef NMH_SRC; ngf_c5.c dyntex and fresh call sites (w46_stl_tex); ngf_res.c nr_upload_from (w46_stl_res); ngf_rtdump.c
   w46_rtdump calls w46_stl_frame (own file). Native code only: no PS4 state, no command words, nothing from E6. */
enum { STL_WN = 1 << 18, STL_PN = 1 << 16, STL_PK = 16, STL_PMAX = 1024, STL_BN = 4096, STL_RN = 32768, STL_FD = 8, STL_FS = 2048 };
enum { STW_BUF = 1, STW_RT, STW_DEP, STW_STOR };
enum { STR_BIND = 1, STR_BINDW, STR_DYN, STR_FRESH, STR_RES0 };
enum { STS_DEL = 1, STS_STALE, STS_PEND, STS_NEVER, STS_CPU };
typedef struct { u64 a, e, ps, wbb; u32 tag, fl, rec, kind, wbt, wbfl; u8 bad, cpu, pad[6]; } StlW;
typedef struct { u64 ps, ra, rn, ovb; u32 site, rec, kind, ep, tw, th, tf, wi, st, wbt, done, nold, wbfl, pad; } StlR;
static StlW *g_stl_w; static u32 g_stl_nw; static u32 (*g_stl_pg)[STL_PK]; static u8 *g_stl_pgn; static u32 g_stl_big[STL_BN], g_stl_nbig;
static StlR *g_stl_r; static u32 g_stl_nr, g_stl_dumped, g_stl_said; static volatile u32 g_stl_lk;
static u64 g_stl_nck[8], g_stl_bck[8], g_stl_span, g_stl_lost, g_stl_rovf;
static u64 g_stl_fs[STL_FS]; static u64 g_stl_fsfl;
static void stl_parse(const char *q) {   /* e3_loader.c option parser: --ngf-stale F (NGF frame number) */
    u64 v = 0; while (*q >= '0' && *q <= '9') v = v * 10 + (u64)(*q++ - '0');
    if (!v || v > 0xFFFFFFF0ull) return;
    g_stl_w = (StlW *)malloc((size_t)STL_WN * sizeof(StlW)); g_stl_pg = (u32 (*)[STL_PK])malloc((size_t)STL_PN * sizeof *g_stl_pg);
    g_stl_pgn = (u8 *)malloc(STL_PN); g_stl_r = (StlR *)malloc((size_t)STL_RN * sizeof(StlR));
    if (!g_stl_w || !g_stl_pg || !g_stl_pgn || !g_stl_r) { say("  w46 STALE (--ngf-stale): no memory for the tables - option OFF\n"); return; }
    h_memset(g_stl_w, 0, (u64)STL_WN * sizeof(StlW)); h_memset(g_stl_pg, 0, (u64)STL_PN * sizeof *g_stl_pg); h_memset(g_stl_pgn, 0, STL_PN);
    g_ngf_stale = (u32)v;
}
static void stl_lock(void) { while (__atomic_exchange_n(&g_stl_lk, 1, __ATOMIC_ACQUIRE)) plat_sleep_ms(0); }
static void stl_unlock(void) { __atomic_store_n(&g_stl_lk, 0, __ATOMIC_RELEASE); }
static u32 stl_bk(u64 pg) { return (u32)((pg * 0x9E3779B97F4A7C15ull) >> 40) & (STL_PN - 1); }
static int stl_valid(u32 i1) { return i1 && g_stl_nw - (i1 - 1) <= STL_WN && i1 - 1 < g_stl_nw; }   /* entry index + 1, not overwritten */
static void stl_add_l(u64 a, u64 e, u32 kind, u32 tag, u32 fl, u32 rec, u64 ps) {   /* under stl_lock */
    if (e <= a) return;
    u32 i = g_stl_nw++; StlW *w = &g_stl_w[i % STL_WN]; h_memset(w, 0, sizeof *w);
    w->a = a; w->e = e; w->kind = kind; w->tag = tag; w->fl = fl; w->rec = rec; w->ps = ps;
    u64 p0 = a >> 16, p1 = (e - 1) >> 16;
    if (p1 - p0 >= STL_PMAX) { g_stl_big[g_stl_nbig++ % STL_BN] = i + 1; return; }
    for (u64 p = p0; p <= p1; p++) { u32 b = stl_bk(p); u8 s = g_stl_pgn[b]; if (g_stl_pg[b][s % STL_PK] && stl_valid(g_stl_pg[b][s % STL_PK])) g_stl_lost++; g_stl_pg[b][s % STL_PK] = i + 1; g_stl_pgn[b] = (u8)(s + 1); }
}
/* the candidate writers of [a, e): up to cap entry indexes + 1 (deduplicated), from the page buckets and the big list; under stl_lock */
static u32 stl_cand_l(u64 a, u64 e, u32 *out, u32 cap) {
    u32 n = 0; u64 p0 = a >> 16, p1 = (e - 1) >> 16; if (p1 - p0 >= STL_PMAX) p1 = p0 + STL_PMAX - 1;
    for (u64 p = p0; p <= p1; p++) { u32 b = stl_bk(p);
        for (u32 s = 0; s < STL_PK; s++) { u32 i1 = g_stl_pg[b][s]; if (!stl_valid(i1)) continue; const StlW *w = &g_stl_w[(i1 - 1) % STL_WN];
            if (w->a >= e || w->e <= a) continue; u32 k = 0; while (k < n && out[k] != i1) k++; if (k == n && n < cap) out[n++] = i1; } }
    u32 nb = g_stl_nbig < STL_BN ? g_stl_nbig : STL_BN;
    for (u32 j = 0; j < nb; j++) { u32 i1 = g_stl_big[j]; if (!stl_valid(i1)) continue; const StlW *w = &g_stl_w[(i1 - 1) % STL_WN];
        if (w->a >= e || w->e <= a) continue; u32 k = 0; while (k < n && out[k] != i1) k++; if (k == n && n < cap) out[n++] = i1; }
    return n;
}
static int stl_del(const StlW *w) { return w->kind == STW_BUF && !w->bad && (int)(w->wbt - w->tag) >= 0 && w->wbt; }
/* one read of [a, a + n) for frame ep: classify against the newest overlapping NGF writer. iv = subtract the GPU-written interval list
   (buffer bindings: those bytes are served from the span copy, not from RAM). Caller holds no lock. */
static void stl_read(u32 site, u32 rec, u32 kind, u64 ps, u32 ep, u64 a, u64 n, int iv, u32 tw, u32 th, u32 tf) {
    if (!n || ep != g_ngf_stale || g_stl_dumped) return;
    u32 sc = site < 8 ? site : 7; g_stl_nck[sc]++; g_stl_bck[sc] += n;
    u64 e = a + n; u64 ivl[16], ivh[16]; u32 niv = 0; int ivovf = 0;
    if (iv) { c5_lock(); for (u32 i = nm_iv_first(a); i < g_nm_niv && g_nm_ivl[i] < e; i++) { if (niv < 16) { ivl[niv] = g_nm_ivl[i]; ivh[niv] = g_nm_ivh[i]; niv++; } else ivovf = 1; } c5_unlock(); }
    u32 c[64]; stl_lock(); u32 nc = stl_cand_l(a, e, c, 64);
    u32 best = 0; u32 nold = 0, olddel = 0; u64 bov = 0;
    for (u32 k = 0; k < nc; k++) { const StlW *w = &g_stl_w[(c[k] - 1) % STL_WN];
        u64 lo = w->a > a ? w->a : a, hi = w->e < e ? w->e : e, ov = hi - lo;
        for (u32 q = 0; q < niv && ov; q++) { u64 l2 = ivl[q] > lo ? ivl[q] : lo, h2 = ivh[q] < hi ? ivh[q] : hi; if (h2 > l2) ov -= h2 - l2; }
        if (ivovf) ov = 0;   /* > 16 intervals: treated as served (conservative: no false 'stale' row) */
        if (!ov) { g_stl_span++; continue; }
        if (!best) { best = c[k]; bov = ov; continue; }
        const StlW *b = &g_stl_w[(best - 1) % STL_WN];
        if ((int)(w->tag - b->tag) > 0 || (w->tag == b->tag && c[k] > best)) { nold++; if (stl_del(b)) olddel = 1; best = c[k]; bov = ov; }
        else { nold++; if (stl_del(w)) olddel = 1; } }
    if (best) {
        if (g_stl_nr < STL_RN) { const StlW *w = &g_stl_w[(best - 1) % STL_WN]; StlR *r = &g_stl_r[g_stl_nr++]; h_memset(r, 0, sizeof *r);
            r->site = site; r->rec = rec; r->kind = kind; r->ps = ps; r->ep = ep; r->ra = a; r->rn = n; r->ovb = bov; r->tw = tw; r->th = th; r->tf = tf; r->wi = best;
            r->st = w->kind != STW_BUF || w->bad ? STS_NEVER : w->cpu ? STS_CPU : stl_del(w) ? STS_DEL : olddel ? STS_STALE : STS_PEND;
            r->wbt = w->wbt; r->wbfl = w->wbfl; r->done = nr_serial_done(); r->nold = nold; }
        else g_stl_rovf++; }
    stl_unlock();
}
/* ---- hooks ---- */
static void w46_stl_bind(u32 rec, u32 kind, u64 ps, u32 ep, u64 a, u64 n, int wr) {   /* ngf_mem.c submit loop, before nm_bind_i */
    if (!g_ngf_stale || !g_stl_w || !n) return;
    stl_read(wr ? STR_BINDW : STR_BIND, rec, kind, ps, ep, a, n, 1, 0, 0, 0);
    if (wr) { u32 tg = __atomic_load_n(&g_nm_xser, __ATOMIC_RELAXED) + 1; stl_lock(); stl_add_l(a, a + ((n + 3) & ~3ull), STW_BUF, tg, ep, rec, ps); stl_unlock(); }
}
static void w46_stl_wb(u64 a, u64 n, u32 tag, int bad, int cpu) {   /* ngf_mem.c write-back drain: one entry (span piece) applied */
    if (g_ngf_cbdump && !bad) w46_cbd_g2r(3, a, n, 0);   /* w46_m9_5c: a GPU -> game memory delivery */
    if (!g_ngf_stale || !g_stl_w || !n) return;
    u32 c[64]; stl_lock(); u32 nc = stl_cand_l(a, a + n, c, 64);
    for (u32 k = 0; k < nc; k++) { StlW *w = &g_stl_w[(c[k] - 1) % STL_WN]; if (w->kind != STW_BUF || (int)(w->tag - tag) > 0) continue;
        if (bad) { w->bad = 1; continue; } if (cpu) w->cpu = 1;
        u64 lo = w->a > a ? w->a : a, hi = w->e < a + n ? w->e : a + n;
        if ((int)(tag - w->wbt) > 0 || !w->wbt) { w->wbt = tag; w->wbfl = (u32)g_c5_fl; } w->wbb += hi - lo; }
    stl_unlock();
}
static void w46_stl_tex(const void *dp, u64 ps, u32 site) {   /* ngf_c5.c: a texture made from game memory at record time (1 dyntex, 2 fresh) */
    if (!g_ngf_stale || !g_stl_w) return;
    const UdrTexDesc *d = (const UdrTexDesc *)dp; if (!d->base) return;
    u64 bw = d->bc ? (d->w + 3) / 4 : d->w, bh = d->bc ? (d->h + 3) / 4 : d->h, dl = d->depth_or_layers ? d->depth_or_layers : 1;
    u64 n = bw * bh * dl * d->bpe / 8; if (d->nlev > 1) n += n / 3; if (!n) n = 1;
    stl_read(site == 2 ? STR_FRESH : STR_DYN, 0, 0, ps, (u32)g_c5_ep, d->base, n, 0, d->w, d->h, d->fmt);
}
static void w46_stl_res(u64 src, u64 n, u32 kind, u32 w, u32 h, u32 fmt) {   /* ngf_res.c nr_upload_from: one level from memory */
    if (!g_ngf_stale || !g_stl_w) return;
    stl_read(STR_RES0 + (kind < 4 ? kind : 3), 0, 0, 0, (u32)g_c5_ep, src, n, 0, w, h, fmt);
}
/* w46_m9_5b (Q36: the 4 B/texel estimate put a 512x512 cube at 0x237000000 inside the D16 shadow map's range -> 8 false 'never' rows):
   bytes per texel of a UDR format (tiling padding still ignored) */
static u32 stl_bpt(u32 f) {
    switch (f) {
    case UDR_FMT_R8_UNORM: case UDR_FMT_R8_SNORM: case UDR_FMT_R8_UINT: case UDR_FMT_R8_SINT: return 1;
    case UDR_FMT_R8G8_UNORM: case UDR_FMT_R8G8_SNORM: case UDR_FMT_R8G8_UINT: case UDR_FMT_R8G8_SINT: case UDR_FMT_R16_FLOAT: case UDR_FMT_R16_UNORM:
    case UDR_FMT_R16_SNORM: case UDR_FMT_R16_UINT: case UDR_FMT_R16_SINT: case UDR_FMT_R5G6B5_UNORM: case UDR_FMT_A1R5G5B5_UNORM: case UDR_FMT_R4G4B4A4_UNORM:
    case UDR_FMT_D16_UNORM: case UDR_FMT_D16_UNORM_S8_UINT: return 2;
    case UDR_FMT_R16G16B16A16_FLOAT: case UDR_FMT_R16G16B16A16_UNORM: case UDR_FMT_R16G16B16A16_SNORM: case UDR_FMT_R16G16B16A16_UINT: case UDR_FMT_R16G16B16A16_SINT:
    case UDR_FMT_R32G32_FLOAT: case UDR_FMT_R32G32_UINT: case UDR_FMT_R32G32_SINT: return 8;
    case UDR_FMT_R32G32B32_FLOAT: return 12;
    case UDR_FMT_R32G32B32A32_FLOAT: case UDR_FMT_R32G32B32A32_UINT: case UDR_FMT_R32G32B32A32_SINT: return 16;
    default: return 4; }
}
/* ngf_rtdump.c w46_rtdump (every executed history frame, before the records leave g_c5_ord): the frame's colour / depth target bases and
   this flip's storage-image notes become writers; at F + STL_FD the table is written. */
static void stl_dump(void);
static void w46_stl_frame(u32 n) {
    if (!g_ngf_stale || !g_stl_w) return;
    if (!g_stl_said) { g_stl_said = 1; say("  w46 STALE (--ngf-stale "); say_dec((i64)g_ngf_stale); say(", dev, measurement only): ACTIVE - NGF reads of game memory vs NGF GPU writes, dump at NGF frame ");
        say_dec((i64)g_ngf_stale + STL_FD); say(" -> captures/ngf_stale_"); say_dec((i64)g_ngf_stale); say(".tsv\n"); }
    if (g_stl_fsfl != g_c5_fl) { h_memset(g_stl_fs, 0, sizeof g_stl_fs); g_stl_fsfl = g_c5_fl; }
    u32 tg = __atomic_load_n(&g_nm_xser, __ATOMIC_RELAXED), fl = (u32)g_c5_fl;
    c5_lock(); stl_lock();
    for (u32 k = 0; k < n && k < g_c5_nord; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1];
        const C5Dg *d = X->dg && X->dg <= C5_X_N && g_c5_dg ? &g_c5_dg[X->dg - 1] : 0; u32 slot = g_c5_ord[k] - 1;
        if (!d || !d->xi || ((d->xi - 1) & 0xFFFF) != (slot & 0xFFFF) || (g_c5_xgen && ((d->xi - 1) >> 16) != g_c5_xgen[slot])) continue;   /* recycled row: no bases */
        u64 px = (u64)(X->pw ? X->pw : 1) * (X->ph ? X->ph : 1);   /* w46_m9_5b: bytes = px * the registered (else wanted) format's texel size, not * 4 */
        for (u32 c = 0; c < 5; c++) { u64 b = c < 4 ? d->rt[c] : d->dep; if (!b) continue;
            u32 h = (u32)((b * 0x9E3779B97F4A7C15ull) >> 52) & (STL_FS - 1), q = 0; int seen = 0;
            for (; q < 16; q++) { u32 j = (h + q) & (STL_FS - 1); if (g_stl_fs[j] == b) { seen = 1; break; } if (!g_stl_fs[j]) { g_stl_fs[j] = b; break; } }
            u32 fm = c < 4 ? (d->have[c] ? d->have[c] : d->want[c]) : (d->dhave ? d->dhave : d->dwant);
            if (!seen) stl_add_l(b, b + px * stl_bpt(fm), c < 4 ? STW_RT : STW_DEP, tg, fl, k + 1, X->ps); } }
    for (u32 i = 0; i < g_c5_nlw; i++) if (g_c5_lwe[i] == (u32)g_c5_ep) stl_add_l(g_c5_lw[i].base, g_c5_lw[i].base + 1, STW_STOR, tg, fl, 0, 0);
    stl_unlock(); c5_unlock();
    if (!g_stl_dumped && (u64)g_c5_fl >= (u64)g_ngf_stale + STL_FD) stl_dump();
}
static void stl_dump(void) {
    g_stl_dumped = 1;
    static const char *const sn[] = {"-", "bind", "bindw", "dyntex", "fresh", "res0", "res1", "res2", "res3"};
    static const char *const wn[] = {"-", "buf", "rt", "depth", "stor"};
    static const char *const tn[] = {"-", "delivered", "stale", "pending", "never", "cpu"};
    char p[300]; Sb sb = {p, 0, sizeof p}; char t[24]; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_stale_"); fmt_dec(t, g_ngf_stale); sb_s(&sb, t); sb_s(&sb, ".tsv"); p[sb.n] = 0;
    void *f = plat_open_write(p); if (!f) { say("  w46 STALE: cannot create "); say(p); say("\n"); return; }
    plat_write(f, "n\tsite\treader_rec\treader_kind\treader_ps\tread_base\tread_bytes\ttex_w\ttex_h\ttex_fmt\twriter\twriter_flip\twriter_tag\twriter_rec\twriter_ps\twriter_base\twriter_bytes"
                  "\toverlap_bytes\tstate_at_read\twb_tag_at_read\tdone_at_read\tolder_writers\tfinal\twb_tag_now\twb_flip_now\twb_bytes_now\n");
    u64 ns[6] = {0}, nb[6] = {0}, nlate = 0, nnev = 0; char L[700];
    stl_lock();
    for (u32 i = 0; i < g_stl_nr; i++) { const StlR *r = &g_stl_r[i]; Sb b = {L, 0, sizeof L - 2};
        int wv = stl_valid(r->wi); const StlW *w = &g_stl_w[(r->wi - 1) % STL_WN];
        c5_dec(&b, i + 1); sb_s(&b, "\t"); sb_s(&b, sn[r->site < 9 ? r->site : 0]); sb_s(&b, "\t"); c5_dec(&b, r->rec); sb_s(&b, "\t"); c5_dec(&b, r->kind); sb_s(&b, "\t"); c5_hex(&b, r->ps);
        sb_s(&b, "\t"); c5_hex(&b, r->ra); sb_s(&b, "\t"); c5_dec(&b, (i64)r->rn); sb_s(&b, "\t"); c5_dec(&b, r->tw); sb_s(&b, "\t"); c5_dec(&b, r->th); sb_s(&b, "\t"); c5_dec(&b, r->tf);
        if (wv) { sb_s(&b, "\t"); sb_s(&b, wn[w->kind < 5 ? w->kind : 0]); sb_s(&b, "\t"); c5_dec(&b, w->fl); sb_s(&b, "\t"); c5_dec(&b, w->tag); sb_s(&b, "\t"); c5_dec(&b, w->rec); sb_s(&b, "\t"); c5_hex(&b, w->ps);
            sb_s(&b, "\t"); c5_hex(&b, w->a); sb_s(&b, "\t"); c5_dec(&b, (i64)(w->e - w->a)); }
        else sb_s(&b, "\t(overwritten)\t-\t-\t-\t-\t-\t-");
        sb_s(&b, "\t"); c5_dec(&b, (i64)r->ovb); sb_s(&b, "\t"); sb_s(&b, tn[r->st < 6 ? r->st : 0]); sb_s(&b, "\t"); c5_dec(&b, r->wbt); sb_s(&b, "\t"); c5_dec(&b, r->done); sb_s(&b, "\t"); c5_dec(&b, r->nold);
        const char *fin = "-";
        if (r->st == STS_STALE || r->st == STS_PEND) { if (wv && stl_del(w)) { fin = "late"; nlate++; } else { fin = wv ? "never" : "unknown"; if (wv) nnev++; } }
        else if (r->st == STS_NEVER) fin = "never";
        sb_s(&b, "\t"); sb_s(&b, fin);
        if (wv) { sb_s(&b, "\t"); c5_dec(&b, w->wbt); sb_s(&b, "\t"); c5_dec(&b, w->wbfl); sb_s(&b, "\t"); c5_dec(&b, (i64)w->wbb); } else sb_s(&b, "\t-\t-\t-");
        sb_s(&b, "\n"); L[b.n] = 0; plat_write(f, L);
        if (r->st < 6) { ns[r->st]++; nb[r->st] += r->ovb; } }
    stl_unlock();
    plat_close(f);
    say("  w46 STALE (--ngf-stale, dev): NGF frame "); say_dec((i64)g_ngf_stale); say(" (dumped at NGF frame "); say_dec((i64)g_c5_fl); say("): "); say(p);
    say("\n    reads checked (count / bytes): bind "); say_dec((i64)g_stl_nck[STR_BIND]); say(" / "); say_dec((i64)g_stl_bck[STR_BIND]);
    say(", bindw "); say_dec((i64)g_stl_nck[STR_BINDW]); say(" / "); say_dec((i64)g_stl_bck[STR_BINDW]); say(", dyntex "); say_dec((i64)g_stl_nck[STR_DYN]); say(" / "); say_dec((i64)g_stl_bck[STR_DYN]);
    say(", fresh "); say_dec((i64)g_stl_nck[STR_FRESH]); say(" / "); say_dec((i64)g_stl_bck[STR_FRESH]); say(", res "); say_dec((i64)g_stl_nck[STR_RES0]); say(" / "); say_dec((i64)g_stl_bck[STR_RES0]);
    say("; overlaps served by the span copy (not RAM) "); say_dec((i64)g_stl_span);
    say("\n    reads of NGF-written memory (rows / overlap bytes): delivered "); say_dec((i64)ns[STS_DEL]); say(" / "); say_dec((i64)nb[STS_DEL]);
    say(", stale "); say_dec((i64)ns[STS_STALE]); say(" / "); say_dec((i64)nb[STS_STALE]); say(", pending "); say_dec((i64)ns[STS_PEND]); say(" / "); say_dec((i64)nb[STS_PEND]);
    say(", never "); say_dec((i64)ns[STS_NEVER]); say(" / "); say_dec((i64)nb[STS_NEVER]); say(", cpu "); say_dec((i64)ns[STS_CPU]); say(" / "); say_dec((i64)nb[STS_CPU]);
    say("; stale / pending resolved: late "); say_dec((i64)nlate); say(", never "); say_dec((i64)nnev);
    say("; writers kept "); say_dec((i64)g_stl_nw); say(", index slots reused "); say_dec((i64)g_stl_lost); say(", rows dropped (table full) "); say_dec((i64)g_stl_rovf); say("\n");
}
#include "ngf_cbdump.c"   /* w46_m9_5c T16 (--ngf-cbdump LIST, dev, default OFF; class C, measurement only) */
