/* ngf_geo.c - w47 G1 geometry / buffer-data diagnostics (development, default OFF; class C, measurement only: nothing executed,
   copied, ordered or written back changes; no wait added). Included by ngf_c5.c right after ngf_rtdump.c.
   Why (user 8 Dec, SESSION_START_v060 10.30 / 10.31; tracker T21, T19 / T20): frames covered by stretched planes or shards and
   characters that turn wrong while a scene finishes loading = wrong vertex positions. The draw table (ngf_rtdump_F.tsv) and the
   constant table (ngf_cbdump_F.tsv) do not show the index data, the full viewport / scissor, the raster state of the pipeline or
   where the bound bytes came from, and nothing checks whether a buffer copy still equals the game's bytes when the draw is submitted.
   1. --ngf-geodump: Logs\captures\ngf_geodump_F.tsv for every frame F of the --ngf-rtdump list (the same records in the same order:
      column 'rec' = the rtdump row). Per record: kind, pipeline, topology / cull / front face / depth clamp / primitive restart /
      depth test, write, compare / depth bias of the pipeline; index count, instances, index size, index source address and bytes,
      ring offset, a hash of the index bytes in game memory NOW (at the execution of F) and the smallest / largest index in them;
      viewport (x, y, w, h, depth range, signs kept), scissor, dynamic state; then every BUFFER binding as
      binding:type:address:bytes:offset+range:place - address / bytes = the game range a RAM copy was made from (span = the range is
      served from GPU-written memory at submission, address = the candidate range), place = Z zero region, K kept region (spans,
      written copies), B bulk block, C circular copy. A range bound at the 16 MB / 64 KB cap shows as range 16777216 / 65536.
   2. --ngf-bufchk: two run-wide checks of the RAM copies (hashes only):
      (a) SAME-FLIP REUSE (inventory R18): c5_copy_i reuses a copy made earlier in the flip for the same (address, bytes) without
          looking at the bytes. With the option every copy keeps a hash of its bytes, and at a reuse the game's bytes are hashed again:
          a difference = the draw gets bytes the game has replaced since (counted; first cases named).
      (b) RECORD -> SUBMISSION: when a frame's records are submitted, each read-only buffer binding and index range that still uses
          its record-time RAM copy is hashed again in game memory: a difference = the game wrote the range after the draw call was
          recorded and before the frame went out (counted; first cases named with flip, pipeline, binding).
      Side effect, said: with the option, c5_copy_i hashes every range (not only bulk sizes) and --ngf-c5-lazyhash's shortcut is not
      taken; the copies, their offsets and their order are the same.
   LIMITS: a hash is taken a moment before / after the copy it describes, so a write racing with the copy itself can be missed or seen
   twice; (b) sees only ranges whose copy is still the one in the reuse table (others are counted as 'not comparable'). Native code;
   no E6 symbol. */
