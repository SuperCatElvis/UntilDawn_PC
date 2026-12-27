/* ngf_r3.c - R3, THE INDEPENDENT PAGE STORE (agent OWNER; n486 25 Dec 2026, own file since n492). Included by ngf_mem.c. Switches and design: ngf_own.c (OW_R3), RMIR_REVIEW.md sections 7-10.
   Static CPU-owned memory stays GPU-resident per 4 KB page inside the kept-region spans. Runs with RMIR off only; no RMIR function is executed.
   g_r3_n: 0 write-watch queries, 1 pages invalidated by a write, 2 page uses served GPU-resident, 3 pages uploaded whole, 4 not watchable (span reset), 5 spans reset (placed anew / released),
   6 all reset (service lost marks), 7 verify: pages hashed against game memory, 8 write never reported (must stay 0), 9 partial uploads, 10 bytes uploaded, 11 pages invalidated by owner change,
   12 verify: written after this batch's query, 13 its first address, 14 spans reset because the game released the allocation, 15 same address and place but placed anew (the n486-n490 fault) */
static u64 g_r3_n[16]; static u32 g_r3_ov0;
static u64 g_r3_cap[3];   /* n606: uploads given up (fixed list full / no slot), forced full resets (test), ranges with no span slot */
typedef struct { u64 off, src, n; } R3U; static R3U g_r3_u[16384]; static u32 g_r3_un; static void *g_r3_pg[8192 + 64];
static u8 g_r3_used[NM_MAP_MAX * 4]; static u64 g_r3_ufull;   /* a 64 KB place of the ring that has held a span before */

/* the game's allocation generation per 64 KB of address space: two levels, the lower ones made on demand (no fixed capacity); goes up at every release the runtime sees (unmap / release calls).
   A heap block the game frees and hands out again INSIDE mapped memory makes no call we see: there the new contents are covered by the write watch (CPU) and by the claims (GPU). */
static u64 *g_ag_l1[1 << 16]; static u64 g_ag_all;
static u64 ag_get(u64 si) { u64 *t = g_ag_l1[(si >> 12) & 0xFFFF]; return (t ? t[si & 4095] : 0) + g_ag_all; }   /* both only grow: equal = nothing happened */
static void ag_bump(u64 va, u64 len) {
    if (!len) return; if (len > (64ull << 30)) { g_ag_all++; return; }
    for (u64 si = va >> NM_SH; si <= (va + len - 1) >> NM_SH; si++) { u64 **t = &g_ag_l1[(si >> 12) & 0xFFFF]; if (!*t) { *t = (u64 *)calloc(4096, 8); if (!*t) { g_ag_all++; return; } } (*t)[si & 4095]++; }
}

/* ---- the GPU-side check (verify switches only). A check = (record, place, bytes, expected). Queued at resolve time in record order; the copy to host memory is recorded directly before the consuming
   draw / dispatch, from the place its span table names (r3_ck_emit phase 0), or directly after the dispatch that wrote the bytes (phase 1). Expected: CPU-owned = hash of the bytes the submit read;
   GPU-produced = the bytes the last writer left, copied right after it (pairs by id), never RAM. */
#define R3_GVM 0xC7C7C7C7D3ull
#define R3_POISON 0x00000001u
/* n604: first flip of the planted faults and controlled transitions: --ngf-c5-probe-from N (short scenes), default 2500 */
#define R3_T0 (g_w50_probe_from ? g_w50_probe_from : 2500ull)
enum { R3_CQ = 1 << 16, R3_GE = 1 << 16, R3_WN = 4096, R3_BUD = 8192, R3_BUDR = 64, R3_BUDW = 96, R3_WPER = 8 };
typedef struct { u64 off, p, pg; u32 n, h, k, id, fl; u8 ph, rs, inj, ij; } R3K;
static R3K g_r3_cq[R3_CQ], g_r3_ge[R3_GE]; static u32 g_r3_cn, g_r3_ch, g_r3_geh, g_r3_rnd, g_r3_injn, g_r3_injf, g_r3_wid; static u32 g_r3_bfl = ~0u, g_r3_b[3];
/* 0 events seen (CPU-owned pages) by class re-placed / released / owner / first place, 4 random; same order: 5.. queued, 10.. compared, 15.. DIFFERENT; 20 over budget, 21 queue full, 22 no room in the
   host ring, 23 consumer never executed, 24 injected, 25 injected and reported; GPU-produced: 26 write events seen, 27 of them written by draws, 28 pairs queued, 29 compared, 30 DIFFERENT, 31 writer copy missing, 32 over budget, 33 never read before the next write;
   20 = events put off (over the budget of a flip): the page keeps its reason and is checked at a later use; 34 of them queued later, 35 of them gone (invalidated again) before a check; 38 / 39 GPU-produced pairs injected / reported; 36 / 37 bytes of the GPU write events / compared;
   40 memory moves seen, 41 compared, 42 DIFFERENT, 43 over budget, 44 KB moved, 45 KB compared, 46 / 47 injected / reported, 48 pieces of GPU writes compared (bound) */
static u64 g_r3_e[56]; static u32 g_r3_say;
/* n602: one record per injected fault; each must be accounted for by itself. kind 1 CPU place poisoned at use, 2 upload left out, 3 GPU-produced place poisoned, 4 move; res 0 no result, 1 different, 2 equal */
enum { R3_JN = 160 };
typedef struct { u64 addr, off; u32 n, sel, exec, k; u8 kind, res, chk, armed, cov, said, cls, lost; u32 nw; struct { u32 op, flip; u64 off, n; } w[4]; } R3J;
static R3J g_r3_j[R3_JN]; static u32 g_r3_jn, g_r3_ijcur; static volatile u32 g_r3_iwn;
static u32 r3_j_new(u32 kind, u64 addr, u64 off, u32 n) { if (g_r3_jn >= R3_JN || g_r3_jn >= 255) return 0; R3J *j = &g_r3_j[g_r3_jn++]; h_memset(j, 0, sizeof *j); j->kind = (u8)kind; j->addr = addr; j->off = off; j->n = n; j->sel = (u32)g_ngf_flips; return g_r3_jn; }
typedef struct { u64 key; u8 q, cls; } R3P_;
static R3P_ g_r3_pl[64]; static u32 g_r3_npl, g_r3_pln, g_r3_used_pl[8];
static void r3_pl_add(u64 key, u32 q, u32 cls) { for (u32 i = 0; i < 64; i++) if (g_r3_pl[i].key == key && g_r3_pl[i].q == q) return;   /* n606: one pending omission per page (w33a: a second one poisoned a page another check of the same record read) */
    R3P_ *p = &g_r3_pl[g_r3_pln++ & 63]; if (!p->key) g_r3_npl++; p->key = key; p->q = (u8)q; p->cls = (u8)cls; }
static u32 r3_pl_take(u64 key, u32 q) { for (u32 i = 0; i < 64; i++) if (g_r3_pl[i].key == key && g_r3_pl[i].q == q) { u32 c = g_r3_pl[i].cls; g_r3_pl[i].key = 0; g_r3_npl--; return c; } return 0; }
static void r3_iw_note(u32 op, const void *fx) {   /* every stream write into the ring after the poison of a left-out upload and before its check */
    u32 buf; u64 lo, n;
    if (op == UDR_OP_BUFFER_WRITE) { const UdrBufferWrite *w = fx; buf = w->buffer; lo = w->offset; n = w->bytes; }
    else if (op == UDR_OP_BUFFER_FILL) { const UdrBufferFill *w = fx; buf = w->buffer; lo = w->offset; n = w->bytes ? w->bytes : ~0ull >> 1; }
    else if (op == UDR_OP_BUFFER_COPY) { const UdrBufferCopy *w = fx; buf = w->dst; lo = w->dst_offset; n = w->bytes; }
    else return;
    if (buf != g_c5_ring) return;
    for (u32 i = 0; i < g_r3_jn; i++) { R3J *j = &g_r3_j[i]; if (j->kind != 2 || !j->armed || j->chk || lo >= j->off + j->n || j->off >= lo + n) continue;
        if (j->nw < 4) { j->w[j->nw].op = op; j->w[j->nw].flip = (u32)g_ngf_flips; j->w[j->nw].off = lo; j->w[j->nw].n = n; }
        j->nw++; if (lo <= j->off && lo + n >= j->off + j->n) j->cov = 1; } }
