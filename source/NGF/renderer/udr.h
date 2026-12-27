/* udr.h - UD renderer: our Vulkan backend that executes the IR in udr_ir.h.
 * Independent of E6 (no PM4, no GPU addresses, no shader translation at run time). Ours. */
#ifndef UDR_H
#define UDR_H
#include "udr_ir.h"

/* What the backend needs from the program around it (the game executable, or a test runner). No C library is used. */
typedef struct {
    void *(*alloc)(udr_u64 bytes);             /* zeroed memory */
    void (*free)(void *p);
    void (*log)(const char *text);
    void *(*vk_get_instance_proc_addr)(void);  /* returns the loader's vkGetInstanceProcAddr, or 0 */
    /* UDR_OP_READBACK: pixels of one mip / layer, rows tightly packed (row bytes = width * texel bytes for
       uncompressed formats) */
    void (*readback)(void *user, udr_u32 tag, udr_u32 width, udr_u32 height, udr_u32 format, const void *pixels, udr_u64 bytes);
    void *user;
    /* optional, Windows: a window to present into (udr_present). Both 0: no presentation (tests, tools) */
    void *present_hinstance, *present_hwnd;
    udr_u64 (*ticks)(void);   /* w46_2: optional nanosecond clock (async back-pressure wait time); 0 = not measured */
} UdrHost;

typedef struct UdrCtx UdrCtx;

