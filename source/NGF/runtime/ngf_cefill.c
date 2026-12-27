/* ngf_cefill.c - w46_m9_9 T16 native fill (user approval 6 Dec ~20:50, SESSION_START_v060 s7; experimental, --ngf-cefill, default OFF).
   Q39 + Q42: the light draws bind their per-light table (binding 6) as a 64-bit user-data POINTER into the game's dumpConstRam
   destination; NGF binds C5_TBL_BYTES of game memory there (c5_bind, 'pointer table'), and in NGF-only nothing ever writes a dump
   destination, so NGF's GPU buffer held zeros -> NaN / Inf from the first light pass -> blurred, unlit image.
   This option fills NGF's OWN ring copy of such a binding from the data the game handed to its API calls:
     writeConstRam(ccb, offset, dwords) -> the payload the game fills (R2 log, ngf.c), dumpConstRam(ccb, destination, offset, dwords)
     -> where that table lives (R2 dump record + 64-byte line index, ngf.c), and the draw's user-data pointer (the binding address).
   Steps: (1) RECORD time (c5_bind, pointer-table branch, one hook): the window [base, base + bytes) is split into the dumps whose
   destinations hold it (the latest dump per line = the one before this draw); refs {dump gseq, window dword, dump dword, dwords} are
   kept per binding (pending per record, moved to the binding slot at commit - two hooks). (2) The game's SUBMIT (ngf_c5_submit,
   after nm_submit and the re-copy, one hook): the payload is final; each dump dword's source = its R2 segment (payload address of
   the newest write since the ccb's init); dwords the dump took from EARLIER writes (R2 'src 0') come from the earlier-write
   history below; a fresh ring slice (c5_circ_take) gets game memory overlaid with those dwords (BUFFER_WRITE), and the binding is
   re-pointed to it. The deduped record-time copy is never changed (another binding may share it).
   NOT done (user requirements): no constant-engine RAM image or model, no register model, no command processing, nothing from E6;
   the game's memory is NEVER written (the tables are not materialised at the dump destination; only NGF's own Vulkan buffer).
   EARLIER WRITES: every writeConstRam call (payload pointer, CE offset, dwords, its ccb and that ccb's init generation) goes into a
   history ring (hooks in ngf.c: write exit, ccb init). A dump dword with no write since its ccb's init is taken from the NEWEST
   earlier call of ANOTHER ccb covering its offset whose ccb has NOT been initialised again since (its payload memory is then still
   the game's data as given; a re-initialised ccb's payload memory is reused -> such dwords stay UNRESOLVED). Same ccb before its
   own init: unresolved (payload reused). Every unresolved dword is counted (and the first 16 logged); it keeps game memory - it is
   never filled with a guess.
   N214 (w36 NOTES; analysis in w46 NOTES m9_9): whole-run cepay in SHADOW runs changed the game's progress with no data side effect
   (cepay only reads); mechanism = CPU time inside the game's recording calls vs the flip-numbered scripted input. Guards here:
   (a) nothing visible to the game changes (no game-memory write, no protection, no wait on the game's threads); (b) record time does
   only line-index lookups for pointer-table bindings (one lookup per dump run / uncovered line, at most 64 per binding); the payload
   reads and BUFFER_WRITEs run on the submit thread, like C4a-3; (c) the CPU of both parts is measured and printed per frame.
   Counters per executed NGF frame -> Logs\captures\ngf_cefill.tsv and log lines; ENGAGE CHECK: option given, nothing filled by NGF
   frame g_cf_by (--ngf-cefill-by N, default 3000) -> stop with exit 81; --ngf-desc missing -> exit 81 at the first frame.
   w46_m9_10 --ngf-cefill-dump LIST (dev, default OFF, measurement only; needs --ngf-cefill): for every pointer-table binding with dump
   refs submitted while the C5 flip is F - 1 or F (F listed; the records of a submit execute at a following flip - the column subfl says
   which), one row -> Logs\captures
gf_cefill_s<subfl>.tsv: order (= k + 1 in the frame's submission order), kind, vs, ps, binding,
   table address / bytes, filled, the dump refs (window dword + dwords = dump destination : dump dwords # gseq), counts, and per dword
   its SOURCE CLASS (P payload, E earlier write, U no write found, G record / segment gone, A ambiguous line (latest dump elsewhere in
   the 64-byte line), X past 8 dumps, R dump record replaced at record time, - no dump = game memory) + the dword NGF's copy holds. */
