/* ngf_res.c - v0.6.0 M-C step C2: NGF native Vulkan RESOURCES. Ours. Development build only. Off unless --ngf-res.
   Included next to ngf.c in e3_loader.c.

   What it is: entry probes (trap-free stubs, the Phase 1 mechanism; EXIT hooks by return-address hijack as feas.c M1) on the
   engine's own texture / surface lifecycle functions. Resource identity comes ONLY from these lifecycle events (the surface
   OBJECT); every image the native path creates is keyed by the surface object that the engine handed to the event.
   Hardware-encoded structs the game hands over (the surface object's T# at +0xa0..+0xbf) are decoded ONCE into a native
   description (udr_tsharp_decode: a pure function of the 8 T# words). Texels are de-tiled from the surface memory with udr_tile
   and uploaded as linear data (UDR_OP_IMAGE_CREATE / IMAGE_WRITE / DESTROY) into our OWN Vulkan device through the udr backend
   (offscreen: it never presents).

   Binding rules (NGF_DESIGN.md, ROADMAP_v060.md s0 / s0.7 / s8): this file never reads PM4, never calls into or reads E6
   (e6_*, V., vimg_*), has no register-file model, no write-watch / page protection / coherence. The one ADDRESS lookup is the
   registry of surface memory ranges, filled only by the lifecycle events (used to resolve the destination of the engine's own
   streamed-mip copy 0xa23020 to its surface; a miss is COUNTED, never guessed). E6 is read only by ngf_res_compare.c, which
   reads this file's upload journal (g_nr_j) - this file knows nothing about it.

   Lifecycle events (eboot VAs; INVESTIGATION_T2 / S1 / C1; probe layout: registers saved by probe_emit_stub, P[32 + k]):
     0x9cf000 surface Init                 entry: rdi = surface; EXIT: address / size / T# are valid -> register + create the image
     0x9cc0c0 post-Init view container     entry: rsi = surface (RT-pool surfaces and display buffers) -> register (family pool)
     0x9ccc40 ReadFromStream               entry: rdi = surface; EXIT: the lump texels are in memory -> upload the resident levels
     0xab52f0 default textures             entry / EXIT: surfaces Init'ed on this thread inside it get their (memset) texels
     0x9cc630 surface dtor                 entry: rdi = surface -> destroy the image
     0xa2e5d0 batch destroy                counted (the batch frees through the dtor, verified by the live counts)
     0x9cea50 SetBase                      entry: rdi = surface, rsi = new address -> rebind (see below)
     0x9cd780 mip level resident           entry: rdi = surface -> its range / T# are re-read lazily (flip, next copy)
     0xa23020 GPU texel copy               entry: rsi = dst, rdx = src staging, ecx = bytes -> the mip levels inside dst get uploaded
     0x42a1b0 Scaleform HAL texture        COUNT only ("unsupported", layout unknown)
   SetBase (decision, review): the surface object is the identity; a changed base is an explicit memory re-assignment. Streamed
   asset surfaces (ReadFromStream seen) keep their image (base updated in place: the engine moves the T# as mips arrive).
   Every other surface keeps a per-(surface, base) image cache of NR_WAYS = 4 images (double-buffered arenas need 2); a base
   not in the cache creates an image in a free way or, when full, destroys the least recently used way (counted). The cached
   images are the bound on that memory; a VRAM budget (--ngf-res-vram-mb, default 4096) stops creating images beyond it (counted
   per family, the surface stays registered with no image = "unresolved"). The texels of a re-based (dynamic) image are checked
   once per flip with an ordinary content hash of the source bytes and re-uploaded only when they changed. */
#ifndef UD_NO_NATIVE
#include "../renderer/udr.h"
#include "../renderer/udr_desc.h"   /* v0.6.0 P0: native descriptor decoding (was udr_prod.h) */
#include "../renderer/udr_tile.h"

enum { NR_PC = 4096, NR_N = 1 << 17, NR_WAYS = 4, NR_REC = 512, NR_RING = 256, NR_PEND = 256, NR_UNS = 24, NR_JN = 1 << 18, NR_IR_LIMIT = 48 << 20 };
enum { NR_F_INIT, NR_F_POOL, NR_F_ASSET, NR_F_DEFAULT, NR_F_DYN, NR_F_UI, NR_NFAM };
enum { H_INIT, H_POSTINIT, H_READ, H_DEFAULT, H_DTOR, H_BATCHDEL, H_SETBASE, H_MIPRES, H_COPY, H_SCALEFORM, H_DROP, H_N };
static const struct { u32 va; u8 exit; const char *name; } g_nr_h[H_N] = {
    {0x9cf000, 1, "surface Init"}, {0x9cc0c0, 0, "post-Init view container"}, {0x9ccc40, 1, "ReadFromStream"}, {0xab52f0, 1, "default textures"},
    {0x9cc630, 0, "surface dtor"}, {0xa2e5d0, 0, "batch destroy"}, {0x9cea50, 0, "SetBase"}, {0x9cd780, 0, "mip level resident"},
    {0xa23020, 0, "GPU texel copy"}, {0x42a1b0, 1, "Scaleform HAL texture"}, {0xa16b40, 0, "streamed mip drop"} };
static const char *const g_nr_fam_name[NR_NFAM] = {"init (no texel event)", "pool", "asset", "default", "dynamic SetBase", "Scaleform"};

typedef struct { u64 base; UdrId id; u32 mask, w, h, fmt, nlev, dl, type, first; u64 hash, last, bytes; } NrWay;   /* first: the finest level the image holds (image mip j = level first + j) */
typedef struct {
    u64 tb;                        /* T# base (the second address key) */
    u64 surf, mem, size;           /* surf: surface object (0 empty, 1 tombstone); mem / size: [+0x40] / [+0x98] at the last event */
    u32 tw[8];                     /* T# copy at the last event */
    UdrTexDesc d;                  /* decoded (d.base = the current way's base) */
    NrWay way[NR_WAYS];
    u8 cur, fam, resize_pend, sd, live, pend_create; u32 sb_n;   /* sd: StreamedData present */
    u32 part_level; u64 part_size, part_cov; u8 *part;   /* a level that arrives in several copy chunks */
    u64 sb_nb; u8 tbq;             /* --ngf-res-tbsync: the last SetBase address; queued for a T# re-read */
    u8 rc_seen;                    /* w46_m9_36 --ngf-res-recheck: a draw description resolved to this image at least once */
    u8 pull_q, pull_on, pull_first; u64 pull_tick;   /* w46_m9_19 --ngf-res-pull: queued for a pull; the first level the latest bindings' descriptions allow, and when (submit-sync tick) */
    u32 gen;                       /* w46_m9_15: registration generation (unique per registration / re-registration): tells an old from a new surface at one address */
} NrImg;
typedef struct { u64 key; u32 slot; u32 pad; } NrMh;
typedef struct { u64 surf; u32 seq, tid; } NrRing;
typedef struct { u64 slot, ret, rdi; u32 id, seq0, tid, used; } NrRec;
typedef struct { u64 base; u32 mip, fam, w, h, fmt, matched; u64 hash; u32 ew, eh, slices, tm; } NrJ;   /* upload journal (compare reads it) */

typedef struct { u64 surf; u32 flags, sd, w, h, fam, nlev; } NrSbx;
static struct { u64 surf; u32 flip; } g_nr_pc[NR_PC]; static u32 g_nr_npc; static NrSbx g_nr_sbx[8]; static u32 g_nr_sbx_n;
static u64 g_nr_pc_over, g_nr_pc_created, g_nr_shrink, g_nr_grow, g_nr_sf_planes, g_nr_sf_same, g_nr_sf_bad, g_nr_sf_fail, g_nr_sf_deleg, g_nr_sf_rt;
static u64 g_nr_cp_unres_cls[5], g_nr_sb_use[4], g_nr_sb_sd[2], g_nr_sb_resz, g_nr_sb_surfs, g_nr_sb_asset_nosd, g_nr_cp_how[5], g_nr_cp_noimg;
static UdrCtx *g_nr_vk; static NrImg *g_nr_t; static NrMh *g_nr_mh; static NrJ *g_nr_j;
static UdrWriter g_nr_w, g_nr_x; static volatile u32 g_nr_lk, g_nr_wl, g_nr_rl;
/* w60_264 (--ngf-ir-passatomic, dev, OFF): one staging owner at a time (thread id); its pass records go to g_nr_st and are published at
   END_PASS in one piece. Counters: passes published, bytes, largest pass, owner waits, fallbacks (owner busy > 200 ms: direct emit). */
static int g_ngf_ir_pass; static volatile u32 g_nr_st_tid; static UdrWriter g_nr_st; static u64 g_nr_st_np, g_nr_st_b, g_nr_st_max, g_nr_st_w, g_nr_st_fb, g_nr_st_own;   /* own: upload / copy records the owner put inside its own open pass (the backend still rejects them) */
static volatile u64 g_nr_calls[H_N]; static u8 g_nr_inst[H_N];
static NrRec g_nr_rec[NR_REC]; static NrRing g_nr_ring[NR_RING]; static u32 g_nr_seq;
static u8 *g_nr_exit; static void *g_nr_log; static u64 g_nr_log_lines;
static u64 g_nr_resz[NR_PEND], g_nr_dyn[NR_PEND]; static u32 g_nr_nresz, g_nr_ndyn;
static UdrId g_nr_next_id = 1; static int g_nr_hash, g_nr_vram_mb = 4096;
static u64 g_nr_created[NR_NFAM], g_nr_destroyed[NR_NFAM], g_nr_over[NR_NFAM], g_nr_noimg[NR_NFAM];
static u64 g_nr_vram_est, g_nr_vram_peak;
static u64 g_nr_up_n[4], g_nr_up_b[4];   /* 0 lump read, 1 default textures, 2 streamed (copy), 3 dynamic (SetBase) */
static struct { u32 dfmt, nfmt, code; u64 n; } g_nr_uns[NR_UNS]; static u64 g_nr_uns_other, g_nr_uns_tot;
static u64 g_nr_unreadable, g_nr_up_unknown_surf, g_nr_tsharp_none, g_nr_msaa, g_nr_table_full, g_nr_idspace, g_nr_rec_full, g_nr_tail;
static u64 g_nr_sb_calls, g_nr_sb_changes, g_nr_sb_hit, g_nr_sb_new, g_nr_sb_evict, g_nr_sb_asset, g_nr_sb_unknown, g_nr_sb_pool;
static u64 g_nr_cp_n, g_nr_cp_bytes, g_nr_cp_unres, g_nr_cp_skip, g_nr_cp_part, g_nr_cp_partdrop, g_nr_cp_up;
static u64 g_nr_recreate, g_nr_reregister, g_nr_dtor_unknown, g_nr_pi_known, g_nr_pi_pool, g_nr_pi_other, g_nr_init_nomem, g_nr_dyn_over, g_nr_resz_over;
static u64 g_nr_dyn_checks, g_nr_dyn_same, g_nr_back_errs, g_nr_irfail, g_nr_flushes;
static u64 g_nr_t_cpu, g_nr_t_back, g_nr_t_frame, g_nr_t_frame_max, g_nr_flips, g_nr_lastcsv;