static void geo_f(Sb *b, float v) {   /* sign, integer part, 4 decimals (no float formatter in the runtime) */
    if (v != v) { sb_s(b, "nan"); return; }
    if (v < 0) { sb_s(b, "-"); v = -v; }
    if (v > 4.0e9f) { sb_s(b, "big"); return; }
    u64 q = (u64)((double)v * 10000.0 + 0.5); c5_dec(b, (i64)(q / 10000)); sb_s(b, ".");
    char t[5]; u32 r = (u32)(q % 10000); for (int i = 3; i >= 0; i--) { t[i] = (char)('0' + r % 10); r /= 10; } t[4] = 0; sb_s(b, t);
}
static u32 g_geo_done[RTD_MAX];
static void w47_geo_frame(u32 n) {
    if (!g_w47_geodump || !g_ngf_rtdump) return;
    u32 j = 0; while (j < g_ngf_rtdump && (g_rtd_fl[j] != (u32)g_c5_fl || g_geo_done[j])) j++;
    if (j >= g_ngf_rtdump) return;
    g_geo_done[j] = 1;
    char p[300]; Sb sb = {p, 0, sizeof p}; char t[24]; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_geodump_"); fmt_dec(t, g_rtd_fl[j]); sb_s(&sb, t); sb_s(&sb, ".tsv"); p[sb.n] = 0;
    void *f = plat_open_write(p); if (!f) { say("  w47 GEODUMP (--ngf-geodump, dev): cannot create "); say(p); say("\n"); return; }
    plat_write(f, "rec\tkind\tpipe\ttopology\tcull\tfront_ccw\tdepth_clamp\tprim_restart\tdepth_test\tdepth_write\tdepth_compare\tdepth_bias\tcount\tinstances\tidx_bytes_each\tidx_addr\tidx_bytes\tidx_off\tidx_hash\tidx_min\tidx_max"
                  "\tvp_x\tvp_y\tvp_w\tvp_h\tvp_zmin\tvp_zmax\tsc_x\tsc_y\tsc_w\tsc_h\tdyn_set\tst_ref\tdropped\tnbuf\tbuffers\n");
    static char L[8000]; u32 rows = 0; const u64 bulk_end = (u64)C5_PERMR + (g_ngf_c5_bulk ? (u64)C5_BULK : 0);
    for (u32 k = 0; k < n && k < g_c5_nord; k++) {
        const NgfX *X = &g_c5_x[g_c5_ord[k] - 1]; Sb b = {L, 0, sizeof L - 2};
        const NshPipe *np = X->kind != 3 && X->kind != 4 && X->kind != 5 && !X->irp && X->pipe < NSH_PIPE_N ? &g_nsh_pipe[X->pipe] : 0;
        const UdrPipelineCreate *pc = np ? (np->xpc ? np->xpc : np->pc) : 0;
        c5_dec(&b, k + 1); sb_s(&b, "\t"); c5_dec(&b, X->kind); sb_s(&b, "\t"); c5_dec(&b, X->pipe == ~0u ? -1 : (i64)X->pipe);
        if (pc) { const u32 v[8] = {pc->topology, pc->cull, pc->front_ccw, pc->depth_clamp, pc->primitive_restart, pc->depth_test, pc->depth_write, pc->depth_compare};
            for (u32 i = 0; i < 8; i++) { sb_s(&b, "\t"); c5_dec(&b, v[i]); }
            sb_s(&b, "\t"); c5_dec(&b, pc->depth_bias); if (pc->depth_bias & 1) { sb_s(&b, ":"); geo_f(&b, pc->bias_constant); sb_s(&b, ":"); geo_f(&b, pc->bias_slope); } }
        else for (u32 i = 0; i < 9; i++) sb_s(&b, "\t-");
        sb_s(&b, "\t"); c5_dec(&b, X->count); sb_s(&b, "\t"); c5_dec(&b, X->ninst);
        if (X->kind <= 2 && X->ibase && X->ibytes) { const u32 isz = X->idx32 ? 4u : 2u; u64 ni = X->ibytes / isz; if (ni > X->count) ni = X->count;
            sb_s(&b, "\t"); c5_dec(&b, isz); sb_s(&b, "\t"); c5_hex(&b, X->ibase); sb_s(&b, "\t"); c5_dec(&b, X->ibytes); sb_s(&b, "\t"); c5_dec(&b, (i64)X->ioff);
            if (nsh_rd_ok(X->ibase, X->ibytes)) { u32 lo = ~0u, hi = 0;
                for (u64 i = 0; i < ni; i++) { u32 v = X->idx32 ? ((const u32 *)X->ibase)[i] : ((const u16 *)X->ibase)[i]; if (v < lo) lo = v; if (v > hi) hi = v; }
                sb_s(&b, "\t"); c5_hex(&b, c5_hash((const u8 *)X->ibase, X->ibytes)); sb_s(&b, "\t"); c5_dec(&b, ni ? lo : 0); sb_s(&b, "\t"); c5_dec(&b, hi); }
            else sb_s(&b, "\tunreadable\t-\t-"); }
        else sb_s(&b, "\t-\t-\t-\t-\t-\t-\t-");
        sb_s(&b, "\t"); geo_f(&b, X->vp.x); sb_s(&b, "\t"); geo_f(&b, X->vp.y); sb_s(&b, "\t"); geo_f(&b, X->vp.w); sb_s(&b, "\t"); geo_f(&b, X->vp.h); sb_s(&b, "\t"); geo_f(&b, X->vp.min_depth); sb_s(&b, "\t"); geo_f(&b, X->vp.max_depth);
        sb_s(&b, "\t"); c5_dec(&b, X->sc.x); sb_s(&b, "\t"); c5_dec(&b, X->sc.y); sb_s(&b, "\t"); c5_dec(&b, X->sc.w); sb_s(&b, "\t"); c5_dec(&b, X->sc.h);
        sb_s(&b, "\t"); c5_dec(&b, X->dyn.set); sb_s(&b, "\t"); c5_dec(&b, X->dyn.st_ref); sb_s(&b, "\t"); c5_dec(&b, X->nmd);
        u32 nbuf = 0; for (u32 q = 0; q < X->nb; q++) if (nsh_use_of(g_c5_b[X->b0 + q].type) == 2) nbuf++;
        sb_s(&b, "\t"); c5_dec(&b, nbuf); sb_s(&b, "\t"); if (!nbuf) sb_s(&b, "-");
        for (u32 q = 0, o = 0; q < X->nb && b.n + 160 < b.cap; q++) { u32 i = X->b0 + q; const UdrBinding *u = &g_c5_b[i]; if (nsh_use_of(u->type) != 2) continue;
            if (o++) sb_s(&b, ";");
            u64 a = g_c5_bsrc[i], nby = g_c5_bsrn[i]; int span = 0; if (!a && g_nm_ba && g_nm_ba[i]) { a = g_nm_ba[i]; nby = g_nm_bl[i] & 0x7FFFFFFFu; span = (g_nm_bl[i] >> 31) ? 2 : 1; }
            c5_dec(&b, u->binding); sb_s(&b, ":"); c5_dec(&b, u->type); sb_s(&b, ":"); if (span) sb_s(&b, span == 2 ? "written " : "span "); c5_hex(&b, a); sb_s(&b, ":"); c5_dec(&b, (i64)nby);
            sb_s(&b, ":"); c5_dec(&b, (i64)u->offset); sb_s(&b, "+"); c5_dec(&b, (i64)u->range);
            sb_s(&b, u->id != g_c5_ring ? ":other" : !u->offset ? ":Z" : u->offset < (u64)C5_PERMR ? ":K" : u->offset < bulk_end ? ":B" : ":C"); }
        sb_s(&b, "\n"); L[b.n] = 0; plat_write(f, L); rows++;
    }
    plat_close(f);
    say("  w47 GEODUMP (--ngf-geodump, dev): NGF frame "); say_dec((i64)g_c5_fl); say(": "); say(p); say(", records "); say_dec((i64)rows); say("\n");
}
/* --ngf-bufchk (b): the records [k0, k1) of g_c5_ord are about to be submitted (submit thread, no lock held) */
typedef struct { u64 base, bytes, off; u8 res; } GeoMemo;
static int w47_bc_slot(u64 base, u64 bytes, u64 off, u64 *hv) {   /* under c5_lock: the reuse-table entry of this copy and its hash */
    u32 h = (u32)(((base ^ bytes * 0x9E3779B97F4A7C15ull) * 0xC2B2AE3D27D4EB4Full) >> 48) & (C5_DD_N - 1);
    for (u32 n = 0; n < 64; n++, h = (h + 1) & (C5_DD_N - 1)) { const C5Dd *e = &g_c5_dd[h];
        if (e->bytes == bytes && e->base == base) { if (e->off == off && e->hash) { *hv = e->hash; return 1; } return 0; }
        if (!e->bytes) break; }
    return 0;
}
static void w47_bc_one(const NgfX *X, GeoMemo *mm, u32 kind, u32 bind, u64 base, u64 bytes, u64 off) {
    if (!base || !bytes) return;
    GeoMemo *m = &mm[(u32)((base ^ off * 0x9E3779B97F4A7C15ull) >> 20 ^ base >> 4) & 255];
    u64 h0 = 0, h1 = 0; u8 res;
    if (m->base == base && m->bytes == bytes && m->off == off && m->res) res = m->res;   /* the same copy bound by an earlier record of this submission */
    else { c5_lock(); int ok = w47_bc_slot(base, bytes, off, &h0); c5_unlock();
        if (!ok) res = 1; else if (!nsh_rd_ok(base, bytes)) res = 2; else { h1 = c5_hash((const u8 *)base, bytes); res = h1 == h0 ? 3 : 4; }
        m->base = base; m->bytes = bytes; m->off = off; m->res = res;
        if (res == 4) w47_bc_case(kind, X->ep, X->pipe, bind, base, bytes, h0, h1); }
    if (res == 1) g_w47_bc[8]++; else if (res == 2) g_w47_bc[9]++;
    else { g_w47_bc[4]++; g_w47_bc[5] += bytes; if (res == 4) { g_w47_bc[6]++; g_w47_bc[7] += bytes; } }
}
static void w47_bc_submit(u32 k0, u32 k1) {
    static GeoMemo mm[256]; h_memset(mm, 0, sizeof mm);
    for (u32 k = k0; k < k1; k++) { const NgfX *X = &g_c5_x[g_c5_ord[k] - 1];
        if ((u64)X->ep < g_c5_fep || X->nmd) continue;
        for (u32 j = 0; j < X->nb; j++) { u32 i = X->b0 + j; if (g_c5_bsrc[i]) w47_bc_one(X, mm, 2, g_c5_b[i].binding, g_c5_bsrc[i], g_c5_bsrn[i], g_c5_b[i].offset); }
        if (X->ibase && X->ibytes && X->kind <= 2) w47_bc_one(X, mm, 3, ~0u, X->ibase, X->ibytes, X->ioff); }
}
static void w47_bc_report(u64 flips, int final) {   /* flip thread: one line per 150 flips + the cases not yet printed */
    static u32 shown;
    if (!g_w47_bufchk || (!final && flips % 150)) return;
    static const char *const nm[10] = {"same-flip reuses checked", "MB", "with other bytes", "MB", "submitted ranges checked", "MB", "changed since recorded", "MB", "not comparable", "unreadable"};
    say(final ? "  w47 BUFCHK total:" : "  w47 BUFCHK flip "); if (!final) { say_dec((i64)flips); say(" (totals):"); }
    for (u32 k = 0; k < 10; k++) { say(k && !(k & 1) ? "; " : " "); if (k & 1 && k < 8) { say_dec((i64)(g_w47_bc[k] >> 20)); say(" MB"); } else { say(nm[k]); say(" "); say_dec((i64)g_w47_bc[k]); } }
    say("\n");
    c5_lock(); u32 nc = g_w47_bcn < W47_BC_N ? g_w47_bcn : W47_BC_N; c5_unlock();
    for (; shown < nc; shown++) { const W47Bc *c = &g_w47_bcc[shown];
        say(c->kind == 1 ? "    w47 BUFCHK case: SAME-FLIP REUSE WITH OTHER BYTES" : c->kind == 2 ? "    w47 BUFCHK case: BINDING CHANGED AFTER IT WAS RECORDED" : "    w47 BUFCHK case: INDEX DATA CHANGED AFTER IT WAS RECORDED");
        say(", flip "); say_dec((i64)c->fl); say(", address "); say_hex(c->base); say(", bytes "); say_dec((i64)c->bytes);
        if (c->kind != 1) { say(", pipeline "); say_dec((i64)(c->pipe == ~0u ? -1 : (i64)c->pipe)); if (c->kind == 2) { say(", binding "); say_dec((i64)c->bind); } }
        say(", hash "); say_hex(c->h0); say(" -> "); say_hex(c->h1); say("\n"); }
}

/* w47 G2 --ngf-wbwatch (state and the record-time note: ngf_c5.c before c5_bind). Flip thread: one hash per watched range per flip; a line per range every 150 flips. */
static void w47_ww_flip(u64 flips) {
    static u32 shown;
    if (!g_w47_wbw) return;
    while (__atomic_exchange_n(&g_w47_wwl, 1, __ATOMIC_ACQUIRE)) { }
    for (u32 i = 0; i < g_w47_wwn; i++) { W47Ww *e = &g_w47_ww[i];
        if (!e->pend || !nsh_rd_ok(e->base, e->bytes)) continue;
        if (c5_hash((const u8 *)e->base, e->bytes) == e->hd) continue;
        u64 lag = flips >= e->fd ? flips - e->fd : 0; e->n[1 + (lag > 4 ? 4 : lag)]++; if (lag > e->n[7]) e->n[7] = lag; e->pend = 0;
        if (lag >= 2) w47_ww_case(e->base, e->bytes, e->fd, (u32)flips); }
    u32 n = g_w47_wwn, nc = g_w47_wcn, full = g_w47_wwfull; W47Ww t[W47_WW_N]; if (!(flips % 150)) h_memcpy(t, g_w47_ww, sizeof t);
    __atomic_store_n(&g_w47_wwl, 0, __ATOMIC_RELEASE);
    if (flips % 150) return;
    for (u32 i = 0; i < n; i++) { const W47Ww *e = &t[i];
        say("  w47 WBWATCH flip "); say_dec((i64)flips); say(" (totals): range "); say_hex(e->base); say(" bytes "); say_dec((i64)e->bytes); say(": dispatches that write it "); say_dec((i64)e->n[0]);
        say("; bytes changed in game memory after 0 / 1 / 2 / 3 / 4+ flips "); for (u32 k = 1; k <= 5; k++) { if (k > 1) say(" / "); say_dec((i64)e->n[k]); }
        say("; not changed before the next dispatch "); say_dec((i64)e->n[6]); say("; longest "); say_dec((i64)e->n[7]); say(" flips\n"); }
    if (full) { say("  w47 WBWATCH: ranges not watched (table of 24 full) "); say_dec((i64)full); say("\n"); }
    if (g_w47_wwev) { say("  w47 WBWATCH: places given to a new range (old range written at most twice, idle 8 flips) "); say_dec((i64)g_w47_wwev); say("\n"); }
    for (; shown < nc; shown++) { const W47Wc *c = &g_w47_wc[shown];
        say("    w47 WBWATCH case: range "); say_hex(c->base); say(" bytes "); say_dec((i64)c->bytes); say(", dispatch recorded at flip "); say_dec((i64)c->fd);
        if (c->fs) { say(", bytes first changed at flip "); say_dec((i64)c->fs); } else say(", NOT changed before the next dispatch (or the new output equals the old bytes)"); say("\n"); }
}