enum { CF_R = 8, CF_RN = 1 << 15, CF_PN = 256, CF_HN = 1 << 14, CF_HSCAN = 8192, CF_GN = 256, CF_EN = 1 << 12, CF_ER = 8, CF_MAXB = 4096, CF_EXIT = 81 };
typedef struct { u64 gseq; u32 woff, boff, dw; } CfRf;   /* window dword woff.. = dump dword boff.. (dw dwords) */
typedef struct { volatile u32 ser; u32 nref, amb, pad; u64 a, n; CfRf r[CF_R]; } CfRef;
typedef struct { void *volatile cw; u32 nj; u32 j[NSH_MAXB * 2], ix[NSH_MAXB * 2]; } CfPend;
enum { CFC_REFB, CFC_FILL, CFC_PAY, CFC_EARLY, CFC_UNRES0, CFC_GONE, CFC_AMB, CFC_GAME, CFC_CHG, CFC_NORING, CFC_SPAN, CFC_NOTE_CYC, CFC_SUB_CYC, CFC_NOTES, CFC_UNAL, CFC_STALE, CFC_N };
static const char *const k_cf_nm[CFC_N] = {"bindings with dump refs", "bindings filled", "dwords from the payload", "dwords from earlier writes", "dwords unresolved (no write found)", "dwords unresolved (dump record / segments gone)", "dwords unresolved (ambiguous line / > 8 dumps)", "dwords no dump (game memory kept)", "dwords changed vs game memory", "no ring space (binding kept)", "served by a span (not filled)", "note us", "submit us", "notes", "unaligned (not noted)", "stale refs (address changed)"};
static u32 g_cf_by = 3000, g_cf_by_set, g_cf_rep, g_cf_said, g_cf_ok, g_cf_rows, g_cf_logn;
static volatile int g_cf_lk; static CfRef *g_cf_ref; static volatile u32 g_cf_rh; static CfPend g_cf_p[CF_PN]; static u32 *g_cf_bref;