enum {
    UDR_CFG_HAZARD_REPORT = 1,    /* report reads of data written since the last barrier (default on) */
    UDR_CFG_HAZARD_BARRIER = 2,   /* also insert a barrier there (safety net; off in validation runs) */
    UDR_CFG_NO_ANISO = 4,         /* diagnostic: samplers without anisotropic filtering (the behaviour before STATUS 28a) */
    UDR_CFG_VALIDATE = 8,
    UDR_CFG_VALIDATE_SYNC = 32,   /* w60_199 (P1c, --ngf-validate-sync, dev): VALIDATE + the layer's synchronization validation */
    UDR_CFG_VK_PROFILE = 128,     /* w60_228v (NGF --ngf-vk-profile, dev, default off): SIMULATED capability testing - this instance only loads the Khronos
                                     Vulkan Profiles layer (below validation) with vk_profile_name from vk_profile_dir; reported limits / features are the
                                     profile's. Never real AMD / Intel validation. Instance creation fails (no silent fallback) when the layer is missing. */
    UDR_CFG_DEVICE_SELECT = 64,   /* w41_p0 (P0, NGF --ngf-dev-select, dev, default off): scored GPU choice + gpu setting + hardware report (udr_device.c) instead of the first suitable device; OFFSCREEN use only until P3 (presentation support is not ranked) */
    UDR_CFG_ASYNC = 256,          /* w46_2 (P2 S1, NGF --ngf-async, dev, default off): asynchronous submission on a timeline semaphore; UDR_NSLOT command buffers
                                     in flight, a FLUSH waits only for a busy slot (back-pressure, counted). Core Vulkan 1.2 timelineSemaphore (mandatory in 1.3,
                                     still checked and enabled explicitly). Off: one fence-waited command buffer per submit, as before. */
    UDR_CFG_P3_PRESENT = 512,     /* w46 P3 M5 (NGF --ngf-present-win, dev, default off): the P3 present path. With a window: a GPU whose queue can present is
                                     preferred (device pick); present mode from UdrConfig.present_mode with fallback to FIFO (always supported); an
                                     acquire that times out (UdrConfig.acquire_ms) skips the frame and is counted; OUT_OF_DATE / SUBOPTIMAL / minimised
                                     are counted and recovered; with UDR_CFG_ASYNC the present is asynchronous (acquire semaphore -> blit -> present
                                     semaphore on the timeline submission, no CPU wait; a frame with a readback tag is synchronous). Off: as before. */
    UDR_CFG_VMA = 1024,           /* w46_p2p3 M4 (P1CR_PLAN S5, --udr-vma, dev FEASIBILITY, default off): device memory, staging and the host ring through AMD's
                                     Vulkan Memory Allocator (renderer\vma, one freestanding C++ unit; only in builds made with -DUDR_WITH_VMA, else logged
                                     and ignored); VK_EXT_memory_budget enabled when the device has it (detected, never required); destroyed objects are
                                     released through the VK_OBJECT kind of NGF_RETIRE_DESIGN.md (udr_retire_standin.h) instead of a submit_wait. */
    UDR_CFG_CLEAR_NEW = 4096,     /* w46_m9_18 (--udr-clear-new, dev, default off): a new uncompressed image is cleared to zero when it is created (it showed recycled device memory until something wrote it) */
    UDR_CFG_VMA_TRIM = 2048,      /* w46_p2p3 M5 (--udr-vma-trim, dev, default off; needs UDR_CFG_VMA): after each VK_OBJECT poll, release a memory type's EMPTY
                                     VMA block once it has been empty for vma_trim_frames submissions (0: 30), or at once when its heap's usage >= 90 % of the
                                     budget (VMA keeps one empty block per type as hysteresis; udr_vma_trim drives VMA's own release rule, counted). */
    UDR_CFG_HOSTIMPORT = 8192,    /* w47 HOSTIMPORT (NGF --ngf-hostimport, dev EXPERIMENT, default off): VK_EXT_external_memory_host enabled when the device has it
                                     (detected at run time, never required); udr_host_import makes buffers over game memory, read in place by the GPU */
    UDR_CFG_SCOPED_BARRIER = 16384, /* w47 SB (NGF --ngf-barrier-scoped, dev EXPERIMENT, default off): the full barrier before a pass that reuses an attachment and the
                                     two around every upload become scoped barriers; dependencies they leave unordered get the full barrier later (udr_sb_stats) */
    UDR_CFG_ROBUST = 32768,       /* n202 ROBUST (NGF --ngf-robust, dev, default off): GCN out-of-range semantics - robustBufferAccess + VK_EXT_robustness2 (robustBufferAccess2 / robustImageAccess2): out-of-range buffer / image reads return 0, writes are dropped, as on the PS4 GPU (otherwise undefined in Vulkan) */
    UDR_CFG_CUBE_AS_ARRAY = 16,   /* w60_142 (NGF --ngf-cube-array, dev, default off): sampled views of cube images are 6-layer 2D arrays, as gcn2spv declares them (tsharp_dim) */         /* N77 DEVELOPMENT ONLY: this instance requests VK_LAYER_KHRONOS_validation + a debug messenger that logs through UdrHost.log (never in benchmarks) */
};
typedef struct { udr_u32 flags; udr_u32 prefer_device; /* 0: first suitable */ udr_u32 log_image_mb; /* log images of at least this many MB (0: 64) */ const char *gpu_sel; /* w41_p0, UDR_CFG_DEVICE_SELECT: the gpu setting (index or part of a name; 0 / "" / "auto": automatic) */
                 const char *vk_profile_dir, *vk_profile_name; /* w60_228v, UDR_CFG_VK_PROFILE */
                 udr_u32 lag_mb; /* w46_3 (dev test knob, UDR_CFG_ASYNC only): each asynchronous submit first fills a lag_mb MB device buffer 4 times (artificial GPU lag); 0 = off */
                 udr_u32 lag_ms; /* w46_4 (dev test knob, UDR_CFG_ASYNC only): an asynchronous submission that carries a marker starts on the GPU lag_ms after its submit (host-signalled timeline wait, no memory); 0 = off */
                 udr_u32 present_mode; /* w46 P3 (UDR_CFG_P3_PRESENT): UDR_PM_* wanted; unsupported -> FIFO (logged, counted) */
                 udr_u32 acquire_ms; /* w46 P3 (UDR_CFG_P3_PRESENT): swapchain acquire timeout; 0 = 1000 ms; a timeout skips the frame (counted) */
                 udr_u32 acq_test_every; /* w46 P3 (dev test knob, host test only): every Nth present takes the acquire-timeout path without acquiring; 0 = off */
                 udr_u32 vma_trim_frames; /* w46 M5 (UDR_CFG_VMA_TRIM): submissions a block must stay empty before it is released; 0 = 30 */
                 udr_u32 sim_vram_mb; /* w46 M6 item 2 (--udr-sim-vram-mb, dev, default 0 = off; COMPATIBILITY.md 8 / 6 GB goal): udr behaves as if its
                                         device-local heap (the LARGEST device-local heap, = udr_early_vram's figure) held at most sim_vram_mb MB:
                                         udr's own allocations on that heap are refused past it (VK_ERROR_OUT_OF_DEVICE_MEMORY, counted), VMA gets it as
                                         pHeapSizeLimit (VMA then also caps its budget), udr_vram_usage / udr_mem_heaps report size and budget capped to it.
                                         Native, no E6 state (E6's --sim-vram-gb is separate and stays E6-only). Other processes' usage is not modelled
                                         beyond the real VK_EXT_memory_budget value (budget = min(real budget, limit)). */
                 const struct UdrRetireOps *retire; /* w46 M7 item 5 (UDR_CFG_VMA): the shared GPU-completion release module (runtime ngf_retire.c,
                                         kind VK_OBJECT) that keys VMA frees; 0 = none: destroyed resources go to udr's own dead list (freed
                                         after the submission completes) - never an early free */
                 udr_u32 upbatch; /* w47 S7 (--ngf-up-batch, dev, default 0 = off): consecutive BUFFER_WRITE uploads share one barrier pair */
                 udr_u32 copyeng; /* n269 COPYENG (--ngf-copyeng 1|2, dev, 0 = off): the FRESHUP pre-command buffer runs on a dedicated transfer queue (1: after the previous graphics submission, 2: concurrent) */
                 udr_u32 freshup; /* w50 FRESHUP (--ngf-up-fresh, dev, default 0 = off): BUFFER_WRITEs marked UDR_BW_FRESH go into a pre-command buffer submitted first in the same batch (one barrier pair per submission) */ } UdrConfig;
