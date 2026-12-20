/* ngf_shlife.c - v0.6.0 M-C step C3: LOG-ONLY shader-program lifecycle probe. Ours. Development measurement only. Off unless --ngf-shlife.
   Included next to ngf_shader.c in e3_loader.c. Changes NO behaviour of the game or of NGF: it only observes and reports.

   DESIGN NOTE
   Question (INVESTIGATION_C3_shader_lifetime.md, sections 0, 5, 9): which threads create / destroy / bind shader programs, is code
   memory freed or reused within ONE flip while still bound, and does a bound address ever lie outside every announced block (a code
   change without a create event). This probe gathers run-time evidence; it supplements the static study and is not proof that
   unobserved writers cannot exist.
   Hooks (same trap-free mechanism as ngf_res.c: probe_emit_stub entry stubs, g_stub_w, the prologue cover rule 55 48 89 e5 + 53 -> 5 /
   + 41 5x -> 6 bytes, and EXIT hooks by return-address hijack with a private exit stub and record table). Every prologue is compared
   byte for byte with the bytes the study measured; a mismatch skips (and reports) that hook. Nothing else is patched.
     create  (EXIT):  the six stage-class Load methods 0x9d0930 0x9d1470 0x9d1170 0x9d0f20 0x9d0cf0 0x9d1690 (k0..k5; stage = rdi, block
                      = [stage+0x30] (k1: +0x40), extent = edx at ENTRY, code = ((u32)[blk+8] | (u64)[blk+0xc] << 32) << 8, size = [blk] & 0x7fffff);
                      the Scaleform HAL creators 0x173c160 (VS) / 0x173c2d0 (PS) (slot = rdi, code [rdi+0x20], size [rdi+0x18], [rdi+0x28] == 1
                      is a cache HIT: counted, not announced).
     destroy (ENTRY): the six stage dtors 0x9d0820 0x9d1310 0x9d10a0 0x9d0df0 0x9d0bc0 0x9d1560 (block = [stage+0x30] / k1 +0x40);
                      the HAL shutdown 0x414700 (every live HAL range is destroyed at once).
     count   (ENTRY): InitHAL 0x411380 (call count and thread only).
   Announced range of a Load block = [blk, blk + extent) (the whole allocation; code lies inside it); of a HAL program = [code, code + size).
   State: two sorted, non-overlapping interval arrays in static memory (nothing is allocated in a hook): LIVE (announced and not
   destroyed) and DESTROYED (destroyed and not yet overlapped by a later create), each guarded by ONE short spinlock (binary search or
   one shifting insert; at most a few hundred microseconds in a loading burst). Per-thread counters are lock-free (a CAS-claimed thread
   table). Overflow of any table is counted, never fatal. Each live entry remembers the flip / thread of its last bind, which is what
   answers "destroyed while bound in the same flip". A create that overlaps a destroyed entry removes it from DESTROYED (distance in
   flips = reuse), a bind that finds an address only in DESTROYED is "bind of a destroyed range before any new create".
   ngf_shlife_bind(code_addr, stage, flip) is called by NGF's setVs / setPs handling (added by the caller, not by this file).
   ngf_shlife_announced(code_addr) = 1 when inside a live announced block (not called yet; takes the same lock). */

enum { SHL_LIVE_CAP = 65536, SHL_DEAD_CAP = 65536, SHL_REC = 512, SHL_TH = 128, SHL_TMP = 4096, SHL_EX = 8, SHL_SET = 8192, SHL_NEVER = 0xffffffffu };
enum { SHLH_LOAD0, SHLH_LOAD1, SHLH_LOAD2, SHLH_LOAD3, SHLH_LOAD4, SHLH_LOAD5, SHLH_DTOR0, SHLH_DTOR1, SHLH_DTOR2, SHLH_DTOR3, SHLH_DTOR4, SHLH_DTOR5,
       SHLH_HAL_VS, SHLH_HAL_PS, SHLH_HAL_DESTROY, SHLH_HAL_INIT, SHLH_N };