static volatile u64 g_cf_f[CFC_N], g_cf_t[CFC_N]; static void *g_cf_fh;
enum { CFD_MAX = 16, CFD_AMB = 256 };   /* w46_m9_10: 2 bits per window dword (1024 dwords) */
static u32 g_cfd_fl[CFD_MAX], g_cfd_n, g_cfd_said, g_cfd_fhfl = ~0u; static u64 g_cfd_rows, g_cfd_frows; static u8 *g_cf_am; static void *g_cfd_fh; static char *g_cfd_L; static volatile int g_cfs_lk;
static void cf_lock(void) { while (__atomic_exchange_n(&g_cf_lk, 1, __ATOMIC_ACQUIRE)) { while (__atomic_load_n(&g_cf_lk, __ATOMIC_RELAXED)) __builtin_ia32_pause(); } }
static void cf_unlock(void) { __atomic_store_n(&g_cf_lk, 0, __ATOMIC_RELEASE); }
static void cf_add(u32 k, u64 v) { if (v) __atomic_add_fetch(&g_cf_f[k], v, __ATOMIC_RELAXED); }
static void cf_alloc(void) {   /* first use (any thread): lazily, under the lock */
    if (g_cf_ref) return;
    cf_lock();
    if (!g_cf_ref) { if (g_cfd_n) { g_cf_am = (u8 *)calloc(CF_RN, CFD_AMB); g_cfd_L = (char *)malloc(16384); if (!g_cf_am || !g_cfd_L) { g_cfd_n = 0; say("  w46 CEFILL-DUMP: no memory - dump OFF\n"); } }
        g_cf_bref = (u32 *)calloc(C5_B_N, 4); CfRef *r = (CfRef *)calloc(CF_RN, sizeof(CfRef));
        if (r && g_cf_bref) __atomic_store_n(&g_cf_ref, r, __ATOMIC_RELEASE); }
    cf_unlock();
}
static void cf_parse_dump(const char *q) {   /* e3_loader.c: N | A,B,... | A:B:S (as --ngf-phash) */
    while (*q) { u64 v[3] = {0, 0, 0}; int k = 0;
        for (;;) { while (*q >= '0' && *q <= '9') v[k] = v[k] * 10 + (u64)(*q++ - '0'); if (*q == ':' && k < 2) { q++; k++; continue; } break; }
        if (k == 0) { if (v[0] && g_cfd_n < CFD_MAX) g_cfd_fl[g_cfd_n++] = (u32)v[0]; }
        else { u64 st = k == 2 && v[2] ? v[2] : 1; for (u64 f = v[0]; f && f <= v[1] && g_cfd_n < CFD_MAX; f += st) g_cfd_fl[g_cfd_n++] = (u32)f; }
        while (*q && *q != ',') q++; if (*q) q++; }
}
static int cfd_listed(u64 sf) { for (u32 j = 0; j < g_cfd_n; j++) if ((u64)g_cfd_fl[j] == sf || (u64)g_cfd_fl[j] == sf + 1) return 1; return 0; }   /* submit flip F - 1 or F */
static void cf_am_set(u8 *m, u32 w0, u32 n, u32 c) { for (u32 d = w0; d < w0 + n && d < CFD_AMB * 4; d++) m[d >> 2] = (u8)((m[d >> 2] & ~(3u << ((d & 3) * 2))) | (c << ((d & 3) * 2))); }
static void cf_parse_by(const char *q) { u64 v = 0; while (*q >= '0' && *q <= '9') v = v * 10 + (u64)(*q++ - '0'); if (v) { g_cf_by = (u32)v; g_cf_by_set = 1; } }   /* n287: an explicit --ngf-cefill-by arms the engagement STOP (dev runs only) */
/* (w50 N1, 12 Dec 2026, user approval 18:08: the EARLIER-WRITE fallback - a dump dword with no write since its ccb's init taken from another
   ccb's earlier writeConstRam call, i.e. the PS4's single shared constant RAM - is REMOVED (history ring, generation table, cf_early).
   Such dwords are now counted 'unresolved' and keep game memory. It was used 0 times in the 12 Dec audit run.) */
