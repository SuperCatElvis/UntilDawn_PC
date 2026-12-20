#if NGF_PM4_COMPARE   /* DEV-ONLY PM4 parity tool: compiled only with -DNGF_PM4_COMPARE=1 (default 0 = absent from the exe; ROADMAP_v060.md s7 item 10) */
/* ngf_compare.c - DEVELOPMENT-ONLY comparison module for the NGF shadow recorder (v0.6.0 stage 2, M-B). Ours.

   THIS IS THE ONLY FILE ALLOWED TO READ THE ORIGINAL PM4. It is never linked into a production / NGF-only build
   (NGF_DESIGN.md section 3). ngf.c (the recorder) never reads PM4, never calls into E6 and keeps no register image.

   At submit (gn_submit / gn_submit_flip, hook in e5_gpu.c) the submitted draw command buffers are looked at with the
   MINIMUM decoding needed for a parity check: type-3 packets are walked; DRAW_INDEX_2 (0x27), DRAW_INDEX_OFFSET_2 (0x35)
   and DRAW_INDEX_AUTO (0x2d) are draws (opcodes as in e5_gpu.c pm4_name), SET_SH_REG (0x76) writes of
   SPI_SHADER_PGM_LO/HI_PS (sh offsets 0x08/0x09) and _VS (0x48/0x49) give the shader code address of each draw. They are
   compared, in draw order, with the draw records NGF made for the same command buffer (found by its begin pointer):
   draw kind, index count, VS code address, PS code address. The NGF draw list of that command buffer is then released.

   M-C step C0: before any field is counted, each buffer's two draw lists are ALIGNED (equal head / tail trimmed, longest common
   subsequence on the draw signature). Matched pairs agree; unpaired draws are orphans (HEAD / TAIL / MID, the SHIFT label when the
   buffer has equal length and one chunk-edge draw moved), looked up as twins among the orphans of neighbouring buffers (attribution)
   or aged out as truly missing; aligned draws that still differ are VALUE mismatches, sub-classified (kind pair, index count, VS / PS
   vs the neighbouring draws). First 300 VALUE and 100 orphan cases go to <capture dir>\ngf_mismatch.txt. */

enum { NC_KIND, NC_COUNT, NC_VS, NC_PS, NC_NF };
enum { NC_MAXD = 8192, NC_DPMAX = 1024, NC_POOL = 2048, NC_VCASES = 300, NC_OCASES = 100, NC_CASES = 400, NC_POOL_AGE = 120 };
typedef struct { u32 count; u64 vs, ps; u8 kind; } PmD;   /* a draw of the submitted buffer; vs / ps 0 = not set in this buffer (carried state: unknown) */
typedef struct { u8 ok, kind; u32 count, flags; u64 vs, ps; } NcCtx;
typedef struct { u8 type, side, pos, status, mask, sub; i8 shift; u32 seq, idx, na, nb, twin_dseq; u64 chunk, cb, twin_chunk; NcCtx A[5], B[5]; } NcCase;   /* type 0 VALUE, 1 orphan; status 0 open, 1 twin found, 2 missing */
typedef struct { u8 kind, pos; u32 count, flip, seq; u64 vs, ps, chunk; int cas; } NcPool;
static volatile u64 g_nc_match[NC_NF], g_nc_mis[NC_NF], g_nc_unk[NC_NF], g_nc_dcbs, g_nc_unmatched, g_nc_empty, g_nc_cmp, g_nc_pm4_draws, g_nc_pm4_extra, g_nc_ngf_extra, g_nc_ib, g_nc_overflow, g_nc_badmem;
static volatile u64 g_nc_kp[3][3];   /* VALUE draw kind pairs: [NGF kind][PM4 kind], kinds 0 drawIndexOffset, 1 drawIndex, 2 drawIndexAuto */
static const char *const g_nc_fname[NC_NF] = {"draw kind", "index count", "VS code", "PS code"};
static const char *const g_nc_kname[3] = {"drawIndexOffset", "drawIndex", "drawIndexAuto"};
static const char *const g_nc_pname[4] = {"HEAD", "TAIL", "MID", "WHOLE"};
/* C0 state (all under g_nc_lk2) */
static PmD g_nc_pm[NC_MAXD]; static int g_nc_pa[NC_MAXD], g_nc_pb[NC_MAXD]; static u16 g_nc_dp[(NC_DPMAX + 1) * (NC_DPMAX + 1)];
static NcCase g_nc_cs[NC_CASES]; static u32 g_nc_ncv, g_nc_nco; static NcPool g_nc_pool[2][NC_POOL]; static u32 g_nc_npool[2]; static volatile u32 g_nc_lk2; static u64 g_nc_seq;
static u64 g_nc_c0_perfect, g_nc_c0_bad, g_nc_c0_toobig, g_nc_pm4_cap;
static u64 g_nc_shiftbuf[4], g_nc_shift_held, g_nc_shift_draws[2];   /* shift -2 -1 +1 +2 */
static u64 g_nc_orph[2][4], g_nc_orph_ngf_flag[3], g_nc_res[4][4], g_nc_res_delta[3], g_nc_missing[2], g_nc_pool_full;
static u64 g_nc_vcount[4], g_nc_vvs[4], g_nc_vps[4], g_nc_vvs_upd, g_nc_vps_upd, g_nc_vpairs;

static u64 ngf_parity_matches(void) { u64 t = 0; for (int i = 0; i < NC_NF; i++) t += g_nc_match[i]; return t; }
static u64 ngf_parity_mismatches(void) { u64 t = 0; for (int i = 0; i < NC_NF; i++) t += g_nc_mis[i]; return t; }

static int nc_eq(const NgfDraw *a, const PmD *b) { return a->kind == b->kind && a->count == b->count && (!b->vs || a->vs == b->vs) && (!b->ps || a->ps == b->ps); }
static void nc_ctx_a(NcCtx *o, const NgfDraw *A, u32 na, long c) { for (int t = -2; t <= 2; t++) { long i = c + t; NcCtx *x = &o[t + 2]; x->ok = i >= 0 && i < (long)na;
    if (x->ok) { x->kind = A[i].kind; x->count = A[i].count; x->flags = A[i].flags; x->vs = A[i].vs; x->ps = A[i].ps; } } }
static void nc_ctx_b(NcCtx *o, const PmD *B, u32 nb, long c) { for (int t = -2; t <= 2; t++) { long i = c + t; NcCtx *x = &o[t + 2]; x->ok = i >= 0 && i < (long)nb;
    if (x->ok) { x->kind = B[i].kind; x->count = B[i].count; x->flags = 0; x->vs = B[i].vs; x->ps = B[i].ps; } } }

/* ---- alignment: equal prefix / suffix trimmed, longest common subsequence on the rest (draw signature: kind, count, VS, PS; unknown PM4 shader = wildcard) ---- */
static void nc_align(const NgfDraw *A, u32 na, const PmD *B, u32 nb) {
    for (u32 i = 0; i < na; i++) g_nc_pa[i] = -1;
    for (u32 j = 0; j < nb; j++) g_nc_pb[j] = -1;
    u32 p = 0, s = 0;
    while (p < na && p < nb && nc_eq(&A[p], &B[p])) { g_nc_pa[p] = (int)p; g_nc_pb[p] = (int)p; p++; }
    while (s < na - p && s < nb - p && nc_eq(&A[na - 1 - s], &B[nb - 1 - s])) { g_nc_pa[na - 1 - s] = (int)(nb - 1 - s); g_nc_pb[nb - 1 - s] = (int)(na - 1 - s); s++; }
    u32 ma = na - p - s, mb = nb - p - s;
    if (!ma || !mb) return;
    if (ma > NC_DPMAX || mb > NC_DPMAX) { g_nc_c0_toobig++; return; }
    u32 W = mb + 1;
    for (u32 j = 0; j <= mb; j++) g_nc_dp[j] = 0;
    for (u32 i = 1; i <= ma; i++) {
        g_nc_dp[i * W] = 0;
        for (u32 j = 1; j <= mb; j++) {
            if (nc_eq(&A[p + i - 1], &B[p + j - 1])) g_nc_dp[i * W + j] = (u16)(g_nc_dp[(i - 1) * W + j - 1] + 1);
            else { u16 u = g_nc_dp[(i - 1) * W + j], l = g_nc_dp[i * W + j - 1]; g_nc_dp[i * W + j] = u > l ? u : l; }
        }
    }
    u32 i = ma, j = mb;
    while (i > 0 && j > 0) {
        if (nc_eq(&A[p + i - 1], &B[p + j - 1]) && g_nc_dp[i * W + j] == g_nc_dp[(i - 1) * W + j - 1] + 1) { g_nc_pa[p + i - 1] = (int)(p + j - 1); g_nc_pb[p + j - 1] = (int)(p + i - 1); i--; j--; }
        else if (g_nc_dp[(i - 1) * W + j] >= g_nc_dp[i * W + j - 1]) i--; else j--;
    }
}