/* w47 G5 --ngf-c5-append-count N (state, the record-time note and the description: ngf_c5.c before c5_bind). Measurement only. */
static u32 g_w50_vspd;   /* w50 VSPOS read-backs */ static u32 g_w47_acfl[W47_AC_SL], g_w47_ach, g_w47_acsaid, g_w47_acshown; static void *g_w47_acfh;
static u64 g_w47_acrb, g_w47_acmax[W47_AC_W], g_w47_acmaxfl[W47_AC_W], g_w47_acnz[W47_AC_W], g_w47_acover[2], g_w47_acbad;
static void w47_ac_caps(void) {   /* the capped bindings not yet printed */
    W47Ac t[W47_AC_N]; while (__atomic_exchange_n(&g_w47_acl, 1, __ATOMIC_ACQUIRE)) { }
    u32 n = g_w47_acn, full = g_w47_acfull; h_memcpy(t, g_w47_acc, sizeof t); __atomic_store_n(&g_w47_acl, 0, __ATOMIC_RELEASE);
    for (; g_w47_acshown < n; g_w47_acshown++) { const W47Ac *e = &t[g_w47_acshown];
        say("    w47 APPCNT capped binding: address "); say_hex(e->base); say(", declared bytes "); say_dec((i64)e->dbytes); say(", element stride "); say_dec((i64)e->stride);
        say(e->type == UDR_BIND_UNIFORM_BUFFER ? ", uniform, bound bytes " : ", storage, bound bytes "); say_dec((i64)(e->type == UDR_BIND_UNIFORM_BUFFER ? C5_UBO_CAP : C5_BUF_CAP));
        say(e->wr ? ", WRITTEN by the shader" : ", read only"); say(", first at flip "); say_dec((i64)e->fl);
        say(", declared end "); say_hex(e->base + e->dbytes); say(", shader code "); say_hex(e->code); say(" hash "); say_hex(e->chash); say(" binding "); say_dec((i64)e->bnd); say("\n"); }   /* G5b */
    if (full && n >= W47_AC_N) { say("    w47 APPCNT: more than "); say_dec((i64)W47_AC_N); say(" distinct capped bindings - the rest are not listed\n"); }
}
static void w47_ac_totals(void) {
    say("  w47 APPCNT totals: read-backs "); say_dec((i64)g_w47_acrb); say(", not usable "); say_dec((i64)g_w47_acbad);
    say(", frames with a counter above 1,048,576: "); say_dec((i64)g_w47_acover[0]); say(", above 2,097,152: "); say_dec((i64)g_w47_acover[1]); say("; largest per counter word (byte offset: value at NGF frame, frames non-zero):");
    u32 any = 0; for (u32 i = 0; i < W47_AC_W; i++) if (g_w47_acnz[i]) { any = 1; say(" | "); say_dec((i64)i * 4); say(": "); say_dec((i64)g_w47_acmax[i]); say(" at "); say_dec((i64)g_w47_acmaxfl[i]); say(", "); say_dec((i64)g_w47_acnz[i]); }
    say(any ? "\n" : " none non-zero\n");
    while (__atomic_exchange_n(&g_w47_acl, 1, __ATOMIC_ACQUIRE)) { }
    W47Ac t[W47_AC_N]; u32 n = g_w47_acn; h_memcpy(t, g_w47_acc, sizeof t); __atomic_store_n(&g_w47_acl, 0, __ATOMIC_RELEASE);
    for (u32 i = 0; i < n; i++) { say("    w47 APPCNT capped binding "); say_hex(t[i].base); say(" declared "); say_dec((i64)t[i].dbytes); say(t[i].wr ? " written: bound " : " read: bound "); say_dec((i64)t[i].n); say(" times\n"); }
}
static void w47_ac_frame(void) {   /* submit thread, after the frame's FLUSH */
    if (!g_w47_acsaid) { g_w47_acsaid = 1;
        say("  w47 APPCNT (--ngf-c5-append-count, dev, w47 G5, measurement only): ACTIVE - every "); say_dec((i64)g_w47_ac);
        say(g_ngf_c5_append ? ". executed NGF frame the append counters are read back -> captures/ngf_appcnt.tsv; buffer bindings declared above their cap are listed\n" : ". frame - *** --ngf-c5-append is NOT active: no counter buffer, only the capped bindings are listed\n"); }
    w47_ac_caps();
    if (g_w50_vspos && g_c5_ctr) {   /* w50 VSPOS (dev): arm the capture for ONE frame (count 0, arm 1 after frame F's work; arm 0 after F+1's), read back after F+3 */
        u32 fl = (u32)g_c5_fl, ph = fl % 600;
        if (fl >= 1200 && g_w50_vspd < 2 && (ph == 0 || ph == 1)) { UdrBufferFill a; h_memset(&a, 0, sizeof a); a.buffer = g_c5_ctr; a.value = ph == 0 ? 1u : 0u; a.offset = 1048576; a.bytes = 4; c5_emit_rec(UDR_OP_BUFFER_FILL, &a, sizeof a);
            if (ph == 0) { UdrBufferFill c; h_memset(&c, 0, sizeof c); c.buffer = g_c5_ctr; c.offset = 1048580; c.bytes = 8; c5_emit_rec(UDR_OP_BUFFER_FILL, &c, sizeof c); g_w50_vsparm = fl + 1; } }
        if (fl >= 1200 && g_w50_vspd < 2 && ph == 3) { UdrReadbackBuffer r = {g_c5_ctr, 0x4E3D8000u + g_w50_vspd, 1048576, 8388608}; c5_emit_rec(UDR_OP_READBACK_BUFFER, &r, sizeof r); g_w50_vspd++; } }
    if (!g_c5_ctr || (u32)g_c5_fl % g_w47_ac) return;
    u32 s = g_w47_ach++ % W47_AC_SL; g_w47_acfl[s] = (u32)g_c5_fl;
    UdrReadbackBuffer r = {g_c5_ctr, W47_AC_TAG + s, 0, W47_AC_W * 4}; c5_emit_rec(UDR_OP_READBACK_BUFFER, &r, sizeof r);
}
static int w47_ac_rb(u32 tag, const void *px, u64 bytes) {   /* backend thread: one row */
    if (tag >= 0x4E3D8000u && tag < 0x4E3D8004u) {   /* w50 VSPOS (dev) */
        if (px && bytes) { char p[300]; Sb sb = {p, 0, sizeof p - 1}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/w50_vspos_"); c5_dec(&sb, tag - 0x4E3D8000u); sb_s(&sb, ".bin"); p[sb.n] = 0;
            void *f = plat_open_write(p); if (f) { plat_write_bin(f, px, bytes); plat_close(f); } say("  w50 VSPOS: counter buffer read back -> "); say(p); say("\n"); }
        return 1; }
    if (tag < W47_AC_TAG || tag >= W47_AC_TAG + W47_AC_SL) return 0;
    u32 fl = g_w47_acfl[tag - W47_AC_TAG]; g_w47_acrb++;
    if (!px || bytes < W47_AC_W * 4) { g_w47_acbad++; return 1; }
    if (!g_w47_acfh) { char p[300]; Sb sb = {p, 0, sizeof p - 1}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_appcnt.tsv"); p[sb.n] = 0; g_w47_acfh = plat_open_write(p);
        if (g_w47_acfh) plat_write(g_w47_acfh, "frame\tlargest\tcounters (byte offset:value, non-zero words of the first 256 bytes)\n"); }
    char L[1400]; Sb x = {L, 0, sizeof L - 1}; u32 big = 0, v[W47_AC_W]; mem_copy(v, px, sizeof v);
    for (u32 i = 0; i < W47_AC_W; i++) if (v[i] > big) big = v[i];
    c5_dec(&x, fl); sb_s(&x, "\t"); c5_dec(&x, big); sb_s(&x, "\t");
    for (u32 i = 0; i < W47_AC_W; i++) { if (!v[i]) continue; g_w47_acnz[i]++; if (v[i] > g_w47_acmax[i]) { g_w47_acmax[i] = v[i]; g_w47_acmaxfl[i] = fl; }
        c5_dec(&x, (i64)i * 4); sb_s(&x, ":"); c5_dec(&x, v[i]); sb_s(&x, " "); }
    sb_s(&x, "\n"); L[x.n] = 0; if (g_w47_acfh) plat_write(g_w47_acfh, L);
    if (big > 1048576u) g_w47_acover[0]++;
    if (big > 2097152u) g_w47_acover[1]++;
    if (!(g_w47_acrb % 256)) w47_ac_totals();
    return 1;
}