typedef struct { u64 lo; u32 n, id, live; } R3W; static R3W g_r3_w[R3_WN]; static u32 g_r3_wc; typedef struct { u32 id, h; } R3H; static R3H g_r3_wh[4096]; static struct { u64 lo, pg; u32 cur; } g_r3_wg[4096];
static void r3_pv_move(u64 src, u64 dst, u64 n);
#define R3_PV() (g_ngf_c5_probeps == 0x8ec)
static u32 r3_cls(u32 rs) { return rs & 1 ? 0 : rs & 2 ? 1 : rs & 4 ? 2 : rs & 32 ? 3 : 4; }
#define R3_DEEP() (g_ngf_c5_probeps == 0x8eb)   /* n607 test: 0x8e5 with 1 of 4 GPU writes sampled (1 of 64), 512 pieces a flip (96), 4,096 open samples (256) */
#define R3_WLIVE() (R3_DEEP() ? (u32)R3_WN : 256u)
static void r3_bud(void) { if (g_r3_bfl != (u32)g_ngf_flips) { g_r3_bfl = (u32)g_ngf_flips; g_r3_b[0] = g_r3_b[1] = g_r3_b[2] = 0; } }
static int r3_ck_push(u32 ph, u64 off, u64 p, u32 n, u32 h, u32 id, u64 pg, u32 rs, u32 inj) {
    if (g_r3_cn >= R3_CQ) { g_r3_e[21]++; return 0; }
    R3K *q = &g_r3_cq[g_r3_cn++]; q->off = off; q->p = p; q->pg = pg; q->n = n; q->h = h; q->k = g_r3_curk; q->id = id; q->fl = (u32)g_ngf_flips; q->ph = (u8)ph; q->rs = (u8)rs; q->inj = (u8)inj; q->ij = inj ? (u8)g_r3_ijcur : 0; return 1; }
static int r3_ck_page(u64 off, u64 p, u32 n, u64 pg, u32 rs, u32 inj) {   /* n600: only the bytes the binding reads are compared, with RAM as it is at this record's submit call (a later upload of the rest of the page is legal). A CPU-owned page (piece) is about to be read: every re-placement / release / owner change, a sample of the rest. 0 = put off */
    u32 c = r3_cls(rs), late = rs & 64; if (!(rs & 63) && (++g_r3_rnd & 1023)) return 1;
    if (c == 3 && (++g_r3_rnd & 63)) return 1;
    r3_bud(); if (!late) g_r3_e[c]++;
    if (!inj && (c < 3 ? g_r3_b[0] >= 32768u : g_r3_b[1] >= R3_BUDR)) { if (c >= 3) { g_r3_e[c]--; return 1; } if (!late) g_r3_e[20]++; return 0; }
    if (!n || !nsh_rd_ok(p, n)) return 1;
    if (!r3_ck_push(0, off, p, n, (u32)(c5_hash((const u8 *)p, n) | 1), 0, pg, rs, inj)) { if (!late) g_r3_e[20]++; return 0; }
    g_r3_b[c < 3 ? 0 : 1]++; g_r3_e[5 + c]++; if (late) g_r3_e[34]++; return 1; }
static void r3_selftest(int all);
/* n605: a queued check that never ran is told apart. The execution loop marks every record that reaches the check point; an entry passed over whose record did NOT reach it was not consumed (the record was
   dropped at submission or stale: nothing was read, and a fault meant for it was never planted). Passed over although its record DID reach it = a hole in the check (must stay 0). */
static u32 g_r3_fs = 1, g_r3_reach[1 << 16];
static void r3_ck_lost(const R3K *q) { u32 hole = g_r3_reach[q->k & 0xFFFF] == g_r3_fs; g_r3_e[hole ? 55 : 54]++; if (q->ij) g_r3_j[q->ij - 1].lost = hole ? 2 : 1; }
/* REGRESSION GUARD R3CHK (n600): checks are queued by nm_submit, which runs once per GAME SUBMIT CALL; the records run later, at the flip. The queue is therefore kept for the whole frame and
   emptied only when a new frame's records start (k0 == 0). n492-n494 emptied it at every submit call: 2.45 M of 2.5 M checks never ran (w12d: 1 of 20 injected faults reported). */
static void r3_ck_begin(u32 k0) { if (g_r3_vf && !k0) { static u64 nx; if (!nx) nx = R3_T0 + 500; if (g_ngf_flips >= nx) { nx = (u32)g_ngf_flips + 500; r3_selftest(0); } for (; g_r3_ch < g_r3_cn; g_r3_ch++) if (g_r3_cq[g_r3_ch].ph != 9) r3_ck_lost(&g_r3_cq[g_r3_ch]); g_r3_ch = g_r3_cn = 0; g_r3_fs++; } }
static void r3_ck_forget(u32 k) {   /* n614: the checks queued for a record that is resolved again (not verified twice) */
    if (!g_r3_vf) return;
    while (g_r3_cn > g_r3_ch && g_r3_cq[g_r3_cn - 1].k == k) { g_r3_cn--; if (g_r3_cq[g_r3_cn].ij) g_r3_j[g_r3_cq[g_r3_cn].ij - 1].kind = 0; } }
static int r3_ck_post(u32 k) {   /* a draw before record k wrote sampled bytes: 1 = the caller ends the pass, then r3_ck_emit_post */
    for (u32 i = g_r3_ch; i < g_r3_cn && g_r3_cq[i].k < k; i++) if (g_r3_cq[i].ph == 1) return 1; return 0; }
static int r3_ck_due(u32 k) { g_r3_reach[k & 0xFFFF] = g_r3_fs; while (g_r3_ch < g_r3_cn && g_r3_cq[g_r3_ch].k < k) { if (g_r3_cq[g_r3_ch].ph != 9) r3_ck_lost(&g_r3_cq[g_r3_ch]); g_r3_ch++; }
    for (u32 i = g_r3_ch; i < g_r3_cn && g_r3_cq[i].k == k; i++) if (!g_r3_cq[i].ph) return 1; return 0; }
static void r3_defer(const R3K *q) {   /* under c5_lock: no room in the host ring. A CPU-owned event stays owed and is checked at the page's next use (not dropped); samples are only counted */
    if (!q->inj && !q->id && r3_cls(q->rs) < 3) { int k = nm_slot(q->p >> NM_SH, 0); if (k >= 0) { R3S *s = &g_r3s[k]; if (s->key == (q->p >> NM_SH) + 1 && s->pg == q->pg) { s->rs[(q->p >> 12) & 15] |= (u8)((q->rs & 63) | 64); g_r3_e[52]++; return; } } }
    g_r3_e[22]++; }