/* ---- twin search: an NGF-only draw should reappear as a PM4-only draw of a neighbouring buffer (and the other way round) ---- */
static void nc_pool_remove(int side, u32 k) { g_nc_pool[side][k] = g_nc_pool[side][--g_nc_npool[side]]; }
static void nc_orphan(int side, u64 chunk, u32 idx, const NgfDraw *A, u32 na, const PmD *B, u32 nb, int pos, int shift, u32 ref) {
    u8 kind = side ? B[idx].kind : A[idx].kind; u32 count = side ? B[idx].count : A[idx].count; u64 vs = side ? B[idx].vs : A[idx].vs, ps = side ? B[idx].ps : A[idx].ps;
    g_nc_orph[side][pos]++; if (side) g_nc_pm4_extra++; else g_nc_ngf_extra++;
    if (shift) g_nc_shift_draws[side]++;
    if (!side) { u32 f = A[idx].flags; g_nc_orph_ngf_flag[(f & 1) ? ((f & 2) ? 1 : 2) : 0]++; }   /* 0 not held back, 1 held back -> attached NEW, 2 held back -> attached old */
    int cs = -1;
    if (g_nc_nco < NC_OCASES) { cs = (int)(NC_VCASES + g_nc_nco++); NcCase *c = &g_nc_cs[cs]; c->type = 1; c->side = (u8)side; c->pos = (u8)pos; c->status = 0; c->shift = (i8)shift; c->mask = 0; c->sub = 0;
        c->seq = (u32)g_nc_seq; c->idx = idx; c->na = na; c->nb = nb; c->chunk = chunk; c->cb = side ? 0 : A[idx].cb; c->twin_chunk = 0; c->twin_dseq = 0;
        if (side) { nc_ctx_b(c->B, B, nb, (long)idx); nc_ctx_a(c->A, A, na, (long)ref); } else { nc_ctx_a(c->A, A, na, (long)idx); nc_ctx_b(c->B, B, nb, (long)ref); } }
    int o = 1 - side; NcPool *best = 0; u32 bk = 0;
    for (u32 k = 0; k < g_nc_npool[o]; k++) { NcPool *q = &g_nc_pool[o][k];
        if (q->kind != kind || q->count != count) continue;
        if (side ? (vs && q->vs && vs != q->vs) : (q->vs && vs && q->vs != vs)) continue;   /* PM4 shader 0 = unknown = compatible */
        if (side ? (ps && q->ps && ps != q->ps) : (q->ps && ps && q->ps != ps)) continue;
        if (!best || q->seq > best->seq) { best = q; bk = k; } }
    if (best) {
        u64 d = g_nc_seq - best->seq; g_nc_res_delta[d <= 1 ? 0 : d <= 10 ? 1 : 2]++;
        if (side) g_nc_res[best->pos][pos]++; else g_nc_res[pos][best->pos]++;   /* [NGF orphan position][PM4 twin position] */
        if (best->cas >= 0) { NcCase *t = &g_nc_cs[best->cas]; t->status = 1; t->twin_chunk = chunk; t->twin_dseq = (u32)d; }
        if (cs >= 0) { NcCase *c = &g_nc_cs[cs]; c->status = 1; c->twin_chunk = best->chunk; c->twin_dseq = (u32)d; }
        nc_pool_remove(o, bk);
    } else {
        if (g_nc_npool[side] >= NC_POOL) { g_nc_pool_full++; g_nc_missing[side]++; if (cs >= 0) g_nc_cs[cs].status = 2; return; }
        NcPool *q = &g_nc_pool[side][g_nc_npool[side]++]; q->kind = kind; q->pos = (u8)pos; q->count = count; q->vs = vs; q->ps = ps; q->flip = (u32)g_ngf_flips; q->seq = (u32)g_nc_seq; q->chunk = chunk; q->cas = cs;
    }
}
static void nc_pool_age(void) {   /* an orphan whose twin has not appeared for NC_POOL_AGE flips is truly missing */
    feas_lock(&g_nc_lk2);
    for (int s = 0; s < 2; s++) for (u32 k = 0; k < g_nc_npool[s]; ) {
        if (g_ngf_flips > g_nc_pool[s][k].flip + NC_POOL_AGE) { g_nc_missing[s]++; if (g_nc_pool[s][k].cas >= 0) g_nc_cs[g_nc_pool[s][k].cas].status = 2; nc_pool_remove(s, k); } else k++; }
    feas_unlock(&g_nc_lk2);
}

/* ---- aligned draws that still differ: VALUE mismatches, sub-classified ---- */
static void nc_value(u64 chunk, const NgfDraw *A, u32 na, u32 ia, const PmD *B, u32 nb, u32 ib) {
    const NgfDraw *a = &A[ia]; const PmD *b = &B[ib]; u32 mask = 0, sub = 0; g_nc_cmp++; g_nc_vpairs++;
    if (a->kind == b->kind) g_nc_match[NC_KIND]++; else { g_nc_mis[NC_KIND]++; mask |= 1; g_nc_kp[a->kind < 3 ? a->kind : 0][b->kind < 3 ? b->kind : 0]++; }
    if (a->count == b->count) g_nc_match[NC_COUNT]++;
    else { g_nc_mis[NC_COUNT]++; mask |= 2; u32 c;
        if (b->count == a->ibsz) c = 0; else if (a->ibsz >= a->offset && b->count == a->ibsz - a->offset) c = 1;
        else { c = 3; for (u32 t = 0; t < na; t++) if (t != ia && A[t].count == b->count) { c = 2; break; } }
        g_nc_vcount[c]++; sub |= c; }
    if (!b->vs) g_nc_unk[NC_VS]++; else if (a->vs == b->vs) g_nc_match[NC_VS]++;
    else { g_nc_mis[NC_VS]++; mask |= 4; u32 c = (ia > 0 && A[ia - 1].vs == b->vs) ? 0 : (ia + 1 < na && A[ia + 1].vs == b->vs) ? 1 : !a->vs ? 2 : 3; g_nc_vvs[c]++; sub |= c << 2; if (a->flags & 8) g_nc_vvs_upd++; }
    if (!b->ps) g_nc_unk[NC_PS]++; else if (a->ps == b->ps) g_nc_match[NC_PS]++;
    else { g_nc_mis[NC_PS]++; mask |= 8; u32 c = (ia > 0 && A[ia - 1].ps == b->ps) ? 0 : (ia + 1 < na && A[ia + 1].ps == b->ps) ? 1 : !a->ps ? 2 : 3; g_nc_vps[c]++; sub |= c << 4; if (a->flags & 16) g_nc_vps_upd++; }
    if (mask && g_nc_ncv < NC_VCASES) { NcCase *c = &g_nc_cs[g_nc_ncv++]; c->type = 0; c->side = 0; c->pos = 0; c->status = 0; c->shift = 0; c->mask = (u8)mask; c->sub = (u8)sub; c->seq = (u32)g_nc_seq; c->idx = ia; c->na = na; c->nb = nb;
        c->chunk = chunk; c->cb = a->cb; c->twin_chunk = 0; c->twin_dseq = 0; nc_ctx_a(c->A, A, na, (long)ia); nc_ctx_b(c->B, B, nb, (long)ib); }
}