/* ---------------------------------------------------------------- w47 R2 (--ngf-mem-reloc): verification of the block-copy jobs (ngf_c5.c block).
   Reference of a destination page (fixed at issue, on the recording thread):
     - the hash of the job's OWN source page at issue = the bytes the GPU consumes, when that page is in game memory;
     - when the page lies in the destination of an earlier copy that had not yet reached game memory at issue (a watched job not complete, or a watched small
       copy), the GPU consumes that copy's result: the page is compared with the pending copy's source, followed through up to 12 pending copies.
   NOT covered: a source page written on the GPU by some OTHER shader and not yet in game memory at issue (its reference is then the older bytes).
   Per page: matched once (bit 0), matches now (bit 1). End of the 64-frame watch: same | differs after a match (later job / game) | never matched (later job / FAILED).
   Stage evidence per job: NGF's own loss counters over the watch, the game's sync calls in the 2 flips after the dispatch, and the number of pages NOT yet correct
   at the moment the completion values of the job's frame were released to the game (two serials: earliest possible frame / after the records were retired).
   CPU reads of a destination cannot be observed (no watchpoints, no page protection). Copies of 16 MB or less: counts and arrival delay only. */
enum { W47_RL_WATCH = 64 };
static u32 g_w47_rlsaid, g_w47_rsbk; static u64 g_w47_rlt[40];
static int w47_rl_pok(const W47Rl *e, u64 p, u32 *hd) {   /* is destination page p correct now (hd: its hash). R3: every page is compared with a hash fixed at issue */
    u64 o = p * W47_RL_PG, m = e->n - o < W47_RL_PG ? e->n - o : W47_RL_PG;
    *hd = w47_rl_hash(e->dst + o, m); return !(e->pg[p] & 8) && *hd == e->sh[p];
}
static int w47_rl_later(u32 i, u32 n, u64 a, u64 m) { for (u32 k = i + 1; k < n; k++) { const W47Rl *q = &g_w47_rlj[k]; if (a < q->dst + q->n && q->dst < a + m) return 1; } return 0; }
static void w47_rl_scan(W47Rl *e) {   /* one frame of the watch */
    if (!nsh_rd_ok(e->dst, e->n)) { e->unr++; return; }
    u32 all = 1, first = e->age == 1;
    for (u64 p = 0; p < e->np; p++) { u32 h = 0;
        if (w47_rl_pok(e, p, &h)) { e->pg[p] |= 3; continue; }
        e->pg[p] &= (u8)~2u;
        if (!(e->pg[p] & 1)) { all = 0;
            if (!first && h != e->hs[p]) e->ev++; e->hs[p] = h; } }
    if (all && !e->cf) __atomic_store_n(&e->cf, (u32)g_c5_ep ? (u32)g_c5_ep : 1, __ATOMIC_RELAXED);
}
static void w47_rl_ser(u32 s) {   /* submit thread, right after the executed frame's marker serial is known, BEFORE the completion thread is told */
    u32 n = __atomic_load_n(&g_w47_rln, __ATOMIC_ACQUIRE);
    for (u32 i = 0; i < n; i++) { W47Rl *e = &g_w47_rlj[i]; if (e->nomem) continue;
        if (!e->ser[0] && (u32)g_c5_ep >= e->ep) __atomic_store_n(&e->ser[0], s ? s : 1, __ATOMIC_RELEASE);
        if (!e->ser[1] && g_c5_fep > (u64)e->ep) __atomic_store_n(&e->ser[1], s ? s : 1, __ATOMIC_RELEASE); }
}
static void w47_rl_upto(u32 v) {   /* completion thread: the write-back of serial v is in game memory and its completion values are about to be written */
    u32 n = __atomic_load_n(&g_w47_rln, __ATOMIC_ACQUIRE);
    for (u32 i = 0; i < n; i++) { W47Rl *e = &g_w47_rlj[i]; if (e->nomem || e->nosrc) continue;
        for (u32 s = 0; s < 2; s++) { u32 sv = __atomic_load_n(&e->ser[s], __ATOMIC_ACQUIRE); if (!sv || e->lvd[s] || (int)(v - sv) < 0) continue;
            u32 miss = 0; if (!nsh_rd_ok(e->dst, e->n)) miss = ~0u; else for (u64 p = 0; p < e->np; p++) { u32 h; if (!w47_rl_pok(e, p, &h)) miss++; }
            e->lvm[s] = miss; e->lvf[s] = (u32)g_c5_ep; __atomic_store_n(&e->lvd[s], 1, __ATOMIC_RELEASE); } }
}
static void w47_rl_lv(const W47Rl *e, u32 s) { if (!e->lvd[s]) { say("no sample"); return; } if (e->lvm[s] == ~0u) { say("not readable"); return; } say_dec((i64)e->lvm[s]); say(" (flip "); say_dec((i64)e->lvf[s]); say(")"); }
static void w47_um_say(void) { say("released game memory: events "); say_dec((i64)g_w47_um[0]); say(", with write-back pieces not yet in game memory "); say_dec((i64)g_w47_um[1]); say(" (pieces "); say_dec((i64)g_w47_um[2]); say("), with GPU-written data held "); say_dec((i64)g_w47_um[3]);
    say(", inside a watched block-copy destination not yet complete "); say_dec((i64)g_w47_um[4]); say(", inside a watched small-copy destination "); say_dec((i64)g_w47_um[5]); say(", write-back pages WRITTEN into released memory before the release was applied "); say_dec((i64)g_w47_um[6]);
    if (g_w47_um[6]) { say(" (first "); say_hex(g_w47_um[7]); say(")"); } say(", pieces cancelled by a release "); say_dec((i64)g_nm_n[NM_WBUNMAPM]); }