/* w46 M7 item 5: replaces the local stand-in udr_retire_standin.h (deleted). The runtime fills it from ngf_retire.c (P1, w60_256):
   retire = nr_retire(NR_VK_OBJECT, a, b, nr_serial_next()) - clock = NGF completion serial (udr_marker_done); poll = that kind only,
   on udr's backend thread (other pollers are refused by the kind's lock callback: udr's tables are single-threaded); the free
   callback is udr_retire_free. All functions are called on udr's backend thread. */
typedef struct UdrRetireOps {
    int (*retire)(udr_u64 a, udr_u64 b);      /* 1 = queued (released by udr_retire_free once its serial is done), 0 = refused (udr keeps it: dead list) */
    udr_u32 (*poll)(void);                    /* releases the due VK_OBJECT items now (calls udr_retire_free); returns the count */
    void (*stats)(udr_u64 *enq, udr_u64 *rel, udr_u64 *hw, udr_u64 *waits, udr_u64 *timeouts, udr_u64 *ooo, udr_u64 *hard);
    void (*unbind)(void);                     /* udr_destroy (device idle): later releases of this kind are counted, not called */
} UdrRetireOps;
void udr_retire_free(udr_u64 a, udr_u64 b);   /* w46 M7 item 5: the VK_OBJECT free callback (a = udr payload index, b = context); udr's backend thread */