/* classify one buffer: A = NGF draws of its list (may be none), B = its PM4 draws */
static void nc_classify(u64 chunk, const NgfDraw *A, u32 na, const PmD *B, u32 nb) {
    g_nc_seq++;
    nc_align(A, na, B, nb);
    /* pre-pass: gap structure (for the SHIFT label) */
    u32 nm = 0, ra0 = 0, rb0 = 0, ra1 = 0, rb1 = 0, mid = 0, ai = 0, bj = 0; int first = 1;
    for (;;) {
        u32 mi = ai; while (mi < na && g_nc_pa[mi] < 0) mi++;
        u32 mj = mi < na ? (u32)g_nc_pa[mi] : nb, ra = mi - ai, rb = mj - bj;
        if (first) { ra0 = ra; rb0 = rb; } if (mi >= na) { ra1 = ra; rb1 = rb; } else if (!first && (ra || rb)) mid = 1;
        if (mi >= na) break;
        nm++; ai = mi + 1; bj = mj + 1; first = 0;
    }
    int shift = 0, sgn = 0;
    if (na == nb && nm >= 3 && !mid) { u32 k = ra0 | rb0;
        if (k >= 1 && k <= 2 && ((!ra0 && rb0 == k && ra1 == k && !rb1) || (ra0 == k && !rb0 && !ra1 && rb1 == k))) { shift = (int)k; sgn = rb0 ? 1 : -1; } }
    if (na == nb && nm == na) { g_nc_c0_perfect++; } else g_nc_c0_bad++;
    if (shift) { g_nc_shiftbuf[sgn > 0 ? (shift == 1 ? 2 : 3) : (shift == 1 ? 1 : 0)]++;
        int held = 0; for (u32 i = 0; i < na; i++) if (g_nc_pa[i] < 0 && (A[i].flags & 1)) held = 1; if (held) g_nc_shift_held++; }
    ai = 0; bj = 0; first = 1;
    for (;;) {
        u32 mi = ai; while (mi < na && g_nc_pa[mi] < 0) mi++;
        u32 mj = mi < na ? (u32)g_nc_pa[mi] : nb, ra = mi - ai, rb = mj - bj, k = ra < rb ? ra : rb; int last = mi >= na;
        for (u32 t = 0; t < k; t++) nc_value(chunk, A, na, ai + t, B, nb, bj + t);
        int pos = first && last ? 3 : first ? 0 : last ? 1 : 2;
        for (u32 t = k; t < ra; t++) nc_orphan(0, chunk, ai + t, A, na, B, nb, pos, shift ? sgn * shift : 0, bj + k);
        for (u32 t = k; t < rb; t++) nc_orphan(1, chunk, bj + t, A, na, B, nb, pos, shift ? sgn * shift : 0, ai + k);
        if (last) break;
        const NgfDraw *a = &A[mi]; const PmD *b = &B[mj]; g_nc_cmp++;   /* a matched pair: every known field agrees */
        g_nc_match[NC_KIND]++; g_nc_match[NC_COUNT]++;
        if (b->vs) g_nc_match[NC_VS]++; else g_nc_unk[NC_VS]++;
        if (b->ps) g_nc_match[NC_PS]++; else g_nc_unk[NC_PS]++;
        (void)a; ai = mi + 1; bj = mj + 1; first = 0;
    }
}

/* parse one submitted DCB into g_nc_pm (caller holds g_nc_lk2); returns the number of PM4 draws */
static u32 nc_parse(const u32 *p, u64 nbytes) {
    u64 n = nbytes >> 2, i = 0; u32 j = 0, vlo = 0, vhi = 0, plo = 0, phi = 0;
    while (i < n) {
        u32 h = p[i], ty = h >> 30; if (ty == 2) { i++; continue; } if (ty != 3) break;
        u32 op = (h >> 8) & 0xFF; u64 len = ((h >> 16) & 0x3FFF) + 2; if (i + len > n) break;
        if (op == 0x76 && len >= 3) {   /* SET_SH_REG: [reg offset][values...] */
            u32 r = p[i + 1];
            for (u64 q = 2; q < len; q++, r++) { u32 v = p[i + q]; if (r == 0x08) plo = v; else if (r == 0x09) phi = v; else if (r == 0x48) vlo = v; else if (r == 0x49) vhi = v; }
        } else if (op == 0x3F || op == 0x33) g_nc_ib++;   /* indirect buffer: not followed */
        else if (op == 0x27 || op == 0x35 || op == 0x2d) {
            g_nc_pm4_draws++;
            if (j < NC_MAXD) { PmD *d = &g_nc_pm[j];
                d->count = op == 0x27 ? (len > 4 ? p[i + 4] : 0) : op == 0x35 ? (len > 3 ? p[i + 3] : 0) : (len > 1 ? p[i + 1] : 0);
                d->kind = op == 0x35 ? 0 : op == 0x27 ? 1 : 2;
                d->vs = ((u64)vlo | ((u64)(vhi & 0xff) << 32)) << 8; d->ps = ((u64)plo | ((u64)(phi & 0xff) << 32)) << 8; j++; }
            else g_nc_pm4_cap++;
        }
        i += len;
    }
    return j;
}
/* called by ngf_on_submit (ngf_submit.c) for each submitted draw buffer: the PM4 parity check only. Nothing in NGF reads its results. */
static void nc_compare_dcb(void *dcb, u32 dsz, NgfList *L) {
    if (!mem_ok((u64)dcb, dsz)) { g_nc_badmem++; return; }
    feas_lock(&g_nc_lk2);
    u32 nd = nc_parse((const u32 *)dcb, dsz);
    if (!L) { if (nd) g_nc_unmatched++; else g_nc_empty++; }   /* no list: a buffer with draws and no recording is a real gap */
    if (L || nd) nc_classify((u64)dcb, L ? L->d : 0, L ? L->n : 0, g_nc_pm, nd);
    feas_unlock(&g_nc_lk2);
}
static void nc_flip(u64 f) {   /* dev parity metrics every 600 flips + orphan pool ageing */
    static u64 w_flip, w_draws, w_cmp, w_match, w_mis, w_unk;
    if (f % 30 == 0) nc_pool_age();
    if (f % 600 == 0) {
        u64 calls = 0; for (int k = 0; k < NGF_NENT; k++) calls += g_ngf_calls[k];
        u64 unk = g_nc_unk[NC_VS] + g_nc_unk[NC_PS], m = ngf_parity_matches(), x = ngf_parity_mismatches(), wl = f - w_flip ? f - w_flip : 1;
        if (!w_flip) say("NGF metrics header,flip,calls,draws,matches,mismatches,draws_per_frame,compared_per_frame,matches_per_frame,mismatches_per_frame,unknown_per_frame,unmatched_submits,aged_draws\n");
        say("NGF metrics,"); say_dec((i64)f); say(","); say_dec((i64)calls); say(","); say_dec((i64)g_ngf_draws_total); say(","); say_dec((i64)m); say(","); say_dec((i64)x);
        say(","); say_dec((i64)((g_ngf_draws_total - w_draws) / wl)); say(","); say_dec((i64)((g_nc_cmp - w_cmp) / wl)); say(","); say_dec((i64)((m - w_match) / wl)); say(","); say_dec((i64)((x - w_mis) / wl));
        say(","); say_dec((i64)((unk - w_unk) / wl)); say(","); say_dec((i64)g_nc_unmatched); say(","); say_dec((i64)g_ngf_aged_draws); say("\n");
        w_flip = f; w_draws = g_ngf_draws_total; w_cmp = g_nc_cmp; w_match = m; w_mis = x; w_unk = unk;
    }
}