static void w47_rl_line(u32 i, u32 n, W47Rl *e) {   /* end of the watch: the job's lines + the totals */
    static const char *nmn[10] = {"records dropped", "overlap drops", "write-back pieces deferred", "deferred pieces LOST", "pages where the CPU's words were kept", "pieces without a span", "never-executed ranges skipped", "deferred bytes dropped", "write-back given up", "back-pressure failed"};
    u64 c[2][6]; mem_fill(c, 0, sizeof c); u64 pp = 0, pq = 0, bm = 0, fsw = 0; u64 *T = g_w47_rlt;   /* c[k][]: 0 pages, 1 same, 2 differs after a match - later job, 3 - game, 4 never matched - later job, 5 never matched - FAILED */
    int ok = nsh_rd_ok(e->dst, e->n);
    for (u64 p = 0; p < e->np; p++) { u64 o = p * W47_RL_PG, m = e->n - o < W47_RL_PG ? e->n - o : W47_RL_PG; u32 k = o >= C5_BUF_CAP, f = e->pg[p];
        c[k][0]++; if (f & 4) { pp++; pq += f & 1; } if (f & 1) bm += m;
        if (f & 2) c[k][1]++; else if (f & 1) c[k][w47_rl_later(i, n, e->dst + o, m) ? 2 : 3]++; else { int lt = w47_rl_later(i, n, e->dst + o, m); c[k][lt ? 4 : 5]++; if (!lt && e->sw[p]) fsw++; } }
    int ex = (u64)e->ep < g_c5_fep; u64 nmd = 0, d[10]; for (u32 k = 0; k < 10; k++) { d[k] = g_nm_n[g_w47_rl_nm[k]] - e->c0[k]; nmd += d[k]; }
    say("    w47 RELOC job "); say_dec((i64)i); say(": source "); say_hex(e->src); say(", destination "); say_hex(e->dst); say(", bytes "); say_dec((i64)e->n); say(", issued at flip "); say_dec((i64)e->ep);
    if (e->ovl) say(", OVERLAPPING source / destination");
    say("\n      parts asked "); say_dec((i64)e->nch); say(" recorded "); say_dec((i64)e->nrec); say(ex ? ", its frame passed the submit thread" : ", its frame NOT yet passed the submit thread"); if (!ok) say(", destination NOT READABLE at the end of the watch"); if (e->unr) { say(", frames not readable "); say_dec((i64)e->unr); }
    say("\n      reference: own source at issue "); say_dec((i64)(e->np - pp)); say(" pages, source still on the GPU at issue "); say_dec((i64)pp); say(" pages (pending copies followed "); say_dec((i64)e->npar); say(e->parov ? ", MORE than 64: some not followed)" : ")"); if (e->nosrc) say(", SOURCE NOT READABLE at issue: not verified");
    for (u32 k = 0; k < 2; k++) { say(k ? "\n      beyond 16 MB: pages " : "\n      first 16 MB: pages "); say_dec((i64)c[k][0]); say(", same "); say_dec((i64)c[k][1]); say(", differs after a match (later job / game) "); say_dec((i64)c[k][2]); say(" / "); say_dec((i64)c[k][3]);
        say(", never matched (inside a later job's destination / NOT = FAILED) "); say_dec((i64)c[k][4]); say(" / "); say_dec((i64)c[k][5]); }
    say("\n      chained pages (source still on the GPU at issue) "); say_dec((i64)pp); say(", of them correct in the destination "); say_dec((i64)pq); say(", pending source not readable at issue "); say_dec((i64)e->nrd);
    say("\n      later small copies into this destination during the watch "); say_dec((i64)e->nsw); say("; of the never-matched pages NOT inside a later large job, inside such a small copy "); say_dec((i64)fsw); say(", in neither "); say_dec((i64)(c[0][5] + c[1][5] - fsw));
    if (i < 128) { const u64 *y = g_w47_jsy[i]; say("\n      on the job's own command buffer after the dispatch: data writes "); say_dec((i64)y[0]); say(", end-of-pipe labels "); say_dec((i64)y[1]); if (y[5]) { say(" (first at "); say_hex(y[4]); say(", selector "); say_dec((i64)y[5] - 1); say(")"); }
        say(", GPU waits on an address "); say_dec((i64)y[2]); if (y[6]) { say(" (first "); say_hex(y[6]); say(")"); } say(", end-of-shader labels "); say_dec((i64)y[3]); }
    say("\n      complete in game memory: "); if (e->cf) { say("flip "); say_dec((i64)e->cf); say(" (issue + "); say_dec((i64)e->cf - (i64)e->ep); say(")"); } else say("NOT within the watch");
    say("; before that, later records binding the destination: read "); say_dec((i64)e->rb); say(" written "); say_dec((i64)e->wb); say("; never-matched pages whose bytes changed "); say_dec((i64)e->ev);
    say("\n      pages NOT yet correct when the game's completion values were released: earliest frame that can hold the job "); w47_rl_lv(e, 0); say(", frame after its records were retired "); w47_rl_lv(e, 1);
    say("\n      the game's sync calls from the dispatch to 2 flips later: data writes "); say_dec((i64)e->y1[0]); say(", end-of-pipe labels "); say_dec((i64)e->y1[1]); say(" (by selector 0/1/2/3: "); say_dec((i64)e->y1[4]); say("/"); say_dec((i64)e->y1[5]); say("/"); say_dec((i64)e->y1[6]); say("/"); say_dec((i64)e->y1[7]);
    say("), GPU waits on an address "); say_dec((i64)e->y1[2]); say(", end-of-shader labels "); say_dec((i64)e->y1[3]);
    say("\n      NGF loss counters during the watch (whole renderer): "); if (!nmd) say("all 0"); else for (u32 k = 0; k < 10; k++) if (d[k]) { say(nmn[k]); say(" "); say_dec((i64)d[k]); say("; "); }
    say("\n      bytes seen transferred "); say_dec((i64)bm); say(" of declared "); say_dec((i64)e->n); say("\n");
    if (c[0][5] + c[1][5] || (g_w47_rl == 1 && e->nch != e->nrec) || !ok || e->nosrc) { say("  w47 RELOC FAIL: job "); say_dec((i64)i); say(" (destination "); say_hex(e->dst); say(", "); say_dec((i64)e->n); say(" B) NOT shown transferred in full: bytes never seen in the destination "); say_dec((i64)(e->n - bm));
        say(", pages never matched and not explained by a later job "); say_dec((i64)(c[0][5] + c[1][5])); say(" (inside a later small copy "); say_dec((i64)fsw); say(")"); say(" (of them source still on the GPU at issue "); say_dec((i64)(pp - pq)); say("), parts asked "); say_dec((i64)e->nch); say(" recorded "); say_dec((i64)e->nrec); say(!ok || e->nosrc ? ", memory not readable\n" : "\n"); T[23]++; }
    T[0]++; T[1] += c[0][5]; T[2] += c[1][5]; T[3] += c[1][0]; if (c[0][5] + c[1][5]) T[4]++; T[31] += fsw; if (c[0][5] + c[1][5] - fsw) T[32]++;
    if (pp) { T[5]++; T[6] += pp; T[7] += pq; }
    if (e->cf) { u64 dd = (u64)(e->cf - e->ep); T[9]++; if (T[9] == 1 || dd < T[10]) T[10] = dd; if (dd > T[11]) T[11] = dd; T[12] += e->rb; T[13] += e->wb; } T[14] += e->ev;
    for (u32 s = 0; s < 2; s++) { if (e->lvd[s]) { T[24 + s]++; if (e->lvm[s]) { T[26 + s]++; T[28 + s] += e->lvm[s] == ~0u ? 0 : e->lvm[s]; } } }
    T[15] += e->nch; T[16] += e->nrec; T[17] += (u64)ex; if (g_w47_rl == 1 && e->nch != e->nrec) T[18]++; T[30] += nmd;
    T[19] += c[0][2] + c[1][2]; T[20] += c[0][3] + c[1][3]; T[21] += c[0][4] + c[1][4];
    say("  w47 RELOC CHECK 1 (every byte transferred): jobs judged "); say_dec((i64)T[0]); say(", FAIL lines "); say_dec((i64)T[23]); say(", jobs with FAILED pages "); say_dec((i64)T[4]); say(", FAILED pages in the first 16 MB "); say_dec((i64)T[1]); say(", beyond 16 MB "); say_dec((i64)T[2]); say(" of "); say_dec((i64)T[3]); say("; FAILED pages inside a later small copy "); say_dec((i64)T[31]); say(", jobs with FAILED pages in neither "); say_dec((i64)T[32]); say("\n");
    say("  w47 RELOC CHECK 2 (chained copies get the completed data): jobs with a source still on the GPU at issue "); say_dec((i64)T[5]); say(", such pages "); say_dec((i64)T[6]); say(", correct in the destination "); say_dec((i64)T[7]); say("\n");
    say("  w47 RELOC CHECK 3 (available before the game requires it): jobs complete within the watch "); say_dec((i64)T[9]); say(" of "); say_dec((i64)T[0]); say(", flips from issue to complete min "); say_dec((i64)T[10]); say(" max "); say_dec((i64)T[11]);
    say("; in completed jobs, later records binding the destination before it was complete: read "); say_dec((i64)T[12]); say(" written "); say_dec((i64)T[13]);
    say("; jobs with pages NOT yet correct when the completion values were released (earliest frame / retired frame): "); say_dec((i64)T[26]); say(" of "); say_dec((i64)T[24]); say(" / "); say_dec((i64)T[27]); say(" of "); say_dec((i64)T[25]); say(", such pages "); say_dec((i64)T[28]); say(" / "); say_dec((i64)T[29]); say(" (CPU reads are not observable)\n");
    say("  w47 RELOC CHECK 4 (no capacity restriction): parts asked "); say_dec((i64)T[15]); say(" recorded "); say_dec((i64)T[16]); say(", jobs with parts not recorded "); say_dec((i64)T[18]); say(", jobs whose frame passed the submit thread "); say_dec((i64)T[17]); say(" of "); say_dec((i64)T[0]);
    say(", NGF loss-counter events during the watches "); say_dec((i64)T[30]); say(", write-back ranges beyond one pass's list "); say_dec((i64)g_w47_emit_over); say(", host write-back ring "); say_dec((i64)(NM_HRING >> 20)); say(" MB");
    say(", jobs not listed (table full) "); say_dec((i64)g_w47_rlc[5]); say(", jobs without watch memory "); say_dec((i64)g_w47_rlc[6]); say(", verified shader with another structure (left alone) "); say_dec((i64)g_w47_rlc[3]); say(", overlapping pairs "); say_dec((i64)g_w47_rlc[4]); say("\n");
    say("  w47 RELOC CHECK 6 (memory the game released): "); w47_um_say(); say("\n");
    say("  w47 RELOC CHECK 5 (legitimate later changes kept apart): pages differing after a match - inside a later job's destination "); say_dec((i64)T[19]); say(", written by the game "); say_dec((i64)T[20]); say("; never matched but inside a later job's destination "); say_dec((i64)T[21]); say("\n");
}
static void w47_rs_frame(void) {   /* copies of 16 MB or less: arrival delay (first 1 MB compared), one line per 25 flips that issued any */
    for (u32 i = 0; i < W47_RS_N; i++) { W47Rs *s = &g_w47_rs[i]; if (__atomic_load_n(&s->st, __ATOMIC_ACQUIRE) != 1) continue;
        u64 m = s->n < W47_RS_MAX ? s->n : W47_RS_MAX; s->age++;
        if (nsh_rd_ok(s->dst, m) && w47_rl_hash(s->dst, m) == s->h) { u32 d = (u32)g_c5_ep - s->ep; g_w47_rsc[5 + (d < 4 ? d : 4)]++; __atomic_store_n(&s->st, 0, __ATOMIC_RELEASE); }
        else if (s->age >= 16) { g_w47_rsc[10]++; __atomic_store_n(&s->st, 0, __ATOMIC_RELEASE); } }
    u32 b = (u32)g_c5_ep / 25; if (b == g_w47_rsbk) return;
    u64 ni = __atomic_exchange_n(&g_w47_rsb[0], 0, __ATOMIC_ACQ_REL), by = __atomic_exchange_n(&g_w47_rsb[1], 0, __ATOMIC_ACQ_REL); u32 b0 = g_w47_rsbk; g_w47_rsbk = b; if (!ni) return;
    say("  w47 RELOC small copies (16 MB or less, unchanged by the option), flips "); say_dec((i64)b0 * 25); say("-"); say_dec((i64)b * 25 - 1); say(": issued "); say_dec((i64)ni); say(", bytes "); say_dec((i64)by);
    say(" | run totals: issued "); say_dec((i64)g_w47_rsc[0]); say(", bytes "); say_dec((i64)g_w47_rsc[1]); say(", in game memory after +0/+1/+2/+3/+4 or more flips "); for (u32 k = 5; k < 10; k++) { say_dec((i64)g_w47_rsc[k]); say(k < 9 ? "/" : ""); }
    say(", NOT in 16 frames "); say_dec((i64)g_w47_rsc[10]); say(", source still on the GPU at issue (not verified) "); say_dec((i64)g_w47_rsc[3]); say(", not readable "); say_dec((i64)g_w47_rsc[4]); say(", overwritten while watched "); say_dec((i64)g_w47_rsc[2]); say(" | block-copy jobs "); say_dec((i64)g_w47_rlc[0]); say(", parts asked "); say_dec((i64)g_w47_rlc[1]); say(" recorded "); say_dec((i64)g_w47_rlc[2]); say(" | "); w47_um_say(); say("\n");
}
static void w47_rl_frame(void) {   /* submit thread, after the frame's FLUSH */
    if (!g_w47_rlsaid) { g_w47_rlsaid = 1;
        say(g_w47_rl == 1 ? "  w47 RELOC (--ngf-mem-reloc 1, dev, w47 R3): ACTIVE - block copies above 16 MB of the verified copy shader are recorded in full as consecutive parts; every job is verified in game memory"
                          : "  w47 RELOC (--ngf-mem-reloc 2, dev, w47 R3): MEASUREMENT ONLY - block copies above 16 MB are listed and verified in game memory; nothing recorded changes");
        say("; host write-back ring "); say_dec((i64)(NM_HRING >> 20)); say(g_w47_hr ? " MB (raised by the option)" : " MB (NOT raised)"); say(g_w47_rlv ? "; verification ON\n" : "; verification OFF (--ngf-mem-reloc-verify 0: no hashing, no CHECK lines; job list, parts, release / sync / write-back counters kept)\n"); }
    u32 n = __atomic_load_n(&g_w47_rln, __ATOMIC_ACQUIRE);
    for (u32 i = 0; i < n; i++) { W47Rl *e = &g_w47_rlj[i]; if (e->st == 3) continue;   /* st / age: this thread only; pg / hs / sh are never freed (the completion thread reads them) */
        e->age++;
        if (!e->said) { e->said = 1; say("  w47 RELOC issued: job "); say_dec((i64)i); say(" source "); say_hex(e->src); say(" destination "); say_hex(e->dst); say(" bytes "); say_dec((i64)e->n); say(" flip "); say_dec((i64)e->ep); say(" parts asked "); say_dec((i64)e->nch); say(" recorded "); say_dec((i64)e->nrec);
            say(" pending copies followed "); say_dec((i64)e->npar); say(e->parov ? " (MORE than 64)" : ""); say(e->ovl ? " OVERLAPPING" : ""); say(e->nosrc && g_w47_rlv ? " SOURCE NOT READABLE" : ""); say("\n"); }
        if (e->age == 2) for (u32 k = 0; k < 8; k++) e->y1[k] = g_w47_sy[k] - e->y0[k];
        if (!e->nosrc && ((e->age <= 16 && !e->cf) || !(e->age & 7))) w47_rl_scan(e);   /* every frame for 16 frames or until complete, then every 8th */
        if (e->age >= W47_RL_WATCH) { if (g_w47_rlv) w47_rl_line(i, n, e); __atomic_store_n(&e->st, 3, __ATOMIC_RELAXED); } }
    w47_rs_frame();
    {   /* w47 L1 (cheap, both arms): write-back bytes per flip, one line per 25 flips (total, largest flip, ring high-water, deferred pieces) */
        static u64 b0, bt, bm, fm, fl0; static u32 fk; u64 b = g_nm_n[NM_WBB], d = b - b0; b0 = b; u64 f = g_c5_ep;
        if (!fk) { fk = 1; fl0 = f; d = 0; } bt += d; if (d > bm) { bm = d; fm = f; }
        if (f - fl0 >= 25) { say("  w47 WB flips "); say_dec((i64)fl0); say("-"); say_dec((i64)f); say(": written back "); say_dec((i64)(bt >> 20)); say(" MB, largest flip "); say_dec((i64)(bm >> 20));
            say(" MB (flip "); say_dec((i64)fm); say("), ring high-water "); say_dec((i64)(g_nm_hw_hr >> 20)); say(" MB of "); say_dec((i64)(NM_HRING >> 20)); say(", pieces deferred (total) "); say_dec((i64)g_nm_n[NM_WBDEF]); say("\n");
            {   /* w47 F1c: every refusal / table-full / wait since the last line (run totals of the NGF counters, differences here) */
                static const u32 ix[12] = {NM_PTFAIL, NM_CONF, NM_IVF, NM_PCF, NM_TBLF, NM_PTTBF, NM_DROP, NM_RFLOST, NM_UMOV, NM_WBFULL, NM_WBDEFOVF, NM_WBNOHR};
                static const char *nmx[12] = {"span binding refused", "no room", "interval list full", "piece list full", "table full", "span table full", "RECORDS DROPPED", "DRAWS NOT RECORDED (circular full)", "unmap queue overflow", "write-back queue full", "deferral list full", "no host ring"};
                static u64 last[12], lpr, lbp, lbn, lps; u64 tot = 0, tps = plat_ticks_per_sec() / 1000; if (!tps) tps = 1;
                say("  w47 LIMITS flips to "); say_dec((i64)f); say(":");
                for (u32 k = 0; k < 12; k++) { u64 d2 = g_nm_n[ix[k]] - last[k]; last[k] = g_nm_n[ix[k]]; tot += d2; if (d2) { say(" "); say(nmx[k]); say(" "); say_dec((i64)d2); say(";"); } }
                say(tot ? " REFUSALS " : " refusals 0"); if (tot) say_dec((i64)tot);
                say(" | pressure waits "); say_dec((i64)(g_nm_n[NM_PRESS] - lps)); say(" ("); say_dec((i64)((g_w47_prt - lpr) / tps)); say(" ms), ring back-pressure waits "); say_dec((i64)(g_w47_bpn - lbn)); say(" ("); say_dec((i64)((g_w47_bpt - lbp) / tps)); say(" ms)\n");
                lps = g_nm_n[NM_PRESS]; lpr = g_w47_prt; lbn = g_w47_bpn; lbp = g_w47_bpt; }
            if (g_w47_gd) {   /* w47 G-DIFF: since the last line */
                static u64 lg[8], lr[8]; u64 r8[8]; udr_gdiff_stats(g_nr_vk, r8); u64 dg[8], dr[8]; for (u32 k = 0; k < 8; k++) { dg[k] = g_w47_gdn[k] - lg[k]; lg[k] = g_w47_gdn[k]; dr[k] = r8[k] - lr[k]; lr[k] = r8[k]; }
                say("  w47 G-DIFF flips to "); say_dec((i64)f); say(": pieces compared on the GPU "); say_dec((i64)dr[0]); say(" ("); say_dec((i64)(dr[2] >> 20)); say(" MB), copied whole (shadow not valid) "); say_dec((i64)dr[1]);
                say(", own-write invalidations "); say_dec((i64)dr[3]); say(", NOT compared (copied whole) "); say_dec((i64)dr[4]); say(", GPU passes (gd2 batches) "); say_dec((i64)dr[6]); say(", largest batch "); say_dec((i64)r8[7]); say(" pages"); say(r8[5] == 1 ? " [GPU compare ok]" : r8[5] ? " [GPU compare FAILED]" : " [not started]");
                say(" | pages unchanged "); say_dec((i64)dg[0]); say(" ("); say_dec((i64)(dg[1] >> 20)); say(" MB not copied), merged per word "); say_dec((i64)dg[2]); say(", written whole "); say_dec((i64)dg[3]);
                say(", eager bytes into game memory "); say_dec((i64)dg[4]); say(", words kept (CPU-changed) "); say_dec((i64)dg[7]); say(", released "); say_dec((i64)dg[5]); say(", not writable "); say_dec((i64)dg[6]); say(", on-access copies 0 (not used)");
                if (g_w50_gsh) { static u64 lq[6]; u64 dq[6]; for (u32 k = 0; k < 6; k++) { dq[k] = g_w50_gsn[k] - lq[k]; lq[k] = g_w50_gsn[k]; }
                    say(" | w50 GDSHADOW uploads kept valid "); say_dec((i64)dq[0]); say(" ("); say_dec((i64)(dq[2] >> 20)); say(" MB), invalidated (piece pending) "); say_dec((i64)dq[1]);
                    say(", other thread "); say_dec((i64)dq[3]); say(", outside kept "); say_dec((i64)dq[4]); }
                if (g_w47_gda) { static u64 la[8], ldf, lor; u64 da[8]; for (u32 k = 0; k < 8; k++) { da[k] = g_w47_ga[k] - la[k]; la[k] = g_w47_ga[k]; } u64 df = g_nm_n[NM_WBDEF] - ldf, orr = g_nm_n[NM_F2ORG] - lor; ldf = g_nm_n[NM_WBDEF]; lor = g_nm_n[NM_F2ORG];
                    say(" | ARENA (gd3): arenas "); say_dec((i64)da[0]); say(", needed at most "); say_dec((i64)(da[5] >> 20)); say(" MB, demand peak (GPU) "); say_dec((i64)(g_w47_ga[6] >> 8)); say(" MB, reserved "); say_dec((i64)(da[1] >> 20)); say(" MB, used "); say_dec((i64)(da[2] * 4096 >> 20)); say(" MB ("); say_dec((i64)da[2]);
                    say(" pages), not fitting "); say_dec((i64)da[3]); say(" pages, deferrals "); say_dec((i64)df); say(", F2 re-emits with origin <= v "); say_dec((i64)orr); }
                if (g_w47_rc) { static u64 lr[16]; u64 dr[16]; for (u32 q = 0; q < 16; q++) { dr[q] = g_rc_n[q] - lr[q]; lr[q] = g_rc_n[q]; } u64 tpu = g_tsc_freq / 1000000; if (!tpu) tpu = 1;
                    say(" | CPUREAD (route C): pages watched "); say_dec((i64)dr[0]); say(", game reads "); say_dec((i64)dr[3]); say(" ("); say_dec((i64)(dr[3] * 4096 >> 10)); say(" KB), game writes "); say_dec((i64)dr[4]);
                    say(", runtime reads "); say_dec((i64)dr[5]); say(", runtime re-writes (not read by the game before) "); say_dec((i64)dr[6]); say(", still watched "); say_dec((i64)g_rc_n[13]);
                    say(", refused execute "); say_dec((i64)dr[1]); say(", refused other "); say_dec((i64)dr[2]); say(", partial pages "); say_dec((i64)dr[12]); say(", table full "); say_dec((i64)dr[10]); say(", protect failed "); say_dec((i64)dr[11]); say(", released for OS calls "); say_dec((i64)dr[14]); say(", OS calls refused ERROR_NOACCESS (ever; must be 0) "); say_dec((i64)g_coh_kernel_refused);
                    say(" | cost: faults "); say_dec((i64)(dr[7] / tpu)); say(" us (max ever "); say_dec((i64)(g_rc_n[8] / tpu)); say(" us), protect "); say_dec((i64)(dr[9] / tpu)); say(" us");
                    { u32 tk[3] = {~0u, ~0u, ~0u}; u32 *ls = g_rc_ls; for (u32 s = 0; s < NM_MAP_N; s++) { u32 v = g_rc_sr[s] - ls[s]; if (!v) continue; for (u32 z = 0; z < 3; z++) if (tk[z] == ~0u || v > g_rc_sr[tk[z]] - ls[tk[z]]) { for (u32 y = 2; y > z; y--) tk[y] = tk[y - 1]; tk[z] = s; break; } }
                      say(" | top spans by game reads:"); for (u32 z = 0; z < 3 && tk[z] != ~0u; z++) { say(" span "); say_dec((i64)(g_nm_sk[tk[z]] << 16 >> 20)); say(" MB:"); say_dec((i64)(g_rc_sr[tk[z]] - ls[tk[z]])); }
                      say(" | heap-watch skips "); say_dec((i64)g_rc_n[15]); say(" | gd3d: race retries "); say_dec((i64)g_rc_n[16]); say(", block-copy pages not watched "); say_dec((i64)g_rc_n[17]); say(", released at block-copy issue "); say_dec((i64)g_rc_n[18]); say(", RAM-check peeks "); say_dec((i64)g_rc_n[19]); say(", released before NGF label stores "); say_dec((i64)g_rc_n[20]); say(", ORPHAN restores (protected page no longer in the table) "); say_dec((i64)g_rc_n[21]); { static u32 op; u32 on = g_rc_n[21] < 16 ? (u32)g_rc_n[21] : 16; for (u32 z = op; z < on; z++) { say(" "); say_hex(g_rc_orf[z]); say("@"); say_dec((i64)g_rc_orff[z]); } op = on; } { static u32 gp; u32 gn = g_rc_gfn < 48 ? g_rc_gfn : 48; if (gn > gp) { say(" | first game faults (address eboot+offset flip r/w):"); for (u32 z = gp; z < gn; z++) { say(" "); say_hex(g_rc_gfa[z]); say(" +"); say_hex(g_rc_gfr[z]); say(" "); say_dec((i64)g_rc_gff[z]); say(g_rc_gfw[z] ? "w" : "r"); } gp = gn; } } say(" | runtime fault sites (exe offset: count, whole run):"); for (u32 z = 0; z < 8 && g_rc_rip[z]; z++) { say(" "); say_hex(g_rc_rip[z]); say(":"); say_dec((i64)g_rc_ripn[z]); }
                      for (u32 s = 0; s < NM_MAP_N; s++) ls[s] = g_rc_sr[s]; } }
                if (g_w47_sp) { static u64 l0, l1, l2, l3, l4, l5, ldf, lor, lf2; u64 tpm = plat_ticks_per_sec() / 1000; if (!tpm) tpm = 1;
                    say(" | SPLIT (gd3): splits "); say_dec((i64)(g_w47_spn - l0)); say(", waits "); say_dec((i64)(g_w47_spw - l1)); say(" ("); say_dec((i64)((g_w47_spt - l2) / tpm)); say(" ms, max ever ");
                    say_dec((i64)(g_w47_spmax / tpm)); say(" ms), 200 ms bound hit "); say_dec((i64)(g_w47_spto - l3)); say(", 32-split cap hit "); say_dec((i64)(g_w47_spcap - l5)); say(", waits without a drain "); say_dec((i64)(g_w47_spnd - l4));
                    say(", deferrals "); say_dec((i64)(g_nm_n[NM_WBDEF] - ldf)); say(", F2 batches "); say_dec((i64)(g_nm_n[NM_F2B] - lf2)); say(", F2 re-emits with origin <= v "); say_dec((i64)(g_nm_n[NM_F2ORG] - lor));
                    l0 = g_w47_spn; l1 = g_w47_spw; l2 = g_w47_spt; l3 = g_w47_spto; l4 = g_w47_spnd; l5 = g_w47_spcap; ldf = g_nm_n[NM_WBDEF]; lor = g_nm_n[NM_F2ORG]; lf2 = g_nm_n[NM_F2B]; }
                w47_gc_line();   /* w47 --ngf-mem-gpuclass */
                w47_hi_line();   /* w47 HOSTIMPORT (--ngf-hostimport) */
                w47_wk_line();   /* w47 WWSKIP (--ngf-c5-wwskip) */
                w47_rk_line();   /* w47 RCACHE (--ngf-c5-rcache) */
                say("\n"); }
            fl0 = f; bt = 0; bm = 0; }
    }
}