static void r3_ck_out(const R3K *q, u32 ph) {   /* under c5_lock, no pass open: q's bytes are copied to host memory at this point of the command stream */
        u64 len = (q->n + 3u) & ~3u, ho = g_nm_wbrh % NM_HRING, skip = ho + len > NM_HRING ? NM_HRING - ho : 0;
        u32 ev_ = !q->id && (q->rs & 63) && r3_cls(q->rs) < 3;   /* n611: an owed CPU-owned event may use 15/16 of the ring, samples 3/4 */
        if (g_nm_wbrh + skip + len - g_nm_wbrt > NM_HRING / 16 * (ev_ ? 15 : 12) || g_nm_wbh - g_nm_wbt >= NM_WB_N / 16 * (ev_ ? 15 : 12)) { r3_defer(q); return; }
        if (q->ij) { R3J *j = &g_r3_j[q->ij - 1]; j->chk = 1; j->exec = (u32)g_ngf_flips; j->k = q->k; if (j->kind == 2 && j->armed) g_r3_iwn--; }
        if (skip) { g_nm_wbrh += skip; ho = 0; }
        u32 pz = q->inj == 1 && g_c5_stage && len <= 65536; UdrBarrier br_ = {UDR_BARRIER_ALL, 0};
        if (q->inj == 2) g_r3_e[49]++;
        if (pz) {   /* test: the place the consumer reads holds wrong bytes while the check reads it; the right bytes are put back before anything else runs (n601: n600 left the poison in place) */
            UdrBufferCopy sv; h_memset(&sv, 0, sizeof sv); sv.src = g_c5_ring; sv.dst = g_c5_stage; sv.src_offset = q->off; sv.bytes = len; c5_emit_rec(UDR_OP_BARRIER, &br_, sizeof br_); c5_emit_rec(UDR_OP_BUFFER_COPY, &sv, sizeof sv); c5_emit_rec(UDR_OP_BARRIER, &br_, sizeof br_);
            UdrBufferFill bf; h_memset(&bf, 0, sizeof bf); bf.buffer = g_c5_ring; bf.value = R3_POISON; bf.offset = q->off; bf.bytes = len; c5_emit_rec(UDR_OP_BUFFER_FILL, &bf, sizeof bf); c5_emit_rec(UDR_OP_BARRIER, &br_, sizeof br_);
            if (!q->id) g_r3_e[24]++; else if (q->rs == 16) g_r3_e[46]++; else g_r3_e[38]++; }
        g_w47_aro = 0; u32 ei = g_r3_geh++ % R3_GE; g_r3_ge[ei] = *q; g_r3_ge[ei].ph = (u8)ph;
        NmWb *w = &g_nm_wb[g_nm_wbh % NM_WB_N]; w->a = ei; w->n = R3_GVM; w->hoff = ho; w->tag = g_nm_xser + 1; w->p0 = g_nm_wbph; w->np = 0; w->pad = 0x57584554u /* PT_WXMAGIC */; w->org = w->tag; w->org_pad = 0; w->sf = w->gd = 0;
        g_nm_wbrh += (len + 63) & ~63ull; w->rend = g_nm_wbrh; g_nm_wbh++;
        UdrCopyToHost ch; h_memset(&ch, 0, sizeof ch); ch.buffer = g_c5_ring; ch.offset = q->off; ch.bytes = len; ch.host_off = ho; c5_emit_rec(UDR_OP_COPY_TO_HOST, &ch, sizeof ch);
        if (pz) { UdrBufferCopy rs_; h_memset(&rs_, 0, sizeof rs_); rs_.src = g_c5_stage; rs_.dst = g_c5_ring; rs_.dst_offset = q->off; rs_.bytes = len; c5_emit_rec(UDR_OP_BARRIER, &br_, sizeof br_); c5_emit_rec(UDR_OP_BUFFER_COPY, &rs_, sizeof rs_); c5_emit_rec(UDR_OP_BARRIER, &br_, sizeof br_); }
        if (q->inj == 2 && nsh_rd_ok(q->p & ~4095ull, 4096)) { UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = q->off - (q->p & 4095); bw.bytes = 4096;   /* left-out upload: made good after the check, before the consumer */
            c5_emit_rec(UDR_OP_BARRIER, &br_, sizeof br_); nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, (const void *)(q->p & ~4095ull), 4096); c5_emit_rec(UDR_OP_BARRIER, &br_, sizeof br_); } }
/* n494: a piece of GPU-owned memory moves to a new place (its interval inside one 64 KB span: compared whole). id 0 = before the copy: the old place is copied out, returns the pair's id (0 = not checked);
   id = after it: the new place. Moves are the only GPU writes into the store's memory outside bindings: the image copies go through their own staging buffer, fills through the counter buffer (code, n494). */
static u32 r3_mv(const NmCp *c, u32 id) {
    if (!g_r3_vf) return 0; if (!id && R3_PV()) r3_pv_move(c->src, c->dst, c->bytes); static u32 inf; u32 inj = 0, n = (u32)(c->bytes & ~3ull);
    if (!id) { g_r3_e[40]++; g_r3_e[44] += c->bytes >> 10; static u32 fl = ~0u, b; if (fl != (u32)g_ngf_flips) { fl = (u32)g_ngf_flips; b = 0; } if (!n || b >= 96) { g_r3_e[43]++; return 0; } b++;
        id = __atomic_add_fetch(&g_r3_wid, 1, __ATOMIC_RELAXED); if (!id) id = __atomic_add_fetch(&g_r3_wid, 1, __ATOMIC_RELAXED);
        R3K q; h_memset(&q, 0, sizeof q); q.off = c->src; q.p = c->src; q.n = n; q.id = id; q.fl = (u32)g_ngf_flips; q.rs = 16; nr_room_wait(256); c5_lock(); r3_ck_out(&q, 1); c5_unlock(); return id; }
    static u32 mvi, mvn; if (R3_INJ() && g_ngf_flips > R3_T0 && mvi < 6 && (mvn++ & 1) == 0 && (u32)g_ngf_flips != inf) { inj = 1; inf = (u32)g_ngf_flips; mvi++; }   /* test: the new place is poisoned before it is read back */
    R3K q; h_memset(&q, 0, sizeof q); q.off = c->dst; q.p = c->dst; q.n = n; q.id = id; q.fl = (u32)g_ngf_flips; q.rs = 16; q.inj = (u8)inj; if (inj) q.ij = (u8)r3_j_new(4, c->dst, c->dst, n);
    nr_room_wait(256); c5_lock(); r3_ck_out(&q, 0); c5_unlock(); return id; }
static void r3_ck_emit(u32 k, u32 ph) {   /* execution, no pass open */
    nr_room_wait(512u << 10);   /* room for the copies of one record (at most 4,096 pages a binding), waited for before the lock */
    c5_lock();
    for (u32 i = g_r3_ch; i < g_r3_cn && g_r3_cq[i].k == k; i++) { R3K *q = &g_r3_cq[i]; if (q->ph != ph) continue; q->ph = 9;   /* 9 = done */
        r3_ck_out(q, ph); }
    c5_unlock(); }
static void r3_ck_emit_post(u32 k) { for (u32 i = g_r3_ch; i < g_r3_cn && g_r3_cq[i].k < k; i++) if (g_r3_cq[i].ph == 1) { u32 c = g_r3_ch; g_r3_ch = i; r3_ck_emit(g_r3_cq[i].k, 1); g_r3_ch = c; } }
static void r3_ck_say(const R3K *e, const char *what) { if (!e->inj && g_r3_say++ >= 60) return;
    say("  n492 R3 GPU CHECK DIFFERENT ("); say(what); say(e->inj ? ", INJECTED" : ""); say("): address "); say_hex(e->p); say(" bytes "); say_dec((i64)e->n); say(" place "); say_hex(e->off); say(" placement "); say_dec((i64)e->pg); say(" reason "); say_dec((i64)e->rs); say(" flip "); say_dec((i64)e->fl); say(" record "); say_dec((i64)e->k); say("\n"); }
/* n611 EVICTION CHECK (verify only): a GPU-written span is released after its write-back and later reads take game memory. For a sample of the released ranges the bytes of the old place are copied
   out and compared with game memory as it was at the release. Pages the write-back handled and nobody wrote since: a difference is a LOSS (must be 0). Other pages (written since, CPU bytes skipped by the
   write-back, never handled) cannot be judged and are counted apart. */
enum { R3E_N = 512 };
typedef struct { u64 ser; u16 ok; u8 d[NM_SPAN]; } R3ES; static R3ES *g_r3_es; static u64 g_r3_eser;
static u64 g_r3_ec[10];   /* 0 ranges released, 1 queued, 2 compared, 3 pages equal, 4 pages LOSS, 5 pages differing, not judged, 6 planted, 7 planted reported, 8 no room, 9 snapshot overwritten */
static void r3_ev_check(u64 lo, u64 hi, u64 off) {   /* under c5_lock, submit thread */
    static u32 fl = ~0u, b; lo = (lo + 3) & ~3ull; u64 h2 = hi & ~3ull; if (h2 <= lo) return; u32 n = (u32)(h2 - lo);
    g_r3_ec[0]++; if (g_r3_ec[0] & 3) return; if (fl != (u32)g_ngf_flips) { fl = (u32)g_ngf_flips; b = 0; } if (b >= 8 || n > NM_SPAN || !nsh_rd_ok(lo, n)) return;
    if (!g_r3_es) { g_r3_es = (R3ES *)calloc(R3E_N, sizeof(R3ES)); if (!g_r3_es) return; }
    if (g_nm_wbrh + 2 * NM_SPAN - g_nm_wbrt > NM_HRING / 4 * 3 || g_nm_wbh - g_nm_wbt >= NM_WB_N / 4 * 3) { g_r3_ec[8]++; return; }
    b++; u64 ser = ++g_r3_eser; R3ES *s = &g_r3_es[ser % R3E_N]; s->ser = ser; s->ok = 0; mem_copy(s->d, (const void *)lo, n);
    u32 q = 0; for (u64 p = lo & ~4095ull; p < lo + n; p += 4096, q++) { R3EP *e = r3_ep(p); if (e->pg == p && (!e->cpu || e->cpu + 16 < (u32)g_ngf_flips) && nsh_rd_ok(p, 4096) && (c5_hash((const u8 *)p, 4096) | 1) == e->h) s->ok |= (u16)(1u << q); }
    R3K k; h_memset(&k, 0, sizeof k); k.off = off; k.p = lo; k.pg = ser; k.n = n; k.k = (u32)(ser % R3E_N); k.fl = (u32)g_ngf_flips; k.rs = 128;
    UdrBarrier br_ = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &br_, sizeof br_); r3_ck_out(&k, 0); g_r3_ec[1]++; }