/* ---- C0 report and the mismatch dump (<capture dir>\ngf_mismatch.txt) ---- */
static void *g_nc_fh;
static void nd_s(const char *s) { if (g_nc_fh) plat_write(g_nc_fh, s); }
static void nd_x(u64 v) { char b[20]; fmt_hex(b, v); nd_s(b); }
static void nd_d(i64 v) { char b[24]; fmt_dec(b, v); nd_s(b); }
static void nd_ctx(const char *tag, const NcCtx *c) {
    nd_s("    "); nd_s(tag); nd_s(":");
    for (int t = 0; t < 5; t++) { nd_s(t == 2 ? "  [*" : "  ["); if (!c[t].ok) nd_s("--"); else { nd_s(g_nc_kname[c[t].kind < 3 ? c[t].kind : 0]); nd_s(" n="); nd_d(c[t].count); nd_s(" vs="); nd_x(c[t].vs); nd_s(" ps="); nd_x(c[t].ps);
        if (c[t].flags) { nd_s(" f="); nd_x(c[t].flags); } } nd_s("]"); }
    nd_s("\n");
}
static void nd_case(const NcCase *c, int n) {
    nd_s(c->type ? "ORPHAN #" : "VALUE #"); nd_d(n); nd_s(" buffer-seq "); nd_d(c->seq); nd_s(" chunk "); nd_x(c->chunk); nd_s(" cb "); nd_x(c->cb); nd_s(" idx "); nd_d(c->idx); nd_s(" of NGF "); nd_d(c->na); nd_s(" / PM4 "); nd_d(c->nb);
    if (c->type) { nd_s(c->side ? " PM4-only " : " NGF-only "); nd_s(g_nc_pname[c->pos & 3]); if (c->shift) { nd_s(" SHIFT "); nd_d(c->shift); }
        nd_s(c->status == 1 ? " twin found in chunk " : c->status == 2 ? " twin NOT found (missing)" : " twin pending"); if (c->status == 1) { nd_x(c->twin_chunk); nd_s(" buffer-seq delta "); nd_d(c->twin_dseq); } }
    else { nd_s(" fields:"); if (c->mask & 1) nd_s(" kind"); if (c->mask & 2) nd_s(" count"); if (c->mask & 4) nd_s(" VS"); if (c->mask & 8) nd_s(" PS");
        nd_s(" sub: count="); nd_d(c->sub & 3); nd_s(" VS="); nd_d((c->sub >> 2) & 3); nd_s(" PS="); nd_d((c->sub >> 4) & 3); }
    nd_s("\n"); nd_ctx("NGF", c->A); nd_ctx("PM4", c->B);
}
static void nc_c0_report(void) {
    u64 tot = 0; for (int s = 0; s < 2; s++) for (int p = 0; p < 4; p++) tot += g_nc_orph[s][p];
    say("NGF C0 mismatch classes (alignment: equal head / tail trimmed, longest common subsequence on draw signature kind+count+VS+PS):\n");
    say("    buffers classified: perfect "); say_dec((i64)g_nc_c0_perfect); say(", with differences "); say_dec((i64)g_nc_c0_bad); say(", too large to align "); say_dec((i64)g_nc_c0_toobig); say(", PM4 draws beyond the 8192 cap "); say_dec((i64)g_nc_pm4_cap); say("\n");
    say("    SHIFT (equal length, >= 3 matched, one chunk-edge draw moved to the neighbour): buffers shift -2 "); say_dec((i64)g_nc_shiftbuf[0]); say(", -1 "); say_dec((i64)g_nc_shiftbuf[1]); say(", +1 "); say_dec((i64)g_nc_shiftbuf[2]); say(", +2 "); say_dec((i64)g_nc_shiftbuf[3]);
    say("; draws in them NGF-only "); say_dec((i64)g_nc_shift_draws[0]); say(", PM4-only "); say_dec((i64)g_nc_shift_draws[1]); say("; buffers where an NGF orphan was a held-back draw "); say_dec((i64)g_nc_shift_held); say("\n");
    say("    orphans (unpaired draws) by side and position:");
    for (int s = 0; s < 2; s++) { say(s ? "  PM4-only" : "  NGF-only"); for (int p = 0; p < 4; p++) { say(" "); say(g_nc_pname[p]); say(" "); say_dec((i64)g_nc_orph[s][p]); } }
    say("; NGF-only by recorder flag: not held back "); say_dec((i64)g_nc_orph_ngf_flag[0]); say(", held back -> attached NEW chunk "); say_dec((i64)g_nc_orph_ngf_flag[1]); say(", held back -> attached old chunk "); say_dec((i64)g_nc_orph_ngf_flag[2]); say("\n");
    u64 res = g_nc_res_delta[0] + g_nc_res_delta[1] + g_nc_res_delta[2], pend0 = g_nc_npool[0], pend1 = g_nc_npool[1];
    say("    orphan pairs resolved (the twin turned up as the opposite orphan of a neighbouring buffer = chunk attribution): "); say_dec((i64)res); say(" pairs (buffer-seq delta 1: "); say_dec((i64)g_nc_res_delta[0]); say(", 2-10: "); say_dec((i64)g_nc_res_delta[1]); say(", >10: "); say_dec((i64)g_nc_res_delta[2]);
    say("); truly missing (no twin after "); say_dec(NC_POOL_AGE); say(" flips) NGF-only "); say_dec((i64)g_nc_missing[0]); say(", PM4-only "); say_dec((i64)g_nc_missing[1]); say("; still open at the end NGF-only "); say_dec((i64)pend0); say(", PM4-only "); say_dec((i64)pend1); say(" (of "); say_dec((i64)tot); say(" orphans)\n");
    say("    resolved pairs by [NGF-orphan position -> PM4-twin position]:"); for (int a = 0; a < 4; a++) for (int b = 0; b < 4; b++) if (g_nc_res[a][b]) { say(" ["); say(g_nc_pname[a]); say("->"); say(g_nc_pname[b]); say(" "); say_dec((i64)g_nc_res[a][b]); say("]"); }
    say("\n    VALUE mismatches (aligned draws, "); say_dec((i64)g_nc_vpairs); say(" pairs differ); per field (aligned match incl. matched pairs / VALUE mismatch / unknown):");
    for (int f = 0; f < NC_NF; f++) { say(" ["); say(g_nc_fname[f]); say(" "); say_dec((i64)g_nc_match[f]); say(" / "); say_dec((i64)g_nc_mis[f]); say(" / "); say_dec((i64)g_nc_unk[f]); say("]"); }
    say("\n      kind (NGF -> PM4):"); for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) if (g_nc_kp[a][b]) { say(" ["); say(g_nc_kname[a]); say(" -> "); say(g_nc_kname[b]); say(" "); say_dec((i64)g_nc_kp[a][b]); say("]"); }
    say("\n      index count: PM4 == setIndexBufferSize value "); say_dec((i64)g_nc_vcount[0]); say(", == size - offset "); say_dec((i64)g_nc_vcount[1]); say(", == count of another NGF draw in the buffer "); say_dec((i64)g_nc_vcount[2]); say(", other "); say_dec((i64)g_nc_vcount[3]);
    say("\n      VS: PM4 == NGF value of the previous draw "); say_dec((i64)g_nc_vvs[0]); say(", of the next draw "); say_dec((i64)g_nc_vvs[1]); say(", NGF had none "); say_dec((i64)g_nc_vvs[2]); say(", other "); say_dec((i64)g_nc_vvs[3]); say("; NGF VS set by updateVsShader in "); say_dec((i64)g_nc_vvs_upd);
    say("\n      PS: PM4 == NGF value of the previous draw "); say_dec((i64)g_nc_vps[0]); say(", of the next draw "); say_dec((i64)g_nc_vps[1]); say(", NGF had none "); say_dec((i64)g_nc_vps[2]); say(", other "); say_dec((i64)g_nc_vps[3]); say("; NGF PS set by updatePsShader in "); say_dec((i64)g_nc_vps_upd);
    say("\n");
    /* the dump file (the first 300 VALUE and the first 100 orphan / SHIFT cases) and the first 40 cases in the log */
    char path[600]; Sb s2 = {path, 0, sizeof path}; sb_s(&s2, g_cap_dir); sb_s(&s2, "/ngf_mismatch.txt"); g_nc_fh = plat_open_write(path);
    if (g_nc_fh) { nd_s("NGF C0 mismatch cases (w60 dev). Flags f=: b0 held back, b1 attached to NEW chunk, b2 attached to old chunk, b3 VS set by updateVsShader, b4 PS set by updatePsShader.\nsub codes: count 0 PM4==setIndexBufferSize 1 ==size-offset 2 ==count of another draw 3 other; VS/PS 0 PM4==previous NGF draw 1 ==next 2 NGF unset 3 other. [*..] is the draw itself, 2 neighbours each side.\n\n");
        for (u32 i = 0; i < g_nc_ncv; i++) nd_case(&g_nc_cs[i], (int)i);
        for (u32 i = 0; i < g_nc_nco; i++) nd_case(&g_nc_cs[NC_VCASES + i], (int)i);
        plat_close(g_nc_fh); g_nc_fh = 0; say("    mismatch dump: "); say(path); say(" ("); say_dec((i64)g_nc_ncv); say(" VALUE, "); say_dec((i64)g_nc_nco); say(" orphan cases; copy it from the sandbox, run_scene.bat does not)\n"); }
    else say("    mismatch dump: could not open the file\n");
    say("    first cases (VALUE: chunk idx fields | orphan: chunk side pos status):\n");
    for (u32 i = 0; i < g_nc_ncv && i < 20; i++) { const NcCase *c = &g_nc_cs[i]; say("      V chunk "); say_hex(c->chunk); say(" idx "); say_dec(c->idx); say("/"); say_dec(c->na); say("/"); say_dec(c->nb); say(" fields "); say_hex(c->mask); say(" sub "); say_hex(c->sub); say(" NGF n="); say_dec(c->A[2].count); say(" PM4 n="); say_dec(c->B[2].count); say("\n"); }
    for (u32 i = 0; i < g_nc_nco && i < 20; i++) { const NcCase *c = &g_nc_cs[NC_VCASES + i]; say("      O chunk "); say_hex(c->chunk); say(c->side ? " PM4-only " : " NGF-only "); say(g_nc_pname[c->pos & 3]); say(" idx "); say_dec(c->idx); say("/"); say_dec(c->na); say("/"); say_dec(c->nb);
        say(c->shift ? " SHIFT" : ""); say(c->status == 1 ? " twin found" : c->status == 2 ? " missing" : " open"); say("\n"); }
}