enum { UDR_PM_FIFO = 0, UDR_PM_MAILBOX = 1, UDR_PM_IMMEDIATE = 2, UDR_PM_FIFO_RELAXED = 3 };   /* w46 P3 */
typedef struct {
    udr_u64 records, draws, dispatches, passes, pipelines, descriptor_sets, barriers_ir, barriers_auto, uploads_bytes;
    udr_u64 hazards, submits, errors;
    udr_u64 destroyed, pool_reused, dedicated;   /* DESTROY records; allocations placed in freed pool ranges; resources with their own allocation */
    udr_u64 pool_bytes, pool_used, stage_bytes;   /* device memory blocks allocated, bytes in use in them now, staging buffer size */
    udr_u64 live_images, live_image_bytes, live_buffers, live_buffer_bytes;   /* resources alive now and their memory */
    udr_u64 lag_submits, lag_signals, lag_full, lag_mkcb;   /* w46_4 (lag_ms): submissions made to wait, waits released by the host thread, submissions not lagged (queue full) */
    udr_u64 async_on, async_submits, async_slot_waits, async_slot_wait_ns, async_sync_waits, timeline_value, timeline_done;   /* w46_2: UDR_CFG_ASYNC active, flushes without a wait, flushes that waited for a busy slot (+ ns), synchronous waits (readback / present / finish), last value signalled / completed */
    udr_u64 gpu_ns, gpu_cbs, gpu_ns_max, gpu_ts;   /* GPU execution time of the submitted command buffers (timestamps), their count, the longest; gpu_ts = 1 when the device has timestamps */
    udr_u64 pr_calls, pr_shown, pr_async, pr_skip_min, pr_skip_acq, pr_ood, pr_subopt, pr_fail, pr_mode, pr_mode_fallback, pr_recreate, pr_cpu_ns;   /* w46 P3 (UDR_CFG_P3_PRESENT): presents asked / shown / shown without a CPU wait;
                                     skipped minimised / acquire timeout; OUT_OF_DATE; SUBOPTIMAL; failed; present mode in use (UDR_PM_*); requested mode unsupported; swapchains made; CPU ns inside udr_present_region */
    udr_u64 pr_acq_ns;   /* w46_m9: ns the P3 present spent getting a swapchain image (semaphore reuse / submit wait + vkAcquireNextImageKHR + its fence), incl. acquire timeouts */
    udr_u64 alloc_stalls;   /* w46 M4: synchronous submit_waits taken by device-memory allocation to reclaim destroyed memory (old allocator; VMA path: oom flushes) */
    udr_u64 vma_on, vma_allocs, vma_frees, vma_fails, vma_dedicated, vma_alloc_ns, vma_free_ns, vma_blocks, vma_block_bytes, vma_peak_block_bytes, vma_live_bytes,
            vma_budget, vma_usage, vma_budget_ext, vma_oom_flushes,
            vma_dm_allocs, vma_dm_frees, vma_dm_alloc_bytes, vma_trim_on, vma_trims, vma_trims_pressure, vma_trim_bytes, vma_trim_probes, vma_trim_miss;   /* w46 M5: VMA vkAllocateMemory / vkFreeMemory calls, UDR_CFG_VMA_TRIM releases */   /* w46 M4 (UDR_CFG_VMA): VMA counters / totals (udr_stats), device-local budget + usage */
    udr_u64 rt_enq, rt_rel, rt_hw, rt_pending, rt_waits, rt_timeouts, rt_ooo, rt_hard_fail, rt_refused, rt_destroy_freed;   /* w46 M4: VK_OBJECT retire kind (M7 item 5: the release module ngf_retire.c via UdrConfig.retire) */
    udr_u64 wake_waits, wake_done, wake_timeouts, wake_na;   /* w46 M6 item 3: udr_wait_gpu calls, GPU completions woken by, timeouts, not available / error (atomic adds) */
    udr_u64 sim_on, sim_heap, sim_limit, sim_used, sim_peak, sim_refused, sim_refused_bytes, sim_tracked;   /* w46 M6 item 2 (sim_vram_mb): heap index, limit bytes,
            udr's own direct allocations on that heap now / peak, refused allocations (+ bytes), live tracked allocations (VMA: its own heap limit) */
    udr_u64 mf_on, mf_n, mf_bytes, mf_img, mf_fail, mf_sysp_n, mf_sysp_bytes;   /* n295 MEMFALL: fallback on; resources placed in system memory after device-local memory refused them (+ bytes, of them images); refused by every memory type; SYSPREF buffers placed in system memory (+ bytes) */
} UdrStats;