static void r3_ev_got(const R3K *e, const u8 *got) {
    R3ES *s = &g_r3_es[e->k % R3E_N]; if (s->ser != e->pg) { g_r3_ec[9]++; return; }
    g_r3_ec[2]++; int plant = !(g_r3_ec[2] & 255), planted = 0; u32 q = 0;
    for (u64 p = e->p & ~4095ull; p < e->p + e->n; p += 4096, q++) { u64 a = p > e->p ? p : e->p, z = p + 4096 < e->p + e->n ? p + 4096 : e->p + e->n; u32 i = (u32)(a - e->p), m = (u32)(z - a), j = 0;
        int ok = (s->ok >> q) & 1, pl = 0; if (plant && ok && !planted) { s->d[i] ^= 0x5A; planted = pl = 1; g_r3_ec[6]++; }
        while (j < m && s->d[i + j] == got[i + j]) j++;
        if (j == m) g_r3_ec[3]++; else if (pl) g_r3_ec[7]++; else if (!ok) g_r3_ec[5]++;
        else { if (g_r3_ec[4]++ < 16) { say("  n611 EVICTION LOSS: address "); say_hex(a + j); say(" released flip "); say_dec((i64)e->fl); say(" range "); say_hex(e->p); say(" +"); say_dec((i64)e->n); say(" first differing byte "); say_dec((i64)(i + j)); say("\n"); } } } }
static void r3_ev_say(void) {
    say("  n611 EVICTION CHECK: GPU-written ranges released "); say_dec((i64)g_r3_ec[0]); say(", checks queued "); say_dec((i64)g_r3_ec[1]); say(", compared "); say_dec((i64)g_r3_ec[2]); say(", pages equal "); say_dec((i64)g_r3_ec[3]); say(", pages LOSS "); say_dec((i64)g_r3_ec[4]);
    say(", pages differing but not judged "); say_dec((i64)g_r3_ec[5]); say(", planted "); say_dec((i64)g_r3_ec[6]); say(", reported "); say_dec((i64)g_r3_ec[7]); say(", no room "); say_dec((i64)g_r3_ec[8]); say(", snapshot gone "); say_dec((i64)g_r3_ec[9]); say("\n"); }
static void r3_ck_got(const NmWb *w, const u8 *hr) {   /* the copy has landed (completed on the GPU) */
    const R3K *e = &g_r3_ge[(u32)w->a % R3_GE]; if (!hr) { g_r3_e[22]++; return; }
    if (e->rs == 128) { r3_ev_got(e, hr + w->hoff); return; }   /* n611 */
    u32 h = (u32)(c5_hash(hr + w->hoff, e->n) | 1);
    if (e->ij && !e->id) g_r3_j[e->ij - 1].res = h == e->h ? 2 : 1;
    if (e->id) { R3H *t = &g_r3_wh[e->id & 4095]; if (e->ph == 1) { t->id = e->id; t->h = h; return; }
        if (t->id != e->id) { g_r3_e[31]++; return; }
        if (e->ij) g_r3_j[e->ij - 1].res = t->h == h ? 2 : 1;
        if (e->rs == 16) { g_r3_e[41]++; g_r3_e[45] += e->n >> 10; if (t->h != h) { if (e->inj) g_r3_e[47]++; else g_r3_e[42]++; r3_ck_say(e, "memory move: the new place does not hold the bytes of the old one"); } return; }
        g_r3_e[29]++; g_r3_e[37] += e->n; if (t->h != h) { if (e->inj) g_r3_e[39]++; else g_r3_e[30]++; r3_ck_say(e, "GPU-produced: not the bytes its last writer left"); } return; }
    u32 c = r3_cls(e->rs); g_r3_e[10 + c]++; if (h == e->h) return;
    if (e->inj == 2) g_r3_e[50]++; else if (e->inj) g_r3_e[25]++; else g_r3_e[15 + c]++;
    r3_ck_say(e, c == 0 ? "place reused" : c == 1 ? "allocation released before" : c == 2 ? "owner change" : c == 3 ? "first place" : "sample"); }
/* n608 PLACE PROVENANCE (0x8ec): EVERY page of every GPU-owned read is checked, on the CPU, against the place its last GPU write went to (moves carry the record along). It proves that a reader
   looks where the writer wrote and that no other address was written there since. It does NOT compare bytes (the sampled GPU check above does) and does not prove barriers. */
enum { R3V_N = 1 << 20 };
static u32 g_pv_a[R3V_N], g_pv_at[R3V_N], g_pv_own[R3V_N];   /* by address page: the page, its ring page; by ring page: the address page last written there */
static u64 g_pv[8]; static u32 g_pv_said;   /* 0 pages recorded, 1 read pages checked, 2 same place, 3 OTHER PLACE, 4 place since written for another address, 5 no record, 6 planted, 7 planted reported */
static void r3_pv_write(u64 a, u64 n, const u64 *so) {
    for (u64 p = a & ~4095ull; p < a + n; p += 4096) { u32 pg = (u32)(p >> 12), h = pg & (R3V_N - 1); u64 off = so[(p >> NM_SH) - (a >> NM_SH)] + (p & (NM_SPAN - 1)); u32 rp = (u32)(off >> 12);
        g_pv_a[h] = pg; g_pv_at[h] = rp; g_pv_own[rp & (R3V_N - 1)] = pg; g_pv[0]++; } }
static void r3_pv_move(u64 src, u64 dst, u64 n) {
    for (u64 d = 0; d < n; d += 4096) { u32 sp = (u32)((src + d) >> 12), dp = (u32)((dst + d) >> 12), pg = g_pv_own[sp & (R3V_N - 1)], h = pg & (R3V_N - 1);
        if (pg && g_pv_a[h] == pg && g_pv_at[h] == sp) { g_pv_at[h] = dp; g_pv_own[dp & (R3V_N - 1)] = pg; } } }
static void r3_pv_read(u64 a, u64 n, const u64 *so) {
    for (u64 p = a & ~4095ull; p < a + n; p += 4096) { u32 pg = (u32)(p >> 12), h = pg & (R3V_N - 1);
        c5_lock(); u32 f = nm_iv_first(p); int gw = f < g_nm_niv && g_nm_ivl[f] < p + 4096; c5_unlock(); if (!gw) continue;
        g_pv[1]++; if (g_pv_a[h] != pg) { g_pv[5]++; continue; }
        u64 off = so[(p >> NM_SH) - (a >> NM_SH)] + (p & (NM_SPAN - 1)); u32 rp = (u32)(off >> 12), want = g_pv_at[h];
        int plant = !(g_pv[1] & 0xFFFFF); if (plant) { want ^= 1; g_pv[6]++; }   /* test: 1 read page in 2^20 gets a wrong record and must be reported */
        if (want != rp) { if (plant) { g_pv[7]++; continue; } g_pv[3]++; } else if (g_pv_own[rp & (R3V_N - 1)] != pg) g_pv[4]++; else { g_pv[2]++; continue; }
        if (g_pv_said++ < 24) { say("  n608 PROVENANCE: address "); say_hex(p); say(" read at ring page "); say_hex(rp); say(" written at "); say_hex(want); say(" ring page now owned by address page "); say_hex(g_pv_own[rp & (R3V_N - 1)]); say(" flip "); say_dec((i64)g_ngf_flips); say("\n"); } } }