/* ---- C4b (dev only: NGF_PM4_COMPARE + --ngf-desc): NGF's descriptor words vs E6's for the same draw. NGF: the T# / S# words of
   every image / sampler binding of a draw with a ready pipeline (trusted words at record time; CE-backed words replaced by their
   SUBMIT-time words), hashed per element; at the game's submit, per draw and stage, a set hash of the distinct T#s and of the
   distinct S#s (full words / T# without its address) is queued per dcb. E6: when its renderer thread executes that dcb, draw
   ordinals are counted as nc_parse counts them (0x27 / 0x2D / 0x35, not inside indirect buffers) and the translated VS / PS
   texture lists (G2SOut.tex) give the same set hashes; compared when both sides have the same number of draws in the dcb.
   E6 has no per-binding V# list -> buffers are not compared (documented class). Data only; nothing here is used by NGF. */
enum { NC_XE_N = 1 << 16, NC_XB = 32, NC_XQ_N = 1 << 18, NC_XH_N = 1 << 14, NC_XD_MAX = 16384 };
typedef struct { volatile u64 seq; u32 n, bad; u8 kind[NC_XB]; u32 hf[NC_XB], hm[NC_XB]; u64 ma[NC_XB]; u8 org[NC_XB]; u32 tw[16][8]; u64 csrc[16][8]; u8 rpl[16]; } NcXe;   /* rpl: the submit replaced this binding's words (nc_xc_set ran) */   /* csrc: CE payload address of each dword of a submit-replaced binding (0 = none / not CE) */   /* org: UDR_SRC_* of the binding (1 SGPR slot, 2 EUD, 3 table, 4 code), 5 CE (replaced at submit); tw: words of the first 16 bindings */   /* ma: game-memory address the record-time words came from (0 = SGPRs / code / CE-replaced) */   /* kind: bit 0 stage (PS), bit 1 sampler */
typedef struct { u32 set[8]; u32 ok, nt[2], ns[2], zs[2]; u64 xc; u32 eh[2][8]; u8 eo[2][8], ek[2][8], en[2], pad[6]; } NcXd;   /* eh / eo / ek: distinct T# elements (hash, origin, NcXe binding index) */   /* ns: distinct S# per stage; zs (E6): zero S# skipped */   /* set[stage * 4 + 0 T# full, 1 T# masked, 2 S# full, 3 spare]; ok 1 = words, 0 none, 2 incomplete */
typedef struct { u64 dcb, d0; u32 n, flags; } NcXh;
static NcXe *g_nc_xe; static volatile u64 g_nc_xe_head;
static NcXd *g_nc_xq; static NcXh *g_nc_xh; static u64 g_nc_xq_head, g_nc_xh_head, g_nc_xh_tail; static volatile u32 g_nc_xlk;
static NcXd g_nc_e6d[NC_XD_MAX]; static u64 g_nc_e6_dcb; static u32 g_nc_e6_n;
static u64 g_nc_x[24];   /* 0 dcbs E6, 1 no NGF record, 2 records skipped (desync), 3 count differs, 4 count equal, 5 draws compared, 6 all equal,
                            7 NGF none, 8 NGF incomplete, 9 E6 not translated, 10 T# set differs, 11 of which equal without address, 12 S# set differs,
                            13 T# count differs, 14 ring lapped, 15 NGF entries over 32 bindings, 16 records pushed, 17 E6 draws over the per-dcb limit */