typedef struct { u32 va; u8 exit; u8 nb; u8 b[10]; const char *name; } ShlHook;
static const ShlHook g_shl_h[SHLH_N] = {
    {0x9d0930, 1, 10, {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55}, "Load k0 (exit)"},
    {0x9d1470, 1, 10, {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x54}, "Load k1 (exit)"},
    {0x9d1170, 1, 10, {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55}, "Load k2 (exit)"},
    {0x9d0f20, 1, 10, {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x54}, "Load k3 (exit)"},
    {0x9d0cf0, 1, 10, {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x54}, "Load k4 PS (exit)"},
    {0x9d1690, 1, 10, {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x54}, "Load k5 (exit)"},
    {0x9d0820, 0, 7, {0x55,0x48,0x89,0xe5,0x41,0x56,0x53}, "dtor k0"},
    {0x9d1310, 0, 7, {0x55,0x48,0x89,0xe5,0x41,0x56,0x53}, "dtor k1"},
    {0x9d10a0, 0, 7, {0x55,0x48,0x89,0xe5,0x41,0x56,0x53}, "dtor k2"},
    {0x9d0df0, 0, 7, {0x55,0x48,0x89,0xe5,0x41,0x56,0x53}, "dtor k3"},
    {0x9d0bc0, 0, 7, {0x55,0x48,0x89,0xe5,0x41,0x56,0x53}, "dtor k4 PS"},
    {0x9d1560, 0, 7, {0x55,0x48,0x89,0xe5,0x41,0x56,0x53}, "dtor k5"},
    {0x173c160, 1, 10, {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55}, "HAL create VS (exit)"},
    {0x173c2d0, 1, 10, {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55}, "HAL create PS (exit)"},
    {0x414700, 0, 10, {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55}, "HAL destroy"},
    {0x411380, 0, 10, {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55}, "InitHAL"} };

typedef struct { u64 lo, hi; u32 flip, tid, lastbind, btid, hook, pad; } ShlEnt;   /* flip / tid: of the create (LIVE) or of the destroy (DEAD) */
typedef struct { ShlEnt *e; u32 n, cap; } ShlIvl;
typedef struct { u64 slot, ret, rdi; u32 edx, id, tid, used; } ShlRec;
typedef struct { volatile u32 tid; volatile u64 cr, de, bi, ini; } ShlTh;
typedef struct { u64 a, b; u32 flip, flip2, tid, tid2, x; } ShlEx;
typedef struct { u64 k[SHL_SET]; u32 n; } ShlSet;
enum { SHLX_DESTROY_SAME, SHLX_BIND_DEAD, SHLX_REUSE_SAME, SHLX_REUSE_LATER, SHLX_UNANN, SHLX_CREATE_OVER_LIVE, SHLX_DESTROY_UNKNOWN, SHLX_N };
static const char *const g_shl_xn[SHLX_N] = {"destroy of a range bound in the same flip", "bind of a destroyed range before any new create",
    "create overlapping a range destroyed in the same flip", "create overlapping a range destroyed in an earlier flip", "bind outside every announced block",
    "create overlapping a still-live block (no destroy seen)", "destroy of a block that is not live"};

static int g_shl_on;
static volatile u32 g_shl_lk, g_shl_xl;
static ShlIvl g_shl_live, g_shl_dead;
static ShlEnt g_shl_live_a[SHL_LIVE_CAP], g_shl_dead_a[SHL_DEAD_CAP], g_shl_tmp[SHL_TMP];
static ShlRec g_shl_rec[SHL_REC];
static ShlTh g_shl_th[SHL_TH];
static ShlEx g_shl_ex[SHLX_N][SHL_EX]; static u32 g_shl_exn[SHLX_N];
static ShlSet g_shl_set_unann, g_shl_set_dead;
static u8 *g_shl_exitstub, g_shl_inst[SHLH_N];
static volatile u64 g_shl_calls[SHLH_N], g_shl_creates[SHLH_N], g_shl_destroys[SHLH_N], g_shl_invalid[SHLH_N];
static u64 g_shl_n[SHLX_N];   /* event counts per example category (under the lock) */
static volatile u64 g_shl_binds[2], g_shl_binds_live[2], g_shl_binds_dead[2], g_shl_binds_dead_sameflip, g_shl_binds_unann, g_shl_flip_mismatch, g_shl_th_over, g_shl_rec_full, g_shl_tail;
static u64 g_shl_destroy_prevflip, g_shl_destroy_never_bound, g_shl_destroy_bound_any, g_shl_live_full, g_shl_dead_full, g_shl_dead_dropped, g_shl_hal_dup, g_shl_hal_hit,
           g_shl_code_out, g_shl_ext_bad, g_shl_reuse_same, g_shl_reuse_later, g_shl_reuse_min = SHL_NEVER, g_shl_live_peak, g_shl_hal_destroy_calls, g_shl_hal_destroyed, g_shl_hal_tmp_over,
           g_shl_unann_distinct, g_shl_dead_distinct, g_shl_bind_bad_stage, g_shl_reuse_ranges;