/* n604: every write event that is sampled has up to R3_WPER consecutive 64 KB pieces compared, from a cursor kept per range: successive samples of the same range walk through all of it
   (n492-n603: one random piece, so most of a large range was never looked at). Coverage over time, not at every consumption: the uncompared bytes stay printed. */
static void r3w_write(int cs, u64 a, u64 n, int was, const u64 *so) {   /* a write binding resolved: earlier samples it overlaps are over; a transition / re-placement (or 1 of 64) is sampled */
    for (u32 i = 0; i < R3_WLIVE(); i++) { R3W *w = &g_r3_w[i]; if (w->live && w->lo < a + n && a < w->lo + w->n) { w->live = 0; g_r3_e[33]++; } }
    if (!n) return;
    if (R3_PV()) r3_pv_write(a, n, so);
    c5_lock(); int k0 = nm_slot(a >> NM_SH, 0); u64 pg0 = k0 < 0 ? 0 : g_nm_sg[k0]; c5_unlock();
    u32 gi = (u32)((a * 0x9E3779B97F4A7C15ull) >> 52), rs = was ? 0 : 4; if (g_r3_wg[gi].lo == a && g_r3_wg[gi].pg != pg0) rs |= 1; if (g_r3_wg[gi].lo != a) g_r3_wg[gi].cur = 0; g_r3_wg[gi].lo = a; g_r3_wg[gi].pg = pg0;
    if (!rs && (++g_r3_rnd & (R3_DEEP() ? 3u : 63u))) return;
    g_r3_e[26]++; g_r3_e[36] += n; if (!cs) g_r3_e[27]++;
    u64 s0 = a >> NM_SH, ns = ((a + n - 1) >> NM_SH) - s0 + 1; u32 np = ns < R3_WPER ? (u32)ns : R3_WPER, cur = g_r3_wg[gi].cur; g_r3_wg[gi].cur = cur + np;
    for (u32 j = 0; j < np; j++) {
        u64 si = s0 + (cur + j) % ns, lo = si << NM_SH; if (lo < a) lo = a;
        u64 m = ((si + 1) << NM_SH) - lo; if (lo + m > a + n) m = a + n - lo; m &= ~3ull; if (m < 16) continue;
        c5_lock(); int k = nm_slot(si, 0); u64 pg = k < 0 ? 0 : g_nm_sg[k]; c5_unlock(); if (k < 0) continue;
        r3_bud(); if (++g_r3_b[2] > (R3_DEEP() ? 512u : (u32)R3_BUDW)) { g_r3_e[32]++; return; }
        if (!++g_r3_wid) g_r3_wid = 1;
        if (!r3_ck_push(1, so[si - s0] + (lo & (NM_SPAN - 1)), lo, (u32)m, 0, g_r3_wid, pg, rs, 0)) return;
        R3W *w = &g_r3_w[g_r3_wc++ % R3_WLIVE()]; if (w->live) g_r3_e[33]++; w->lo = lo; w->n = (u32)m; w->id = g_r3_wid; w->live = 1 + rs; } }
static void r3w_read(u64 a, u64 n, const u64 *so) {   /* a GPU-owned read binding resolved: the first read of a sampled write */
    if (R3_PV()) r3_pv_read(a, n, so);
    for (u32 i = 0; i < R3_WLIVE(); i++) { R3W *w = &g_r3_w[i]; if (!w->live || w->lo < a || w->lo + w->n > a + n) continue;
        c5_lock(); u32 f = nm_iv_first(w->lo); int in = f < g_nm_niv && g_nm_ivl[f] <= w->lo && g_nm_ivh[f] >= w->lo + w->n; int k = nm_slot(w->lo >> NM_SH, 0); u64 pg = k < 0 ? 0 : g_nm_sg[k]; c5_unlock();
        u32 rs = w->live - 1; w->live = 0; if (!in) { g_r3_e[33]++; continue; }   /* taken back by the CPU since */
        u64 off = so[(w->lo >> NM_SH) - (a >> NM_SH)] + (w->lo & (NM_SPAN - 1)); static u32 inf, gij; u32 inj = R3_INJ() && g_ngf_flips > R3_T0 && gij < 20 && (u32)g_ngf_flips - inf >= 40;
        if (inj) { inf = (u32)g_ngf_flips; gij++; }   /* test: the place is poisoned at the point of use */
        g_r3_ijcur = inj ? r3_j_new(3, w->lo, off, w->n) : 0; if (r3_ck_push(0, off, w->lo, w->n, 0, w->id, pg, rs, inj)) g_r3_e[28]++; else if (g_r3_ijcur) g_r3_jn--; } }

/* ---- the store */
static void r3_inval(u64 lo, u64 hi) {   /* under c5_lock: a GPU-written interval was added or removed over [lo, hi) = the owner of these pages changed */
    if (!g_r3_sub || lo >= hi) return;
    for (u64 si = lo >> NM_SH; si <= (hi - 1) >> NM_SH; si++) { int k = nm_slot(si, 0); if (k < 0) continue; R3S *s = &g_r3s[k]; if (s->key != si + 1) continue;
        u64 b = si << NM_SH; u32 f = lo > b ? (u32)((lo - b) >> 12) : 0, l = hi < b + NM_SPAN ? (u32)((hi - 1 - b) >> 12) : 15;
        for (u32 q = f; q <= l; q++) { u16 bit = (u16)(1u << q); s->rs[q] |= 4; if (s->v & bit) { s->v &= (u16)~bit; g_r3_n[11]++; } } } }
static void r3_unmap(const u64 *vl, u32 n, int all) {   /* under c5_lock; vl = (va, len) pairs: the game released these ranges */
    if (all) { g_ag_all++; return; } for (u32 i = 0; i < n; i++) ag_bump(vl[2 * i], vl[2 * i + 1]); }
/* n603 (test switch 0x8e9 only): deliberate transitions, one every 30 flips from flip 2500, at the start of a frame before any binding is resolved:
   0 MOVE: a span with GPU-written bytes is relocated by the real nm_move and its copies run through the move check;
   1 REUSE: the allocation generation of resident spans is raised (handled by the store, or its re-upload deliberately omitted); 2 OWNER: a resident page is claimed by the GPU and taken back (nm_iv_add / nm_iv_cut), same two arms. */
