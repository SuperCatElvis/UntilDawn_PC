/* udr_vma.h - C API of udr's VMA backend (w46_p2p3 milestone 4 item 1, P1CR_PLAN S5; dev option --udr-vma / UDR_CFG_VMA, default OFF).
 * VMA (AMD Vulkan Memory Allocator v3.5.0, MIT, vendored unmodified in vma\vk_mem_alloc.h) lives in ONE C++ translation unit,
 * udr_vma.cpp, built freestanding (no C++ standard library: the few std names VMA uses come from our shim headers in vma\shim).
 * Only VkDeviceMemory placement goes through VMA. GPU-completion lifetime is NOT VMA's job: udr frees an allocation only when the
 * VK_OBJECT kind of the completion-keyed release (bench\agents\w36_feas\NGF_RETIRE_DESIGN.md) says its serial is done.
 * Not thread-safe beyond what VMA itself guarantees; udr calls it from the backend thread only. */
#ifndef UDR_VMA_H
#define UDR_VMA_H
#include "../../runtime/vk/vulkan/vulkan_core.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct UdrVma UdrVma;

typedef struct {
    VkInstance instance; VkPhysicalDevice physical_device; VkDevice device;
    unsigned int api_version;              /* the instance / device API version udr created (VK_API_VERSION_1_3) */
    PFN_vkGetInstanceProcAddr gipa;        /* VMA fetches every other entry point through these two */
    PFN_vkGetDeviceProcAddr gdpa;
    int budget_ext;                        /* 1: VK_EXT_memory_budget is ENABLED on the device -> VMA's budget tracking */
    unsigned long long block_bytes;        /* preferred block size for device-local heaps (0 = VMA default 256 MB) */
    void *(*alloc)(unsigned long long bytes);   /* host memory for VMA's own bookkeeping (udr host alloc: zeroed) */
    void (*free)(void *p);
    unsigned long long heap_limit;         /* w46 M6 item 2 (--udr-sim-vram-mb): 0 = none; else VmaAllocatorCreateInfo.pHeapSizeLimit for heap heap_limit_index */
    int heap_limit_index;
} UdrVmaInit;

enum {
    UDR_VMA_DEVICE = 0,          /* device-local preferred, any type allowed by the requirements (udr pool_alloc's rule) */
    UDR_VMA_HOST_CACHED = 1,     /* host-visible + coherent, cached preferred, persistently mapped, random CPU access (staging, readback, host ring) */
};

typedef struct {
    void *alloc;                 /* VmaAllocation (opaque); 0 = none */
    VkDeviceMemory mem; unsigned long long off, size;
    void *map;                   /* mapped pointer (UDR_VMA_HOST_CACHED), else 0 */
    unsigned int type, dedicated;
} UdrVmaBlock;

typedef struct {
    unsigned long long allocs, frees, fails, dedicated, alloc_ns, free_ns;   /* counted by udr_vma.cpp */
    unsigned long long blocks, block_bytes, live_allocs, live_bytes;          /* VMA totals (vmaCalculateStatistics) */
    unsigned long long peak_block_bytes;
    unsigned long long budget, usage;   /* device-local heaps, vmaGetHeapBudgets (VMA estimate without the extension) */
    unsigned long long dm_allocs, dm_frees, dm_alloc_bytes, dm_free_bytes;   /* w46 M5: VMA's vkAllocateMemory / vkFreeMemory calls (blocks + dedicated, all types) */
    unsigned long long trims, trims_pressure, trim_bytes, trim_probes, trim_miss; /* w46 M5: udr_vma_trim: blocks released (of them under budget pressure), bytes, probe allocations, failed tries */
} UdrVmaStats;

int  udr_vma_create(const UdrVmaInit *in, UdrVma **out);   /* VkResult (0 = ok) */
void udr_vma_destroy(UdrVma *v);
/* allocates memory for a buffer (buf != 0) or an image (img != 0) or raw requirements (both 0); the caller binds it */
int  udr_vma_alloc(UdrVma *v, const VkMemoryRequirements *mr, VkBuffer buf, VkImage img, unsigned int kind, UdrVmaBlock *out);
void udr_vma_free(UdrVma *v, void *alloc);
void udr_vma_frame(UdrVma *v, unsigned int frame);          /* vmaSetCurrentFrameIndex (budget refresh) */
void udr_vma_stats(UdrVma *v, UdrVmaStats *s);              /* O(blocks): call at reports, not per allocation */
void udr_vma_set_ticks(unsigned long long (*ticks)(void));  /* optional ns clock for alloc_ns / free_ns */

/* w46 M5 item 1: per memory type breakdown of VMA's default pools (O(blocks); reports / host tests, not per allocation) */
typedef struct {
    unsigned int type, heap, device_local, host_visible;
    unsigned int blocks, empty_blocks, dedicated, nsizes;
    unsigned long long block_bytes, empty_bytes, used_bytes;   /* used = allocations inside blocks; free in blocks = block - used */
    unsigned long long dedicated_bytes;                        /* VMA dedicated allocations (own VkDeviceMemory each) */
    unsigned long long sizes[16];                              /* first 16 block sizes in VMA's order */
} UdrVmaTypeInfo;
int  udr_vma_detail(UdrVma *v, UdrVmaTypeInfo *out, int max);   /* types with memory; returns the count */
/* w46 M5 (--udr-vma-trim): release empty blocks kept by VMA's hysteresis: after min_frames frames empty, or at once when the heap's
   usage >= pressure_pct % of its budget (0 = no pressure rule); call after the completion-keyed releases (VK_OBJECT poll) */
int  udr_vma_trim(UdrVma *v, unsigned int frame, unsigned int min_frames, unsigned int pressure_pct);

#ifdef __cplusplus
}
#endif
#endif