typedef struct { udr_u32 cmd, op; UdrId resource; udr_u32 writer_cmd, writer_op; } UdrHazard;

UdrCtx *udr_create(const UdrHost *host, const UdrConfig *cfg);   /* 0 on failure (reason logged) */
/* executes a record stream (with or without the "UDRIR001" header); returns the number of errors so far */
udr_u64 udr_execute(UdrCtx *c, const void *ir, udr_u64 bytes);
void udr_finish(UdrCtx *c);                                       /* submits outstanding work and waits */
/* shows an image in the host's window (UdrHost.present_hwnd): everything recorded so far is run, then the image's level 0
   is copied to the window's swapchain image (scaled with the aspect ratio kept, black borders; an exact copy when the
   window has the image's size), and presented. With readback_tag != 0 the swapchain image's pixels (B8G8R8A8, the
   window's size) also go to the host's readback callback with that tag, before presenting - the test of what reaches
   the window. Returns 1 presented, 2 skipped (window minimised or resized: try again next frame), 0 failed (logged). */
int udr_present(UdrCtx *c, UdrId image, udr_u32 readback_tag);
/* the same for the image's top-left src_w x src_h texels (the display's size: a 1920x1080 display buffer is a
   1920x1088 image, whose last 8 rows are not part of the picture); 0 = the whole image */
int udr_present_region(UdrCtx *c, UdrId image, udr_u32 src_w, udr_u32 src_h, udr_u32 readback_tag);
const UdrStats *udr_stats(const UdrCtx *c);
void udr_set_mem_fallback(UdrCtx *c, int on);   /* n295 MEMFALL (default on): a resource device-local memory refuses is placed in a system-memory type its requirements allow */
int udr_set_host_ring_bytes(UdrCtx *c, udr_u64 n);   /* w60_259 B: host ring size (default UDR_HOST_RING_BYTES); 1 = set, 0 = already created / bad size */
/* w47 G-DIFF (--ngf-mem-gdiff, dev, OFF): COPY_TO_HOST with pad bit 0 set compares the piece with a shadow on the GPU and copies only changed
   4 KB pages; flags[(pad >> 1) + j] = 0 unchanged / 1 changed / 2 copied whole (shadow not valid there). Set before the first COPY_TO_HOST. */
int udr_set_gdiff(UdrCtx *c, UdrId ring, UdrId shadow, udr_u64 kept_bytes, udr_u32 nflags);
const volatile udr_u32 *udr_gdiff_flags(const UdrCtx *c);   /* 0 = not available (then every piece was copied whole: treat as flag 2) */
udr_u32 udr_gdiff_pending(const UdrCtx *c);   /* w47 gd2s: pages queued in the open compare batch (diagnostic read, any thread) */
void udr_gdiff_stats(const UdrCtx *c, udr_u64 *out8);   /* 0 pieces compared, 1 pieces forced, 2 bytes compared, 3 invalidations, 4 failed (copied whole), 5 state (1 ok, -1 failed), 6 batches (dispatches, gd2), 7 largest batch (work groups) */
void *udr_host_ring(const UdrCtx *c);   /* w60_221 (P1d): the mapped host ring of UDR_OP_COPY_TO_HOST (0 until its first use); any thread */
void udr_flush(UdrCtx *c);   /* w46_2: submits outstanding work; with UDR_CFG_ASYNC it does not wait for it (only for a busy slot); without, the same as udr_finish */
udr_u64 udr_timeline_done(const UdrCtx *c);   /* w46_2: the last completed submission value (UDR_CFG_ASYNC; else the number of completed submits); any thread */
udr_u64 udr_timeline_last(const UdrCtx *c);   /* w46_2: the last submitted value; backend thread */
udr_u32 udr_marker_done(const UdrCtx *c);
udr_u32 udr_early_done(const UdrCtx *c);   /* w50 EARLYLBL (dev): last completed early tag (UDR_OP_MARKER with bit 31 set: the backend ends the submission there) */
void udr_early_stats(const UdrCtx *c, udr_u64 *n, udr_u64 *split);
udr_u64 udr_present_cpu_ns(const UdrCtx *c);   /* w46 M8 item 2: CPU ns spent in udr_present_region so far (UdrStats pr_cpu_ns, atomic); any thread */
/* w46_m9_19 (R23, always on, counters only): backend rejections by reason. n = distinct reasons (at most 32); what[i] / count[i] the i-th reason; draws / dispatches = draw and
   dispatch records the backend did not execute. Read after the backend thread has stopped, or accept a torn count. */
