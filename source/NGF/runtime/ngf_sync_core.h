/* ngf_sync_core.h - w46 milestone 3 (NGF_ONLY_PLAN M11 = P2 S4 write mode; P2_DESIGN 2.3 / 2.4 / 2.5, ruling s10.1). Development, used
   only under --ngf-s4 (default OFF). CLASS A (genuine NGF: the native completion path of v0.6.0).
   Pure C: no game, Vulkan, E6 or PM4 dependency. The game glue (ngf_s4.c) and the host test (tests\sync_order_host_test.c) include it;
   the caller defines u8 / u32 / u64 / i64 first and provides the callbacks in ScCb.
   What it does (all from the graphics-API arguments taken at the game's library call; no command words are read):
     records  LABEL (writeAtEndOfPipe: sel 1 = low 32 bits of the immediate, 2 = 64-bit immediate, 3 / 4 = clock at completion;
              writeAtEndOfShader: 32-bit), DATA (writeData: the dwords are copied from the call's source at the call), WAIT (waitOnAddress),
              BARRIER, FLIP (the flip call: display index + argument);
     submit   records of a submitted chunk get its submission serial; a flip record is submitted at its call;
     mark     the execution of everything submitted so far signals NGF timeline value mk (udr marker / timeline value);
     complete one completion thread, per completed value v in order (P2_DESIGN 2.4):
              1. write-back pieces with tag <= v (P1d; callback wb_upto - P1 INTERFACE REQUEST in ngf_s4.c),
              2. v's LABEL / DATA records in submission order, then record order (CLOCK = the native clock at this moment),
              3. v's FLIP records (display state + flip event, callback flip),
              never before done() >= v (re-checked before every write: counter early, 0 by construction);
     waits    a WAIT whose address has no NGF producer (the CPU writes it) is evaluated on host memory before the dependent work is
              executed: bounded host wait; a timeout is a counted VALIDATION FAILURE (ruling s10.1), never silent;
     bounds   fixed record ring + payload ring; a full ring waits (bounded) for the completion thread; a timeout drops the record and is
              a counted validation failure; frames in flight: the flip call waits while more than nmax flips are incomplete.
   Shutdown: sc_shutdown waits (bounded) for in-flight work, then stops the thread; records still pending are counted, never written later. */