static u64 g_nr_lk_wait;   /* N45: cycles spent acquiring the registry lock (all callers) */
static void nr_lock(void) { u64 t = __builtin_ia32_rdtsc(); ngf_lock_c(&g_nr_lk, 2); __atomic_add_fetch(&g_nr_lk_wait, __builtin_ia32_rdtsc() - t, __ATOMIC_RELAXED); }
static void nr_unlock(void) { feas_unlock(&g_nr_lk); }
static u64 nr_ms(u64 ticks) { u64 f = plat_ticks_per_sec() / 1000; return f ? ticks / f : 0; }
static u64 nr_hash64(const u8 *p, u64 n) {   /* the same function as E6's replay-trace hash (nv_hash): 8-byte words, then bytes */
    u64 h = 0x9E3779B97F4A7C15ull ^ n, i = 0;
    for (; i + 8 <= n; i += 8) { u64 v; mem_copy(&v, p + i, 8); h = (h ^ v) * 0xff51afd7ed558ccdull; h ^= h >> 29; }
    for (; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}
static u64 ngf_res_hash64(const u8 *p, u64 n) { return nr_hash64(p, n); }

/* ----------------------------------------------------------------------------------------------- the backend (own device) */
static void *nr_grow(void *old, udr_u64 on, udr_u64 cap) { (void)on; return realloc(old, (size_t)cap); }
static void *nr_alloc(udr_u64 n) { return calloc(1, n ? (size_t)n : 1); }
static void nr_free(void *p) { free(p); }
static void nr_vk_log(const char *s) {   /* the backend's messages: Logs\captures\ngf_res_log.txt; the first ones on the console too */
    feas_lock(&g_nr_rl);
    if (g_nr_log) plat_write(g_nr_log, s);
    if (g_nr_log_lines++ < 12) { say("    [ngf-res] "); say(s); }
    feas_unlock(&g_nr_rl);
}
static int g_nr_pwin_on;   /* w46 P3 M8: the development window is NGF's present target */
static const UdrRetireOps *ngf_rtu_ops(void);   /* w46 M7 item 5 (ngf_retire_udr.c, after ngf_retire.c in the unity build) */
static u32 g_w50_fup; static u32 g_n269_ce; static u32 g_n271_fr;   /* n271 FRESH2 (--ngf-up-fresh2, dev, OFF): record-time ring copies (newly allocated circular / bulk / perm ranges) also go to the FRESHUP pre-command buffer */   /* n269 COPYENG (--ngf-copyeng 1|2, dev, OFF) */   /* w50 FRESHUP (--ngf-up-fresh, dev, OFF): TCHUNK copies (fresh ring ranges) uploaded at the start of their submission */
static u32 g_ngf_upb;   /* w47 S7: --ngf-up-batch (dev, default 0 = off): udr uploads share one barrier pair per run */
static int g_udr_clear_new;   /* w46_m9_18 --udr-clear-new (UDR_CFG_CLEAR_NEW) */
static int g_udr_ps_outmask;   /* w46_m9_27 R37 / R34 --udr-ps-outmask (udr_set_ps_outmask) */
static int g_udr_vma, g_udr_vma_trim;   /* w46_p2p3 M4 (P1CR_PLAN S5): --udr-vma, dev feasibility, default off: udr device memory through VMA (UDR_CFG_VMA) */
static int g_ngf_async; static u32 g_ngf_async_lag, g_ngf_async_lag_ms, g_ngf_c5_hshot;   /* w46_4: --ngf-async-lag-ms N, --ngf-c5-hshot K (dev) */   /* w46_3: --ngf-async-lag N (MB, dev test knob) */   /* w46_2 (P2 S1): --ngf-async */
static udr_u64 nr_ticks_ns(void) { u64 t = plat_ticks(), f = plat_ticks_per_sec(); return f ? (udr_u64)(t / f * 1000000000ull + t % f * 1000000000ull / f) : 0; }
static void nr_budget_log(u64 flip) {   /* w46 M6 (P3b, --ngf-budget-log N, dev, log only): every memory heap of NGF's device; budget / usage from
                                         VK_EXT_memory_budget when supported (any vendor, run-time detected), else heap sizes only */
    if (!g_nr_vk) return;
    UdrHeap h[16]; int n = udr_mem_heaps(g_nr_vk, h, 16); if (n <= 0) return;
    say("  NGF budget (flip "); say_dec((i64)flip); say(h[0].has_budget ? ", VK_EXT_memory_budget" : ", no budget extension: heap sizes only"); say("):");
    for (int i = 0; i < n; i++) { say(" heap "); say_dec(i); say(h[i].device_local ? " (device-local) " : " (host) "); say("size "); say_dec((i64)(h[i].size >> 20));
        if (h[i].has_budget) { say(" MB, budget "); say_dec((i64)(h[i].budget >> 20)); say(" MB, used "); say_dec((i64)(h[i].usage >> 20)); } say(" MB;"); }
    say("\n");
}
static void *nr_gipa(void) {
#ifdef _WIN32
    void *dll = LoadLibraryA("vulkan-1.dll"); return dll ? GetProcAddress(dll, "vkGetInstanceProcAddr") : 0;
#else
    void *l = dlopen("libvulkan.so.1", RTLD_NOW); return l ? dlsym(l, "vkGetInstanceProcAddr") : 0;
#endif
}
static void (*volatile g_nr_rbhook)(u32 tag, u32 w, u32 h, u32 fmt, const void *px, u64 bytes);   /* C5 (--ngf-c5-frame): the frame readbacks */
static void (*volatile g_nr_prehook)(void);   /* C5: run by the backend thread before it executes a swapped IR buffer */
static int (*volatile g_nr_dfhook)(u32 id);   /* P1c-R R17 (--ngf-p1cr, set by ngf_c5.c): 1 = this registry image destroy is deferred (the C5 window may still execute records that bind it) */
static void (*volatile g_nr_rghook)(u64 mem, u64 tb, u64 size);   /* (also declared above for nr_gone) P1c-R R18: a registered surface left the registry (C5 purges its base tables) */
static void nr_readback(void *user, udr_u32 tag, udr_u32 w, udr_u32 h, udr_u32 fmt, const void *px, udr_u64 bytes) { (void)user; if (g_nr_rbhook) g_nr_rbhook(tag, w, h, fmt, px, bytes); }
#include "ngf_pwin.c"   /* w46 P3 M8 (--ngf-present-win, dev, default OFF; class C, deleted with E6) */
static void w47_hi_setup(void);   /* w47 HOSTIMPORT */
static void w47_rk_setup(void);   /* w47 RCACHE (ngf_c5.c) */
static void w47_cw_setup(void);   /* w47 CWPOOL (ngf_c5.c) */
static int nr_vk_start(void) {
    { char p[300]; Sb s = {p, 0, sizeof p}; plat_mkdir(g_cap_dir); sb_s(&s, g_cap_dir); sb_s(&s, "/ngf_res_log.txt"); g_nr_log = plat_open_write(p);   /* N78: the folder may not exist yet (the log was silently lost) */
      if (!g_nr_log) { say("  NGF resources: could not open "); say(p); say(" - renderer messages after the first 12 lines are lost\n"); } }
    UdrHost host; h_memset(&host, 0, sizeof host);
    host.alloc = nr_alloc; host.free = nr_free; host.log = nr_vk_log; host.vk_get_instance_proc_addr = nr_gipa; host.readback = nr_readback; host.ticks = nr_ticks_ns;   /* no window: never presents (unless --ngf-present-win) */
    void *pw = 0;
#ifdef _WIN32
    if (g_ngf_only && g_opt_window) {   /* w46 M9 (--ngf-only, dev): NGF presents into the GAME window (E6's renderer is not started) */
        if (!g_win.hwnd) plat_window_open(); for (int i = 0; i < 300 && !g_win.hwnd; i++) plat_sleep_ms(10);
        if (g_win.hwnd) { pw = g_win.hwnd; host.present_hinstance = g_win.hinst; host.present_hwnd = pw; g_win.gdi_off = 1; } }
    else
#endif
    if (g_ngf_pwin) { pw = npw_open(); if (pw) { host.present_hinstance = g_npw_inst; host.present_hwnd = pw; } else say("  NGF --ngf-present-win: the development window could not be opened - off\n"); }   /* w46 P3 M8 */
    UdrConfig cfg = {(g_ngf_validate ? (udr_u32)UDR_CFG_VALIDATE : 0u) | (g_ngf_validate_sync ? (udr_u32)UDR_CFG_VALIDATE_SYNC : 0u) | (g_ngf_cube_arr ? (udr_u32)UDR_CFG_CUBE_AS_ARRAY : 0u) | (g_ngf_dev_sel ? (udr_u32)UDR_CFG_DEVICE_SELECT : 0u) | (g_ngf_async ? (udr_u32)UDR_CFG_ASYNC : 0u) | (g_ngf_vk_prof && g_ngf_vk_prof_dir ? (udr_u32)UDR_CFG_VK_PROFILE : 0u), 0, 0, g_ngf_dev_sel ? g_opt_gpu_sel : 0,
                     g_ngf_vk_prof_dir, g_ngf_vk_prof, g_ngf_async ? g_ngf_async_lag : 0u, g_ngf_async ? g_ngf_async_lag_ms : 0u};   /* w60_228v: simulated capabilities (dev, off) */
    if (g_udr_clear_new) cfg.flags |= UDR_CFG_CLEAR_NEW;   /* w46_m9_18 */
    if (g_w50_robust) cfg.flags |= UDR_CFG_ROBUST;   /* n202 ROBUST (dev, OFF) */
    if (g_w47_hi) cfg.flags |= UDR_CFG_HOSTIMPORT;   /* w47 HOSTIMPORT (dev, OFF) */
    if (g_w47_sb) cfg.flags |= UDR_CFG_SCOPED_BARRIER;   /* w47 SB (dev, OFF) */
    if (g_udr_vma) cfg.flags |= UDR_CFG_VMA;   /* w46 M4 */
    if (g_udr_vma && g_udr_vma_trim) cfg.flags |= UDR_CFG_VMA_TRIM;   /* w46 M5 */
    if (g_udr_vma) { cfg.retire = ngf_rtu_ops(); say(cfg.retire ? "  --udr-vma: VK_OBJECT releases through the release module (ngf_retire.c, NGF completion serial)\n" : "  --udr-vma: no release module for VK_OBJECT (needs --ngf-retire --ngf-retire-kinds vk) - udr's dead list\n"); }   /* w46 M7 item 5 */
    cfg.upbatch = g_ngf_upb;   /* w47 S7 (dev, default 0 = off) */
    cfg.copyeng = g_n269_ce;   /* n269 COPYENG */
    cfg.freshup = g_w50_fup;   /* w50 FRESHUP (dev, default 0 = off) */
    cfg.sim_vram_mb = g_udr_sim_vram_mb;   /* w46 M6 item 2 (--udr-sim-vram-mb, dev, default 0 = off) */
    if (pw) { cfg.flags |= UDR_CFG_P3_PRESENT; cfg.present_mode = g_ngf_pwin_mode; cfg.acquire_ms = g_ngf_pwin_acq_ms; }   /* w46 P3 M5 / M8 */
    if (g_ngf_vk_prof && !g_ngf_vk_prof_dir) say("  NGF: --ngf-vk-profile needs --ngf-vk-profile-dir - simulation NOT active\n");   /* N77: --ngf-validate (development only) */
    g_nr_vk = udr_create(&host, &cfg);
    if (!g_nr_vk) { say("  NGF resources: Vulkan device could not be created (see ngf_res_log.txt) - not installed\n"); return 0; }
    g_nr_w.grow = nr_grow; g_nr_x.grow = nr_grow; g_nr_st.grow = nr_grow;   /* w60_264 */
    if (g_w47_hi) w47_hi_setup();   /* w47 HOSTIMPORT (dev, OFF): STARTUP confirmation line + the import hook for new game memory */
    if (g_w47_rk) w47_rk_setup();   /* w47 RCACHE (--ngf-c5-rcache, dev, OFF): STARTUP confirmation line */
    if (g_w47_cw) w47_cw_setup();   /* w47 CWPOOL (dev, OFF): STARTUP confirmation line */
    if (g_w47_wx) say("w47 WRINDEX (--ngf-c5-wrindex, dev EXPERIMENT): ACTIVE - sorted interval index (bisection + running max end) replaces the linear GPU-written range scan; same first-match answer\n");
    if (g_w47_wxv) say("w47 WRCHECK (--ngf-c5-wrcheck, dev): ACTIVE - the linear scan runs beside WRFILTER / WRINDEX on every lookup; mismatches counted and resolved to the linear answer\n");
    if (g_w47_wf) say("w47 WRFILTER (--ngf-c5-wrfilter, dev EXPERIMENT): ACTIVE - exact 64 KB block filter in front of the GPU-written range scan of every C5 read copy (c5_copy_i, lazyhash, wwskip): an unmarked start block skips the scan\n");
    if (g_w47_sb) say("w47 SCOPEDBAR (--ngf-barrier-scoped, dev EXPERIMENT): ACTIVE - pass-to-pass barriers become attachment barriers (src = the stages that touched the targets, dst = fragment tests + colour output), uploads get a pre barrier only on touched bytes and one closing TRANSFER barrier per run; unproven cases keep the full barrier (counted)\n");
    if (g_w47_fx) { say(g_ngf_p1cr ? "w47 FRESHIDX (--ngf-c5-freshidx, dev EXPERIMENT): ACTIVE - the fresh registry-texture key (base, description) is found through a 4096-slot index validated under c5_lock instead of the 1024-key linear scan (miss / stale slot -> linear scan as before); the C5 render-target / depth-base pre-checks of a fresh binding take c5_lock once instead of twice" : "w47 FRESHIDX (--ngf-c5-freshidx, dev EXPERIMENT): NOT ACTIVE - needs --ngf-p1cr (the keyed dyntex table)"); say(g_ngf_p1cr && g_w47_fxv ? "; VERIFY ON (--ngf-c5-freshidx-verify: every indexed hit also scanned, MISMATCHES must be 0)\n" : "\n"); }
    if (g_w47_xr) { say("w47 EXACT (--ngf-c5-exact, dev EXPERIMENT): ACTIVE - read-only buffer bindings whose shader reads only constant offsets (from each variant's SPIR-V) are copied / mapped up to that exact reach instead of the declared size or the 4 KB pointer-table size; unknown reach keeps the declared size");
        say(g_w47_xrc ? "; CHECK ACTIVE (--ngf-c5-exact-check): every variant translated in this run is compared with the GCN use list, a mismatch keeps the declared size\n" : "\n"); }
    if (g_w47_ico) { say("w47 COPYOUT (--ngf-ir-copyout, dev EXPERIMENT): ACTIVE - IR records with >= 4096 data bytes (C5 ring copies, uploads, staged passes) reserve their place under the IR writer lock and copy their bytes in after releasing it; buffer growth and the executor swap wait for in-flight copies\n"); }
    say(pw ? "  NGF resources: own Vulkan device (udr backend, + P3 present into the development window) on " : "  NGF resources: own Vulkan device (udr backend, offscreen) on "); say(udr_device_name(g_nr_vk)); say("\n");
    if (pw) { g_nr_pwin_on = 1; say("  NGF --ngf-present-win (development, class C): NGF's frames are presented into a second window, mode "); say(g_ngf_pwin_mode == 1 ? "MAILBOX" : g_ngf_pwin_mode == 2 ? "IMMEDIATE" : g_ngf_pwin_mode == 3 ? "FIFO_RELAXED" : "FIFO");
        say(" (FIFO if not offered), acquire timeout "); say_dec((i64)(g_ngf_pwin_acq_ms ? g_ngf_pwin_acq_ms : 1000)); say(" ms"); say(g_ngf_async ? ", asynchronous present (--ngf-async)" : ", synchronous present"); say("\n"); }
    return 1;
}
/* The backend runs on its own thread (big stack: the Vulkan driver is never entered from a game thread / fiber). Producers append
   IR under g_nr_wl; the executor swaps the buffer out every ~2 ms and executes it. udr_finish (waits for the GPU, bounds the
   backend's staging memory) every 16 MB of IR and once per flip (g_nr_kick). A producer that finds the buffer full waits (backpressure). */
/* w47 COPYOUT (--ngf-ir-copyout, dev EXPERIMENT, OFF): a record with >= W47_IO_MIN data bytes reserves its place (header, fixed part and
   padding written) UNDER g_nr_wl - so the stream order is exactly the order of the lock, as before - and copies its data in AFTER the lock is
   released; g_w47_iof counts such copies in flight. Nothing may move or hand over the buffer while one is in flight: a reservation that would
   grow (reallocate) the buffer, and the executor's swap, first wait (holding the lock) until g_w47_iof is 0. In-flight copies never take the
   lock, so the wait always ends. No record, order, synchronisation or lifetime semantics change; only where the bytes are copied. */
enum { W47_IO_MIN = 4096 };
static volatile u32 g_w47_iof;
static volatile u64 g_w47_ioc[8];   /* 0 records copied out, 1 their bytes, 2 records copied under the lock (small / growth / failed), 3 their bytes,
                                       4 growth waits, 5 swap waits, 6 pass publishes copied out, 7 their bytes */
static void w47_io_quiesce(int why) {   /* (g_nr_wl held) wait until no copy is in flight */
    if (!__atomic_load_n(&g_w47_iof, __ATOMIC_ACQUIRE)) return;
    __atomic_add_fetch(&g_w47_ioc[why], 1, __ATOMIC_RELAXED);
    while (__atomic_load_n(&g_w47_iof, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
}
static volatile u32 g_nr_busy, g_nr_kick, g_nr_snap_req, g_nr_snap_ok; static UdrStats g_nr_stat; static volatile u64 g_nr_ir_over, g_nr_room_waits;
static WINAPI u32 nr_thread(void *arg) {
    NgfTag *tg = ngf_ttag("resource backend");
    (void)arg; u64 since = 0, errs_seen = 0; int logged = 0;
    for (;;) {
        int got = 0; tg->iters++; u64 tb0 = __builtin_ia32_rdtsc();
        ngf_lock_c(&g_nr_wl, 1);
        if (g_w47_ico && g_nr_w.n) w47_io_quiesce(5);   /* w47 COPYOUT: never hand over a buffer with a copy in flight */
        if (g_nr_w.n) { UdrWriter t = g_nr_w; g_nr_w = g_nr_x; g_nr_x = t; g_nr_w.n = 0; got = 1; __atomic_store_n(&g_nr_busy, 1, __ATOMIC_RELEASE); }
        feas_unlock(&g_nr_wl);
        if (got) {
            u64 t0 = plat_ticks();
            if (g_nr_prehook) g_nr_prehook();
            if (!udr_ev) udr_ev = w50_ev;   /* n409 PERF (measurement only) */ udr_dz = (g_ngf_c5_probeps == 0x7fa || N420_DZ() /* n468 / n420 */) ? 1 : g_ngf_c5_probeps == 0x7fb ? 2 : 0;   /* n411 PERF */ w50_ev(11, g_nr_x.n, 0); u64 e = udr_execute(g_nr_vk, g_nr_x.p, g_nr_x.n); w50_ev(12, 0, 0); since += g_nr_x.n; g_nr_x.n = 0; g_nr_flushes++;
            if (e != errs_seen) { g_nr_back_errs += e - errs_seen; if (logged++ < 20) { say("    [ngf-res] backend error: "); say(udr_last_error(g_nr_vk)); say("\n"); } errs_seen = e; }
            __atomic_add_fetch(&g_nr_t_back, plat_ticks() - t0, __ATOMIC_RELAXED);
        }
        if (__atomic_load_n(&g_nr_kick, __ATOMIC_ACQUIRE) || since > (16u << 20)) {
            u64 t0 = plat_ticks(); if (g_ngf_async) udr_flush(g_nr_vk); else udr_finish(g_nr_vk); since = 0; __atomic_store_n(&g_nr_kick, 0, __ATOMIC_RELEASE);   /* w46_2: no wait per flip with --ngf-async */
            __atomic_add_fetch(&g_nr_t_back, plat_ticks() - t0, __ATOMIC_RELAXED);
        }
        if (__atomic_load_n(&g_nr_snap_req, __ATOMIC_ACQUIRE)) { g_nr_stat = *udr_stats(g_nr_vk); __atomic_store_n(&g_nr_snap_ok, 1, __ATOMIC_RELEASE); __atomic_store_n(&g_nr_snap_req, 0, __ATOMIC_RELEASE); }
        if (got) { __atomic_store_n(&g_nr_busy, 0, __ATOMIC_RELEASE); tg->jobs++; tg->busy += __builtin_ia32_rdtsc() - tb0; } else { tg->sleeps++; plat_sleep_ms(2); }
    }
    return 0;
}
/* wait until everything recorded has been executed and the GPU is idle; then (want_stats) take the backend's statistics */
static void nr_drain(int want_stats) {
    for (int k = 0; k < 20000; k++) {
        ngf_lock_c(&g_nr_wl, 1); int idle = !g_nr_w.n && !__atomic_load_n(&g_nr_busy, __ATOMIC_ACQUIRE); feas_unlock(&g_nr_wl);
        if (idle) break;
        plat_sleep_ms(1);
    }
    __atomic_store_n(&g_nr_kick, 1, __ATOMIC_RELEASE);
    for (int k = 0; k < 20000 && __atomic_load_n(&g_nr_kick, __ATOMIC_ACQUIRE); k++) plat_sleep_ms(1);
    if (want_stats) { __atomic_store_n(&g_nr_snap_ok, 0, __ATOMIC_RELEASE); __atomic_store_n(&g_nr_snap_req, 1, __ATOMIC_RELEASE); for (int k = 0; k < 20000 && !__atomic_load_n(&g_nr_snap_ok, __ATOMIC_ACQUIRE); k++) plat_sleep_ms(1); }
}
/* one IR record: 8-byte header + fixed struct + data padded to 4 (copied once into the buffer) */
/* N46: backpressure for a large record, called WITHOUT the registry lock: wait (up to 5 s) until the stream has room */
/* w50 IRROOM (--ngf-ir-room MB, dev, OFF): the soft limit of the resource IR stream in MB (default 48) and, while it is full, the producer
   re-checks after a thread yield for up to ~2 ms before falling back to the 1 ms sleeps (a Sleep(1) costs 1-2 ms of game-thread time per
   wait, and the stream is handed to the backend as soon as it finishes the previous batch). Order / content of the stream unchanged. */
static u64 g_w50_irlim; static volatile u64 g_w50_iry[2];   /* [0] room found after yields, [1] yields */
static u64 nr_ir_limit(void) { return g_w50_irlim ? g_w50_irlim : (u64)NR_IR_LIMIT; }
static void nr_room_wait(u64 bytes) {
    u64 lim = nr_ir_limit(), t0 = 0, tps = 0;
    for (int spin = 0; spin <= 5000; spin++) {
        ngf_lock_c(&g_nr_wl, 1); int ok = g_nr_w.n + bytes <= lim || !g_nr_w.n; feas_unlock(&g_nr_wl);
        if (ok) { if (t0) __atomic_add_fetch(&g_w50_iry[0], 1, __ATOMIC_RELAXED); return; }
        if (g_w50_irlim) { if (!t0) { t0 = plat_ticks(); tps = plat_ticks_per_sec(); }
            if (plat_ticks() - t0 < tps / 500) { __atomic_add_fetch(&g_w50_iry[1], 1, __ATOMIC_RELAXED); pt_yield(); spin--; continue; } }
        { u64 rw0_ = __builtin_ia32_rdtsc(); plat_sleep_ms(1); g_nr_room_waits++; if (g_w50_sp) __atomic_add_fetch(&g_w50_spt[31], __builtin_ia32_rdtsc() - rw0_, __ATOMIC_RELAXED); }   /* n221 SUBPROF: IR-room sleeps */
    }
}
static void nr_put(UdrWriter *w, u32 op, const void *fixed, u32 fb, const void *var, u64 vb, u64 total) {   /* w60_264: one record into w */
    u8 *d = (u8 *)udr_w_reserve(w, total);
    if (!d) { g_nr_irfail++; w->failed = 0; return; }
    UdrRec r = {op, (u32)total}; mem_copy(d, &r, 8); mem_copy(d + 8, fixed, fb);
    if (vb) { mem_copy(d + 8 + fb, var, vb); for (u64 k = vb; k & 3; k++) d[8 + fb + k] = 0; }
}
static void nr_st_publish(void) {   /* w60_264: the staged pass into the stream in one piece (one lock), then the owner is free */
    u64 n = g_nr_st.n;
    if (n) { ngf_lock_c(&g_nr_wl, 1);
        if (g_nr_w.n + n > nr_ir_limit() && g_nr_w.n) g_nr_ir_over++;
        if (g_w47_ico && n >= W47_IO_MIN && !g_nr_w.failed && g_nr_w.n + n <= g_nr_w.cap) {   /* w47 COPYOUT: reserve here, copy after the unlock */
            u8 *d = (u8 *)udr_w_reserve(&g_nr_w, n); __atomic_add_fetch(&g_w47_iof, 1, __ATOMIC_RELAXED); feas_unlock(&g_nr_wl);
            mem_copy(d, g_nr_st.p, n); __atomic_sub_fetch(&g_w47_iof, 1, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_w47_ioc[6], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_ioc[7], n, __ATOMIC_RELAXED); }
        else {
        if (g_w47_ico && g_nr_w.n + n > g_nr_w.cap) w47_io_quiesce(4);   /* w47 COPYOUT: no reallocation under an in-flight copy */
        u8 *d = (u8 *)udr_w_reserve(&g_nr_w, n); if (!d) { g_nr_irfail++; g_nr_w.failed = 0; } else mem_copy(d, g_nr_st.p, n);
        feas_unlock(&g_nr_wl); } }
    g_nr_st_np++; g_nr_st_b += n; if (n > g_nr_st_max) g_nr_st_max = n; g_nr_st.n = 0;
    __atomic_store_n(&g_nr_st_tid, 0, __ATOMIC_RELEASE);
}
#include "ngf_life.c"   /* w46_m9_22 --ngf-life (dev, default OFF; class C, measurement only): image lifecycle verdicts at the IR emit point */
static volatile u32 g_r3_iwn; static void r3_iw_note(u32 op, const void *fixed);   /* n602 (test only): writes to a place whose upload was left out */
static void nr_emit(u32 op, const void *fixed, u32 fb, const void *var, u64 vb) {
    if (g_r3_iwn) r3_iw_note(op, fixed);
    u64 total = 8 + fb + ((vb + 3) & ~3ull);
    if (g_w50_tl_b) __atomic_add_fetch(&g_w50_irb[op & 63], total, __ATOMIC_RELAXED);   /* w50 TIMELINE (dev) */
    if (g_w50_tl_b) __atomic_add_fetch(&g_w50_irb[op & 63], total, __ATOMIC_RELAXED);   /* w50 TIMELINE (dev) */
    if (g_ngf_life) nl_op(op, fixed, fb, var, vb);
    if (__atomic_load_n(&g_w47_tlrn, __ATOMIC_ACQUIRE) && (op == UDR_OP_IMAGE_WRITE || op == UDR_OP_IMAGE_COPY)) { u32 dst_ = op == UDR_OP_IMAGE_WRITE ? ((const UdrImageWrite *)fixed)->image : ((const UdrImageCopy *)fixed)->dst;
        for (u32 i_ = 0; i_ < g_w47_tlrn && i_ < 16; i_++) if (g_w47_tlr[i_] == dst_) { __atomic_add_fetch(&g_w47_tl_conf, 1, __ATOMIC_RELAXED); break; } }   /* w47 TWINLAZY verify */
    if (g_ngf_ir_pass) { u32 me = GetCurrentThreadId(), own = __atomic_load_n(&g_nr_st_tid, __ATOMIC_ACQUIRE);
        if (own == me) { if (op == UDR_OP_IMAGE_WRITE || op == UDR_OP_BUFFER_WRITE || op == UDR_OP_IMAGE_COPY) g_nr_st_own++;
            nr_put(&g_nr_st, op, fixed, fb, var, vb, total); if (op == UDR_OP_END_PASS) nr_st_publish(); return; }
        if (op == UDR_OP_BEGIN_PASS) { int got = 0, waited = 0; u64 t0 = 0;
            for (;;) { u32 z = 0; if (__atomic_compare_exchange_n(&g_nr_st_tid, &z, me, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) { got = 1; break; }
                if (!waited) { waited = 1; __atomic_add_fetch(&g_nr_st_w, 1, __ATOMIC_RELAXED); t0 = plat_ticks(); }
                if (plat_ticks() - t0 > plat_ticks_per_sec() / 5) break;
                plat_sleep_ms(0); }
            if (got) { g_nr_st.n = 0; nr_put(&g_nr_st, op, fixed, fb, var, vb, total); return; }
            __atomic_add_fetch(&g_nr_st_fb, 1, __ATOMIC_RELAXED); } }
    /* N46: NO waiting here - every caller holds the registry lock (g_nr_lk), and sleeping on backpressure with it held stalled
       the game's draw path (84 s of lock wait in ch1). Backpressure is applied BEFORE the lock (nr_room_wait); a record that still
       finds the stream over the soft limit goes over it (counted). */
#if NGF_PROF   /* w47 P61 (profile builds only): [11] IR writer lock wait, [12] held (reserve + copy-in), [13] bytes, [14] calls */
    u64 e0_ = __builtin_ia32_rdtsc();
#endif
    ngf_lock_c(&g_nr_wl, 1);
#if NGF_PROF
    u64 e1_ = __builtin_ia32_rdtsc(); __atomic_add_fetch(&g_w47_dp[11], e1_ - e0_, __ATOMIC_RELAXED);
#endif
    if (g_nr_w.n + total > nr_ir_limit() && g_nr_w.n) g_nr_ir_over++;
    if (g_w47_ico) {   /* w47 COPYOUT (--ngf-ir-copyout, dev, OFF) */
        if (vb >= W47_IO_MIN && !g_nr_w.failed && g_nr_w.n + total <= g_nr_w.cap) {
            u8 *q = (u8 *)udr_w_reserve(&g_nr_w, total);   /* (fits: no reallocation) */
            UdrRec r = {op, (u32)total}; mem_copy(q, &r, 8); mem_copy(q + 8, fixed, fb); for (u64 k = vb; k & 3; k++) q[8 + fb + k] = 0;
            __atomic_add_fetch(&g_w47_iof, 1, __ATOMIC_RELAXED);
#if NGF_PROF
            __atomic_add_fetch(&g_w47_dp[12], __builtin_ia32_rdtsc() - e1_, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_dp[13], total, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_dp[14], 1, __ATOMIC_RELAXED);
#endif
            feas_unlock(&g_nr_wl);
            mem_copy(q + 8 + fb, var, vb); __atomic_sub_fetch(&g_w47_iof, 1, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_w47_ioc[0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_ioc[1], vb, __ATOMIC_RELAXED);
            return; }
        if (g_nr_w.n + total > g_nr_w.cap) w47_io_quiesce(4);   /* no reallocation under an in-flight copy */
        __atomic_add_fetch(&g_w47_ioc[2], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_ioc[3], vb, __ATOMIC_RELAXED); }
    u8 *d = (u8 *)udr_w_reserve(&g_nr_w, total);
    if (!d) { g_nr_irfail++; g_nr_w.failed = 0; }
    else {
        UdrRec r = {op, (u32)total}; mem_copy(d, &r, 8); mem_copy(d + 8, fixed, fb);
        if (vb) { mem_copy(d + 8 + fb, var, vb); for (u64 k = vb; k & 3; k++) d[8 + fb + k] = 0; }
    }
#if NGF_PROF
    __atomic_add_fetch(&g_w47_dp[12], __builtin_ia32_rdtsc() - e1_, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_dp[13], total, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_dp[14], 1, __ATOMIC_RELAXED);
#endif
    feas_unlock(&g_nr_wl);
}

/* ----------------------------------------------------------------------------------------------- registry (g_nr_lk) */
#define NR_HASH(k) ((u32)(((k) >> 4) * 0x9E3779B97F4A7C15ull >> 47) & (NR_N - 1))
static u32 nr_slot(const NrImg *i) { return (u32)(i - g_nr_t); }
static u32 g_nr_gen_ctr, g_nr_life_on; static u64 g_nr_li_newer, g_nr_li_newer_cp, g_nr_li_move;   /* w46_m9_15 (--ngf-res-life): g_nr_life_on mirrors g_nr_life (declared below) */
static u32 g_nr_life_m = 31;   /* w46_m9_17 --ngf-res-life-mask N: 1 re-base re-reads, 2 texel-copy check, 4 re-registration purge, 8 newest registration among ASSET surfaces at one address, 16 purge of a moved asset's old range */
static u64 g_nr_li_wbpend, g_nr_li_wbovf;   /* w46_m9_16: counted by ngf_mem.c */
/* w46_m9_16 (--ngf-res-life) IDENTITY for the renderer's address-keyed tables: every range whose surface left the registry, was replaced
   by another registration or moved gets a sequence number here. A table entry remembers the sequence at which it was made; it is the
   same resource only while no later logged range covers its base (ngf_res_same). The deferred purge (in-flight GPU work keeps its
   images) still removes the entry later; the check stops it being HANDED OUT to new records in between. */
enum { NR_PL_N = 2048 };
static struct { u64 mem, tb, size; } g_nr_pl[NR_PL_N]; static volatile u32 g_nr_pseq; static u64 g_nr_li_stale, g_nr_li_plwrap;
static void nr_gone(u64 mem, u64 tb, u64 size) {   /* g_nr_lk held */
    if (g_nr_life_on && size) { u32 s = g_nr_pseq; g_nr_pl[s & (NR_PL_N - 1)].mem = mem; g_nr_pl[s & (NR_PL_N - 1)].tb = tb; g_nr_pl[s & (NR_PL_N - 1)].size = size; __atomic_store_n(&g_nr_pseq, s + 1, __ATOMIC_RELEASE); }
    if (g_nr_rghook) g_nr_rghook(mem, tb, size); }
static u32 ngf_res_pseq(void) { return __atomic_load_n(&g_nr_pseq, __ATOMIC_ACQUIRE); }
static int ngf_res_same(u64 base, u32 *seq) {   /* 1 = an entry made at *seq for this base still names the same resource (*seq is brought up to date) */
    u32 now = __atomic_load_n(&g_nr_pseq, __ATOMIC_ACQUIRE); if (!g_nr_life_on || *seq == now) return 1;
    if (now - *seq > NR_PL_N) { __atomic_add_fetch(&g_nr_li_plwrap, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_nr_li_stale, 1, __ATOMIC_RELAXED); return 0; }   /* older than the log: not provable - treated as another resource */
    for (u32 s = *seq; s != now; s++) { u64 m = g_nr_pl[s & (NR_PL_N - 1)].mem, t = g_nr_pl[s & (NR_PL_N - 1)].tb, z = g_nr_pl[s & (NR_PL_N - 1)].size;
        if ((m && base >= m && base < m + z) || (t && base >= t && base < t + z)) { __atomic_add_fetch(&g_nr_li_stale, 1, __ATOMIC_RELAXED); return 0; } }
    *seq = now; return 1; }
static NrImg *nr_find(u64 s) {
    u32 h = NR_HASH(s);
    for (u32 n = 0; n < NR_N; n++, h = (h + 1) & (NR_N - 1)) { u64 k = g_nr_t[h].surf; if (k == s) return &g_nr_t[h]; if (!k) return 0; }
    return 0;
}
/* N47: the LIVE images as a dense list of {memory address, T# base, size, slot} (g_nr_lk held for every change), so a range lookup
   (nr_by_mem's fallback for FastCopy destinations) scans the ~3k live images instead of all NR_N table slots. N46/N47: that full
   scan under the registry lock (12k copies in ch1) was the 84-88 s of lock wait on the draw path. g_nr_lix: slot -> list index + 1
   (kept outside NrImg: re-registration memsets the image). */
typedef struct { u64 mem, tb, size; u32 slot, pad; } NrLive;
static NrLive *g_nr_lv; static u32 *g_nr_lix; static u32 g_nr_nlv;
static void nr_live_sync(const NrImg *i) {
    if (!g_nr_lv) return;
    u32 sl = (u32)(i - g_nr_t), x = g_nr_lix[sl];
    if (i->surf <= 1) {   /* not live: remove (swap with the last) */
        if (!x) return;
        NrLive *last = &g_nr_lv[--g_nr_nlv];
        if (x - 1 != g_nr_nlv) { g_nr_lv[x - 1] = *last; g_nr_lix[last->slot] = x; }
        g_nr_lix[sl] = 0; return;
    }
    if (!x) { if (g_nr_nlv >= NR_N) return; x = ++g_nr_nlv; g_nr_lix[sl] = x; }
    NrLive *e = &g_nr_lv[x - 1]; e->mem = i->mem; e->tb = i->tb; e->size = i->size; e->slot = sl;
}
static NrImg *nr_add(u64 s, int *fresh) {
    u32 h = NR_HASH(s), at = ~0u;
    for (u32 n = 0; n < NR_N; n++, h = (h + 1) & (NR_N - 1)) {
        u64 k = g_nr_t[h].surf;
        if (k == s) { *fresh = 0; return &g_nr_t[h]; }
        if (k == 1 && at == ~0u) at = h;
        if (!k) { if (at == ~0u) at = h; break; }
    }
    if (at == ~0u) { g_nr_table_full++; return 0; }
    NrImg *e = &g_nr_t[at]; h_memset(e, 0, sizeof *e); e->surf = s; e->live = 1; e->gen = ++g_nr_gen_ctr; *fresh = 1; nr_live_sync(e); return e;
}
/* address -> slot hash (tombstones). Every surface is indexed under BOTH its memory address ([+0x40]) and its T# base (they differ for
   end-based / mode-1 surfaces); several surfaces may share an address (aliasing) */
/* N49: per-address generation buckets. Bumped (g_nr_lk held) whenever what an address maps to may change: index add / delete,
   way create / destroy, the current way, the description. A reader caches (address -> format) with its bucket generation and
   re-looks only when the bucket moved (instead of once per flip). */
static volatile u32 g_nr_bgen[65536];   /* review 27 Nov: 4096 buckets for ~3k images x 3 keys gave frequent false invalidations */
static u32 nr_bk(u64 key) { return (u32)(((key >> 8) * 0x9E3779B97F4A7C15ull) >> 48) & 65535; }
static void nr_bump(u64 key) { if (key) __atomic_add_fetch(&g_nr_bgen[nr_bk(key)], 1, __ATOMIC_RELEASE); }
static void nr_bump_img(const NrImg *i) { nr_bump(i->mem); nr_bump(i->tb); nr_bump(i->d.base); }
static u32 ngf_res_bgen(u64 key) { return __atomic_load_n(&g_nr_bgen[nr_bk(key)], __ATOMIC_ACQUIRE); }
static void nr_mh_del(u64 key, u32 slot) {
    nr_bump(key);
    if (!key) return;
    u32 h = NR_HASH(key) & (2 * NR_N - 1);
    for (u32 n = 0; n < 2 * NR_N; n++, h = (h + 1) & (2 * NR_N - 1)) { NrMh *e = &g_nr_mh[h]; if (!e->key) return; if (e->key == key && e->slot == slot) { e->key = 1; return; } }
}
static void nr_mh_put(u64 key, u32 slot) {
    nr_bump(key);
    if (!key) return;
    u32 h = NR_HASH(key) & (2 * NR_N - 1);
    for (u32 n = 0; n < 2 * NR_N; n++, h = (h + 1) & (2 * NR_N - 1)) { NrMh *e = &g_nr_mh[h]; if (e->key <= 1) { e->key = key; e->slot = slot; return; } }
}
/* retired keys: the addresses a surface was indexed under before it moved (why 1) or was destroyed (why 2); a copy destination that matches
   none of the live keys is classified against them (stale / dead / never registered) */
typedef struct { u64 key, size; u32 why, pad; } NrRet;
static NrRet g_nr_ret[8192]; static u32 g_nr_ret_n;
static void nr_key_retire(u64 key, u64 size, u32 why) { if (!key) return; NrRet *r = &g_nr_ret[g_nr_ret_n++ & 8191]; r->key = key; r->size = size; r->why = why; }
static void nr_set_mem(NrImg *i, u64 mem) { if (i->mem == mem) { nr_live_sync(i); return; }
    if (g_nr_life_on && (g_nr_life_m & 16) && i->mem && i->fam == NR_F_ASSET) { nr_gone(i->mem, 0, i->size); g_nr_li_move++; }   /* w46_m9_15 / 16 */
    nr_mh_del(i->mem, nr_slot(i)); nr_key_retire(i->mem, i->size, 1); i->mem = mem; nr_mh_put(mem, nr_slot(i)); nr_live_sync(i); }
static void nr_set_tb(NrImg *i, u64 tb) { if (i->tb == tb) { nr_live_sync(i); return; } nr_mh_del(i->tb, nr_slot(i)); nr_key_retire(i->tb, i->size, 1); i->tb = tb; nr_mh_put(tb, nr_slot(i)); nr_live_sync(i); }
/* the surface registered at address dst under either key (a pending resize / streamed one first), else the one whose range
   [mem, mem + size) or [T# base, T# base + size) contains it. how: 1 memory address, 2 T# base, 3 range by memory, 4 range by T# base. */
static NrImg *nr_by_mem(u64 dst, int *how) {
    NrImg *best = 0; u32 h = NR_HASH(dst) & (2 * NR_N - 1);
    for (u32 n = 0; n < 2 * NR_N; n++, h = (h + 1) & (2 * NR_N - 1)) {
        NrMh *e = &g_nr_mh[h]; if (!e->key) break;
        if (e->key == dst) { NrImg *c = &g_nr_t[e->slot]; if (c->surf > 1 && (!best || c->resize_pend || (c->fam == NR_F_ASSET && best->fam != NR_F_ASSET))) best = c;
            else if (g_nr_life_on && (g_nr_life_m & 8) && c->surf > 1 && best && c != best && c->fam == NR_F_ASSET && c->fam == best->fam && !best->resize_pend && c->gen > best->gen) { best = c; g_nr_li_newer_cp++; } }   /* w46_m9_15 */
    }
    if (best) { *how = best->mem == dst ? 1 : 2; return best; }
    for (u32 k = 0; k < g_nr_nlv; k++) { const NrLive *v = &g_nr_lv[k];   /* N47: live images only (was all NR_N slots) */
        if (v->mem && dst >= v->mem && dst < v->mem + v->size) { NrImg *c = &g_nr_t[v->slot]; if (!best || c->fam == NR_F_ASSET) { best = c; *how = 3; } }
        else if (v->tb && dst >= v->tb && dst < v->tb + v->size && !best) { best = &g_nr_t[v->slot]; *how = 4; } }
    return best;
}
static int ngf_res_family_at(u64 addr) {   /* for the compare module: the family of the surface that holds this address, -1 = none */
    int how = 0; nr_lock(); NrImg *c = nr_by_mem(addr, &how); int f = c ? (int)c->fam : -1; nr_unlock(); return f;
}

/* C3 (ngf_shader.c): the image registered for a render-target base - the address hash only (it runs per draw; a miss does NOT scan the table).
   Fills the UdrFormat, the T#'s size and its sample flag. 1 = found (an image or at least a decoded format), 0 = not registered. */
static int ngf_res_rt_lookup(u64 base, u32 *fmt, u32 *w, u32 *h, int *msaa) {
    int ok = 0;
    nr_lock();
    u32 hh = NR_HASH(base) & (2 * NR_N - 1);
    for (u32 n = 0; n < 2 * NR_N; n++, hh = (hh + 1) & (2 * NR_N - 1)) {
        NrMh *e = &g_nr_mh[hh]; if (!e->key) break;
        if (e->key == base) { NrImg *c = &g_nr_t[e->slot]; if (c->surf <= 1) continue;
            const NrWay *y = &c->way[c->cur]; u32 f = y->id ? y->fmt : c->d.fmt;
            if (f) { *fmt = f; *w = y->id ? y->w : c->d.w; *h = y->id ? y->h : c->d.h; *msaa = c->d.msaa; ok = 1; break; } }
    }
    nr_unlock();
    return ok;
}
/* ---------------------------------------------------------------- w47 HOSTIMPORT (--ngf-hostimport, dev EXPERIMENT, default OFF)
   In-place game-memory binding (user approval 10 Dec 2026; isolated experiment, not a default). Game memory registered AFTER the NGF
   device exists is imported into Vulkan (udr_host_import, VK_EXT_external_memory_host) by the thread that maps it, before the game has
   the address (the import probes each page: doing it later could race the game's first writes - the earlier renderer's t107 rule).
   Memory registered before the device is never imported (it stays on the copy path; counted). C5 read-only buffer bindings that lie
   inside one import, at the device's offset alignment, bind it in place instead of a per-draw copy; everything else (written
   bindings, misaligned, crossing a piece, not imported) keeps the copy path. GPU-written memory: the binding stays a span candidate,
   so the submission moves it to the span exactly as it moves a copy. Game memory is never released while the process runs (the
   decommit path only takes never-imported ranges), so an import lives until udr_destroy. No PS4 state, command or memory model. */
typedef struct { u64 lo, hi; u32 id, pad; } W47Hi;
enum { W47_HI_N = 8192 };
static W47Hi g_w47_hit[W47_HI_N]; static volatile u32 g_w47_hin, g_w47_hiseq; static int g_w47_hi_on; static u64 g_w47_hi_al = 4096, g_w47_hi_ua, g_w47_hi_sa, g_w47_hi_ur, g_w47_hi_chunk;
static volatile u64 g_w47_hic[13];   /* 0 bindings in place, 1 bytes in place, 2 not imported, 3 misaligned, 4 crosses a piece end, 5 uniform range,
                                        6 imports, 7 imported bytes, 8 refused, 9 ranges before the device (never imported), 10 their bytes, 11 F1 read-only (copy path),
                                        12 CEFILL pointer table (copy path: --ngf-cefill fills its private copy at submit) */
static void w47_hi_ins(u64 lo, u64 hi, u32 id) {   /* (under g_memreg_m: one writer) */
    u32 n = g_w47_hin; if (n >= W47_HI_N) return;
    u32 s = g_w47_hiseq; __atomic_store_n(&g_w47_hiseq, s + 1, __ATOMIC_RELEASE); __atomic_thread_fence(__ATOMIC_SEQ_CST);
    u32 at = n; while (at > 0 && g_w47_hit[at - 1].lo > lo) { g_w47_hit[at] = g_w47_hit[at - 1]; at--; }
    g_w47_hit[at].lo = lo; g_w47_hit[at].hi = hi; g_w47_hit[at].id = id; __atomic_store_n(&g_w47_hin, n + 1, __ATOMIC_RELAXED);
    __atomic_store_n(&g_w47_hiseq, s + 2, __ATOMIC_RELEASE);
}
static int w47_hi_find(u64 a, u64 r, int ubo, u32 *id, u64 *off) {   /* any thread: 1 = [a, a + r) lies in one import at an allowed offset */
    for (;;) {
        u32 s = __atomic_load_n(&g_w47_hiseq, __ATOMIC_ACQUIRE); if (s & 1) continue;
        int lo = 0, hi = (int)__atomic_load_n(&g_w47_hin, __ATOMIC_RELAXED) - 1, best = -1; W47Hi e = {0, 0, 0, 0};
        while (lo <= hi) { int m = (lo + hi) >> 1; if (g_w47_hit[m].lo <= a) { best = m; lo = m + 1; } else hi = m - 1; }
        if (best >= 0) e = g_w47_hit[best];
        __atomic_thread_fence(__ATOMIC_ACQUIRE); if (__atomic_load_n(&g_w47_hiseq, __ATOMIC_RELAXED) != s) continue;
        if (best < 0 || a >= e.hi) { __atomic_add_fetch(&g_w47_hic[2], 1, __ATOMIC_RELAXED); return 0; }
        if (a + r > e.hi) { __atomic_add_fetch(&g_w47_hic[4], 1, __ATOMIC_RELAXED); return 0; }
        u64 o = a - e.lo, al = ubo ? g_w47_hi_ua : g_w47_hi_sa; if (al > 1 && (o & (al - 1))) { __atomic_add_fetch(&g_w47_hic[3], 1, __ATOMIC_RELAXED); return 0; }
        if (ubo && r > g_w47_hi_ur) { __atomic_add_fetch(&g_w47_hic[5], 1, __ATOMIC_RELAXED); return 0; }
        *id = e.id; *off = o; __atomic_add_fetch(&g_w47_hic[0], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_hic[1], r, __ATOMIC_RELAXED); return 1;
    }
}
static u32 g_w50_uni, g_w50_lazy = 1; static volatile u32 g_w50_lzin; static volatile u64 g_w50_unin[8], g_w50_unib;   /* w50 UNIFIED (--ngf-mem-unified, dev, OFF): [0] read bindings in place, [1] written in place, [2] not imported, [3] crosses a piece, [4] needs a bias it cannot get, [5] pre-device ranges imported */
static u64 g_w50_unikb = 0;   /* read-only bindings at most this many KB are bound in place; larger read-only ones keep the device-local copy path unless the GPU writes that memory in place */
enum { W50_UW_N = 16384 }; static u64 g_w50_uwl[W50_UW_N], g_w50_uwh[W50_UW_N]; static u32 g_w50_uwn, g_w50_uwovf; static volatile u32 g_w50_uwlk;
static void w50_uw_lock(void) { while (__atomic_exchange_n(&g_w50_uwlk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static void w50_uw_unlock(void) { __atomic_store_n(&g_w50_uwlk, 0, __ATOMIC_RELEASE); }
static void w50_uw_add(u64 lo, u64 hi) {   /* in-place GPU-written ranges (merged, sorted) */
    w50_uw_lock(); u32 n = g_w50_uwn, i = 0; while (i < n && g_w50_uwh[i] < lo) i++;
    u32 j = i; while (j < n && g_w50_uwl[j] <= hi) { if (g_w50_uwl[j] < lo) lo = g_w50_uwl[j]; if (g_w50_uwh[j] > hi) hi = g_w50_uwh[j]; j++; }
    if (j == i) { if (n >= W50_UW_N) { g_w50_uwovf = 1; w50_uw_unlock(); return; } for (u32 k = n; k > i; k--) { g_w50_uwl[k] = g_w50_uwl[k - 1]; g_w50_uwh[k] = g_w50_uwh[k - 1]; } g_w50_uwl[i] = lo; g_w50_uwh[i] = hi; g_w50_uwn = n + 1; }
    else { g_w50_uwl[i] = lo; g_w50_uwh[i] = hi; u32 d = j - i - 1; if (d) { for (u32 k = j; k < n; k++) { g_w50_uwl[k - d] = g_w50_uwl[k]; g_w50_uwh[k - d] = g_w50_uwh[k]; } g_w50_uwn = n - d; } }
    w50_uw_unlock(); }
static int w50_uw_ovl(u64 lo, u64 hi) {
    if (g_w50_uwovf) return 1; w50_uw_lock(); u32 a = 0, b = g_w50_uwn; while (a < b) { u32 m = (a + b) >> 1; if (g_w50_uwh[m] <= lo) a = m + 1; else b = m; }
    int r = a < g_w50_uwn && g_w50_uwl[a] < hi; w50_uw_unlock(); return r; }
static int w50_uni_lazy(u64 a, u64 r);
static int w50_uni_find(u64 a, u64 r, int ubo, int biasok, u32 *id, u64 *off, u64 *bz) {   /* any thread: [a, a + r) inside one import; storage offsets below the device alignment go to the P1b byte bias */
    int tried = 0;
    for (;;) {
        u32 s = __atomic_load_n(&g_w47_hiseq, __ATOMIC_ACQUIRE); if (s & 1) continue;
        int lo = 0, hi = (int)__atomic_load_n(&g_w47_hin, __ATOMIC_RELAXED) - 1, best = -1; W47Hi e = {0, 0, 0, 0};
        while (lo <= hi) { int m = (lo + hi) >> 1; if (g_w47_hit[m].lo <= a) { best = m; lo = m + 1; } else hi = m - 1; }
        if (best >= 0) e = g_w47_hit[best];
        __atomic_thread_fence(__ATOMIC_ACQUIRE); if (__atomic_load_n(&g_w47_hiseq, __ATOMIC_RELAXED) != s) continue;
        if (best < 0 || a >= e.hi || a + r > e.hi) { if (g_w50_lazy && !tried) { tried = 1; if (w50_uni_lazy(a, r)) continue; } __atomic_add_fetch(&g_w50_unin[best < 0 || a >= e.hi ? 2 : 3], 1, __ATOMIC_RELAXED); return 0; }
        u64 o = a - e.lo, al = ubo ? g_w47_hi_ua : g_w47_hi_sa, b = al > 1 ? (o & (al - 1)) : 0;
        if (ubo && (b || r > g_w47_hi_ur)) { __atomic_add_fetch(&g_w50_unin[4], 1, __ATOMIC_RELAXED); return 0; }
        if (b && (!biasok || b > 65535)) { __atomic_add_fetch(&g_w50_unin[4], 1, __ATOMIC_RELAXED); return 0; }
        *id = e.id; *off = o - b; *bz = b; return 1;
    }
}
static int w47_hi_find_any(u64 a, u64 r, u32 *id, u64 *off) {   /* [a, a + r) inside one import (no counters, no alignment rule) */
    for (;;) { u32 s = __atomic_load_n(&g_w47_hiseq, __ATOMIC_ACQUIRE); if (s & 1) continue;
        int lo = 0, hi = (int)__atomic_load_n(&g_w47_hin, __ATOMIC_RELAXED) - 1, best = -1; W47Hi e = {0, 0, 0, 0};
        while (lo <= hi) { int m = (lo + hi) >> 1; if (g_w47_hit[m].lo <= a) { best = m; lo = m + 1; } else hi = m - 1; }
        if (best >= 0) e = g_w47_hit[best];
        __atomic_thread_fence(__ATOMIC_ACQUIRE); if (__atomic_load_n(&g_w47_hiseq, __ATOMIC_RELAXED) != s) continue;
        if (best < 0 || a < e.lo || a + r > e.hi) return 0; *id = e.id; *off = a - e.lo; return 1; } }
static u32 ngf_res_new_id(void);
static void w47_hi_new(u64 lo, u64 len) {   /* g_mem_new_hook: under g_memreg_m, before the game has the address */
    if (!g_w47_hi_on || !len) return;
    if (g_w50_uni && g_w50_lazy && !g_w50_lzin) return;   /* w50 UNIFIED lazy: imported on first in-place use (w50_uni_lazy) - only what the GPU touches is pinned */
    u64 a = (lo + g_w47_hi_al - 1) & ~(g_w47_hi_al - 1), e = (lo + len) & ~(g_w47_hi_al - 1);
    while (a < e) {
        u64 n = e - a; if (g_w47_hi_chunk && n > g_w47_hi_chunk) n = g_w47_hi_chunk;
        u32 tok = 0; const char *why = 0;
        if (!udr_host_import(g_nr_vk, a, n, &tok, &why)) { u64 k = __atomic_add_fetch(&g_w47_hic[8], 1, __ATOMIC_RELAXED);
            if (k <= 8) { say("  w47 HOSTIMPORT: import of "); say_hex(a); say(" + "); say_dec((i64)(n >> 10)); say(" KB refused ("); say(why ? why : "?"); say(") - copy path for it\n"); } }
        else { u32 id = ngf_res_new_id();
            if (id) { UdrBufferAdopt ad = {id, tok}; nr_emit(UDR_OP_BUFFER_ADOPT, &ad, sizeof ad, 0, 0); w47_hi_ins(a, a + n, id);   /* emitted before it can be found: every draw that binds it comes later in the IR */
                __atomic_add_fetch(&g_w47_hic[6], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_w47_hic[7], n, __ATOMIC_RELAXED); }
            else __atomic_add_fetch(&g_w47_hic[8], 1, __ATOMIC_RELAXED); }   /* (no id: the import stays unused until exit) */
        a += n;
    }
}
static int w50_uni_lazy(u64 a, u64 r) {   /* w50 UNIFIED lazy: import the 64 MB-aligned chunk(s) of the registered range holding [a, a + r); 1 = imported now */
    if (!g_w47_hi_on) return 0; int got = 0;
    pm_lock(&g_memreg_m);
    for (int i = 0; i < g_nmem; i++) { if (a < g_mem[i].lo || a >= g_mem[i].hi) continue;
        u64 c0 = a & ~((4ull << 20) - 1), c1 = ((a + r + (4ull << 20) - 1) & ~((4ull << 20) - 1));   /* 4 MB chunks: little pinned memory */
        u64 lo = c0 > g_mem[i].lo ? c0 : g_mem[i].lo, hi = c1 < g_mem[i].hi ? c1 : g_mem[i].hi;
        u32 id_; u64 o_;   /* another thread may have imported it meanwhile */
        if (!w47_hi_find_any(a, r, &id_, &o_)) { u64 k0 = g_w47_hic[6]; g_w50_lzin = 1; w47_hi_new(lo, hi - lo); g_w50_lzin = 0; got = g_w47_hic[6] != k0; if (got) g_w50_unin[7]++; }
        break; }
    pm_unlock(&g_memreg_m); return got; }
static void w47_hi_setup(void) {   /* after udr_create (nr_vk_start): the STARTUP confirmation line */
    u64 al = 0, ua = 0, sa = 0, ur = 0; const char *why = 0;
    int ok = udr_host_import_caps(g_nr_vk, &al, &ua, &sa, &ur, &why);
    if (ok && g_mem_new_hook) { ok = 0; why = "the earlier renderer's import hook is installed"; }
    if (!ok) { say("w47 HOSTIMPORT (--ngf-hostimport, dev EXPERIMENT): UNAVAILABLE ("); say(why ? why : "?"); say(") -> copy path for every binding\n"); return; }
    u64 ma = 0, mb = 0, h1 = 0, h2 = 0; udr_dev_limits(g_nr_vk, &ma, &mb, &h1, &h2); u64 lim = mb && (!ma || mb < ma) ? mb : ma;
    g_w47_hi_chunk = lim ? (lim & ~(al - 1)) : 0; if (g_w47_hi_chunk && g_w47_hi_chunk < (64ull << 20)) g_w47_hi_chunk = 64ull << 20;
    if (g_w47_hi_chunk > (1ull << 30)) g_w47_hi_chunk = 1ull << 30;   /* (pieces of at most 1 GB) */
    g_w47_hi_al = al; g_w47_hi_ua = ua ? ua : 256; g_w47_hi_sa = sa ? sa : 256; g_w47_hi_ur = ur ? ur : 16384;
    pm_once(&g_memreg_m, &g_memreg_st); pm_lock(&g_memreg_m);
    for (int i = 0; i < g_nmem; i++) { g_w47_hic[9]++; g_w47_hic[10] += g_mem[i].hi - g_mem[i].lo; }   /* registered before the device: never imported (copy path) */
    g_w47_hi_on = 1; g_mem_new_hook = w47_hi_new;
    if (g_w50_uni && !g_w50_lazy) { for (int i = 0; i < g_nmem; i++) { u64 k0 = g_w47_hic[6]; w47_hi_new(g_mem[i].lo, g_mem[i].hi - g_mem[i].lo); if (g_w47_hic[6] != k0) g_w50_unin[5]++; } }   /* w50 UNIFIED: memory mapped before the device is imported too */
    pm_unlock(&g_memreg_m);
    say("w47 HOSTIMPORT (--ngf-hostimport, dev EXPERIMENT): ACTIVE - VK_EXT_external_memory_host, import alignment "); say_dec((i64)al);
    say(", offset alignment uniform "); say_dec((i64)g_w47_hi_ua); say(" / storage "); say_dec((i64)g_w47_hi_sa); say(", uniform range "); say_dec((i64)g_w47_hi_ur);
    say(", pieces up to "); say_dec((i64)(g_w47_hi_chunk >> 20)); say(" MB; game memory mapped from now on is read in place by read-only C5 buffer bindings; copy path kept as fallback; ");
    say_dec((i64)g_w47_hic[9]); say(" ranges ("); say_dec((i64)(g_w47_hic[10] >> 20)); say(" MB) registered before the device stay on the copy path\n");
}
static void w47_hi_line(void) {   /* periodic (ngf_geo.c), cumulative */
    if (!g_w47_hi) return;
    u64 st[7] = {0, 0, 0, 0, 0, 0, 0}; udr_host_import_stats(g_nr_vk, st);
    u64 el = g_w47_hic[0] + g_w47_hic[2] + g_w47_hic[3] + g_w47_hic[4] + g_w47_hic[5] + g_w47_hic[11] + g_w47_hic[12];
    say("  w47 HOSTIMPORT: in place "); say_dec((i64)g_w47_hic[0]); say(" bindings = "); say_dec(el ? (i64)(g_w47_hic[0] * 1000 / el) : 0); say(" per mille of read-only buffer bindings (");
    say_dec((i64)(g_w47_hic[1] >> 20)); say(" MB not copied); copy path: not imported ");
    say_dec((i64)g_w47_hic[2]); say(", misaligned "); say_dec((i64)g_w47_hic[3]); say(", crosses a piece "); say_dec((i64)g_w47_hic[4]); say(", uniform range "); say_dec((i64)g_w47_hic[5]);
    say(", F1 read-only "); say_dec((i64)g_w47_hic[11]); say(", CEFILL table "); say_dec((i64)g_w47_hic[12]); say("; imports "); say_dec((i64)g_w47_hic[6]); say(" ("); say_dec((i64)(g_w47_hic[7] >> 20)); say(" MB, pinned for the GPU), refused ");
    say_dec((i64)g_w47_hic[8]); say(", non-coherent memory types "); say_dec((i64)st[3]);
    if (g_w50_uni) { say(" | w50 UNIFIED in place: read "); say_dec((i64)g_w50_unin[0]); say(", written "); say_dec((i64)g_w50_unin[1]); say(" ("); say_dec((i64)(g_w50_unib >> 20)); say(" MB); not imported "); say_dec((i64)g_w50_unin[2]);
        say(", crosses "); say_dec((i64)g_w50_unin[3]); say(", bias / alignment "); say_dec((i64)g_w50_unin[4]); say(", large read-only kept device-local "); say_dec((i64)g_w50_unin[6]); say(", lazy chunk imports "); say_dec((i64)g_w50_unin[7]); say(", GPU-written ranges "); say_dec((i64)g_w50_uwn); say(g_w50_uwovf ? " (OVERFLOW)" : ""); say(" |"); }
    { u64 vu = 0, vb = 0; int hv = g_nr_vk && udr_vram_usage(g_nr_vk, &vu, &vb); PlatProcMem pm; plat_proc_mem(&pm);
      say("; PINNED now "); say_dec((i64)((st[1] - st[5]) >> 20)); say(" MB, peak "); say_dec((i64)(st[6] >> 20)); say(" MB, released "); say_dec((i64)st[4]);
      say("; process private "); say_dec((i64)(pm.priv >> 20)); say(" MB (peak "); say_dec((i64)(pm.priv_peak >> 20)); say("), working set "); say_dec((i64)(pm.ws >> 20));
      say(" MB (peak "); say_dec((i64)(pm.ws_peak >> 20)); say("), system RAM free "); say_dec((i64)(pm.sys_avail >> 20)); say(" of "); say_dec((i64)(pm.sys_total >> 20));
      say(" MB; VRAM "); if (hv) { say_dec((i64)(vu >> 20)); say(" MB used of "); say_dec((i64)(vb >> 20)); say(" MB budget"); } else say("n/a"); }
    say("\n");
}
static void w47_io_line(void) {   /* w47 COPYOUT periodic (C5 frame hook, every 250 flips; run totals) */
    static u64 n_; if (!g_w47_ico || ++n_ % 250) return;
    u64 c[8]; for (int i = 0; i < 8; i++) c[i] = __atomic_load_n(&g_w47_ioc[i], __ATOMIC_RELAXED);
    u64 tb = c[1] + c[3] + c[7];
    say("  w47 COPYOUT: copied outside the IR writer lock "); say_dec((i64)(c[0] + c[6])); say(" records = "); say_dec(tb ? (i64)((c[1] + c[7]) * 1000 / tb) : 0);
    say(" per mille of IR data bytes ("); say_dec((i64)((c[1] + c[7]) >> 20)); say(" MB; staged passes "); say_dec((i64)c[6]); say(", "); say_dec((i64)(c[7] >> 20));
    say(" MB); under the lock (below "); say_dec(W47_IO_MIN); say(" B / growth / failed) "); say_dec((i64)c[2]); say(" records, "); say_dec((i64)(c[3] >> 20));
    say(" MB; waits for in-flight copies: growth "); say_dec((i64)c[4]); say(", executor swap "); say_dec((i64)c[5]); say(" (flips "); say_dec((i64)n_); say(")\n");
}
static void w47_sb_line(void) {   /* w47 SB periodic (C5 frame hook, every 250 flips; run totals from udr_sb_stats) */
    static u64 n_; if (!g_w47_sb || ++n_ % 250) return;
    u64 s[16]; udr_sb_stats(g_nr_vk, s);
    u64 el = s[0] + 2 * s[5], sc = s[1] + s[2] + 2 * s[5];
    say("  w47 SCOPEDBAR: full barriers replaced "); say_dec((i64)sc); say(" of "); say_dec((i64)el); say(" = "); say_dec(el ? (i64)(sc * 1000 / el) : 0);
    say(" per mille (pass: attachment barrier "); say_dec((i64)s[1]); say(", none needed "); say_dec((i64)s[2]); say(", full kept: dependency "); say_dec((i64)s[3]); say(", not scannable "); say_dec((i64)s[4]);
    say("; uploads "); say_dec((i64)s[5]); say(": pre barriers "); say_dec((i64)s[6]); say(", closing barriers "); say_dec((i64)s[7]); say(" for "); say_dec((i64)s[14]); say(" runs, early closings "); say_dec((i64)s[8]);
    say("); added: attachment barriers "); say_dec((i64)s[9]); say(", full at a later pass: dependency "); say_dec((i64)s[10]); say(", not scannable "); say_dec((i64)s[11]);
    say(", full before transfer / dispatch "); say_dec((i64)s[12]); say("; full barriers recorded "); say_dec((i64)s[13]); say(" (flips "); say_dec((i64)n_); say(")\n");
}
static void nr_drain(int want_stats);
static void w47_hi_release(void) {   /* hi2, clean stop (ngf_res_report, after its drain): end the lookups, destroy every adopted import through the IR
                                        (op_destroy defers past in-flight GPU work; res_free releases the import with its buffer), report the counts */
    if (!g_w47_hi_on) return;
    pm_once(&g_memreg_m, &g_memreg_st); pm_lock(&g_memreg_m); if (g_mem_new_hook == w47_hi_new) g_mem_new_hook = 0; g_w47_hi_on = 0; pm_unlock(&g_memreg_m);
    u32 n = __atomic_load_n(&g_w47_hin, __ATOMIC_ACQUIRE); for (u32 i = 0; i < n; i++) { UdrDestroy d = {g_w47_hit[i].id}; nr_emit(UDR_OP_DESTROY, &d, sizeof d, 0, 0); }
    u64 st[7] = {0, 0, 0, 0, 0, 0, 0}; int k;
    for (k = 0; k < 20; k++) { nr_drain(0); udr_host_import_stats(g_nr_vk, st); if (st[4] >= n) break; }   /* (an asynchronous slot frees its dead list when it completes) */
    say("w47 HOSTIMPORT release at the clean stop: lookups ended, "); say_dec((i64)n); say(" adopted imports destroyed through the IR; released "); say_dec((i64)st[4]);
    say(" ("); say_dec((i64)(st[5] >> 20)); say(" MB) of "); say_dec((i64)st[0]); say(" imports ("); say_dec((i64)(st[1] >> 20)); say(" MB); peak pinned "); say_dec((i64)(st[6] >> 20));
    say(" MB; still pinned "); say_dec((i64)((st[1] - st[5]) >> 20)); say(" MB"); say(st[4] >= n && st[1] == st[5] ? " - ALL RELEASED\n" : " - NOT ALL RELEASED (the rest goes with the process)\n");
}
static u32 ngf_res_new_id(void) { u32 id = 0; nr_lock(); if (g_nr_next_id < (1u << 24) - 2) id = g_nr_next_id++; nr_unlock(); return id; }   /* C5: an id in NGF's resource id space */
/* C5: the NGF image of the surface registered at a render-target base (the address hash, as ngf_res_rt_lookup; filled only by
   lifecycle events). 1 = an image (id, its UdrFormat, size), 0 = none. *st (diagnostics): 0 base not in the hash, 1 placeholder
   entries only, 2 registered without an image (*fmt = the decoded format), 3 image, 4 image whose way records another base
   (re-based surface), + 8 * family (NR_F_*). */
static int ngf_res_rt_image(u64 base, u32 *id, u32 *fmt, u32 *w, u32 *h, int *st) {
    int ok = 0; *st = 0;
    nr_lock();
    u32 hh = NR_HASH(base) & (2 * NR_N - 1);
    for (u32 n = 0; n < 2 * NR_N; n++, hh = (hh + 1) & (2 * NR_N - 1)) {
        NrMh *e = &g_nr_mh[hh]; if (!e->key) break;
        if (e->key == base) { NrImg *c = &g_nr_t[e->slot]; if (c->surf <= 1) { if (*st < 1) *st = 1; continue; }
            const NrWay *y = &c->way[c->cur];
            if (!y->id) { if (*st < 2) { *st = 2 + 8 * c->fam; *fmt = c->d.fmt; } continue; }
            *id = y->id; *fmt = y->fmt; *w = y->w; *h = y->h; *st = (y->base == base ? 3 : 4) + 8 * c->fam; ok = 1; break; }
    }
    nr_unlock();
    return ok;
}
/* w46_m9_23 R30 (--ngf-c5-rt-vp): as ngf_res_rt_image, but when SEVERAL registered images share the base (the game keeps surfaces of
   different sizes in one piece of memory: the 128x64 and the 32x16 step of its luminance chain) the one whose size IS the draw viewport
   extent is taken instead of the first in the hash chain. n[0]: lookups that saw more than one image at the base, n[1]: of them resolved
   by the viewport size to another image than the first. Reads NGF registry entries only. */
/* w46_m9_24: tol = how much smaller than vx x vy the image may be (0 = the colour rule: the viewport extent; 63 = the depth rule of w60_180: the typed, tile-padded depth-target size); k = counter pair (0 colour, 1 depth) */
static u64 g_nr_rtvp_n[6];
#define NR_SZFIT(y) ((y)->w <= vx && vx - (y)->w <= tol && (y)->h <= vy && vy - (y)->h <= tol && (!want || (y)->fmt == want))   /* want (--ngf-c5-rt-fmt, R29): also the format the pipeline writes */
static int ngf_res_rt_image_sz(u64 base, u32 vx, u32 vy, u32 tol, u32 k, u32 want, u32 *id, u32 *fmt, u32 *w, u32 *h, int *st) {
    int ok = 0, nimg = 0, pick = 0; *st = 0;
    nr_lock();
    u32 hh = NR_HASH(base) & (2 * NR_N - 1);
    for (u32 n = 0; n < 2 * NR_N; n++, hh = (hh + 1) & (2 * NR_N - 1)) {
        NrMh *e = &g_nr_mh[hh]; if (!e->key) break;
        if (e->key == base) { NrImg *c = &g_nr_t[e->slot]; if (c->surf <= 1) { if (!ok && *st < 1) *st = 1; continue; }
            const NrWay *y = &c->way[c->cur];
            if (!y->id) { if (!ok && *st < 2) { *st = 2 + 8 * c->fam; *fmt = c->d.fmt; } continue; }
            nimg++;
            if (!ok) { *id = y->id; *fmt = y->fmt; *w = y->w; *h = y->h; *st = (y->base == base ? 3 : 4) + 8 * c->fam; ok = 1; if (NR_SZFIT(y)) break; }
            else if (!pick && NR_SZFIT(y)) { *id = y->id; *fmt = y->fmt; *w = y->w; *h = y->h; *st = (y->base == base ? 3 : 4) + 8 * c->fam; pick = 1; } }
    }
    nr_unlock();
    if (nimg > 1) __atomic_add_fetch(&g_nr_rtvp_n[2 * k], 1, __ATOMIC_RELAXED);
    if (pick) __atomic_add_fetch(&g_nr_rtvp_n[2 * k + 1], 1, __ATOMIC_RELAXED);
    return ok;
}
/* w46_m9_28 R29 (--ngf-c5-buf-fwd): the registered image AT base whose mip 0 (w * h * texel bytes) fits nbytes and is more than half of it
   (the byte range is the surface with its padding, not a larger or a much smaller one). Reads NGF registry entries only. */
static int ngf_res_rt_image_bytes(u64 base, u64 nbytes, u32 *id, u32 *fmt, u32 *w, u32 *h) {
    int ok = 0;
    nr_lock();
    u32 hh = NR_HASH(base) & (2 * NR_N - 1);
    for (u32 n = 0; n < 2 * NR_N; n++, hh = (hh + 1) & (2 * NR_N - 1)) {
        NrMh *e = &g_nr_mh[hh]; if (!e->key) break;
        if (e->key != base) continue;
        NrImg *c = &g_nr_t[e->slot]; if (c->surf <= 1) continue;
        const NrWay *y = &c->way[c->cur]; if (!y->id || y->base != base) continue;
        u64 tb = udr_format_bytes(y->fmt), need = (u64)y->w * y->h * tb;
        if (!tb || !need || need > nbytes || nbytes >= 2 * need) continue;
        *id = y->id; *fmt = y->fmt; *w = y->w; *h = y->h; ok = 1; break; }
    nr_unlock();
    return ok;
}
static int ngf_res_rt_image_vp(u64 base, u32 vx, u32 vy, u32 want, u32 *id, u32 *fmt, u32 *w, u32 *h, int *st) { return ngf_res_rt_image_sz(base, vx, vy, 0, want ? 2 : 0, want, id, fmt, w, h, st); }
/* w46_m9_23 (diagnostic, with --ngf-life-frames): the registry as a table: NGF image id -> surface, memory address, T# base, family, size, format.
   Read without the registry lock (it is called inside nr_emit): a row may be torn; diagnostic only. */
static void ngf_res_dump_reg(u32 fl) {
    char p[300]; Sb sb = {p, 0, sizeof p}; sb_s(&sb, g_cap_dir); sb_s(&sb, "/ngf_reg_"); sb_d(&sb, (i64)fl); sb_s(&sb, ".tsv");
    void *fh = plat_open_write(p); if (!fh) return;
    plat_write(fh, "id\tsurf\tmem\ttb\tway_base\tsize\tfam\tw\th\tfmt\tlevels\tfirst_level\tgen\n");
    for (u32 i = 0; i < NR_N; i++) { const NrImg *c = &g_nr_t[i]; if (c->surf <= 1) continue; const NrWay *y = &c->way[c->cur];
        char L[300]; Sb x = {L, 0, sizeof L - 1};
        sb_x(&x, y->id); sb_s(&x, "\t"); sb_x(&x, c->surf); sb_s(&x, "\t"); sb_x(&x, c->mem); sb_s(&x, "\t"); sb_x(&x, c->tb); sb_s(&x, "\t"); sb_x(&x, y->base); sb_s(&x, "\t"); sb_d(&x, (i64)c->size);
        sb_s(&x, "\t"); sb_d(&x, c->fam); sb_s(&x, "\t"); sb_d(&x, y->id ? y->w : c->d.w); sb_s(&x, "\t"); sb_d(&x, y->id ? y->h : c->d.h); sb_s(&x, "\t"); sb_d(&x, y->id ? y->fmt : c->d.fmt);
        sb_s(&x, "\t"); sb_d(&x, y->nlev); sb_s(&x, "\t"); sb_d(&x, y->first); sb_s(&x, "\t"); sb_d(&x, c->gen); sb_s(&x, "\n"); L[x.n] = 0; plat_write(fh, L); }
    plat_close(fh);
}
/* C4a (--ngf-desc): the same exact-base lookup for a T# base, but with a TRY-lock (the draw path never waits on the registry lock).
   1 = registered (fmt = UdrFormat or 0 when none is decoded yet, w / h of the current image or T#), 0 = not registered, -1 = the lock was busy. */
static int ngf_res_try_lookup(u64 base, u32 *fmt, u32 *w, u32 *h) {
    if (!g_nr_mh || !g_nr_t) return 0;
    if (__atomic_exchange_n(&g_nr_lk, 1, __ATOMIC_ACQUIRE)) return -1;
    int ok = 0;
    u32 hh = NR_HASH(base) & (2 * NR_N - 1);
    for (u32 n = 0; n < 2 * NR_N; n++, hh = (hh + 1) & (2 * NR_N - 1)) {
        NrMh *e = &g_nr_mh[hh]; if (!e->key) break;
        if (e->key == base) { NrImg *c = &g_nr_t[e->slot]; if (c->surf <= 1) continue;
            const NrWay *y = &c->way[c->cur]; *fmt = y->id ? y->fmt : c->d.fmt; *w = y->id ? y->w : c->d.w; *h = y->id ? y->h : c->d.h; ok = 1; break; }
    }
    nr_unlock();
    return ok;
}
/* N105 (dev): for a hit whose first-found surface has another format - the live surfaces indexed at this exact address:
   how many, does one match the descriptor's format + size (2) / size only (1) / none (0), and the family of the first one.
   Try-lock like ngf_res_try_lookup: -1 = busy. Data only. */
/* REGRESSION GUARD OLD: black textures / old picture for a frame. Cause: texture bound with levels it never received. Not fixed. Check lodge_cut before changing this (guards.py). */
static int ngf_res_alias_probe(u64 base, u32 fmt, u32 w, u32 h, u32 *nalias, u32 *fam0) {
    if (!g_nr_mh || !g_nr_t) return 0;
    if (__atomic_exchange_n(&g_nr_lk, 1, __ATOMIC_ACQUIRE)) return -1;
    int best = 0; u32 n = 0; *fam0 = NR_NFAM;
    u32 hh = NR_HASH(base) & (2 * NR_N - 1);
    for (u32 k = 0; k < 2 * NR_N; k++, hh = (hh + 1) & (2 * NR_N - 1)) {
        NrMh *e = &g_nr_mh[hh]; if (!e->key) break;
        if (e->key != base) continue;
        NrImg *c = &g_nr_t[e->slot]; if (c->surf <= 1) continue;
        const NrWay *y = &c->way[c->cur]; u32 f = y->id ? y->fmt : c->d.fmt, cw = y->id ? y->w : c->d.w, ch = y->id ? y->h : c->d.h;
        if (!n) *fam0 = c->fam; n++;
        if (cw == w && ch == h) { if (f == fmt) best = 2; else if (best < 1) best = 1; } }
    nr_unlock();
    *nalias = n; return best;
}
/* C4d (dev, --ngf-desc-cache): a T# -> the NGF image to bind. BLOCKING lookup (the registry lock), the surface at the base whose
   current image has the descriptor's format + size first (pool aliasing, N105), else the same size (view-format reinterpretation),
   else the first. cls: 0 exact, 1 same size other format (view), 2 other size, 3 registered without an image. gen: the address's
   registry generation read before the lookup (a later change invalidates). 0 = not registered. */
typedef struct { UdrId id; u32 img_fmt, view_fmt, base_mip, mip_count, cls, gen, lvl_missing, lvl_empty; } NgfImgBind;
/* w46_m9_12 T23 (--ngf-res-lvlfix, dev, default OFF): never sample a level that was allocated but never uploaded. A streamed image is
   re-created with finer levels when the engine's residency grows (nr_way_regrow_locked); those levels hold no texels until their
   texel copy arrives. If that copy came earlier (level not in the image yet: dropped) or is late, the T#'s base level selects an empty
   level = black material (Q59: black characters bind images whose finer levels were never filled). With the option the bound range
   starts at the first UPLOADED level (coarser real texels, the standard streaming behaviour); a level's first upload bumps the
   binding generation so the finer level is used as soon as it has texels. Native residency bookkeeping only. */
static u32 g_nr_life; static volatile u32 g_nr_tbq_lostf; static u64 g_nr_li_tbq, g_nr_li_reres, g_nr_li_unres, g_nr_li_rereg, g_nr_li_same;   /* w46_m9_15 --ngf-res-life (dev, OFF) */
/* w46_m9_18 (--ngf-res-minlod, dev, default OFF): the view of a streamed texture starts at the finer of the description's base level and its
   MINIMUM LEVEL field (the level below which the game itself says the data may not be there yet). The field was decoded (udr_desc.c) and
   never used: bindings started at the base level and sampled levels the game had not streamed in. Native data the game supplies per binding. */
static u32 g_nr_minlod; static u64 g_nr_ml_asset, g_nr_ml_moved, g_nr_ml_hist[4];
/* w46_m9_19 --ngf-res-pull (dev, default OFF; implies --ngf-res-minlod): the DESCRIPTION of a draw says which levels of a streamed texture may be used (first level = max(base level,
   minimum level)). When the image does not hold such a level, or holds it without texels, the surface is queued and at the next submit sync the image is grown to that level and the
   missing levels are read from the surface's own memory (each after a readability test). Reads: the binding's description and the game's texture memory. No engine field decides. */
enum { NR_PULL_AGE = 2000 };
static u32 g_nr_pull, g_w50_pullnow; static u64 g_w50_pullnow_n; static u64 g_nr_pullq[256];   /* w50 PULLNOW (--ngf-res-pull-now, dev, OFF): the queue is also flushed at the END of each submit (after its lookups), so a level first asked for by this submit's draws is read before they execute, not one frame later */ static u32 g_nr_npullq; static u64 g_nr_pl_tick, g_nr_pl_req, g_nr_pl_over, g_nr_pl_surf, g_nr_pl_lv, g_nr_pl_grow;
static u32 g_nr_lvlfix; static u64 g_nr_lf_clamp, g_nr_lf_bump, g_nr_lf_finer, g_nr_lf_none;
/* audit w10 GROWUP (--ngf-res-growup, dev, default OFF): a streamed level delivered (texel copy / lump read) while the image does not hold it yet
   (the engine's residency nibble is updated after the delivery) was dropped: the level stayed without texels for good once the nibble grew and
   the image was re-created with it (w3 T2: bindings of empty levels). With the option the image grows to the delivered level and the texels are
   written; nr_refresh no longer shrinks an image below its finest level that HAS texels (they are this surface's own texels).
   n: [0] delivered levels finer than the image (counted always), [1] image grown on delivery, [2] growth refused (budget / id space),
   [3] shrinks kept at the finest uploaded level */
static u32 g_nr_growup; static u64 g_nr_gu_n[4];
/* w46_m9_36 --ngf-res-recheck N (dev, default OFF; implies --ngf-res-cpcheck), R41: a streamed image is uploaded when its texels arrive by an event (lump read, GPU texel copy
   resolved by destination address). Bytes that change at the image's address by any other way never reach the image (q-a0s1: a head texture and the eye textures keep the texels
   of their first upload). Every flip, up to N MB of the uploaded levels of the streamed images a draw has used are hashed in the game's memory; a level whose bytes differ from its
   last upload is uploaded again. Reads: the registry's own record + the texture bytes the game supplies. No E6 symbol. */
static u32 g_nr_rck, g_nr_rc_cur; static u64 g_nr_rc_n[8];   /* flips, images checked, levels checked, levels re-uploaded, images with a re-upload, no last-upload record, unreadable, MB hashed (bytes) */
/* w46_m9_38 --ngf-res-own (dev, default OFF), R43: ONE RULE for the image side - a texture binding is served by the image of the surface that OWNS the address NOW.
   The registry learns a surface's addresses at events (Init, stream read, SetBase, level resident, texel copy); the engine also changes a surface object's T# base / memory
   address with no such event before the draw that uses it. Until now such a binding found no key and an image was built from whatever bytes lay at the address (zeros, another
   texture's blocks, stale texels). Existing evidence: in 8 lodge runs every sampled missing binding (97 of 97 live re-reads) is the LIVE T# base or the live memory address of
   a registered surface whose registered key differs. With the option a binding that finds no key first applies the pending re-base / resize queues, then reads the live surface
   objects again (once per address and flip) and refreshes the one whose live T# base or memory address is the binding's address; the binding is then looked up again and gets that
   surface's own image and its residency. Reads: the game's surface objects and NGF's registry. No E6 symbol, no PS4 register or command word. */
static u32 g_nr_own; static u64 g_nr_own_n[8];   /* misses, resolved by the pending queues, by a live T# base, by a live memory address, no live owner, repeated this flip, scan budget spent, surface refreshed but still no key */
static int nr_own_resync(u64 base);
/* R43 part 2 (w46_m9_39, bit 2 of the option): a MOVE is not a delivery. The game delivers a streamed level once, from a heap staging buffer (texel copy record kind 1); when it
   resizes or re-bases the texture it queues moves of the levels already resident, whose source is the texture's own previous memory (kind 2; INVESTIGATION_S1 s0). Both arrive at
   the same copy call. NGF's image already holds the moved texels (they follow the image, also across a re-creation: image-to-image copy). With --ngf-res-cpcheck a move whose image
   had no last-upload record (every re-created image) or whose source bytes differ was uploaded again FROM THE SOURCE MEMORY - bytes that are the texture's only if an earlier GPU
   copy has already reached game memory (15155 such uploads against 2462 deliveries in menu run qa7ss3). With the bit set a copy whose source lies in the memory of a registered
   surface (live, or the previous range of a moved / destroyed one) never uploads into a level that has texels. Reads: the copy call's own arguments and NGF's registry. */
static u64 g_nr_own_mv[4];   /* copies with a surface-memory source, resident levels kept (not uploaded from the source), levels without texels still uploaded from such a source, staging-source copies into resident levels */
/* REGRESSION GUARD OLD: black textures / old picture for a frame. Cause: texture bound with levels it never received. Not fixed. Check lodge_cut before changing this (guards.py). */
static int ngf_res_img_bind(const UdrTexDesc *d, NgfImgBind *o) {
    if (!g_nr_mh || !g_nr_t) return 0;
    int own_retry = 0;
own_again:
    o->gen = ngf_res_bgen(d->base);
    nr_lock();
    const NrImg *best = 0; int bq = 9;
    u32 hh = NR_HASH(d->base) & (2 * NR_N - 1);
    for (u32 n = 0; n < 2 * NR_N; n++, hh = (hh + 1) & (2 * NR_N - 1)) {
        NrMh *e = &g_nr_mh[hh]; if (!e->key) break;
        if (e->key != d->base) continue;
        const NrImg *c = &g_nr_t[e->slot]; if (c->surf <= 1) continue;
        const NrWay *y = &c->way[c->cur]; u32 f = y->id ? y->fmt : c->d.fmt, cw = y->id ? y->w : c->d.w, ch = y->id ? y->h : c->d.h;
        int q = !y->id ? 3 : (cw == d->w && ch == d->h) ? (f == d->fmt ? 0 : 1) : 2;
        if (q < bq) { bq = q; best = c; } else if (g_nr_life && (g_nr_life_m & 8) && q == bq && best && c->fam == NR_F_ASSET && best->fam == NR_F_ASSET && c->gen > best->gen) { best = c; g_nr_li_newer++; }   /* w46_m9_17: ASSET surfaces only - pool / init / ui surfaces legitimately share an address and keep the first found (q77a black) */   /* w46_m9_15: old and new surface at one address - the newest registration */
        if (q == 0 && !(g_nr_life && (g_nr_life_m & 8) && c->fam == NR_F_ASSET)) break; }
    if (!best) { nr_unlock(); if (g_nr_own && !own_retry && d->base && nr_own_resync(d->base)) { own_retry = 1; goto own_again; } return 0; }
    const NrWay *y = &best->way[best->cur];
    o->id = y->id; o->cls = (u32)bq; o->img_fmt = y->id ? y->fmt : 0; o->view_fmt = (y->id && y->fmt != d->fmt) ? d->fmt : 0;
    u32 first = y->id ? y->first : 0, inl = y->id ? y->nlev : 0, bl = d->base_level;
    if (g_nr_minlod && best->fam == NR_F_ASSET && !d->is3d) { u32 ml = d->min_lod_level; if (d->nlev && ml >= d->nlev) ml = d->nlev - 1; g_nr_ml_asset++;   /* w46_m9_18 */
        if (ml > bl) { g_nr_ml_moved++; g_nr_ml_hist[ml - bl > 3 ? 3 : ml - bl]++; bl = ml; } }
    u32 tl = d->nlev > bl ? d->nlev - bl : 1;
    o->lvl_missing = bl < first ? first - bl : 0;   /* finer levels the T# asks for that the image does not hold (not resident) */
    if (g_nr_rck && best->fam == NR_F_ASSET && y->id) ((NrImg *)best)->rc_seen = 1;   /* w46_m9_36 */
    if (g_nr_pull && best->fam == NR_F_ASSET && !d->is3d && y->id) { NrImg *bi = (NrImg *)best; int need = bl < first;   /* w46_m9_19 */
        for (u32 i = bl > first ? bl : first; !need && i < inl && i < d->nlev && i < 16; i++) if (!(y->mask >> i & 1)) need = 1;
        if (!(bi->pull_on && bi->pull_tick == g_nr_pl_tick && bi->pull_first <= bl)) bi->pull_first = (u8)bl;   /* the finest level any binding of this sync interval allows */
        bi->pull_on = 1; bi->pull_tick = g_nr_pl_tick;
        if (need && !bi->pull_q) { g_nr_pl_req++; if (g_nr_npullq < 256) { g_nr_pullq[g_nr_npullq++] = bi->surf; bi->pull_q = 1; } else g_nr_pl_over++; } }
    o->base_mip = bl > first ? bl - first : 0; o->mip_count = inl > o->base_mip ? inl - o->base_mip : 0; if (o->mip_count > tl) o->mip_count = tl;
    if (g_nr_lvlfix && y->id && o->mip_count && best->fam == NR_F_ASSET) { u32 l0 = first + o->base_mip, lv = l0, end = l0 + o->mip_count; while (lv < end && !(y->mask >> lv & 1)) lv++;   /* w46_m9_12 */
        if (lv >= end) g_nr_lf_none++; else if (lv != l0) { o->mip_count = end - lv; o->base_mip = lv - first; g_nr_lf_clamp++; } }
    o->lvl_empty = 0; if (y->id) for (u32 lv = first + o->base_mip; lv < first + o->base_mip + o->mip_count && lv < 32; lv++) if (!(y->mask >> lv & 1)) o->lvl_empty++;   /* w46_m9_36: bound levels that never had an upload */
    nr_unlock();
    return 1;
}
/* w46_m9_13 (measurement only, for --ngf-bindrb-ps): the registry's record of the image with this id. v[8] = family, first level held,
   levels, uploaded-level mask, width, height, format, StreamedData present. 0 = not a registry image. */
static int ngf_res_base_fam(u64 base) {   /* n199: family of the registry image at a T# base (-1 none); hashed lookup like ngf_res_img_bind */
    if (!g_nr_mh || !g_nr_t || !base) return -1; int fam = -1;
    nr_lock(); u32 hh = NR_HASH(base) & (2 * NR_N - 1);
    for (u32 n = 0; n < 2 * NR_N; n++, hh = (hh + 1) & (2 * NR_N - 1)) { NrMh *e = &g_nr_mh[hh]; if (!e->key) break; if (e->key != base) continue;
        const NrImg *c = &g_nr_t[e->slot]; if (c->surf <= 1) continue; fam = (int)c->fam; if (fam == NR_F_UI) break; }
    nr_unlock(); return fam; }
static int ngf_res_img_info(UdrId id, u64 *surf, u64 *mem, u64 *tb, u32 *v) {
    if (!g_nr_t || !id) return 0;
    nr_lock();
    for (u32 h = 0; h < NR_N; h++) { const NrImg *c = &g_nr_t[h]; if (c->surf <= 1) continue;
        for (u32 w = 0; w < NR_WAYS; w++) if (c->way[w].id == id) { const NrWay *y = &c->way[w];
            *surf = c->surf; *mem = c->mem; *tb = c->tb; v[0] = c->fam; v[1] = y->first; v[2] = y->nlev; v[3] = y->mask; v[4] = y->w; v[5] = y->h; v[6] = y->fmt; v[7] = c->sd;
            nr_unlock(); return 1; } }
    nr_unlock(); return 0;
}
/* C4d: an S# -> an NGF sampler on NGF's device (one per distinct decoded description; created through the backend queue) */
enum { NR_SMP_N = 2048 };
static struct { u64 key; UdrId id; } g_nr_smp[NR_SMP_N]; static u32 g_nr_nsmp; static u64 g_nr_smp_over;
static UdrId ngf_res_sampler(const u32 *S) {
    if (!g_nr_t) return 0;
    UdrSamplerCreate sc; u64 key; udr_ssharp_decode(S, &sc, &key);
    nr_lock();
    for (u32 i = 0; i < g_nr_nsmp; i++) if (g_nr_smp[i].key == key) { UdrId id = g_nr_smp[i].id; nr_unlock(); return id; }
    if (g_nr_nsmp >= NR_SMP_N) { g_nr_smp_over++; nr_unlock(); return 0; }   /* vendor-neutral bound (Vulkan guarantees >= 4000 sampler objects) */
    sc.id = g_nr_next_id++; nr_emit(UDR_OP_SAMPLER_CREATE, &sc, sizeof sc, 0, 0);
    g_nr_smp[g_nr_nsmp].key = key; g_nr_smp[g_nr_nsmp].id = sc.id; g_nr_nsmp++;
    nr_unlock();
    return sc.id;
}
static UdrCtx *ngf_res_device(void);   /* defined with the install state below */

/* ----------------------------------------------------------------------------------------------- upload journal (compare) */
static u32 nr_jh(u64 laddr, u32 mip) { return (u32)(((laddr ^ ((u64)mip << 56)) >> 4) * 0x9E3779B97F4A7C15ull >> 46) & (NR_JN - 1); }
static void nr_j_put(u64 laddr, u32 mip, u32 fam, u32 w, u32 h, u32 fmt, u64 hash, const UdrMipLevel *L) {
    u32 x = nr_jh(laddr, mip);
    for (u32 n = 0; n < 64; n++, x = (x + 1) & (NR_JN - 1)) { NrJ *e = &g_nr_j[x];
        if ((e->base == laddr && e->mip == mip && e->hash) || !e->hash || e->base == ~0ull) {
            e->base = laddr; e->mip = mip; e->fam = fam; e->w = w; e->h = h; e->fmt = fmt; e->hash = hash ? hash : 1; e->matched = 0; e->ew = L->ew; e->eh = L->eh; e->slices = L->slices; e->tm = L->tile_mode; return; } }
}
static void nr_j_del(u64 laddr, u32 mip) {   /* the level is gone (image destroyed / level dropped): a later E6 upload at this address is not compared with it */
    u32 x = nr_jh(laddr, mip);
    for (u32 n = 0; n < 64; n++, x = (x + 1) & (NR_JN - 1)) { NrJ *e = &g_nr_j[x]; if (!e->hash) return; if (e->base == laddr && e->mip == mip) { e->base = ~0ull; e->mip = ~0u; e->hash = 1; e->matched = 1; e->fam = NR_NFAM; return; } }
}
static void nr_j_del_levels(const NrImg *img, const NrWay *y, u32 lo, u32 hi) {   /* levels [lo, hi) of way y that were uploaded */
    if (!g_nr_hash || !g_nr_j || !y->mask) return;
    UdrMipLevel L[16]; const UdrTexDesc *d = &img->d; u32 nl = d->nlev > 16 ? 16 : d->nlev;
    udr_mip_chain(d->tile_mode, d->bpe, (int)d->bc, d->w, d->h, d->bc ? (d->pitch + 3) / 4 : d->pitch, d->depth_or_layers, d->is3d, (int)d->pow2pad, nl, L);
    for (u32 i = lo; i < hi && i < nl; i++) if (y->mask & (1u << i)) nr_j_del(y->base + L[i].offset, i);
}

/* ----------------------------------------------------------------------------------------------- images */
static void nr_uns_note(const UdrTexDesc *d, int code) {
    g_nr_uns_tot++;
    for (int k = 0; k < NR_UNS; k++) { if (g_nr_uns[k].n && g_nr_uns[k].dfmt == d->dfmt && g_nr_uns[k].nfmt == d->nfmt && g_nr_uns[k].code == (u32)code) { g_nr_uns[k].n++; return; } }
    for (int k = 0; k < NR_UNS; k++) if (!g_nr_uns[k].n) { g_nr_uns[k].dfmt = d->dfmt; g_nr_uns[k].nfmt = d->nfmt; g_nr_uns[k].code = (u32)code; g_nr_uns[k].n = 1; return; }
    g_nr_uns_other++;
}
static u64 nr_level_bytes(const UdrTexDesc *d, const UdrMipLevel *L, u32 i) { return (u64)L[i].ew * L[i].eh * L[i].slices * d->bpe / 8; }
static void nr_way_destroy_locked(NrImg *img, u32 w) {
    nr_bump_img(img);
    NrWay *y = &img->way[w]; if (!y->id) return;
    nr_j_del_levels(img, y, 0, 16);
    UdrDestroy dd = {y->id}; if (!g_nr_dfhook || !g_nr_dfhook(dd.id)) nr_emit(UDR_OP_DESTROY, &dd, sizeof dd, 0, 0);   /* P1c-R R17 */
    g_nr_destroyed[img->fam]++; if (g_nr_vram_est >= y->bytes) g_nr_vram_est -= y->bytes; else g_nr_vram_est = 0;
    h_memset(y, 0, sizeof *y);
}
static void nr_part_free(NrImg *img) { if (img->part) { free(img->part); img->part = 0; } img->part_cov = 0; img->part_size = 0; }
static void nr_img_destroy_locked(NrImg *img) {
    nr_gone(img->mem, img->tb, img->size);   /* P1c-R R18 (+ w46_m9_16 identity log) */
    for (u32 w = 0; w < NR_WAYS; w++) nr_way_destroy_locked(img, w);
    nr_part_free(img); nr_mh_del(img->mem, nr_slot(img)); nr_mh_del(img->tb, nr_slot(img)); nr_key_retire(img->mem, img->size, 2); nr_key_retire(img->tb, img->size, 2); img->surf = 1; img->live = 0; nr_live_sync(img);
}
/* create the image of way w for the description d at base holding the levels [first, nlev) only (g_nr_lk held). 1 = created.
   Image mip j = engine level first + j; its size is the size of level `first`. (3D images keep the whole chain.) */
static int nr_way_create_locked(NrImg *img, u32 w, const UdrTexDesc *d, u64 base, u32 first) {
    nr_bump_img(img); nr_bump(base);
    UdrMipLevel L[16]; u32 nl = d->nlev > 16 ? 16 : d->nlev;
    if (d->is3d || first >= nl) first = 0;
    udr_mip_chain(d->tile_mode, d->bpe, (int)d->bc, d->w, d->h, d->bc ? (d->pitch + 3) / 4 : d->pitch, d->depth_or_layers, d->is3d, (int)d->pow2pad, nl, L);
    u64 bytes = 0; for (u32 i = first; i < nl; i++) bytes += nr_level_bytes(d, L, i);
    if (g_nr_vram_est + bytes > (u64)g_nr_vram_mb << 20) { g_nr_over[img->fam]++; g_nr_noimg[img->fam]++; return 0; }
    if (g_nr_next_id >= (1u << 24) - 2) { g_nr_idspace++; g_nr_noimg[img->fam]++; return 0; }
    UdrImageCreate c; h_memset(&c, 0, sizeof c);
    c.id = g_nr_next_id++; c.type = d->img_type; c.format = d->fmt; c.width = d->w >> first ? d->w >> first : 1; c.height = d->h >> first ? d->h >> first : 1; c.depth_or_layers = d->depth_or_layers; c.mips = nl - first;
    c.usage = UDR_USE_SAMPLED | UDR_USE_TRANSFER | (img->fam == NR_F_POOL ? (UDR_USE_COLOR | UDR_USE_STORAGE | UDR_USE_DEPTH) : 0);   /* C5: the backend keeps only the usages the format supports (udr_vk.c image create), so depth formats get a depth attachment, colour formats colour / storage */
    nr_emit(UDR_OP_IMAGE_CREATE, &c, sizeof c, 0, 0);
    NrWay *y = &img->way[w]; h_memset(y, 0, sizeof *y);
    y->base = base; y->id = c.id; y->w = d->w; y->h = d->h; y->fmt = d->fmt; y->nlev = nl; y->dl = d->depth_or_layers; y->type = d->img_type; y->bytes = bytes; y->first = first;
    g_nr_created[img->fam]++; g_nr_vram_est += bytes; if (g_nr_vram_est > g_nr_vram_peak) g_nr_vram_peak = g_nr_vram_est;
    return 1;
}
/* the resident range moved: a new image holding the levels [newfirst, nlev), the levels both have copied over (IMAGE_COPY), the
   old image destroyed. Mirrors the engine's residency: finer levels arrive (grow) or are dropped (shrink). 1 = done. */
static int nr_way_regrow_locked(NrImg *img, u32 w, u32 newfirst) {
    NrWay old = img->way[w]; if (!old.id || old.first == newfirst) return 1;
    UdrTexDesc d = img->d; d.base = old.base;
    u32 nl = old.nlev;
    if (!nr_way_create_locked(img, w, &d, old.base, newfirst)) { img->way[w] = old; return 0; }
    NrWay *y = &img->way[w];
    for (u32 i = (old.first > y->first ? old.first : y->first); i < nl; i++) if (old.mask & (1u << i)) {
        u32 lw = d.w >> i, lh = d.h >> i; if (!lw) lw = 1; if (!lh) lh = 1;
        for (u32 z = 0; z < d.depth_or_layers && !d.is3d; z++) { UdrImageCopy ic = {old.id, y->id, i - old.first, z, i - y->first, z, 0, 0, 0, 0, lw, lh}; nr_emit(UDR_OP_IMAGE_COPY, &ic, sizeof ic, 0, 0); }
        y->mask |= 1u << i;
    }
    if (newfirst > old.first) { nr_j_del_levels(img, &old, old.first, newfirst); g_nr_shrink++; } else g_nr_grow++;
    UdrDestroy dd = {old.id}; if (!g_nr_dfhook || !g_nr_dfhook(dd.id)) nr_emit(UDR_OP_DESTROY, &dd, sizeof dd, 0, 0);   /* P1c-R R17 */
    g_nr_destroyed[img->fam]++; if (g_nr_vram_est >= old.bytes) g_nr_vram_est -= old.bytes; else g_nr_vram_est = 0;
    return 1;
}
/* the levels of a streamed asset that are resident: [[surf+0x70]+0x14] bits 24-27 (the engine's StreamedData nibble), max'd with the T# base level */
static u32 nr_finest(u64 s) {
    if (!mem_ok(s + 0x70, 8)) return 0;
    u64 sd = *(const u64 *)(s + 0x70); if (!sd || (sd & 7) || !mem_ok(sd, 0x20)) return 0;
    return (*(const u32 *)(sd + 0x14) >> 24) & 0xF;
}
/* REGRESSION GUARD OLD: black textures / old picture for a frame. Cause: texture bound with levels it never received. Not fixed. Check lodge_cut before changing this (guards.py). */
static u32 nr_want_first(const NrImg *img, const UdrTexDesc *d) {
    if (img->fam != NR_F_ASSET || d->is3d) return 0;
    u32 f = nr_finest(img->surf);
    if (g_nr_pull && img->pull_on && g_nr_pl_tick - img->pull_tick < NR_PULL_AGE && img->pull_first < f) f = img->pull_first;   /* w46_m9_19: the latest bindings' descriptions allow a finer level than the engine's field says */
    if (d->base_level > f) f = d->base_level;
    return f >= d->nlev ? d->nlev - 1 : f;
}
/* read a surface object (game memory): 0 = not readable */
static int nr_read_surface(u64 s, u64 *mem, u64 *size, u32 *tw) {
    if (!s || (s & 7) || !mem_ok(s, 0xd0)) return 0;
    *mem = *(const u64 *)(s + 0x40); *size = *(const u32 *)(s + 0x98); mem_copy(tw, (const void *)(s + 0xa0), 32);
    return 1;
}
/* register (or re-register) a resource under key (the surface object, or a Scaleform plane entry) and, unless defer, create its image.
   defer: the image is created at the first texel event or one flip later (the residency is not known yet). */
static void nr_register_ext(u64 key, u64 mem, u64 size, const u32 *tw, u32 fam, int defer) {
    UdrTexDesc d; int code = udr_tsharp_decode(tw, &d);
    if (!mem || mem == ~0ull) { g_nr_init_nomem++; return; }
    nr_lock();
    int fresh = 0; NrImg *img = nr_add(key, &fresh);
    if (!img) { nr_unlock(); return; }
    if (!fresh) {
        if (fam == NR_F_UI && !code && img->mem == mem && img->d.base == d.base && img->way[0].id && img->way[0].w == d.w && img->way[0].h == d.h && img->way[0].fmt == d.fmt) { g_nr_sf_same++; nr_unlock(); return; }
        g_nr_reregister++;
        if (g_nr_life && (g_nr_life_m & 4)) {   /* w46_m9_15: the old surface at this object is gone - C5 purges its base tables as for a destroy */
            int same = img->mem == mem && img->size == size; for (u32 q = 0; q < 8 && same; q++) if (img->tw[q] != tw[q]) same = 0;
            if (same) g_nr_li_same++;   /* w46_m9_16: the same memory, size and description = the same resource for the renderer's tables (no purge, no identity change) */
            else nr_gone(img->mem, img->tb, img->size);
            nr_key_retire(img->mem, img->size, 2); nr_key_retire(img->tb, img->size, 2); g_nr_li_rereg++; }
        for (u32 w = 0; w < NR_WAYS; w++) nr_way_destroy_locked(img, w);
        nr_part_free(img); nr_mh_del(img->mem, nr_slot(img)); nr_mh_del(img->tb, nr_slot(img)); h_memset(img, 0, sizeof *img); img->surf = key; img->live = 1; img->gen = ++g_nr_gen_ctr; nr_live_sync(img);
    }
    img->fam = (u8)fam; mem_copy(img->tw, tw, 32); img->size = size; nr_set_mem(img, mem);
    if (code == 2) { nr_uns_note(&d, code); g_nr_noimg[fam]++; }
    else if (code == 1) { g_nr_tsharp_none++; g_nr_noimg[fam]++; }
    else {
        if (d.msaa) g_nr_msaa++;
        img->d = d; nr_bump_img(img); nr_set_tb(img, d.base);
        if (defer) { img->pend_create = 1; if (g_nr_npc < NR_PC) { g_nr_pc[g_nr_npc].surf = key; g_nr_pc[g_nr_npc++].flip = g_nr_flips; } else g_nr_pc_over++; }
        else nr_way_create_locked(img, 0, &d, d.base, 0);
    }
    nr_unlock();
}
static void nr_register(u64 s, u32 fam, int defer) {
    u64 mem, size; u32 tw[8];
    if (!nr_read_surface(s, &mem, &size, tw)) return;
    nr_register_ext(s, mem, size, tw, fam, defer);
}
/* re-read a surface object and bring its image in line with the engine's residency: create it (first call after a deferred Init, or
   after a refusal), recreate it when the layout outgrew it, grow / shrink it when the resident levels moved. 1 = the surface has an image. */
static int nr_refresh(u64 s) {
    u64 mem, size; u32 tw[8]; UdrTexDesc d;
    if (!nr_read_surface(s, &mem, &size, tw)) return 0;
    nr_lock();
    NrImg *img = nr_find(s);
    if (!img || !mem) { nr_unlock(); return 0; }
    mem_copy(img->tw, tw, 32); img->size = size; nr_set_mem(img, mem);
    if (udr_tsharp_decode(tw, &d)) { nr_unlock(); return 0; }
    NrWay *y = &img->way[img->cur]; u32 want = nr_want_first(img, &d);
    if (img->fam != NR_F_DYN) nr_set_tb(img, d.base);
    if (!y->id) { img->d = d; nr_bump_img(img); img->pend_create = 0; nr_way_create_locked(img, img->cur, &d, d.base, want); }
    else if (y->w != d.w || y->h != d.h || y->fmt != d.fmt || y->type != d.img_type || y->dl != d.depth_or_layers || d.nlev > y->nlev) {
        g_nr_recreate++; nr_way_destroy_locked(img, img->cur); img->d = d; nr_bump_img(img); nr_way_create_locked(img, img->cur, &d, d.base, want);
    } else {
        img->d = d; if (img->fam != NR_F_DYN) y->base = d.base; else img->d.base = y->base; nr_bump_img(img);
        if (g_nr_growup && img->fam == NR_F_ASSET && want > y->first) { u32 lo = y->first; while (lo < want && lo < 32 && !(y->mask >> lo & 1)) lo++;   /* audit w10 GROWUP: keep levels with texels */
            if (lo < want) { want = lo; g_nr_gu_n[3]++; } }
        if (want != y->first && img->fam == NR_F_ASSET) nr_way_regrow_locked(img, img->cur, want);
    }
    int ok = img->way[img->cur].id != 0;
    nr_unlock();
    return ok;
}
/* detile one level of surface s from srcp (L[i].size bytes readable there: the surface's own memory or the staging bytes) and write
   it into way wi (IMAGE_WRITE per slice); marks the level uploaded and journals it for the compare module. kind: 0 lump read,
   1 default textures, 2 streamed (copy), 3 dynamic (SetBase). */
/* w60_185 (--ngf-res-cpcheck): the content hash of each level's last upload (source bytes), keyed by (image id, level); bounded table */
enum { NR_LH_N = 1 << 18 }; typedef struct { u64 key, h; } NrLh; static NrLh *g_nr_lh; static u64 g_nr_cp_samec, g_nr_cp_reup, g_nr_cp_respart, g_nr_lh_ovw;
static u64 nr_lh_key(UdrId id, u32 lv) { return ((u64)id << 5 | lv) + 1; }
static void nr_lh_put(u64 k, u64 h) {   /* under nr_lock */
    if (!g_nr_lh) return; u32 i = (u32)((k * 0x9E3779B97F4A7C15ull) >> 46) & (NR_LH_N - 1);
    for (u32 n = 0; n < 32; n++, i = (i + 1) & (NR_LH_N - 1)) if (!g_nr_lh[i].key || g_nr_lh[i].key == k) { g_nr_lh[i].key = k; g_nr_lh[i].h = h; return; }
    g_nr_lh[i].key = k; g_nr_lh[i].h = h; g_nr_lh_ovw++; }
/* REGRESSION GUARD D11: Chapter 9 door green and posterised. Cause: reflection cube read before its data arrived. Fixed: n339. Check ep9 before changing this (guards.py). */
static int nr_lh_get(u64 k, u64 *h) {   /* under nr_lock */
    if (!g_nr_lh) return 0; u32 i = (u32)((k * 0x9E3779B97F4A7C15ull) >> 46) & (NR_LH_N - 1);
    for (u32 n = 0; n < 32; n++, i = (i + 1) & (NR_LH_N - 1)) { if (g_nr_lh[i].key == k) { *h = g_nr_lh[i].h; return 1; } if (!g_nr_lh[i].key) return 0; }
    return 0; }
/* n339 LATE TEXELS (dev candidate, 23 Dec; evidence n338 q25r_ep9 / q25h_ep9 = defect D11). A streamed texture is uploaded from its own
   pool memory when it is first registered. For the Chapter 9 reflection cube (512x512 BC3 at 0x103361a000) that happens at flip 2589,
   when the memory still holds bytes that are not the texture's; no texel copy into it is ever seen by the registry; minutes later game
   memory holds the real picture in all six faces - and the image is never read again (5-6 faces of noise are reflected: the teal door).
   Rule: a level uploaded from its own memory is WATCHED when that memory was the destination of a GPU copy within the last second or the
   image is a cube map; a sampled signature of the level's memory (16 x 4 KB) is taken
   again every few flips; when it has changed and then stood still for one more check, the level is uploaded again from memory. A watch
   ends after 900 flips without a change. Game bytes only, nothing is skipped or replaced; cost: about 2 MB of memory read per flip. */
static volatile u64 g_n363_smp, g_n363_smpmax;
enum { N339_N = 1 << 17, N339_OLD = 512, N339_H = 1 << 15 };   /* n494 */   /* n493: 4,096 watched levels with the page store switches (512 before); a level that still finds no place is in the ledger */
static u64 vmap_sig(u64 a, u64 n), vmap_sig_vh(u64 a, u64 n); static void vmap_sig_cmp(int same, u64 h0, u64 h1), vmap_sig_report(void);   /* ngf_vmap.c */
#define N339_ALL() (g_ngf_c5_probeps == 0x8e7 || g_ngf_c5_probeps == 0x8e8 || g_ngf_c5_probeps == 0x8ec)
#define N339_CAP (((g_ngf_c5_probeps == 0x8d4 || g_ngf_c5_probeps == 0x8d5 || (g_ngf_c5_probeps >= 0x8e0 && g_ngf_c5_probeps <= 0x8e5) || g_ngf_c5_probeps == 0x8e9 || g_ngf_c5_probeps == 0x8ec || (g_ngf_c5_probeps == 0x8ea || g_ngf_c5_probeps == 0x8ed) || g_ngf_c5_probeps == 0x8eb) || N339_ALL()) ? N339_N : N339_OLD)
static u32 g_n339_top;   /* entries ever used (bounds the searches) */
typedef struct { u64 s, sig, pend, vh; u32 lv, f0, fc, why, hits, nx; } N339W; static N339W g_n339_w[N339_N]; static u32 g_n339_cur; static volatile u32 g_n339_lk, g_n339_scan; static volatile u64 g_n339_c[8];
static int n312_stale(u64 src, u64 n, u64 t);   /* below */
/* REGRESSION GUARD UI3: stale letters in prompts. Cause: glyph sheet above the re-read limit (1 MB). Fixed: w60_178. Check ep6 before changing this (guards.py). */
/* REGRESSION GUARD D11: Chapter 9 door green and posterised. Cause: reflection cube read before its data arrived. Fixed: n339. Check ep9 before changing this (guards.py). */
static u64 n339_sig(u64 a, u64 n) { u64 vs_ = vmap_sig(a, n); if (vs_) return vs_;   /* n493 */ u64 h = 1469598103934665603ull; if (n <= 65536) { const u8 *p = (const u8 *)a; for (u64 k = 0; k + 4 <= n; k += 8) h = (h ^ *(const u32 *)(p + k)) * 1099511628211ull; return h | 1; }
    for (u32 c = 0; c < 16; c++) { const u32 *p = (const u32 *)((a + (n - 4096) / 15 * c) & ~3ull); for (u32 k = 0; k < 1024; k++) h = (h ^ p[k]) * 1099511628211ull; } return h | 1; }
/* REGRESSION GUARD D11: Chapter 9 door green and posterised. Cause: reflection cube read before its data arrived. Fixed: n339. Check ep9 before changing this (guards.py). */
static void n339_lock(void) { while (__atomic_exchange_n(&g_n339_lk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
/* REGRESSION GUARD D11: Chapter 9 door green and posterised. Cause: reflection cube read before its data arrived. Fixed: n339. Check ep9 before changing this (guards.py). */
static u32 g_n339_hd[N339_H], g_n339_fr; static u64 g_n339_un[4];   /* hash heads (index + 1), free list; unwatched-class levels: 0 watched, 1 changed (distinct events), 2 bytes, 3 uploaded again */
static u32 n339_hs(u64 s, u32 lv) { return (u32)(((s + lv * 0x9E3779B9ull) * 0x9E3779B97F4A7C15ull) >> 40) & (N339_H - 1); }
static u32 n339_get(u64 s, u32 lv) { for (u32 i = g_n339_hd[n339_hs(s, lv)]; i; i = g_n339_w[i - 1].nx) if (g_n339_w[i - 1].s == s && g_n339_w[i - 1].lv == lv) return i - 1; return ~0u; }
static void n339_del(u32 k) { N339W *e = &g_n339_w[k]; if (!e->s) return; u32 *p = &g_n339_hd[n339_hs(e->s, e->lv)]; while (*p && *p != k + 1) p = &g_n339_w[*p - 1].nx; if (*p) *p = e->nx; e->s = 0; e->nx = g_n339_fr; g_n339_fr = k + 1; }
static u32 n339_new(u32 cap) { u32 k = ~0u; if (g_n339_fr) { k = g_n339_fr - 1; g_n339_fr = g_n339_w[k].nx; } else if (g_n339_top < cap) k = g_n339_top++; return k; }
static void n339_put(u32 k, u64 s, u32 lv) { N339W *e = &g_n339_w[k]; u32 *h = &g_n339_hd[n339_hs(s, lv)]; e->s = s; e->lv = lv; e->nx = *h; *h = k + 1; }
static void n339_unlock(void) { __atomic_store_n(&g_n339_lk, 0, __ATOMIC_RELEASE); }
/* REGRESSION GUARD UI3: stale letters in prompts. Cause: glyph sheet above the re-read limit (1 MB). Fixed: w60_178. Check ep6 before changing this (guards.py). */
static void n339_watch(u64 s, u32 lv, u64 a, u64 n, const UdrTexDesc *d) {   /* at an upload of level lv from its own memory [a, a+n) */
    if (n > 65536 && N339_CAP == N339_OLD) { __atomic_add_fetch(&g_n363_smp, 1, __ATOMIC_RELAXED); if (n > g_n363_smpmax) g_n363_smpmax = n; }   /* n363 limits ledger: compared by samples only */
    if (n < 4096 || !mem_ok(a, n)) return; u64 sig = n339_sig(a, n), vh = vmap_sig_vh(a, n); u32 fl = (u32)g_nr_flips, slot = ~0u, old = ~0u, cap = N339_CAP;
    n339_lock();
    { u32 k = n339_get(s, lv); if (k != ~0u) { N339W *e = &g_n339_w[k]; e->sig = sig; e->vh = vh; e->pend = 0; if (__atomic_load_n(&g_n339_scan, __ATOMIC_RELAXED)) e->fc = fl; n339_unlock(); return; } }
    u32 why = (n312_stale(a, n, __builtin_ia32_rdtsc()) ? 2u : 0u) | (d->img_type == UDR_IMG_CUBE ? 4u : 0u);   /* (the GPU-written-range test needs the C5 lock: not taken here) */
    if (!why) { g_n339_c[1]++; if (!N339_ALL()) { n339_unlock(); return; } why = 8; g_n339_un[0]++; }
    slot = n339_new(cap);
    if (slot == ~0u) { for (u32 k = 0; k < g_n339_top; k++) if (g_n339_w[k].s && (old == ~0u || g_n339_w[k].fc < g_n339_w[old].fc)) old = k; if (old != ~0u) { n339_del(old); slot = n339_new(cap); } g_n339_c[2]++; }
    if (slot != ~0u) { N339W *e = &g_n339_w[slot]; n339_put(slot, s, lv); e->sig = sig; e->vh = vh; e->pend = 0; e->f0 = e->fc = fl; e->why = why; e->hits = 0; g_n339_c[0]++; }
    n339_unlock(); }
static void nr_upload_from(u64 s, u32 i, u64 srcp, const UdrTexDesc *d, const UdrMipLevel *L, u32 wi, int kind) {
    u64 sz = L[i].size, out = nr_level_bytes(d, L, i);
    if (srcp == d->base + L[i].offset) n339_watch(s, i, srcp, sz, d);   /* n339 LATE TEXELS */
    if (g_ngf_stale) w46_stl_res(srcp, sz, (u32)kind, d->w, d->h, d->fmt);   /* w46_m9_4d HOOK (one line, --ngf-stale, dev, OFF; measurement only) */
    u64 srch = g_nr_lh ? nr_hash64((const u8 *)srcp, sz) : 0;   /* w60_185 */
    u8 *tmp = (u8 *)malloc((size_t)(out ? out : 1));
    if (!tmp) { g_nr_irfail++; return; }
    udr_detile_level((const void *)srcp, sz, tmp, &L[i]);
    u32 lw = d->w >> i, lh = d->h >> i; if (!lw) lw = 1; if (!lh) lh = 1;
    u64 slice_bytes = (u64)L[i].ew * L[i].eh * d->bpe / 8; u32 row = (u32)((u64)L[i].ew * d->bpe / 8);
    nr_room_wait(out + 64ull * (L[i].slices ? L[i].slices : 1));   /* N46: backpressure outside the registry lock */
    nr_lock();
    NrImg *c = nr_find(s); NrWay *y = c ? &c->way[wi] : 0;
    if (g_nr_growup && y && y->id && y->w == d->w && y->h == d->h && y->fmt == d->fmt && i < y->first && c->fam == NR_F_ASSET && !d->is3d) {   /* audit w10 GROWUP */
        if (nr_way_regrow_locked(c, wi, i)) { nr_bump_img(c); g_nr_gu_n[1]++; } else g_nr_gu_n[2]++; }
    if (y && y->id && y->w == d->w && y->h == d->h && y->fmt == d->fmt && i >= y->first && i < y->nlev) {
        UdrId id = y->id; u32 mip = i - y->first;
        if (d->is3d) { UdrImageWrite iw = {id, mip, 0, 0, 0, 0, lw, lh, L[i].slices, row, slice_bytes * L[i].slices}; nr_emit(UDR_OP_IMAGE_WRITE, &iw, sizeof iw, tmp, slice_bytes * L[i].slices); }
        else for (u32 z = 0; z < L[i].slices; z++) { UdrImageWrite iw = {id, mip, z, 0, 0, 0, lw, lh, 1, row, slice_bytes}; nr_emit(UDR_OP_IMAGE_WRITE, &iw, sizeof iw, tmp + slice_bytes * z, slice_bytes); }
        if (g_nr_lvlfix && !(y->mask >> i & 1)) { nr_bump_img(c); g_nr_lf_bump++; }   /* w46_m9_12 */
        y->mask |= 1u << i; g_nr_up_n[kind]++; g_nr_up_b[kind] += out; if (g_nr_lh) nr_lh_put(nr_lh_key(id, i), srch);
        if (g_nr_hash && g_nr_j) { u64 hh = nr_hash64(tmp, out); nr_j_put(y->base + L[i].offset, i, c->fam, lw, lh, d->fmt, hh, &L[i]); }   /* keyed by the level's memory address */
    }
    nr_unlock();
    free(tmp);
}
/* upload levels [first, endl) of the image's current way from the surface's own memory (T# base + level offset).
   only_changed: skip when the source bytes hash like the last upload (the dynamic check). */
static void nr_upload_levels(u64 s, u32 first, u32 endl, int kind, int only_changed) {
    nr_lock();
    NrImg *img = nr_find(s);
    if (!img || !img->way[img->cur].id) { if (!img) g_nr_up_unknown_surf++; nr_unlock(); return; }
    UdrTexDesc d = img->d; u32 wi = img->cur; UdrId id = img->way[wi].id; u64 base = img->way[wi].base, nlimg = img->way[wi].nlev; u32 wfirst = img->way[wi].first;
    nr_unlock();
    d.base = base; if (endl > nlimg) endl = (u32)nlimg; if (first < wfirst) first = wfirst;
    UdrMipLevel L[16]; u32 nl = d.nlev > 16 ? 16 : d.nlev;
    udr_mip_chain(d.tile_mode, d.bpe, (int)d.bc, d.w, d.h, d.bc ? (d.pitch + 3) / 4 : d.pitch, d.depth_or_layers, d.is3d, (int)d.pow2pad, nl, L);
    if (endl > nl) endl = nl;
    if (only_changed && first < endl) {
        u64 lo = base + L[first].offset, len = L[endl - 1].offset + L[endl - 1].size - L[first].offset; g_nr_dyn_checks++;
        if (!mem_ok(lo, len)) { g_nr_unreadable++; return; }
        u64 hh = nr_hash64((const u8 *)lo, len) ^ ((u64)first << 56) ^ ((u64)endl << 60);
        nr_lock(); NrImg *c = nr_find(s);
        if (!c || c->way[wi].id != id) { nr_unlock(); return; }
        if (c->way[wi].hash == hh) { g_nr_dyn_same++; nr_unlock(); return; }
        c->way[wi].hash = hh; nr_unlock();
    }
    for (u32 i = first; i < endl; i++) {
        u64 addr = base + L[i].offset;
        if (!mem_ok(addr, L[i].size)) { g_nr_unreadable++; continue; }
        nr_upload_from(s, i, addr, &d, L, wi, kind);
    }
}

/* ----------------------------------------------------------------------------------------------- lifecycle events */
static void nr_on_init_exit(u64 s) {
    nr_register(s, NR_F_INIT, 1);   /* image created at the first texel event (ReadFromStream / default textures) or one flip later */
    nr_lock(); u32 q = g_nr_seq++; NrRing *r = &g_nr_ring[q & (NR_RING - 1)]; r->surf = s; r->seq = q + 1; r->tid = GetCurrentThreadId(); nr_unlock();
}
static void nr_on_postinit(u64 s) {
    if (!s || (s & 7) || !mem_ok(s, 0xd0)) return;
    nr_lock(); NrImg *k = nr_find(s); nr_unlock();
    if (k) { g_nr_pi_known++; return; }
    u16 slotid = *(const u16 *)(s + 0x30); u8 mode = *(const u8 *)(s + 0x32) & 3;
    if (slotid == 0xffff && mode == 3) g_nr_pi_pool++; else g_nr_pi_other++;   /* the RT-pool discriminator (INVESTIGATION_C1 s1) */
    nr_register(s, NR_F_POOL, 0);
}
static void nr_on_read_exit(u64 s) {
    nr_lock(); NrImg *img = nr_find(s); int known = img != 0; nr_unlock();
    if (!known) nr_register(s, NR_F_ASSET, 1);
    nr_lock(); img = nr_find(s);
    if (img) { img->fam = NR_F_ASSET; img->sd = mem_ok(s + 0x70, 8) && *(const u64 *)(s + 0x70) != 0; }
    nr_unlock();
    if (!nr_refresh(s)) return;
    nr_lock(); NrImg *c = nr_find(s); u32 first = c ? c->way[c->cur].first : 0, nlev = c ? c->d.nlev : 0; nr_unlock();
    if (first < nlev) nr_upload_levels(s, first, nlev, 0, 0);
}
static void nr_on_default_exit(const NrRec *r) {
    u64 list[32]; u32 n = 0;
    nr_lock();
    for (u32 q = r->seq0; q < g_nr_seq && n < 32; q++) { NrRing *e = &g_nr_ring[q & (NR_RING - 1)]; if (e->seq == q + 1 && e->tid == r->tid) list[n++] = e->surf; }
    nr_unlock();
    for (u32 k = 0; k < n; k++) {
        nr_lock(); NrImg *img = nr_find(list[k]); if (img) img->fam = NR_F_DEFAULT; nr_unlock();
        if (!nr_refresh(list[k])) continue;
        nr_lock(); img = nr_find(list[k]); u32 nlev = img ? img->d.nlev : 0; nr_unlock();
        if (nlev) nr_upload_levels(list[k], 0, nlev, 1, 0);
    }
}
/* Scaleform HAL texture realize (0x42a1b0, object in rdi, al = success at EXIT). Decoded from the disassembly (INVESTIGATION_C2_scaleform
   in NOTES): [+0x45] u8 plane count, [+0x44] u8 mip count, [+0x38] / [+0x3c] w / h, [+0x47] bit 2 = render-target mode, [+0x48] bit 2 =
   delegated, [+0x60] -> plane entries of 0x58 bytes: +0 u32 size, +4 T# (32 bytes, valid after the call), +0x24 RT struct (RT mode), +0x50 u64 address.
   Every plane becomes an image keyed by its entry address (stable for the object's lifetime; there is no destroy event: a new realize
   of the same entry replaces the image, an unchanged one is skipped). The texels are written later by the Scaleform renderer (no event
   here): images start empty. */
static void nr_sf_dump(u64 obj, u64 planes, u32 n) {
    static u64 seen[8]; static u32 nseen; if (nseen >= 8) return;
    for (u32 k = 0; k < nseen; k++) if (seen[k] == obj) return;
    seen[nseen++] = obj;
    say("    [ngf-res] Scaleform object "); say_hex(obj); say(" (first 0x100 bytes):"); for (u32 k = 0; k < 32; k++) { if (!(k & 3)) say("\n      "); say_hex(*(const u64 *)(obj + 8ull * k)); say(" "); }
    for (u32 p = 0; p < n && p < 4; p++) { say("\n      plane "); say_dec(p); say(" entry "); say_hex(planes + 0x58ull * p); say(":"); for (u32 k = 0; k < 11; k++) { if (!(k & 3)) say("\n        "); say_hex(*(const u64 *)(planes + 0x58ull * p + 8ull * k)); say(" "); } }
    say("\n");
}
static void nr_on_sf_exit(u64 obj, u64 rax) {
    if (!obj || (obj & 7) || !mem_ok(obj, 0x68)) { g_nr_sf_bad++; return; }
    u8 f47 = *(const u8 *)(obj + 0x47), f48 = *(const u8 *)(obj + 0x48), n = *(const u8 *)(obj + 0x45); u64 planes = *(const u64 *)(obj + 0x60);
    if (!(rax & 0xff)) { g_nr_sf_fail++; return; }
    if (f48 & 4) { g_nr_sf_deleg++; return; }
    if (!n || n > 8 || !planes || (planes & 3) || !mem_ok(planes, 0x58ull * n)) { g_nr_sf_bad++; return; }
    nr_sf_dump(obj, planes, n);
    if (f47 & 4) g_nr_sf_rt++;
    for (u32 i = 0; i < n; i++) {
        u64 e = planes + 0x58ull * i, size = *(const u32 *)e, mem = *(const u64 *)(e + 0x50); u32 tw[8]; mem_copy(tw, (const void *)(e + 4), 32);
        g_nr_sf_planes++;
        nr_register_ext(e, mem, size, tw, NR_F_UI, 0);
    }
}
static void nr_on_dtor(u64 s) {
    nr_lock(); NrImg *img = nr_find(s);
    if (img) nr_img_destroy_locked(img); else g_nr_dtor_unknown++;
    nr_unlock();
}
static u64 g_nr_tbq[NR_PEND]; static u32 g_nr_ntbq; static u64 g_nr_tbq_over, g_nr_tbq_n, g_nr_tbq_rel[4], g_nr_tbq_sync;   /* rel: live T# base = nb, live [+0x40] = nb, neither, unreadable */
static void nr_on_setbase(u64 s, u64 nb) {
    g_nr_sb_calls++;
    nr_lock(); NrImg *img = nr_find(s);
    if (!img) { g_nr_sb_unknown++; nr_unlock(); return; }
    NrWay *cu = &img->way[img->cur];
    if (nb == cu->base) { nr_unlock(); return; }
    g_nr_sb_changes++;
    u32 flags = mem_ok(s + 8, 4) ? *(const u32 *)(s + 8) : 0, usage = (flags >> 3) & 0xF; img->sb_n++;
    g_nr_sb_use[usage == 0 ? 0 : usage == 1 ? 1 : usage == 2 ? 2 : 3]++; g_nr_sb_sd[img->sd ? 1 : 0]++; if (img->resize_pend) g_nr_sb_resz++;
    if (img->sb_n == 1) { g_nr_sb_surfs++; if (g_nr_sbx_n < 8) { NrSbx *x = &g_nr_sbx[g_nr_sbx_n++]; x->surf = s; x->flags = flags; x->sd = img->sd; x->w = img->d.w; x->h = img->d.h; x->fam = img->fam; x->nlev = img->d.nlev; } }
    if (img->fam == NR_F_POOL) g_nr_sb_pool++;
    if (img->sd && g_nr_tbsync) {   /* C4 fix (N102): nb is not the T# base the object ends with; re-read the object after this call */
        g_nr_sb_asset++; img->sb_nb = nb;
        if (!img->tbq) { if (g_nr_ntbq < NR_PEND) { g_nr_tbq[g_nr_ntbq++] = s; img->tbq = 1; } else { g_nr_tbq_over++; if (g_nr_life && (g_nr_life_m & 1)) { img->tbq = 2; __atomic_store_n(&g_nr_tbq_lostf, 1, __ATOMIC_RELEASE); } } }   /* w46_m9_15: a full queue no longer loses the re-read */
        nr_unlock(); return; }
    if (img->sd) { g_nr_sb_asset++; cu->base = nb; img->d.base = nb; nr_set_tb(img, nb); nr_unlock(); return; }   /* a streamed asset: the engine moves the T# as mips arrive; same image */
    if (img->fam == NR_F_ASSET) g_nr_sb_asset_nosd++;
    if (!cu->id) { nr_unlock(); return; }   /* no image to move (unsupported / over budget) */
    cu->last = g_nr_flips;
    u32 w = NR_WAYS;
    for (u32 k = 0; k < NR_WAYS; k++) if (img->way[k].id && img->way[k].base == nb) { w = k; break; }
    if (w < NR_WAYS) { g_nr_sb_hit++; nr_bump_img(img); img->cur = (u8)w; img->way[w].last = g_nr_flips; img->d.base = nb; nr_set_tb(img, nb); }
    else {
        for (u32 k = 0; k < NR_WAYS && w == NR_WAYS; k++) if (!img->way[k].id) w = k;
        if (w == NR_WAYS) {   /* full: the least recently used way that is not the current one goes */
            u64 old = ~0ull; for (u32 k = 0; k < NR_WAYS; k++) if (k != img->cur && img->way[k].last < old) { old = img->way[k].last; w = k; }
            nr_way_destroy_locked(img, w); g_nr_sb_evict++; }
        UdrTexDesc d = img->d; d.base = nb; u32 oldfam = img->fam, ofirst = cu->first; img->fam = NR_F_DYN;
        if (nr_way_create_locked(img, w, &d, nb, ofirst)) { g_nr_sb_new++; nr_bump_img(img); img->cur = (u8)w; img->way[w].last = g_nr_flips; img->d.base = nb; nr_set_tb(img, nb); }
        else img->fam = (u8)oldfam;
    }
    img->fam = NR_F_DYN;
    int queued = 0; for (u32 k = 0; k < g_nr_ndyn; k++) if (g_nr_dyn[k] == s) queued = 1;
    if (!queued) { if (g_nr_ndyn < NR_PEND) g_nr_dyn[g_nr_ndyn++] = s; else g_nr_dyn_over++; }
    nr_unlock();
}
static void nr_on_mipres(u64 s) {
    nr_lock(); int q = 0; for (u32 k = 0; k < g_nr_nresz; k++) if (g_nr_resz[k] == s) q = 1;
    if (!q) { if (g_nr_nresz < NR_PEND) { g_nr_resz[g_nr_nresz++] = s; NrImg *img = nr_find(s); if (img) img->resize_pend = 1; } else g_nr_resz_over++; }
    nr_unlock();
}
static void nr_on_drop(u64 req) {   /* 0xa16b40: the drop handler; the request's surface is at [rdi+0x10] */
    if (!req || !mem_ok(req + 0x10, 8)) return;
    u64 s = *(const u64 *)(req + 0x10); if (s) nr_on_mipres(s);
}
/* w46_m9_37 --ngf-res-tbup (dev, default OFF; needs --ngf-res-tbsync), R42: a streamed surface whose T# base moved keeps its image (the engine moves the base as levels arrive),
   and nothing uploads the bytes at the new base unless a level is added. Q1010: the patchy head texture has all 10 levels from flip 80, is re-based three times and is never
   written again; the clean runs get a new upload when level 0 arrives. With the option the resident levels are read again at the new base after the re-read (skipped when
   the bytes hash like the last time). Reads the registry record + the texture bytes the game supplies; no E6 symbol. */
static u32 g_nr_tbup; static u64 g_nr_tbup_n[2];
static void nr_tbup(u64 s) { if (!g_nr_tbup) return; u32 f = 0, e = 0; u64 u0 = g_nr_up_n[2];
    nr_lock(); NrImg *c = nr_find(s); if (c && c->fam == NR_F_ASSET && c->way[c->cur].id) { f = c->way[c->cur].first; e = c->way[c->cur].nlev; } nr_unlock();
    if (f < e) { g_nr_tbup_n[0]++; nr_upload_levels(s, f, e, 2, 1); if (g_nr_up_n[2] != u0) g_nr_tbup_n[1]++; } }
static void nr_flush_tbq(void) {   /* --ngf-res-tbsync: re-read the queued re-based streamed surfaces (their own T# = the registry key) */
    if (!g_nr_tbsync || (!__atomic_load_n(&g_nr_ntbq, __ATOMIC_RELAXED) && !__atomic_load_n(&g_nr_tbq_lostf, __ATOMIC_RELAXED))) return;
    u64 list[NR_PEND]; u32 n;
    nr_lock(); n = g_nr_ntbq; mem_copy(list, g_nr_tbq, (u64)n * 8); g_nr_ntbq = 0; for (u32 k = 0; k < n; k++) { NrImg *img = nr_find(list[k]); if (img) img->tbq = 0; } nr_unlock();
    for (u32 k = 0; k < n; k++) {
        u64 m, z; u32 t[8]; UdrTexDesc dd; u32 rel = 3;
        if (nr_read_surface(list[k], &m, &z, t) && !udr_tsharp_decode(t, &dd)) { nr_lock(); NrImg *img = nr_find(list[k]); u64 nb = img ? img->sb_nb : 0; nr_unlock();
            rel = dd.base == nb ? 0 : m == nb ? 1 : 2; }
        g_nr_tbq_rel[rel]++; g_nr_tbq_n++;
        if (nr_refresh(list[k])) nr_tbup(list[k]); }
    while (g_nr_life && g_nr_lv && __atomic_load_n(&g_nr_tbq_lostf, __ATOMIC_ACQUIRE)) {   /* w46_m9_15: the surfaces whose re-base did not fit the queue (marked 2) are re-read too */
        n = 0; nr_lock(); __atomic_store_n(&g_nr_tbq_lostf, 0, __ATOMIC_RELEASE);
        for (u32 k = 0; k < g_nr_nlv; k++) { NrImg *c = &g_nr_t[g_nr_lv[k].slot]; if (c->tbq != 2) continue; if (n == NR_PEND) { __atomic_store_n(&g_nr_tbq_lostf, 1, __ATOMIC_RELEASE); break; } c->tbq = 0; list[n++] = c->surf; }
        nr_unlock();
        for (u32 k = 0; k < n; k++) { if (nr_refresh(list[k])) nr_tbup(list[k]); g_nr_li_tbq++; }
        if (!n) break;
    }
}
/* REGRESSION GUARD OLD: black textures / old picture for a frame. Cause: texture bound with levels it never received. Not fixed. Check lodge_cut before changing this (guards.py). */
static void nr_flush_pull(void) {   /* w46_m9_19 --ngf-res-pull: grow the queued streamed images to the level their bindings allow and read the levels without texels from the surface's memory */
    if (!g_nr_pull) return;
    g_nr_pl_tick++; if (!__atomic_load_n(&g_nr_npullq, __ATOMIC_RELAXED)) return;
    u64 list[256]; u32 n;
    nr_lock(); n = g_nr_npullq; mem_copy(list, g_nr_pullq, (u64)n * 8); g_nr_npullq = 0; for (u32 k = 0; k < n; k++) { NrImg *img = nr_find(list[k]); if (img) img->pull_q = 0; } nr_unlock();
    for (u32 k = 0; k < n; k++) { u64 s = list[k]; u32 miss = 0, f0 = 0, f1 = 0;
        nr_lock(); NrImg *img = nr_find(s); if (img && img->way[img->cur].id) f0 = img->way[img->cur].first; nr_unlock();
        if (!img || !nr_refresh(s)) continue;
        nr_lock(); img = nr_find(s);
        if (img && img->fam == NR_F_ASSET && img->way[img->cur].id) { const NrWay *y = &img->way[img->cur]; f1 = y->first;
            for (u32 i = img->pull_first > y->first ? img->pull_first : y->first; i < y->nlev && i < 16; i++) if (!(y->mask >> i & 1)) miss |= 1u << i; }
        nr_unlock();
        g_nr_pl_surf++; if (f1 < f0) g_nr_pl_grow++;
        for (u32 i = 0; i < 16; i++) if (miss >> i & 1) { nr_upload_levels(s, i, i + 1, 2, 0); g_nr_pl_lv++; } }
}
static void w50_pullnow_run(void) { if (g_w50_pullnow && g_nr_pull && __atomic_load_n(&g_nr_npullq, __ATOMIC_RELAXED)) { g_w50_pullnow_n++; nr_flush_pull(); } }   /* w50 PULLNOW: end of a submit */
static void nr_flush_recheck(void) {   /* w46_m9_36 --ngf-res-recheck: once per flip, on the flip thread */
    if (!g_nr_rck || !g_nr_lh || !g_nr_t) return;
    u64 budget = (u64)g_nr_rck << 20, done = 0; u32 scanned = 0; g_nr_rc_n[0]++;
    while (done < budget && scanned < NR_N) {
        UdrTexDesc d; u32 wi = 0, wfirst = 0, nlimg = 0, mask = 0; UdrId id = 0; u64 base = 0, s = 0;
        nr_lock();
        for (; scanned < NR_N && !s; scanned++) {
            NrImg *c = &g_nr_t[g_nr_rc_cur]; g_nr_rc_cur = (g_nr_rc_cur + 1) & (NR_N - 1);
            if (c->surf <= 1 || c->fam != NR_F_ASSET || !c->rc_seen || !c->way[c->cur].id) continue;
            s = c->surf; d = c->d; wi = c->cur; id = c->way[wi].id; base = c->way[wi].base; wfirst = c->way[wi].first; nlimg = c->way[wi].nlev; mask = c->way[wi].mask;
        }
        nr_unlock();
        if (!s) break;
        d.base = base; UdrMipLevel L[16]; u32 nl = d.nlev > 16 ? 16 : d.nlev; if (nlimg < nl) nl = nlimg;
        udr_mip_chain(d.tile_mode, d.bpe, (int)d.bc, d.w, d.h, d.bc ? (d.pitch + 3) / 4 : d.pitch, d.depth_or_layers, d.is3d, (int)d.pow2pad, d.nlev > 16 ? 16 : d.nlev, L);
        g_nr_rc_n[1]++; int ch = 0;
        for (u32 i = wfirst; i < nl; i++) {
            if (!(mask >> i & 1)) continue;
            u64 addr = base + L[i].offset, sz = L[i].size, old = 0;
            if (!sz || !mem_ok(addr, sz)) { g_nr_rc_n[6]++; continue; }
            u64 hh = nr_hash64((const u8 *)addr, sz); done += sz; g_nr_rc_n[7] += sz; g_nr_rc_n[2]++;
            nr_lock(); int have = nr_lh_get(nr_lh_key(id, i), &old); nr_unlock();
            if (!have) { g_nr_rc_n[5]++; continue; }
            if (old != hh) { nr_upload_from(s, i, addr, &d, L, wi, 2); g_nr_rc_n[3]++; ch = 1; }
        }
        if (ch) g_nr_rc_n[4]++;
    }
}
static int g_nr_on;
static void ngf_res_submit_sync(void) { if (g_nr_on) { g_nr_tbq_sync++; nr_flush_tbq(); nr_flush_pull(); } }
static void nr_flush_resized(void) {
    nr_flush_tbq();
    u64 list[NR_PEND]; u32 n;
    nr_lock(); n = g_nr_nresz; mem_copy(list, g_nr_resz, (u64)n * 8); g_nr_nresz = 0; nr_unlock();
    for (u32 k = 0; k < n; k++) { nr_refresh(list[k]); nr_lock(); NrImg *img = nr_find(list[k]); if (img) img->resize_pend = 0; nr_unlock(); }
}
/* w46_m9_38 --ngf-res-own (R43, see ngf_res_img_bind): 1 = the registry now has a surface under this address */
enum { NR_OWN_NEG = 4096 };   /* w46_m9_39 (user 10.44): no scan budget - every binding without a key is looked up; the list only avoids repeating a scan for the same address in one flip, and a full list scans again */
static u64 g_nr_own_neg[NR_OWN_NEG]; static u32 g_nr_own_nneg, g_nr_own_scans; static u64 g_nr_own_flip = ~0ull;
static int nr_own_key(u64 base) {   /* under nr_lock */
    u32 h = NR_HASH(base) & (2 * NR_N - 1);
    for (u32 n = 0; n < 2 * NR_N; n++, h = (h + 1) & (2 * NR_N - 1)) { NrMh *e = &g_nr_mh[h]; if (!e->key) break; if (e->key == base && g_nr_t[e->slot].surf > 1) return 1; }
    return 0; }
static int nr_own_resync(u64 base) {
    nr_lock(); g_nr_own_n[0]++;
    if (g_nr_own_flip != g_nr_flips) { g_nr_own_flip = g_nr_flips; g_nr_own_nneg = 0; g_nr_own_scans = 0; }
    for (u32 k = 0; k < g_nr_own_nneg; k++) if (g_nr_own_neg[k] == base) { g_nr_own_n[5]++; nr_unlock(); return 0; }
    nr_unlock();
    nr_flush_resized();   /* the re-bases and residency changes already queued (this also applies the --ngf-res-tbsync queue) */
    nr_lock();
    if (nr_own_key(base)) { g_nr_own_n[1]++; nr_unlock(); return 1; }
    if (g_nr_own_nneg >= NR_OWN_NEG) g_nr_own_n[6]++;   /* counted only */
    g_nr_own_scans++;
    u64 surf = 0; u32 by = 0;
    for (u32 k = 0; k < g_nr_nlv && !surf; k++) { const NrImg *q = &g_nr_t[g_nr_lv[k].slot]; u64 m, z; u32 t[8]; UdrTexDesc qd;
        if (q->surf <= 1 || q->fam == NR_F_UI) continue;
        if (!nr_read_surface(q->surf, &m, &z, t)) continue;
        if (!udr_tsharp_decode(t, &qd) && qd.base == base) { surf = q->surf; by = 2; }
        else if (m == base) { surf = q->surf; by = 3; } }
    nr_unlock();
    int ok = 0;
    if (surf) { nr_refresh(surf); nr_lock(); ok = nr_own_key(base); g_nr_own_n[ok ? by : 7]++; nr_unlock(); }
    if (!ok) { nr_lock(); if (!surf) g_nr_own_n[4]++; if (g_nr_own_nneg < NR_OWN_NEG) g_nr_own_neg[g_nr_own_nneg++] = base; nr_unlock(); }
    return ok;
}
/* deferred creations (Init without a texel event by the next flip): created with the whole chain */
static void nr_create_pending(void) {
    u64 list[256]; u32 n = 0;
    nr_lock();
    u32 keep = 0;
    for (u32 k = 0; k < g_nr_npc; k++) {
        if (g_nr_pc[k].flip < g_nr_flips && n < 256) list[n++] = g_nr_pc[k].surf; else g_nr_pc[keep++] = g_nr_pc[k]; }
    g_nr_npc = keep;
    nr_unlock();
    for (u32 k = 0; k < n; k++) {
        nr_lock(); NrImg *img = nr_find(list[k]); int pend = img && img->pend_create && !img->way[img->cur].id; nr_unlock();
        if (pend) { g_nr_pc_created++; nr_refresh(list[k]); }
    }
}
/* the engine's GPU texel copy: dst (surface memory), src (staging bytes, or the surface's own old memory for a move), bytes.
   The mip levels that lie inside [dst, dst + bytes) and were not uploaded yet become IMAGE_WRITEs; a level split over several
   copy chunks is collected until complete. */
/* N101 (dev, --ngf-desc): GPU texel copies whose destination is not registered - their 64 KB pages and exact destinations, so a
   T# registry miss can be checked against them (are the missing textures filled by copies into unregistered memory?). Data only. */
enum { NR_UC_N = 1 << 20, NR_UD_N = 1 << 16, NR_MB_N = 1 << 18 };
static u64 *g_nr_ucp, *g_nr_ucd, *g_nr_mbs; static u64 g_nr_ucp_n, g_nr_ucd_n, g_nr_mbs_n, g_nr_uc_full;
static int nr_set_put(u64 *t, u32 cap, u64 key, u64 *cnt) {   /* 1 = newly added */
    if (!t || !key) return 0; u32 h = (u32)((key * 0x9E3779B97F4A7C15ull) >> 40) & (cap - 1);
    for (u32 n = 0; n < 64; n++, h = (h + 1) & (cap - 1)) { if (t[h] == key) return 0; if (!t[h]) { t[h] = key; (*cnt)++; return 1; } }
    g_nr_uc_full++; return 0; }
static int nr_set_has(const u64 *t, u32 cap, u64 key) {
    if (!t || !key) return 0; u32 h = (u32)((key * 0x9E3779B97F4A7C15ull) >> 40) & (cap - 1);
    for (u32 n = 0; n < 64; n++, h = (h + 1) & (cap - 1)) { if (t[h] == key) return 1; if (!t[h]) return 0; }
    return 0; }
static void nr_uc_note(u64 dst, u32 bytes) {
    if (!g_ngf_desc) return;
    if (!g_nr_ucp) { g_nr_ucp = (u64 *)calloc(NR_UC_N, 8); g_nr_ucd = (u64 *)calloc(NR_UD_N, 8); g_nr_mbs = (u64 *)calloc(NR_MB_N, 8); }
    nr_set_put(g_nr_ucd, NR_UD_N, dst, &g_nr_ucd_n);
    for (u64 p = dst >> 16, e = (dst + (bytes ? bytes : 1) - 1) >> 16; p <= e; p++) nr_set_put(g_nr_ucp, NR_UC_N, p + 1, &g_nr_ucp_n);
}
static int nr_src_is_surface(u64 src) {   /* under nr_lock */
    for (u32 k = 0; k < g_nr_nlv; k++) { const NrLive *v = &g_nr_lv[k]; if (v->mem && src >= v->mem && src < v->mem + v->size) return 1; }
    u32 n = g_nr_ret_n < 8192 ? g_nr_ret_n : 8192;
    for (u32 k = 0; k < n; k++) { const NrRet *r = &g_nr_ret[k]; if (r->size && src >= r->key && src < r->key + r->size) return 1; }
    return 0; }
/* n312 FLASH FIX (dev candidate, 23 Dec). The engine moves a streamed texture inside its pool as a round trip: copy 1 pool -> staging,
   copy 2 staging -> pool (both GPU copies issued through this function within microseconds). At copy 2 the staging bytes in GAME MEMORY
   are still those of the PREVIOUS round trip (copy 1 has not executed / been written back), so hashing or uploading from them shows a
   foreign texture for one frame (the single-frame "paper card" flashes). Copies whose destination is not a surface (= staging) are
   remembered; a later copy whose SOURCE overlaps such a destination within N312_TICKS is a move: a resident level keeps its texels. */
typedef struct { u64 dst, n, t; } N312Cp; static N312Cp g_n312_cp[64]; static volatile u32 g_n312_i; static volatile u32 g_n312_n[3];
enum { N312_SLOTS = 64 }; static const u64 N312_TICKS = 3000000000ull;   /* about 1 s of TSC */
static void n312_note(u64 dst, u64 n, u64 t) { u32 i = __atomic_fetch_add(&g_n312_i, 1, __ATOMIC_RELAXED) & (N312_SLOTS - 1); g_n312_cp[i].t = 0; g_n312_cp[i].dst = dst; g_n312_cp[i].n = n; g_n312_cp[i].t = t; }
static int n312_stale(u64 src, u64 n, u64 t) { for (u32 i = 0; i < N312_SLOTS; i++) { const N312Cp *c = &g_n312_cp[i]; if (c->t && t - c->t < N312_TICKS && src < c->dst + c->n && c->dst < src + n) return 1; } return 0; }
static void nr_on_copy(u64 dst, u64 src, u32 bytes) {
    g_nr_cp_n++; g_nr_cp_bytes += bytes; u64 n312_t = __builtin_ia32_rdtsc();
    nr_flush_resized();
    int how = 0;
    nr_lock(); NrImg *img = nr_by_mem(dst, &how); u64 s = img ? img->surf : 0; nr_unlock();
    if (!s) {
        g_nr_cp_unres++;
        nr_lock(); u32 cls = 0, n = g_nr_ret_n < 8192 ? g_nr_ret_n : 8192;   /* 0 never registered, 1 stale key (moved), 2 stale range, 3 destroyed surface, 4 destroyed range */
        for (u32 k = 0; k < n && !cls; k++) { const NrRet *r = &g_nr_ret[k]; if (r->key == dst) cls = r->why == 1 ? 1 : 3; }
        for (u32 k = 0; k < n && !cls; k++) { const NrRet *r = &g_nr_ret[k]; if (dst > r->key && dst < r->key + r->size) cls = r->why == 1 ? 2 : 4; }
        if (!cls) nr_uc_note(dst, bytes);   /* under the registry lock (the miss sampler reads the sets under it too) */
        nr_unlock(); g_nr_cp_unres_cls[cls]++; n312_note(dst, bytes, n312_t); return;   /* n312: not a surface = a staging destination */
    }
    g_nr_cp_how[how]++;
    nr_lock(); int isui = nr_find(s) && nr_find(s)->fam == NR_F_UI; nr_unlock(); if (isui) { g_nr_cp_noimg++; return; }   /* a Scaleform plane entry, not a surface object */
    for (int t = 0; g_nr_life && (g_nr_life_m & 2) && t < 3; t++) {   /* w46_m9_15: the surface object is re-read; a destination outside the memory it holds NOW was resolved through a stale key */
        nr_refresh(s);
        nr_lock(); NrImg *v = nr_find(s); int in = v && ((v->mem && dst >= v->mem && dst < v->mem + v->size) || (v->tb && dst >= v->tb && dst < v->tb + v->size));
        NrImg *o = in ? 0 : nr_by_mem(dst, &how); u64 s2 = o ? o->surf : 0; int ui = o && o->fam == NR_F_UI; nr_unlock();
        if (in) break;
        g_nr_li_reres++;
        if (!s2 || s2 == s || ui || t == 2) { g_nr_li_unres++; return; }
        s = s2;
    }
    if (!nr_refresh(s)) { g_nr_cp_noimg++; return; }   /* resolved, but the surface has no image (over budget / unsupported) */
    nr_lock(); NrImg *c = nr_find(s);
    if (!c || !c->way[c->cur].id) { nr_unlock(); g_nr_cp_noimg++; return; }
    UdrTexDesc d = c->d; u32 wi = c->cur; u32 mask = c->way[wi].mask; u32 nlimg = c->way[wi].nlev, wfirst = c->way[wi].first; if (c->fam == NR_F_INIT) c->fam = NR_F_ASSET;
    nr_unlock();
    UdrMipLevel L[16]; u32 nl = d.nlev > 16 ? 16 : d.nlev; if (nl > nlimg) nl = nlimg;
    udr_mip_chain(d.tile_mode, d.bpe, (int)d.bc, d.w, d.h, d.bc ? (d.pitch + 3) / 4 : d.pitch, d.depth_or_layers, d.is3d, (int)d.pow2pad, nl, L);
    u64 de = dst + bytes;
    int n312_stg = n312_stale(src, bytes, n312_t);   /* n312: the source was just the destination of another GPU copy - its bytes in game memory are not current */
    int mv = 0; if (g_nr_own & 2) { nr_lock(); mv = nr_src_is_surface(src); nr_unlock(); if (mv) g_nr_own_mv[0]++; }   /* w46_m9_39 R43 part 2 */
    if (g_nr_lvlfix && wfirst) { UdrMipLevel F[16]; u32 fn = d.nlev > 16 ? 16 : d.nlev;   /* w46_m9_12: count only */
        udr_mip_chain(d.tile_mode, d.bpe, (int)d.bc, d.w, d.h, d.bc ? (d.pitch + 3) / 4 : d.pitch, d.depth_or_layers, d.is3d, (int)d.pow2pad, fn, F);
        for (u32 i = 0; i < wfirst && i < fn; i++) { u64 la = d.base + F[i].offset; if (la + F[i].size > dst && la < de) g_nr_lf_finer++; } }
    for (u32 i = 0; i < wfirst && i < nl; i++) { u64 la = d.base + L[i].offset; if (la + L[i].size > dst && la < de) __atomic_add_fetch(&g_nr_gu_n[0], 1, __ATOMIC_RELAXED); }   /* audit w10 GROWUP: counted always */
    for (u32 i = (g_nr_growup && !d.is3d) ? 0 : wfirst; i < nl; i++) {   /* audit w10 GROWUP: finer levels too (nr_upload_from grows the image) */
        u64 la = d.base + L[i].offset, le = la + L[i].size;
        if (le <= dst || la >= de) continue;
        if (mask & (1u << i)) {   /* already resident: a move of old mips, or (w60_185 --ngf-res-cpcheck) new texels for a level uploaded too early */
            if (mv) { g_nr_own_mv[1]++; g_nr_cp_skip++; continue; }   /* w46_m9_39: a move - the image keeps its texels */
            if (n312_stg) {   /* n312: a move through staging - the resident level keeps its texels */
                u32 q_ = __atomic_add_fetch(&g_n312_n[0], 1, __ATOMIC_RELAXED); if (q_ <= 12) { say("  n312 resident level kept (move through staging; staging bytes in game memory not current): dst "); say_hex(dst); say(" src "); say_hex(src); say(" level "); say_dec(i); say("\n"); }
                g_nr_cp_skip++; continue; }
            if (g_nr_own & 2) g_nr_own_mv[3]++;
            if (g_nr_lh && la >= dst && le <= de && mem_ok(src + (la - dst), L[i].size)) {
                u64 hh = nr_hash64((const u8 *)(src + (la - dst)), L[i].size), old = 0; int have;
                nr_lock(); NrImg *k = nr_find(s); UdrId kid = k ? k->way[wi].id : 0; have = kid && nr_lh_get(nr_lh_key(kid, i), &old); nr_unlock();
                if (kid && (!have || old != hh)) { nr_upload_from(s, i, src + (la - dst), &d, L, wi, 2); g_nr_cp_reup++; continue; }
                g_nr_cp_samec++; }
            else if (g_nr_lh) g_nr_cp_respart++;
            g_nr_cp_skip++; continue; }
        if (mv) g_nr_own_mv[2]++;
        if (la >= dst && le <= de) {   /* whole level in this chunk: upload it from the staging bytes */
            if (n312_stg) { u32 q_ = __atomic_add_fetch(&g_n312_n[1], 1, __ATOMIC_RELAXED); if (q_ <= 12) { say("  n312 (count only) NEW level uploaded from staging bytes that are not current: dst "); say_hex(dst); say(" level "); say_dec(i); say("\n"); } }
            if (!mem_ok(src + (la - dst), L[i].size)) { g_nr_unreadable++; continue; }
            nr_upload_from(s, i, src + (la - dst), &d, L, wi, 2);
            g_nr_cp_up++;
        } else {   /* partial: collect */
            u64 lo = la > dst ? la : dst, hi = le < de ? le : de;
            if (!mem_ok(src + (lo - dst), hi - lo)) { g_nr_unreadable++; continue; }
            nr_lock(); NrImg *k = nr_find(s);
            if (k) {
                if (k->part && k->part_level != i) { nr_part_free(k); g_nr_cp_partdrop++; }
                if (!k->part) { k->part = (u8 *)malloc((size_t)L[i].size); k->part_level = i; k->part_size = L[i].size; k->part_cov = 0; if (k->part) h_memset(k->part, 0, L[i].size); }
                if (k->part) { mem_copy(k->part + (lo - la), (const void *)(src + (lo - dst)), hi - lo); k->part_cov += hi - lo; g_nr_cp_part++; }
                if (k->part && k->part_cov >= k->part_size) { u8 *pb = k->part; k->part = 0; k->part_cov = 0; nr_unlock(); nr_upload_from(s, i, (u64)pb, &d, L, wi, 2); free(pb); g_nr_cp_up++; continue; }
            }
            nr_unlock();
        }
    }
}

/* ----------------------------------------------------------------------------------------------- probes */
static volatile u32 g_nr_xl;
static UdrCtx *ngf_res_device(void) { return g_nr_on ? g_nr_vk : 0; }   /* C3: the NGF device (0 when --ngf-res is not running) */
static void nr_hijack(u64 *slot, u32 id, u64 rdi) {
    u64 ret = *slot;
    if (ret == (u64)g_nr_exit) { __atomic_add_fetch(&g_nr_tail, 1, __ATOMIC_RELAXED); return; }   /* a tail call from a hijacked caller */
    feas_lock(&g_nr_xl);
    NrRec *r = 0; for (u32 k = 0; k < NR_REC; k++) if (!g_nr_rec[k].used) { r = &g_nr_rec[k]; break; }
    if (!r) { feas_unlock(&g_nr_xl); __atomic_add_fetch(&g_nr_rec_full, 1, __ATOMIC_RELAXED); return; }
    r->used = 1; r->slot = (u64)slot; r->ret = ret; r->rdi = rdi; r->id = id; r->seq0 = __atomic_load_n(&g_nr_seq, __ATOMIC_RELAXED); r->tid = GetCurrentThreadId();
    feas_unlock(&g_nr_xl);
    *slot = (u64)g_nr_exit;
}
static void nr_probe(u64 *P, u32 id) {
    if (id >= H_N || !g_nr_on) return;
    u64 t0 = plat_ticks();
    __atomic_add_fetch(&g_nr_calls[id], 1, __ATOMIC_RELAXED);
    u64 rdi = P[32 + R_DI], rsi = P[32 + R_SI], rdx = P[32 + R_DX]; u32 ecx = (u32)P[32 + R_CX];
    u64 *slot = (u64 *)((u8 *)P + 0x200);
    switch (id) {
    case H_INIT: case H_READ: case H_DEFAULT: case H_SCALEFORM: nr_hijack(slot, id, rdi); break;
    case H_DROP: nr_on_drop(rdi); break;
    case H_POSTINIT: nr_on_postinit(rsi); break;
    case H_DTOR: nr_on_dtor(rdi); break;
    case H_SETBASE: nr_on_setbase(rdi, rsi); break;
    case H_MIPRES: nr_on_mipres(rdi); break;
    case H_COPY: nr_on_copy(rsi, rdx, ecx); break;
    default: break;   /* H_BATCHDEL: counted only */
    }
    u64 dt = plat_ticks() - t0; __atomic_add_fetch(&g_nr_t_cpu, dt, __ATOMIC_RELAXED); __atomic_add_fetch(&g_nr_t_frame, dt, __ATOMIC_RELAXED);
}
static void nr_exit_probe(u64 *P, u32 id) {
    (void)id;
    u64 t0 = plat_ticks();
    u64 *slot = (u64 *)((u8 *)P + 0x200); NrRec r; int ok = 0;
    feas_lock(&g_nr_xl);
    for (u32 k = 0; k < NR_REC; k++) if (g_nr_rec[k].used && g_nr_rec[k].slot == (u64)slot) { r = g_nr_rec[k]; g_nr_rec[k].used = 0; ok = 1; break; }
    feas_unlock(&g_nr_xl);
    if (!ok) { say("\n*** ngf-res: exit stub without a record for return slot "); say_hex((u64)slot); say(" - stopping\n"); plat_log_flush(0, 2000, 1); plat_exit(23); return; }
    *slot = r.ret;
    if (r.id == H_INIT) nr_on_init_exit(r.rdi);
    else if (r.id == H_READ) nr_on_read_exit(r.rdi);
    else if (r.id == H_DEFAULT) nr_on_default_exit(&r);
    else if (r.id == H_SCALEFORM) nr_on_sf_exit(r.rdi, P[32 + 14]);
    u64 dt = plat_ticks() - t0; __atomic_add_fetch(&g_nr_t_cpu, dt, __ATOMIC_RELAXED); __atomic_add_fetch(&g_nr_t_frame, dt, __ATOMIC_RELAXED);
}
/* hook prologue rule: 55 48 89 e5 + 53 -> 5 bytes, + 41 50..57 -> 6 bytes (all position independent); SetBase: its 8 known bytes */
static int nr_cover(const u8 *p, u32 k) {
    static const u8 setbase[8] = {0x8a, 0x47, 0x32, 0x24, 0x03, 0x0f, 0xb6, 0xc0};
    if (k == H_SETBASE) { for (int i = 0; i < 8; i++) if (p[i] != setbase[i]) return 0; return 8; }
    if (p[0] == 0x55 && p[1] == 0x48 && p[2] == 0x89 && p[3] == 0xe5) { if (p[4] == 0x53) return 5; if (p[4] == 0x41 && p[5] >= 0x50 && p[5] <= 0x57) return 6; }
    return 0;
}
static void ngf_res_install(Module *m, u8 *limit) {
    if (g_feas_surf || g_feas_rtpool) { say("  NGF resources: not installed - mutually exclusive with --feas-surf / --feas-rtpool (they probe the same functions)\n"); g_ngf_res = 0; g_ngf_res_cmp = 0; return; }
    if (!g_stub_w) { say("  NGF resources: no stub area - not installed\n"); g_ngf_res = 0; g_ngf_res_cmp = 0; return; }
    if (g_nr_cpcheck) g_nr_lh = (NrLh *)calloc(NR_LH_N, sizeof(NrLh));   /* w60_185: 4 MB */
    g_nr_t = (NrImg *)plat_reserve_any((u64)NR_N * sizeof(NrImg)); g_nr_mh = (NrMh *)plat_reserve_any((u64)2 * NR_N * sizeof(NrMh)); g_nr_lv = (NrLive *)plat_reserve_any((u64)NR_N * sizeof(NrLive)); g_nr_lix = (u32 *)plat_reserve_any((u64)NR_N * 4);   /* N47 */
    if (!g_nr_t || !g_nr_mh || !plat_commit_rw(g_nr_t, (u64)NR_N * sizeof(NrImg)) || !plat_commit_rw(g_nr_mh, (u64)2 * NR_N * sizeof(NrMh)) || !g_nr_lv || !g_nr_lix || !plat_commit_rw(g_nr_lv, (u64)NR_N * sizeof(NrLive)) || !plat_commit_rw(g_nr_lix, (u64)NR_N * 4)) { say("  NGF resources: state allocation failed - not installed\n"); g_ngf_res = 0; g_ngf_res_cmp = 0; return; }
    if (g_ngf_res_cmp) {
        g_nr_hash = 1; g_nr_j = (NrJ *)plat_reserve_any((u64)NR_JN * sizeof(NrJ));
        if (!g_nr_j || !plat_commit_rw(g_nr_j, (u64)NR_JN * sizeof(NrJ))) { g_nr_j = 0; g_nr_hash = 0; g_ngf_res_cmp = 0; say("  NGF resources: journal allocation failed - compare off\n"); }
    }
    if (!nr_vk_start()) { g_ngf_res = 0; g_ngf_res_cmp = 0; return; }
    g_fs_host_h[0] = CreateThread(0, 4u << 20, (void *)nr_thread, 0, 0, 0);
    u8 *w = g_stub_w, *retb = w; *w++ = 0xC3; w = (u8 *)(((u64)w + 15) & ~15ull);
    g_nr_exit = w; w[0] = 0x48; w[1] = 0x83; w[2] = 0xec; w[3] = 0x08;   /* sub rsp,8: the slot the function's ret popped (as feas.c M1) */
    w = probe_emit_stub(w + 4, 0, m->base, 0, retb, (void *)&nr_exit_probe);
    int ninst = 0;
    for (u32 k = 0; k < H_N; k++) {
        u32 va = g_nr_h[k].va; u8 *p = m->base + va;
        int cover = (u64)va + 16 <= m->size ? nr_cover(p, k) : 0;
        if (!cover || w + 512 > limit) { say("  NGF resources: hook "); say_hex(va); say(" "); say(g_nr_h[k].name); say(" not installed (prologue differs / no stub space)\n"); continue; }
        u8 *st = w; w = probe_emit_stub(w, k, p, (u32)cover, p + cover, (void *)&nr_probe);
        p[0] = 0xe9; *(i32 *)(p + 1) = (i32)(st - (p + 5)); for (int i = 5; i < cover; i++) p[i] = 0x90;
        g_nr_inst[k] = 1; ninst++;
    }
    g_stub_w = w; g_nr_on = 1;
    say("  NGF resources (--ngf-res, development): "); say_dec(ninst); say(" of "); say_dec(H_N); say(" lifecycle hooks installed, VRAM budget "); say_dec(g_nr_vram_mb);
    say(" MB"); say(g_nr_hash ? ", upload journal for the E6 comparison on" : ""); say("\n");
}

/* ----------------------------------------------------------------------------------------------- flip, metrics */
static void nr_count_live(u64 *live, u64 *noup, u64 *noid, u64 *vram_est) {
    for (u32 f = 0; f < NR_NFAM; f++) { live[f] = 0; noup[f] = 0; noid[f] = 0; }
    *vram_est = 0;
    nr_lock();
    for (u32 k = 0; k < NR_N; k++) { NrImg *i = &g_nr_t[k]; if (i->surf <= 1) continue;
        const NrWay *y = &i->way[i->cur]; u32 f = i->fam < NR_NFAM ? i->fam : 0;
        live[f]++; if (!y->id) noid[f]++; else if (!y->mask && f != NR_F_POOL) noup[f]++; }
    *vram_est = g_nr_vram_est;
    nr_unlock();
}
static void nr_csv(void) {
    u64 live[NR_NFAM], noup[NR_NFAM], noid[NR_NFAM], est, cr = 0, de = 0, lv = 0, un = 0, ub = 0;
    nr_count_live(live, noup, noid, &est);
    for (u32 f = 0; f < NR_NFAM; f++) { cr += g_nr_created[f]; de += g_nr_destroyed[f]; lv += live[f]; }
    for (int k = 0; k < 4; k++) { un += g_nr_up_n[k]; ub += g_nr_up_b[k]; }
    static int hdr;
    if (!hdr++) say("NGFRES_CSV_HEADER,flip,images_created,images_destroyed,surfaces_live,uploads,upload_mb,unsupported_formats,detile_failures,vram_est_mb,backend_live_mb,cpu_ms_total,backend_ms_total,frame_cpu_ms_max\n");
    say("NGFRES_CSV,"); say_dec((i64)g_nr_flips); say(","); say_dec((i64)cr); say(","); say_dec((i64)de); say(","); say_dec((i64)lv); say(","); say_dec((i64)un); say(","); say_dec((i64)(ub >> 20));
    say(","); say_dec((i64)g_nr_uns_tot); say(","); say_dec((i64)g_nr_unreadable); say(","); say_dec((i64)(est >> 20));
    say(","); say_dec((i64)(g_nr_snap_ok ? g_nr_stat.live_image_bytes >> 20 : 0)); say(","); say_dec((i64)nr_ms(g_nr_t_cpu)); say(","); say_dec((i64)nr_ms(g_nr_t_back)); say(","); say_dec((i64)nr_ms(g_nr_t_frame_max)); say("\n");
    __atomic_store_n(&g_nr_snap_ok, 0, __ATOMIC_RELEASE); __atomic_store_n(&g_nr_snap_req, 1, __ATOMIC_RELEASE);   /* the executor takes the backend statistics for the next line */
}
/* REGRESSION GUARD UI3: stale letters in prompts. Cause: glyph sheet above the re-read limit (1 MB). Fixed: w60_178. Check ep6 before changing this (guards.py). */
static void n339_flip(void) {   /* n339 LATE TEXELS: flip thread, 32 watched levels per flip */
    u32 fl = (u32)g_nr_flips;
    u32 top = __atomic_load_n(&g_n339_top, __ATOMIC_RELAXED); if (!top) return;
    for (u32 q = 0, nq = top / 16 > 32 ? (top / 16 > 512 ? 512 : top / 16) : 32; q < nq && q < top; q++) { u32 k = g_n339_cur % top; g_n339_cur = (k + 1) % top;   /* every level once in 16 flips at most, as before */
        n339_lock(); N339W w = g_n339_w[k]; n339_unlock(); if (!w.s) continue;
        if (fl - w.fc > 900 && N339_CAP == N339_OLD) {   /* n493: with the page store switches a watch lasts as long as the image */ n339_lock(); if (g_n339_w[k].s == w.s && g_n339_w[k].lv == w.lv) n339_del(k); n339_unlock(); g_n339_c[w.hits ? 4 : 5]++; continue; }
        nr_lock(); NrImg *img = nr_find(w.s); int ok = img && img->way[img->cur].id && (img->way[img->cur].mask >> w.lv & 1); UdrTexDesc d; u32 wi = 0; u64 base = 0; h_memset(&d, 0, sizeof d);
        if (ok) { d = img->d; wi = img->cur; base = img->way[wi].base; } nr_unlock();
        if (!ok) { n339_lock(); if (g_n339_w[k].s == w.s && g_n339_w[k].lv == w.lv) n339_del(k); n339_unlock(); g_n339_c[6]++; continue; }
        d.base = base; UdrMipLevel L[16]; u32 nl = d.nlev > 16 ? 16 : d.nlev; if (!nl) nl = 1; if (w.lv >= nl) continue;
        udr_mip_chain(d.tile_mode, d.bpe, (int)d.bc, d.w, d.h, d.bc ? (d.pitch + 3) / 4 : d.pitch, d.depth_or_layers, d.is3d, (int)d.pow2pad, nl, L);
        u64 a = base + L[w.lv].offset, n = L[w.lv].size; if (n < 4096 || !mem_ok(a, n)) continue;
        u64 sg = n339_sig(a, n); if (!w.pend && !(q & 15)) vmap_sig_cmp(sg == w.sig, w.vh, vmap_sig_vh(a, n)); if (sg == w.sig) { if (w.pend) { n339_lock(); g_n339_w[k].pend = 0; n339_unlock(); } continue; }
        if (sg != w.pend) { n339_lock(); if (g_n339_w[k].s == w.s && g_n339_w[k].lv == w.lv) g_n339_w[k].pend = sg; n339_unlock(); continue; }   /* changed: wait until it stands still for one more check */
        if (w.why == 8) { g_n339_un[1]++; g_n339_un[2] += n; if (g_n339_un[1] <= 40) { say("  n494 UNWATCHED TEXTURE CHANGED: surface "); say_hex(w.s); say(" base "); say_hex(base); say(" "); say_dec(d.w); say("x"); say_dec(d.h); say(" fmt "); say_dec(d.fmt); say(" level "); say_dec(w.lv); say(" bytes "); say_dec((i64)n); say(" flips after its upload "); say_dec(fl - w.f0); say(" flip "); say_dec(fl); say("\n"); }
            if (g_ngf_c5_probeps == 0x8e8) { n339_lock(); if (g_n339_w[k].s == w.s && g_n339_w[k].lv == w.lv) { g_n339_w[k].sig = sg; g_n339_w[k].pend = 0; } n339_unlock(); continue; } g_n339_un[3]++; }
        __atomic_store_n(&g_n339_scan, 1, __ATOMIC_RELEASE); nr_upload_from(w.s, w.lv, a, &d, L, wi, 2); __atomic_store_n(&g_n339_scan, 0, __ATOMIC_RELEASE);
        n339_lock(); if (g_n339_w[k].s == w.s && g_n339_w[k].lv == w.lv) g_n339_w[k].hits++; n339_unlock();
        { u64 c_ = ++g_n339_c[3]; if (c_ <= 60) { say("  n339 LATE TEXELS: surface "); say_hex(w.s); say(" base "); say_hex(base); say(" "); say_dec(d.w); say("x"); say_dec(d.h); say(" fmt "); say_dec(d.fmt); say(d.img_type == UDR_IMG_CUBE ? " cube" : d.is3d ? " volume" : " 2D");
            say(" level "); say_dec(w.lv); say(" ("); say_dec((i64)n); say(" bytes) read again "); say_dec(fl - w.f0); say(" flips after its upload (flip "); say_dec(fl); say("); at the upload: recent copy destination "); say_dec((w.why >> 1) & 1); say(", cube "); say_dec((w.why >> 2) & 1); say("\n"); } } }
}
static void ngf_res_flip(void) {
    if (!g_nr_on) return;
    u64 t0 = plat_ticks();
    g_nr_flips++;
    nr_flush_resized(); nr_create_pending(); nr_flush_recheck(); n339_flip();
    u64 list[NR_PEND]; u32 n;
    nr_lock(); n = g_nr_ndyn; mem_copy(list, g_nr_dyn, (u64)n * 8); g_nr_ndyn = 0; nr_unlock();
    for (u32 k = 0; k < n; k++) {   /* re-based (dynamic) images: upload the levels whose source bytes changed */
        nr_lock(); NrImg *img = nr_find(list[k]); u32 nl = img ? img->way[img->cur].nlev : 0; nr_unlock();
        if (nl) nr_upload_levels(list[k], 0, nl, 3, 1);
    }
    __atomic_store_n(&g_nr_kick, 1, __ATOMIC_RELEASE);   /* the executor finishes the frame's work (udr_finish) */
    u64 dt = plat_ticks() - t0; __atomic_add_fetch(&g_nr_t_cpu, dt, __ATOMIC_RELAXED);
    u64 fr = __atomic_exchange_n(&g_nr_t_frame, 0, __ATOMIC_RELAXED) + dt; if (fr > g_nr_t_frame_max) g_nr_t_frame_max = fr;
    if (g_nr_flips - g_nr_lastcsv >= 600) { g_nr_lastcsv = g_nr_flips; nr_csv(); }
}
/* N99 (dev, --ngf-desc): why a T# base (submit-time words, sampled) is not an exact registered key. Classes: 0 never seen,
   1 exact key but no image, 2 inside a live surface by memory range, 3 inside by T#-base range, 4 old key of a moved surface,
   5 inside an old range, 6 destroyed surface key, 7 inside a destroyed range. Families of the range hits. Data only. */
static volatile u64 g_nr_mc_uc[4], g_nr_mc_tbin[2], g_nr_mc_dist;
static volatile u64 g_nr_mc_live[6], g_nr_mc_live_n, g_nr_mc_cont_stale;   /* N102: [containing surface's LIVE T# base = the miss, another live surface's live T# base = it (same surface object as registered tb?) , live [+0x40] = it, none, object unreadable, registered tb of the match != its live base]; scans; containing surface tb != its live T# base */   /* N101: [in an unregistered copy page, = an unregistered copy dst, neither, sets not built]; [inside some live T#-base range, not]; distinct bases sampled */
static volatile u64 g_nr_mc[8], g_nr_mc_fam[2][NR_NFAM], g_nr_mc_off_lvl, g_nr_mc_n, g_nr_mc_rel[6];   /* N100 range hits: offset from T# base = a level offset of the surface, from memory = a level offset, neither; same fmt / size as the surface, same fmt other size, other fmt */ static volatile u32 g_nr_mc_lk;
typedef struct { u64 base; u32 cls, fam, fmt, w, h, tile, nlev, img_type; u64 off; u64 smem, stb, ssize; u32 sfmt, sw, sh, snlev, lvl_mem, lvl_tb; } NrMcEx; static NrMcEx g_nr_mc_ex[12]; static u32 g_nr_mc_exn;
static void ngf_res_miss_sample(const UdrTexDesc *d) {
    if (!g_nr_mh || !g_nr_t) return;
    if ((__atomic_add_fetch(&g_nr_mc_n, 1, __ATOMIC_RELAXED) & 15) != 0) return;   /* 1 in 16 misses */
    int how = 0; u32 cls = 0, fam = 0; u64 off = 0; UdrTexDesc sd; u64 smem = 0, stb = 0, ssize = 0; int have = 0;
    nr_lock();
    NrImg *c = nr_by_mem(d->base, &how);
    if (c) { fam = c->fam < NR_NFAM ? c->fam : 0; cls = how <= 2 ? 1 : how == 3 ? 2 : 3; off = d->base - (how == 3 ? c->mem : c->tb); sd = c->d; smem = c->mem; stb = c->tb; ssize = c->size; have = 1; }
    else { u32 n = g_nr_ret_n < 8192 ? g_nr_ret_n : 8192;
        for (u32 k = 0; k < n && !cls; k++) { const NrRet *r = &g_nr_ret[k]; if (r->key == d->base) cls = r->why == 1 ? 4 : 6; }
        for (u32 k = 0; k < n && !cls; k++) { const NrRet *r = &g_nr_ret[k]; if (d->base > r->key && d->base < r->key + r->size) cls = r->why == 1 ? 5 : 7; } }
    {   /* N101 */
        u32 uc = !g_nr_ucp ? 3 : nr_set_has(g_nr_ucd, NR_UD_N, d->base) ? 1 : nr_set_has(g_nr_ucp, NR_UC_N, (d->base >> 16) + 1) ? 0 : 2;
        int tbin = 0; for (u32 k = 0; k < g_nr_nlv && !tbin; k++) { const NrLive *v = &g_nr_lv[k]; if (v->tb && d->base >= v->tb && d->base < v->tb + v->size) tbin = 1; }
        u64 one = 0; if (nr_set_put(g_nr_mbs, NR_MB_N, d->base, &one)) g_nr_mc_dist++;
        g_nr_mc_uc[uc]++; g_nr_mc_tbin[tbin ? 0 : 1]++; }
    if ((g_nr_mc_n & 255) == 0) {   /* N102 (1 in 16 of the samples): re-read the surface objects' LIVE T# (game memory, data only) */
        g_nr_mc_live_n++; u32 cls2 = 3; u64 m0; u64 z0; u32 t0[8]; UdrTexDesc dd;
        if (c && c->surf > 1 && nr_read_surface(c->surf, &m0, &z0, t0) && !udr_tsharp_decode(t0, &dd)) {
            if (dd.base != c->tb) g_nr_mc_cont_stale++;
            if (dd.base == d->base) cls2 = 0; }
        for (u32 k = 0; k < g_nr_nlv && cls2 == 3; k++) { const NrImg *q = &g_nr_t[g_nr_lv[k].slot]; u64 m, z; u32 t[8]; UdrTexDesc qd;
            if (q->surf <= 1 || q->fam == NR_F_UI) continue;
            if (!nr_read_surface(q->surf, &m, &z, t)) continue;
            if (m == d->base) cls2 = 2;
            else if (!udr_tsharp_decode(t, &qd) && qd.base == d->base) { cls2 = 1; if (q->tb != qd.base) g_nr_mc_live[5]++; } }
        g_nr_mc_live[cls2]++; }
    nr_unlock();
    __atomic_add_fetch(&g_nr_mc[cls], 1, __ATOMIC_RELAXED);
    if (cls == 2 || cls == 3) __atomic_add_fetch(&g_nr_mc_fam[cls - 2][fam], 1, __ATOMIC_RELAXED);
    if (cls == 2 || cls == 3) { if (d->base_level) __atomic_add_fetch(&g_nr_mc_off_lvl, 1, __ATOMIC_RELAXED); }
    u32 lvl_mem = 99, lvl_tb = 99;
    if (have && (cls == 2 || cls == 3)) {   /* N100: is the T# base the start of one of the surface's own mip levels? */
        UdrMipLevel L[16]; u32 nl = sd.nlev > 16 ? 16 : sd.nlev;
        udr_mip_chain(sd.tile_mode, sd.bpe, (int)sd.bc, sd.w, sd.h, sd.bc ? (sd.pitch + 3) / 4 : sd.pitch, sd.depth_or_layers, sd.is3d, (int)sd.pow2pad, nl, L);
        for (u32 i = 0; i < nl; i++) { if (stb && d->base == stb + L[i].offset) lvl_tb = i; if (smem && d->base == smem + L[i].offset) lvl_mem = i; }
        __atomic_add_fetch(&g_nr_mc_rel[lvl_tb != 99 ? 0 : lvl_mem != 99 ? 1 : 2], 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_nr_mc_rel[3 + (d->fmt == sd.fmt && d->w == sd.w && d->h == sd.h ? 0 : d->fmt == sd.fmt ? 1 : 2)], 1, __ATOMIC_RELAXED); }
    feas_lock(&g_nr_mc_lk);
    { u32 have = 0; for (u32 i = 0; i < g_nr_mc_exn; i++) if (g_nr_mc_ex[i].cls == cls) have++;
      if (g_nr_mc_exn < 12 && have < 3) { NrMcEx *x = &g_nr_mc_ex[g_nr_mc_exn++]; x->base = d->base; x->cls = cls; x->fam = fam; x->fmt = d->fmt; x->w = d->w; x->h = d->h; x->tile = d->tile_mode; x->nlev = d->nlev; x->img_type = d->img_type; x->off = off;
          x->smem = smem; x->stb = stb; x->ssize = ssize; x->sfmt = have ? sd.fmt : 0; x->sw = have ? sd.w : 0; x->sh = have ? sd.h : 0; x->snlev = have ? sd.nlev : 0; x->lvl_mem = lvl_mem; x->lvl_tb = lvl_tb; } }
    feas_unlock(&g_nr_mc_lk);
}
static void ngf_res_miss_report(void) {
    if (!g_nr_mc_n) return;
    static const char *const cn[8] = {"never seen", "exact key, no image", "inside a live surface (memory range)", "inside a live surface (T# range)", "old key of a moved surface", "inside an old range", "destroyed surface key", "inside a destroyed range"};
    static const char *const fn[NR_NFAM] = {"init", "pool", "asset", "default", "dyn", "ui"};
    say("      T# registry misses at submit (N99, 1 in 16 sampled of "); say_dec((i64)g_nr_mc_n); say("):");
    for (int i = 0; i < 8; i++) { say(" ["); say(cn[i]); say(" "); say_dec((i64)g_nr_mc[i]); say("]"); }
    for (int r = 0; r < 2; r++) { say(r ? "; T#-range hits by family:" : "; memory-range hits by family:"); for (int f = 0; f < NR_NFAM; f++) if (g_nr_mc_fam[r][f]) { say(" "); say(fn[f]); say(" "); say_dec((i64)g_nr_mc_fam[r][f]); } }
    say("; range hits with base level > 0 "); say_dec((i64)g_nr_mc_off_lvl);
    say("; range hits whose base = a mip level of the surface from its T# base "); say_dec((i64)g_nr_mc_rel[0]); say(", from its memory address "); say_dec((i64)g_nr_mc_rel[1]); say(", neither "); say_dec((i64)g_nr_mc_rel[2]);
    say("; same format + size as the surface "); say_dec((i64)g_nr_mc_rel[3]); say(", same format other size "); say_dec((i64)g_nr_mc_rel[4]); say(", other format "); say_dec((i64)g_nr_mc_rel[5]); say("\n");
    say("      N101 misses vs unregistered GPU copies (copies: distinct dsts "); say_dec((i64)g_nr_ucd_n); say(", 64 KB pages "); say_dec((i64)g_nr_ucp_n); say(", set full "); say_dec((i64)g_nr_uc_full);
    say("): base = an unregistered copy dst "); say_dec((i64)g_nr_mc_uc[1]); say(", inside an unregistered copy page "); say_dec((i64)g_nr_mc_uc[0]); say(", neither "); say_dec((i64)g_nr_mc_uc[2]); say(", sets not built "); say_dec((i64)g_nr_mc_uc[3]);
    say("; N102 live re-read ("); say_dec((i64)g_nr_mc_live_n); say(" scans): containing surface's live T# base = the miss "); say_dec((i64)g_nr_mc_live[0]); say(", another live surface's live T# base = it "); say_dec((i64)g_nr_mc_live[1]); say(" (its registered T# base differs "); say_dec((i64)g_nr_mc_live[5]); say("), a live [+0x40] = it "); say_dec((i64)g_nr_mc_live[2]); say(", none "); say_dec((i64)g_nr_mc_live[3]); say("; containing surface registered T# base != its live one "); say_dec((i64)g_nr_mc_cont_stale);
    say("; tbsync "); say_dec(g_nr_tbsync); say(": re-reads "); say_dec((i64)g_nr_tbq_n); say(" (live T# base = the SetBase address "); say_dec((i64)g_nr_tbq_rel[0]); say(", live [+0x40] = it "); say_dec((i64)g_nr_tbq_rel[1]); say(", neither "); say_dec((i64)g_nr_tbq_rel[2]); say(", unreadable "); say_dec((i64)g_nr_tbq_rel[3]); say("), queue overflow "); say_dec((i64)g_nr_tbq_over); say(", submit syncs "); say_dec((i64)g_nr_tbq_sync);
    say("; inside some live T#-base range "); say_dec((i64)g_nr_mc_tbin[0]); say(", not "); say_dec((i64)g_nr_mc_tbin[1]); say("; distinct bases sampled "); say_dec((i64)g_nr_mc_dist); say("\n");
    for (u32 i = 0; i < g_nr_mc_exn; i++) { const NrMcEx *x = &g_nr_mc_ex[i];
        say("        miss example "); say_dec(i); say(": base "); say_hex(x->base); say(" class "); say(cn[x->cls]); say(" fam "); say(fn[x->fam < NR_NFAM ? x->fam : 0]); say(" offset "); say_hex(x->off);
        say(" fmt "); say_dec(x->fmt); say(" "); say_dec(x->w); say("x"); say_dec(x->h); say(" tile "); say_dec(x->tile); say(" levels "); say_dec(x->nlev); say(" type "); say_dec(x->img_type);
        say(" | surface mem "); say_hex(x->smem); say(" T# base "); say_hex(x->stb); say(" size "); say_hex(x->ssize); say(" fmt "); say_dec(x->sfmt); say(" "); say_dec(x->sw); say("x"); say_dec(x->sh); say(" levels "); say_dec(x->snlev);
        say(" level match (T# base / memory) "); say_dec(x->lvl_tb); say(" / "); say_dec(x->lvl_mem); say("\n"); }
}
static void ngf_res_report(void) {
    { udr_u64 pm_[3] = {0, 0, 0}; udr_ps_outmask_counts(pm_);   /* w46_m9_27 */
      say("  w46 PS-OUTMASK (--udr-ps-outmask, dev, w46_m9_27, R37 / R34): "); say(g_udr_ps_outmask == 1 ? "ACTIVE" : g_udr_ps_outmask == 2 ? "ACTIVE (--udr-ps-outmask-full: only pipelines without an empty colour slot)" : g_udr_ps_outmask == 3 ? "ACTIVE (--udr-ps-outmask-gap: only pipelines with an empty colour slot)" : "off"); say(" - graphics pipelines built with a fragment shader "); say_dec((i64)pm_[0]);
      say(", of them with a colour attachment the shader has no output for (write mask set to 0) "); say_dec((i64)pm_[1]); say(", attachments masked "); say_dec((i64)pm_[2]); say("\n"); }
    if (!g_nr_on) return;
    nr_drain(1);
    if (g_w47_hi) w47_hi_release();   /* w47 HOSTIMPORT hi2 (--ngf-hostimport, dev, OFF) */
    u64 live[NR_NFAM], noup[NR_NFAM], noid[NR_NFAM], est;
    nr_count_live(live, noup, noid, &est);
    say("NGF resources (C2): own Vulkan device "); say(udr_device_name(g_nr_vk)); say(", flips "); say_dec((i64)g_nr_flips); say(", VRAM budget "); say_dec(g_nr_vram_mb); say(" MB\n");
    say("      hook calls:"); for (u32 k = 0; k < H_N; k++) { say(" | "); say(g_nr_h[k].name); say(g_nr_inst[k] ? " " : " (NOT installed) "); say_dec((i64)g_nr_calls[k]); }
    say("\n      images by family (created / destroyed / live surfaces / live with no image / live never uploaded; over-budget refusals):");
    u64 cr = 0, de = 0, lv = 0;
    for (u32 f = 0; f < NR_NFAM; f++) { say("\n        "); say(g_nr_fam_name[f]); say(": "); say_dec((i64)g_nr_created[f]); say(" / "); say_dec((i64)g_nr_destroyed[f]); say(" / "); say_dec((i64)live[f]); say(" / "); say_dec((i64)noid[f]); say(" / "); say_dec((i64)noup[f]); say("; over budget "); say_dec((i64)g_nr_over[f]);
        cr += g_nr_created[f]; de += g_nr_destroyed[f]; lv += live[f]; }
    say("\n        total: created "); say_dec((i64)cr); say(", destroyed "); say_dec((i64)de); say(", live surfaces "); say_dec((i64)lv); say(" (images live "); say_dec((i64)(cr - de)); say(")");
    say("\n      Scaleform HAL (0x42a1b0): calls "); say_dec((i64)g_nr_calls[H_SCALEFORM]); say(", plane images registered "); say_dec((i64)g_nr_sf_planes); say(", realize unchanged (skipped) "); say_dec((i64)g_nr_sf_same); say(", render-target mode objects "); say_dec((i64)g_nr_sf_rt);
    say(", failed (al = 0) "); say_dec((i64)g_nr_sf_fail); say(", delegated ([+0x48] bit 2) "); say_dec((i64)g_nr_sf_deleg); say(", object unreadable / bad plane table "); say_dec((i64)g_nr_sf_bad); say("; their texels are written later by the Scaleform renderer (no event: images start empty)");
    say("\n      residency: images grown "); say_dec((i64)g_nr_grow); say(", shrunk (levels dropped) "); say_dec((i64)g_nr_shrink); say(", recreated "); say_dec((i64)g_nr_recreate); say("; deferred creations made at the next flip (no texel event) "); say_dec((i64)g_nr_pc_created); say(", queue overflow "); say_dec((i64)g_nr_pc_over);
    say("\n      texel uploads (count, MB): lump reads "); say_dec((i64)g_nr_up_n[0]); say(", "); say_dec((i64)(g_nr_up_b[0] >> 20)); say("; default textures "); say_dec((i64)g_nr_up_n[1]); say(", "); say_dec((i64)(g_nr_up_b[1] >> 20));
    say("; streamed mips "); say_dec((i64)g_nr_up_n[2]); say(", "); say_dec((i64)(g_nr_up_b[2] >> 20)); say("; dynamic (SetBase) "); say_dec((i64)g_nr_up_n[3]); say(", "); say_dec((i64)(g_nr_up_b[3] >> 20));
    say("\n      GPU texel copies (0xa23020): "); say_dec((i64)g_nr_cp_n); say(" copies, "); say_dec((i64)(g_nr_cp_bytes >> 20)); say(" MB; destination not resolved "); say_dec((i64)g_nr_cp_unres); say(" [never registered "); say_dec((i64)g_nr_cp_unres_cls[0]); say(", old key (moved) exact "); say_dec((i64)g_nr_cp_unres_cls[1]); say(" / in range "); say_dec((i64)g_nr_cp_unres_cls[2]); say(", destroyed surface exact "); say_dec((i64)g_nr_cp_unres_cls[3]); say(" / in range "); say_dec((i64)g_nr_cp_unres_cls[4]); say("]; resolved by: memory address "); say_dec((i64)g_nr_cp_how[1]); say(", T# base "); say_dec((i64)g_nr_cp_how[2]);
    say(", range of memory address "); say_dec((i64)g_nr_cp_how[3]); say(", range of T# base "); say_dec((i64)g_nr_cp_how[4]); say("; resolved but no image (over budget / unsupported / Scaleform entry) "); say_dec((i64)g_nr_cp_noimg);
    say("; levels uploaded "); say_dec((i64)g_nr_cp_up); say(", already resident (moves) "); say_dec((i64)g_nr_cp_skip); say(", chunks of split levels "); say_dec((i64)g_nr_cp_part); say(", split levels dropped "); say_dec((i64)g_nr_cp_partdrop);
    if (g_nr_life) { say("\n      w46 RESLIFE (--ngf-res-life, dev, w46_m9_15): ACTIVE mask "); say_dec((i64)g_nr_life_m); say(" - re-base re-reads kept past the full queue "); say_dec((i64)g_nr_li_tbq); say("; texel copies resolved through a stale key "); say_dec((i64)g_nr_li_reres); say(" (left unresolved "); say_dec((i64)g_nr_li_unres); say("); re-registrations purged like a destroy "); say_dec((i64)g_nr_li_rereg); say(" (same memory + size + description "); say_dec((i64)g_nr_li_same); say("); moved assets whose old range was purged "); say_dec((i64)g_nr_li_move); say("; newest registration chosen among surfaces at one address: bindings "); say_dec((i64)g_nr_li_newer); say(", texel copies "); say_dec((i64)g_nr_li_newer_cp); say("; registrations "); say_dec((i64)g_nr_gen_ctr); say("; renderer table entries refused as another resource "); say_dec((i64)g_nr_li_stale); say(" (older than the identity log "); say_dec((i64)g_nr_li_plwrap); say("), identity sequence "); say_dec((i64)g_nr_pseq); say("; write-back pieces withheld (release queued, not applied yet) "); say_dec((i64)g_nr_li_wbpend); say(", release-queue overflows that cancelled every pending piece "); say_dec((i64)g_nr_li_wbovf); }
    if (g_nr_pull) { say("; w46 PULL (--ngf-res-pull, dev, w46_m9_19): ACTIVE - bindings that found a level missing "); say_dec((i64)g_nr_pl_req); say(" (queue full "); say_dec((i64)g_nr_pl_over); say("), surfaces refreshed "); say_dec((i64)g_nr_pl_surf);
        say(" (image grown "); say_dec((i64)g_nr_pl_grow); say("), level reads from the surface memory attempted "); say_dec((i64)g_nr_pl_lv); say(", sync ticks "); say_dec((i64)g_nr_pl_tick); if (g_w50_pullnow) { say(", w50 PULLNOW end-of-submit flushes "); say_dec((i64)g_w50_pullnow_n); } }
    if (g_nr_minlod) { say("; w46 MINLOD (--ngf-res-minlod, dev, w46_m9_18): ACTIVE - streamed-texture bindings "); say_dec((i64)g_nr_ml_asset); say(", view moved to the description's minimum level "); say_dec((i64)g_nr_ml_moved); say(" (by 1 / 2 / 3+ levels: "); say_dec((i64)g_nr_ml_hist[1]); say(" / "); say_dec((i64)g_nr_ml_hist[2]); say(" / "); say_dec((i64)g_nr_ml_hist[3]); say(")"); }
    if (g_nr_lvlfix) { say("; --ngf-res-lvlfix (w46_m9_12): bindings moved to the first uploaded level "); say_dec((i64)g_nr_lf_clamp); say(", bindings with no uploaded level in range (unchanged) "); say_dec((i64)g_nr_lf_none);
        say(", first uploads of a level (binding generation bumped) "); say_dec((i64)g_nr_lf_bump); say(", texel-copy levels finer than the image (dropped) "); say_dec((i64)g_nr_lf_finer); }
    say("\n    w10 GROWUP (--ngf-res-growup, audit w10, dev): "); say(g_nr_growup ? "ACTIVE" : "off"); say(" - texel-copy levels finer than the image (dropped when off) "); say_dec((i64)g_nr_gu_n[0]);
    say(", images grown on delivery "); say_dec((i64)g_nr_gu_n[1]); say(", growth refused "); say_dec((i64)g_nr_gu_n[2]); say(", shrinks kept at the finest uploaded level "); say_dec((i64)g_nr_gu_n[3]);
    if (g_nr_own) { say("\n    w46 OWN (--ngf-res-own, dev, w46_m9_38, R43): ACTIVE - bindings with no registry key "); say_dec((i64)g_nr_own_n[0]); say(", served after the pending re-base / resize queue "); say_dec((i64)g_nr_own_n[1]);
        say(", by the surface whose LIVE T# base is the address "); say_dec((i64)g_nr_own_n[2]); say(", by the surface whose LIVE memory address is it "); say_dec((i64)g_nr_own_n[3]); say(", no live owner "); say_dec((i64)g_nr_own_n[4]);
        say(", repeated in the same flip (not looked up again) "); say_dec((i64)g_nr_own_n[5]); say(", scans with the repeat list full (still scanned) "); say_dec((i64)g_nr_own_n[6]); say(", owner refreshed but still no key "); say_dec((i64)g_nr_own_n[7]); say(" (served 0 = NOT exercised)");
        say("\n      moves (bit 2, w46_m9_39; mask "); say_dec((i64)g_nr_own); say("): texel copies whose source is surface memory "); say_dec((i64)g_nr_own_mv[0]); say(", resident levels kept instead of uploaded from that source "); say_dec((i64)g_nr_own_mv[1]);
        say(", levels without texels still uploaded from such a source "); say_dec((i64)g_nr_own_mv[2]); say(", staging-source copies into resident levels (checked as before) "); say_dec((i64)g_nr_own_mv[3]); say(" (kept 0 = NOT exercised)\n    "); }
    if (g_nr_tbup) { say("\n    w46 TBUP (--ngf-res-tbup, dev, w46_m9_37, R42): ACTIVE - re-based streamed surfaces read again at the new base "); say_dec((i64)g_nr_tbup_n[0]); say(", of them with changed bytes (levels uploaded) "); say_dec((i64)g_nr_tbup_n[1]); say(" (0 = NOT exercised)\n    "); }
    if (g_nr_rck) { say("\n    w46 RECHECK (--ngf-res-recheck N, dev, w46_m9_36, R41): ACTIVE - MB per flip "); say_dec((i64)g_nr_rck); say(", flips "); say_dec((i64)g_nr_rc_n[0]); say(", image checks "); say_dec((i64)g_nr_rc_n[1]);
        say(", level checks "); say_dec((i64)g_nr_rc_n[2]); say(", levels uploaded again (bytes differ from the last upload) "); say_dec((i64)g_nr_rc_n[3]); say(" (0 = NOT exercised) in image checks "); say_dec((i64)g_nr_rc_n[4]);
        say(", no last-upload record "); say_dec((i64)g_nr_rc_n[5]); say(", unreadable "); say_dec((i64)g_nr_rc_n[6]); say(", MB hashed "); say_dec((i64)(g_nr_rc_n[7] >> 20)); say("\n    "); }
    vmap_sig_report(); if (N339_ALL()) { say("\n    n494 TEXTURES outside the old watch classes: levels watched "); say_dec((i64)g_n339_un[0]); say(", changed after their upload "); say_dec((i64)g_n339_un[1]); say(" times ("); say_dec((i64)(g_n339_un[2] >> 20)); say(" MB), uploaded again "); say_dec((i64)g_n339_un[3]); say("; list peak "); say_dec((i64)g_n339_top); }
    say("\n    n339 LATE TEXELS: levels watched "); say_dec((i64)g_n339_c[0]); say(" (uploads from own memory with no reason to watch "); say_dec((i64)g_n339_c[1]); say(", list full: oldest replaced "); say_dec((i64)g_n339_c[2]); say("), levels read again after their texels changed "); say_dec((i64)g_n339_c[3]);
    say(", watches ended after 900 quiet flips: with a re-read "); say_dec((i64)g_n339_c[4]); say(" / without "); say_dec((i64)g_n339_c[5]); say(", image gone "); say_dec((i64)g_n339_c[6]); say("\n    ");
    if (g_nr_lh) { say("; --ngf-res-cpcheck:resident levels re-uploaded (bytes differ from the last upload) "); say_dec((i64)g_nr_cp_reup); say(", same bytes (moves) "); say_dec((i64)g_nr_cp_samec); say(", partial chunks into resident levels (not checked) "); say_dec((i64)g_nr_cp_respart); say(", hash table overwrites "); say_dec((i64)g_nr_lh_ovw); }
    say("\n      SetBase (0x9cea50): calls "); say_dec((i64)g_nr_sb_calls); say(", base changed "); say_dec((i64)g_nr_sb_changes); say(" (on streamed assets, image kept: "); say_dec((i64)g_nr_sb_asset); say("; on pool surfaces: "); say_dec((i64)g_nr_sb_pool);
    say("\n      SetBase diagnostics: surfaces whose base changed "); say_dec((i64)g_nr_sb_surfs); say("; changes by usage ([+8] bits 3-6: 0 / 1 / 2 / other) "); say_dec((i64)g_nr_sb_use[0]); say(" / "); say_dec((i64)g_nr_sb_use[1]); say(" / "); say_dec((i64)g_nr_sb_use[2]); say(" / "); say_dec((i64)g_nr_sb_use[3]);
    say("; on surfaces without StreamedData "); say_dec((i64)g_nr_sb_sd[0]); say(", with StreamedData (image kept in place) "); say_dec((i64)g_nr_sb_sd[1]); say("; of the first, assets (ReadFromStream seen) "); say_dec((i64)g_nr_sb_asset_nosd); say("; while a mip resize of that surface was pending "); say_dec((i64)g_nr_sb_resz);
    for (u32 k = 0; k < g_nr_sbx_n; k++) { const NrSbx *x = &g_nr_sbx[k]; nr_lock(); NrImg *c = nr_find(x->surf); u32 n = c ? c->sb_n : 0; nr_unlock(); say("\n        example "); say_dec(k + 1); say(": surface "); say_hex(x->surf); say(" flags "); say_hex(x->flags); say(" StreamedData "); say_dec(x->sd); say(" "); say_dec(x->w); say("x"); say_dec(x->h); say(" levels "); say_dec(x->nlev); say(" family "); say(g_nr_fam_name[x->fam < NR_NFAM ? x->fam : 0]); say(" base changes by the end "); say_dec(n); }
    say("; unknown surface "); say_dec((i64)g_nr_sb_unknown); say("); per-(surface, base) cache: hit "); say_dec((i64)g_nr_sb_hit); say(", new image "); say_dec((i64)g_nr_sb_new); say(", way evicted (LRU) "); say_dec((i64)g_nr_sb_evict);
    say("; dynamic content checks "); say_dec((i64)g_nr_dyn_checks); say(" (unchanged "); say_dec((i64)g_nr_dyn_same); say("), queue overflow "); say_dec((i64)g_nr_dyn_over);
    say("\n      unsupported / failures: formats not mapped "); say_dec((i64)g_nr_uns_tot); for (int k = 0; k < NR_UNS; k++) if (g_nr_uns[k].n) { say(" [dfmt "); say_dec(g_nr_uns[k].dfmt); say(" nfmt "); say_dec(g_nr_uns[k].nfmt); say(": "); say_dec((i64)g_nr_uns[k].n); say("]"); }
    if (g_nr_uns_other) { say(" other "); say_dec((i64)g_nr_uns_other); }
    say("; T# without address / format "); say_dec((i64)g_nr_tsharp_none); say("; MSAA (created as 1 sample) "); say_dec((i64)g_nr_msaa); say("; de-tile failures (source not readable / short) "); say_dec((i64)g_nr_unreadable);
    say("; upload to unknown surface "); say_dec((i64)g_nr_up_unknown_surf); say("; Init without memory "); say_dec((i64)g_nr_init_nomem);
    say("\n      consistency: 0x9cc0c0 on an already registered surface "); say_dec((i64)g_nr_pi_known); say(", new pool-discriminator surfaces "); say_dec((i64)g_nr_pi_pool); say(", new other surfaces "); say_dec((i64)g_nr_pi_other);
    say("; same object registered again (destroy not seen) "); say_dec((i64)g_nr_reregister); say("; dtor of unknown surface "); say_dec((i64)g_nr_dtor_unknown); say("; images recreated (layout grew) "); say_dec((i64)g_nr_recreate);
    say("; registry full "); say_dec((i64)g_nr_table_full); say("; id space exhausted "); say_dec((i64)g_nr_idspace); say("; exit records full "); say_dec((i64)g_nr_rec_full); say("; tail calls skipped "); say_dec((i64)g_nr_tail); say("; resize queue overflow "); say_dec((i64)g_nr_resz_over);
    say("\n      backend: ");
    if (g_nr_snap_ok) { say("records "); say_dec((i64)g_nr_stat.records); say(", live images "); say_dec((i64)g_nr_stat.live_images); say(" ("); say_dec((i64)(g_nr_stat.live_image_bytes >> 20)); say(" MB), device blocks "); say_dec((i64)(g_nr_stat.pool_bytes >> 20));
        say(" MB, staging "); say_dec((i64)(g_nr_stat.stage_bytes >> 20)); say(" MB, uploaded "); say_dec((i64)(g_nr_stat.uploads_bytes >> 20)); say(" MB, destroyed "); say_dec((i64)g_nr_stat.destroyed); say(", errors "); say_dec((i64)g_nr_stat.errors);
        if (g_nr_stat.gpu_ts) { say(", GPU time "); say_dec((i64)(g_nr_stat.gpu_ns / 1000000)); say(" ms in "); say_dec((i64)g_nr_stat.gpu_cbs); say(" command buffers (longest "); say_dec((i64)(g_nr_stat.gpu_ns_max / 1000)); say(" us; timestamps)"); } else say(", GPU time: no timestamps on this queue"); 
        say("\n      n295 MEMFALL: "); say(g_nr_stat.mf_on ? "on" : "OFF"); say(", resources placed in system memory after device-local memory refused them "); say_dec((i64)g_nr_stat.mf_n); say(" ("); say_dec((i64)(g_nr_stat.mf_bytes >> 20)); say(" MB; images "); say_dec((i64)g_nr_stat.mf_img);
        say("), refused by every memory type "); say_dec((i64)g_nr_stat.mf_fail); say(", system-memory-preferred buffers "); say_dec((i64)g_nr_stat.mf_sysp_n); say(" ("); say_dec((i64)(g_nr_stat.mf_sysp_bytes >> 20)); say(" MB)"); }
    else say("(statistics not available)");
    if (g_nr_snap_ok && g_nr_pwin_on) { say("\n      P3 present window (--ngf-present-win, dev): asked "); say_dec((i64)g_nr_stat.pr_calls); say(", shown "); say_dec((i64)g_nr_stat.pr_shown); say(" (without a CPU wait "); say_dec((i64)g_nr_stat.pr_async);   /* w46 P3 */
        say("), skipped minimised "); say_dec((i64)g_nr_stat.pr_skip_min); say(", acquire timeouts "); say_dec((i64)g_nr_stat.pr_skip_acq); say(", OUT_OF_DATE "); say_dec((i64)g_nr_stat.pr_ood); say(", SUBOPTIMAL "); say_dec((i64)g_nr_stat.pr_subopt);
        say(", failed "); say_dec((i64)g_nr_stat.pr_fail); say(", mode "); say(g_nr_stat.pr_mode == 1 ? "MAILBOX" : g_nr_stat.pr_mode == 2 ? "IMMEDIATE" : g_nr_stat.pr_mode == 3 ? "FIFO_RELAXED" : "FIFO"); say(g_nr_stat.pr_mode_fallback ? " (requested mode not offered)" : "");
        say(", swapchains "); say_dec((i64)g_nr_stat.pr_recreate); say(", present CPU "); say_dec((i64)(g_nr_stat.pr_cpu_ns / 1000000)); say(" ms (backend thread)"); }
    if (g_nr_snap_ok && g_nr_stat.async_on) { say("\n      P2 S1 async (--ngf-async): flushes without a wait "); say_dec((i64)g_nr_stat.async_submits); say(", waited for a busy slot "); say_dec((i64)g_nr_stat.async_slot_waits);
        say(" ("); say_dec((i64)(g_nr_stat.async_slot_wait_ns / 1000000)); say(" ms), synchronous waits (readback / present / finish) "); say_dec((i64)g_nr_stat.async_sync_waits);
        say(", timeline value "); say_dec((i64)g_nr_stat.timeline_value); say(", completed "); say_dec((i64)g_nr_stat.timeline_done);
        if (g_ngf_async_lag_ms) { say("; w46_4 targeted lag "); say_dec((i64)g_ngf_async_lag_ms); say(" ms: lagged submissions "); say_dec((i64)g_nr_stat.lag_submits);
            say(", released "); say_dec((i64)g_nr_stat.lag_signals); say(", not lagged (queue full) "); say_dec((i64)g_nr_stat.lag_full); say(", of them marker submissions "); say_dec((i64)g_nr_stat.lag_mkcb); } }
    if (g_nr_snap_ok && (g_nr_stat.vma_on || g_nr_stat.alloc_stalls)) {   /* w46 M4: allocation stalls (both allocators) + VMA counters */
        say("\n      udr allocation: synchronous reclaim waits (submit_wait) "); say_dec((i64)g_nr_stat.alloc_stalls);
        if (g_nr_stat.vma_on) { say("; VMA (--udr-vma, dev): allocs "); say_dec((i64)g_nr_stat.vma_allocs); say(", frees "); say_dec((i64)g_nr_stat.vma_frees); say(", failures "); say_dec((i64)g_nr_stat.vma_fails);
            say(", dedicated "); say_dec((i64)g_nr_stat.vma_dedicated); say(", blocks "); say_dec((i64)g_nr_stat.vma_blocks); say(" ("); say_dec((i64)(g_nr_stat.vma_block_bytes >> 20)); say(" MB, peak ");
            say_dec((i64)(g_nr_stat.vma_peak_block_bytes >> 20)); say(" MB), live "); say_dec((i64)(g_nr_stat.vma_live_bytes >> 20)); say(" MB, CPU alloc / free "); say_dec((i64)(g_nr_stat.vma_alloc_ns / 1000)); say(" / ");
            say_dec((i64)(g_nr_stat.vma_free_ns / 1000)); say(" us, oom flushes "); say_dec((i64)g_nr_stat.vma_oom_flushes); say(", device-local budget "); say_dec((i64)(g_nr_stat.vma_budget >> 20)); say(" MB / usage ");
            say_dec((i64)(g_nr_stat.vma_usage >> 20)); say(g_nr_stat.vma_budget_ext ? " MB (VK_EXT_memory_budget)" : " MB (VMA estimate)");
            say("; vkAllocateMemory "); say_dec((i64)g_nr_stat.vma_dm_allocs); say(", vkFreeMemory "); say_dec((i64)g_nr_stat.vma_dm_frees);   /* w46 M5 */
            if (g_nr_stat.vma_trim_on) { say("; trim (--udr-vma-trim): blocks released "); say_dec((i64)g_nr_stat.vma_trims); say(" ("); say_dec((i64)(g_nr_stat.vma_trim_bytes >> 20)); say(" MB, under pressure "); say_dec((i64)g_nr_stat.vma_trims_pressure); say("), misses "); say_dec((i64)g_nr_stat.vma_trim_miss); }
            say("; VK_OBJECT releases queued "); say_dec((i64)g_nr_stat.rt_enq); say(", released "); say_dec((i64)g_nr_stat.rt_rel); say(", pending "); say_dec((i64)g_nr_stat.rt_pending); say(", high water ");
            say_dec((i64)g_nr_stat.rt_hw); say(", out of order "); say_dec((i64)g_nr_stat.rt_ooo); say(", waits "); say_dec((i64)g_nr_stat.rt_waits); say(" (timeouts "); say_dec((i64)g_nr_stat.rt_timeouts); say("), hard failures "); say_dec((i64)g_nr_stat.rt_hard_fail); } }
    if (g_udr_vma_trim && !g_udr_vma) say("\n      --udr-vma-trim ignored: needs --udr-vma");   /* w46 M5 */
    if (g_udr_sim_vram_mb) { if (g_nr_snap_ok && g_nr_stat.sim_on) { say("\n      low-VRAM simulation (--udr-sim-vram-mb, dev): heap "); say_dec((i64)g_nr_stat.sim_heap); say(" limited to "); say_dec((i64)(g_nr_stat.sim_limit >> 20));   /* w46 M6 item 2 */
            say(" MB; udr direct allocations on it now "); say_dec((i64)(g_nr_stat.sim_used >> 20)); say(" MB (peak "); say_dec((i64)(g_nr_stat.sim_peak >> 20)); say(" MB, "); say_dec((i64)g_nr_stat.sim_tracked); say(" live), refused ");
            say_dec((i64)g_nr_stat.sim_refused); say(" ("); say_dec((i64)(g_nr_stat.sim_refused_bytes >> 20)); say(" MB)"); if (g_nr_stat.vma_on) say("; VMA blocks under the same limit (pHeapSizeLimit)"); }
        else say("\n      --udr-sim-vram-mb requested but NOT active (no statistics or no device-local heap)"); }
    if (g_udr_vma && !(g_nr_snap_ok && g_nr_stat.vma_on)) say("\n      --udr-vma requested but NOT active (see ngf_res_log.txt: build without VMA or allocator creation failed)");
    if (g_ngf_async && !(g_nr_snap_ok && g_nr_stat.async_on)) say("\n      P2 S1 async requested but NOT active (see ngf_res_log.txt: no timelineSemaphore or no statistics)");
    if (g_ngf_ir_pass) { say("\n      w60_264 pass-atomic IR (--ngf-ir-passatomic): passes published "); say_dec((i64)g_nr_st_np); say(", bytes "); say_dec((i64)g_nr_st_b);
        say(", largest pass "); say_dec((i64)g_nr_st_max); say(" B, owner waits "); say_dec((i64)g_nr_st_w); say(", fallbacks (owner busy > 200 ms, emitted directly) "); say_dec((i64)g_nr_st_fb);
        say(", the owner's own upload / copy records inside its pass "); say_dec((i64)g_nr_st_own); say("\n     "); }
    say("; error records "); say_dec((i64)g_nr_back_errs);
    { const char *rw[32]; u64 rn[32], rd = 0, rc = 0; unsigned rk = udr_reject_counts(rw, rn, 32, &rd, &rc);   /* w46_m9_19 (R23, always on) */
      say("; w46 REJECTS (backend, by reason): draws not executed "); say_dec((i64)rd); say(", dispatches not executed "); say_dec((i64)rc); for (unsigned i = 0; i < rk; i++) { say(" | "); say_dec((i64)rn[i]); say(" x "); say(rw[i]); } } say("; IR records over the soft limit (no wait under the registry lock) "); say_dec((i64)g_nr_ir_over); say("; backpressure waits (1 ms, outside the lock) "); say_dec((i64)g_nr_room_waits); if (g_w50_irlim) { say(" (w50 IRROOM limit "); say_dec((i64)(g_w50_irlim >> 20)); say(" MB: room found after yields "); say_dec((i64)g_w50_iry[0]); say(", yields "); say_dec((i64)g_w50_iry[1]); say(")"); } say("; IR allocation failures "); say_dec((i64)g_nr_irfail); say("; executions "); say_dec((i64)g_nr_flushes);
    say("\n      VRAM: estimate of live images "); say_dec((i64)(est >> 20)); say(" MB (peak "); say_dec((i64)(g_nr_vram_peak >> 20)); say(" MB)");
    say("\n      time: NGF resource work on game threads (CPU) "); say_dec((i64)nr_ms(g_nr_t_cpu)); say(" ms total, "); say_dec(g_nr_flips ? (i64)(nr_ms(g_nr_t_cpu) * 1000 / g_nr_flips) : 0); say(" us / flip, worst frame "); say_dec((i64)nr_ms(g_nr_t_frame_max));
    say(" ms; backend thread (execute + GPU wait) "); say_dec((i64)nr_ms(g_nr_t_back)); say(" ms\n");
}
#else   /* release builds (-DUD_NO_NATIVE): the native resource module is left out entirely */
static void ngf_res_install(Module *m, u8 *limit) { (void)m; (void)limit; g_ngf_res = 0; g_ngf_res_cmp = 0; }
static void ngf_res_flip(void) {}
static void ngf_res_submit_sync(void) {}
static void ngf_res_report(void) {}
static void ngf_res_miss_sample(const UdrTexDesc *d) { (void)d; }
static void ngf_res_miss_report(void) {}
#endif