unsigned udr_reject_counts(const char **what, udr_u64 *count, unsigned cap, udr_u64 *draws, udr_u64 *dispatches);
void udr_present_counts(const UdrCtx *c, udr_u64 *calls, udr_u64 *shown, udr_u64 *acq_ns);   /* w46_m9 (--ngf-flog): P3 presents asked / shown, acquire ns so far (atomic loads); any thread */
int udr_wait_gpu(UdrCtx *c, udr_u32 timeout_us);   /* w46 M6 item 3 (NGF --ngf-s4-wake, dev): any thread; blocks until the NEXT submission after the
   completed timeline value has completed on the GPU (vkWaitSemaphores on the UDR_CFG_ASYNC timeline, wait-before-signal allowed), or timeout_us.
   1 = a submission completed, 0 = timeout, -1 = not available (no timeline: synchronous submission / timelineSemaphore absent, or the device
   was lost / the wait failed) - the caller then polls as before. Counted in UdrStats wake_*. */
int udr_marker_gpu_ns(const UdrCtx *c, udr_u32 tag, udr_u64 *ns);   /* w60_248: GPU execution time of the command buffers of the marker interval ending at tag (after udr_marker_done >= tag): 1 found, 0 not (yet / overwritten), -1 no timestamps; any thread */   /* w60_195: the last UDR_OP_MARKER tag whose preceding GPU work has completed (fence-backed); any thread */
udr_u32 udr_hazards(const UdrCtx *c, const UdrHazard **list);    /* the first ones recorded */
const char *udr_device_name(const UdrCtx *c);
udr_u64 udr_max_storage_range(const UdrCtx *c);
/* w47 HOSTIMPORT (UDR_CFG_HOSTIMPORT, dev, OFF). caps: 1 = usable (import alignment, uniform / storage offset alignment, max uniform range); 0 = not (why).
   udr_host_import: ANY thread; [lo, lo + size) must stay mapped and committed while the context lives (it is released at udr_destroy);
   1 = imported (tok for UDR_OP_BUFFER_ADOPT), 0 = refused (why; the caller keeps its copy path). stats (out[7]): imports, bytes, refusals, non-coherent types used, released, released bytes, peak pinned bytes (hi2). */
int udr_host_import_caps(const UdrCtx *c, udr_u64 *align, udr_u64 *ubo_align, udr_u64 *ssbo_align, udr_u64 *ubo_range, const char **why);
int udr_host_import(UdrCtx *c, udr_u64 lo, udr_u64 size, udr_u32 *tok, const char **why);
void udr_host_import_stats(const UdrCtx *c, udr_u64 *out4);
/* w47 SB (UDR_CFG_SCOPED_BARRIER, dev, OFF): 16 cumulative counters (udr_vk.c SB_*): 0 pass barriers of the old path, 1 -> attachment barrier, 2 -> none needed,
   3 -> full (dependency), 4 -> full (pass not scannable), 5 uploads, 6 scoped pre-upload barriers, 7 closing upload barriers, 8 closings early (overlap),
   9 added attachment barriers (later pass), 10 / 11 added full barriers at a later pass (dependency / not scannable), 12 added full barriers before a
   transfer / dispatch, 13 full barriers recorded (all sites), 14 upload runs */