typedef struct { u64 dcb; u32 i, st, what, ntn, nte, nsn, nse, zse; } NcXx; static NcXx g_nc_xx[8]; static u32 g_nc_xxn, g_nc_xxt, g_nc_xxs; static u64 g_nc_xs_cnt[3];   /* S# mismatches: NGF more / E6 more / same count */
static u32 nc_xh32(const u32 *w, u32 n) { u32 h = 2166136261u; for (u32 i = 0; i < n; i++) { h ^= w[i]; h *= 16777619u; } return h | 1u; }
static NgfCeTh *ngf_ceth(void);
static void nc_xc_begin(void) {
    if (!g_nc_xe) { NcXe *n = (NcXe *)calloc(NC_XE_N, sizeof(NcXe)); if (n) { NcXe *z = 0; if (!__atomic_compare_exchange_n(&g_nc_xe, &z, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) free(n); } }
    NgfCeTh *th = ngf_ceth(); if (!th || !g_nc_xe) return;
    u64 q = __atomic_fetch_add(&g_nc_xe_head, 1, __ATOMIC_RELAXED); NcXe *e = &g_nc_xe[q & (NC_XE_N - 1)];
    e->n = 0; e->bad = 0; __atomic_store_n(&e->seq, q + 1, __ATOMIC_RELEASE); th->xc = q + 1;
}
static u64 g_nc_xt[8];   /* T# set mismatches (C4b residual): 0 submit-time re-read of the memory words = E6, 1 memory changed record -> submit but still != E6, 2 memory unchanged (or not from memory), 3 of [2] with equal T# count, 4 of [0] with equal count; 5 bindings re-read at submit, 6 changed, 7 unreadable at submit */
static u64 g_nc_xo[8], g_nc_xo_e6[2], g_nc_xce[5], g_nc_xcr[4], g_nc_xsr[5], g_nc_xrp[2], g_nc_xnr[3];   /* xsr: nc_xc_set calls [0 no record id, 1 record entry reused, 2 slot not recorded, 3 short words, 4 replaced]; xrp: CE-origin NGF-only T#s [0 replaced at submit, 1 never replaced = record-time words] */   /* xcr: why a re-read had no address: [0 record entry gone, 1 binding index >= 16, 2 a dword without an address, 3 unreadable now] */   /* CE-backed NGF-only T#s re-read at E6's execution: 0 checked, 1 payload now = an E6-only T# (payload changed after the submit; E6 read the later value), 2 payload now = NGF's submit-time words (unchanged), 3 other, 4 no address / words not kept */   /* same-count T# mismatches: NGF elements missing in E6 by origin [0 unknown, 1 slot, 2 EUD, 3 table, 4 code, 5 CE]; E6 elements missing in NGF [0 count, 1 not-storage] */
static u32 g_nc_e6w[NC_XD_MAX][2][4][8]; static u32 g_nc_e6h[NC_XD_MAX][2][8]; static u8 g_nc_e6n[NC_XD_MAX][2];
typedef struct { u64 dcb; u32 i, st, nn, ne; u8 no[4]; u32 nw[4][8], ew[4][8]; u8 nin[4], ein[4]; } NcXt2; static NcXt2 g_nc_xt2[4]; static u32 g_nc_xt2n;
static u32 nc_xc_add(u32 use, u32 st, const u32 *w, u32 dw, u64 ma, u32 org) {   /* use (nsh_use_of): 0 image, 1 sampler, 2 buffer. 1 + slot, 0 = not recorded (buffers) */
    int img = use == 0, smp = use == 1;
    if (!img && !smp) return 0;
    NgfCeTh *th = ngf_ceth(); if (!th || !th->xc || !g_nc_xe) return 0;
    NcXe *e = &g_nc_xe[(th->xc - 1) & (NC_XE_N - 1)]; if (e->seq != th->xc) return 0;
    if (e->n >= NC_XB) { g_nc_x[15]++; e->bad = 1; return 0; }
    u32 k = e->n++; e->kind[k] = (u8)((st & 1) | (smp ? 2 : 0)); e->ma[k] = img && w && dw >= 8 ? ma : 0; e->org[k] = (u8)org; if (k < 16) { e->rpl[k] = 0; for (u32 i = 0; i < 8; i++) e->csrc[k][i] = 0; }
    if (k < 16) for (u32 i = 0; i < 8; i++) e->tw[k][i] = w && i < dw ? w[i] : 0;
    if (!w || dw < (img ? 8u : 4u)) { e->hf[k] = 0; e->hm[k] = 0; e->bad = 1; return k + 1; }
    u32 m[8]; for (u32 i = 0; i < 8; i++) m[i] = i < dw ? w[i] : 0;
    e->hf[k] = nc_xh32(m, img ? 8 : 4);
    if (img) { m[0] = 0; m[1] &= ~0x3Fu; } e->hm[k] = nc_xh32(m, img ? 8 : 4);
    return k + 1;
}
static u64 nc_xc_take(void) { NgfCeTh *th = ngf_ceth(); if (!th) return 0; u64 x = th->xc; th->xc = 0; return x; }
static void nc_xc_set(u64 xc, u32 slot, const u32 *w, u32 dw, const u64 *src) {
    if (!xc || !g_nc_xe || slot >= NC_XB) { g_nc_xsr[0]++; return; }
    NcXe *e = &g_nc_xe[(xc - 1) & (NC_XE_N - 1)]; if (e->seq != xc) { g_nc_xsr[1]++; return; } if (slot >= e->n) { g_nc_xsr[2]++; return; }
    int img = !(e->kind[slot] & 2); if (dw < (img ? 8u : 4u)) { g_nc_xsr[3]++; return; } g_nc_xsr[4]++; if (slot < 16) e->rpl[slot] = 1;
    u32 m[8]; for (u32 i = 0; i < 8; i++) m[i] = i < dw ? w[i] : 0;
    e->hf[slot] = nc_xh32(m, img ? 8 : 4); if (img) { m[0] = 0; m[1] &= ~0x3Fu; } e->hm[slot] = nc_xh32(m, img ? 8 : 4); e->ma[slot] = 0; e->org[slot] = 5; if (slot < 16) for (u32 i = 0; i < 8; i++) e->csrc[slot][i] = img && i < dw ? src[i] : 0; if (slot < 16) for (u32 i = 0; i < 8; i++) e->tw[slot][i] = m[i] | (img && i < 2 ? (i ? (w[1] & 0x3Fu) : w[0]) : 0);
}
static void nc_xd_add(u32 *set, u32 *cnt, u32 *seen, u32 *ns, u32 h) {   /* distinct elements only */
    for (u32 i = 0; i < *ns; i++) if (seen[i] == h) return;
    if (*ns < 64) seen[(*ns)++] = h; *set += h * 0x9E3779B1u + (h >> 7); if (cnt) (*cnt)++;
}
static void nc_xc_push(u64 dcb, const NgfList *L) {   /* at the game's submit (after the C4a-3 resolution) */
    if (!g_nc_xq) { g_nc_xq = (NcXd *)calloc(NC_XQ_N, sizeof(NcXd)); g_nc_xh = (NcXh *)calloc(NC_XH_N, sizeof(NcXh)); if (!g_nc_xq || !g_nc_xh) return; }
    feas_lock(&g_nc_xlk);
    NcXh *h = &g_nc_xh[g_nc_xh_head & (NC_XH_N - 1)]; h->dcb = dcb; h->d0 = g_nc_xq_head; h->n = L ? L->n : 0; h->flags = L ? 0 : 1;
    if (g_nc_xh_head - g_nc_xh_tail >= NC_XH_N) { g_nc_xh_tail++; g_nc_x[14]++; }
    g_nc_xh_head++; g_nc_x[16]++;
    for (u32 i = 0; L && i < L->n; i++) { NcXd *x = &g_nc_xq[g_nc_xq_head++ & (NC_XQ_N - 1)]; h_memset(x, 0, sizeof *x);
        u64 xc = L->d[i].xc; if (!xc || !g_nc_xe) continue;
        const NcXe *e = &g_nc_xe[(xc - 1) & (NC_XE_N - 1)]; if (e->seq != xc) { x->ok = 2; continue; }
        x->ok = e->bad ? 2 : 1; x->xc = xc;
        for (u32 st = 0; st < 2; st++) { u32 s1[64], s2[64], s3[64], s4[64], n1 = 0, n2 = 0, n3 = 0, n4 = 0;
            for (u32 k = 0; k < e->n; k++) { if ((e->kind[k] & 1) != st) continue;
                if (e->kind[k] & 2) nc_xd_add(&x->set[st * 4 + 2], &x->ns[st], s3, &n3, e->hf[k]);
                else { u32 n1b = n1; nc_xd_add(&x->set[st * 4 + 0], &x->nt[st], s1, &n1, e->hf[k]); nc_xd_add(&x->set[st * 4 + 1], 0, s2, &n2, e->hm[k]);
                    if (n1 > n1b && x->en[st] < 8) { u32 q = x->en[st]++; x->eh[st][q] = e->hf[k]; x->eo[st][q] = e->org[k]; x->ek[st][q] = (u8)k; }
                    u32 hs = e->hf[k];   /* set[3]: the T# set with memory words re-read NOW (the game's submit) */
                    if (e->ma[k]) { g_nc_xt[5]++; if (mem_ok(e->ma[k], 32)) { u32 m[8]; mem_copy(m, (const void *)e->ma[k], 32); hs = nc_xh32(m, 8); if (hs != e->hf[k]) { g_nc_xt[6]++; x->ok |= 4; } } else g_nc_xt[7]++; }
                    nc_xd_add(&x->set[st * 4 + 3], 0, s4, &n4, hs); } } }
    }
    feas_unlock(&g_nc_xlk);
}
static void nc_xc_e6_begin(u64 dcb) { g_nc_e6_dcb = dcb; g_nc_e6_n = 0; g_nc_x[0]++; }
static void nc_xc_e6_drawop(void) { if (!g_nc_e6_dcb) return; if (g_nc_e6_n < NC_XD_MAX) { h_memset(&g_nc_e6d[g_nc_e6_n], 0, sizeof g_nc_e6d[0]); g_nc_e6n[g_nc_e6_n][0] = g_nc_e6n[g_nc_e6_n][1] = 0; } else g_nc_x[17]++; g_nc_e6_n++; }
static void nc_xc_e6_draw(const void *vsp, const void *psp) {
    if (!g_nc_e6_dcb || !g_nc_e6_n || g_nc_e6_n > NC_XD_MAX) return;
    NcXd *x = &g_nc_e6d[g_nc_e6_n - 1]; h_memset(x, 0, sizeof *x); x->ok = 1; g_nc_e6n[g_nc_e6_n - 1][0] = g_nc_e6n[g_nc_e6_n - 1][1] = 0;
    for (u32 st = 0; st < 2; st++) { const G2SOut *o = (const G2SOut *)(st ? psp : vsp); u32 s1[64], s2[64], s3[64], n1 = 0, n2 = 0, n3 = 0;
        for (int t = 0; t < o->ntex && t < G2S_MAX_TEX; t++) { const G2STex *tx = &o->tex[t]; u32 m[8];
            { u32 n1b = n1; u32 hh = nc_xh32(tx->tsharp, 8); nc_xd_add(&x->set[st * 4 + 0], &x->nt[st], s1, &n1, hh); u32 di = g_nc_e6_n - 1;
              if (n1 > n1b && g_nc_e6n[di][st] < 8) { u32 q = g_nc_e6n[di][st]++; g_nc_e6h[di][st][q] = hh; if (q < 4) for (u32 i = 0; i < 8; i++) g_nc_e6w[di][st][q][i] = tx->tsharp[i]; } }
            for (u32 i = 0; i < 8; i++) m[i] = tx->tsharp[i]; m[0] = 0; m[1] &= ~0x3Fu; nc_xd_add(&x->set[st * 4 + 1], 0, s2, &n2, nc_xh32(m, 8));
            if (!tx->storage) { if (tx->ssharp[0] | tx->ssharp[1] | tx->ssharp[2] | tx->ssharp[3]) nc_xd_add(&x->set[st * 4 + 2], &x->ns[st], s3, &n3, nc_xh32(tx->ssharp, 4)); else x->zs[st]++; } } }
}
static void nc_xc_e6_end(void) {
    u64 dcb = g_nc_e6_dcb; u32 n = g_nc_e6_n; g_nc_e6_dcb = 0; if (!dcb || !g_nc_xq) return;
    feas_lock(&g_nc_xlk);
    u64 t = g_nc_xh_tail; while (t < g_nc_xh_head && g_nc_xh[t & (NC_XH_N - 1)].dcb != dcb) t++;
    if (t >= g_nc_xh_head) { g_nc_x[1]++; feas_unlock(&g_nc_xlk); return; }
    g_nc_x[2] += t - g_nc_xh_tail; NcXh h = g_nc_xh[t & (NC_XH_N - 1)]; g_nc_xh_tail = t + 1;
    if (h.n != n || n > NC_XD_MAX) { g_nc_x[3]++; feas_unlock(&g_nc_xlk); return; }
    if (g_nc_xq_head - h.d0 > NC_XQ_N) { g_nc_x[14]++; feas_unlock(&g_nc_xlk); return; }
    g_nc_x[4]++;
    for (u32 i = 0; i < n; i++) { const NcXd *a = &g_nc_xq[(h.d0 + i) & (NC_XQ_N - 1)], *b = &g_nc_e6d[i];
        if (a->ok == 0) { g_nc_x[7]++; continue; } if ((a->ok & 3) == 2) { g_nc_x[8]++; continue; } if (!b->ok) { g_nc_x[9]++; continue; }
        g_nc_x[5]++; int all = 1;
        for (u32 st = 0; st < 2; st++) { u32 what = 0;
            if (a->set[st * 4] != b->set[st * 4]) { g_nc_x[10]++; all = 0; what |= 1; if (a->set[st * 4 + 1] == b->set[st * 4 + 1]) g_nc_x[11]++; if (a->nt[st] != b->nt[st]) g_nc_x[13]++;
                int sc = a->nt[st] == b->nt[st];
                if (sc) { NcXt2 *ex = g_nc_xt2n < 4 ? &g_nc_xt2[g_nc_xt2n] : 0; u32 nn = 0, ne = 0;
                    const NcXe *xe = (a->xc && g_nc_xe) ? &g_nc_xe[(a->xc - 1) & (NC_XE_N - 1)] : 0; if (xe && xe->seq != a->xc) xe = 0;
                    for (u32 q = 0; q < a->en[st]; q++) { int f = 0; for (u32 r2 = 0; r2 < g_nc_e6n[i][st]; r2++) if (g_nc_e6h[i][st][r2] == a->eh[st][q]) f = 1;
                        if (!f && a->eo[st][q] == 5) { g_nc_xce[0]++; u32 kk = a->ek[st][q]; const u64 *src = xe && kk < 16 ? xe->csrc[kk] : 0; int okr = src != 0; u32 m2[8]; if (!xe) g_nc_xcr[0]++; else if (kk >= 16) g_nc_xcr[1]++; else g_nc_xrp[xe->rpl[kk] ? 0 : 1]++;
                            for (u32 t3 = 0; okr && t3 < 8; t3++) { if (!src[t3]) { okr = 0; g_nc_xcr[2]++; } else if (!mem_ok(src[t3], 4)) { okr = 0; g_nc_xcr[3]++; } else m2[t3] = *(const u32 *)src[t3]; }
                            if (!okr) g_nc_xce[4]++;
                            else { u32 hn = nc_xh32(m2, 8); int ine6 = 0; for (u32 r3 = 0; r3 < g_nc_e6n[i][st]; r3++) if (g_nc_e6h[i][st][r3] == hn) ine6 = 1;
                                g_nc_xce[ine6 ? 1 : hn == a->eh[st][q] ? 2 : 3]++; } }
                        if (!f) { g_nc_xo[a->eo[st][q] < 6 ? a->eo[st][q] : 0]++;
                            if (ex && nn < 4) { ex->no[nn] = a->eo[st][q]; ex->nin[nn] = xe && a->ek[st][q] < 16; for (u32 t2 = 0; t2 < 8; t2++) ex->nw[nn][t2] = ex->nin[nn] ? xe->tw[a->ek[st][q]][t2] : 0; nn++; } } }
                    for (u32 r2 = 0; r2 < g_nc_e6n[i][st]; r2++) { int f = 0; for (u32 q = 0; q < a->en[st]; q++) if (g_nc_e6h[i][st][r2] == a->eh[st][q]) f = 1;
                        if (!f) { g_nc_xo_e6[0]++; if (ex && ne < 4) { ex->ein[ne] = r2 < 4; for (u32 t2 = 0; t2 < 8; t2++) ex->ew[ne][t2] = r2 < 4 ? g_nc_e6w[i][st][r2][t2] : 0; ne++; } } }
                    if (ex) { ex->dcb = dcb; ex->i = i; ex->st = st; ex->nn = nn; ex->ne = ne; g_nc_xt2n++; } }
                if (a->set[st * 4 + 3] == b->set[st * 4]) { g_nc_xt[0]++; if (sc) g_nc_xt[4]++; } else if (a->set[st * 4 + 3] != a->set[st * 4]) g_nc_xt[1]++; else { g_nc_xt[2]++; if (sc) g_nc_xt[3]++; } }
            if (a->set[st * 4 + 2] != b->set[st * 4 + 2]) { g_nc_x[12]++; all = 0; what |= 2; g_nc_xs_cnt[a->ns[st] > b->ns[st] ? 0 : a->ns[st] < b->ns[st] ? 1 : 2]++; }
            if (what && g_nc_xxn < 8 && ((what & 1) ? g_nc_xxt < 4 : g_nc_xxs < 4)) { if (what & 1) g_nc_xxt++; else g_nc_xxs++;
                NcXx *e = &g_nc_xx[g_nc_xxn++]; e->dcb = dcb; e->i = i; e->st = st; e->what = what; e->ntn = a->nt[st]; e->nte = b->nt[st]; e->nsn = a->ns[st]; e->nse = b->ns[st]; e->zse = b->zs[st]; } }
        if (all) g_nc_x[6]++; }
    feas_unlock(&g_nc_xlk);
}
static void nc_xc_report(void) {
    if (!g_nc_x[0] && !g_nc_x[16]) return;
    say("    C4b NGF vs E6 descriptor words (dev; T# / S# per draw and stage; E6 has no per-binding V# list, buffers not compared):\n");
    say("      dcbs: NGF records pushed "); say_dec((i64)g_nc_x[16]); say(", E6 executed "); say_dec((i64)g_nc_x[0]); say(", without an NGF record "); say_dec((i64)g_nc_x[1]); say(", NGF records skipped (out of order) "); say_dec((i64)g_nc_x[2]);
    say(", draw count differs "); say_dec((i64)g_nc_x[3]); say(", equal "); say_dec((i64)g_nc_x[4]); say("; ring lapped "); say_dec((i64)g_nc_x[14]); say(", E6 draws over the per-dcb limit "); say_dec((i64)g_nc_x[17]); say("\n");
    say("      draws: compared "); say_dec((i64)g_nc_x[5]); say(", ALL EQUAL "); say_dec((i64)g_nc_x[6]); say("; not compared: NGF no words (pipeline not ready) "); say_dec((i64)g_nc_x[7]); say(", NGF incomplete (unresolved / > 32 bindings "); say_dec((i64)g_nc_x[15]); say(") "); say_dec((i64)g_nc_x[8]);
    say(", E6 not translated "); say_dec((i64)g_nc_x[9]); say("; stage mismatches: T# set "); say_dec((i64)g_nc_x[10]); say(" (equal without the address "); say_dec((i64)g_nc_x[11]); say(", T# count differs "); say_dec((i64)g_nc_x[13]); say("), S# set "); say_dec((i64)g_nc_x[12]); say("\n");
    for (u32 i = 0; i < g_nc_xxn; i++) { const NcXx *e = &g_nc_xx[i]; say("        mismatch example: dcb "); say_hex(e->dcb); say(" draw "); say_dec(e->i); say(e->st ? " PS" : " VS"); say(e->what & 1 ? " T#" : ""); say(e->what & 2 ? " S#" : ""); say(" (T# count NGF "); say_dec(e->ntn); say(", E6 "); say_dec(e->nte); say("; S# count NGF "); say_dec(e->nsn); say(", E6 "); say_dec(e->nse); say(", E6 zero S# skipped "); say_dec(e->zse); say(")\n"); }
    say("      T# set mismatches vs game memory re-read at the submit (table bindings read from memory at record time): submit-time words = E6 "); say_dec((i64)g_nc_xt[0]); say(" (same T# count "); say_dec((i64)g_nc_xt[4]);
    say("), memory changed but still != E6 "); say_dec((i64)g_nc_xt[1]); say(", memory unchanged / not from memory "); say_dec((i64)g_nc_xt[2]); say(" (same T# count "); say_dec((i64)g_nc_xt[3]);
    say("); memory bindings re-read "); say_dec((i64)g_nc_xt[5]); say(", changed since record "); say_dec((i64)g_nc_xt[6]); say(", unreadable at submit "); say_dec((i64)g_nc_xt[7]); say("\n");
    { static const char *const on[6] = {"unknown", "SGPR slot", "extended user data", "memory table", "program code", "CE (submit-time)"};
      say("      same-count T# mismatches, NGF T#s not in E6's list by NGF origin:"); for (int k = 0; k < 6; k++) { say(" "); say(on[k]); say(" "); say_dec((i64)g_nc_xo[k]); } say("; E6 T#s not in NGF's list "); say_dec((i64)g_nc_xo_e6[0]); say("\n");
      say("      CE-backed NGF-only T#s, payload re-read when E6 executes the dcb: checked "); say_dec((i64)g_nc_xce[0]); say(", payload now = E6's T# (changed after the submit) "); say_dec((i64)g_nc_xce[1]);
      say(", payload now = NGF's submit-time T# "); say_dec((i64)g_nc_xce[2]); say(", other "); say_dec((i64)g_nc_xce[3]); say(", no address / unreadable "); say_dec((i64)g_nc_xce[4]); say(" (record entry gone "); say_dec((i64)g_nc_xcr[0]); say(", binding index >= 16 "); say_dec((i64)g_nc_xcr[1]); say(", dword without an address "); say_dec((i64)g_nc_xcr[2]); say(", unreadable now "); say_dec((i64)g_nc_xcr[3]); say("); of those, replaced by the submit "); say_dec((i64)g_nc_xrp[0]); say(", NEVER replaced (record-time words) "); say_dec((i64)g_nc_xrp[1]);
      say("\n      submit word replacement (nc_xc_set): replaced "); say_dec((i64)g_nc_xsr[4]); say(", no record id "); say_dec((i64)g_nc_xsr[0]); say(", record entry reused "); say_dec((i64)g_nc_xsr[1]); say(", slot not recorded "); say_dec((i64)g_nc_xsr[2]); say(", short words "); say_dec((i64)g_nc_xsr[3]); say("; CE-backed image bindings at record: linked "); say_dec((i64)g_nc_xnr[0]); say(", no compare slot "); say_dec((i64)g_nc_xnr[1]); say(", NO CE REF (never re-read at submit) "); say_dec((i64)g_nc_xnr[2]); say("\n");
      for (u32 q = 0; q < g_nc_xt2n; q++) { const NcXt2 *e = &g_nc_xt2[q]; say("        T# example: dcb "); say_hex(e->dcb); say(" draw "); say_dec(e->i); say(e->st ? " PS" : " VS");
          for (u32 k = 0; k < e->nn; k++) { say("\n          NGF only ("); say(on[e->no[k] < 6 ? e->no[k] : 0]); say("):"); if (!e->nin[k]) say(" (words not kept)"); else for (int t = 0; t < 8; t++) { say(" "); say_hex(e->nw[k][t]); } }
          for (u32 k = 0; k < e->ne; k++) { say("\n          E6 only:"); if (!e->ein[k]) say(" (words not kept)"); else for (int t = 0; t < 8; t++) { say(" "); say_hex(e->ew[k][t]); } }
          say("\n"); } }
    say("      S# mismatches by count: NGF more "); say_dec((i64)g_nc_xs_cnt[0]); say(", E6 more "); say_dec((i64)g_nc_xs_cnt[1]); say(", same count "); say_dec((i64)g_nc_xs_cnt[2]); say("\n");
}
static void nc_report(void) {   /* dev PM4 parity report */
    nc_xc_report();
    say("    PM4 draws seen "); say_dec((i64)g_nc_pm4_draws); say(", compared draw by draw "); say_dec((i64)g_nc_cmp); say(", PM4 draws without an NGF record "); say_dec((i64)g_nc_pm4_extra);
    say(", NGF records without a PM4 draw "); say_dec((i64)g_nc_ngf_extra); say(", indirect buffers not followed "); say_dec((i64)g_nc_ib); say("\n");
    say("    per-field parity (match / mismatch):");
    for (int f = 0; f < NC_NF; f++) { say(" ["); say(g_nc_fname[f]); say(" "); say_dec((i64)g_nc_match[f]); say(" / "); say_dec((i64)g_nc_mis[f]); if (g_nc_unk[f]) { say(", unknown (carried) "); say_dec((i64)g_nc_unk[f]); } say("]"); }
    say("\n    draw kind pairs (NGF -> PM4: count):"); for (int a2 = 0; a2 < 3; a2++) for (int b2 = 0; b2 < 3; b2++) if (g_nc_kp[a2][b2]) { say(" ["); say(g_nc_kname[a2]); say(" -> "); say(g_nc_kname[b2]); say(" "); say_dec((i64)g_nc_kp[a2][b2]); say("]"); }
    say("\n");
    nc_c0_report();
}
#endif   /* NGF_PM4_COMPARE */