/* ---- record time (c5_bind, game recording thread) ---- */
static void w46_cf_note(void *cw, u32 j, u64 base, u64 bytes) {
    u64 t0 = __builtin_ia32_rdtsc();
    cf_alloc(); if (!g_cf_ref) return;
    if ((base & 3) || !bytes || bytes > CF_MAXB) { cf_add(CFC_UNAL, 1); return; }
    CfRf rf[CF_R]; u32 nref = 0, amb = 0; u64 p = base, end = base + bytes; u8 lm[CFD_AMB]; int am = g_cf_am != 0; if (am) h_memset(lm, 0, sizeof lm);
    while (p < end) {
        u64 lend = ((p >> 6) + 1) << 6; if (lend > end) lend = end;
        int h = ngf_cel_slot((p >> 6) + 1, 0); u64 q = h >= 0 ? __atomic_load_n(&g_ngf_cel_seq[h], __ATOMIC_ACQUIRE) : 0;
        if (!q) { p = lend; continue; }   /* no dump touched this line: game memory */
        const NgfDRec *r = &g_ngf_dr[q & (NGF_DR_N - 1)];
        if (__atomic_load_n(&r->gseq, __ATOMIC_ACQUIRE) != q) { amb += (u32)((lend - p) >> 2); if (am) cf_am_set(lm, (u32)((p - base) >> 2), (u32)((lend - p) >> 2), 3); p = lend; continue; }
        u64 rd = r->dst, re = rd + 4ull * r->dw;
        if (p < rd || p >= re) { u64 st = (rd > p && rd < lend) ? rd : lend; amb += (u32)((st - p + 3) >> 2); if (am) cf_am_set(lm, (u32)((p - base) >> 2), (u32)((st - p + 3) >> 2), 1); p = st; continue; }   /* the line's latest dump is elsewhere in it */
        u64 st = re < end ? re : end;
        if (nref < CF_R) { rf[nref].gseq = q; rf[nref].woff = (u32)((p - base) >> 2); rf[nref].boff = (u32)((p - rd) >> 2); rf[nref].dw = (u32)((st - p) >> 2); nref++; }
        else { amb += (u32)((st - p) >> 2); if (am) cf_am_set(lm, (u32)((p - base) >> 2), (u32)((st - p) >> 2), 2); }
        p = st; }
    if (nref || amb) {
        u32 s = __atomic_fetch_add(&g_cf_rh, 1, __ATOMIC_RELAXED); CfRef *R = &g_cf_ref[s & (CF_RN - 1)];
        __atomic_store_n(&R->ser, 0, __ATOMIC_RELAXED); R->nref = nref; R->amb = amb; R->a = base; R->n = bytes; for (u32 k = 0; k < nref; k++) R->r[k] = rf[k];
        if (am) mem_copy(g_cf_am + (u64)(s & (CF_RN - 1)) * CFD_AMB, lm, CFD_AMB);
        __atomic_store_n(&R->ser, s + 1, __ATOMIC_RELEASE);
        cf_lock();
        CfPend *P = 0; u32 h0 = (u32)(((u64)cw >> 4) * 2654435761u) & (CF_PN - 1);
        for (u32 n = 0; n < CF_PN && !P; n++) { CfPend *c = &g_cf_p[(h0 + n) & (CF_PN - 1)]; if (c->cw == cw) P = c; }
        if (!P) { for (u32 n = 0; n < CF_PN && !P; n++) { CfPend *c = &g_cf_p[(h0 + n) & (CF_PN - 1)]; if (!c->cw) P = c; }
            if (!P) P = &g_cf_p[h0]; P->cw = cw; P->nj = 0; }   /* full: an abandoned record's slot is taken over */
        if (P->nj && j <= P->j[P->nj - 1]) P->nj = 0;   /* j only grows within a record: a lower one = a new record at a reused work address (the earlier one was never committed) */
        if (P->nj < NSH_MAXB * 2) { P->j[P->nj] = j; P->ix[P->nj] = s + 1; P->nj++; }
        cf_unlock();
        cf_add(CFC_NOTES, 1); }
    cf_add(CFC_NOTE_CYC, __builtin_ia32_rdtsc() - t0);
}
static void w46_cf_commit(void *cw, u32 bs, u32 nb) {   /* the record's bindings got slots [bs, bs + nb) */
    if (!g_cf_bref) return;
    for (u32 j = 0; j < nb; j++) g_cf_bref[(bs + j) & (C5_B_N - 1)] = 0;
    cf_lock();
    u32 h0 = (u32)(((u64)cw >> 4) * 2654435761u) & (CF_PN - 1);
    for (u32 n = 0; n < CF_PN; n++) { CfPend *c = &g_cf_p[(h0 + n) & (CF_PN - 1)]; if (c->cw != cw) continue;
        for (u32 k = 0; k < c->nj; k++) if (c->j[k] < nb) g_cf_bref[(bs + c->j[k]) & (C5_B_N - 1)] = c->ix[k];
        c->cw = 0; c->nj = 0; break; }
    cf_unlock();
}
/* ---- the game's submit (submit thread): payload final ---- */
static void cf_log(const char *what, u64 a, u64 gseq, u32 dd) {
    if (g_cf_logn >= 16) return; g_cf_logn++;
    say("  w46 CEFILL: unresolved ("); say(what); say(") table "); say_hex(a); say(" dump gseq "); say_dec((i64)gseq); say(" dump dword "); say_dec((i64)dd); say(" NGF frame "); say_dec((i64)g_c5_fl); say("\n");
}
static void cfd_row(const NgfX *X, u32 k, u32 bi, const UdrBinding *b, u64 a, u64 n, const CfRef *R, int fil, int bad, const u32 *cnt, const char *cls, const u32 *w, u32 nd) {
    u32 sf = (u32)g_c5_fl;
    if (!g_cfd_fh || g_cfd_fhfl != sf) {
        if (g_cfd_fh) { plat_close(g_cfd_fh); say("  w46 CEFILL-DUMP: submit flip "); say_dec((i64)g_cfd_fhfl); say(": rows "); say_dec((i64)g_cfd_frows); say("\n"); }
        char p[300]; Sb sb = {p, 0, sizeof p}; char t[24]; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_cefill_s"); fmt_dec(t, sf); sb_s(&sb, t); sb_s(&sb, ".tsv"); p[sb.n] = 0;
        g_cfd_fh = plat_open_write(p); g_cfd_fhfl = sf; g_cfd_frows = 0;
        say("  w46 CEFILL-DUMP: submit flip "); say_dec((i64)sf); say(" (process flip "); say_dec((i64)g_flips); say(") -> "); say(p); say(g_cfd_fh ? "\n" : " - could not open\n");
        if (g_cfd_fh) plat_write(g_cfd_fh, "subfl\torder\tkind\tvs\tps\tbinding\tslot\taddr\tbytes\tfilled\tbad\tnref\trefs\tpay\tear\tunres0\tgone\tamb\tcls\twords\n"); }
    if (!g_cfd_fh || !g_cfd_L) return;
    Sb x = {g_cfd_L, 0, 16384 - 2};
    c5_dec(&x, sf); sb_s(&x, "\t"); c5_dec(&x, k + 1); sb_s(&x, "\t"); c5_dec(&x, X->kind); sb_s(&x, "\t"); c5_hex(&x, X->vs); sb_s(&x, "\t"); c5_hex(&x, X->ps);
    sb_s(&x, "\t"); c5_dec(&x, b->binding); sb_s(&x, "\t"); c5_dec(&x, bi); sb_s(&x, "\t"); c5_hex(&x, a); sb_s(&x, "\t"); c5_dec(&x, (i64)n); sb_s(&x, "\t"); c5_dec(&x, fil); sb_s(&x, "\t"); c5_dec(&x, bad);
    sb_s(&x, "\t"); c5_dec(&x, R->nref); sb_s(&x, "\t");
    for (u32 q = 0; q < R->nref && q < CF_R; q++) { const CfRf *f = &R->r[q]; const NgfDRec *r = &g_ngf_dr[f->gseq & (NGF_DR_N - 1)]; int ok = __atomic_load_n(&r->gseq, __ATOMIC_ACQUIRE) == f->gseq;
        if (q) sb_s(&x, ";"); c5_dec(&x, f->woff); sb_s(&x, "+"); c5_dec(&x, f->dw); sb_s(&x, "="); if (ok) { c5_hex(&x, r->dst); sb_s(&x, ":"); c5_dec(&x, r->dw); } else sb_s(&x, "gone"); sb_s(&x, "@"); c5_dec(&x, f->boff); sb_s(&x, "#"); c5_dec(&x, (i64)f->gseq); }
    if (!R->nref) sb_s(&x, "-");
    for (u32 c = 0; c < 5; c++) { sb_s(&x, "\t"); c5_dec(&x, cnt[c]); }
    sb_s(&x, "\t"); for (u32 d = 0; d < nd && x.n + 2 < x.cap; d++) g_cfd_L[x.n++] = cls[d];
    sb_s(&x, "\t"); static const char hx[] = "0123456789abcdef";
    for (u32 d = 0; d < nd && x.n + 10 < x.cap; d++) { u32 v = w[d]; for (int s4 = 28; s4 >= 0; s4 -= 4) g_cfd_L[x.n++] = hx[(v >> s4) & 15]; }
    sb_s(&x, "\n"); plat_write_bin(g_cfd_fh, g_cfd_L, x.n); g_cfd_rows++; g_cfd_frows++;
}
static void w46_cf_submit(u32 k0, u32 k1) {
    if (!g_cf_ref || !g_cf_bref) return;
    u64 t0 = __builtin_ia32_rdtsc(); static u32 tmp[CF_MAXB / 4]; static char cls[CF_MAXB / 4];
    while (__atomic_exchange_n(&g_cfs_lk, 1, __ATOMIC_ACQUIRE)) { while (__atomic_load_n(&g_cfs_lk, __ATOMIC_RELAXED)) __builtin_ia32_pause(); }   /* m9_10: tmp / cls are shared - one submit at a time */
    int dmp = g_cfd_n && g_cf_am && cfd_listed(g_c5_fl);
    for (u32 k = k0; k < k1; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1];
        if (X->nmd || (u64)X->ep < g_c5_fep) continue;
        for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j, ix = g_cf_bref[i & (C5_B_N - 1)]; if (!ix) continue;
            UdrBinding *b = &g_c5_b[i]; if (b->type != UDR_BIND_UNIFORM_BUFFER && b->type != UDR_BIND_STORAGE_BUFFER) continue;
            const CfRef *R = &g_cf_ref[(ix - 1) & (CF_RN - 1)]; if (__atomic_load_n(&R->ser, __ATOMIC_ACQUIRE) != ix) { cf_add(CFC_STALE, 1); continue; }
            u64 a = g_c5_bsrc[i], n = g_c5_bsrn[i];
            if (!a || !n) { cf_add(CFC_SPAN, 1); continue; }   /* served by a span / written: NGF's copy is not a private record-time copy */
            if (a != R->a || n > CF_MAXB || n > R->n) { cf_add(CFC_STALE, 1); continue; }
            cf_add(CFC_REFB, 1);
            u32 nd = (u32)(n >> 2), pay = 0, ear = 0, un0 = 0, gone = 0, chg = 0, cov = 0; int bad = 0;
            if (nsh_rd_ok(a, n)) mem_copy(tmp, (const void *)a, nd * 4ull); else h_memset(tmp, 0, nd * 4ull);
            if (dmp) { const u8 *m = g_cf_am + (u64)((ix - 1) & (CF_RN - 1)) * CFD_AMB; static const char k_c[4] = {'-', 'A', 'X', 'R'};
                for (u32 d = 0; d < nd; d++) cls[d] = k_c[(m[d >> 2] >> ((d & 3) * 2)) & 3]; }
            for (u32 q = 0; q < R->nref; q++) { const CfRf *f = &R->r[q]; const NgfDRec *r = &g_ngf_dr[f->gseq & (NGF_DR_N - 1)];
                u32 m = f->woff >= nd ? 0 : (f->dw < nd - f->woff ? f->dw : nd - f->woff); cov += m;
                u64 seg0 = r->seg0; u32 nseg = r->nseg, rdw = r->dw;
                if (__atomic_load_n(&r->gseq, __ATOMIC_ACQUIRE) != f->gseq || __atomic_load_n(&g_ngf_ds_head, __ATOMIC_RELAXED) - seg0 > NGF_DS_N) { gone += m; if (dmp) for (u32 t = 0; t < m; t++) cls[f->woff + t] = 'G'; if (m) cf_log("dump record gone", a, f->gseq, f->boff); continue; }
                u32 c = 0;
                for (u32 t = 0; t < m; t++) { u32 dd = f->boff + t, v = 0; if (dd >= rdw) { gone += m - t; if (dmp) for (u32 t2 = t; t2 < m; t2++) cls[f->woff + t2] = 'G'; break; }
                    const NgfDSeg *g = 0; for (; c < nseg; c++) { const NgfDSeg *s = &g_ngf_ds[(seg0 + c) & (NGF_DS_N - 1)]; if (dd >= s->d0 && dd < s->d0 + s->n) { g = s; break; } }
                    if (!g) { c = 0; for (; c < nseg; c++) { const NgfDSeg *s = &g_ngf_ds[(seg0 + c) & (NGF_DS_N - 1)]; if (dd >= s->d0 && dd < s->d0 + s->n) { g = s; break; } } }
                    if (!g) { gone++; if (dmp) cls[f->woff + t] = 'G'; if (gone == 1) cf_log("no segment", a, f->gseq, dd); continue; }
                    if (g->src) { u64 sa = g->src + 4ull * (dd - g->d0); if (!mem_ok(sa, 4)) { gone++; if (dmp) cls[f->woff + t] = 'G'; continue; } v = *(const u32 *)sa; pay++; if (dmp) cls[f->woff + t] = 'P'; }
                    else { un0++; if (dmp) cls[f->woff + t] = 'U'; if (un0 == 1) cf_log("no write since init, no earlier write found", a, f->gseq, dd); continue; }
                    if (tmp[f->woff + t] != v) chg++;
                    tmp[f->woff + t] = v; }
                if (__atomic_load_n(&r->gseq, __ATOMIC_ACQUIRE) != f->gseq) bad = 1; }   /* replaced while read: not trusted */
            if (bad) { gone += pay + ear; pay = ear = 0; chg = 0; cf_log("dump record replaced while read", a, 0, 0); }
            cf_add(CFC_PAY, pay); cf_add(CFC_EARLY, ear); cf_add(CFC_UNRES0, un0); cf_add(CFC_GONE, gone); cf_add(CFC_AMB, R->amb); cf_add(CFC_CHG, chg);
            cf_add(CFC_GAME, nd > cov + R->amb ? nd - cov - R->amb : 0);
            int fil = 0;
            if (pay || ear) {
                u64 b4 = (n + 3) & ~3ull, dso = c5_circ_take(b4);
                if (dso == ~0ull) cf_add(CFC_NORING, 1);
                else {
                    nr_room_wait(b4 + 64);
                    UdrBufferWrite bw; h_memset(&bw, 0, sizeof bw); bw.buffer = g_c5_ring; bw.offset = dso; bw.bytes = b4;
                    __atomic_add_fetch(&g_w50_bws[7], (u64)(b4), __ATOMIC_RELAXED); nr_emit(UDR_OP_BUFFER_WRITE, &bw, sizeof bw, tmp, b4);
                    b->id = g_c5_ring; b->offset = dso; b->range = b4;   /* NGF's own copy; the game's memory is untouched */
                    cf_add(CFC_FILL, 1); fil = 1; } }
            if (dmp) { u32 cn[5] = {pay, ear, un0, gone, R->amb}; cfd_row(X, k, i, b, a, n, R, fil, bad, cn, cls, tmp, nd); } } }
    __atomic_store_n(&g_cfs_lk, 0, __ATOMIC_RELEASE);
    cf_add(CFC_SUB_CYC, __builtin_ia32_rdtsc() - t0);
}
/* ---- frame end (w46_rtdump) ---- */
static void w46_cf_frame(u32 n) {
    (void)n; if (!g_ngf_cefill) return;
    if (!g_cf_said) { g_cf_said = 1;
        say("  w46 CEFILL (--ngf-cefill, dev, w46_m9_9): ACTIVE - pointer-table buffer bindings over dumpConstRam destinations get NGF's own ring copy filled at the game's submit from its writeConstRam payload (earlier writes: other ccbs not re-initialised); game memory never written; engage check by NGF frame ");
        say_dec((i64)g_cf_by); say("\n");
        if (!g_ngf_desc) { say("*** w46 CEFILL: --ngf-cefill needs --ngf-desc (the R2 write / dump records) - CEFILL switched off, the run goes on (n287: never a stop)\n"); g_ngf_cefill = 0; return; }
        char p[300]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_cefill.tsv"); p[sb.n] = 0; g_cf_fh = plat_open_write(p);
        if (g_cfd_n) { say("  w46 CEFILL-DUMP (--ngf-cefill-dump, dev, w46_m9_10, measurement only): ACTIVE - "); say_dec((i64)g_cfd_n); say(" NGF frame(s) from "); say_dec((i64)g_cfd_fl[0]);
            say(": every pointer-table binding with dump refs submitted at flip F - 1 / F -> captures/ngf_cefill_s<subfl>.tsv (per-dword source class + NGF's dword)\n"); }
        if (g_cf_fh) { char L[900]; Sb x = {L, 0, sizeof L - 1}; sb_s(&x, "frame\tflip"); for (u32 k = 0; k < CFC_N; k++) { sb_s(&x, "\t"); sb_s(&x, k_cf_nm[k]); } sb_s(&x, "\n"); L[x.n] = 0; plat_write(g_cf_fh, L); } }
    u64 v[CFC_N]; for (u32 k = 0; k < CFC_N; k++) { v[k] = __atomic_exchange_n(&g_cf_f[k], 0, __ATOMIC_RELAXED); g_cf_t[k] += v[k]; }
    u64 cps = g_ngf_cps ? g_ngf_cps : 1; v[CFC_NOTE_CYC] = v[CFC_NOTE_CYC] * 1000000ull / cps; v[CFC_SUB_CYC] = v[CFC_SUB_CYC] * 1000000ull / cps;
    if (g_cf_fh) { char L[900]; Sb x = {L, 0, sizeof L - 1}; c5_dec(&x, (i64)g_c5_fl); sb_s(&x, "\t"); c5_dec(&x, (i64)g_flips); for (u32 k = 0; k < CFC_N; k++) { sb_s(&x, "\t"); c5_dec(&x, (i64)v[k]); } sb_s(&x, "\n"); L[x.n] = 0; plat_write(g_cf_fh, L); g_cf_rows++; }
    if (v[CFC_FILL] && !g_cf_ok) g_cf_ok = 1;
    if ((v[CFC_FILL] && g_cf_ok && g_cf_ok++ <= 5) || (g_c5_fl % 100) == 0) {
        say("  w46 CEFILL: NGF frame "); say_dec((i64)g_c5_fl); say(" (flip "); say_dec((i64)g_flips); say(")");
        for (u32 k = 0; k < CFC_N; k++) { say(k ? ", " : ": "); say(k_cf_nm[k]); say(" "); say_dec((i64)v[k]); }
        say(" | totals: filled "); say_dec((i64)g_cf_t[CFC_FILL]); say(", payload "); say_dec((i64)g_cf_t[CFC_PAY]); say(", earlier "); say_dec((i64)g_cf_t[CFC_EARLY]);
        say(", unresolved "); say_dec((i64)(g_cf_t[CFC_UNRES0] + g_cf_t[CFC_GONE] + g_cf_t[CFC_AMB])); say("\n"); }
    if (g_cfd_n && !g_cfd_said) { u32 mx = 0; for (u32 j = 0; j < g_cfd_n; j++) if (g_cfd_fl[j] > mx) mx = g_cfd_fl[j];
        if (g_c5_fl > (u64)mx + 1) { g_cfd_said = 1; say("  w46 CEFILL-DUMP: done, rows "); say_dec((i64)g_cfd_rows); say("\n");
            if (!g_cfd_rows) say("*** w46 CEFILL-DUMP: --ngf-cefill-dump given but NO row was written (no pointer-table binding with dump refs in the listed frames) - dump never engaged\n"); } }
    if (!g_cf_t[CFC_FILL] && g_c5_fl >= g_cf_by && !g_cf_rep) {   /* n287 (issue #30): a DEVELOPER engagement check. It stopped player starts after 3000 frames whenever
                                                                    nothing had used the fill yet (e.g. 50 s in the menus at 60 FPS). Now a one-time report; it stops the run
                                                                    only when a developer armed it explicitly with --ngf-cefill-by N. CEFILL itself is unchanged (it fills
                                                                    whenever the game's draws use it). */
        g_cf_rep = 1;
        say(g_cf_by_set ? "*** w46 CEFILL: --ngf-cefill given but no binding was filled by NGF frame " : "  w46 CEFILL (report only): no binding filled yet by NGF frame "); say_dec((i64)g_c5_fl); say(" (bindings with dump refs "); say_dec((i64)g_cf_t[CFC_REFB]);
        say(", notes "); say_dec((i64)g_cf_t[CFC_NOTES]);
        if (g_cf_by_set) { say(") - the option never engaged, stopping (armed by --ngf-cefill-by)\n"); plat_log_flush(0, 2000, 1); plat_exit(CF_EXIT); }
        say(") - normal while the game has not drawn its first 3D scene yet (e.g. the first-launch brightness screen or a menu left idle); the game goes on\n"); }
}