void udr_sb_stats(const UdrCtx *c, udr_u64 *out16);
int udr_dev_limits(const UdrCtx *c, udr_u64 *max_alloc, udr_u64 *max_buffer, udr_u64 *dl_heap_total, udr_u64 *dl_heap_max);   /* w60_263: maxMemoryAllocationSize (1.1), maxBufferSize (1.3, 0 = n/a), device-local heap sizes; 0 = not available */   /* the largest storage-buffer binding (maxStorageBufferRange) */
const char *udr_last_error(const UdrCtx *c);
int udr_device_lost(UdrCtx *c);   /* sticky: 1 once the GPU device was lost (VK_ERROR_DEVICE_LOST) or a fence wait hung > 10 s; no new GPU work is started after it */
void udr_destroy(UdrCtx *c);
udr_u32 udr_format_bytes(udr_u32 fmt);                            /* bytes per texel (per 4x4 block for BC) */
udr_u32 udr_format_vk(udr_u32 fmt);                               /* its VkFormat (test tools compare with E6 snaps) */

/* NGF C3: pipelines made from worker threads with a driver pipeline cache (udr_vk.c "pipeline service"). Thread-safe; touches
   no context state. udr_pipe_build returns 0 or a VkResult / negative code; the pipeline is owned by the caller. */
typedef struct UdrPipe UdrPipe;
typedef struct { udr_u32 vendor, device, driver, api; unsigned char uuid[16]; udr_u32 depth_bounds, tess, gs, gs_maxv, gs_maxc, gs_maxtot; } UdrDeviceIds;   /* gs (w60_214): geometryShader + its output limits */   /* depth_bounds: the depthBounds feature is enabled; tess (w60_190): tessellationShader */
void udr_device_ids(const UdrCtx *c, UdrDeviceIds *o);
udr_u32 udr_device_feat(const UdrCtx *c);   /* w46_m9_15: UDR_DF_* (udr_device.h) the chosen device offers */
int udr_pcache_header_ok(const UdrCtx *c, const void *data, udr_u64 n);   /* w41_p0 (P0): 1 when a VkPipelineCache file's header names this device and driver build (udr_pcache_header_check) */
typedef struct { udr_u64 size, budget, usage; udr_u32 device_local, has_budget; } UdrHeap;   /* w46 M6 */
int udr_mem_heaps(const UdrCtx *c, UdrHeap *h, int max);   /* w46 M6 (P3b, dev logging): per memory heap size / budget / usage; budget + usage from VK_EXT_memory_budget when the device supports it (detected, never required), else has_budget 0 and budget = heap size, usage 0; returns the heap count (0 = no device) */
typedef struct { udr_u64 dl_block_bytes, dl_used_bytes, dl_empty_bytes, dl_dedicated_bytes, host_block_bytes, host_used_bytes, rt_pending_bytes; udr_u32 dl_blocks, dl_empty_blocks, dl_dedicated, host_blocks, rt_pending, ndl_sizes; udr_u64 dl_sizes[16]; } UdrMemBreak;   /* w46 M5 */
int udr_mem_break(UdrCtx *c, UdrMemBreak *b);   /* w46 M5 item 1 (--udr-vma only, dev measurement): VMA blocks / used / empty / dedicated bytes (device-local + host-visible), bytes waiting in VK_OBJECT; O(blocks); 0 = not available */
/* w46 M5 item 4 (audit N2 / D3, launcher; used only with --udr-early-vram, dev, default off): the video memory of the GPU the udr device choice
   (udr_dev_pick, gpu setting sel) would take, before any renderer starts; own instance, destroyed again. 0 = unknown. */