static u32 g_r3_ctm;
static void r3_drive(void) {
    static u64 nxt; static u32 ph, cur, icur, arm; if (!nxt) nxt = R3_T0; if (!g_r3_sub || g_ngf_flips < nxt) return; nxt = g_ngf_flips + 30; u32 what = ph++ % 3;
    if (what == 0) { u32 c0 = 0, cn = 0; nr_room_wait(1u << 16); c5_lock();
        for (u32 t = 0; t < g_nm_niv && t < 256; t++) { u32 i = (icur + t) % g_nm_niv; u64 si = g_nm_ivl[i] >> NM_SH; if (nm_slot(si, 0) < 0) continue; if (nm_move(si, si, &c0, &cn) != ~0ull && cn) { g_r3_ctm++; icur = i + 1; break; } cn = 0; }
        c5_unlock();
        if (cn) { UdrBarrier b = {UDR_BARRIER_ALL, 0}; c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); nm_emit_cp(c0, cn); c5_emit_rec(UDR_OP_BARRIER, &b, sizeof b); }
        return; }
    c5_lock(); u32 done = 0;
    for (u32 t = 0; t < NM_MAP_MAX && done < 16; t++) { u32 k = (cur + t * 7919u) % NM_MAP_MAX; R3S *s = &g_r3s[k];
        if (!s->key || !s->v || g_nm_sk[k] != s->key || s->so != g_nm_so[k]) continue;
        u64 si = s->key - 1; u32 q = 0; while (!(s->v >> q & 1)) q++; u64 p = (si << NM_SH) + q * 4096ull;
        u32 f = nm_iv_first(p); if (f < g_nm_niv && g_nm_ivl[f] < p + 4096) continue;
        u32 plant = arm++ & 1; u16 bit = (u16)(1u << q);
        if (what == 1) { ag_bump(si << NM_SH, 1); if (plant) { s->ag = ag_get(si); g_r3_e[53]++; r3_pl_add(s->key, q, 5); } }
        else { if (!nm_iv_add(p, p + 4096)) continue; nm_iv_cut(p, p + 4096); if (plant) { s->v |= bit; r3_pl_add(s->key, q, 6); } }
        done++; }
    cur += 4099; c5_unlock();
}
static void r3_check(void) {   /* nm_submit, before any binding is resolved */
    if (!OW_R3() || !g_wts_on) return;
    if (!g_r3_sub) { wts_clear(2); g_r3_ov0 = g_wts_ovf[2]; c5_lock(); g_w50_rm_unmap_fn = r3_unmap; g_r3_sub = 1; g_r3_vf = OW_R3V(); if (g_r3_vf && !g_nm_wbh) { g_nm_wbcap = NM_WB_MAX; g_nm_wbpcap = NM_WBP_MAX; }   /* n604: the checks need host-ring entries of their own (set before the first entry) */ c5_unlock();
        say("  n486 R3: independent page store active (RMIR off; write-tracking client 2 is the store's own)"); say(g_ngf_c5_probeps == 0x8e4 ? ", GENERATION RULE OFF (test)" : ", n492 generations: allocation, placement, owner, content"); say(g_r3_vf ? ", verify ON\n" : "\n"); }
    if ((g_ngf_c5_probeps == 0x8ea || g_ngf_c5_probeps == 0x8ed)) { static u64 nx = 2000; if (g_ngf_flips >= nx) { nx = (u32)g_ngf_flips + 200; g_wts_ovf[2]++; g_r3_cap[1]++; } }   /* n606 capacity test */
    if (g_wts_ovf[2] != g_r3_ov0) { c5_lock(); g_r3_ov0 = g_wts_ovf[2]; for (u32 k = 0; k < NM_MAP_MAX; k++) g_r3s[k].v = 0; g_r3_n[6]++; c5_unlock(); }
}
static int r3_pages(u64 a, u64 e, u64 s0, const u64 *so) {   /* under c5_lock (submit thread): 1 = every page of [a, e) is GPU-resident or queued for upload; 0 = cannot (caller reads RAM now) */
    g_r3_un = 0; if (!g_r3_sub) return 0;
    u64 s1 = (e - 1) >> NM_SH; int need = 0;
    for (u64 si = s0; si <= s1; si++) { int k = nm_slot(si, 0); if (k < 0) { g_r3_cap[2]++; return 0; } R3S *s = &g_r3s[k]; u64 ag = ag_get(si);
        int plc = s->key == si + 1 && s->so == g_nm_so[k], gen = s->pg == g_nm_sg[k], alc = s->ag == ag;
        if (plc && !gen) g_r3_n[15]++;
        if (plc && !gen && g_ngf_c5_probeps == 0x8e4) { s->pg = g_nm_sg[k]; for (u32 q = 0; q < 16; q++) s->rs[q] |= 1; gen = 1; }   /* test arm: the old identity (address + place); the check is told */
        if (!plc || !gen || !alc) { u64 us = g_nm_so[k] >> NM_SH; u8 r = 32; if (us < sizeof g_r3_used) { if (g_r3_used[us]) r = 1; g_r3_used[us] = 1; } else { r = 1; g_r3_ufull++; }
            if (plc && gen) r = 2; else if (s->key == si + 1 && !alc) r |= 2;
            if (!alc && s->key == si + 1) g_r3_n[14]++; else g_r3_n[5]++;
            if (s->key == si + 1 && s->v) g_r3_e[53]++;   /* n603: a span holding pages starts a new generation (reuse / relocation / release) */
            s->v = 0; s->key = si + 1; s->so = g_nm_so[k]; s->pg = g_nm_sg[k]; s->ag = ag; s->c = 0; for (u32 q = 0; q < 16; q++) { if (s->rs[q] & 64) g_r3_e[35]++; s->rs[q] = r; } }
        if (s->c != g_ow_capser) { if (s->v) need = 1; else s->c = g_ow_capser; } }
    if (need) { u64 nsp = s1 - s0 + 1; i64 r = nsp * 16 <= 8192 ? wts_dirty(2, (void *)(s0 << NM_SH), nsp << NM_SH, g_r3_pg, 8192) : -1; g_r3_n[0]++;
        for (u64 si = s0; si <= s1; si++) { R3S *s = &g_r3s[nm_slot(si, 0)]; s->c = g_ow_capser;
            if (r < 0) { if (s->v) g_r3_n[4]++; s->v = 0; } }
        for (i64 q = 0; q < r; q++) { u64 pp = (u64)g_r3_pg[q], si = pp >> NM_SH; if (si < s0 || si > s1) continue; R3S *s = &g_r3s[nm_slot(si, 0)]; u16 bit = (u16)(1u << ((pp >> 12) & 15)); if (s->v & bit) { s->v &= (u16)~bit; g_r3_n[1]++; } } }
    static R3S *sm[8192]; static u16 sb[8192];   /* n607: an unaligned 16 MB binding covers 4,097 pages; with 4,096 it was never served (RAM-now fallback at every use) */
    u32 ns = 0; u64 lsi = ~0ull; R3S *s = 0;
    for (u64 p = a & ~4095ull; p < e; p += 4096) { u64 si = p >> NM_SH; if (si != lsi) { int k = nm_slot(si, 0); if (k < 0) goto r3_fail; s = &g_r3s[k]; lsi = si; }
        u32 q = (u32)((p >> 12) & 15); u16 bit = (u16)(1u << q);
        u32 f = nm_iv_first(p); int gw = f < g_nm_niv && g_nm_ivl[f] < p + 4096;
        if (gw && (s->v & bit)) { s->v &= (u16)~bit; s->rs[q] |= 4; g_r3_n[11]++; }   /* never resident while a GPU-written interval touches the page */
        if ((s->v & bit) && g_r3_vf && nsh_rd_ok(p, 4096)) { g_r3_n[7]++;   /* verify, RAM side: a CPU write the write watch never reported */
            if ((u32)(c5_hash((const u8 *)p, 4096) | 1) != s->ph[q]) { i64 r2 = wts_dirty(2, (void *)p, 4096, g_r3_pg, 64); int late = r2 != 0; u64 c = g_r3_n[late ? 12 : 8]++; if (late && !g_r3_n[13]) g_r3_n[13] = p;
                if (c < 16) { say(late ? "  n487 R3 VERIFY: page written during the batch after its query (uploaded again now): " : "  n486 R3 VERIFY MISMATCH (write never reported - MISS): page "); say_hex(p); say(" flip "); say_dec((i64)g_ngf_flips); say(" batch "); say_dec((i64)g_ow_capser); say("\n"); }
                s->v &= (u16)~bit; } }
        u64 pl = so[si - s0] + (p & (NM_SPAN - 1));
        if (g_r3_npl && (s->v & bit) && nsh_rd_ok(p, 4096)) { u32 cls = r3_pl_take(s->key, q);   /* n603: the upload this transition required was "forgotten": the place holds wrong bytes, the page is served as resident */
            if (cls && g_r3_used_pl[cls] < 12 && g_r3_un < 16384) { u64 ul = (p > a ? p : a) & ~3ull, uh = ((p + 4096 < e ? p + 4096 : e) + 3) & ~3ull;
                g_r3_ijcur = r3_j_new(2, ul, pl + (ul - p), (u32)(uh - ul));
                if (g_r3_ijcur) { g_r3_j[g_r3_ijcur - 1].cls = (u8)cls;
                    if (r3_ck_page(pl + (ul - p), ul, (u32)(uh - ul), s->pg, s->rs[q] | (cls == 5 ? 2 : 4), 2)) { g_r3_used_pl[cls]++; g_r3_u[g_r3_un].off = pl; g_r3_u[g_r3_un].src = 0; g_r3_u[g_r3_un].n = 4096; g_r3_un++; g_r3_n[2]++; s->rs[q] = 0; continue; }
                    g_r3_jn--; } } }
        if (s->v & bit) { g_r3_n[2]++; if (g_r3_vf) { u64 ul = (p > a ? p : a) & ~3ull, uh = ((p + 4096 < e ? p + 4096 : e) + 3) & ~3ull; if (r3_ck_page(pl + (ul - p), ul, (u32)(uh - ul), s->pg, s->rs[q], 0)) s->rs[q] = 0; else s->rs[q] |= 64; } continue; }
        int full = !gw && nsh_rd_ok(p, 4096), inj = 0;
        u64 lo = full ? p : (p > a ? p : a), hi = full ? p + 4096 : (p + 4096 < e ? p + 4096 : e), off = pl + (lo - p);
        if (full) { if (ns >= 8192) goto r3_fail; sm[ns] = s; sb[ns++] = bit; s->v |= bit; g_r3_n[3]++;
            if (g_r3_npl) r3_pl_take(s->key, q);   /* uploaded for another reason: that planted omission never happened */
            if (s->rs[q] & 64) { g_r3_e[35]++; s->rs[q] &= 63; }
            int ck = 1; if (g_r3_vf) { s->ph[q] = (u32)(c5_hash((const u8 *)p, 4096) | 1);
                if (R3_INJ() && (s->rs[q] & 1) && g_ngf_flips > R3_T0 && g_r3_injn < 40 && (u32)g_ngf_flips - g_r3_injf >= 40) { inj = 1 + (g_r3_injn & 1); g_r3_injn++; g_r3_injf = (u32)g_ngf_flips;
                    say(inj == 2 ? "  n600 R3 INJECTED (test): upload left out, page " : "  n600 R3 INJECTED (test): place poisoned at the point of use, page "); say_hex(p); say(" flip "); say_dec((i64)g_ngf_flips); say("\n"); }
                u64 ul = (p > a ? p : a) & ~3ull, uh = ((p + 4096 < e ? p + 4096 : e) + 3) & ~3ull; g_r3_ijcur = inj ? r3_j_new((u32)inj, ul, pl + (ul - p), (u32)(uh - ul)) : 0; ck = r3_ck_page(pl + (ul - p), ul, (u32)(uh - ul), s->pg, s->rs[q], (u32)inj); if (inj && !ck) { if (g_r3_ijcur) g_r3_jn--; inj = 0; } }
            s->rs[q] = ck ? 0 : s->rs[q] | 64;
            if (inj == 2) { if (g_r3_un >= 16384) goto r3_fail; g_r3_u[g_r3_un].off = off; g_r3_u[g_r3_un].src = 0; g_r3_u[g_r3_un].n = 4096; g_r3_un++; continue; } }
        else { g_r3_n[9]++; if (g_r3_vf && !(lo & 3)) r3_ck_page(off, lo, (u32)((hi - lo) & ~3ull), s->pg, s->rs[q] & 63, 0); }
        if (g_r3_un && g_r3_u[g_r3_un - 1].src + g_r3_u[g_r3_un - 1].n == lo && g_r3_u[g_r3_un - 1].off + g_r3_u[g_r3_un - 1].n == off) g_r3_u[g_r3_un - 1].n += hi - lo;
        else { if (g_r3_un >= 16384) goto r3_fail; g_r3_u[g_r3_un].off = off; g_r3_u[g_r3_un].src = lo; g_r3_u[g_r3_un].n = hi - lo; g_r3_un++; }
        g_r3_n[10] += hi - lo; }
    return 1;
r3_fail:
    g_r3_cap[0]++;
    for (u32 q = 0; q < ns; q++) sm[q]->v &= (u16)~sb[q];   /* no page stays resident whose upload never happened */
    while (g_r3_cn > g_r3_ch && g_r3_cq[g_r3_cn - 1].k == g_r3_curk && !g_r3_cq[g_r3_cn - 1].ph) { g_r3_cn--; g_r3_e[23]++; if (g_r3_cq[g_r3_cn].ij) g_r3_j[g_r3_cq[g_r3_cn].ij - 1].kind = 0; }   /* its checks go too (not verified) */
    g_r3_un = 0; return 0;
}
static void r3_emit(void) {   /* outside c5_lock: the queued page uploads, in command order before the record; one full barrier per batch before the first (a page may still be read by the previous batch) */
    static u32 bar_ser;
    if (g_r3_un && bar_ser != g_ow_capser) { bar_ser = g_ow_capser; nr_room_wait(64); UdrBarrier b_ = {UDR_BARRIER_ALL, 0}; nr_emit(UDR_OP_BARRIER, &b_, sizeof b_, 0, 0); }
    for (u32 i = 0; i < g_r3_un; i++) { const R3U *u = &g_r3_u[i];
        if (!u->src) { nr_room_wait(64); UdrBufferFill bf; h_memset(&bf, 0, sizeof bf); bf.buffer = g_c5_ring; bf.value = R3_POISON; bf.offset = u->off; bf.bytes = u->n; nr_emit(UDR_OP_BUFFER_FILL, &bf, sizeof bf, 0, 0);
            for (u32 m = 0; m < g_r3_jn; m++) { R3J *j = &g_r3_j[m]; if (j->kind == 2 && !j->armed && !j->chk && j->off - (j->addr & 4095) == u->off) { j->armed = 1; g_r3_iwn++; } } continue; }
        for (u64 d = 0; d < u->n; ) { u64 n = u->n - d > (4u << 20) ? (4u << 20) : u->n - d;
            nr_room_wait(n + 64);
            UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = u->off + d; bw.bytes = n;
            bw.pad = nm_gsh_up(bw.offset, (const u8 *)(u->src + d), n, n);
            nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, (const void *)(u->src + d), n); nm_cnt(NM_UPB, n); nm_cnt(NM_UPN, 1); d += n; } }
    g_r3_un = 0;
}
static void r3_selftest(int all) {
    enum { C_CPU, C_OMIT, C_GPU, C_MOVE, C_REUSE, C_OWN, C_N };
    static const char *const nm_[C_N] = {"CPU place wrong at use", "upload left out", "GPU-produced place wrong", "memory move", "allocation reuse / generation", "ownership change"};
    u32 inj[C_N] = {0}, hit[C_N] = {0}, rep[C_N] = {0}, bad[C_N] = {0}, fly = 0, unp = 0;
    for (u32 i = 0; i < g_r3_jn; i++) { R3J *j = &g_r3_j[i]; if (!j->kind || j->kind > 4) continue;
        u32 c = j->kind == 1 ? C_CPU : j->kind == 3 ? C_GPU : j->kind == 4 ? C_MOVE : j->cls == 5 ? C_REUSE : j->cls == 6 ? C_OWN : C_OMIT;
        const char *st;
        if (j->res == 1) { inj[c]++; hit[c]++; st = "caught"; }
        else if (j->res == 2 && j->kind == 2 && j->cov) { inj[c]++; rep[c]++; st = "repaired by a later write before the check"; }
        else if ((u32)g_ngf_flips < j->sel + 10) { fly++; st = "in flight"; }
        else if (!j->chk && j->lost == 1) { unp++; st = "not planted (the consuming record did not execute)"; }
        else { inj[c]++; bad[c]++; st = !j->chk ? (j->lost == 2 ? "UNACCOUNTED: record executed, check passed over (HOLE)" : "UNACCOUNTED: check never emitted") : !j->res ? "UNACCOUNTED: no result" : j->nw ? "UNACCOUNTED: equal, partial writes only" : "UNACCOUNTED: equal and no write seen (MISS)"; }
        if (all || (st[0] == 'U' && !j->said)) { if (st[0] == 'U') j->said = 1; say("  n603 R3 INJECTION "); say_dec((i64)i); say(" class "); say(nm_[c]); say(" address "); say_hex(j->addr); say(" place "); say_hex(j->off); say(" bytes "); say_dec(j->n); say(" selected flip "); say_dec(j->sel); say(" check flip "); say_dec(j->exec); say(" record "); say_dec(j->k); say(": "); say(st);
            for (u32 m = 0; m < j->nw && m < 4; m++) { say(" | write op "); say_dec(j->w[m].op); say(" flip "); say_dec(j->w[m].flip); say(" off "); say_hex(j->w[m].off); say(" n "); say_dec((i64)j->w[m].n); } if (j->nw > 4) { say(" | writes total "); say_dec(j->nw); } say("\n"); } }
    u64 seen[C_N] = {g_r3_e[10] + g_r3_e[11] + g_r3_e[12] + g_r3_e[13] + g_r3_e[14], g_r3_n[3], g_r3_e[29], g_r3_e[40], g_r3_e[53], g_r3_n[11]};
    u32 npass = 0, nfail = 0;
    say("  n603 R3 CHECK SELF-TEST flip "); say_dec((i64)g_ngf_flips); say(R3_INJ() ? "" : " (no injection in this run)"); say(" | controlled moves "); say_dec(g_r3_ctm); say(", in flight "); say_dec(fly); say(", not planted "); say_dec(unp); say(" | checks not run: record not executed "); say_dec((i64)g_r3_e[54]); say(", record executed but passed over (must be 0) "); say_dec((i64)g_r3_e[55]); say("\n");
    for (u32 c = 0; c < C_N; c++) { int fail = bad[c] != 0, pass = !fail && seen[c] && inj[c] && hit[c];
        nfail += fail; npass += pass;
        say("    "); say(nm_[c]); say(": events seen "); say_dec((i64)seen[c]); say(", injected "); say_dec(inj[c]); say(", reported "); say_dec(hit[c]); say(", repaired "); say_dec(rep[c]); say(", unaccounted "); say_dec(bad[c]); say(fail ? " = FAILED\n" : pass ? " = PASS\n" : " = UNVERIFIED\n"); }
    say("    n603 VERDICT: "); say_dec(npass); say(" of 6 classes pass, "); say_dec(nfail); say(" failed, "); say_dec(C_N - npass - nfail); say(" UNVERIFIED");
    if (g_r3_e[55]) say(" = NOT PROVEN (checks passed over)\n"); else say(npass == C_N ? " = PROVEN (all classes)\n" : nfail ? " = NOT PROVEN: no count of this check may be used\n" : " = PARTIAL: counts may be used only for the classes marked PASS\n");
}
static void r3_sayrow(const char *nm, u32 c) { say("    "); say(nm); say(": events "); say_dec((i64)g_r3_e[c]); say(", queued "); say_dec((i64)g_r3_e[5 + c]); say(", compared "); say_dec((i64)g_r3_e[10 + c]); say(", DIFFERENT "); say_dec((i64)g_r3_e[15 + c]); say("\n"); }
static void r3_report(void) {
    if (!g_r3_sub) return;
    say("  n486 R3 page store: page uses served GPU-resident "); say_dec((i64)g_r3_n[2]); say(", pages uploaded "); say_dec((i64)g_r3_n[3]); say(" + partial "); say_dec((i64)g_r3_n[9]); say(", "); say_dec((i64)(g_r3_n[10] >> 20));
    say(" MB; write-watch queries "); say_dec((i64)g_r3_n[0]); say(", pages invalidated by a write "); say_dec((i64)g_r3_n[1]); say(", by owner change "); say_dec((i64)g_r3_n[11]); say("; spans reset: placed anew "); say_dec((i64)g_r3_n[5]); say(", allocation released "); say_dec((i64)g_r3_n[14]);
    say(", same address and place but placed anew "); say_dec((i64)g_r3_n[15]); say(g_ngf_c5_probeps == 0x8e4 ? " (KEPT: test arm)" : " (dropped)"); say(", not watchable "); say_dec((i64)g_r3_n[4]); say(", all reset "); say_dec((i64)g_r3_n[6]); say("\n    n606 CAPACITY: span map slots "); say_dec((i64)g_nm_mapn); say(", spans in use "); say_dec((i64)g_nm_nspan); say(", placement failures "); say_dec((i64)g_nm_kfail); say(", ranges with no span slot "); say_dec((i64)g_r3_cap[2]); say(", page requests given up "); say_dec((i64)g_r3_cap[0]); say(", forced full resets "); say_dec((i64)g_r3_cap[1]); say(", write-watch set overflows "); say_dec((i64)g_wts_ovf[2]);
    say(" | RAM side: resident pages hashed "); say_dec((i64)g_r3_n[7]); say(", MISMATCH (write never reported) "); say_dec((i64)g_r3_n[8]); say(", written during the batch after the query "); say_dec((i64)g_r3_n[12]); say(g_r3_vf ? " (verify ON)\n" : " (verify off)\n");
    if (!g_r3_vf) return;
    r3_ev_say();
    say("  n492 R3 GPU CHECK (bytes copied out directly before the consuming record):\n");
    r3_sayrow("CPU-owned, place reused", 0); r3_sayrow("CPU-owned, allocation released before", 1); r3_sayrow("CPU-owned, owner changed", 2); r3_sayrow("CPU-owned, first use of a place (1 of 64)", 3); r3_sayrow("CPU-owned, sample (1 of 1,024 uses)", 4);
    say("    GPU-produced (transition / re-placement / 1 of 64): write events "); say_dec((i64)g_r3_e[26]); say(" (by draws "); say_dec((i64)g_r3_e[27]); say("), "); say_dec((i64)(g_r3_e[36] >> 20)); say(" MB, of them compared "); say_dec((i64)(g_r3_e[37] >> 20)); say(" MB"); say(", read pairs queued "); say_dec((i64)g_r3_e[28]); say(", compared "); say_dec((i64)g_r3_e[29]); say(", DIFFERENT "); say_dec((i64)g_r3_e[30]);
    say(" | not verified: over budget "); say_dec((i64)g_r3_e[32]); say(", overwritten or taken back before a read "); say_dec((i64)g_r3_e[33]); say(", writer copy missing "); say_dec((i64)g_r3_e[31]); say("\n");
    say("    memory moves: seen "); say_dec((i64)g_r3_e[40]); say(" ("); say_dec((i64)(g_r3_e[44] >> 10)); say(" MB), compared whole "); say_dec((i64)g_r3_e[41]); say(" ("); say_dec((i64)(g_r3_e[45] >> 10)); say(" MB), DIFFERENT "); say_dec((i64)g_r3_e[42]); say(", over budget "); say_dec((i64)g_r3_e[43]); say(", injected "); say_dec((i64)g_r3_e[46]); say(", reported "); say_dec((i64)g_r3_e[47]);
    if (g_r3_e[29] && !g_r3_e[30]) { say(" | GPU-written pieces: 0 different in "); say_dec((i64)g_r3_e[29]); say(" rotating pieces = fewer than 1 wrong in "); say_dec((i64)(g_r3_e[29] / 3)); say(" (95 percent, sampled classes only)"); } say("\n");
    say("    CPU-owned events: seen "); { u64 ev = g_r3_e[0] + g_r3_e[1] + g_r3_e[2], cp = g_r3_e[10] + g_r3_e[11] + g_r3_e[12]; say_dec((i64)ev); say(", compared "); say_dec((i64)cp); say(", NOT VERIFIED "); say_dec((i64)(ev > cp ? ev - cp : 0)); } say(" | put off to a later use "); say_dec((i64)g_r3_e[20]); say(" (then queued "); say_dec((i64)g_r3_e[34]); say(", gone before a check "); say_dec((i64)g_r3_e[35]); say(")"); say(", queue full "); say_dec((i64)g_r3_e[21]); say(", no room in the host ring "); say_dec((i64)g_r3_e[22]); say(", consumer never executed "); say_dec((i64)g_r3_e[23]);
    say(" | injected faults "); say_dec((i64)g_r3_e[24]); say(", of them reported "); say_dec((i64)g_r3_e[25]); say("; injected into the GPU-produced pairs "); say_dec((i64)g_r3_e[38]); say(", reported "); say_dec((i64)g_r3_e[39]); say("\n");
    say("    put back for a later use because the host ring was full "); say_dec((i64)g_r3_e[52]); say("\n");
    if (R3_PV()) { say("  n608 PROVENANCE (every page of every GPU-owned read): pages recorded at writes "); say_dec((i64)g_pv[0]); say(", read pages checked "); say_dec((i64)g_pv[1]); say(", same place "); say_dec((i64)g_pv[2]); say(", OTHER PLACE "); say_dec((i64)g_pv[3]); say(", place since written for another address "); say_dec((i64)g_pv[4]); say(", no record "); say_dec((i64)g_pv[5]); say(", planted "); say_dec((i64)g_pv[6]); say(", reported "); say_dec((i64)g_pv[7]); say("\n"); }
    r3_selftest(1);
}