static void shl_lock(void) { while (__atomic_exchange_n(&g_shl_lk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static void shl_unlock(void) { __atomic_store_n(&g_shl_lk, 0, __ATOMIC_RELEASE); }
static u32 shl_now(void) { return (u32)__atomic_load_n(&g_flips, __ATOMIC_RELAXED); }
static int shl_rd(u64 a, u64 n) { return a > 0x10000 && a < 0x7FFFFFFFFF00ull && (mem_ok(a, n) || plat_readable(a, n)); }

static ShlTh *shl_thread(u32 tid) {
    u32 h = (tid * 2654435761u) >> 7;
    for (u32 k = 0; k < SHL_TH; k++) {
        ShlTh *t = &g_shl_th[(h + k) % SHL_TH]; u32 cur = __atomic_load_n(&t->tid, __ATOMIC_ACQUIRE);
        if (cur == tid) return t;
        if (!cur) { u32 z = 0; if (__atomic_compare_exchange_n(&t->tid, &z, tid, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) || z == tid) return t; }
    }
    return 0;
}
static void shl_th_add(u32 tid, int what) {   /* 0 create, 1 destroy, 2 bind, 3 InitHAL */
    ShlTh *t = shl_thread(tid); if (!t) { __atomic_add_fetch(&g_shl_th_over, 1, __ATOMIC_RELAXED); return; }
    volatile u64 *c = what == 0 ? &t->cr : what == 1 ? &t->de : what == 2 ? &t->bi : &t->ini; __atomic_add_fetch(c, 1, __ATOMIC_RELAXED);
}
static void shl_example(u32 cat, u64 a, u64 b, u32 flip, u32 flip2, u32 tid, u32 tid2, u32 x) {   /* under the lock */
    g_shl_n[cat]++;
    if (g_shl_exn[cat] < SHL_EX) { ShlEx *e = &g_shl_ex[cat][g_shl_exn[cat]++]; e->a = a; e->b = b; e->flip = flip; e->flip2 = flip2; e->tid = tid; e->tid2 = tid2; e->x = x; }
}
static int shl_set_add(ShlSet *s, u64 k) {   /* 1 = new */
    u32 h = (u32)((k * 0x9E3779B97F4A7C15ull) >> 40) % SHL_SET;
    for (u32 i = 0; i < SHL_SET; i++) { u64 *p = &s->k[(h + i) % SHL_SET]; if (*p == k) return 0; if (!*p) { if (s->n >= SHL_SET - SHL_SET / 8) return 0; *p = k; s->n++; return 1; } }
    return 0;
}
/* interval arrays: sorted by lo, non-overlapping, so hi is sorted too; the entries overlapping [lo, hi) are contiguous */
static u32 shl_lower(const ShlIvl *a, u64 addr) { u32 l = 0, h = a->n; while (l < h) { u32 m = (l + h) >> 1; if (a->e[m].hi > addr) h = m; else l = m + 1; } return l; }
static int shl_find(const ShlIvl *a, u64 addr) { u32 i = shl_lower(a, addr); return i < a->n && a->e[i].lo <= addr ? (int)i : -1; }
static void shl_ovl(const ShlIvl *a, u64 lo, u64 hi, u32 *i, u32 *j) { u32 s = shl_lower(a, lo), e = s; while (e < a->n && a->e[e].lo < hi) e++; *i = s; *j = e; }
static int shl_replace(ShlIvl *a, u32 i, u32 j, const ShlEnt *ne) {   /* replace [i, j) with ne (ne == 0: remove only) */
    u32 add = ne ? 1 : 0, rem = j - i;
    if (a->n - rem + add > a->cap) return 0;
    if (add > rem) { u32 d = add - rem; for (u32 k = a->n; k > j; k--) a->e[k - 1 + d] = a->e[k - 1]; }
    else if (add < rem) { u32 d = rem - add; for (u32 k = j; k < a->n; k++) a->e[k - d] = a->e[k]; }
    a->n = a->n - rem + add; if (ne) a->e[i] = *ne;
    return 1;
}

/* a live entry has been destroyed: statistics, then it moves to DEAD (under the lock) */
static void shl_kill_locked(const ShlEnt *e, u32 now, u32 tid, u32 hook) {
    if (e->lastbind == SHL_NEVER) g_shl_destroy_never_bound++;
    else { g_shl_destroy_bound_any++; if (e->lastbind == now) shl_example(SHLX_DESTROY_SAME, e->lo, e->hi, now, e->lastbind, tid, e->btid, hook); else if (e->lastbind + 1 == now) g_shl_destroy_prevflip++; }
    ShlEnt d = *e; d.flip = now; d.tid = tid; d.hook = hook;
    u32 i, j; shl_ovl(&g_shl_dead, d.lo, d.hi, &i, &j);
    if (j > i + 0) g_shl_dead_dropped += j - i;
    if (!shl_replace(&g_shl_dead, i, j, &d)) g_shl_dead_full++;
}
static void shl_create(u64 lo, u64 hi, u32 hook, u32 tid) {
    u32 now = shl_now();
    __atomic_add_fetch(&g_shl_creates[hook], 1, __ATOMIC_RELAXED); shl_th_add(tid, 0);
    shl_lock();
    u32 i, j; shl_ovl(&g_shl_dead, lo, hi, &i, &j);
    if (j > i) {
        g_shl_reuse_ranges++;
        for (u32 k = i; k < j; k++) {
            u32 dist = now - g_shl_dead.e[k].flip;
            if (dist == 0) { g_shl_reuse_same++; shl_example(SHLX_REUSE_SAME, lo, hi, now, g_shl_dead.e[k].flip, tid, g_shl_dead.e[k].tid, hook); }
            else { g_shl_reuse_later++; if (dist < g_shl_reuse_min) g_shl_reuse_min = dist; shl_example(SHLX_REUSE_LATER, lo, hi, now, g_shl_dead.e[k].flip, tid, g_shl_dead.e[k].tid, hook); }
        }
        shl_replace(&g_shl_dead, i, j, 0);
    }
    u32 li, lj; shl_ovl(&g_shl_live, lo, hi, &li, &lj);
    if (lj > li) {
        if (hook >= SHLH_HAL_VS && lj == li + 1 && g_shl_live.e[li].lo == lo && g_shl_live.e[li].hi == hi) g_shl_hal_dup++;
        else shl_example(SHLX_CREATE_OVER_LIVE, lo, hi, now, g_shl_live.e[li].flip, tid, g_shl_live.e[li].tid, hook);
    }
    ShlEnt e = {lo, hi, now, tid, SHL_NEVER, 0, hook, 0};
    if (!shl_replace(&g_shl_live, li, lj, &e)) g_shl_live_full++;
    else if (g_shl_live.n > g_shl_live_peak) g_shl_live_peak = g_shl_live.n;
    shl_unlock();
}
static void shl_destroy_blk(u64 blk, u32 hook, u32 tid) {
    u32 now = shl_now();
    __atomic_add_fetch(&g_shl_destroys[hook], 1, __ATOMIC_RELAXED); shl_th_add(tid, 1);
    shl_lock();
    int ix = shl_find(&g_shl_live, blk);
    if (ix < 0) shl_example(SHLX_DESTROY_UNKNOWN, blk, 0, now, 0, tid, 0, hook);
    else { ShlEnt e = g_shl_live.e[ix]; shl_replace(&g_shl_live, (u32)ix, (u32)ix + 1, 0); shl_kill_locked(&e, now, tid, hook); }
    shl_unlock();
}
static void shl_destroy_hal(u32 tid) {
    u32 now = shl_now(), nt = 0;
    __atomic_add_fetch(&g_shl_destroys[SHLH_HAL_DESTROY], 1, __ATOMIC_RELAXED); shl_th_add(tid, 1);
    shl_lock();
    g_shl_hal_destroy_calls++;
    u32 w = 0;
    for (u32 k = 0; k < g_shl_live.n; k++) {
        ShlEnt *e = &g_shl_live.e[k];
        if (e->hook >= SHLH_HAL_VS && e->hook <= SHLH_HAL_PS && nt < SHL_TMP) g_shl_tmp[nt++] = *e;
        else { if (e->hook >= SHLH_HAL_VS && e->hook <= SHLH_HAL_PS) g_shl_hal_tmp_over++; if (w != k) g_shl_live.e[w] = *e; w++; }
    }
    g_shl_live.n = w;
    for (u32 k = 0; k < nt; k++) { g_shl_hal_destroyed++; shl_kill_locked(&g_shl_tmp[k], now, tid, SHLH_HAL_DESTROY); }
    shl_unlock();
}

/* NGF's setVsShader / setPsShader handling calls this (stage 0 VS, 1 PS) */
static void ngf_shlife_bind(u64 code_addr, int stage, u32 flip) {
    if (!g_shl_on) return;
    u32 tid = GetCurrentThreadId(), st = stage ? 1 : 0, now = shl_now();   /* all logic uses g_flips; the caller's flip is only cross-checked */
    if (flip != now) __atomic_add_fetch(&g_shl_flip_mismatch, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_shl_binds[st], 1, __ATOMIC_RELAXED); shl_th_add(tid, 2);
    shl_lock();
    int ix = shl_find(&g_shl_live, code_addr);
    if (ix >= 0) { g_shl_live.e[ix].lastbind = now; g_shl_live.e[ix].btid = tid; shl_unlock(); __atomic_add_fetch(&g_shl_binds_live[st], 1, __ATOMIC_RELAXED); return; }
    int dx = shl_find(&g_shl_dead, code_addr);
    if (dx >= 0) {
        const ShlEnt *d = &g_shl_dead.e[dx];
        if (shl_set_add(&g_shl_set_dead, code_addr)) g_shl_dead_distinct++;
        shl_example(SHLX_BIND_DEAD, code_addr, d->lo, now, d->flip, tid, d->tid, (u32)st);
        if (d->flip == now) g_shl_binds_dead_sameflip++;
        shl_unlock(); __atomic_add_fetch(&g_shl_binds_dead[st], 1, __ATOMIC_RELAXED); return;
    }
    if (shl_set_add(&g_shl_set_unann, code_addr)) { g_shl_unann_distinct++; shl_example(SHLX_UNANN, code_addr, 0, now, 0, tid, 0, (u32)st); }
    g_shl_binds_unann++;
    shl_unlock();
}
static u32 ngf_shlife_announced(u64 code_addr) {
    if (!g_shl_on) return 0;
    shl_lock(); int ix = shl_find(&g_shl_live, code_addr); shl_unlock();
    return ix >= 0;
}

/* ----------------------------------------------------------------------------------------------- hooks */
static void shl_on_load_exit(const ShlRec *r) {
    u32 id = r->id; u64 stage = r->rdi, off = id == SHLH_LOAD1 ? 0x40 : 0x30;
    if (!shl_rd(stage + off, 8)) { __atomic_add_fetch(&g_shl_invalid[id], 1, __ATOMIC_RELAXED); return; }
    u64 blk = *(const u64 *)(stage + off);
    if (!shl_rd(blk, 16)) { __atomic_add_fetch(&g_shl_invalid[id], 1, __ATOMIC_RELAXED); return; }
    u32 w0 = *(const u32 *)blk, c0 = *(const u32 *)(blk + 8), c1 = *(const u32 *)(blk + 0xc);
    u64 size = w0 & 0x7fffff, code = ((u64)c0 | ((u64)c1 << 32)) << 8, ext = r->edx, lo = blk, hi = 0;
    if (ext >= 0x100 && ext <= 0x4000000) { hi = blk + ext; if (!(code >= blk && code < hi)) g_shl_code_out++; }
    else {
        g_shl_ext_bad++;
        if (code >= blk && size && code + size - blk <= 0x4000000) hi = code + size;
    }
    if (!hi) { __atomic_add_fetch(&g_shl_invalid[id], 1, __ATOMIC_RELAXED); return; }
    shl_create(lo, hi, id, r->tid);
}
static void shl_on_hal_exit(const ShlRec *r) {
    u32 id = r->id; u64 s = r->rdi;
    if (!shl_rd(s + 0x18, 0x14)) { __atomic_add_fetch(&g_shl_invalid[id], 1, __ATOMIC_RELAXED); return; }
    if (*(const u32 *)(s + 0x28) == 1) { __atomic_add_fetch(&g_shl_hal_hit, 1, __ATOMIC_RELAXED); return; }
    u64 code = *(const u64 *)(s + 0x20); u32 size = *(const u32 *)(s + 0x18);
    if (code < 0x10000 || !size || size > 0x1000000) { __atomic_add_fetch(&g_shl_invalid[id], 1, __ATOMIC_RELAXED); return; }
    shl_create(code, code + size, id, r->tid);
}
static void shl_hijack(u64 *slot, u32 id, u64 rdi, u32 edx) {
    u64 ret = *slot;
    if (ret == (u64)g_shl_exitstub) { __atomic_add_fetch(&g_shl_tail, 1, __ATOMIC_RELAXED); return; }   /* a tail call from a hijacked caller */
    feas_lock(&g_shl_xl);
    ShlRec *r = 0; for (u32 k = 0; k < SHL_REC; k++) if (!g_shl_rec[k].used) { r = &g_shl_rec[k]; break; }
    if (!r) { feas_unlock(&g_shl_xl); __atomic_add_fetch(&g_shl_rec_full, 1, __ATOMIC_RELAXED); return; }
    r->used = 1; r->slot = (u64)slot; r->ret = ret; r->rdi = rdi; r->edx = edx; r->id = id; r->tid = GetCurrentThreadId();
    feas_unlock(&g_shl_xl);
    *slot = (u64)g_shl_exitstub;
}
static void shl_probe(u64 *P, u32 id) {
    if (id >= SHLH_N || !g_shl_on) return;
    __atomic_add_fetch(&g_shl_calls[id], 1, __ATOMIC_RELAXED);
    u64 rdi = P[32 + R_DI]; u32 edx = (u32)P[32 + R_DX]; u64 *slot = (u64 *)((u8 *)P + 0x200);
    if (g_shl_h[id].exit) { shl_hijack(slot, id, rdi, edx); return; }
    if (id >= SHLH_DTOR0 && id <= SHLH_DTOR5) {
        u64 off = id == SHLH_DTOR1 ? 0x40 : 0x30;
        if (!shl_rd(rdi + off, 8)) { __atomic_add_fetch(&g_shl_invalid[id], 1, __ATOMIC_RELAXED); return; }
        u64 blk = *(const u64 *)(rdi + off);
        if (blk < 0x10000) { __atomic_add_fetch(&g_shl_invalid[id], 1, __ATOMIC_RELAXED); return; }   /* a stage that never loaded */
        shl_destroy_blk(blk, id, GetCurrentThreadId());
    } else if (id == SHLH_HAL_DESTROY) shl_destroy_hal(GetCurrentThreadId());
    else if (id == SHLH_HAL_INIT) shl_th_add(GetCurrentThreadId(), 3);
}
static void shl_exit_probe(u64 *P, u32 id) {
    (void)id;
    u64 *slot = (u64 *)((u8 *)P + 0x200); ShlRec r; int ok = 0;
    feas_lock(&g_shl_xl);
    for (u32 k = 0; k < SHL_REC; k++) if (g_shl_rec[k].used && g_shl_rec[k].slot == (u64)slot) { r = g_shl_rec[k]; g_shl_rec[k].used = 0; ok = 1; break; }
    feas_unlock(&g_shl_xl);
    if (!ok) { say("\n*** ngf-shlife: exit stub without a record for return slot "); say_hex((u64)slot); say(" - stopping\n"); plat_log_flush(0, 2000, 1); plat_exit(23); return; }
    *slot = r.ret;
    if (r.id <= SHLH_LOAD5) shl_on_load_exit(&r); else shl_on_hal_exit(&r);
}
static void ngf_shlife_install(Module *m, u8 *limit) {
    if (!g_stub_w) { say("  NGF shader lifecycle probe: no stub area - not installed\n"); g_ngf_shlife = 0; return; }
    g_shl_live.e = g_shl_live_a; g_shl_live.cap = SHL_LIVE_CAP; g_shl_dead.e = g_shl_dead_a; g_shl_dead.cap = SHL_DEAD_CAP;
    u8 *w = g_stub_w, *retb = w; *w++ = 0xC3; w = (u8 *)(((u64)w + 15) & ~15ull);
    g_shl_exitstub = w; w[0] = 0x48; w[1] = 0x83; w[2] = 0xec; w[3] = 0x08;   /* sub rsp,8: the slot the function's ret popped (as ngf_res.c / feas.c M1) */
    w = probe_emit_stub(w + 4, 0, m->base, 0, retb, (void *)&shl_exit_probe);
    int ninst = 0;
    for (u32 k = 0; k < SHLH_N; k++) {
        u32 va = g_shl_h[k].va; u8 *p = m->base + va; int ok = (u64)va + 16 <= m->size && w + 512 <= limit;
        for (u32 i = 0; ok && i < g_shl_h[k].nb; i++) if (p[i] != g_shl_h[k].b[i]) ok = 0;
        if (!ok) { say("  NGF shader lifecycle probe: hook "); say_hex(va); say(" "); say(g_shl_h[k].name); say(" NOT installed (prologue bytes differ / no stub space)\n"); continue; }
        int cover = (p[4] == 0x53) ? 5 : 6;   /* 55 48 89 e5 + push rbx -> 5; + 41 5x -> 6 (all position independent) */
        u8 *st = w; w = probe_emit_stub(w, k, p, (u32)cover, p + cover, (void *)&shl_probe);
        p[0] = 0xe9; *(i32 *)(p + 1) = (i32)(st - (p + 5)); for (int i = 5; i < cover; i++) p[i] = 0x90;
        g_shl_inst[k] = 1; ninst++;
    }
    g_stub_w = w; g_shl_on = 1;
    say("  NGF shader lifecycle probe (--ngf-shlife, development, log only): "); say_dec(ninst); say(" of "); say_dec(SHLH_N); say(" hooks installed\n");
}

/* ----------------------------------------------------------------------------------------------- report */
static void shl_say_ex(u32 cat) {
    if (!g_shl_n[cat]) return;
    say("\n      examples, "); say(g_shl_xn[cat]); say(" (total "); say_dec((i64)g_shl_n[cat]); say(cat == SHLX_UNANN ? ", distinct addresses" : ""); say("):");
    for (u32 k = 0; k < g_shl_exn[cat]; k++) {
        const ShlEx *e = &g_shl_ex[cat][k]; say("\n        ["); say_dec(k + 1); say("] ");
        if (cat == SHLX_UNANN) { say("addr "); say_hex(e->a); say(" flip "); say_dec(e->flip); say(" tid "); say_dec(e->tid); say(e->x ? " PS" : " VS"); continue; }
        if (cat == SHLX_DESTROY_UNKNOWN) { say("block "); say_hex(e->a); say(" flip "); say_dec(e->flip); say(" tid "); say_dec(e->tid); say(" hook "); say(g_shl_h[e->x].name); continue; }
        if (cat == SHLX_BIND_DEAD) { say("bind "); say_hex(e->a); say(e->x ? " PS" : " VS"); say(" flip "); say_dec(e->flip); say(" tid "); say_dec(e->tid); say(" ; destroyed block "); say_hex(e->b); say(" flip "); say_dec(e->flip2); say(" tid "); say_dec(e->tid2); continue; }
        say("range "); say_hex(e->a); say("-"); say_hex(e->b); say(" flip "); say_dec(e->flip); say(" tid "); say_dec(e->tid);
        say(cat == SHLX_DESTROY_SAME ? " ; last bound flip " : " ; other event flip "); say_dec(e->flip2); say(" tid "); say_dec(e->tid2); say(" hook "); say(g_shl_h[e->x].name);
    }
}
static void ngf_shlife_report(void) {
    if (!g_shl_on) return;
    shl_lock();
    say("\nNGF shader lifecycle probe (--ngf-shlife; log only; supplements the static study, not a proof that unobserved writers cannot exist)\n");
    say("      hooks (calls / creates / destroys / invalid):");
    for (u32 k = 0; k < SHLH_N; k++) {
        say("\n        "); say(g_shl_h[k].name); say(g_shl_inst[k] ? ": " : ": NOT INSTALLED");
        if (!g_shl_inst[k]) continue;
        say_dec((i64)g_shl_calls[k]); say(" / "); say_dec((i64)g_shl_creates[k]); say(" / "); say_dec((i64)g_shl_destroys[k]); say(" / "); say_dec((i64)g_shl_invalid[k]);
    }
    u64 tc = 0, td = 0, ti = 0; for (u32 k = 0; k < SHLH_N; k++) { tc += g_shl_creates[k]; td += g_shl_destroys[k]; }
    for (u32 k = 0; k < SHL_TH; k++) ti += g_shl_th[k].ini;
    say("\n      totals: creates "); say_dec((i64)tc); say(", destroys "); say_dec((i64)td); say(", InitHAL calls "); say_dec((i64)g_shl_calls[SHLH_HAL_INIT]); say(" (on "); say_dec((i64)ti);
    say(" counted by thread), HAL shutdown calls "); say_dec((i64)g_shl_hal_destroy_calls); say(" (HAL programs destroyed "); say_dec((i64)g_shl_hal_destroyed); say("), HAL cache hits skipped "); say_dec((i64)g_shl_hal_hit);
    say(", HAL same-range re-announce "); say_dec((i64)g_shl_hal_dup); say("; Load blocks with code outside [blk, blk+extent) "); say_dec((i64)g_shl_code_out); say(", extent not plausible (fallback) "); say_dec((i64)g_shl_ext_bad);
    say("\n      threads (top 8 by events; create / destroy / bind / InitHAL):");
    u32 used[SHL_TH] = {0};
    for (int top = 0; top < 8; top++) {
        int best = -1; u64 bv = 0;
        for (u32 k = 0; k < SHL_TH; k++) { if (used[k] || !g_shl_th[k].tid) continue; u64 v = g_shl_th[k].cr + g_shl_th[k].de + g_shl_th[k].bi + g_shl_th[k].ini; if (v >= bv && v) { bv = v; best = (int)k; } }
        if (best < 0) break; used[best] = 1; const ShlTh *t = &g_shl_th[best];
        say("\n        tid "); say_dec(t->tid); say(": "); say_dec((i64)t->cr); say(" / "); say_dec((i64)t->de); say(" / "); say_dec((i64)t->bi); say(" / "); say_dec((i64)t->ini);
    }
    u32 nth = 0; for (u32 k = 0; k < SHL_TH; k++) if (g_shl_th[k].tid) nth++;
    say("\n        threads seen "); say_dec(nth); say(", thread table full "); say_dec((i64)g_shl_th_over);
    say("\n      binds: VS "); say_dec((i64)g_shl_binds[0]); say(", PS "); say_dec((i64)g_shl_binds[1]); say("; in a live block VS "); say_dec((i64)g_shl_binds_live[0]); say(" PS "); say_dec((i64)g_shl_binds_live[1]);
    say("; in a DESTROYED block (no new create yet) VS "); say_dec((i64)g_shl_binds_dead[0]); say(" PS "); say_dec((i64)g_shl_binds_dead[1]); say(" (same flip as the destroy "); say_dec((i64)g_shl_binds_dead_sameflip); say(", distinct addresses ");
    say_dec((i64)g_shl_dead_distinct); say("); in NO announced block "); say_dec((i64)g_shl_binds_unann); say(" (distinct addresses "); say_dec((i64)g_shl_unann_distinct); say(": these keep the per-flip check in any design)");
    say("\n      destroy of a block bound in the SAME flip "); say_dec((i64)g_shl_n[SHLX_DESTROY_SAME]); say(" (in the previous flip "); say_dec((i64)g_shl_destroy_prevflip); say("; ever bound "); say_dec((i64)g_shl_destroy_bound_any);
    say(", never bound "); say_dec((i64)g_shl_destroy_never_bound); say("); destroy of a block not live "); say_dec((i64)g_shl_n[SHLX_DESTROY_UNKNOWN]);
    say("\n      create overlapping a destroyed range: same flip "); say_dec((i64)g_shl_reuse_same); say(", later flips "); say_dec((i64)g_shl_reuse_later); say(", min distance later "); if (g_shl_reuse_min == SHL_NEVER) say("n/a"); else { say_dec((i64)g_shl_reuse_min); say(" flip(s)"); }
    say(" (creates with any overlap "); say_dec((i64)g_shl_reuse_ranges); say("); create overlapping a live block (no destroy seen) "); say_dec((i64)g_shl_n[SHLX_CREATE_OVER_LIVE]);
    say("\n      interval map: live blocks "); say_dec(g_shl_live.n); say(", peak "); say_dec((i64)g_shl_live_peak); say(" (cap "); say_dec(SHL_LIVE_CAP); say("); destroyed-range table "); say_dec(g_shl_dead.n); say(" (cap "); say_dec(SHL_DEAD_CAP);
    say("); full: live "); say_dec((i64)g_shl_live_full); say(", destroyed "); say_dec((i64)g_shl_dead_full); say("; destroyed entries dropped by a re-destroy of an overlapping range "); say_dec((i64)g_shl_dead_dropped);
    say("; exit records full "); say_dec((i64)g_shl_rec_full); say("; tail calls skipped "); say_dec((i64)g_shl_tail); say("; HAL destroy temp overflow "); say_dec((i64)g_shl_hal_tmp_over); say("; bind flip argument != g_flips "); say_dec((i64)g_shl_flip_mismatch);
    for (u32 c = 0; c < SHLX_N; c++) shl_say_ex(c);
    say("\n");
    shl_unlock();
}