/* ---------------------------------------------------------------- w47 F1 (--ngf-mem-full): report lines. Submit thread, once per executed frame. */
static u32 g_w47_fusaid, g_w47_fubk;
static void w47_fu_frame(void) {
    if (!g_w47_fusaid) { g_w47_fusaid = 1; u64 vu = 0, vb = 0; int hv = g_nr_vk && udr_vram_usage(g_nr_vk, &vu, &vb);
        say("  w47 FULL (--ngf-mem-full, dev, w47 F1): ACTIVE - storage buffers are recorded, mapped and written back at the size the game declares (no 16 MB cap; full write-back); kept region "); say_dec((i64)(C5_PERMR >> 20));
        say(" MB, circular "); say_dec((i64)((g_c5_circ0 - C5_BULK) >> 20)); say(" MB, host write-back ring "); say_dec((i64)(NM_HRING >> 20)); say(" MB, span map "); say_dec((i64)NM_MAP_N); say(" entries (spans up to "); say_dec((i64)(NM_MAP_N / 2)); say(" = "); say_dec((i64)((u64)(NM_MAP_N / 2) << NM_SH >> 20)); say(" MB), kept slots "); say_dec((i64)NM_SLOTSR);
        say(", written intervals "); say_dec((i64)NM_IVCAP); say(", release queue "); say_dec((i64)(g_ngf_p1cr ? (g_ngf_mem_umbig ? (u32)NM_UM_BIG : (u32)NM_UM_N) : 256u)); say(", deferral list "); say_dec((i64)NM_WBD_N); say(", retry list "); say_dec((i64)NM_RT_N);
        say(", spans per binding "); say_dec((i64)PT_MAXS); say(", records "); say_dec((i64)C5_X_N); say(", bindings "); say_dec((i64)C5_B_N); say(", bulk blocks "); say_dec((i64)C5_BK_N); say(", write-back queue "); say_dec((i64)NM_WB_N); say(" entries / "); say_dec((i64)NM_WBP_N);
        say(" pages; maxStorageBufferRange "); say_dec((i64)(udr_max_storage_range(g_nr_vk) >> 20)); say(" MB; VRAM "); if (hv) { say("usage "); say_dec((i64)(vu >> 20)); say(" MB budget "); say_dec((i64)(vb >> 20)); say(" MB"); } else say("figures n/a"); say("\n"); }
    u32 n = __atomic_load_n(&g_w47_fun, __ATOMIC_ACQUIRE);
    for (u32 i = 0; i < n; i++) { W47Fu *e = &g_w47_fub[i]; if (e->said) continue; e->said = 1;
        say("  w47 FULL binding: address "); say_hex(e->base); say(" declared bytes "); say_dec((i64)e->bytes); say(" (stride "); say_dec((i64)e->stride); say(e->wr ? "), written" : "), read-only"); say(", first at flip "); say_dec((i64)e->fl); say("\n"); }
    u32 b = (u32)g_c5_ep / 250; if (b == g_w47_fubk) return; g_w47_fubk = b;
    for (u32 q = 0; q < g_w47_ndr; q++) if (g_w47_dr[q].n) { say("  w47 DROPPED records by shader (run total): kind "); say_dec((i64)g_w47_dr[q].kind); say(" vs "); say_hex(g_w47_dr[q].vs); say(" ps "); say_hex(g_w47_dr[q].ps);
        say(" first colour image "); say_dec((i64)g_w47_dr[q].col); say(" records "); say_dec((i64)g_w47_dr[q].n); say(" largest binding "); say_dec((i64)g_w47_dr[q].big); say(q + 1 == g_w47_ndr && g_w47_drov ? " (more shaders not listed)\n" : "\n"); }
    { u64 vu = 0, vb = 0; int hv = g_nr_vk && udr_vram_usage(g_nr_vk, &vu, &vb);
      say("  w47 FULL totals at flip "); say_dec((i64)g_c5_ep); say(": bindings recorded above 16 MB "); say_dec((i64)g_w47_fu[0]); say(" (bytes "); say_dec((i64)g_w47_fu[1]); say(", largest "); say_dec((i64)g_w47_fu[2]); say(", distinct "); say_dec((i64)n); say(g_w47_fuov ? "+" : "");
      say("), declared 1 GB or more (left at 16 MB) "); say_dec((i64)g_w47_fu[3]); say(", served at declared size "); say_dec((i64)g_w47_fu[6]); say(" (largest "); say_dec((i64)g_w47_fu[7]); say("), NOT served (record dropped) "); say_dec((i64)g_w47_fu[4]); say(" (largest asked "); say_dec((i64)g_w47_fu[5]);
      say("); read-only above 16 MB: of GPU-written memory (spans) "); say_dec((i64)g_w47_fr[0]); say(", from the RAM copy "); say_dec((i64)g_w47_fr[1]); say(", of them TRUNCATED to the 16 MB copy "); say_dec((i64)g_w47_fr[2]); say("; kept region high-water "); say_dec((i64)(g_nm_hw_top >> 20)); say(" of "); say_dec((i64)(C5_PERMR >> 20)); say(" MB; write-back deferred pieces "); say_dec((i64)g_nm_n[NM_WBDEF]); say(", LOST "); say_dec((i64)g_nm_n[NM_WBDEFOVF]); say(", back-pressure failed "); say_dec((i64)g_nm_n[NM_WBBPF]);
      say(", records dropped "); say_dec((i64)g_nm_n[NM_DROP]); say(", ranges beyond one write-back pass "); say_dec((i64)g_w47_emit_over); say("; VRAM "); if (hv) { say("usage "); say_dec((i64)(vu >> 20)); say(" MB budget "); say_dec((i64)(vb >> 20)); say(" MB"); } else say("n/a"); say("\n"); }
}