udr_u64 udr_early_vram(void *vk_get_instance_proc_addr, const char *sel, char *name, int cap);
int udr_vram_usage(const UdrCtx *c, udr_u64 *use, udr_u64 *budget);   /* this process's device-local heap usage / budget (VK_EXT_memory_budget, detected); 0 = not available */
/* w60_264: per heap (VK_EXT_memory_budget, detected; any vendor): usage / budget of up to max heaps, bit i of *devlocal = heap i is device-local;
   returns the heap count, 0 = not available */
int udr_vram_heaps(const UdrCtx *c, udr_u32 max, udr_u64 *use, udr_u64 *budget, udr_u32 *devlocal);   /* this process's device-local heap usage / budget (VK_EXT_memory_budget, detected); 0 = not available */
void *udr_pcache_create(UdrCtx *c, const void *data, udr_u64 n);            /* 0 on failure; data may be 0 */
udr_u64 udr_pcache_data(UdrCtx *c, void *pcache, void *out, udr_u64 cap);   /* out 0: the size; else bytes written */
void udr_pcache_destroy(UdrCtx *c, void *pcache);
int udr_pipe_build(const UdrCtx *c, const UdrPipelineCreate *a, const udr_u32 *vs, udr_u32 nvs, const udr_u32 *ps, udr_u32 nps, void *pcache, UdrPipe **out);
void udr_pipe_free(UdrCtx *c, UdrPipe *p);
/* w46_m9_27 R37 / R34 (--udr-ps-outmask, dev, default off): a colour attachment the fragment shader has no output for gets write mask 0.
   Vulkan leaves the values written to such an attachment undefined; the game's shader does not export that target, so nothing is to be
   written. The exported locations are read from the fragment SPIR-V itself (Output variables with a Location). Process-wide switch (it
   must hold for every context that builds pipelines); counts: [0] graphics pipelines built with a fragment shader, [1] of them with at
   least one attachment masked, [2] attachments masked. */
void udr_set_ps_outmask(int on);
void udr_ps_outmask_counts(udr_u64 out[3]);
/* audit w8 STORRT (--ngf-c5-stor-rtview, dev, OFF): an image asked for with UDR_USE_STORAGE whose own format has no storage support keeps
   storage usage through VK_IMAGE_CREATE_EXTENDED_USAGE_BIT when the unsigned format of the same texel size supports it (a storage view
   of that size class is then valid); every view of such an image gets only the usages its own format supports (VkImageViewUsageCreateInfo).
   Counts: [0] images given storage usage this way, [1] views made with a narrowed usage. */
void udr_set_stor_ext(int on);
extern unsigned long long udr_stor_ext_n[2];
/* audit w8 BLENDFMT (--ngf-blend-fmt, dev, OFF): a colour attachment whose format has no VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT (the
   integer formats) is built with blending off, as the PS4 colour block bypasses blending for them; Vulkan does not allow blendEnable there.
   Counts (pipelines built): [0] attachments with blending asked on such a format (always counted), [1] of them built with blending off. */
void udr_set_blendfmt(int on);
extern unsigned long long udr_blendfmt_n[2];
/* C5: make a pipeline-service UdrPipe bindable by the IR (BIND_PIPELINE id). The entry is BORROWED: an IR DESTROY of the id drops
   the entry only; the pipe stays the caller's (udr_pipe_free after the last use). Call on the thread that runs udr_execute
   (the resource table is not thread-safe). a = the create info the pipe was built from (bindings, push bytes, attachment
   formats). Returns 1 on success. */
int udr_pipe_register(UdrCtx *c, udr_u32 id, const UdrPipe *p, const UdrPipelineCreate *a);
#endif
