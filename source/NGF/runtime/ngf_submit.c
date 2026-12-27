/* ngf_submit.c - NGF native submit / flip / report (v0.6.0, Ours). Split out of ngf_compare.c (w60_65, user requirement 28 Nov
   2026): no NGF function depends on the dev PM4 parity tool or its decoded data. This file reads NO command-buffer contents:
   at the game's sceGnmSubmitCommandBuffers it releases the NGF draw lists recorded for the submitted chunks (found by chunk
   address) and runs the dev CE submit check (payload addresses writeConstRam returned; data only). */
static void nsh_dc_class(u32 type, const u32 *w, u32 dw, int tr);   /* ngf_shader.c */
static void nsh_shape_ref(u32 tp, const u32 *w, u32 dw);   /* ngf_shader.c (C4c measurement) */
static u32 nsh_shape_canon(u32 type, const u32 *w, u32 dw); static u64 nsh_m(u64 h, u64 v);
static void nsh_sp_submit(NgfDraw *d, const u64 *nv, const NgfShCh *ch, u32 nch, u32 lost);   /* ngf_shader.c (C4c-2) */
static u64 g_n325_ck; static u32 g_n325_sk;   /* n325 UIORD (diagnostic) */
static void ngf_c5_submit(const NgfDraw *d, u32 n); static void c5_execute_part(void); static u32 g_w50_pex; static u32 g_w50_xsub; static u64 g_w50_xsubn, g_w50_nsubc, g_w50_nsubm;   /* n265 EXECSUB (--ngf-c5-execsub, dev, OFF): every game submit call's records are executed at its end - the IR order becomes [uploads S1][records S1][uploads S2][records S2]..., so memory uploaded at a later submission (spans / read-mirror pages, one copy per address) can never be read by an earlier submission's draws (w45 harness r1 / r3: DATA) */   /* n215 PROGEXEC (ngf_c5.c) */   /* ngf_c5.c (--ngf-c5-frame) */
static volatile u64 g_ns_rf[8], g_ns_rf_cyc;   /* C4a-3 submit resolution: refs, resolved, dump record gone, ref ring lapped, unwritten dword, unreadable payload, words differ from record-time memory, same */
static void ngf_rf_resolve(NgfDraw *d) {
    u64 t0 = __builtin_ia32_rdtsc(), head = __atomic_load_n(&g_ngf_rf_head, __ATOMIC_ACQUIRE);
    u64 nv[2] = {d->sv[0], d->sv[1]}; NgfShCh ch[32]; u32 nch = 0, chl = 0;   /* C4c-2: the draw's shape vectors with the submit-time CE words */
    for (u32 i = 0; i < d->nrf; i++) { u64 ix = d->rf - 1 + i; g_ns_rf[0]++;
        if (head - ix > NGF_RF_N) { g_ns_rf[3]++; continue; }
        NgfRef q = g_ngf_rf[ix & (NGF_RF_N - 1)]; NgfDRec *r = &g_ngf_dr[q.gseq & (NGF_DR_N - 1)];
        if (__atomic_load_n(&r->gseq, __ATOMIC_ACQUIRE) != q.gseq) { g_ns_rf[2]++; continue; }
        u64 seg0 = r->seg0; u32 nseg = r->nseg, rdw = r->dw;
        if (__atomic_load_n(&g_ngf_ds_head, __ATOMIC_RELAXED) - seg0 > NGF_DS_N) { g_ns_rf[2]++; continue; }
        u32 w[8], bad = 0, d0 = q.boff >> 2; u64 a8[8] = {0, 0, 0, 0, 0, 0, 0, 0};   /* C4b dev: the payload address of each dword */
        for (u32 t = 0; t < (q.dw & 0xFFu) && t < 8; t++) { u32 dd = d0 + t; w[t] = 0; if (dd >= rdw) { bad = 4; break; }
            const NgfDSeg *g = 0; for (u32 k = 0; k < nseg; k++) { const NgfDSeg *c = &g_ngf_ds[(seg0 + k) & (NGF_DS_N - 1)]; if (dd >= c->d0 && dd < c->d0 + c->n) { g = c; break; } }
            if (!g || !g->src) { bad = 4; break; } u64 a = g->src + 4ull * (dd - g->d0); if (!mem_ok(a, 4)) { bad = 5; break; } w[t] = *(const u32 *)a; a8[t] = a; }
        if (__atomic_load_n(&r->gseq, __ATOMIC_ACQUIRE) != q.gseq) { g_ns_rf[2]++; continue; }   /* replaced while reading */
        if (bad) { g_ns_rf[bad]++; continue; }
        g_ns_rf[1]++;
        if (q.mh) { u32 mh = 0; for (u32 t = 0; t < (q.dw & 0xFFu) && t < 8; t++) mh = (mh ^ w[t]) * 0x9E3779B1u; g_ns_rf[(mh | 1u) == q.mh ? 7 : 6]++; }
        (void)a8;
        nsh_dc_class(q.type & 0xFFFF, w, (q.dw & 0xFFu), 2); nsh_shape_ref(q.type, w, (q.dw & 0xFFu));
        if (d->sp && q.sc) { u32 tyt = (q.type & 0xFF) | ((q.js >> 16) & 3) << 8, sc2 = nsh_shape_canon(tyt, w, q.dw & 0xFFu), st = (q.js >> 8) & 1, j = q.js & 0xFF;   /* C4c-4: js bits 16-17 = the binding's shape relevance */
            if (sc2 != q.sc) { nv[st] += nsh_m(0x5348ull + j, sc2) - nsh_m(0x5348ull + j, q.sc);
                if (nch < 32) { NgfShCh *c = &ch[nch++]; c->st = (u8)st; c->j = (u8)j; c->pad = 0; c->type = tyt; c->dw = q.dw & 0xFFu; for (u32 t = 0; t < 8; t++) c->w[t] = t < c->dw ? w[t] : 0; } else chl = 1; } }
#if NGF_PM4_COMPARE
        if (q.dw >> 8) nc_xc_set(d->xc, (q.dw >> 8) - 1, w, q.dw & 0xFFu, a8);   /* C4b dev: the submit-time words replace the record-time ones */
#endif
    }
    if (nch || chl) nsh_sp_submit(d, nv, ch, nch, chl);
    g_ns_rf_cyc += __builtin_ia32_rdtsc() - t0;
}
static volatile u64 g_ns_dcbs, g_ns_nolist, g_ns_overflow, g_ns_pair[6], g_ns_pair_c0, g_ns_csub_full; static volatile u64 g_ns_csub_key[1 << 16]; static u32 g_ns_csub_flip[1 << 16];   /* ccb chunk -> flip of its latest submit */   /* C4a-3 pairing: draw's CE chunk == ccb[k] / none / ccb[j != k] / not in this submit / ccb[k] null */
static volatile u32 g_w50_rmnew = 1;   /* n218 RMIRPB: a new RMIR query serial is due (set per game submit call and after each PROGEXEC partial) */
static u32 g_w50_sp, g_w50_spwa, g_w50_spwb; static u64 g_w50_spt[32];   /* w50 SUBPROF (--ngf-diag-subprof, dev, OFF): rdtsc in ngf_on_submit parts: 0 tbsync, 1 pend flush, 2 list detach, 3 rf_resolve, 4 pair class, 5 ngf_c5_submit, 6 s2 / s4 submit + free, 7 calls */
#define W50_SP(k) if (g_w50_sp) { u64 t1_ = __builtin_ia32_rdtsc(); g_w50_spt[k] += t1_ - t0_; t0_ = t1_; }
static void (*volatile g_w50_pullnow_fn)(void);
static void (*volatile g_w50_dc_flush_fn)(void);   /* w50 DEFCOPY (set by --ngf-c5-defcopy; ngf_c5.c) */   /* w50 PULLNOW (set by --ngf-res-pull-now; ngf_res.c) */
static u64 g_w50_nlbig, g_w50_nlbigdw, g_w50_nlrep, g_w50_nla[1024];   /* w50 NOLIST */
static void ngf_on_submit(u32 count, void **dcb, u32 *dsz, void **ccb, u32 *csz) {
    g_w50_nsubc++; if (count > 1) g_w50_nsubm++;   /* n265: game submit calls (with more than one chunk) */
    if (g_ngf_hiqos >= 2) { static int once_; if (!once_) { once_ = 1; int np_ = plat_thread_on_pcores(GetCurrentThread()); say("  n221 HIQOS: submitting thread on "); say_dec(np_); say(" performance-core processors\n"); } }   /* n221 HIQOS 2 (dev, OFF) */
    if (g_w50_spwb) g_w50_sp = g_ngf_flips >= g_w50_spwa && g_ngf_flips < g_w50_spwb;   /* n221 SUBPROF window (--ngf-diag-subprof-win A:B) */
    u64 t0_ = g_w50_sp ? __builtin_ia32_rdtsc() : 0; if (g_w50_sp) g_w50_spt[7]++;
    if (!g_ngf_on || !dcb || !dsz) return;
    __atomic_store_n(&g_w50_rmnew, 1, __ATOMIC_RELEASE);   /* n218 RMIRPB */
    w50_dr_drain();   /* w50 DEFREC: every logged probe call replayed (no-op when off) */
    if (g_w50_dc_flush_fn) g_w50_dc_flush_fn();   /* w50 DEFCOPY: queued record-time copies into the IR before this submission's records */
    u64 t_nfl = g_ngf_flog ? plat_ticks() : 0;   /* w46_m9 (--ngf-flog, dev): NGF submit handling time */
    if (g_nr_tbsync) ngf_res_submit_sync();   /* registry keys of surfaces re-based since the last sync, before this submit's lookups */
        W50_SP(0);
    for (u32 k = 0; k < count; k++) {
        if (!dcb[k] || !dsz[k]) continue;
        g_ns_dcbs++;
        { u32 nc_ = __atomic_load_n(&g_ngf_ncb, __ATOMIC_ACQUIRE);   /* draws of a finished cb still pending (its last draws near the end of the chunk) */
          for (u32 q = 0; q < nc_; q++) { NgfCb *c = &g_ngf_cb[q]; if (c->st.npend && c->key) { u64 nb = *(const u64 *)c->key; if (nb == (u64)dcb[k]) ngf_pend_flush(c, nb); } } }
        W50_SP(1);
        NgfList *L = ngf_list_detach((u64)dcb[k]);   /* the list of draws recorded while the cb object pointed at this chunk */
        if (g_ngf_c5_probeps) { static volatile u32 s_ps; u32 np_ = 0; if (L) for (u32 i = 0; i < L->n; i++) if (L->d[i].xi && w50_xi_probe(L->d[i].xi)) np_++;   /* w50 PSCHUNK (dev): submissions of chunks with the probed PS's draws / of chunks seen with them before */
            static u64 s_ck[64]; static u32 s_nck; int seen = 0; for (u32 q = 0; q < s_nck; q++) if (s_ck[q] == (u64)dcb[k]) seen = 1;
            if (np_ && !seen && s_nck < 64) { s_ck[s_nck++] = (u64)dcb[k]; seen = 1; }
            if (seen && w50_probe_on() && s_ps++ < 300) { char t_[20]; say("  w50 PSCHUNK submit flip "); say_dec((i64)g_ngf_flips); say(" chunk 0x"); nsh_hex16(t_, (u64)dcb[k]); say(t_ + 4); say(" dwords "); say_dec(dsz[k]); say(L ? " list draws " : " NO LIST"); if (L) say_dec(L->n); say(" probed draws "); say_dec(np_); say("\n"); } }
        if (g_w50_cr && w50_cr_submit((u64)dcb[k], dsz[k], L != 0)) {   /* w50 CBREPLAY (dev, OFF): a re-submitted chunk without a new recording -> its logged calls made again */
            NgfCb *rc = ngf_get(g_w50_cr_lastfk); if (rc && rc->st.npend && rc->key) ngf_pend_flush(rc, (u64)dcb[k]);
            L = ngf_list_detach((u64)dcb[k]); }
        w50_ev(30, (L ? L->n : 0) | (u64)k << 32, (u64)dcb[k]);   /* w50 TIMELINE: draws of submitted chunk k (a = draws | k << 32, b = chunk) */
        if (!L) { g_ns_nolist++; if (dsz[k] > 64) { g_w50_nlbig++; g_w50_nlbigdw += dsz[k];   /* w50 NOLIST (diag, always on: counters only): a chunk with commands but no recorded draw list */
                u32 h_ = (u32)(((u64)dcb[k] >> 4) * 2654435761u) & 1023; if (g_w50_nla[h_] == (u64)dcb[k]) g_w50_nlrep++; else g_w50_nla[h_] = (u64)dcb[k]; } }
        else if (L->over) g_ns_overflow += L->over;
        W50_SP(2);
        if (g_ngf_desc && L) for (u32 i = 0; i < L->n; i++) if (L->d[i].nrf) ngf_rf_resolve((NgfDraw *)&L->d[i]);   /* C4a-3: CE-backed words from the final payloads */
        W50_SP(3);
        if (g_ngf_desc && L) for (u32 i = 0; i < L->n; i++) { const NgfDraw *d = &L->d[i]; int cls; if (d->kind >= 4) continue;   /* C4a-3: the CE chunk submitted with this draw chunk (C5 dispatch records: not draws) */
            if (!ccb || !ccb[k]) cls = 4; else if (!d->cc) cls = 1; else if (d->cc == (u64)ccb[k]) { cls = 0; if (!d->cen) g_ns_pair_c0++; }
            else { cls = 3; for (u32 j = 0; j < count; j++) if (j != k && ccb[j] && (u64)ccb[j] == d->cc) { cls = 2; break; }
                if (cls == 3) { int h = ngf_ce_slot(g_ns_csub_key, d->cc, 0); if (h >= 0 && g_ns_csub_flip[h] >= d->cen) cls = 5; } }
            g_ns_pair[cls]++; }
        W50_SP(4);
#if NGF_PM4_COMPARE
        nc_compare_dcb(dcb[k], dsz[k], L);   /* dev parity only */
        if (g_ngf_desc) nc_xc_push((u64)dcb[k], L);   /* C4b dev: this dcb's per-draw descriptor sets, for E6's turn */
#endif
        g_n325_ck = (u64)dcb[k]; g_n325_sk = (u32)(g_w50_nsubc << 8) | (k & 255u);   /* n325 UIORD (diagnostic): the chunk and the submit call / index the next records come from */
        if (L && g_ngf_c5_frame) ngf_c5_submit(L->d, L->n);   /* C5: the execution records in submission order */
        W50_SP(5);
        if (g_ngf_sync_log) s2_submit((u64)dcb[k]);   /* w46 S2 (dev): sync records of this chunk get their submission serial */
        if (g_ngf_s4) s4_submit((u64)dcb[k]);   /* w46 M11 (dev) */
        if (g_w50_el && g_ngf_s4) { u32 ser_ = s4_chunk_ser((u64)dcb[k]); if (ser_ && (!PF_LBL() || pf_lbl_take((u64)dcb[k]))) w50_el_note(ser_); }   /* w50 EARLYLBL: a split point after this chunk's records */
        u32 L_n_ = L ? L->n : 0;
        if (L) ngf_list_free(L);
        W50_SP(6);
        if (g_w50_pex && g_ngf_s3 && k + 1 < count) { static u32 s_pacc; s_pacc += L_n_; if (s_pacc >= g_w50_pex) { c5_execute_part(); s_pacc = 0; } }   /* n215 PROGEXEC (dev, OFF): records executed while the game is still in its submit */
        if (g_w50_dcbx && g_ngf_s3 && k + 1 < count) { static u32 s_acc; s_acc += L_n_;   /* w50 DCBX: N > 1 = execute once N draws have accumulated (GPU starts while later buffers are handled) */
            if (g_w50_dcbx <= 1 || s_acc >= g_w50_dcbx) { s3_submit(); g_w50_dcbx_n++; s_acc = 0; } }   /* w50 DCBX (dev, OFF): execute this buffer now (the last one: the normal path) */
    }
    if (g_ngf_desc && ccb) { u32 fl = (u32)g_ngf_flips + 1; for (u32 j = 0; j < count; j++) if (ccb[j]) { int h = ngf_ce_slot(g_ns_csub_key, (u64)ccb[j], 1); if (h < 0) g_ns_csub_full++; else g_ns_csub_flip[h] = fl; } }
    if (g_w50_xsub && g_ngf_s3 && g_ngf_c5_frame) { c5_execute_part(); g_w50_xsubn++; }   /* n265 EXECSUB */
    if (g_w50_pullnow_fn) g_w50_pullnow_fn();   /* w50 PULLNOW (--ngf-res-pull-now, dev, OFF) */
    if (t_nfl) __atomic_add_fetch(&g_nfl_sub_t, plat_ticks() - t_nfl, __ATOMIC_RELAXED);
}
static void ngf_flip(void) {
    u64 f = ++g_ngf_flips; w50_cr_age();   /* w50 CBREPLAY */
    if (g_ngf_budget_log && f % g_ngf_budget_log == 0) nr_budget_log(f);   /* w46 M6 (dev, log only) */
    if (f % 30 == 0) ngf_age();
#if NGF_PM4_COMPARE
    nc_flip(f);
#endif
}
static void ngf_report(void) {
    if (!g_ngf_shadow || !g_ngf_on) return;
    u64 fl = g_ngf_flips ? g_ngf_flips : 1, calls = 0;
    for (int k = 0; k < NGF_NENT; k++) calls += g_ngf_calls[k];
    say("NGF shadow (M-B): entries installed "); say_dec(g_ngf_ninst); say(", refused "); say_dec(g_ngf_refused); say(" (of 48); command-buffer objects "); say_dec(g_ngf_ncb);
    say(" (table full "); say_dec((i64)g_ngf_cbfull); say(")\n");
    say("    calls handled "); say_dec((i64)calls); say(" in "); say_dec((i64)g_ngf_flips); say(" flips; by entry (calls, sorted):");
    { u8 dn[NGF_NENT]; for (int k = 0; k < NGF_NENT; k++) dn[k] = 0;
      for (int r = 0; r < NGF_NENT; r++) { int b = -1; for (int k = 0; k < NGF_NENT; k++) if (!dn[k] && (b < 0 || g_ngf_calls[k] > g_ngf_calls[b])) b = k;
          if (b < 0) break; dn[b] = 1; say(r % 3 ? "   " : "\n      "); say_hex(g_ngf_ent[b].va); say(" "); say(g_ngf_ent[b].name); say(g_ngf_inst_ok[b] ? ": " : " (not installed): "); say_dec((i64)g_ngf_calls[b]); } }
    say("\n    draws recorded "); say_dec((i64)g_ngf_draws_total); say(" (recorded, never submitted, aged out after "); say_dec(NGF_AGE_FLIPS); say(" flips: "); say_dec((i64)g_ngf_aged_draws); say(" draws in "); say_dec((i64)g_ngf_aged_lists);
    say(" lists; list overflow "); say_dec((i64)g_ns_overflow); say(", no list space "); say_dec((i64)g_ngf_nolist); say(", no draw space "); say_dec((i64)g_ngf_nodraws);
    if (g_ngf_desc) { u64 t = g_ns_pair[0] + g_ns_pair[1] + g_ns_pair[2] + g_ns_pair[3] + g_ns_pair[4] + g_ns_pair[5];
        say("); C4a-3 draw / CE chunk pairing at submit (draw's CE chunk = the chunk of the dump backing its first CE-page table read, by address): == ccb[k] "); say_dec((i64)g_ns_pair[0]); say(" ("); feas_pct(g_ns_pair[0], t);
        say(", of them before the chunk's first dump "); say_dec((i64)g_ns_pair_c0); say("), no CE chunk "); say_dec((i64)g_ns_pair[1]); say(", == another ccb of the same submit "); say_dec((i64)g_ns_pair[2]);
        say(", submitted in an EARLIER submit (after the dump) "); say_dec((i64)g_ns_pair[5]); say(", not yet submitted "); say_dec((i64)g_ns_pair[3]); say(", chunk map full "); say_dec((i64)g_ns_csub_full); say(", submit without ccb "); say_dec((i64)g_ns_pair[4]); say("\n    ");
        say("C4a-3 submit resolution of CE-backed bindings: draws with refs "); say_dec((i64)g_ngf_rf_draws); say(", refs "); say_dec((i64)g_ns_rf[0]); say(": resolved "); say_dec((i64)g_ns_rf[1]); say(" ("); feas_pct(g_ns_rf[1], g_ns_rf[0]);
        say("), dump record gone "); say_dec((i64)g_ns_rf[2]); say(", ref ring lapped "); say_dec((i64)g_ns_rf[3]); say(", dword never written "); say_dec((i64)g_ns_rf[4]); say(", payload unreadable "); say_dec((i64)g_ns_rf[5]);
        say("; vs what game memory held at record time: differ "); say_dec((i64)g_ns_rf[6]); say(", same "); say_dec((i64)g_ns_rf[7]); say("; dumps > 64 runs (no record) "); say_dec((i64)g_ngf_dr_long); say(", refs over 32 per draw "); say_dec((i64)g_ngf_rf_over);
        { u64 fl = g_ngf_flips ? g_ngf_flips : 1, cps = g_ngf_cps ? g_ngf_cps : 1; say("; CPU at submit "); say_dec((i64)(g_ns_rf_cyc * 1000000ull / cps / fl)); say(" us / flip"); }
        say("\n    "); }
    say("); w50 NOLIST: chunks without a draw list but > 64 dwords "); say_dec((i64)g_w50_nlbig); say(" ("); say_dec((i64)(g_w50_nlbigdw >> 10)); say(" K dwords), the same chunk address submitted again "); say_dec((i64)g_w50_nlrep);
    say("); draw buffers submitted "); say_dec((i64)g_ns_dcbs); say(": with an NGF list "); say_dec((i64)(g_ns_dcbs - g_ns_nolist)); say(", without "); say_dec((i64)g_ns_nolist); say("\n");
#if NGF_PM4_COMPARE
    say("    (dev PM4 parity) of the buffers without a list: with PM4 draws (unmatched submits) "); say_dec((i64)g_nc_unmatched); say(", without draws "); say_dec((i64)g_nc_empty); say("; unreadable "); say_dec((i64)g_nc_badmem); say("\n");
#endif
    say("    draw entries: drawIndexOffset "); say_dec((i64)g_ngf_kind_n[0]); say(", drawIndex "); say_dec((i64)g_ngf_kind_n[1]); say(", drawIndexAuto "); say_dec((i64)g_ngf_kind_n[2]); say(" (atomic counters; recorded total above must equal their sum + nothing lost); chunk-end draws held back "); say_dec((i64)g_ngf_pend_n); say(": attached to the NEW chunk "); say_dec((i64)g_ngf_pend_new); say(", to the old one "); say_dec((i64)g_ngf_pend_old); say(", pending full "); say_dec((i64)g_ngf_pend_full); say("\n");
#if NGF_PM4_COMPARE
    nc_report();
#endif
    u64 tk = g_ngf_ticks, hz = plat_ticks_per_sec(); if (!hz) hz = 1;
    ngf_prof_report((u32)fl); w50_cr_report();
    say("    recorder overhead: "); say_dec((i64)(tk * 1000000ull / hz / fl)); say(" us per flip on average inside the NGF handlers ("); say_dec((i64)(tk * 1000000000ull / hz / (calls ? calls : 1)));
    say(" ns per call; "); say_dec((i64)(tk * 1000ull / hz)); say(" ms in all); sync entries (first distinct address:value):");
    for (int w = 0; w < 4; w++) { say("\n      "); say(g_ngf_sync_name[w]); say(":"); for (u32 i = 0; i < g_ngf_sync[w].n; i++) { say(" "); say_hex(g_ngf_sync[w].addr[i]); say(":"); say_hex(g_ngf_sync[w].val[i]); } }
    say("\n    generateFetchShader: "); say_dec((i64)g_ngf_fetch_n); say(" calls, distinct info structs (first 16) "); say_dec((i64)g_ngf_fetch_distinct); say(", last "); say_hex(g_ngf_fetch_last);
    say("\n    user-data slots lost (more than 16 registers per stage) "); say_dec((i64)g_ngf_ud_lost); say(", bad stage index "); say_dec((i64)g_ngf_badstage); say("\n"); ngf_tess_report();
}