enum { SC_REC_N = 1u << 16, SC_PAY_N = 4u << 20, SC_PT_N = 1u << 18, SC_SORT_N = 8192 };
enum { SC_LABEL_EOP = 1, SC_LABEL_EOS, SC_DATA, SC_WAIT, SC_BARRIER, SC_FLIP, SC_KN };   /* = S2_* kinds (ngf_s0.c) */
enum { SCS_FREE, SCS_REC, SCS_SUB, SCS_MK, SCS_DONE, SCS_DROP, SCS_SKIP, SCS_EMK };   /* SCS_EMK: w50 EARLYLBL - completes with an early tag (mk), not with the frame's marker */
typedef struct {
    u32 (*done)(void *u);                                   /* completed NGF timeline value (udr_marker_done) */
    int (*wb_upto)(void *u, u32 v);                         /* 1 = every write-back piece tagged <= v is in game memory */
    int (*mem_ok)(void *u, u64 a, u32 n);                   /* the label / data address is mapped game memory */
    void (*write)(void *u, u64 a, const void *p, u32 n);   /* store into game memory */
    u64 (*clock)(void *u);                                  /* native game clock (CLOCK labels) */
    void (*flip)(void *u, u32 idx, u64 arg);                /* display state + flip event of a completed flip */
    u64 (*ticks)(void *u); u64 tps;                         /* time source, ticks per second */
    void (*sleep_ms)(void *u, u32 ms);
    void (*log)(void *u, const char *s);
    void *u;
    u32 (*early_done)(void *u);                             /* w50 EARLYLBL (dev): last completed early tag (0 / none: off) */
    int (*early_wb)(void *u, u32 et);                       /* w50 EARLYLBL level 3: 1 = the write-back emitted at the splits <= et is in game memory */
} ScCb;
typedef struct { u64 addr, val, chunk, t_call, t_sub, pabs; u32 kind, sel, mask, ref, n, st, ser, mk, age, fl; } ScRec;   /* pabs: payload start (monotonic byte position) */
typedef struct {
    ScCb cb; ScRec *r; u8 *pay; u64 *pta;                   /* records, payload ring, producer-address table (NGF-written addresses) */
    volatile u32 lk, run, stop; u32 h, lo, ser, mk_last, flips_rec, flips_done, nmax, age_now;
    u64 ph, pt;                                             /* payload head / tail (bytes, monotonic) */
    u32 wait_ms, ring_ms;                                   /* bounded waits (WAIT targets, full rings / frames in flight) */
    u64 n_rec[SC_KN], n_wr[SC_KN], n_early, n_skip_unmapped, n_drop_nosub, n_ring_full, n_ring_fail, n_pay_full, n_pay_fail;
    u64 n_wb_stall, wb_stall_max_ms, n_mk_nonmono, n_wait_gate, n_wait_ok, n_wait_waited, n_wait_fail, n_wait_prod, n_flip_wait, n_flip_fail;
    u64 n_pending_shutdown, lat_max, lat_sum, lat_n, hw_live, hw_pay, n_pt_full, n_steps, n_vals, n_sort_split;
    u64 t_wb_stall, t_wait, t_flip_wait, t_wb_open; volatile u32 exiting; u64 n_flip_exit;   /* w46_m9_3: program exit begun (e5_finish) / flip waits ended by it */                  /* w46_m9 (read by --ngf-flog): summed host wait ticks - labels held for write-back,
                                                               waitOnAddress host waits, flip call waiting on frames in flight (atomic adds) */
    u64 n_emk, n_ewr, n_eheld, n_ewbw;                              /* w50 EARLYLBL: records marked early, written early, early steps held behind an older frame value */
    u32 supersede; u64 n_rearm, n_super, n_super_fix; const ScRec *volatile storing;   /* n467: storing = the label record whose store is in progress (set and tested under the lock) */
                               /* n466 SUPERSEDE (agent GROUND, dev, OFF): see sc_superseded */
    u32 prodchk; u64 n_wait_prodcpu;                                /* audit w9 PRODCHK (dev, OFF): waits on an NGF-produced address with no producer pending -> host-checked */
    u32 *sidx, *scnt, *sord;                                /* completion-thread scratch (counting sort by submission serial) */
} ScCore;
static void sc_lock(ScCore *c) { while (__atomic_exchange_n(&c->lk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
/* REGRESSION GUARD LBL: lights wrong after a camera cut. Cause: older completion label delivered after the game re-armed it. Fixed: n466/n467. Check beth_cut,lodge_cut before changing this (guards.py). */
static void sc_unlock(ScCore *c) { __atomic_store_n(&c->lk, 0, __ATOMIC_RELEASE); }
static int sc_superseded(ScCore *c, const ScRec *q);   /* n466 */
static u64 sc_ms(ScCore *c, u64 t0) { u64 t = c->cb.ticks(c->cb.u); return c->cb.tps ? (t - t0) * 1000 / c->cb.tps : 0; }
static u32 sc_pt_slot(ScCore *c, u64 a) { u32 h = (u32)(((a >> 2) * 0x9E3779B97F4A7C15ull) >> 46), i;   /* SC_PT_N = 2^18 */
    for (i = 0; i < SC_PT_N; i++, h = (h + 1) & (SC_PT_N - 1)) if (!c->pta[h] || c->pta[h] == a) return h; return ~0u; }
static int sc_cmp(u32 f, u32 v, u32 ref) { switch (f & 7) { case 0: return 1; case 1: return v < ref; case 2: return v <= ref; case 3: return v == ref; case 4: return v != ref; case 5: return v >= ref; case 6: return v > ref; } return 0; }
/* setup: all memory is supplied by the caller (calloc'ed: r SC_REC_N, pay SC_PAY_N, pta SC_PT_N u64, scr 3 * SC_SORT_N u32) */
static void sc_init(ScCore *c, const ScCb *cb, ScRec *r, u8 *pay, u64 *pta, u32 *scr, u32 nmax, u32 wait_ms, u32 ring_ms) {
    u8 *z = (u8 *)c; for (u64 i = 0; i < sizeof *c; i++) z[i] = 0;
    c->cb = *cb; c->r = r; c->pay = pay; c->pta = pta; c->sidx = scr; c->scnt = scr + SC_SORT_N; c->sord = scr + 2 * SC_SORT_N;
    c->nmax = nmax ? nmax : 1; c->wait_ms = wait_ms; c->ring_ms = ring_ms;
    __atomic_store_n(&c->run, 1, __ATOMIC_RELEASE);
}
/* producer: one record at the library call (game threads). src = writeData's source (n dwords), copied now. 0 = dropped (counted). */
/* REGRESSION GUARD LBL: lights wrong after a camera cut. Cause: older completion label delivered after the game re-armed it. Fixed: n466/n467. Check beth_cut,lodge_cut before changing this (guards.py). */
static int sc_rec(ScCore *c, u32 kind, u64 chunk, u64 addr, u64 val, u32 sel, u32 mask, u32 ref, u32 n, const void *src) {
    if (!__atomic_load_n(&c->run, __ATOMIC_ACQUIRE) || __atomic_load_n(&c->stop, __ATOMIC_ACQUIRE)) return 0;
    u32 pb = kind == SC_DATA && src ? n * 4 : 0; u64 t0 = 0; int waited = 0;
    u32 rearm = 0, rnb = 0; u64 rcur = 0; const ScRec *rfix = 0;   /* n466 SUPERSEDE: the label does not hold this value at the call = the game has re-armed it on the CPU (LabelMarkBusy) since any earlier signal of the same value */
    if (c->supersede && (kind == SC_LABEL_EOP || kind == SC_LABEL_EOS) && addr && !(kind == SC_LABEL_EOP && (sel == 3 || sel == 4))) { u32 nb_ = kind == SC_LABEL_EOS ? 4 : sel == 1 ? 4 : 8;
        if (c->cb.mem_ok(c->cb.u, addr, nb_)) { rnb = nb_; rcur = nb_ == 8 ? *(volatile const u64 *)addr : *(volatile const u32 *)addr; rearm = nb_ == 8 ? rcur != val : (u32)rcur != (u32)val; } }
    for (;;) {
        sc_lock(c);
        int rfull = c->h - c->lo >= SC_REC_N, pfull = pb && (pb > SC_PAY_N / 4 || c->ph + pb - c->pt > SC_PAY_N);
        if (!rfull && !pfull) break;
        sc_unlock(c);
        if (pb > SC_PAY_N / 4) { c->n_pay_fail++; return 0; }   /* larger than a quarter of the ring: never fits safely */
        if (!waited) { waited = 1; t0 = c->cb.ticks(c->cb.u); if (rfull) c->n_ring_full++; else c->n_pay_full++; }
        if (sc_ms(c, t0) > c->ring_ms) { if (rfull) c->n_ring_fail++; else c->n_pay_fail++; return 0; }   /* VALIDATION FAILURE: record lost */
        c->cb.sleep_ms(c->cb.u, 1);
    }
    ScRec *q = &c->r[c->h % SC_REC_N];
    q->kind = kind; q->chunk = chunk; q->addr = addr; q->val = val; q->sel = sel; q->mask = mask; q->ref = ref; q->n = n; q->ser = 0; q->mk = 0;
    q->t_call = c->cb.ticks(c->cb.u); q->t_sub = 0; q->age = c->age_now; q->pabs = c->ph; q->fl = 0;
    if (rearm) { q->fl = 2; c->n_rearm++;   /* n466 (fl bit 0 is used by WAIT records only) */
        /* n467: mark every older pending signal of the same label and value NOW (bit 2), under the lock the store tests it under; one whose store is already running is repaired below */
        for (u32 i = c->lo; i != c->h; i++) { ScRec *p = &c->r[i % SC_REC_N];
            if (p->addr == addr && p->kind == kind && p->sel == sel && p->val == val && (p->st == SCS_REC || p->st == SCS_SUB || p->st == SCS_MK || p->st == SCS_EMK)) { p->fl |= 4; if (c->storing == p) rfix = p; } } }
    if (pb) { u64 o = c->ph; if (o % SC_PAY_N + pb > SC_PAY_N) o += SC_PAY_N - o % SC_PAY_N;   /* no wrap inside one payload */
        if (o + pb - c->pt > SC_PAY_N) { sc_unlock(c); c->n_pay_fail++; return 0; }
        const u8 *s = (const u8 *)src; u8 *d = c->pay + o % SC_PAY_N; for (u32 i = 0; i < pb; i++) d[i] = s[i];
        q->pabs = o; c->ph = o + pb; if (c->ph - c->pt > c->hw_pay) c->hw_pay = c->ph - c->pt; }
    else q->n = kind == SC_DATA ? 0 : n;   /* writeData without a readable source: nothing to copy (counted as unmapped at completion) */
    if ((kind == SC_LABEL_EOP || kind == SC_LABEL_EOS || kind == SC_DATA) && addr) { u32 s = sc_pt_slot(c, addr); if (s == ~0u) c->n_pt_full++; else c->pta[s] = addr; }
    q->st = kind == SC_FLIP ? SCS_SUB : SCS_REC; if (kind == SC_FLIP) { q->ser = ++c->ser; q->t_sub = q->t_call; c->flips_rec++; }
    if (kind < SC_KN) c->n_rec[kind]++;
    c->h++; if (c->h - c->lo > c->hw_live) c->hw_live = c->h - c->lo;
    sc_unlock(c);
    if (rfix) {   /* n467: that older store passed its test before this call and may land after the game's re-arm: wait for it, then put the game's own value back (= the store came first) */
        while (__atomic_load_n(&c->storing, __ATOMIC_ACQUIRE) == rfix) __builtin_ia32_pause();
        if ((rnb == 8 ? *(volatile const u64 *)addr : (u64)*(volatile const u32 *)addr) == (rnb == 8 ? val : (u64)(u32)val)) { c->cb.write(c->cb.u, addr, &rcur, rnb); c->n_super_fix++; } }
    return 1;
}
/* the game submitted chunk (ngf_on_submit order); also ages out records whose chunk was never submitted (age = flips) */
static void sc_submit(ScCore *c, u64 chunk) {
    sc_lock(c); u32 s = ++c->ser; u64 t = c->cb.ticks(c->cb.u);
    for (u32 i = c->lo; i != c->h; i++) { ScRec *q = &c->r[i % SC_REC_N];
        if (q->st == SCS_REC && q->chunk == chunk) { q->st = SCS_SUB; q->ser = s; q->t_sub = t; }
        else if (q->st == SCS_REC && c->age_now - q->age > 120) { q->st = SCS_DROP; c->n_drop_nosub++; } }
    sc_unlock(c);
}
static void sc_tick_flip(ScCore *c) { __atomic_add_fetch(&c->age_now, 1, __ATOMIC_RELAXED); }
/* everything submitted so far executes in NGF's submission with timeline value mk (called right after that submission is queued) */
static void sc_mark(ScCore *c, u32 mk) {
    sc_lock(c);
    if (!mk || (c->mk_last && (int)(mk - c->mk_last) <= 0)) c->n_mk_nonmono++;   /* a value is used for one execution only (0 = "nothing completed") */
    else { for (u32 i = c->lo; i != c->h; i++) { ScRec *q = &c->r[i % SC_REC_N]; if (q->st == SCS_SUB) { q->st = SCS_MK; q->mk = mk; } } c->mk_last = mk; }
    sc_unlock(c);
}
/* w50 EARLYLBL: the LABEL / DATA records of chunks submitted with serial <= ser complete with early tag et (the GPU work recorded before
   the split point that ends the submission carrying et); flips, waits and barriers keep the frame's marker */
static void sc_mark_early(ScCore *c, u32 et, u32 ser) {
    sc_lock(c);
    for (u32 i = c->lo; i != c->h; i++) { ScRec *q = &c->r[i % SC_REC_N];
        if (q->st == SCS_SUB && (int)(q->ser - ser) <= 0 && (q->kind == SC_LABEL_EOP || q->kind == SC_LABEL_EOS || q->kind == SC_DATA)) { q->st = SCS_EMK; q->mk = et; c->n_emk++; } }
    sc_unlock(c);
}
/* completion thread: early records whose tag has completed and that no record submitted before them still waits for (SCS_MK), in (serial, record) order */
/* REGRESSION GUARD LBL: lights wrong after a camera cut. Cause: older completion label delivered after the game re-armed it. Fixed: n466/n467. Check beth_cut,lodge_cut before changing this (guards.py). */
static void sc_step_early(ScCore *c) {
    if (!c->cb.early_done) return;
    u32 d = c->cb.early_done(c->cb.u), n = 0;
    sc_lock(c);
    u32 smk = 0; int anymk = 0;   /* the oldest submission serial still waiting for its frame's marker: an early record after it waits (submission order) */
    for (u32 i = c->lo; i != c->h; i++) { const ScRec *q = &c->r[i % SC_REC_N]; if (q->st == SCS_MK && q->kind != SC_WAIT && q->kind != SC_BARRIER && (!anymk || (int)(q->ser - smk) < 0)) { smk = q->ser; anymk = 1; } }   /* (waits / barriers write nothing) */
    int held = 0;
    for (u32 i = c->lo; i != c->h && n < SC_SORT_N; i++) { const ScRec *q = &c->r[i % SC_REC_N]; if (q->st != SCS_EMK || (int)(q->mk - d) > 0) continue;
        if (anymk && (int)(q->ser - smk) > 0) { held = 1; continue; } c->sidx[n++] = i; }
    if (held) c->n_eheld++;
    sc_unlock(c);
    if (!n) return;
    if (c->cb.early_wb) { u32 emax = 0; for (u32 k = 0; k < n; k++) { u32 m_ = c->r[c->sidx[k] % SC_REC_N].mk; if ((int)(m_ - emax) > 0) emax = m_; }
        if (!c->cb.early_wb(c->cb.u, emax)) { c->n_ewbw++; return; } }   /* the segment's write-back first (next step retries) */
    for (u32 a = 1; a < n; a++) for (u32 b = a; b > 0 && (int)(c->r[c->sidx[b - 1] % SC_REC_N].ser - c->r[c->sidx[b] % SC_REC_N].ser) > 0; b--) { u32 t = c->sidx[b]; c->sidx[b] = c->sidx[b - 1]; c->sidx[b - 1] = t; }
    __atomic_thread_fence(__ATOMIC_RELEASE);
    for (u32 k = 0; k < n; k++) { const ScRec *q = &c->r[c->sidx[k] % SC_REC_N];
        u32 nb = q->kind == SC_DATA ? q->n * 4 : q->kind == SC_LABEL_EOS ? 4 : q->sel == 1 ? 4 : 8;
        if (!q->addr || !nb || !c->cb.mem_ok(c->cb.u, q->addr, nb)) { c->n_skip_unmapped++; continue; }
        if (q->kind == SC_DATA) c->cb.write(c->cb.u, q->addr, c->pay + q->pabs % SC_PAY_N, nb);
        else if (sc_superseded(c, q)) continue;   /* n466 */
        else { u64 v64 = q->kind == SC_LABEL_EOP && (q->sel == 3 || q->sel == 4) ? c->cb.clock(c->cb.u) : q->val; c->cb.write(c->cb.u, q->addr, &v64, nb); __atomic_store_n(&c->storing, (const ScRec *)0, __ATOMIC_RELEASE); }
        c->n_wr[q->kind]++; c->n_ewr++; }
    sc_lock(c);
    for (u32 k = 0; k < n; k++) c->r[c->sidx[k] % SC_REC_N].st = SCS_DONE;
    while (c->lo != c->h) { const ScRec *q = &c->r[c->lo % SC_REC_N]; if (q->st != SCS_DONE && q->st != SCS_DROP && q->st != SCS_SKIP) break;
        if (q->kind == SC_DATA && q->n) { u64 e = q->pabs + (u64)q->n * 4; if (e > c->pt) c->pt = e; } c->lo++; }
    if (c->lo == c->h) c->pt = c->ph;
    sc_unlock(c);
}
/* before NGF executes the submitted work: WAITs on addresses without an NGF producer (CPU-written) are checked on host memory; bounded wait
   (ruling s10.1 option A). Runs on the submitting thread, holds no lock while it waits. Returns the number of timeouts (validation failures). */
static u32 sc_exec_gate(ScCore *c) {
    u32 fails = 0;
    for (;;) {
        u64 a = 0; u32 m = 0, f = 0, ref = 0, idx = 0; int found = 0;
        sc_lock(c);
        for (u32 i = c->lo; i != c->h; i++) { ScRec *q = &c->r[i % SC_REC_N];
            if (q->st != SCS_SUB || q->kind != SC_WAIT || q->fl) continue;   /* fl: already gated */
            q->fl = 1; c->n_wait_gate++;
            u32 s = sc_pt_slot(c, q->addr); if (s != ~0u && c->pta[s] == q->addr) {
                if (!c->prodchk) { c->n_wait_prod++; continue; }   /* NGF producer: GPU-side order only */
                /* audit w9 PRODCHK (--ngf-wait-prodchk, dev, OFF): the address table says only that SOME label / writeData once targeted it (never
                   cleared, any value). GPU-side order holds only while such a producer is still pending (not yet stored); with none pending, a
                   value that satisfies the wait can only come from the CPU (e.g. the GPU resets a flag with writeData, the CPU sets it): host wait. */
                int pend = 0; for (u32 j = c->lo; j != c->h && !pend; j++) { const ScRec *p = &c->r[j % SC_REC_N];   /* pending AND before the wait in GPU order */
                    if (p->addr != q->addr || (p->kind != SC_LABEL_EOP && p->kind != SC_LABEL_EOS && p->kind != SC_DATA)) continue;
                    if ((p->st == SCS_SUB || p->st == SCS_MK || p->st == SCS_EMK) && (int)(p->ser - q->ser) < 0) pend = 1;   /* an earlier submission */
                    else if ((p->st == SCS_SUB || p->st == SCS_REC) && q->chunk && p->chunk == q->chunk && j - c->lo < i - c->lo) pend = 1; }   /* earlier in the same chunk */
                if (pend) { c->n_wait_prod++; continue; }
                c->n_wait_prodcpu++; }   /* falls through to the host check below */
            /* REGRESSION GUARD PERF-PTFULL (n651): a full producer-address table must not turn a GPU-produced label into a CPU-written one: the
               submitting thread then waits for work that only runs after this wait (2 s timeout each, user run n622: 123). Look at the pending records. */
            else if (c->n_pt_full) { int pend = 0; for (u32 j = c->lo; j != c->h && !pend; j++) { const ScRec *p = &c->r[j % SC_REC_N];
                    if (p->addr != q->addr || (p->kind != SC_LABEL_EOP && p->kind != SC_LABEL_EOS && p->kind != SC_DATA)) continue;
                    if ((p->st == SCS_SUB || p->st == SCS_MK || p->st == SCS_EMK) && (int)(p->ser - q->ser) < 0) pend = 1;
                    else if ((p->st == SCS_SUB || p->st == SCS_REC) && q->chunk && p->chunk == q->chunk && j - c->lo < i - c->lo) pend = 1; }
                if (pend) { c->n_wait_prod++; continue; } }
            a = q->addr; m = q->mask; f = q->sel & 7; ref = q->ref; idx = i; found = 1; break; }
        sc_unlock(c);
        if (!found) break;
        (void)idx;
        if (!c->cb.mem_ok(c->cb.u, a, 4)) { c->n_wait_fail++; fails++; if (c->cb.log) c->cb.log(c->cb.u, "  NGF S4: waitOnAddress on an unmapped address - VALIDATION FAILURE\n"); continue; }
        if (sc_cmp(f, *(volatile const u32 *)a & m, ref)) { c->n_wait_ok++; continue; }
        u64 t0 = c->cb.ticks(c->cb.u); int ok = 0; c->n_wait_waited++;
        while (sc_ms(c, t0) <= c->wait_ms) { c->cb.sleep_ms(c->cb.u, 1); if (sc_cmp(f, *(volatile const u32 *)a & m, ref)) { ok = 1; break; } }
        __atomic_add_fetch(&c->t_wait, c->cb.ticks(c->cb.u) - t0, __ATOMIC_RELAXED);   /* w46_m9 */
        if (!ok) { c->n_wait_fail++; fails++; if (c->cb.log) c->cb.log(c->cb.u, "  NGF S4: host wait for a CPU-written waitOnAddress target TIMED OUT - VALIDATION FAILURE (ruling s10.1)\n"); }
    }
    return fails;
}
/* frames in flight (ruling s10.4: N = 1 default): the flip call waits while more than nmax flips are incomplete (bounded, counted) */
static void sc_flip_wait(ScCore *c) {
    if (__atomic_load_n(&c->flips_rec, __ATOMIC_ACQUIRE) - __atomic_load_n(&c->flips_done, __ATOMIC_ACQUIRE) <= c->nmax) return;
    if (__atomic_load_n(&c->exiting, __ATOMIC_ACQUIRE)) { c->n_flip_exit++; return; }   /* w46_m9_3 (coordinator rule): ONLY a wait that STARTS after e5_finish began is reclassified (the frame limit runs e5_finish on the completion thread inside the last flip callback: nothing completes after it); a wait already running keeps its timeout = failure */
    u64 t0 = c->cb.ticks(c->cb.u); c->n_flip_wait++;
    while (__atomic_load_n(&c->flips_rec, __ATOMIC_ACQUIRE) - __atomic_load_n(&c->flips_done, __ATOMIC_ACQUIRE) > c->nmax && __atomic_load_n(&c->run, __ATOMIC_ACQUIRE)) {
        if (sc_ms(c, t0) > c->ring_ms) { c->n_flip_fail++; if (c->cb.log) c->cb.log(c->cb.u, "  NGF S4: flip wait (frames in flight) TIMED OUT - counted, the game continues\n"); break; }
        c->cb.sleep_ms(c->cb.u, 1); }
    __atomic_add_fetch(&c->t_flip_wait, c->cb.ticks(c->cb.u) - t0, __ATOMIC_RELAXED);   /* w46_m9 (the timeout path now breaks to here; same effect: the game continues) */
}
/* n466 SUPERSEDE (agent GROUND, dev, OFF; set c->supersede): a label write W (address L, value V) that is about to be stored is skipped when a NEWER
   record for the same L with the same V exists and the game had re-armed L on the CPU before that newer signal (its content was not V at that call).
   Reason: the game stores "busy" into a label on the CPU (LabelMarkBusy) and then signals it; a signal of an older frame that completes AFTER that
   store would overwrite "busy" with V, and a CPU wait for V passes although the newer frame's work has not completed (Until Dawn: the light
   statistics label after a camera cut, where two consecutive frames signal the same value). On the console the same store order is a race that
   the GPU normally wins (it reaches the older signal before the CPU records the next frame's); skipping W realises exactly that order: W landed
   just before the CPU store. The newest pending write of an address is never skipped and V still arrives with the newer record, so a waiter for V
   cannot be starved: while it waits, the game records nothing newer. Caller holds no lock. */
/* REGRESSION GUARD LBL: lights wrong after a camera cut. Cause: older completion label delivered after the game re-armed it. Fixed: n466/n467. Check beth_cut,lodge_cut before changing this (guards.py). */
static int sc_superseded(ScCore *c, const ScRec *q) {
    if (!c->supersede || (q->kind != SC_LABEL_EOP && q->kind != SC_LABEL_EOS) || (q->kind == SC_LABEL_EOP && (q->sel == 3 || q->sel == 4))) return 0;
    int hit = (q->fl & 4) != 0; sc_lock(c);   /* n467: bit 2 = marked when the newer signal was recorded */
    hit = (q->fl & 4) != 0;
    if (!hit) for (u32 i = c->lo; i != c->h; i++) { if (&c->r[i % SC_REC_N] != q) continue;
        for (u32 j = i + 1; j != c->h; j++) { const ScRec *p = &c->r[j % SC_REC_N];
            if (p->addr == q->addr && p->kind == q->kind && p->sel == q->sel && p->val == q->val && (p->fl & 2) && (p->st == SCS_REC || p->st == SCS_SUB || p->st == SCS_MK || p->st == SCS_EMK)) { hit = 1; break; } }
        break; }
    if (hit) { c->n_super++; if (c->cb.log && c->n_super <= 400) { char t_[96]; const char *x_ = "0123456789abcdef"; u32 n_ = 0; const char *p_ = "  n469 SKIP label 0x"; while (*p_) t_[n_++] = *p_++;   /* n469: every skipped write is named (address, value) */
            for (int s_ = 44; s_ >= 0; s_ -= 4) t_[n_++] = x_[(q->addr >> s_) & 15]; p_ = " value 0x"; while (*p_) t_[n_++] = *p_++; for (int s_ = 28; s_ >= 0; s_ -= 4) t_[n_++] = x_[(q->val >> s_) & 15]; t_[n_++] = '\n'; t_[n_] = 0; c->cb.log(c->cb.u, t_); } }
    else __atomic_store_n(&c->storing, q, __ATOMIC_RELEASE);   /* n467: test and "store in progress" under one lock */
    sc_unlock(c); return hit;
}
static void sc_write_one(ScCore *c, const ScRec *q, u32 v) {
    if ((int)(c->cb.done(c->cb.u) - v) < 0) { c->n_early++; return; }   /* never before completion (by construction: 0) */
    if (q->kind == SC_FLIP) { c->cb.flip(c->cb.u, (u32)q->addr, q->val); __atomic_add_fetch(&c->flips_done, 1, __ATOMIC_ACQ_REL); c->n_wr[SC_FLIP]++; return; }
    if (q->kind == SC_WAIT || q->kind == SC_BARRIER) { c->n_wr[q->kind]++; return; }   /* GPU-side ordering only: nothing to write */
    u32 nb = q->kind == SC_DATA ? q->n * 4 : q->kind == SC_LABEL_EOS ? 4 : q->sel == 1 ? 4 : 8;
    if (!q->addr || !nb || !c->cb.mem_ok(c->cb.u, q->addr, nb)) { c->n_skip_unmapped++; return; }
    if (q->kind == SC_DATA) c->cb.write(c->cb.u, q->addr, c->pay + q->pabs % SC_PAY_N, nb);
    else if (sc_superseded(c, q)) return;   /* n466 */
    else { u64 v64 = q->kind == SC_LABEL_EOP && (q->sel == 3 || q->sel == 4) ? c->cb.clock(c->cb.u) : q->val; c->cb.write(c->cb.u, q->addr, &v64, nb); __atomic_store_n(&c->storing, (const ScRec *)0, __ATOMIC_RELEASE); }
    c->n_wr[q->kind]++;
    u64 t = c->cb.ticks(c->cb.u), l = q->t_sub && t > q->t_sub ? t - q->t_sub : 0; if (l > c->lat_max) c->lat_max = l; c->lat_sum += l; c->lat_n++;
}
/* completion thread, one step: every completed value in order. Returns the number of values finished. */
static u32 sc_step(ScCore *c) {
    u32 nv = 0; c->n_steps++;
    for (;;) {
        if (__atomic_load_n(&c->stop, __ATOMIC_ACQUIRE) == 2) break;   /* shut down: nothing is written any more */
        u32 d = c->cb.done(c->cb.u), v = 0; int any = 0;
        sc_lock(c);
        for (u32 i = c->lo; i != c->h; i++) { const ScRec *q = &c->r[i % SC_REC_N]; if (q->st == SCS_MK && (!any || (int)(q->mk - v) < 0)) { v = q->mk; any = 1; } }
        sc_unlock(c);
        if (!any || (int)(v - d) > 0) break;   /* the oldest marked value has not completed on the GPU */
        /* 1. write-back pieces tagged <= v (P1d) before any of v's labels become visible */
        if (!c->cb.wb_upto(c->cb.u, v)) { u64 t0 = c->cb.ticks(c->cb.u); c->n_wb_stall++; __atomic_store_n(&c->t_wb_open, t0, __ATOMIC_RELEASE);
            while (!c->cb.wb_upto(c->cb.u, v)) { if (__atomic_load_n(&c->stop, __ATOMIC_ACQUIRE) == 2) return nv; c->cb.sleep_ms(c->cb.u, 1);
                if (sc_ms(c, t0) == 2000 && c->cb.log) c->cb.log(c->cb.u, "  NGF S4: write-back of a completed value pending > 2 s (labels held, never written early)\n"); }
            __atomic_store_n(&c->t_wb_open, 0, __ATOMIC_RELEASE); __atomic_add_fetch(&c->t_wb_stall, c->cb.ticks(c->cb.u) - t0, __ATOMIC_RELAXED);   /* w46_m9 */
            u64 ms = sc_ms(c, t0); if (ms > c->wb_stall_max_ms) c->wb_stall_max_ms = ms; }
        /* 2. + 3. v's records: labels / data in (submission serial, record order), flips last */
        sc_lock(c);
        u32 n = 0, smin = ~0u, smax = 0;
        for (u32 i = c->lo; i != c->h; i++) { const ScRec *q = &c->r[i % SC_REC_N]; if (q->st != SCS_MK || q->mk != v) continue;
            if (n == SC_SORT_N) { c->n_sort_split++; break; }   /* the rest of v: next round (still the oldest value) */
            c->sidx[n++] = i; if (q->ser < smin) smin = q->ser; if (q->ser > smax) smax = q->ser; }
        sc_unlock(c);   /* the slots stay ours: lo does not pass a record before it is SCS_DONE, producers only write at h */
        u32 range = smax - smin + 1, *s_ord = c->sord;
        if (n && range <= SC_SORT_N) {   /* stable counting sort by serial */
            for (u32 k = 0; k < range; k++) c->scnt[k] = 0;
            for (u32 k = 0; k < n; k++) c->scnt[c->r[c->sidx[k] % SC_REC_N].ser - smin]++;
            for (u32 k = 0, s = 0; k < range; k++) { u32 t = c->scnt[k]; c->scnt[k] = s; s += t; }
            for (u32 k = 0; k < n; k++) s_ord[c->scnt[c->r[c->sidx[k] % SC_REC_N].ser - smin]++] = c->sidx[k];
        } else for (u32 k = 0; k < n; k++) s_ord[k] = c->sidx[k];
        __atomic_thread_fence(__ATOMIC_RELEASE);   /* the write-back copies before the labels (x86 TSO + compiler fence) */
        for (u32 pass = 0; pass < 2; pass++) for (u32 k = 0; k < n; k++) { const ScRec *q = &c->r[s_ord[k] % SC_REC_N]; if ((q->kind == SC_FLIP) != (int)pass) continue; sc_write_one(c, q, v); }
        sc_lock(c);
        for (u32 k = 0; k < n; k++) c->r[s_ord[k] % SC_REC_N].st = SCS_DONE;
        while (c->lo != c->h) { const ScRec *q = &c->r[c->lo % SC_REC_N]; if (q->st != SCS_DONE && q->st != SCS_DROP && q->st != SCS_SKIP) break;
            if (q->kind == SC_DATA && q->n) { u64 e = q->pabs + (u64)q->n * 4; if (e > c->pt) c->pt = e; }   /* payload is allocated in record order */
            c->lo++; }
        if (c->lo == c->h) c->pt = c->ph;
        sc_unlock(c);
        nv++; c->n_vals++;
    }
    return nv;
}
/* shutdown with work in flight: wait (bounded) for marked work, then stop; whatever is left is counted and never written */
static void sc_shutdown(ScCore *c, u32 ms) {
    __atomic_store_n(&c->stop, 1, __ATOMIC_RELEASE);
    u64 t0 = c->cb.ticks(c->cb.u);
    for (;;) { u32 open = 0; sc_lock(c); for (u32 i = c->lo; i != c->h; i++) if (c->r[i % SC_REC_N].st == SCS_MK) open++; sc_unlock(c);
        if (!open || sc_ms(c, t0) > ms) break; c->cb.sleep_ms(c->cb.u, 1); }
    __atomic_store_n(&c->stop, 2, __ATOMIC_RELEASE);
    sc_lock(c); u64 p = 0; for (u32 i = c->lo; i != c->h; i++) { u32 s = c->r[i % SC_REC_N].st; if (s == SCS_REC || s == SCS_SUB || s == SCS_MK) p++; } c->n_pending_shutdown = p; sc_unlock(c);
    __atomic_store_n(&c->run, 0, __ATOMIC_RELEASE);
}
/* validation failures (any > 0 fails the S4 gate) */
static u64 sc_failures(const ScCore *c) { return c->n_early + c->n_ring_fail + c->n_pay_fail + c->n_wait_fail + c->n_mk_nonmono; }