/* ---------------------------------------------------------------- w47 G-DIFF (--ngf-mem-gdiff, dev, OFF; user 10.64 / 10.65): set-up at ring creation.
   A shadow buffer (kept region size, VRAM) holds what each kept-region page held when it was last written back or put there by us; the renderer
   compares on the GPU and copies only changed pages; g_w47_gm (RAM, same size) mirrors the shadow so the drain can merge per word. */
static void w47_gd_setup(void) {
    if (g_w47_wks) w47_wk_setup();   /* w47 WWSKIP HOOK (one line, dev, OFF): STARTUP confirmation line when the C5 ring is created */
    if (g_w47_im) w47_im_setup();   /* w47 IMMUT HOOK (one line, --ngf-c5-immut, dev, OFF): pool buffer + STARTUP confirmation line when the C5 ring is created */
    if (!g_w47_gd) return;
    if (!g_w47_full) { g_w47_gd = 0; return; }
    u32 id = c5_new_id(); u8 *m = id ? (u8 *)malloc(C5_PERMR) : 0;
    if (m) { UdrBufferCreate bc = {id, UDR_BUF_STORAGE | UDR_BUF_TRANSFER | (g_n295_lv ? UDR_BUF_SYSPREF : 0), C5_PERMR}; c5_emit_rec(UDR_OP_BUFFER_CREATE, &bc, sizeof bc); }   /* n297: low-VRAM profile -> the G-DIFF shadow in system memory */
    if (!m || !udr_set_gdiff(g_nr_vk, g_c5_ring, id, C5_PERMR, (u32)NM_WBP_N)) {
        say("  w47 G-DIFF (--ngf-mem-gdiff): NOT ACTIVE - "); say(!id ? "no resource id" : !m ? "no memory for the mirror" : "renderer refused (host ring already made?)"); say("; write-back as without the option\n");
        if (m) free(m); g_w47_gd = 0; return; }
    g_w47_gm = m; g_w47_gdsh = id;
    if (g_w50_gsh) { g_w50_gsl = (u32 *)calloc((u64)(C5_PERMR >> 12), 4); if (g_w50_gsl) say("  w50 GDSHADOW (--ngf-mem-gdshadow, dev): ACTIVE - NGF's uploads into the kept region keep the G-DIFF shadow and mirror valid\n"); else { g_w50_gsh = 0; say("  w50 GDSHADOW: NOT ACTIVE - no memory\n"); } }
    say("  w47 G-DIFF (--ngf-mem-gdiff, dev, w47 G1 gd3 batched + stall line"); say(g_w47_gda ? " + ARENA --ngf-mem-gdiff-arena" : ""); say(g_w47_sp ? " + SPLIT --ngf-mem-wbsplit" : ""); say("): ACTIVE - write-back pieces are compared on the GPU with a shadow of their last write-back ("); say_dec((i64)(C5_PERMR >> 20));
    say(" MB VRAM shadow, same-size RAM mirror); only changed 4 KB pages are copied to the host and merged per word before the frame's completion values (as before); pages we wrote ourselves are copied whole once; no page protection, no on-access copies\n");
}
