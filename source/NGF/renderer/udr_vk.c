/* udr_vk.c - UD renderer Vulkan backend: executes the IR (udr_ir.h). Ours; independent of E6.
 *
 * Model:
 *  - resources by identity (UdrId), created and destroyed by IR records; images live in VK_IMAGE_LAYOUT_GENERAL;
 *  - pipelines fully described by the IR (no state guessed from registers); one descriptor set per draw / dispatch
 *    from a pool that is recycled after each submit;
 *  - ordering: UDR_OP_BARRIER records become pipeline barriers. The backend adds barriers only around its own uploads
 *    and readbacks. It tracks, per resource, whether it was written since the last barrier and reports a read of such
 *    data as a hazard (and, with UDR_CFG_HAZARD_BARRIER, inserts a barrier there);
 *  - work is recorded into one command buffer and submitted at READBACK / FLUSH / udr_finish (synchronous in v1).
 * No C library: memory and logging come from UdrHost. */
#include "udr.h"
#define VK_NO_PROTOTYPES
#include "vulkan/vulkan_core.h"

typedef udr_u8 u8; typedef udr_u32 u32; typedef udr_u64 u64; typedef udr_i32 i32; typedef long long i64; typedef udr_f32 f32;
#ifdef UDR_WITH_VMA   /* w46_p2p3 M4: --udr-vma (UDR_CFG_VMA) feasibility build: VMA behind a C API + the local VK_OBJECT retire stand-in */
#include "vma/udr_vma.h"
/* w46 M7 item 5: udr_retire_standin.h removed; VK_OBJECT releases go through UdrConfig.retire (runtime ngf_retire.c) */
#endif

/* ---------------------------------------------------------------- small helpers (no libc) */
/* w50_n32: m_copy was a byte loop on the backend upload path (BUFFER_WRITE 6.26 M records); same semantics, rep movsb for >=256 B (ERMSB), 8-byte words below */
static void m_copy(void *d, const void *s, u64 n) {
    u8 *a = (u8 *)d; const u8 *b = (const u8 *)s;
    if (n >= 256) { __asm__ volatile("rep movsb" : "+D"(a), "+S"(b), "+c"(n) : : "memory"); return; }
    while (n >= 8) { u64 w; __builtin_memcpy(&w, b, 8); __builtin_memcpy(a, &w, 8); a += 8; b += 8; n -= 8; }
    while (n--) *a++ = *b++;
}
static void m_zero(void *d, u64 n) { u8 *a = (u8 *)d; while (n--) *a++ = 0; }
typedef struct { char *b; u32 n, cap; } Str;
static void s_put(Str *s, const char *t) { while (*t && s->n + 1 < s->cap) s->b[s->n++] = *t++; s->b[s->n] = 0; }
static void s_dec(Str *s, u64 v) { char t[24]; int i = 23; t[i] = 0; do { t[--i] = (char)('0' + v % 10); v /= 10; } while (v); s_put(s, t + i); }
static void s_hex(Str *s, u64 v) { char t[20]; int i = 19; t[i] = 0; do { t[--i] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v); t[--i] = 'x'; t[--i] = '0'; s_put(s, t + i); }

/* ---------------------------------------------------------------- Vulkan entry points */
#define UDR_VK_INST(X) X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceFeatures2) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkCreateDevice) X(vkGetDeviceProcAddr) X(vkGetPhysicalDeviceFormatProperties)
#define UDR_VK_DEV(X) X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkQueueSubmit) X(vkQueueBindSparse) X(vkAllocateMemory) X(vkFreeMemory) \
    X(vkMapMemory) X(vkUnmapMemory) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) \
    X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView) \
    X(vkCreateSampler) X(vkDestroySampler) X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreatePipelineLayout) \
    X(vkDestroyPipelineLayout) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreateGraphicsPipelines) X(vkCreatePipelineCache) X(vkGetPipelineCacheData) X(vkDestroyPipelineCache) \
    X(vkCreateComputePipelines) X(vkDestroyPipeline) X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkResetCommandBuffer) X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) \
    X(vkResetFences) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkResetDescriptorPool) X(vkAllocateDescriptorSets) \
    X(vkUpdateDescriptorSets) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdSetViewport) \
    X(vkCmdSetScissor) X(vkCmdSetBlendConstants) X(vkCmdSetStencilReference) X(vkCmdSetDepthBounds) X(vkCmdDraw) X(vkCmdDrawIndexed) X(vkCmdBindIndexBuffer) \
    X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkGetQueryPoolResults) \
    X(vkCmdDispatch) X(vkCmdPipelineBarrier) X(vkCmdCopyBuffer) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdCopyImage) \
    X(vkCmdFillBuffer) X(vkCmdUpdateBuffer) X(vkCmdClearAttachments) X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage) X(vkCmdBeginRendering) X(vkCmdEndRendering) X(vkCmdBlitImage) \
    X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkWaitSemaphores) X(vkGetSemaphoreCounterValue) X(vkSignalSemaphore)   /* w46_2: timeline (core 1.2) */
#define UDR_DECL(f) static PFN_##f f;
UDR_VK_INST(UDR_DECL) UDR_VK_DEV(UDR_DECL)
#define UDR_DEVICE_API static   /* (review fix 5: nothing exported twice if the build later lists udr_device.c on its own) */
#include "shaders/w47_gdiff3_spv.h"   /* w47 G-DIFF gd3 (--ngf-mem-gdiff [-arena], dev, OFF): batched compare, optional arena */
#include "udr_device.c"   /* w41_p0 (P0): native device choice / caps / hardware report; independent module (own entry points), compiled here until the build lists it */
static PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr; static PFN_vkCreateInstance vkCreateInstance; static PFN_vkDestroyInstance vkDestroyInstance_;
/* presentation (optional: only when the host gives a window) */
typedef struct { VkStructureType sType; const void *pNext; VkFlags flags; void *hinstance; void *hwnd; } UdrWin32SurfaceCreateInfo;
typedef VkResult (VKAPI_PTR *UdrPfnCreateWin32Surface)(VkInstance, const UdrWin32SurfaceCreateInfo *, const VkAllocationCallbacks *, VkSurfaceKHR *);
static UdrPfnCreateWin32Surface vkCreateWin32SurfaceKHR_;
#define UDR_VK_INST_PRESENT(X) X(vkDestroySurfaceKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR)
#define UDR_VK_DEV_PRESENT(X) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) \
    X(vkQueuePresentKHR)   /* w60_175: vkCmdBlitImage moved to the core device list (C5 format-converting copies run without a window) */
UDR_VK_INST_PRESENT(UDR_DECL) UDR_VK_DEV_PRESENT(UDR_DECL)

/* ---------------------------------------------------------------- formats */
typedef struct { VkFormat vk; u32 bytes, block; VkImageAspectFlags aspect; } FmtInfo;
static const FmtInfo g_fmt[UDR_FMT_COUNT] = {
    [UDR_FMT_UNDEFINED] = {VK_FORMAT_UNDEFINED, 0, 1, 0},
    [UDR_FMT_R8_UNORM] = {VK_FORMAT_R8_UNORM, 1, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R8G8_UNORM] = {VK_FORMAT_R8G8_UNORM, 2, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R8G8B8A8_UNORM] = {VK_FORMAT_R8G8B8A8_UNORM, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R8G8B8A8_SRGB] = {VK_FORMAT_R8G8B8A8_SRGB, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_B8G8R8A8_UNORM] = {VK_FORMAT_B8G8R8A8_UNORM, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_B8G8R8A8_SRGB] = {VK_FORMAT_B8G8R8A8_SRGB, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R16_FLOAT] = {VK_FORMAT_R16_SFLOAT, 2, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R16G16_FLOAT] = {VK_FORMAT_R16G16_SFLOAT, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R16G16B16A16_FLOAT] = {VK_FORMAT_R16G16B16A16_SFLOAT, 8, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R16_UNORM] = {VK_FORMAT_R16_UNORM, 2, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R16G16_UNORM] = {VK_FORMAT_R16G16_UNORM, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R16G16B16A16_UNORM] = {VK_FORMAT_R16G16B16A16_UNORM, 8, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R32_FLOAT] = {VK_FORMAT_R32_SFLOAT, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R32G32_FLOAT] = {VK_FORMAT_R32G32_SFLOAT, 8, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R32G32B32A32_FLOAT] = {VK_FORMAT_R32G32B32A32_SFLOAT, 16, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R32_UINT] = {VK_FORMAT_R32_UINT, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R32G32_UINT] = {VK_FORMAT_R32G32_UINT, 8, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R32G32B32A32_UINT] = {VK_FORMAT_R32G32B32A32_UINT, 16, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R11G11B10_FLOAT] = {VK_FORMAT_B10G11R11_UFLOAT_PACK32, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_A2B10G10R10_UNORM] = {VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R5G6B5_UNORM] = {VK_FORMAT_R5G6B5_UNORM_PACK16, 2, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_D16_UNORM] = {VK_FORMAT_D16_UNORM, 2, 1, VK_IMAGE_ASPECT_DEPTH_BIT},
    [UDR_FMT_D32_FLOAT] = {VK_FORMAT_D32_SFLOAT, 4, 1, VK_IMAGE_ASPECT_DEPTH_BIT},
    [UDR_FMT_D32_FLOAT_S8_UINT] = {VK_FORMAT_D32_SFLOAT_S8_UINT, 4, 1, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT},
    [UDR_FMT_BC1_UNORM] = {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 8, 4, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_BC1_SRGB] = {VK_FORMAT_BC1_RGBA_SRGB_BLOCK, 8, 4, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_BC2_UNORM] = {VK_FORMAT_BC2_UNORM_BLOCK, 16, 4, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_BC2_SRGB] = {VK_FORMAT_BC2_SRGB_BLOCK, 16, 4, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_BC3_UNORM] = {VK_FORMAT_BC3_UNORM_BLOCK, 16, 4, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_BC3_SRGB] = {VK_FORMAT_BC3_SRGB_BLOCK, 16, 4, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_BC4_UNORM] = {VK_FORMAT_BC4_UNORM_BLOCK, 8, 4, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_BC5_UNORM] = {VK_FORMAT_BC5_UNORM_BLOCK, 16, 4, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_BC6H_UFLOAT] = {VK_FORMAT_BC6H_UFLOAT_BLOCK, 16, 4, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_BC7_UNORM] = {VK_FORMAT_BC7_UNORM_BLOCK, 16, 4, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_BC7_SRGB] = {VK_FORMAT_BC7_SRGB_BLOCK, 16, 4, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R8_SNORM] = {VK_FORMAT_R8_SNORM, 1, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R8G8_SNORM] = {VK_FORMAT_R8G8_SNORM, 2, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R8G8B8A8_SNORM] = {VK_FORMAT_R8G8B8A8_SNORM, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R16_SNORM] = {VK_FORMAT_R16_SNORM, 2, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R16G16_SNORM] = {VK_FORMAT_R16G16_SNORM, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R16G16B16A16_SNORM] = {VK_FORMAT_R16G16B16A16_SNORM, 8, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R8_UINT] = {VK_FORMAT_R8_UINT, 1, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R8G8_UINT] = {VK_FORMAT_R8G8_UINT, 2, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R8G8B8A8_UINT] = {VK_FORMAT_R8G8B8A8_UINT, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R16_UINT] = {VK_FORMAT_R16_UINT, 2, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R16G16_UINT] = {VK_FORMAT_R16G16_UINT, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R16G16B16A16_UINT] = {VK_FORMAT_R16G16B16A16_UINT, 8, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R8_SINT] = {VK_FORMAT_R8_SINT, 1, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R8G8_SINT] = {VK_FORMAT_R8G8_SINT, 2, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R8G8B8A8_SINT] = {VK_FORMAT_R8G8B8A8_SINT, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R16_SINT] = {VK_FORMAT_R16_SINT, 2, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R16G16_SINT] = {VK_FORMAT_R16G16_SINT, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R16G16B16A16_SINT] = {VK_FORMAT_R16G16B16A16_SINT, 8, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R32_SINT] = {VK_FORMAT_R32_SINT, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R32G32_SINT] = {VK_FORMAT_R32G32_SINT, 8, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R32G32B32A32_SINT] = {VK_FORMAT_R32G32B32A32_SINT, 16, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R32G32B32_FLOAT] = {VK_FORMAT_R32G32B32_SFLOAT, 12, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_A2B10G10R10_UINT] = {VK_FORMAT_A2B10G10R10_UINT_PACK32, 4, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_A1R5G5B5_UNORM] = {VK_FORMAT_A1R5G5B5_UNORM_PACK16, 2, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_R4G4B4A4_UNORM] = {VK_FORMAT_R4G4B4A4_UNORM_PACK16, 2, 1, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_BC4_SNORM] = {VK_FORMAT_BC4_SNORM_BLOCK, 8, 4, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_BC5_SNORM] = {VK_FORMAT_BC5_SNORM_BLOCK, 16, 4, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_BC6H_SFLOAT] = {VK_FORMAT_BC6H_SFLOAT_BLOCK, 16, 4, VK_IMAGE_ASPECT_COLOR_BIT},
    [UDR_FMT_D16_UNORM_S8_UINT] = {VK_FORMAT_D16_UNORM_S8_UINT, 2, 1, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT},
};
udr_u32 udr_format_bytes(udr_u32 f) { return f < UDR_FMT_COUNT ? g_fmt[f].bytes : 0; }
udr_u32 udr_format_vk(udr_u32 f) { return f < UDR_FMT_COUNT ? (udr_u32)g_fmt[f].vk : 0; }   /* the VkFormat of an IR format (test tools) */

/* ---------------------------------------------------------------- objects */
enum { R_NONE = 0, R_IMAGE, R_BUFFER, R_SAMPLER, R_SHADER, R_PIPELINE };
typedef struct { u64 key; u32 swz; VkImageView view; } ViewEnt;
typedef struct {
    u32 kind;
    /* image */
    VkImage img; VkDeviceMemory mem; u32 fmt, type, w, h, d, layers, mips, usage; VkImageAspectFlags aspect;
    ViewEnt views[8]; u32 nviews;
    /* buffer */
    VkBuffer buf; u64 size;
    /* sampler / shader */
    VkSampler smp; VkShaderModule mod; u32 stage; u32 omask;   /* w46_m9_27: omask = the output locations 0-7 a shader module declares (0xFF when not read) */
    u32 *spv; u32 nspv;   /* n661 IRPREP: a copy of the words, kept only while IR pipelines are being recorded */
    /* pipeline */
    VkPipeline pipe; VkPipelineLayout layout; VkDescriptorSetLayout dsl; int compute; u32 push_bytes, nbind, pstages; UdrBindingDesc bind[UDR_MAX_BINDINGS];
    u32 ncolor; u32 color_format[UDR_MAX_TARGETS]; u32 depth_format; u32 borrowed;   /* C5: borrowed = a pipeline-service UdrPipe registered by id (udr_pipe_register): its Vulkan objects belong to the caller */
    /* hazard tracking: last write since the last barrier */
    u64 wr_epoch; u32 wr_cmd, wr_op; int wr_atomic_only;
    /* placement in a memory pool block (pblock = block index + 1; 0 = none) */
    u32 pblock; u64 poff, psize;
    void *va;   /* w46 M4: VMA allocation (UDR_CFG_VMA), else 0 */
    u64 sb_wf, sb_wl, sb_rf, sb_rl, sb_wlo, sb_whi, sb_rlo, sb_rhi; u32 sb_stg;
    u32 vku, xu;   /* audit w8 STORRT: the image's Vulkan usage; xu = created with VK_IMAGE_CREATE_EXTENDED_USAGE_BIT (views narrow their usage) */   /* w47 SB (UDR_CFG_SCOPED_BARRIER): first / last segment + byte hull of the writes / reads since the last full barrier, their stages */
} Res;
typedef struct { u64 off, size; } FreeRange;
int udr_async_readback; unsigned long long udr_view_deferred; unsigned long long udr_async_rb_n; unsigned long long udr_fup_n, udr_fup_sub, udr_fup_bytes, udr_ce_subs, udr_ce_fallback; unsigned udr_ce_on, udr_ce_fam; unsigned long long udr_upb[8], udr_upn[8];   /* n269 UPSTAT: upload bytes / ops by path: 0 fresh, 1 buffer in order, 2 image, 3 GPU buffer copy; 4-7 in-order buffer writes by size <=4K, <=64K, <=1M, >1M */   /* w50 FRESHUP: writes moved to the pre-command buffer, submissions carrying one */   /* w50 ARB (--ngf-async-readback, dev): small image read-backs complete with their submission */
#define UDR_NSLOT 3   /* w46_2: command buffers in flight with UDR_CFG_ASYNC */
typedef struct { VkCommandBuffer cb, fcb; VkDescriptorPool dpool; u32 dsets; VkQueryPool tsq; VkBuffer stage; VkDeviceMemory stage_mem; u8 *stage_map; u64 stage_size;
                 Res *dead; u32 ndead, cdead; u64 dead_bytes; u64 val; u32 mk_tag; int mk_has, busy, made; void *stage_va;
                 u32 narb; struct { u32 tag, w, h, fmt; u64 off, bytes; } arb[16]; u32 gpc_n; u8 *gpc_cat; volatile u32 arb_ready, arb_done; } UdrSlot;   /* w50 ARB: asynchronous image read-backs in this slot's staging */

typedef struct { VkBuffer b; VkDeviceMemory m; u64 lo, size; volatile u32 adopted; } UdrHi;   /* w47 HOSTIMPORT */
enum { UDR_HI_N = 8192 };
struct UdrCtx {
    UdrHost h; UdrConfig cfg; UdrStats st;
    int hi_want, hi_ok; const char *hi_why; u64 hi_align, hi_ubo_align, hi_ssbo_align, hi_ubo_range; PFN_vkGetMemoryHostPointerPropertiesEXT hi_gpp;   /* w47 HOSTIMPORT */
    UdrHi *hi_tab; volatile u32 hi_n; volatile u64 hi_bytes, hi_fail, hi_noncoh, hi_rel, hi_rel_bytes, hi_peak;   /* hi2: released (with their buffer), peak pinned */
    VkInstance inst; VkPhysicalDevice pd; VkDevice dev; VkQueue q; u32 qfam;
    VkPhysicalDeviceMemoryProperties mp; char dev_name[256];
    udr_u32 dev_feat;             /* w46_m9_15: UDR_DF_* of the chosen device (udr_device_feat) */
    UdrDeviceIds ids;             /* NGF C3: vendor / device / driver / pipeline cache UUID (udr_device_ids) */
    int aniso; float max_aniso;   /* samplerAnisotropy enabled, and the device's maxSamplerAnisotropy */
    int bias_clamp_ok;            /* depthBiasClamp enabled */
    int depth_clamp_ok;           /* w46_m9_12: depthClamp enabled (without it a depth_clamp pipeline falls back to clipping) */
    int depth_bounds_ok;          /* depthBounds enabled (UdrPipelineCreate.depth_bias bit 1) */
    int tess_ok;                  /* w60_190: tessellationShader enabled (UDR_OP_PIPELINE_CREATE_TESS) */
    int gs_ok; u32 gs_maxv, gs_maxc, gs_maxtot;   /* w60_214: geometryShader enabled + limits (UDR_OP_PIPELINE_CREATE_GS) */
    u64 max_storage_range;        /* maxStorageBufferRange */
    VkCommandPool pool; VkCommandBuffer cb; VkFence fence; int recording; VkCommandBuffer fcb; int frec; u64 fup_n, fup_sub; VkBufferCopy *fup_rg; u32 fup_nr; VkBuffer fup_src, fup_dst;   /* w50 FRESHUP: pre-command buffer of the current submission, recording?, writes, submissions carrying one */
    VkQueryPool tsq; int ts_ok; double ts_period; u64 ts_mask; u32 gpc_n; u8 *gpc_cat, gpc_last; volatile u32 arb_lk;   /* GPU time per command buffer (core timestamps; only where the queue has timestampValidBits) */
    VkDescriptorPool dpool; u32 dsets_in_pool;
    VkBuffer stage; VkDeviceMemory stage_mem; u8 *stage_map; u64 stage_size, stage_used;
    u32 narb; struct { u32 tag, w, h, fmt; u64 off, bytes; } arb[16];   /* w50 ARB: the live command buffer's asynchronous read-backs */
    Res *res; u32 nres;
    /* device memory pool: resources are placed in large blocks (one allocation per resource hit the drivers' limit of
       about 4,000 allocations with the many small buffers of a captured frame). Freed ranges go to a sorted, coalesced
       free list per block and are reused first-fit. */
    struct { VkDeviceMemory mem; u64 size, used; u32 type; FreeRange *fr; u32 nfr, cfr; } mpool[256]; u32 nmpool;
    /* DESTROY while commands are recorded: the objects are freed after that submission completes */
    Res *dead; u32 ndead, cdead; u64 dead_bytes;
    /* command state */
    u32 cmd; u64 epoch;
    int in_pass, mk_after_pass; UdrBeginPass pass;   /* n280: mk_after_pass = a marker arrived inside a pass; submit at its end */
    UdrId cur_pipe; int pipe_bound;
    UdrBinding binds[UDR_MAX_BINDINGS]; u64 bind_valid; int binds_dirty;
    u8 push[128]; int push_dirty;
    int have_viewport, have_scissor;
    UdrHazard haz[64]; u32 nhaz;
    char err[256];
    UdrId gd_ring, gd_shadow; udr_u64 gd_kept; u32 gd_nf; int gd_st; u8 *gd_valid;   /* w47 G-DIFF: kept region bytes, flag count, state (0 not set up, 1 ok, -1 failed), valid shadow per 4 KB page */
    VkBuffer gd_fbuf; VkDeviceMemory gd_fmem; void *gd_fva; volatile u32 *gd_flags; VkShaderModule gd_sm; VkDescriptorSetLayout gd_dsl; VkPipelineLayout gd_pl; VkPipeline gd_pipe; VkDescriptorPool gd_dp; VkDescriptorSet gd_ds;
    u64 gd_n[8];
    VkBuffer gd_vbuf; VkDeviceMemory gd_vmem; int gd_vinit;   /* w47 gd3: shadow validity per 4 KB page on the GPU (arena pieces) */
    enum { GD_TABW = 2730 }; int gd_arseen; VkBuffer gd_tbuf; VkDeviceMemory gd_tmem; u32 gd_tab[GD_TABW * 8]; u32 gd_nwg; u32 gd_bid; u32 *gd_stamp; u64 gd_nb, gd_wgmax;   /* w47 gd2: batch table (one record per work group), batch id per page */
    VkBuffer hring; VkDeviceMemory hring_mem; void *volatile hring_map; udr_u64 hring_bytes;   /* w60_259 B: 0 = UDR_HOST_RING_BYTES */   /* w60_221 (P1d): host ring of UDR_OP_COPY_TO_HOST */
    u64 mk_ns_acc; int mk_ns_bad; struct { volatile u32 tag; volatile u64 ns; } mk_gns[256];   /* w60_248: GPU ns per marker interval */
    u32 up_pend, up_n; struct { u32 id; u64 lo, hi; } up_r[32];   /* w47 S7 (cfg.upbatch): an open upload batch (closing barrier owed) and its destination ranges */
    volatile u64 ekq[64]; volatile u32 ekq_n, ek_done; u64 ek_n, ek_split;   /* w50 EARLYLBL (dev): early tags (bit 31) -> the timeline value of the submission that ends with them */
    u32 mk_pend; int mk_has; volatile u32 mk_done;   /* w60_195: UDR_OP_MARKER tags; mk_done = the last tag whose preceding GPU work has COMPLETED (its submission's fence signalled) */
    int lost;                     /* sticky: the GPU device was lost (VK_ERROR_DEVICE_LOST / TDR) or a fence wait timed out; no new GPU work after it */
    /* presentation (udr_present) */
    VkSurfaceKHR surf; VkSwapchainKHR sw; VkFormat sw_fmt; VkExtent2D sw_ext; VkImage sw_img[8]; u32 sw_n; VkFence acq_fence; int present_ok;
    int p3; VkSemaphore pr_acq[8], pr_done[8]; u64 pr_acq_val[8]; u32 pr_acq_i; int pr_sems; VkSemaphore x_wait, x_sig;   /* w46 P3 (UDR_CFG_P3_PRESENT): asynchronous present semaphores; x_wait / x_sig: extra binary semaphores of the next submit_async */
    /* w46_2 (P2 S1, UDR_CFG_ASYNC): in-flight slots on one timeline semaphore (the live slot's objects are the fields above) */
    int ce_on; u32 tqfam, qf2[2]; VkQueue tq; VkCommandPool tpool; VkSemaphore cetl; u64 ce_v;   /* n269 COPYENG */
    int async; VkSemaphore tl; u64 tl_next, tl_retired; u32 cur; UdrSlot slot[UDR_NSLOT]; volatile u64 mkq[8]; u32 mkq_n; VkBuffer lagb; VkDeviceMemory lagm;   /* w46_3: lag_mb test buffer */
    VkSemaphore lagtl; u64 lag_v; u64 lq_v[64], lq_due[64]; volatile u32 lq_head, lq_tail, lag_err; volatile int lag_stop; void *lag_thr;   /* w46_4: lag_ms */
    int sparse_ok; udr_u64 sparse_bytes; VkDeviceMemory sparse_mem[128]; u32 sparse_n;   /* n615: the ring's memory committed on demand */
    void *vma; void *stage_va, *hring_va; int budget_ext; int mf_off, mf_nogrow; u32 mf_cool;   /* n295: mf_cool = allocations left that go straight to system memory after device-local memory refused one (no repeated submit-waits per refused texture) */   /* n295: mf_off = MEMFALL turned off (zero-init = on) */   /* w46 M4 (UDR_CFG_VMA): UdrVma, VMA allocations of the live staging buffer and the host ring */
    Res *rt_res; u32 rt_cap, rt_free;                       /* w46 M4: destroyed resources waiting in the VK_OBJECT retire kind (rt_free: free-list head + 1) */
    u32 rt_npend;   /* w46 M7 item 5: VK_OBJECT entries queued in the release module (udr's own count) */
    u64 rt_pend_bytes;                                      /* w46 M5: VMA bytes of those resources (released when their serial is done) */
    int sim_heap; u64 sim_limit; struct SimMem *sim_tab; u32 sim_n, sim_cap;   /* w46 M6 item 2 (UdrConfig.sim_vram_mb): simulated heap, limit, udr's tracked direct allocations on it */
    int sb_on, sb_post, sb_gdlog; u64 sb_seg, sb_fseg; const u8 *sb_p, *sb_e; u32 sb_np; struct { u32 id; u64 lo, hi; } sb_pr[32]; volatile u64 sb_n[16];   /* w47 SB: segments, the IR after the current record, uploads whose closing barrier is owed, counters */
};

static void logs(UdrCtx *c, const char *t) { if (c->h.log) c->h.log(t); }
static struct { const char *what; u64 n; } g_udr_rej[32]; static u32 g_udr_nrej; static u64 g_udr_rej_draw, g_udr_rej_disp;   /* w46_m9_19 (R23): reasons are the literal texts passed to fail() */
unsigned udr_reject_counts(const char **what, udr_u64 *count, unsigned cap, udr_u64 *draws, udr_u64 *dispatches) {
    unsigned n = g_udr_nrej < cap ? g_udr_nrej : cap; for (unsigned i = 0; i < n; i++) { what[i] = g_udr_rej[i].what; count[i] = g_udr_rej[i].n; }
    if (draws) *draws = g_udr_rej_draw; if (dispatches) *dispatches = g_udr_rej_disp; return n; }
static void fail(UdrCtx *c, const char *what, i32 vkr, u64 extra) {
    { u32 i = 0; while (i < g_udr_nrej && g_udr_rej[i].what != what) i++; if (i == g_udr_nrej && i < 31) { g_udr_rej[i].what = what; g_udr_nrej = i + 1; } if (i > 31) i = 31; if (!g_udr_rej[i].what) g_udr_rej[i].what = "(other reasons)"; g_udr_rej[i].n++; }
    Str s = {c->err, 0, sizeof c->err}; s_put(&s, "udr: "); s_put(&s, what);
    if (vkr) { s_put(&s, " (VkResult "); if (vkr < 0) s_put(&s, "-"); s_dec(&s, (u64)(vkr < 0 ? -(i64)vkr : (i64)vkr)); s_put(&s, ")"); }
    if (extra) { s_put(&s, " "); s_hex(&s, extra); }
    s_put(&s, "\n"); logs(c, c->err); c->st.errors++;
}
/* Device lost (a GPU shader that never ends is cut by the Windows TDR -> VK_ERROR_DEVICE_LOST). Sticky: set once, logged once, and
   from then on no new driver work is started (submit, present, pipeline builds); destroy paths still run. Safe from worker threads
   (atomic flag, a constant message, no context buffer). Returns 1 when vr is VK_ERROR_DEVICE_LOST.
   (Where VK_EXT_device_fault would go: an OPTIONAL query here, only if the device offers it; never required.) */
static int note_lost(const UdrCtx *cc, i32 vr, const char *call) {
    UdrCtx *c = (UdrCtx *)cc;
    if (vr != VK_ERROR_DEVICE_LOST) return 0;
    if (!__atomic_exchange_n(&c->lost, 1, __ATOMIC_ACQ_REL) && c->h.log) {
        char t[160]; Str s = {t, 0, sizeof t}; s_put(&s, "*** NGF GPU device lost (VK_ERROR_DEVICE_LOST) in "); s_put(&s, call); s_put(&s, "\n"); c->h.log(t);
    }
    return 1;
}
int udr_device_lost(UdrCtx *c) { return c ? __atomic_load_n(&c->lost, __ATOMIC_ACQUIRE) : 0; }
/* a fence wait that cannot hang the process: 2 s slices, 10 s in all; a longer wait is treated as a GPU hang (device lost) */
#define UDR_FENCE_SLICE_NS 2000000000ull
#define UDR_FENCE_SLICES 5
static VkResult wait_fence(UdrCtx *c, VkFence f, const char *call) {
    VkResult r = VK_TIMEOUT;
    for (int i = 0; i < UDR_FENCE_SLICES; i++) {
        r = vkWaitForFences(c->dev, 1, &f, VK_TRUE, UDR_FENCE_SLICE_NS);
        if (r != VK_TIMEOUT) return r;   /* VK_SUCCESS, or an error (VK_ERROR_DEVICE_LOST stops here) */
        if (i == 0 && c->h.log) {
            char t[120]; Str s = {t, 0, sizeof t}; s_put(&s, "NGF fence wait > 2 s in "); s_put(&s, call); s_put(&s, " (waiting up to 10 s)\n"); c->h.log(t);
        }
    }
    if (!__atomic_exchange_n(&c->lost, 1, __ATOMIC_ACQ_REL) && c->h.log) {
        char t[160]; Str s = {t, 0, sizeof t}; s_put(&s, "*** NGF GPU hang: fence wait > 10 s in "); s_put(&s, call); s_put(&s, ", treated as device lost\n"); c->h.log(t);
    }
    return VK_ERROR_DEVICE_LOST;
}
static Res *res_get(UdrCtx *c, UdrId id, u32 kind) {
    if (!id || id >= c->nres || c->res[id].kind != kind) return 0;
    return &c->res[id];
}
static Res *res_new(UdrCtx *c, UdrId id, u32 kind) {
    if (!id || id > 0xFFFFFF) { fail(c, "resource id out of range", 0, id); return 0; }
    if (id >= c->nres) {
        u32 n = c->nres ? c->nres : 1024; while (n <= id) n *= 2;
        Res *r = (Res *)c->h.alloc((u64)n * sizeof(Res)); if (!r) { fail(c, "out of memory", 0, 0); return 0; }
        if (c->res) { m_copy(r, c->res, (u64)c->nres * sizeof(Res)); c->h.free(c->res); }
        c->res = r; c->nres = n;
    }
    if (c->res[id].kind) { fail(c, "resource id already in use", 0, id); return 0; }
    m_zero(&c->res[id], sizeof(Res)); c->res[id].kind = kind; return &c->res[id];
}
static int mem_type(UdrCtx *c, u32 bits, VkMemoryPropertyFlags want) {
    for (u32 i = 0; i < c->mp.memoryTypeCount; i++) if ((bits & (1u << i)) && (c->mp.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}
#define POOL_BLOCK (64ull << 20)
static int fr_insert(UdrCtx *c, u32 b, u32 at, u64 off, u64 size) {
    if (c->mpool[b].nfr == c->mpool[b].cfr) {
        u32 n = c->mpool[b].cfr ? c->mpool[b].cfr * 2 : 256;
        FreeRange *f = (FreeRange *)c->h.alloc((u64)n * sizeof(FreeRange)); if (!f) return 0;
        if (c->mpool[b].fr) { m_copy(f, c->mpool[b].fr, (u64)c->mpool[b].nfr * sizeof(FreeRange)); c->h.free(c->mpool[b].fr); }
        c->mpool[b].fr = f; c->mpool[b].cfr = n;
    }
    FreeRange *f = c->mpool[b].fr;
    for (u32 j = c->mpool[b].nfr; j > at; j--) f[j] = f[j - 1];
    f[at].off = off; f[at].size = size; c->mpool[b].nfr++;
    return 1;
}
static void fr_remove(UdrCtx *c, u32 b, u32 at) {
    FreeRange *f = c->mpool[b].fr;
    for (u32 j = at; j + 1 < c->mpool[b].nfr; j++) f[j] = f[j + 1];
    c->mpool[b].nfr--;
}
/* w46 M6 item 2 (UdrConfig.sim_vram_mb, --udr-sim-vram-mb, dev, default off): native low-VRAM simulation of udr's OWN direct device
   memory (old allocator blocks + dedicated, staging, host ring, lag buffer). Every vkAllocateMemory / vkFreeMemory of this file goes
   through these two; with the simulation off (sim_limit 0) they are exactly vkAllocateMemory / vkFreeMemory. Under VMA the VMA blocks
   are limited by VMA itself (pHeapSizeLimit, vma_start); the direct allocations made beside VMA are still counted here. */
struct SimMem { VkDeviceMemory m; u64 size; };
static VkResult sim_alloc(UdrCtx *c, const VkMemoryAllocateInfo *mai, VkDeviceMemory *m) {
    if (!c->sim_limit || mai->memoryTypeIndex >= c->mp.memoryTypeCount || c->mp.memoryTypes[mai->memoryTypeIndex].heapIndex != (u32)c->sim_heap)
        return vkAllocateMemory(c->dev, mai, 0, m);
    if (c->st.sim_used + mai->allocationSize > c->sim_limit) {   /* the simulated heap is full: refused as a real full heap would be */
        c->st.sim_refused++; c->st.sim_refused_bytes += mai->allocationSize; *m = 0; return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    if (c->sim_n == c->sim_cap) { u32 nc = c->sim_cap ? c->sim_cap * 2 : 256; struct SimMem *t = (struct SimMem *)c->h.alloc(sizeof *t * nc);
        if (!t) { *m = 0; return VK_ERROR_OUT_OF_HOST_MEMORY; }
        if (c->sim_n) m_copy(t, c->sim_tab, sizeof *t * c->sim_n); if (c->sim_tab) c->h.free(c->sim_tab); c->sim_tab = t; c->sim_cap = nc; }
    VkResult r = vkAllocateMemory(c->dev, mai, 0, m); if (r != VK_SUCCESS) return r;
    c->sim_tab[c->sim_n].m = *m; c->sim_tab[c->sim_n].size = mai->allocationSize; c->sim_n++; c->st.sim_tracked = c->sim_n;
    c->st.sim_used += mai->allocationSize; if (c->st.sim_used > c->st.sim_peak) c->st.sim_peak = c->st.sim_used;
    return r;
}
static void sim_free(UdrCtx *c, VkDeviceMemory m) {
    if (c->sim_limit && m) for (u32 i = c->sim_n; i-- > 0; ) if (c->sim_tab[i].m == m) { c->st.sim_used -= c->sim_tab[i].size; c->sim_tab[i] = c->sim_tab[--c->sim_n]; c->st.sim_tracked = c->sim_n; break; }
    vkFreeMemory(c->dev, m, 0);
}
#define DEDICATED_MIN (8ull << 20)
static int submit_wait(UdrCtx *c);
#ifdef UDR_WITH_VMA
static int vma_pool_alloc(UdrCtx *c, const VkMemoryRequirements *mr, VkDeviceMemory *mem, u64 *off, Res *r);
static void vma_poll(UdrCtx *c); static VkResult vma_host_buf(UdrCtx *c, VkBuffer buf, VkDeviceMemory *mem, void **map, void **va);
#endif
static int pool_alloc_t(UdrCtx *c, const VkMemoryRequirements *mr, VkDeviceMemory *mem, u64 *off, Res *r, int t);
/* n295 MEMFALL: a memory type of a heap that is NOT device-local (system memory the GPU reads over the bus), allowed by bits; -1 = none */
static int mem_type_sys(UdrCtx *c, u32 bits) {
    for (u32 i = 0; i < c->mp.memoryTypeCount; i++) if ((bits & (1u << i)) && !(c->mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
        && !(c->mp.memoryHeaps[c->mp.memoryTypes[i].heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) return (int)i;
    return -1;
}
static int pool_alloc(UdrCtx *c, const VkMemoryRequirements *mr, VkDeviceMemory *mem, u64 *off, Res *r, int sysp) {
#ifdef UDR_WITH_VMA
    if (c->vma) return vma_pool_alloc(c, mr, mem, off, r);   /* w46 M4 */
#endif
    int t = mem_type(c, mr->memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT); if (t < 0) t = mem_type(c, mr->memoryTypeBits, 0);
    if (t < 0) return 0;
    int ts = c->mf_off ? -1 : mem_type_sys(c, mr->memoryTypeBits); if (ts == t) ts = -1;
    if (sysp && ts >= 0 && pool_alloc_t(c, mr, mem, off, r, ts)) { c->st.mf_sysp_n++; c->st.mf_sysp_bytes += mr->size; return 1; }   /* n295: SYSPREF buffers (low-VRAM profile) */
    if (ts >= 0 && c->mf_cool) { c->mf_cool--; c->mf_nogrow = 1; int ok_ = pool_alloc_t(c, mr, mem, off, r, t); c->mf_nogrow = 0; if (ok_) return 1;   /* room left in the device-local blocks: no new block, no wait */
        if (pool_alloc_t(c, mr, mem, off, r, ts)) { c->st.mf_n++; c->st.mf_bytes += mr->size; if (r->kind == R_IMAGE) c->st.mf_img++; return 1; } }   /* n295: device-local retried every 256th allocation */
    if (pool_alloc_t(c, mr, mem, off, r, t)) return 1;
    if (ts >= 0) c->mf_cool = 255;
    if (ts >= 0 && !sysp && pool_alloc_t(c, mr, mem, off, r, ts)) {   /* n295 MEMFALL: device-local memory refused it (out of VRAM / over the budget) -> system memory, correct but slower */
        c->st.mf_n++; c->st.mf_bytes += mr->size; if (r->kind == R_IMAGE) c->st.mf_img++;
        if (c->st.mf_n == 1) logs(c, "udr: n295 MEMFALL: device-local memory refused an allocation - this and later refused resources are placed in system memory (correct, slower; counts in the exit report)\n");
        return 1; }
    c->st.mf_fail++; return 0;
}
static int pool_alloc_t(UdrCtx *c, const VkMemoryRequirements *mr, VkDeviceMemory *mem, u64 *off, Res *r, int t) {
    /* large resources get their own allocation, freed with them (few enough for the drivers' allocation limit); in the
       shared blocks their holes fragmented memory that the many small buffers then could not fill */
    if (mr->size >= DEDICATED_MIN && !c->mf_nogrow) {
        if (c->dead_bytes >= DEDICATED_MIN && c->recording && !c->in_pass) { c->st.alloc_stalls++; submit_wait(c); }   /* destroyed memory back first (w46 M4: counted) */
        VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr->size, (u32)t};
        if (sim_alloc(c, &mai, &r->mem) == VK_SUCCESS) { *mem = r->mem; *off = 0; r->psize = mr->size; c->st.dedicated++; return 1; }
        r->mem = 0;   /* (fall back to a block) */
    }
    /* small ones: blocks of their own kind (images apart from buffers: different lifetimes, fewer holes) */
    t |= (r->kind == R_IMAGE ? 0x100 : 0);
    int retried = 0;
again:;
    u64 al = mr->alignment ? mr->alignment : 1;
    if (al < 1024) al = 1024;   /* also keeps linear and optimal resources apart (bufferImageGranularity <= 1 KB on the devices used; see vkGetPhysicalDeviceProperties) */
    u64 need = (mr->size + 1023) & ~1023ull;   /* whole 1 KB granules, so a freed range never shares one with a live resource */
    for (u32 i = 0; i < c->nmpool; i++) if (c->mpool[i].type == (u32)t) {   /* freed ranges first (first fit) */
        for (u32 j = 0; j < c->mpool[i].nfr; j++) {
            FreeRange *f = &c->mpool[i].fr[j];
            u64 o = (f->off + al - 1) / al * al, end = f->off + f->size;
            if (o + need > end) continue;
            u64 pre = o - f->off, suf = end - (o + need);
            if (pre && suf) { f->size = pre; if (!fr_insert(c, i, j + 1, o + need, suf)) return 0; }
            else if (pre) f->size = pre;
            else if (suf) { f->off = o + need; f->size = suf; }
            else fr_remove(c, i, j);
            *mem = c->mpool[i].mem; *off = o; r->pblock = i + 1; r->poff = o; r->psize = need; c->st.pool_reused++;
            return 1;
        }
    }
    for (u32 i = 0; i < c->nmpool; i++) if (c->mpool[i].type == (u32)t) {
        u64 o = (c->mpool[i].used + al - 1) / al * al;
        if (o + need <= c->mpool[i].size) {
            if (o > c->mpool[i].used) {   /* the alignment gap is free space too */
                u32 n = c->mpool[i].nfr;
                if (n && c->mpool[i].fr[n - 1].off + c->mpool[i].fr[n - 1].size == c->mpool[i].used) c->mpool[i].fr[n - 1].size += o - c->mpool[i].used;
                else fr_insert(c, i, n, c->mpool[i].used, o - c->mpool[i].used);
            }
            c->mpool[i].used = o + need; *mem = c->mpool[i].mem; *off = o; r->pblock = i + 1; r->poff = o; r->psize = need; return 1;
        }
    }
    if (c->mf_nogrow) return 0;   /* n295 */
    if (c->ndead && c->recording && !c->in_pass && !retried) {   /* before growing: let the destroyed resources go (after the GPU is done with them) and look again */
        c->st.alloc_stalls++; submit_wait(c); retried = 1; goto again;   /* (w46 M4: counted) */
    }
    if (c->nmpool >= 256) return 0;
    u64 sz = need > POOL_BLOCK ? need : POOL_BLOCK;
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, sz, (u32)t & 0xFF};
    VkDeviceMemory m; if (sim_alloc(c, &mai, &m)) return 0;
    m_zero(&c->mpool[c->nmpool], sizeof c->mpool[0]);
    c->mpool[c->nmpool].mem = m; c->mpool[c->nmpool].size = sz; c->mpool[c->nmpool].used = need; c->mpool[c->nmpool].type = (u32)t;
    r->pblock = c->nmpool + 1; r->poff = 0; r->psize = need; c->nmpool++;
    *mem = m; *off = 0; return 1;
}
/* return a resource's range to its block: the bump pointer shrinks when it was the last one, otherwise a sorted, coalesced insert */
static void pool_free(UdrCtx *c, Res *r) {
    if (!r->pblock || r->pblock > c->nmpool) return;
    u32 b = r->pblock - 1; u64 off = r->poff, size = r->psize;
    r->pblock = 0;
    if (off + size == c->mpool[b].used) {
        c->mpool[b].used = off;
        while (c->mpool[b].nfr) { FreeRange *l = &c->mpool[b].fr[c->mpool[b].nfr - 1]; if (l->off + l->size != c->mpool[b].used) break; c->mpool[b].used = l->off; c->mpool[b].nfr--; }
        return;
    }
    u32 n = c->mpool[b].nfr, at = 0;
    FreeRange *f = c->mpool[b].fr;
    { u32 lo = 0, hi = n; while (lo < hi) { u32 mid = (lo + hi) / 2; if (f[mid].off < off) lo = mid + 1; else hi = mid; } at = lo; }
    int mprev = at > 0 && f[at - 1].off + f[at - 1].size == off, mnext = at < n && off + size == f[at].off;
    if (mprev && mnext) { f[at - 1].size += size + f[at].size; fr_remove(c, b, at); }
    else if (mprev) f[at - 1].size += size;
    else if (mnext) { f[at].off = off; f[at].size += size; }
    else fr_insert(c, b, at, off, size);
}

/* ---------------------------------------------------------------- command buffer / submission */
static void full_barrier(UdrCtx *c) {
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, 0, 0, 0);
    if (c->sb_on) { c->sb_seg++; c->sb_fseg = c->sb_seg; c->sb_post = 0; c->sb_np = 0; __atomic_fetch_add(&c->sb_n[13], 1, __ATOMIC_RELAXED); }   /* w47 SB: everything before is ordered before everything after */
}
/* w47 S7 (UdrConfig.upbatch, dev, default 0 = off): the closing barrier of an upload batch. Called before every record that is not a
   BUFFER_WRITE, before an upload that overlaps a range of the batch, and before the command buffer ends. Off: up_pend is never set. */
static void up_flush(UdrCtx *c) {
    if (!c->up_pend) return;
    if (c->recording) { full_barrier(c); c->st.barriers_auto++; }
    c->up_pend = 0; c->up_n = 0;
}
/* w50 GPUCAT (udr_gpucat, dev, OFF): GPU time by kind of work - a timestamp (bottom of pipe) wherever the kind changes; the interval up to
   the next timestamp is charged to the kind that started it. Kinds: 0 other / barriers, 1 inside passes, 2 uploads, 3 GPU copies, 4 clears / fills,
   5 dispatches outside passes, 6 read-backs. Summed only while udr_opprof_on (the --ngf-timeline window with --ngf-udr-opprof-win). */
enum { UDR_GPC_N = 4096 };
extern int udr_opprof_on;
int udr_gpucat; unsigned long long udr_gpc_ns[8], udr_gpc_cbs, udr_gpc_full;
/* n409 PERF (measurement only, with --udr-gpucat): image copies by sub-kind = class x size. class 0 image copy colour, 1 image copy with a depth side,
   2 image -> buffer from depth, 3 buffer -> image into depth, 4 image -> buffer from colour, 5 buffer -> image into colour; size 0 >= 4 M texels,
   1 >= 1.5 M (1920x1080), 2 >= 0.3 M (960x540), 3 smaller. Time as GPUCAT (interval from the op's timestamp to the next change of kind). */
unsigned long long udr_pfc_ns[24], udr_pfc_n[24];
void (*udr_ev)(unsigned k, unsigned long long a, unsigned long long b);   /* n409 PERF (measurement only): timeline hook (runtime w50_ev): 40 / 41 = a waiting op begins / ends (a = op), 42 = vkQueueSubmit (a = 1 async, 0 with wait) */
static void gpc_mark(UdrCtx *c, u32 cat) {
    if (!udr_gpucat || !c->ts_ok || !c->recording || !c->gpc_cat || cat == c->gpc_last) return;
    if (c->gpc_n >= UDR_GPC_N) { udr_gpc_full++; return; }
    vkCmdWriteTimestamp(c->cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->tsq, c->gpc_n); c->gpc_cat[c->gpc_n] = (u8)cat; c->gpc_n++; c->gpc_last = (u8)cat;
}
static void gpc_retire(UdrCtx *c, u64 t0, u64 t1) {
    if (!udr_gpucat || !c->gpc_cat || c->gpc_n <= 2) return;
    u32 n = c->gpc_n; static u64 v[UDR_GPC_N];
    if (vkGetQueryPoolResults(c->dev, c->tsq, 2, n - 2, (u64)(n - 2) * 8, v + 2, 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return;
    if (!udr_opprof_on) { c->gpc_n = 2; return; }
    u64 prev = t0; u32 pc = c->gpc_cat[0];
    for (u32 i = 2; i <= n; i++) { u64 t = i < n ? v[i] : t1; u64 d = (t - prev) & c->ts_mask; { u64 ns_ = (u64)((double)d * c->ts_period); if (pc >= 8 && pc < 32) { udr_pfc_ns[pc - 8] += ns_; udr_gpc_ns[7] += ns_; } else udr_gpc_ns[pc & 7] += ns_; } prev = t; if (i < n) pc = c->gpc_cat[i]; }
    udr_gpc_cbs++; c->gpc_n = 2;
}
static int begin(UdrCtx *c) {
    if (c->recording) return 1;
    if (c->lost) return 0;   /* device lost: no new work */
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, 0, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, 0};
    VkResult r = vkBeginCommandBuffer(c->cb, &bi); if (r) { fail(c, "vkBeginCommandBuffer", r, 0); return 0; }
    if (c->ts_ok) { vkCmdResetQueryPool(c->cb, c->tsq, 0, udr_gpucat ? UDR_GPC_N : 2); vkCmdWriteTimestamp(c->cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, c->tsq, 0);
        if (udr_gpucat) { if (!c->gpc_cat) c->gpc_cat = (u8 *)c->h.alloc(UDR_GPC_N); c->gpc_n = 2; c->gpc_last = 0; if (c->gpc_cat) c->gpc_cat[0] = 0; } }
    c->recording = 1; return 1;
}
static void end_pass_if_open(UdrCtx *c);
static void gd_flush(UdrCtx *c);   /* w47 gd2 */
static void free_dead(UdrCtx *c);
static void mk_gns_put(UdrCtx *c, u32 tag) {   /* w60_248: the GPU time of the marker interval that ends with tag (before mk_done is published) */
    if (!c->ts_ok) return; u32 i = tag & 255; __atomic_store_n(&c->mk_gns[i].tag, 0, __ATOMIC_RELEASE);
    c->mk_gns[i].ns = c->mk_ns_bad ? ~0ull : c->mk_ns_acc; __atomic_store_n(&c->mk_gns[i].tag, tag, __ATOMIC_RELEASE); c->mk_ns_acc = 0; c->mk_ns_bad = 0; }
/* submit what is recorded and wait (v1: synchronous). The descriptor pool and staging ring are free again after it. */
/* w50 FRESHUP: close the pre-command buffer (its writes visible to everything after it in submission order); returns the number of
   command buffers to submit (2: fcb then cb, 1: cb only) and fills cbs */
static void fup_flush_rg(UdrCtx *c) {   /* the pending copies as ONE vkCmdCopyBuffer (same staging buffer, same destination) */
    if (c->fup_nr) { vkCmdCopyBuffer(c->fcb, c->fup_src, c->fup_dst, c->fup_nr, c->fup_rg); c->fup_nr = 0; }
}
static u32 fup_close(UdrCtx *c, VkCommandBuffer *cbs) {
    if (!c->frec) { cbs[0] = c->cb; return 1; }
    fup_flush_rg(c);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(c->fcb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, 0, 0, 0);
    c->frec = 0; if (vkEndCommandBuffer(c->fcb)) { fail(c, "vkEndCommandBuffer (fresh uploads)", 0, 0); cbs[0] = c->cb; return 1; }
    c->fup_sub++; udr_fup_sub++; cbs[0] = c->fcb; cbs[1] = c->cb; return 2;
}
/* n269 COPYENG: submit the closed pre-command buffer (cbs[0] of fup_close's 2) on the transfer queue; returns the copy timeline value the
   graphics submission must wait for (0: nothing submitted - caller submits cbs as before). Level 1 also waits for the previous graphics
   submission (wv_prev, async timeline; 0 = none), so the copies never overlap reads of earlier work; level 2 relies on the ring's rule
   that ranges are handed out again only after their GPU work completed. */
static u64 ce_submit(UdrCtx *c, VkCommandBuffer fcb, u64 wv_prev) {
    u64 v = ++c->ce_v; VkSemaphore ws = c->tl; VkPipelineStageFlags wst = VK_PIPELINE_STAGE_TRANSFER_BIT; u32 nw = (c->cfg.copyeng < 2 && wv_prev && c->tl) ? 1u : 0u;
    VkTimelineSemaphoreSubmitInfo ts = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, 0, nw, nw ? &wv_prev : 0, 1, &v};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts, nw, nw ? &ws : 0, nw ? &wst : 0, 1, &fcb, 1, &c->cetl};
    VkResult r = vkQueueSubmit(c->tq, 1, &si, VK_NULL_HANDLE); if (r) { note_lost(c, r, "vkQueueSubmit (copy engine)"); fail(c, "vkQueueSubmit (copy engine)", r, 0); return 0; }
    udr_ce_subs++; return v;
}
static int submit_async(UdrCtx *c, int wait); static int any_in_flight(const UdrCtx *c);
static int submit_wait(UdrCtx *c) {
    if (c->async) return submit_async(c, 1);   /* w46_2: submit + wait for its timeline value */
    if (!c->recording) return 1;
    if (c->lost) return 0;   /* device lost: nothing is submitted; the recording is ended by udr_destroy */
    if (c->in_pass) { fail(c, "submit inside a pass (missing END_PASS)", 0, c->cmd); end_pass_if_open(c); }
    up_flush(c); gd_flush(c); /* w47 S7 (dev, off: nothing owed); w47 gd2 */ if (c->hi_ok) { VkMemoryBarrier hb_ = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT}; vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb_, 0, 0, 0, 0); }   /* w50 UNIFIED: GPU writes into imported game memory are made visible to the host before the submission completes */ if (c->ts_ok) vkCmdWriteTimestamp(c->cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->tsq, 1);
    VkResult r = vkEndCommandBuffer(c->cb); c->recording = 0;
    if (r) { note_lost(c, r, "vkEndCommandBuffer"); fail(c, "vkEndCommandBuffer", r, 0); return 0; }
    VkCommandBuffer fcbs_[2]; u32 nfc_ = fup_close(c, fcbs_);   /* w50 FRESHUP */
    u64 cev_ = (c->ce_on && nfc_ == 2) ? ce_submit(c, fcbs_[0], 0) : 0;   /* n269 COPYENG (synchronous path: the previous submission was waited for) */
    VkPipelineStageFlags cest_ = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT; VkTimelineSemaphoreSubmitInfo cets_ = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, 0, 1, &cev_, 0, 0};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, 0, 0, 0, 0, nfc_, fcbs_, 0, 0};
    if (cev_) { si.pNext = &cets_; si.waitSemaphoreCount = 1; si.pWaitSemaphores = &c->cetl; si.pWaitDstStageMask = &cest_; }
    if (c->ce_on && nfc_ == 2) { si.commandBufferCount = 1; si.pCommandBuffers = &fcbs_[1]; }   /* n273 (as the async path) */
    vkResetFences(c->dev, 1, &c->fence);
    r = vkQueueSubmit(c->q, 1, &si, c->fence); if (r) { note_lost(c, r, "vkQueueSubmit"); fail(c, "vkQueueSubmit", r, 0); return 0; }
    if (udr_ev) udr_ev(42, 0, 0);
    r = wait_fence(c, c->fence, "vkWaitForFences (submit)"); if (r) { note_lost(c, r, "vkWaitForFences (submit)"); fail(c, "vkWaitForFences", r, 0); return 0; }
    if (c->ts_ok) { u64 v[2] = {0, 0};
        if (vkGetQueryPoolResults(c->dev, c->tsq, 0, 2, sizeof v, v, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            u64 ns = (u64)((double)((v[1] - v[0]) & c->ts_mask) * c->ts_period); gpc_retire(c, v[0], v[1]); c->st.gpu_ns += ns; c->st.gpu_cbs++; if (ns > c->st.gpu_ns_max) c->st.gpu_ns_max = ns; c->mk_ns_acc += ns; }   /* w60_248 */
        else c->mk_ns_bad = 1; }
    if (c->mk_has) { mk_gns_put(c, c->mk_pend); __atomic_store_n(&c->mk_done, c->mk_pend, __ATOMIC_RELEASE); c->mk_has = 0; }   /* w60_195: the fence of this submission has signalled */
    vkResetCommandBuffer(c->cb, 0);
    free_dead(c);
    vkResetDescriptorPool(c->dev, c->dpool, 0); c->dsets_in_pool = 0;
    c->stage_used = 0; c->st.submits++; c->pipe_bound = 0; c->binds_dirty = 1; c->push_dirty = 1;
#ifdef UDR_WITH_VMA
    vma_poll(c);   /* w46 M4: contract rule 3b (once per submission); the counter above is the clock */
#endif
    return 1;
}
/* staging memory for uploads / readbacks; grows by submitting and reallocating */
static int stage_ensure(UdrCtx *c, u64 bytes) {
    if (c->stage_used + bytes <= c->stage_size) return 1;
    if (!submit_wait(c)) return 0;
    if (bytes <= c->stage_size) return 1;
#ifdef UDR_WITH_VMA
    if (c->stage && c->stage_va) { vkDestroyBuffer(c->dev, c->stage, 0); udr_vma_free((UdrVma *)c->vma, c->stage_va); c->stage_va = 0; c->stage = 0; }   /* w46 M4 (completed: submit_wait above) */
#endif
    if (c->stage) { vkUnmapMemory(c->dev, c->stage_mem); vkDestroyBuffer(c->dev, c->stage, 0); sim_free(c, c->stage_mem); c->stage = 0; }
    u64 n = c->stage_size ? c->stage_size : (64ull << 20); while (n < bytes) n *= 2;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, n, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, 0};
    if (c->ce_on) { bci.sharingMode = VK_SHARING_MODE_CONCURRENT; bci.queueFamilyIndexCount = 2; bci.pQueueFamilyIndices = c->qf2; }   /* n269 COPYENG */
    VkResult r = vkCreateBuffer(c->dev, &bci, 0, &c->stage); if (r) { fail(c, "staging buffer", r, n); return 0; }
#ifdef UDR_WITH_VMA
    if (c->vma) { void *p = 0; r = vma_host_buf(c, c->stage, &c->stage_mem, &p, &c->stage_va);   /* w46 M4 */
        if (r) { vkDestroyBuffer(c->dev, c->stage, 0); c->stage = 0; fail(c, "staging memory (VMA)", r, n); return 0; }
        c->stage_map = (u8 *)p; c->stage_size = n; c->stage_used = 0; return 1; }
#endif
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(c->dev, c->stage, &mr);
    /* cached host memory when the device has it: the staging buffer is also where readbacks land, and reading uncached
       (write-combined) memory with the CPU runs at a small fraction of the speed (STATUS 30e: per-step traces on the RTX
       took 0.4 s per step, mostly that) */
    int t = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (t < 0) t = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr.size, (u32)t};
    if (t < 0 || (r = sim_alloc(c, &mai, &c->stage_mem))) { fail(c, "staging memory", r, n); return 0; }
    vkBindBufferMemory(c->dev, c->stage, c->stage_mem, 0);
    void *p; r = vkMapMemory(c->dev, c->stage_mem, 0, VK_WHOLE_SIZE, 0, &p); if (r) { fail(c, "map staging", r, 0); return 0; }
    c->stage_map = (u8 *)p; c->stage_size = n; c->stage_used = 0; return 1;
}

/* ---------------------------------------------------------------- hazards */
static void note_hazard(UdrCtx *c, Res *r, UdrId id, u32 op) {
    c->st.hazards++;
    if (c->nhaz < 64) { UdrHazard *z = &c->haz[c->nhaz++]; z->cmd = c->cmd; z->op = op; z->resource = id; z->writer_cmd = r->wr_cmd; z->writer_op = r->wr_op; }
    /* safety net: a barrier here (not possible inside a pass: the hazard is only reported there) */
    if ((c->cfg.flags & UDR_CFG_HAZARD_BARRIER) && !c->in_pass) { full_barrier(c); c->st.barriers_auto++; c->epoch++; }
}
/* a command reads resource id: written since the last barrier by another command? */
static void check_read(UdrCtx *c, UdrId id, Res *r, u32 op, int atomic_only) {
    if (!(c->cfg.flags & (UDR_CFG_HAZARD_REPORT | UDR_CFG_HAZARD_BARRIER))) return;
    if (r->wr_epoch != c->epoch || r->wr_cmd == c->cmd) return;
    if (atomic_only && r->wr_atomic_only) return;   /* atomics against atomics: order-independent */
    note_hazard(c, r, id, op);
}
static void mark_write(UdrCtx *c, Res *r, u32 op, int atomic_only) {
    if (r->wr_epoch == c->epoch && r->wr_cmd != c->cmd) atomic_only = atomic_only && r->wr_atomic_only;
    r->wr_epoch = c->epoch; r->wr_cmd = c->cmd; r->wr_op = op; r->wr_atomic_only = atomic_only;
}

/* ---------------------------------------------------------------- w47 SB (UDR_CFG_SCOPED_BARRIER, NGF --ngf-barrier-scoped, dev EXPERIMENT, OFF)
   The full ALL_COMMANDS -> ALL_COMMANDS barrier before a pass that reuses an attachment and the two around every upload are replaced by
   barriers scoped to the dependency that is really there; whatever the replacement does not order is tracked and ordered later.
   Segments: sb_seg grows at every full barrier (sb_fseg = its value) and at every replaced barrier. Each resource keeps, for its writes
   and its reads since the last full barrier, the first / last segment, the byte hull and the union of the pipeline stages. Two accesses
   in different segments (>= sb_fseg) of the same bytes, one of them a write, were ordered by a full barrier in the old path; a later
   command that has such a dependency the scoped barriers did not cover gets the old full barrier in front of it (counted by reason).
   Draws cannot get a barrier inside a pass: a pass's records are scanned at BEGIN_PASS (bindings, pipelines, index buffers); a pass
   that cannot be scanned (not complete in this IR buffer, another op inside) keeps the full barrier. Core Vulkan 1.3 barriers only. */
enum { SB_PASS_NEED, SB_PASS_AB, SB_PASS_NONE, SB_PASS_FULL_CONF, SB_PASS_FULL_SCAN, SB_UPLOADS, SB_UP_PRE, SB_UP_POST, SB_UP_OVL, SB_CU_AB, SB_CU_FULL_CONF, SB_CU_FULL_SCAN, SB_CU_OP, SB_FULL_ALL, SB_UP_RUN };
#define SBN(c, k) __atomic_fetch_add(&(c)->sb_n[k], 1, __ATOMIC_RELAXED)
#define SB_ATT_STAGES (VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT)
#define SB_ATT_ACCESS (VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT)
void udr_sb_stats(const UdrCtx *c, udr_u64 *o) { for (int i = 0; i < 16; i++) o[i] = c ? __atomic_load_n(&c->sb_n[i], __ATOMIC_RELAXED) : 0; }
static void sb_mark(UdrCtx *c, Res *r, int w, u64 lo, u64 hi, u32 stg) {   /* an access recorded now (segment sb_seg) */
    if (!c->sb_on || !r) return;
    if (hi <= lo) hi = lo + 1;
    if (r->sb_wl < c->sb_fseg && r->sb_rl < c->sb_fseg) r->sb_stg = 0;   /* nothing since the last full barrier */
    u64 *f = w ? &r->sb_wf : &r->sb_rf, *l = w ? &r->sb_wl : &r->sb_rl, *a = w ? &r->sb_wlo : &r->sb_rlo, *b = w ? &r->sb_whi : &r->sb_rhi;
    if (*l < c->sb_fseg) { *f = c->sb_seg; *a = lo; *b = hi; } else { if (lo < *a) *a = lo; if (hi > *b) *b = hi; }
    *l = c->sb_seg; r->sb_stg |= stg;
}
static int sb_hit(const UdrCtx *c, u64 f, u64 l, u64 a, u64 b, u64 lo, u64 hi, u64 lim) { return l >= c->sb_fseg && f < lim && lo < b && a < hi; }
/* an access (w: a write) of r's bytes [lo, hi) depends on an earlier access in segments [sb_fseg, lim) */
static int sb_conf(const UdrCtx *c, const Res *r, int w, u64 lo, u64 hi, u64 lim) {
    if (!r) return 0; if (hi <= lo) hi = lo + 1;
    return sb_hit(c, r->sb_wf, r->sb_wl, r->sb_wlo, r->sb_whi, lo, hi, lim) || (w && sb_hit(c, r->sb_rf, r->sb_rl, r->sb_rlo, r->sb_rhi, lo, hi, lim));
}
static u32 sb_gfx_stages(const UdrCtx *c) {   /* the shader stages a draw's descriptors are read in (tessellation / geometry only where enabled) */
    return VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | (c->tess_ok ? VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT | VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT : 0) | (c->gs_ok ? VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT : 0);
}
static u32 sb_acc(const UdrBindingDesc *bd) { return bd->access ? bd->access : (bd->type == UDR_BIND_STORAGE_BUFFER || bd->type == UDR_BIND_STORAGE_IMAGE) ? (UDR_ACCESS_READ | UDR_ACCESS_WRITE) : UDR_ACCESS_READ; }   /* as bind_for_command */
static Res *sb_bres(UdrCtx *c, const UdrBinding *b, u64 *lo, u64 *hi) {
    if (b->type == UDR_BIND_SAMPLER) return 0;
    Res *r = res_get(c, b->id, (b->type == UDR_BIND_UNIFORM_BUFFER || b->type == UDR_BIND_STORAGE_BUFFER) ? R_BUFFER : R_IMAGE);
    if (r && r->kind == R_BUFFER) { *lo = b->offset; *hi = b->range ? b->offset + b->range : r->size; } else { *lo = 0; *hi = ~0ull; }
    return r;
}
static int sb_pipe_conf(UdrCtx *c, const Res *p, const UdrBinding *binds, u64 valid, u64 lim) {   /* a draw / dispatch with pipeline p and these bindings */
    for (u32 i = 0; i < p->nbind; i++) { const UdrBindingDesc *bd = &p->bind[i];
        if (bd->binding >= UDR_MAX_BINDINGS || !(valid & (1ull << bd->binding))) continue;   /* the command fails there: nothing is recorded */
        u64 lo, hi; Res *r = sb_bres(c, &binds[bd->binding], &lo, &hi); u32 acc = sb_acc(bd);
        if (r && sb_conf(c, r, (acc & (UDR_ACCESS_WRITE | UDR_ACCESS_ATOMIC)) != 0, lo, hi, lim)) return 1; }
    return 0;
}
static void sb_mark_bind(UdrCtx *c, Res *p, const UdrBindingDesc *bd, const UdrBinding *b) {
    u64 lo, hi; Res *r = sb_bres(c, b, &lo, &hi); if (!r) return; u32 acc = sb_acc(bd), stg = p->compute ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : sb_gfx_stages(c);
    if (acc & UDR_ACCESS_READ) sb_mark(c, r, 0, lo, hi, stg);
    if (acc & (UDR_ACCESS_WRITE | UDR_ACCESS_ATOMIC)) sb_mark(c, r, 1, lo, hi, stg);
}
/* the records of the pass that starts after the current BEGIN_PASS: 1 = a non-attachment access depends on an access in [sb_fseg, lim),
   0 = none, -1 = cannot tell (END_PASS not in this IR buffer, or a record that is not a pass record) */
static int sb_pass_scan(UdrCtx *c, u64 lim) {
    const u8 *p = c->sb_p, *e = c->sb_e; if (!p || !e) return -1;
    UdrBinding bs[UDR_MAX_BINDINGS]; m_copy(bs, c->binds, sizeof bs); u64 valid = c->bind_valid; UdrId pipe = c->cur_pipe; int dirty = 1;
    while (p + 8 <= e) {
        const UdrRec *rec = (const UdrRec *)p; u32 len = rec->size;
        if (len < 8 || (len & 3) || p + len > e) return -1;
        const u8 *pl = p + 8; u64 plen = len - 8; p += len;
        switch (rec->op) {
        case UDR_OP_END_PASS: return 0;
        case UDR_OP_NOP: case UDR_OP_MARKER: case UDR_OP_PUSH_CONSTANTS: case UDR_OP_SET_VIEWPORT: case UDR_OP_SET_SCISSOR: case UDR_OP_SET_BLEND_CONSTANTS:
        case UDR_OP_SET_STENCIL_REF: case UDR_OP_SET_DEPTH_BOUNDS: case UDR_OP_CLEAR_ATTACHMENTS: break;   /* attachments only (the pass barrier) or no memory */
        case UDR_OP_BIND_PIPELINE: if (plen < sizeof(UdrBindPipeline)) return -1; { UdrId id = ((const UdrBindPipeline *)pl)->pipeline; if (id != pipe) { pipe = id; dirty = 1; } } break;
        case UDR_OP_BIND_RESOURCES: { if (plen < sizeof(UdrBindResources)) return -1;
            u32 n = ((const UdrBindResources *)pl)->count; const UdrBinding *b = (const UdrBinding *)(pl + sizeof(UdrBindResources));
            if ((u64)n * sizeof(UdrBinding) + sizeof(UdrBindResources) > plen) return -1;
            for (u32 i = 0; i < n; i++) if (b[i].binding < UDR_MAX_BINDINGS) { bs[b[i].binding] = b[i]; valid |= 1ull << b[i].binding; }
            dirty = 1; break; }
        case UDR_OP_DRAW_INDEXED: { if (plen < sizeof(UdrDrawIndexed)) return -1; const UdrDrawIndexed *d = (const UdrDrawIndexed *)pl;
            Res *ib = res_get(c, d->index_buffer, R_BUFFER); if (ib && sb_conf(c, ib, 0, d->offset, ib->size, lim)) return 1;
            if (dirty) { Res *pp = res_get(c, pipe, R_PIPELINE); if (pp && sb_pipe_conf(c, pp, bs, valid, lim)) return 1; dirty = 0; } break; }
        case UDR_OP_DRAW: if (dirty) { Res *pp = res_get(c, pipe, R_PIPELINE); if (pp && sb_pipe_conf(c, pp, bs, valid, lim)) return 1; dirty = 0; } break;
        default: return -1;
        }
    }
    return -1;
}
/* BEGIN_PASS. need: the old path records a full barrier here (an attachment was written by an earlier pass of this epoch). The
   attachments get a barrier from the stages that touched them since the last full barrier to the attachment stages (src = every
   stage of those accesses, dst = every stage an attachment is loaded / tested / written / stored in); the pass's other accesses
   (scan) must not depend on anything since the last full barrier, else the full barrier is kept. */
static void sb_pass_barrier(UdrCtx *c, const UdrBeginPass *a, int need) {
    if (need) SBN(c, SB_PASS_NEED);
    if (!need && c->sb_seg == c->sb_fseg) return;   /* nothing replaced since the last full barrier: the old path is unchanged here */
    u64 lim = need ? c->sb_seg + 1 : c->sb_seg; u32 src = 0;
    for (u32 i = 0; i < a->ncolor && i < UDR_MAX_TARGETS; i++) { Res *r = res_get(c, a->color[i].image, R_IMAGE); if (r && sb_conf(c, r, 1, 0, ~0ull, lim)) src |= r->sb_stg ? r->sb_stg : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT; }
    if (a->depth.image) { Res *r = res_get(c, a->depth.image, R_IMAGE); if (r && sb_conf(c, r, 1, 0, ~0ull, lim)) src |= r->sb_stg ? r->sb_stg : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT; }
    int sc = sb_pass_scan(c, lim);
    if (sc) { full_barrier(c); c->st.barriers_auto++; SBN(c, need ? (sc < 0 ? SB_PASS_FULL_SCAN : SB_PASS_FULL_CONF) : (sc < 0 ? SB_CU_FULL_SCAN : SB_CU_FULL_CONF)); return; }
    if (src) { VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_MEMORY_WRITE_BIT, SB_ATT_ACCESS};
        vkCmdPipelineBarrier(c->cb, src, SB_ATT_STAGES, 0, 1, &mb, 0, 0, 0, 0); }
    if (need) { c->sb_seg++; SBN(c, src ? SB_PASS_AB : SB_PASS_NONE); } else if (src) SBN(c, SB_CU_AB);
}
static void sb_pass_mark(UdrCtx *c, const UdrBeginPass *a) {   /* the attachments: written (a read-only depth target: read) */
    for (u32 i = 0; i < a->ncolor && i < UDR_MAX_TARGETS; i++) sb_mark(c, res_get(c, a->color[i].image, R_IMAGE), 1, 0, ~0ull, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    if (a->depth.image) sb_mark(c, res_get(c, a->depth.image, R_IMAGE), !a->depth.read_only, 0, ~0ull, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT);
}
/* a transfer outside a pass: s read [slo, shi), d written [dlo, dhi); the old full barrier in front of it when it depends on an access
   the replaced barriers left unordered */
static void sb_xfer(UdrCtx *c, Res *s, u64 slo, u64 shi, Res *d, u64 dlo, u64 dhi) {
    if (!c->sb_on) return;
    if (c->sb_seg != c->sb_fseg && (sb_conf(c, s, 0, slo, shi, c->sb_seg) || sb_conf(c, d, 1, dlo, dhi, c->sb_seg))) { full_barrier(c); c->st.barriers_auto++; SBN(c, SB_CU_OP); }
    sb_mark(c, s, 0, slo, shi, VK_PIPELINE_STAGE_TRANSFER_BIT); sb_mark(c, d, 1, dlo, dhi, VK_PIPELINE_STAGE_TRANSFER_BIT);
}
/* uploads (BUFFER_WRITE / IMAGE_WRITE): before the copy, a barrier only when the destination bytes were touched since the last full
   barrier (src = the stages that touched them, dst = TRANSFER); after a run of uploads, ONE barrier TRANSFER -> ALL_COMMANDS (recorded
   before the next record that is not an upload; the uploads are not tracked: that barrier orders them before everything later). */
static void sb_post_flush(UdrCtx *c) {
    if (!c->sb_post) return;
    c->sb_post = 0; c->sb_np = 0; if (!begin(c)) return;
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, 0, 0, 0); SBN(c, SB_UP_POST);
}
static void sb_up_pre(UdrCtx *c, Res *r, UdrId id, u64 lo, u64 hi) {
    SBN(c, SB_UPLOADS); if (hi <= lo) hi = lo + 1;
    int ov = c->sb_np >= 32; for (u32 i = 0; i < c->sb_np && !ov; i++) if (c->sb_pr[i].id == id && lo < c->sb_pr[i].hi && c->sb_pr[i].lo < hi) ov = 1;
    if (c->sb_post && ov) { sb_post_flush(c); SBN(c, SB_UP_OVL); }   /* an earlier upload of the run wrote these bytes: its closing barrier first */
    if (!c->sb_post) { c->sb_seg++; SBN(c, SB_UP_RUN); }   /* a run starts: it stands where the old path had full barriers */
    if (sb_conf(c, r, 1, lo, hi, c->sb_seg + 1)) { VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
        vkCmdPipelineBarrier(c->cb, r->sb_stg ? r->sb_stg : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, 0, 0, 0); SBN(c, SB_UP_PRE); }
    c->sb_pr[c->sb_np].id = id; c->sb_pr[c->sb_np].lo = lo; c->sb_pr[c->sb_np].hi = hi; c->sb_np++; c->sb_post = 1;
}

/* ---------------------------------------------------------------- creation */
static void init_layout(UdrCtx *c, Res *r) {   /* new images go to GENERAL once */
    if (!begin(c)) return;
    VkImageMemoryBarrier ib = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, 0, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, r->img,
        {r->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS}};
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, 0, 0, 0, 1, &ib);
    if ((c->cfg.flags & UDR_CFG_CLEAR_NEW) && r->fmt < UDR_FMT_COUNT && g_fmt[r->fmt].block <= 1) {   /* w46_m9_18: defined content from the start (block-compressed images cannot be cleared; their uploads cover them) */
        static int said; VkImageSubresourceRange sr = {r->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
        if (r->aspect & VK_IMAGE_ASPECT_COLOR_BIT) { VkClearColorValue z; for (int i = 0; i < 4; i++) z.uint32[i] = 0; vkCmdClearColorImage(c->cb, r->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &sr); }
        else { VkClearDepthStencilValue z = {0.0f, 0}; vkCmdClearDepthStencilImage(c->cb, r->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &sr); }
        sb_mark(c, r, 1, 0, ~0ull, VK_PIPELINE_STAGE_TRANSFER_BIT);   /* w47 SB (off: returns) */
        if (!said) { said = 1; logs(c, "udr: w46 CLEARNEW (--udr-clear-new, dev, w46_m9_18): ACTIVE - new uncompressed images are cleared to zero at creation\n"); } }
}
static int g_stor_ext; unsigned long long udr_stor_ext_n[2];   /* audit w8 STORRT (udr.h) */
void udr_set_stor_ext(int on) { g_stor_ext = on != 0; }
static VkFormat stor_uint_of(u32 bytes) {   /* the unsigned format of a size class (storage support of R32 / R32G32 / R32G32B32A32 is required by Vulkan) */
    switch (bytes) { case 1: return VK_FORMAT_R8_UINT; case 2: return VK_FORMAT_R16_UINT; case 4: return VK_FORMAT_R32_UINT; case 8: return VK_FORMAT_R32G32_UINT; case 16: return VK_FORMAT_R32G32B32A32_UINT; }
    return VK_FORMAT_UNDEFINED;
}
static void op_image_create(UdrCtx *c, const UdrImageCreate *a) {
    if (a->format == UDR_FMT_UNDEFINED || a->format >= UDR_FMT_COUNT || !a->width || !a->height) { fail(c, "IMAGE_CREATE: bad description", 0, a->id); return; }
    Res *r = res_new(c, a->id, R_IMAGE); if (!r) return;
    const FmtInfo *fi = &g_fmt[a->format];
    r->fmt = a->format; r->type = a->type; r->w = a->width; r->h = a->height; r->mips = a->mips ? a->mips : 1; r->usage = a->usage; r->aspect = fi->aspect;
    r->d = a->type == UDR_IMG_3D ? (a->depth_or_layers ? a->depth_or_layers : 1) : 1;
    r->layers = a->type == UDR_IMG_3D ? 1 : (a->depth_or_layers ? a->depth_or_layers : 1);
    if (a->type == UDR_IMG_CUBE && r->layers % 6) { fail(c, "IMAGE_CREATE: cube needs 6n layers", 0, a->id); r->kind = R_NONE; return; }
    VkImageUsageFlags u = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    /* usages the format does not support on this device are dropped (the producer asks for what an image of the game
       may be used as; a use it does not support fails later, where it happens) */
    VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(c->pd, fi->vk, &fp);
    VkFormatFeatureFlags ff = fp.optimalTilingFeatures;
    if ((a->usage & UDR_USE_SAMPLED) && (ff & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) u |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if ((a->usage & UDR_USE_STORAGE) && (ff & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) u |= VK_IMAGE_USAGE_STORAGE_BIT;
    if ((a->usage & UDR_USE_COLOR) && (ff & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) && a->type != UDR_IMG_3D) u |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if ((a->usage & UDR_USE_DEPTH) && (ff & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) u |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (!(ff & VK_FORMAT_FEATURE_TRANSFER_DST_BIT) && !(ff & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) { fail(c, "IMAGE_CREATE: format not supported on this device", 0, a->format); r->kind = R_NONE; return; }
    VkImageCreateFlags xflags = 0;   /* audit w8 STORRT: storage usage through a view of the size class's unsigned format */
    if (g_stor_ext && (a->usage & UDR_USE_STORAGE) && !(u & VK_IMAGE_USAGE_STORAGE_BIT) && fi->block == 1 && fi->aspect == VK_IMAGE_ASPECT_COLOR_BIT && a->type != UDR_IMG_3D) {
        VkFormat sf = stor_uint_of(fi->bytes); VkFormatProperties sp; if (sf) { vkGetPhysicalDeviceFormatProperties(c->pd, sf, &sp);
            if (sp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) { u |= VK_IMAGE_USAGE_STORAGE_BIT; xflags = VK_IMAGE_CREATE_EXTENDED_USAGE_BIT; r->xu = 1; __atomic_add_fetch(&udr_stor_ext_n[0], 1, __ATOMIC_RELAXED); } } }
    r->vku = u;
    r->usage = ((u & VK_IMAGE_USAGE_SAMPLED_BIT) ? UDR_USE_SAMPLED : 0) | ((u & VK_IMAGE_USAGE_STORAGE_BIT) ? UDR_USE_STORAGE : 0) | ((u & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ? UDR_USE_COLOR : 0)
             | ((u & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) ? UDR_USE_DEPTH : 0) | UDR_USE_TRANSFER;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, 0,
        (VkImageCreateFlags)((a->type == UDR_IMG_CUBE ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0) | VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | xflags),
        a->type == UDR_IMG_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D, fi->vk, {r->w, r->h, r->d}, r->mips, r->layers, VK_SAMPLE_COUNT_1_BIT,
        VK_IMAGE_TILING_OPTIMAL, u, VK_SHARING_MODE_EXCLUSIVE, 0, 0, VK_IMAGE_LAYOUT_UNDEFINED};
    VkResult vr = vkCreateImage(c->dev, &ci, 0, &r->img);
    if (vr) { fail(c, "vkCreateImage", vr, a->id); r->kind = R_NONE; return; }
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(c->dev, r->img, &mr);
    if (mr.size >= (c->cfg.log_image_mb ? (u64)c->cfg.log_image_mb << 20 : (64ull << 20))) {   /* large images are worth knowing about (device memory diagnostics) */
        char t[160]; Str q = {t, 0, sizeof t}; s_put(&q, "udr: large image "); s_dec(&q, a->id); s_put(&q, ": "); s_dec(&q, r->w); s_put(&q, "x"); s_dec(&q, r->h);
        s_put(&q, "x"); s_dec(&q, r->d); s_put(&q, " layers "); s_dec(&q, r->layers); s_put(&q, " mips "); s_dec(&q, r->mips); s_put(&q, " format "); s_dec(&q, a->format);
        s_put(&q, ": "); s_dec(&q, mr.size >> 20); s_put(&q, " MB\n"); logs(c, t);
    }
    VkDeviceMemory pm; u64 po;
    if (!pool_alloc(c, &mr, &pm, &po, r, 0)) { fail(c, "image memory", 0, a->id); vkDestroyImage(c->dev, r->img, 0); r->kind = R_NONE; return; }
    vkBindImageMemory(c->dev, r->img, pm, po);
    init_layout(c, r);
}
/* ---------------------------------------------------------------- w47 HOSTIMPORT (UDR_CFG_HOSTIMPORT, dev EXPERIMENT, default off)
   Game memory as Vulkan buffers (VK_EXT_external_memory_host): the GPU reads the bytes where the game keeps them. Native Vulkan only
   (the import path of the earlier renderer's e6_vk.c vk_import_one_, without anything else from it). Capabilities are read at run time:
   extension, minImportedHostPointerAlignment, the memory types the driver allows for each pointer (HOST_COHERENT preferred; a
   non-coherent type is counted). Anything that does not qualify is refused and the caller keeps its copy path. */
static void hi_setup(UdrCtx *c) {
    c->hi_gpp = (PFN_vkGetMemoryHostPointerPropertiesEXT)vkGetDeviceProcAddr(c->dev, "vkGetMemoryHostPointerPropertiesEXT");
    PFN_vkGetPhysicalDeviceProperties2 gp = vkGetInstanceProcAddr ? (PFN_vkGetPhysicalDeviceProperties2)vkGetInstanceProcAddr(c->inst, "vkGetPhysicalDeviceProperties2") : 0;
    if (!c->hi_gpp || !gp) { c->hi_why = "vkGetMemoryHostPointerPropertiesEXT / vkGetPhysicalDeviceProperties2 not found"; return; }
    VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT, 0};
    VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &hp}; gp(c->pd, &p2);
    c->hi_align = hp.minImportedHostPointerAlignment; c->hi_ubo_align = p2.properties.limits.minUniformBufferOffsetAlignment;
    c->hi_ssbo_align = p2.properties.limits.minStorageBufferOffsetAlignment; c->hi_ubo_range = p2.properties.limits.maxUniformBufferRange;
    if (!c->hi_align || (c->hi_align & (c->hi_align - 1))) { c->hi_why = "bad minImportedHostPointerAlignment"; return; }
    c->hi_tab = (UdrHi *)c->h.alloc((u64)UDR_HI_N * sizeof(UdrHi)); if (!c->hi_tab) { c->hi_why = "out of memory"; return; }
    m_zero(c->hi_tab, (u64)UDR_HI_N * sizeof(UdrHi)); c->hi_ok = 1; c->hi_why = 0;
}
int udr_host_import_caps(const UdrCtx *c, udr_u64 *align, udr_u64 *ubo_align, udr_u64 *ssbo_align, udr_u64 *ubo_range, const char **why) {
    *align = c ? c->hi_align : 0; *ubo_align = c ? c->hi_ubo_align : 0; *ssbo_align = c ? c->hi_ssbo_align : 0; *ubo_range = c ? c->hi_ubo_range : 0;
    *why = !c ? "no renderer" : c->hi_ok ? 0 : c->hi_why ? c->hi_why : "not requested"; return c && c->hi_ok;
}
int udr_host_import(UdrCtx *c, udr_u64 lo, udr_u64 size, udr_u32 *tok, const char **why) {   /* any thread (device-level calls only; no udr state but the table) */
    *tok = 0; if (!c || !c->hi_ok) { *why = "not available"; return 0; }
    if ((lo | size) & (c->hi_align - 1) || !size) { *why = "not aligned for host import"; __atomic_add_fetch(&c->hi_fail, 1, __ATOMIC_RELAXED); return 0; }
    if (__atomic_load_n(&c->hi_n, __ATOMIC_ACQUIRE) >= UDR_HI_N - 1) { *why = "import table full"; __atomic_add_fetch(&c->hi_fail, 1, __ATOMIC_RELAXED); return 0; }
    VkMemoryHostPointerPropertiesEXT hpp = {VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT, 0};
    if (c->hi_gpp(c->dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, (void *)lo, &hpp) || !hpp.memoryTypeBits) { *why = "pointer not importable"; __atomic_add_fetch(&c->hi_fail, 1, __ATOMIC_RELAXED); return 0; }
    VkExternalMemoryBufferCreateInfo ebi = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, 0, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &ebi, 0, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, 0};
    VkBuffer b; if (vkCreateBuffer(c->dev, &bci, 0, &b)) { *why = "buffer create failed"; __atomic_add_fetch(&c->hi_fail, 1, __ATOMIC_RELAXED); return 0; }
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(c->dev, b, &mr);
    u32 bits = hpp.memoryTypeBits & mr.memoryTypeBits; int mt = mem_type(c, bits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mt < 0) { mt = 0; while (mt < 32 && !(bits & (1u << mt))) mt++; if (mt >= 32) { vkDestroyBuffer(c->dev, b, 0); *why = "no memory type for this pointer"; __atomic_add_fetch(&c->hi_fail, 1, __ATOMIC_RELAXED); return 0; }
        __atomic_add_fetch(&c->hi_noncoh, 1, __ATOMIC_RELAXED); }   /* (counted: a non-coherent type would need flushes the game never makes; reported) */
    VkImportMemoryHostPointerInfoEXT imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, 0, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, (void *)lo};
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, size, (u32)mt};
    VkDeviceMemory m; if (vkAllocateMemory(c->dev, &mai, 0, &m)) { vkDestroyBuffer(c->dev, b, 0); *why = "import refused by the driver"; __atomic_add_fetch(&c->hi_fail, 1, __ATOMIC_RELAXED); return 0; }
    if (vkBindBufferMemory(c->dev, b, m, 0)) { vkFreeMemory(c->dev, m, 0); vkDestroyBuffer(c->dev, b, 0); *why = "bind failed"; __atomic_add_fetch(&c->hi_fail, 1, __ATOMIC_RELAXED); return 0; }
    u32 k = __atomic_add_fetch(&c->hi_n, 1, __ATOMIC_ACQ_REL);   /* (k >= 1; the check above leaves room for concurrent callers: UDR_HI_N >> the game's 4096 ranges) */
    if (k >= UDR_HI_N) { vkFreeMemory(c->dev, m, 0); vkDestroyBuffer(c->dev, b, 0); *why = "import table full"; __atomic_add_fetch(&c->hi_fail, 1, __ATOMIC_RELAXED); return 0; }
    UdrHi *e = &c->hi_tab[k]; e->b = b; e->m = m; e->lo = lo; e->size = size; __atomic_add_fetch(&c->hi_bytes, size, __ATOMIC_RELAXED);
    { u64 live = c->hi_bytes - c->hi_rel_bytes; if (live > c->hi_peak) c->hi_peak = live; }   /* (callers are serialised by the game's registry lock; diagnostic) */
    *tok = k; *why = 0; return 1;
}
void udr_host_import_stats(const UdrCtx *c, udr_u64 *o) { o[0] = c ? c->hi_n : 0; o[1] = c ? c->hi_bytes : 0; o[2] = c ? c->hi_fail : 0; o[3] = c ? c->hi_noncoh : 0;
    o[4] = c ? c->hi_rel : 0; o[5] = c ? c->hi_rel_bytes : 0; o[6] = c ? c->hi_peak : 0; }
static void op_buffer_adopt(UdrCtx *c, const UdrBufferAdopt *a) {   /* backend thread: the imported buffer becomes resource a->id (its memory stays in the table) */
    if (!c->hi_ok || !a->tok || a->tok > c->hi_n || a->tok >= UDR_HI_N || !c->hi_tab[a->tok].b) { fail(c, "BUFFER_ADOPT: unknown import", 0, a->id); return; }
    Res *r = res_new(c, a->id, R_BUFFER); if (!r) return;
    UdrHi *e = &c->hi_tab[a->tok]; r->buf = e->b; r->size = e->size; __atomic_store_n(&e->adopted, 1, __ATOMIC_RELEASE);
}
/* n615: bind device memory to [off, off + bytes) of a sparse buffer. Backend thread (it owns the queue); waited on, so every later
   submission sees the pages. A refusal is not an error: udr_sparse_bytes does not advance and the runtime keeps its old size. */
static void op_buffer_commit(UdrCtx *c, u32 id, u64 off, u64 bytes) {
    Res *r = res_get(c, id, R_BUFFER); if (!r || !c->sparse_ok || !bytes || c->sparse_n >= 128) return;
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(c->dev, r->buf, &mr);
    u64 al = mr.alignment ? mr.alignment : 65536, lo = off / al * al, hi = (off + bytes + al - 1) / al * al; if (hi > mr.size) hi = mr.size; if (hi <= lo) return;
    int t = -1; for (u32 i = 0; i < c->mp.memoryTypeCount; i++) if ((mr.memoryTypeBits >> i & 1) && (c->mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) { t = (int)i; break; }
    if (t < 0) return;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, hi - lo, (u32)t}; VkDeviceMemory m = 0;
    int full = c->sim_limit && c->st.sim_used + (hi - lo) > c->sim_limit;
    if (full || vkAllocateMemory(c->dev, &ai, 0, &m)) {   /* n641: device-local memory refused it -> system memory (as n295 MEMFALL): correct, slower */
        int ts = mem_type_sys(c, mr.memoryTypeBits); if (ts >= 0) ai.memoryTypeIndex = (u32)ts;
        if (ts < 0 || vkAllocateMemory(c->dev, &ai, 0, &m)) { logs(c, "udr: n615 sparse commit refused (device-local and system memory)\n"); return; }
        logs(c, "udr: n641 sparse commit placed in system memory\n"); }
    VkSparseMemoryBind sb = {lo, hi - lo, m, 0, 0}; VkSparseBufferMemoryBindInfo bi = {r->buf, 1, &sb};
    VkBindSparseInfo si = {VK_STRUCTURE_TYPE_BIND_SPARSE_INFO, 0, 0, 0, 1, &bi, 0, 0, 0, 0, 0, 0};
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, 0, 0}; VkFence f = 0;
    if (vkCreateFence(c->dev, &fi, 0, &f)) { vkFreeMemory(c->dev, m, 0); return; }
    VkResult vr = vkQueueBindSparse(c->q, 1, &si, f); if (!vr) vr = vkWaitForFences(c->dev, 1, &f, VK_TRUE, ~0ull);
    vkDestroyFence(c->dev, f, 0);
    if (vr) { fail(c, "vkQueueBindSparse", vr, id); return; }
    c->sparse_mem[c->sparse_n++] = m; __atomic_add_fetch(&c->sparse_bytes, bytes, __ATOMIC_RELEASE);
}
int udr_sparse_ok(const UdrCtx *c) { return c && c->sparse_ok; }
udr_u64 udr_sparse_bytes(const UdrCtx *c) { return c ? __atomic_load_n(&c->sparse_bytes, __ATOMIC_ACQUIRE) : 0; }
static void op_buffer_create(UdrCtx *c, const UdrBufferCreate *a) {
    if (a->usage & 64) { op_buffer_commit(c, a->id, (u64)(a->usage >> 16) << 20, a->size); return; }   /* n615 GROW: offset in MB in the high bits */
    if (!a->size) { fail(c, "BUFFER_CREATE: size 0", 0, a->id); return; }
    Res *r = res_new(c, a->id, R_BUFFER); if (!r) return;
    r->size = a->size;
    VkBufferUsageFlags u = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (a->usage & UDR_BUF_STORAGE) u |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (a->usage & UDR_BUF_UNIFORM) u |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (a->usage & UDR_BUF_INDEX) u |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, (a->size + 3) & ~3ull, u, VK_SHARING_MODE_EXCLUSIVE, 0, 0};
    if (c->ce_on) { bci.sharingMode = VK_SHARING_MODE_CONCURRENT; bci.queueFamilyIndexCount = 2; bci.pQueueFamilyIndices = c->qf2; }   /* n269 COPYENG */
    if ((a->usage & 32) && c->sparse_ok) bci.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT;   /* n615 SPARSE */
    VkResult vr = vkCreateBuffer(c->dev, &bci, 0, &r->buf); if (vr) { fail(c, "vkCreateBuffer", vr, a->id); r->kind = R_NONE; return; }
    if (bci.flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT) return;   /* memory comes with the GROW records */
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(c->dev, r->buf, &mr);
    VkDeviceMemory pm; u64 po;
    if (!pool_alloc(c, &mr, &pm, &po, r, (a->usage & UDR_BUF_SYSPREF) != 0)) { fail(c, "buffer memory", 0, a->id); vkDestroyBuffer(c->dev, r->buf, 0); r->kind = R_NONE; return; }
    vkBindBufferMemory(c->dev, r->buf, pm, po);
}
static const VkFilter k_filter[] = {VK_FILTER_NEAREST, VK_FILTER_LINEAR};
static const VkSamplerAddressMode k_addr[] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE /* mirror-once needs an extension: approximated */};
static const VkBorderColor k_border[] = {VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK, VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK, VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE};
static const VkCompareOp k_cmp[] = {VK_COMPARE_OP_NEVER, VK_COMPARE_OP_LESS, VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_GREATER,
    VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_ALWAYS};
static void op_sampler_create(UdrCtx *c, const UdrSamplerCreate *a) {
    Res *r = res_new(c, a->id, R_SAMPLER); if (!r) return;
    /* anisotropic filtering as the IR asks for it (max_aniso > 1), when the device has the feature (E6 vk_sampler:
       anisotropyEnable when V.aniso_ok). It was ignored here until 19 October: every texture of the G-buffer differed
       slightly from E6 at oblique angles. */
    float an = (float)a->max_aniso; if (an > c->max_aniso) an = c->max_aniso;
    int use_an = c->aniso && !(c->cfg.flags & UDR_CFG_NO_ANISO) && a->max_aniso > 1 && an > 1.0f;
    VkSamplerCreateInfo ci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, 0, 0, k_filter[a->mag & 1], k_filter[a->min & 1],
        (a->mip & 1) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
        k_addr[a->addr_u % 5], k_addr[a->addr_v % 5], k_addr[a->addr_w % 5], a->lod_bias, use_an ? VK_TRUE : VK_FALSE, use_an ? an : 1.0f,
        a->compare ? VK_TRUE : VK_FALSE, a->compare ? k_cmp[(a->compare - 1) & 7] : VK_COMPARE_OP_NEVER, a->min_lod, a->max_lod, k_border[a->border % 3], VK_FALSE};
    VkResult vr = vkCreateSampler(c->dev, &ci, 0, &r->smp); if (vr) { fail(c, "vkCreateSampler", vr, a->id); r->kind = R_NONE; }
}
/* w46_m9_27 R37 / R34 (--udr-ps-outmask, dev, default off): see udr.h */
static int g_psom; static u64 g_psom_n[3];
static int g_blendfmt; unsigned long long udr_blendfmt_n[2];   /* audit w8 BLENDFMT (udr.h) */
void udr_set_blendfmt(int on) { g_blendfmt = on != 0; }
void udr_set_ps_outmask(int on) { g_psom = on < 0 ? 0 : on > 3 ? 1 : on; }   /* w46_m9_29: 1 every pipeline; 2 only pipelines with no empty colour slot; 3 only pipelines with an empty colour slot (the list-technique passes) */
void udr_ps_outmask_counts(udr_u64 out[3]) { for (int i = 0; i < 3; i++) out[i] = __atomic_load_n(&g_psom_n[i], __ATOMIC_RELAXED); }
/* the Output variables of a SPIR-V module that carry a Location < 8, as a bit mask; 0xFF (no restriction) when the module cannot be read
   with certainty (malformed, or more Location decorations than the table holds) */
static u32 spv_out_mask(const u32 *w, u32 n) {
    enum { NL_ = 160 }; u32 id[NL_], loc[NL_], nl = 0, m = 0;
    if (!w || n < 5 || w[0] != 0x07230203) return 0xFF;
    for (u32 i = 5; i < n; ) { u32 wc = w[i] >> 16, op = w[i] & 0xFFFF; if (!wc || i + wc > n) return 0xFF;
        if (op == 71 && wc >= 4 && w[i + 2] == 30) { if (nl >= NL_) return 0xFF; id[nl] = w[i + 1]; loc[nl++] = w[i + 3]; }   /* OpDecorate <id> Location <n> */
        i += wc; }
    for (u32 i = 5; i < n; ) { u32 wc = w[i] >> 16, op = w[i] & 0xFFFF;
        if (op == 59 && wc >= 4 && w[i + 3] == 3) for (u32 k = 0; k < nl; k++) if (id[k] == w[i + 2] && loc[k] < 8) m |= 1u << loc[k];   /* OpVariable, storage class Output */
        i += wc; }
    return m;
}
/* REGRESSION GUARD PERF-IRPREP (n661, user 27 Dec: 15-20 s freeze): compute, tessellation and geometry pipelines arrive in the IR stream and are
   compiled by the executing thread the first time the game uses them (measured, driver-cold: 6.5 s, 5.3 s and 3.2 s stalls). Each one that
   is created is handed to the runtime as a self-contained record (state + SPIR-V), which keeps it in the player's cache folder and builds
   it again during preparation (udr_ir_build). The records hold translated game shaders: local only, never distributed. */
#define UDR_IRREC_MAGIC 0x31505249u   /* "IRP1" */
typedef struct { u32 magic, bytes, flags, patch_cp, gs_verts, gs_comps, nw[5], pad; UdrPipelineCreate a; } UdrIrRec;   /* words follow: vs, ps, cs, tcs | gs, tes */
static void (*g_ir_record)(const void *, udr_u64);
void udr_set_ir_record(void (*cb)(const void *, udr_u64)) { g_ir_record = cb; }
static void op_shader_create(UdrCtx *c, const UdrShaderCreate *a, const u32 *words, u64 avail) {
    if (!a->nwords || (u64)a->nwords * 4 > avail || words[0] != 0x07230203) { fail(c, "SHADER_CREATE: not SPIR-V", 0, a->id); return; }
    Res *r = res_new(c, a->id, R_SHADER); if (!r) return;
    r->stage = a->stage; r->omask = g_psom ? spv_out_mask(words, a->nwords) : 0xFF;   /* w46_m9_27 */
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, (u64)a->nwords * 4, words};
    VkResult vr = vkCreateShaderModule(c->dev, &ci, 0, &r->mod); if (vr) { fail(c, "vkCreateShaderModule", vr, a->id); r->kind = R_NONE; return; }
    if (g_ir_record && (r->spv = (u32 *)c->h.alloc((u64)a->nwords * 4))) { m_copy(r->spv, words, (u64)a->nwords * 4); r->nspv = a->nwords; }   /* n661 */
}
static const VkDescriptorType k_desc[] = {VK_DESCRIPTOR_TYPE_MAX_ENUM, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,
    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
static const VkPrimitiveTopology k_topo[] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN,
    VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_PATCH_LIST};   /* w60_190: PATCHES */
static const VkBlendFactor k_bf[] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
    VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
    VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
    VK_BLEND_FACTOR_SRC_ALPHA_SATURATE, VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA};
static const VkBlendOp k_bo[] = {VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX};
static const VkStencilOp k_so[] = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_INCREMENT_AND_CLAMP,
    VK_STENCIL_OP_DECREMENT_AND_CLAMP, VK_STENCIL_OP_INVERT, VK_STENCIL_OP_INCREMENT_AND_WRAP, VK_STENCIL_OP_DECREMENT_AND_WRAP};
static VkStencilOpState stencil_face(const UdrStencilFace *f) {
    VkStencilOpState s = {k_so[f->fail & 7], k_so[f->pass & 7], k_so[f->depth_fail & 7], k_cmp[f->compare & 7], f->read_mask, f->write_mask, 0};
    return s;
}
static VkShaderStageFlags stage_bits(u32 stages) {
    VkShaderStageFlags f = 0;
    if (stages & (1u << UDR_STAGE_VS)) f |= VK_SHADER_STAGE_VERTEX_BIT;
    if (stages & (1u << UDR_STAGE_PS)) f |= VK_SHADER_STAGE_FRAGMENT_BIT;
    if (stages & (1u << UDR_STAGE_CS)) f |= VK_SHADER_STAGE_COMPUTE_BIT;
    if (stages & (1u << UDR_STAGE_TCS)) f |= VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
    if (stages & (1u << UDR_STAGE_TES)) f |= VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
    if (stages & (1u << UDR_STAGE_GS)) f |= VK_SHADER_STAGE_GEOMETRY_BIT;
    return f ? f : VK_SHADER_STAGE_ALL;
}
/* the graphics pipeline of a description (shared by op_pipeline_create and the NGF pipeline service; thread-safe: it touches no context state;
   the vertex data is fetched by the shaders, so there is no vertex-input state) */
/* w60_190: tcs_mod / tes_mod / patch_cp (0: none) add the native tessellation stages (UDR_OP_PIPELINE_CREATE_TESS) */
/* REGRESSION GUARD PERF-IRCACHE (n652): pipelines made from the IR stream (compute, tessellation, geometry) were created without any
   pipeline cache: compiled again in every launch, during play. They use the runtime's persistent cache. */
static VkPipelineCache g_ir_pcache;
void udr_set_ir_pcache(UdrCtx *c, void *pc) { (void)c; g_ir_pcache = (VkPipelineCache)(udr_u64)pc; }
static VkResult build_gfx(const UdrCtx *c, const UdrPipelineCreate *a, VkShaderModule vs_mod, VkShaderModule ps_mod, VkShaderModule tcs_mod, VkShaderModule tes_mod, u32 patch_cp, VkShaderModule gs_mod,
    VkPipelineLayout layout, VkPipelineCache pcache, VkPipeline *out, u32 pomask) {   /* w46_m9_27: pomask = the fragment shader's output locations */
    int tess = tcs_mod && tes_mod; u32 psom_masked = 0;
    VkPipelineShaderStageCreateInfo st[5] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_VERTEX_BIT, vs_mod, "main", 0},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_FRAGMENT_BIT, ps_mod, "main", 0}};
    u32 nst = ps_mod ? 2u : 1u;
    if (tess) {
        VkPipelineShaderStageCreateInfo t0 = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, tcs_mod, "main", 0};
        VkPipelineShaderStageCreateInfo t1 = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, tes_mod, "main", 0};
        st[nst++] = t0; st[nst++] = t1;
    }
    if (gs_mod) { VkPipelineShaderStageCreateInfo g0 = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_GEOMETRY_BIT, gs_mod, "main", 0}; st[nst++] = g0; }   /* w60_214 */
    VkPipelineTessellationDomainOriginStateCreateInfo tdo = {VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_DOMAIN_ORIGIN_STATE_CREATE_INFO, 0, VK_TESSELLATION_DOMAIN_ORIGIN_UPPER_LEFT};
    VkPipelineTessellationStateCreateInfo ts = {VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO, &tdo, 0, patch_cp};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, 0, 0, 0, 0, 0, 0};   /* vertex data is fetched by the shaders */
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, 0, 0, tess ? VK_PRIMITIVE_TOPOLOGY_PATCH_LIST : k_topo[a->topology % 6],
        (!tess && a->primitive_restart) ? VK_TRUE : VK_FALSE};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, 0, 0, 1, 0, 1, 0};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, 0, 0, (a->depth_clamp && c->depth_clamp_ok) ? VK_TRUE : VK_FALSE, VK_FALSE,
        VK_POLYGON_MODE_FILL, a->cull == UDR_CULL_FRONT ? VK_CULL_MODE_FRONT_BIT : a->cull == UDR_CULL_BACK ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE,
        a->front_ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE, (a->depth_bias & 1) ? VK_TRUE : VK_FALSE,
        a->bias_constant, c->bias_clamp_ok ? a->bias_clamp : 0.0f, a->bias_slope, 1.0f};   /* (no clamp without the feature) */
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, 0, 0, VK_SAMPLE_COUNT_1_BIT, VK_FALSE, 1.0f, 0, VK_FALSE, VK_FALSE};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, 0, 0, a->depth_test ? VK_TRUE : VK_FALSE,
        a->depth_write ? VK_TRUE : VK_FALSE, k_cmp[a->depth_compare & 7], ((a->depth_bias & 2) && c->depth_bounds_ok) ? VK_TRUE : VK_FALSE, a->stencil_test ? VK_TRUE : VK_FALSE,
        stencil_face(&a->stencil_front), stencil_face(&a->stencil_back), 0.0f, 1.0f};
    VkPipelineColorBlendAttachmentState cba[UDR_MAX_TARGETS];
    VkFormat cf[UDR_MAX_TARGETS];
    int psom_gap = 0; for (u32 i = 0; i < a->ncolor; i++) if (a->color_format[i] == UDR_FMT_UNDEFINED) psom_gap = 1;   /* w46_m9_29: an empty colour slot (the game writes only some of its bound targets) */
    for (u32 i = 0; i < a->ncolor; i++) {
        const UdrBlend *b = &a->blend[i];
        VkPipelineColorBlendAttachmentState s = {b->enable ? VK_TRUE : VK_FALSE, k_bf[b->src_color % 15], k_bf[b->dst_color % 15], k_bo[b->op_color % 5],
            k_bf[b->src_alpha % 15], k_bf[b->dst_alpha % 15], k_bo[b->op_alpha % 5], b->write_mask & 15};
        if (a->color_format[i] == UDR_FMT_UNDEFINED) { s.blendEnable = VK_FALSE; s.colorWriteMask = 0; }   /* unused slot */
        if (s.blendEnable && a->color_format[i] < UDR_FMT_COUNT) { VkFormatProperties bp; vkGetPhysicalDeviceFormatProperties(c->pd, g_fmt[a->color_format[i]].vk, &bp);   /* audit w8 BLENDFMT */
            if (!(bp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)) { __atomic_add_fetch(&udr_blendfmt_n[0], 1, __ATOMIC_RELAXED);
                if (g_blendfmt) { s.blendEnable = VK_FALSE; __atomic_add_fetch(&udr_blendfmt_n[1], 1, __ATOMIC_RELAXED); } } }   /* the PS4 CB bypasses blending for these (integer) formats; Vulkan forbids blendEnable there (VUID-VkGraphicsPipelineCreateInfo-renderPass-06041) */
        if (g_psom && ps_mod && s.colorWriteMask && !((pomask >> i) & 1) && (g_psom == 1 || (g_psom == 2) == !psom_gap)) { s.colorWriteMask = 0; psom_masked++; }   /* w46_m9_27 (--udr-ps-outmask, dev, OFF): the shader has no output for this attachment */
        cba[i] = s;
        cf[i] = a->color_format[i] < UDR_FMT_COUNT ? g_fmt[a->color_format[i]].vk : VK_FORMAT_UNDEFINED;
    }
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, 0, 0, VK_FALSE, VK_LOGIC_OP_COPY, a->ncolor, cba, {0, 0, 0, 0}};
    if (g_psom && ps_mod) { __atomic_add_fetch(&g_psom_n[0], 1, __ATOMIC_RELAXED); if (psom_masked) { __atomic_add_fetch(&g_psom_n[1], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_psom_n[2], psom_masked, __ATOMIC_RELAXED); } }   /* w46_m9_27 */
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_DEPTH_BOUNDS};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, 0, 0, ((a->depth_bias & 2) && c->depth_bounds_ok) ? 5u : 4u, dyn};
    VkFormat dfmt = a->depth_format < UDR_FMT_COUNT ? g_fmt[a->depth_format].vk : VK_FORMAT_UNDEFINED;
    VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, 0, 0, a->ncolor, cf, dfmt,
        (a->depth_format == UDR_FMT_D32_FLOAT_S8_UINT || a->depth_format == UDR_FMT_D16_UNORM_S8_UINT) ? dfmt : VK_FORMAT_UNDEFINED};
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rci, 0, nst, st, &vi, &ia, tess ? &ts : 0, &vp, &rs, &ms, &ds, &cb, &dy,
        layout, 0, 0, 0, -1};
    return vkCreateGraphicsPipelines(c->dev, pcache, 1, &ci, 0, out);
}
static VkResult ir_layout(const UdrCtx *c, const UdrPipelineCreate *a, int compute, int allg, VkDescriptorSetLayout *dsl, VkPipelineLayout *layout, const char **what) {
    VkDescriptorSetLayoutBinding lb[UDR_MAX_BINDINGS];
    for (u32 i = 0; i < a->nbind; i++) {
        if (a->bind[i].type < 1 || a->bind[i].type > 6) { *what = "PIPELINE_CREATE: bad binding type"; return 0; }
        VkDescriptorSetLayoutBinding b = {a->bind[i].binding, k_desc[a->bind[i].type], 1, compute ? VK_SHADER_STAGE_COMPUTE_BIT : allg ? VK_SHADER_STAGE_ALL_GRAPHICS : stage_bits(a->bind[i].stages), 0};
        lb[i] = b;
    }
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, 0, 0, a->nbind, lb};
    VkResult vr = vkCreateDescriptorSetLayout(c->dev, &dl, 0, dsl); if (vr) { *what = "vkCreateDescriptorSetLayout"; return vr; }
    VkPushConstantRange pr = {compute ? VK_SHADER_STAGE_COMPUTE_BIT : allg ? VK_SHADER_STAGE_ALL_GRAPHICS : (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT), 0, a->push_bytes};
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 1, dsl, a->push_bytes ? 1u : 0u, &pr};
    if ((vr = vkCreatePipelineLayout(c->dev, &pl, 0, layout))) { *what = "vkCreatePipelineLayout"; return vr; }
    return VK_SUCCESS;
}
/* n661 IRPREP: the record of a pipeline just created (the unused parts of the description zeroed, ids zeroed: one record per content) */
static void ir_record(const UdrCtx *c, const UdrPipelineCreate *a, u32 patch_cp, const UdrPipelineCreateGs *g, u32 *const *w, const u32 *nw) {
    u64 n = sizeof(UdrIrRec); for (int k = 0; k < 5; k++) n += (u64)nw[k] * 4;
    u8 *m = (u8 *)c->h.alloc(n); if (!m) return;
    UdrIrRec *h = (UdrIrRec *)m; { u8 *z = m; for (u64 i = 0; i < sizeof *h; i++) z[i] = 0; }
    h->magic = UDR_IRREC_MAGIC; h->bytes = (u32)n; h->flags = (patch_cp ? 1u : 0u) | (g ? 2u : 0u); h->patch_cp = patch_cp; if (g) { h->gs_verts = g->out_vertices; h->gs_comps = g->out_comps; }
    m_copy(&h->a, a, sizeof *a); h->a.id = 0; h->a.vs = 0; h->a.ps = 0; h->a.cs = 0;
    for (u32 i = a->nbind; i < UDR_MAX_BINDINGS; i++) { u8 *z = (u8 *)&h->a.bind[i]; for (u64 j = 0; j < sizeof h->a.bind[i]; j++) z[j] = 0; }
    for (u32 i = a->ncolor; i < UDR_MAX_TARGETS; i++) { h->a.color_format[i] = 0; u8 *z = (u8 *)&h->a.blend[i]; for (u64 j = 0; j < sizeof h->a.blend[i]; j++) z[j] = 0; }
    u8 *o = m + sizeof *h; for (int k = 0; k < 5; k++) { h->nw[k] = nw[k]; if (nw[k]) { m_copy(o, w[k], (u64)nw[k] * 4); o += (u64)nw[k] * 4; } }
    g_ir_record(m, n); c->h.free(m);
}
/* n661 IRPREP: build one recorded pipeline and free it again - the driver's caches (ours and the vendor's) keep the result, so the
   creation during play is a cache hit. Thread-safe (no context state). 1 = built, 0 = the record is not usable here, -1 = the driver refused. */
int udr_ir_build(UdrCtx *c, const void *rec, udr_u64 n) {
    const UdrIrRec *h = (const UdrIrRec *)rec;
    if (!c || c->lost || n < sizeof *h || h->magic != UDR_IRREC_MAGIC || h->bytes != n) return 0;
    const UdrPipelineCreate *a = &h->a; u64 need = sizeof *h; for (int k = 0; k < 5; k++) need += (u64)h->nw[k] * 4;
    if (need != n || a->nbind > UDR_MAX_BINDINGS || a->ncolor > UDR_MAX_TARGETS || a->push_bytes > 128 || (a->push_bytes & 3) || a->topology > UDR_TOPO_PATCHES) return 0;
    int compute = h->nw[2] != 0, tess = (h->flags & 1) != 0, geo = (h->flags & 2) != 0;
    if ((tess && (!c->tess_ok || !h->nw[3] || !h->nw[4])) || (geo && (!c->gs_ok || !h->nw[3])) || (!compute && !h->nw[0])) return 0;
    VkShaderModule m[5] = {0, 0, 0, 0, 0}; const u32 *w = (const u32 *)((const u8 *)rec + sizeof *h), *ps = 0; u32 nps = 0; int res = 1;
    for (int k = 0; k < 5 && res == 1; k++) { if (!h->nw[k]) continue; if (w[0] != 0x07230203) { res = 0; break; }
        if (k == 1) { ps = w; nps = h->nw[k]; }
        VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, (u64)h->nw[k] * 4, w}; if (vkCreateShaderModule(c->dev, &ci, 0, &m[k])) res = -1; w += h->nw[k]; }
    VkDescriptorSetLayout dsl = 0; VkPipelineLayout layout = 0; VkPipeline pipe = 0; const char *what = 0;
    if (res == 1) { ir_layout(c, a, compute, tess || geo, &dsl, &layout, &what); if (what) res = -1; }
    if (res == 1) {
        VkResult vr;
        if (compute) { VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, 0, 0,
                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_COMPUTE_BIT, m[2], "main", 0}, layout, 0, -1};
            vr = vkCreateComputePipelines(c->dev, g_ir_pcache, 1, &ci, 0, &pipe); }
        else vr = build_gfx(c, a, m[0], m[1], tess ? m[3] : 0, tess ? m[4] : 0, tess ? h->patch_cp : 0, geo ? m[3] : 0, layout, g_ir_pcache, &pipe, g_psom && ps ? spv_out_mask(ps, nps) : 0xFF);
        if (vr) res = -1;
    }
    if (pipe) vkDestroyPipeline(c->dev, pipe, 0);
    if (layout) vkDestroyPipelineLayout(c->dev, layout, 0);
    if (dsl) vkDestroyDescriptorSetLayout(c->dev, dsl, 0);
    for (int k = 0; k < 5; k++) if (m[k]) vkDestroyShaderModule(c->dev, m[k], 0);
    return res;
}
static void op_pipeline_create(UdrCtx *c, const UdrPipelineCreate *a, const UdrPipelineCreateTess *t, const UdrPipelineCreateGs *g) {
    if (c->lost) return;   /* device lost: no pipeline builds */
    int compute = a->cs != 0;
    /* w60_190 native tessellation: both stages, the patch topology and the device feature, or a reported failure (never a
       pipeline that silently drops the geometry) */
    VkShaderModule tcs_mod = 0, tes_mod = 0; u32 patch_cp = 0;
    if (t) {
        if (!c->tess_ok) { fail(c, "PIPELINE_CREATE_TESS: the device has no tessellationShader feature", 0, a->id); return; }
        Res *tc = res_get(c, t->tcs, R_SHADER), *te = res_get(c, t->tes, R_SHADER);
        if (compute || !tc || !te || a->topology != UDR_TOPO_PATCHES || !t->patch_cp || t->patch_cp > 32) { fail(c, "PIPELINE_CREATE_TESS: bad shaders or patch size", 0, a->id); return; }
        tcs_mod = tc->mod; tes_mod = te->mod; patch_cp = t->patch_cp;
    } else if (a->topology == UDR_TOPO_PATCHES) { fail(c, "PIPELINE_CREATE: patches need UDR_OP_PIPELINE_CREATE_TESS", 0, a->id); return; }
    VkShaderModule gs_mod = 0;   /* w60_214 native geometry stage: the feature and the limits, or a reported failure */
    if (g) {
        if (!c->gs_ok) { fail(c, "PIPELINE_CREATE_GS: the device has no geometryShader feature", 0, a->id); return; }
        Res *gr = res_get(c, g->gs, R_SHADER);
        if (compute || t || !gr || !g->out_vertices || g->out_vertices > c->gs_maxv || g->out_comps > c->gs_maxc || g->out_vertices * g->out_comps > c->gs_maxtot) { fail(c, "PIPELINE_CREATE_GS: bad shader or over the device limits", 0, a->id); return; }
        gs_mod = gr->mod; }
    Res *vs = compute ? 0 : res_get(c, a->vs, R_SHADER), *ps = (!compute && a->ps) ? res_get(c, a->ps, R_SHADER) : 0, *cs = compute ? res_get(c, a->cs, R_SHADER) : 0;
    if ((compute && !cs) || (!compute && (!vs || (a->ps && !ps)))) { fail(c, "PIPELINE_CREATE: unknown shader", 0, a->id); return; }
    if (a->nbind > UDR_MAX_BINDINGS || a->ncolor > UDR_MAX_TARGETS || a->push_bytes > 128 || (a->push_bytes & 3)) { fail(c, "PIPELINE_CREATE: bad limits", 0, a->id); return; }
    /* the modules are taken now: res_new may grow (move) the resource table, and the shader pointers would then point
       into the freed old table. On Windows the old table (over 1 MB) is returned to the system at once, so reading it
       faulted (the silent stop at 15284 step 52 and 6162 step 58 on the RTX, STATUS 30a); glibc kept it mapped. */
    VkShaderModule vs_mod = vs ? vs->mod : 0, ps_mod = ps ? ps->mod : 0, cs_mod = cs ? cs->mod : 0; u32 pomask = ps ? ps->omask : 0xFF;   /* w46_m9_27 */
    u32 *iw[5] = {0, 0, 0, 0, 0}; u32 inw[5] = {0, 0, 0, 0, 0};   /* n661: the words (their own allocations: stable when the table moves) */
    if (g_ir_record) { Res *x[5] = {vs, ps, cs, 0, 0};
        if (t) { x[3] = res_get(c, t->tcs, R_SHADER); x[4] = res_get(c, t->tes, R_SHADER); } else if (g) x[3] = res_get(c, g->gs, R_SHADER);
        for (int k = 0; k < 5; k++) if (x[k]) { iw[k] = x[k]->spv; inw[k] = x[k]->nspv; } }
    vs = ps = cs = 0;
    Res *r = res_new(c, a->id, R_PIPELINE); if (!r) return;
    r->compute = compute; r->push_bytes = a->push_bytes; r->nbind = a->nbind; r->pstages = compute ? VK_SHADER_STAGE_COMPUTE_BIT : (t || g) ? VK_SHADER_STAGE_ALL_GRAPHICS : (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT); m_copy(r->bind, a->bind, sizeof a->bind);
    r->ncolor = a->ncolor; m_copy(r->color_format, a->color_format, sizeof a->color_format); r->depth_format = a->depth_format;
    { const char *what = 0; VkResult lr = ir_layout(c, a, compute, t || g, &r->dsl, &r->layout, &what);
      if (what) { fail(c, what, lr, a->id); r->kind = R_NONE; return; } }
    VkResult vr;
    if (compute) {
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, 0, 0,
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_COMPUTE_BIT, cs_mod, "main", 0}, r->layout, 0, -1};
        vr = vkCreateComputePipelines(c->dev, g_ir_pcache, 1, &ci, 0, &r->pipe);
        note_lost(c, vr, "vkCreateComputePipelines");
    } else {
        vr = build_gfx(c, a, vs_mod, ps_mod, tcs_mod, tes_mod, patch_cp, gs_mod, r->layout, g_ir_pcache, &r->pipe, pomask);
        note_lost(c, vr, "vkCreateGraphicsPipelines");
    }
    if (vr) { fail(c, "pipeline creation", vr, a->id); r->kind = R_NONE; return; }
    c->st.pipelines++;
    if (g_ir_record && (compute ? iw[2] != 0 : iw[0] && (!a->ps || iw[1]) && (!t || (iw[3] && iw[4])) && (!g || iw[3]))) ir_record(c, a, patch_cp, g, iw, inw);   /* n661 */
}
/* ---------------------------------------------------------------- NGF C3: pipeline service (thread-safe)
   Pipelines made outside the IR stream, from worker threads, with a driver pipeline cache. They touch no context state (no
   resource table, no statistics, no error string): Vulkan calls on distinct objects plus the cache, which the driver
   synchronises. The caller owns the result and frees it with udr_pipe_free. */
struct UdrPipe { VkPipeline pipe; VkPipelineLayout layout; VkDescriptorSetLayout dsl; };
void udr_device_ids(const UdrCtx *c, UdrDeviceIds *o) { *o = c->ids; }
udr_u32 udr_device_feat(const UdrCtx *c) { return c ? c->dev_feat : 0; }   /* w46_m9_15: UDR_DF_* the chosen device offers */
int udr_pcache_header_ok(const UdrCtx *c, const void *data, udr_u64 n) { int same = 0; return udr_pcache_header_check(data, n, c->ids.vendor, c->ids.device, c->ids.uuid, &same) && same; }
int udr_vram_usage(const UdrCtx *c, udr_u64 *use, udr_u64 *budget) {   /* SP-1 measurement; any vendor: the extension is detected, never required */
    *use = *budget = 0; if (!c || !c->inst || !c->pd || !vkGetInstanceProcAddr) return 0;
    static int has = -1;
    PFN_vkGetPhysicalDeviceMemoryProperties2 gp = (PFN_vkGetPhysicalDeviceMemoryProperties2)vkGetInstanceProcAddr(c->inst, "vkGetPhysicalDeviceMemoryProperties2");
    if (!gp) return 0;
    if (has < 0) { has = 0; PFN_vkEnumerateDeviceExtensionProperties ep = (PFN_vkEnumerateDeviceExtensionProperties)vkGetInstanceProcAddr(c->inst, "vkEnumerateDeviceExtensionProperties");
        u32 n = 0; if (ep && ep(c->pd, 0, &n, 0) == VK_SUCCESS && n && n < 4096) { VkExtensionProperties *e = (VkExtensionProperties *)c->h.alloc(sizeof *e * n);
            if (e) { if (ep(c->pd, 0, &n, e) == VK_SUCCESS) for (u32 i = 0; i < n && !has; i++) { const char *a = e[i].extensionName, *b = "VK_EXT_memory_budget"; while (*a && *a == *b) { a++; b++; } if (!*a && !*b) has = 1; }
                c->h.free(e); } } }
    if (!has) return 0;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT b = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &b};
    gp(c->pd, &p2);
    for (u32 i = 0; i < p2.memoryProperties.memoryHeapCount && i < VK_MAX_MEMORY_HEAPS; i++)
        if (p2.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) { *use += b.heapUsage[i];
            *budget += c->sim_limit && i == (u32)c->sim_heap && b.heapBudget[i] > c->sim_limit ? c->sim_limit : b.heapBudget[i]; }   /* w46 M6 item 2: simulated heap budget capped */
    return 1;
}
int udr_mem_heaps(const UdrCtx *c, UdrHeap *h, int max) {   /* w46 M6: per-heap; the budget extension is optional (same detection as udr_vram_usage) */
    if (!c || !c->pd || !h || max <= 0) return 0;
    udr_u64 u0 = 0, b0 = 0; int has = udr_vram_usage(c, &u0, &b0);
    VkPhysicalDeviceMemoryBudgetPropertiesEXT b = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, has ? &b : 0};
    PFN_vkGetPhysicalDeviceMemoryProperties2 gp = has && vkGetInstanceProcAddr ? (PFN_vkGetPhysicalDeviceMemoryProperties2)vkGetInstanceProcAddr(c->inst, "vkGetPhysicalDeviceMemoryProperties2") : 0;
    if (gp) gp(c->pd, &p2); else { p2.memoryProperties = c->mp; has = 0; }
    int n = (int)p2.memoryProperties.memoryHeapCount; if (n > max) n = max; if (n > VK_MAX_MEMORY_HEAPS) n = VK_MAX_MEMORY_HEAPS;
    for (int i = 0; i < n; i++) { const VkMemoryHeap *m = &p2.memoryProperties.memoryHeaps[i]; h[i].size = m->size; h[i].device_local = (m->flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) ? 1u : 0u;
        h[i].has_budget = has ? 1u : 0u; h[i].budget = has ? b.heapBudget[i] : m->size; h[i].usage = has ? b.heapUsage[i] : 0;
        if (c->sim_limit && i == c->sim_heap) { if (h[i].size > c->sim_limit) h[i].size = c->sim_limit; if (h[i].budget > c->sim_limit) h[i].budget = c->sim_limit; } }   /* w46 M6 item 2 */
    return n;
}
int udr_vram_heaps(const UdrCtx *c, udr_u32 max, udr_u64 *use, udr_u64 *budget, udr_u32 *devlocal) {   /* w60_264: per heap; the detection is udr_vram_usage's */
    *devlocal = 0; udr_u64 a, b; if (!udr_vram_usage(c, &a, &b)) return 0;
    PFN_vkGetPhysicalDeviceMemoryProperties2 gp = (PFN_vkGetPhysicalDeviceMemoryProperties2)vkGetInstanceProcAddr(c->inst, "vkGetPhysicalDeviceMemoryProperties2");
    if (!gp) return 0;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT bp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &bp};
    gp(c->pd, &p2); u32 n = p2.memoryProperties.memoryHeapCount; if (n > VK_MAX_MEMORY_HEAPS) n = VK_MAX_MEMORY_HEAPS; if (n > max) n = max; if (n > 32) n = 32;
    for (u32 i = 0; i < n; i++) { use[i] = bp.heapUsage[i]; budget[i] = bp.heapBudget[i]; if (p2.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) *devlocal |= 1u << i; }
    return (int)n;
}
void *udr_pcache_create(UdrCtx *c, const void *data, udr_u64 n) {
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, 0, 0, n, data}; VkPipelineCache pc = 0;
    VkResult r = vkCreatePipelineCache(c->dev, &ci, 0, &pc);
    if (r && n) { ci.initialDataSize = 0; ci.pInitialData = 0; pc = 0; r = vkCreatePipelineCache(c->dev, &ci, 0, &pc); }
    return r ? 0 : (void *)(udr_u64)pc;
}
udr_u64 udr_pcache_data(UdrCtx *c, void *pcache, void *out, udr_u64 cap) {
    size_t n = (size_t)cap;
    if (!pcache) return 0;
    if (!out) return vkGetPipelineCacheData(c->dev, (VkPipelineCache)(udr_u64)pcache, &n, 0) ? 0 : (udr_u64)n;
    return vkGetPipelineCacheData(c->dev, (VkPipelineCache)(udr_u64)pcache, &n, out) ? 0 : (udr_u64)n;
}
void udr_pcache_destroy(UdrCtx *c, void *pcache) { if (pcache) vkDestroyPipelineCache(c->dev, (VkPipelineCache)(udr_u64)pcache, 0); }
int udr_pipe_build(const UdrCtx *c, const UdrPipelineCreate *a, const udr_u32 *vs, udr_u32 nvs, const udr_u32 *ps, udr_u32 nps, void *pcache, UdrPipe **out) {
    *out = 0;
    if (__atomic_load_n(&((UdrCtx *)c)->lost, __ATOMIC_ACQUIRE)) return (int)VK_ERROR_DEVICE_LOST;   /* device lost: no pipeline builds */
    if (a->cs || a->topology == UDR_TOPO_PATCHES || !vs || !nvs || vs[0] != 0x07230203 || (ps && (!nps || ps[0] != 0x07230203)) || a->nbind > UDR_MAX_BINDINGS || a->ncolor > UDR_MAX_TARGETS || a->push_bytes > 128 || (a->push_bytes & 3)) return -1000;
    for (u32 i = 0; i < a->nbind; i++) if (a->bind[i].type < 1 || a->bind[i].type > 6) return -1001;
    UdrPipe *p = (UdrPipe *)c->h.alloc(sizeof *p); if (!p) return -1002;
    VkShaderModule vm = 0, pm = 0; VkResult r;
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, (u64)nvs * 4, vs};
    if ((r = vkCreateShaderModule(c->dev, &mi, 0, &vm))) { c->h.free(p); return (int)r; }
    if (ps) { VkShaderModuleCreateInfo m2 = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, (u64)nps * 4, ps}; if ((r = vkCreateShaderModule(c->dev, &m2, 0, &pm))) { vkDestroyShaderModule(c->dev, vm, 0); c->h.free(p); return (int)r; } }
    VkDescriptorSetLayoutBinding lb[UDR_MAX_BINDINGS];
    for (u32 i = 0; i < a->nbind; i++) { VkDescriptorSetLayoutBinding b = {a->bind[i].binding, k_desc[a->bind[i].type], 1, stage_bits(a->bind[i].stages), 0}; lb[i] = b; }
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, 0, 0, a->nbind, lb};
    VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, a->push_bytes};
    r = vkCreateDescriptorSetLayout(c->dev, &dl, 0, &p->dsl);
    if (!r) { VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 1, &p->dsl, a->push_bytes ? 1u : 0u, &pr}; r = vkCreatePipelineLayout(c->dev, &pl, 0, &p->layout); }
    if (!r) { r = build_gfx(c, a, vm, pm, 0, 0, 0, 0, p->layout, (VkPipelineCache)(udr_u64)pcache, &p->pipe, (g_psom && ps) ? spv_out_mask(ps, nps) : 0xFF); note_lost(c, r, "vkCreateGraphicsPipelines"); }
    vkDestroyShaderModule(c->dev, vm, 0); if (pm) vkDestroyShaderModule(c->dev, pm, 0);
    if (r) { udr_pipe_free((UdrCtx *)c, p); return (int)r; }
    *out = p; return 0;
}
void udr_pipe_free(UdrCtx *c, UdrPipe *p) {
    if (!p) return;
    if (p->pipe) vkDestroyPipeline(c->dev, p->pipe, 0);
    if (p->layout) vkDestroyPipelineLayout(c->dev, p->layout, 0);
    if (p->dsl) vkDestroyDescriptorSetLayout(c->dev, p->dsl, 0);
    c->h.free(p);
}
int udr_pipe_register(UdrCtx *c, udr_u32 id, const UdrPipe *p, const UdrPipelineCreate *a) {   /* C5 (udr.h) */
    if (!c || !p || !a || !p->pipe || a->cs || a->nbind > UDR_MAX_BINDINGS || a->ncolor > UDR_MAX_TARGETS) return 0;
    Res *r = res_new(c, id, R_PIPELINE); if (!r) return 0;
    r->borrowed = 1; r->pipe = p->pipe; r->layout = p->layout; r->dsl = p->dsl; r->compute = 0;
    r->push_bytes = a->push_bytes; r->nbind = a->nbind; m_copy(r->bind, a->bind, sizeof a->bind);
    r->ncolor = a->ncolor; m_copy(r->color_format, a->color_format, sizeof a->color_format); r->depth_format = a->depth_format;
    return 1;
}
static void res_free(UdrCtx *c, Res *r) {
    for (u32 i = 0; i < r->nviews; i++) vkDestroyImageView(c->dev, r->views[i].view, 0);
    if (r->img) vkDestroyImage(c->dev, r->img, 0);
    if (r->buf && c->hi_tab && r->kind == R_BUFFER) { u32 n = c->hi_n < UDR_HI_N ? c->hi_n : UDR_HI_N - 1;   /* w47 HOSTIMPORT hi2: an imported buffer releases its import with it */
        for (u32 k = 1; k <= n; k++) if (c->hi_tab[k].b == r->buf) { vkDestroyBuffer(c->dev, r->buf, 0); r->buf = 0; if (c->hi_tab[k].m) vkFreeMemory(c->dev, c->hi_tab[k].m, 0);
            __atomic_add_fetch(&c->hi_rel, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&c->hi_rel_bytes, c->hi_tab[k].size, __ATOMIC_RELAXED); c->hi_tab[k].b = 0; c->hi_tab[k].m = 0; break; } }
    if (r->buf) vkDestroyBuffer(c->dev, r->buf, 0);
    if (r->mem) sim_free(c, r->mem);
#ifdef UDR_WITH_VMA
    if (r->va) { udr_vma_free((UdrVma *)c->vma, r->va); r->va = 0; }   /* w46 M4: only reached once the VK_OBJECT serial is done (or nothing was in flight) */
#endif
    if (r->smp) vkDestroySampler(c->dev, r->smp, 0);
    if (r->spv) { c->h.free(r->spv); r->spv = 0; }   /* n661 */
    if (r->mod) vkDestroyShaderModule(c->dev, r->mod, 0);
    if (r->borrowed) { r->pipe = 0; r->layout = 0; r->dsl = 0; }   /* C5: the caller (udr_pipe_free) owns them */
    if (r->pipe) vkDestroyPipeline(c->dev, r->pipe, 0);
    if (r->layout) vkDestroyPipelineLayout(c->dev, r->layout, 0);
    if (r->dsl) vkDestroyDescriptorSetLayout(c->dev, r->dsl, 0);
    pool_free(c, r);
    m_zero(r, sizeof *r);
}
#ifdef UDR_WITH_VMA
/* ---------------------------------------------------------------- w46 M4 (UDR_CFG_VMA): VMA placement + VK_OBJECT release */
void udr_retire_free(udr_u64 a, udr_u64 b) {   /* VK_OBJECT free callback (a = payload index, b = context); w46 M7 item 5: exported for the runtime */
    UdrCtx *c = (UdrCtx *)b; if (!c || a >= c->rt_cap || !c->rt_res[a].kind) return;   /* (an entry already released at destroy: ignored) */
    if (c->rt_res[a].va) c->rt_pend_bytes -= c->rt_res[a].psize;   /* w46 M5 */
    res_free(c, &c->rt_res[a]); c->rt_res[a].poff = c->rt_free; c->rt_free = (u32)a + 1; c->rt_npend--;
}
/* the resource leaves the id table now; its Vulkan objects + VMA memory are released once the serial of the submission that may
   still use it is done (the recording's value while recording, else the last submitted value). 0 = not queued (caller falls back) */
static int vma_retire_res(UdrCtx *c, UdrId id) {
    if (!c->rt_free) {
        u32 n = c->rt_cap ? c->rt_cap * 2 : 1024; if (n > (1u << 20)) return 0;   /* (the stand-in's NR_CAP) */
        Res *d = (Res *)c->h.alloc((u64)n * sizeof(Res)); if (!d) return 0;
        if (c->rt_res) { m_copy(d, c->rt_res, (u64)c->rt_cap * sizeof(Res)); c->h.free(c->rt_res); }
        m_zero(d + c->rt_cap, (u64)(n - c->rt_cap) * sizeof(Res));   /* w46 M7 item 5: free entries have kind 0 (destroy walk, late callbacks) */
        for (u32 i = n; i > c->rt_cap; i--) { d[i - 1].poff = c->rt_free; c->rt_free = i; }
        c->rt_res = d; c->rt_cap = n;
    }
    u32 i = c->rt_free - 1; c->rt_free = (u32)c->rt_res[i].poff;
    c->rt_res[i] = c->res[id]; m_zero(&c->res[id], sizeof(Res));
    if (c->rt_res[i].va) c->rt_pend_bytes += c->rt_res[i].psize;   /* w46 M5 */
    if (!c->cfg.retire->retire(i, (u64)c)) {   /* w46 M7 item 5: refused by the release module (counted there): back to the id table, caller -> dead list */
        c->res[id] = c->rt_res[i]; if (c->rt_res[i].va) c->rt_pend_bytes -= c->rt_res[i].psize;
        m_zero(&c->rt_res[i], sizeof(Res)); c->rt_res[i].poff = c->rt_free; c->rt_free = i + 1; c->st.rt_refused++; return 0; }
    c->rt_npend++;
    return 1;
}
static void rt_poll(UdrCtx *c) { if (c->cfg.retire) c->cfg.retire->poll(); }   /* w46 M7 item 5 */
static void vma_poll(UdrCtx *c) { if (!c->vma) return; rt_poll(c); udr_vma_frame((UdrVma *)c->vma, (u32)c->st.submits);
    if (c->cfg.flags & UDR_CFG_VMA_TRIM) udr_vma_trim((UdrVma *)c->vma, (u32)c->st.submits, c->cfg.vma_trim_frames ? c->cfg.vma_trim_frames : 30, 90); }   /* w46 M5: after the completion-keyed releases */
static int vma_pool_alloc(UdrCtx *c, const VkMemoryRequirements *mr, VkDeviceMemory *mem, u64 *off, Res *r) {
    UdrVmaBlock b; VkBuffer bf = r->kind == R_BUFFER ? r->buf : 0; VkImage im = r->kind == R_IMAGE ? r->img : 0;
    int vr = udr_vma_alloc((UdrVma *)c->vma, mr, bf, im, UDR_VMA_DEVICE, &b);
    if (vr) { rt_poll(c); vr = udr_vma_alloc((UdrVma *)c->vma, mr, bf, im, UDR_VMA_DEVICE, &b); }   /* contract rule 3a: poll on a failed allocation */
    if (vr && c->rt_npend && c->recording && !c->in_pass) {   /* out of memory with releases pending on this recording: flush (counted) */
        c->st.vma_oom_flushes++; c->st.alloc_stalls++; submit_wait(c); rt_poll(c); vr = udr_vma_alloc((UdrVma *)c->vma, mr, bf, im, UDR_VMA_DEVICE, &b); }
    if (vr) return 0;
    r->va = b.alloc; r->psize = b.size; *mem = b.mem; *off = b.off; if (b.dedicated) c->st.dedicated++;
    return 1;
}
/* host-visible, persistently mapped buffer memory (staging / host ring) through VMA; binds it */
static VkResult vma_host_buf(UdrCtx *c, VkBuffer buf, VkDeviceMemory *mem, void **map, void **va) {
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(c->dev, buf, &mr);
    UdrVmaBlock b; int vr = udr_vma_alloc((UdrVma *)c->vma, &mr, buf, 0, UDR_VMA_HOST_CACHED, &b);
    if (vr) return (VkResult)vr;
    if (!b.map) { udr_vma_free((UdrVma *)c->vma, b.alloc); return VK_ERROR_MEMORY_MAP_FAILED; }
    vkBindBufferMemory(c->dev, buf, b.mem, b.off);
    *mem = b.mem; *map = b.map; *va = b.alloc; return VK_SUCCESS;
}
static int dev_has_ext(UdrCtx *c, const char *name) {
    PFN_vkEnumerateDeviceExtensionProperties ep = (PFN_vkEnumerateDeviceExtensionProperties)vkGetInstanceProcAddr(c->inst, "vkEnumerateDeviceExtensionProperties");
    u32 n = 0, has = 0; if (!ep || ep(c->pd, 0, &n, 0) != VK_SUCCESS || !n || n >= 4096) return 0;
    VkExtensionProperties *e = (VkExtensionProperties *)c->h.alloc(sizeof *e * n); if (!e) return 0;
    if (ep(c->pd, 0, &n, e) == VK_SUCCESS) for (u32 i = 0; i < n && !has; i++) { const char *a = e[i].extensionName, *q = name; while (*a && *a == *q) { a++; q++; } if (!*a && !*q) has = 1; }
    c->h.free(e); return (int)has;
}
static void vma_start(UdrCtx *c) {
    UdrVmaInit in; m_zero(&in, sizeof in);
    in.instance = c->inst; in.physical_device = c->pd; in.device = c->dev; in.api_version = VK_API_VERSION_1_3;
    in.gipa = vkGetInstanceProcAddr; in.gdpa = vkGetDeviceProcAddr; in.budget_ext = c->budget_ext; in.block_bytes = POOL_BLOCK;
    in.alloc = c->h.alloc; in.free = c->h.free;
    if (c->sim_limit) { in.heap_limit = c->sim_limit; in.heap_limit_index = c->sim_heap; }   /* w46 M6 item 2: VMA pHeapSizeLimit (VMA also caps its budget to it) */
    udr_vma_set_ticks(c->h.ticks);
    UdrVma *v = 0; int r = udr_vma_create(&in, &v);
    if (r || !v) { fail(c, "VMA allocator (--udr-vma) - old allocator", r, 0); return; }
    c->vma = v; c->st.vma_on = 1; c->st.vma_budget_ext = (u64)c->budget_ext;
    logs(c, c->budget_ext ? "udr: DEV --udr-vma: device memory through VMA 3.5.0 (VK_EXT_memory_budget enabled), \n"
                          : "udr: DEV --udr-vma: device memory through VMA 3.5.0 (no VK_EXT_memory_budget: VMA estimates)\n");
    logs(c, c->cfg.retire ? "udr: DEV --udr-vma: releases through the release module (ngf_retire.c VK_OBJECT, NGF completion serial)\n"
                          : "udr: DEV --udr-vma: no release module bound - destroyed resources use udr's dead list (freed after their submission completes)\n");
    if (c->cfg.flags & UDR_CFG_VMA_TRIM) logs(c, "udr: DEV --udr-vma-trim: empty VMA blocks released after the empty-frame limit or at 90 % of the heap budget (w46 M5)\n");
}
int udr_mem_break(UdrCtx *c, UdrMemBreak *b) {   /* w46 M5 item 1 (dev measurement) */
    m_zero(b, sizeof *b); if (!c || !c->vma) return 0;
    UdrVmaTypeInfo t[32]; int n = udr_vma_detail((UdrVma *)c->vma, t, 32);
    for (int i = 0; i < n; i++) {
        if (t[i].device_local && !t[i].host_visible) {
            b->dl_block_bytes += t[i].block_bytes; b->dl_used_bytes += t[i].used_bytes; b->dl_empty_bytes += t[i].empty_bytes; b->dl_dedicated_bytes += t[i].dedicated_bytes;
            b->dl_blocks += t[i].blocks; b->dl_empty_blocks += t[i].empty_blocks; b->dl_dedicated += t[i].dedicated;
            for (u32 k = 0; k < t[i].nsizes && b->ndl_sizes < 16; k++) b->dl_sizes[b->ndl_sizes++] = t[i].sizes[k];
        } else { b->host_block_bytes += t[i].block_bytes + t[i].dedicated_bytes; b->host_used_bytes += t[i].used_bytes + t[i].dedicated_bytes; b->host_blocks += t[i].blocks + t[i].dedicated; }
    }
    b->rt_pending_bytes = c->rt_pend_bytes; b->rt_pending = c->rt_npend;
    return 1;
}
#else
int udr_mem_break(UdrCtx *c, UdrMemBreak *b) { (void)c; m_zero(b, sizeof *b); return 0; }   /* w46 M5: built without VMA */
void udr_retire_free(udr_u64 a, udr_u64 b) { (void)a; (void)b; }   /* w46 M7 item 5: built without VMA (never queued) */
#endif
/* the id is gone at once; the Vulkan objects (which recorded commands may still use) are freed after the submission completes */
static void op_destroy(UdrCtx *c, UdrId id) {
    if (!id || id >= c->nres || !c->res[id].kind) { fail(c, "DESTROY: unknown id", 0, id); return; }
    c->st.destroyed++;
    if (!c->recording && !(c->async && any_in_flight(c))) { res_free(c, &c->res[id]); return; }   /* w46_2: in flight -> the live slot's dead list */
#ifdef UDR_WITH_VMA
    if (c->vma && c->cfg.retire && vma_retire_res(c, id)) return;   /* w46 M4: VK_OBJECT kind keyed by the serial of the submission that may still use it */
#endif
    if (c->ndead == c->cdead) {
        u32 n = c->cdead ? c->cdead * 2 : 256;
        Res *d = (Res *)c->h.alloc((u64)n * sizeof(Res)); if (!d) { submit_wait(c); res_free(c, &c->res[id]); return; }
        if (c->dead) { m_copy(d, c->dead, (u64)c->ndead * sizeof(Res)); c->h.free(c->dead); }
        c->dead = d; c->cdead = n;
    }
    c->dead[c->ndead++] = c->res[id]; c->dead_bytes += c->res[id].psize; m_zero(&c->res[id], sizeof(Res));
}
static void free_dead(UdrCtx *c) { for (u32 i = 0; i < c->ndead; i++) res_free(c, &c->dead[i]); c->ndead = 0; c->dead_bytes = 0; }

/* ---------------------------------------------------------------- w46_2 (P2 S1, UDR_CFG_ASYNC): timeline submission */
static VkResult wait_value(UdrCtx *c, u64 v, const char *call) {   /* as wait_fence: 2 s slices, 10 s in all, then treated as a GPU hang */
    VkSemaphoreWaitInfo wi = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, 0, 0, 1, &c->tl, &v};
    VkResult r = VK_TIMEOUT;
    for (int i = 0; i < UDR_FENCE_SLICES; i++) {
        r = vkWaitSemaphores(c->dev, &wi, UDR_FENCE_SLICE_NS);
        if (r != VK_TIMEOUT) return r;
        if (i == 0 && c->h.log) { char t[120]; Str s = {t, 0, sizeof t}; s_put(&s, "NGF timeline wait > 2 s in "); s_put(&s, call); s_put(&s, " (waiting up to 10 s)\n"); c->h.log(t); }
    }
    if (!__atomic_exchange_n(&c->lost, 1, __ATOMIC_ACQ_REL) && c->h.log) {
        char t[160]; Str s = {t, 0, sizeof t}; s_put(&s, "*** NGF GPU hang: timeline wait > 10 s in "); s_put(&s, call); s_put(&s, ", treated as device lost\n"); c->h.log(t);
    }
    return VK_ERROR_DEVICE_LOST;
}
static u64 tl_counter(const UdrCtx *c) { u64 v = 0; if (c->tl && vkGetSemaphoreCounterValue(c->dev, c->tl, &v) != VK_SUCCESS) v = 0; return v; }
static void slot_save(UdrCtx *c, UdrSlot *s) {
    s->cb = c->cb; s->fcb = c->fcb; s->dpool = c->dpool; s->dsets = c->dsets_in_pool; s->tsq = c->tsq; s->stage = c->stage; s->stage_mem = c->stage_mem; s->stage_map = c->stage_map;
    s->stage_size = c->stage_size; s->dead = c->dead; s->ndead = c->ndead; s->cdead = c->cdead; s->dead_bytes = c->dead_bytes; s->stage_va = c->stage_va;
    s->narb = c->narb; for (u32 i = 0; i < c->narb; i++) m_copy(&s->arb[i], &c->arb[i], sizeof s->arb[i]); s->gpc_n = c->gpc_n; s->gpc_cat = c->gpc_cat;
}
static void slot_load(UdrCtx *c, const UdrSlot *s) {
    c->cb = s->cb; c->fcb = s->fcb; c->dpool = s->dpool; c->dsets_in_pool = s->dsets; c->tsq = s->tsq; c->stage = s->stage; c->stage_mem = s->stage_mem; c->stage_map = s->stage_map;
    c->stage_size = s->stage_size; c->stage_used = 0; c->dead = s->dead; c->ndead = s->ndead; c->cdead = s->cdead; c->dead_bytes = s->dead_bytes; c->stage_va = s->stage_va;
    c->narb = s->narb; for (u32 i = 0; i < s->narb; i++) m_copy(&c->arb[i], &s->arb[i], sizeof c->arb[i]); c->gpc_n = s->gpc_n; c->gpc_cat = s->gpc_cat;
}
/* the objects of a slot other than slot 0 (created on first use, the same kinds and sizes as udr_create's) */
static int slot_make(UdrCtx *c, UdrSlot *s) {
    if (s->made) return 1;
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, c->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkResult r = vkAllocateCommandBuffers(c->dev, &cai, &s->cb); if (r) { fail(c, "async slot: command buffer", r, 0); return 0; }
    { VkCommandBufferAllocateInfo fai_ = cai; if (c->ce_on) fai_.commandPool = c->tpool;   /* n269 COPYENG: the transfer queue's pool */
      if (c->cfg.freshup && vkAllocateCommandBuffers(c->dev, &fai_, &s->fcb)) s->fcb = 0; }   /* w50 FRESHUP (none: the slot writes in place as before) */
    VkDescriptorPoolSize ps[6] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 65536}, {VK_DESCRIPTOR_TYPE_SAMPLER, 16384}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16384},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 8192}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 16384}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 32768}};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, 0, 0, 4096, 6, ps};
    if ((r = vkCreateDescriptorPool(c->dev, &dpi, 0, &s->dpool))) { fail(c, "async slot: descriptor pool", r, 0); return 0; }
    if (c->ts_ok) { VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, 0, 0, VK_QUERY_TYPE_TIMESTAMP, udr_gpucat ? UDR_GPC_N : 2, 0};
        if ((r = vkCreateQueryPool(c->dev, &qi, 0, &s->tsq))) { fail(c, "async slot: timestamp queries", r, 0); return 0; } }
    u64 n = c->slot[0].stage_size ? c->slot[0].stage_size : c->stage_size; if (!n) n = 64ull << 20;   /* staging: the size slot 0 has grown to */
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, n, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, 0};
    if (c->ce_on) { bci.sharingMode = VK_SHARING_MODE_CONCURRENT; bci.queueFamilyIndexCount = 2; bci.pQueueFamilyIndices = c->qf2; }   /* n269 COPYENG */
    if ((r = vkCreateBuffer(c->dev, &bci, 0, &s->stage))) { s->stage = 0; fail(c, "async slot: staging buffer", r, n); return 0; }
#ifdef UDR_WITH_VMA
    if (c->vma) { void *p = 0; if ((r = vma_host_buf(c, s->stage, &s->stage_mem, &p, &s->stage_va))) { vkDestroyBuffer(c->dev, s->stage, 0); s->stage = 0; fail(c, "async slot: staging memory (VMA)", r, n); return 0; }
        s->stage_map = (u8 *)p; s->stage_size = n; s->made = 1; return 1; }   /* w46 M4 */
#endif
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(c->dev, s->stage, &mr);
    int t = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (t < 0) t = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr.size, (u32)t};
    if (t < 0 || (r = sim_alloc(c, &mai, &s->stage_mem))) { vkDestroyBuffer(c->dev, s->stage, 0); s->stage = 0; fail(c, "async slot: staging memory", r, n); return 0; }
    vkBindBufferMemory(c->dev, s->stage, s->stage_mem, 0);
    void *p = 0; if ((r = vkMapMemory(c->dev, s->stage_mem, 0, VK_WHOLE_SIZE, 0, &p))) { fail(c, "async slot: map staging", r, 0); return 0; }
    s->stage_map = (u8 *)p; s->stage_size = n; s->made = 1; return 1;
}
/* a slot whose submission has completed: GPU time, dead resources, command buffer and descriptor pool back; its marker published.
   Called with the slot's objects LOADED into c (the live fields). */
/* w46 port (w60_249): a marker recorded after its FLUSH is completed by the last submission; that submission's slot carries the tag so
   its retirement publishes the marker's GPU time (mk_gns) as the synchronous path does. A newer tag on the same slot supersedes. */
static void mk_slot_tag(UdrCtx *c, u32 tg, u64 v) { for (u32 i = 0; i < UDR_NSLOT; i++) if (i != c->cur && c->slot[i].busy && c->slot[i].val == v) { c->slot[i].mk_tag = tg; c->slot[i].mk_has = 1; return; } }
static void slot_retire_live(UdrCtx *c, UdrSlot *s) {
    if (c->ts_ok && s->val) { u64 v[2] = {0, 0};
        if (vkGetQueryPoolResults(c->dev, c->tsq, 0, 2, sizeof v, v, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            u64 ns = (u64)((double)((v[1] - v[0]) & c->ts_mask) * c->ts_period); gpc_retire(c, v[0], v[1]); c->st.gpu_ns += ns; c->st.gpu_cbs++; if (ns > c->st.gpu_ns_max) c->st.gpu_ns_max = ns; c->mk_ns_acc += ns; }   /* w60_248 per-marker GPU time, async retirement (w46 port) */
        else c->mk_ns_bad = 1; }
    if (s->mk_has) { mk_gns_put(c, s->mk_tag); __atomic_store_n(&c->mk_done, s->mk_tag, __ATOMIC_RELEASE); s->mk_has = 0; }   /* (retired in submission order: the interval sums every earlier command buffer) */
    if (s->val > c->tl_retired) c->tl_retired = s->val;
    while (__atomic_exchange_n(&c->arb_lk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    if (!s->arb_done) for (u32 i = 0; i < c->narb; i++) if (c->h.readback) c->h.readback(c->h.user, c->arb[i].tag, c->arb[i].w, c->arb[i].h, c->arb[i].fmt, c->stage_map + c->arb[i].off, c->arb[i].bytes);   /* w50 ARB: the GPU is done with it (unless udr_poll_arb delivered it already) */
    c->narb = 0; s->narb = 0; s->arb_ready = 0; s->arb_done = 0;
    __atomic_store_n(&c->arb_lk, 0, __ATOMIC_RELEASE);
    vkResetCommandBuffer(c->cb, 0);
    free_dead(c);
#ifdef UDR_WITH_VMA
    vma_poll(c);   /* w46 M4 */
#endif
    vkResetDescriptorPool(c->dev, c->dpool, 0); c->dsets_in_pool = 0;
    s->busy = 0; s->val = 0;
}
/* retire a stored (not live) slot: swap it in, retire, swap back */
static void slot_retire_stored(UdrCtx *c, u32 i) {
    UdrSlot live; slot_save(c, &live); u64 su = c->stage_used;
    slot_load(c, &c->slot[i]); slot_retire_live(c, &c->slot[i]); slot_save(c, &c->slot[i]);
    slot_load(c, &live); c->stage_used = su;
}
/* submit what is recorded (signals the next timeline value). wait = 1: wait for it and retire everything (in place: the live
   slot keeps its staging buffer); wait = 0: switch to the next slot, waiting only if it is still busy. */
/* w46_4 (dev, UdrConfig.lag_ms, Q04): targeted GPU lag without memory. An asynchronous submission that carries a MARKER waits on
   the GPU (all commands) for a second timeline semaphore (lagtl) whose value a host thread signals lag_ms after the submit, so that
   command buffer - and in queue order the ones after it - genuinely start late: its marker completes >= lag_ms after the submit.
   Bounded queue of pending signals (64; full = that submission is not lagged, counted). At destroy every pending value is signalled. */
__declspec(dllimport) void *__stdcall CreateThread(void *, unsigned long long, unsigned long (__stdcall *)(void *), void *, unsigned long, unsigned long *);
__declspec(dllimport) void __stdcall Sleep(unsigned long);
__declspec(dllimport) unsigned long __stdcall WaitForSingleObject(void *, unsigned long);
__declspec(dllimport) int __stdcall CloseHandle(void *);
static unsigned long __stdcall lag_thread(void *p) {
    UdrCtx *c = (UdrCtx *)p;
    for (;;) {
        u32 hd = __atomic_load_n(&c->lq_head, __ATOMIC_ACQUIRE), tq = __atomic_load_n(&c->lq_tail, __ATOMIC_ACQUIRE);
        int stop = __atomic_load_n(&c->lag_stop, __ATOMIC_ACQUIRE);
        if (hd == tq) { if (stop) return 0; Sleep(1); continue; }
        if (!stop && c->h.ticks() < c->lq_due[hd & 63]) { Sleep(1); continue; }
        VkSemaphoreSignalInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, 0, c->lagtl, c->lq_v[hd & 63]};
        if (vkSignalSemaphore(c->dev, &si) != VK_SUCCESS) __atomic_add_fetch(&c->lag_err, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&c->lq_head, hd + 1, __ATOMIC_RELEASE); __atomic_add_fetch(&c->st.lag_signals, 1, __ATOMIC_RELAXED);
    }
}
static void lag_start(UdrCtx *c) {
    if (!c->cfg.lag_ms || !c->tl || !c->h.ticks) return;
    VkSemaphoreTypeCreateInfo stc = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, 0, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &stc, 0};
    if (vkCreateSemaphore(c->dev, &sci, 0, &c->lagtl)) { c->lagtl = 0; logs(c, "udr: lag_ms semaphore failed - lag off\n"); return; }
    c->lag_thr = CreateThread(0, 0, lag_thread, c, 0, 0);
    if (!c->lag_thr) { vkDestroySemaphore(c->dev, c->lagtl, 0); c->lagtl = 0; logs(c, "udr: lag_ms thread failed - lag off\n"); return; }
    char t[160]; Str s = {t, 0, sizeof t}; s_put(&s, "udr: DEV targeted GPU lag active (lag_ms): a submission with a marker starts on the GPU "); s_dec(&s, c->cfg.lag_ms); s_put(&s, " ms after its submit\n"); logs(c, t);
}
static void lag_stop(UdrCtx *c) {   /* every pending value is signalled at once, then the thread ends */
    if (!c->lag_thr) return;
    __atomic_store_n(&c->lag_stop, 1, __ATOMIC_RELEASE); WaitForSingleObject(c->lag_thr, 10000); CloseHandle(c->lag_thr); c->lag_thr = 0;
    if (c->lag_err) logs(c, "udr: lag_ms: vkSignalSemaphore failed at least once\n");
}
/* w46_3 (dev, UdrConfig.lag_mb): artificial GPU work at the end of an asynchronous command buffer (tests of reuse while the GPU lags) */
static void lag_record(UdrCtx *c) {
    if (!c->cfg.lag_mb) return;
    if (!c->lagb) { u64 n = (u64)c->cfg.lag_mb << 20;
        VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, n, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, 0};
        VkResult r = vkCreateBuffer(c->dev, &bci, 0, &c->lagb); if (r) { c->lagb = 0; c->cfg.lag_mb = 0; logs(c, "udr: lag buffer failed - lag off\n"); return; }
        VkMemoryRequirements mr; vkGetBufferMemoryRequirements(c->dev, c->lagb, &mr);
        int t = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT); VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr.size, (u32)t};
        if (t < 0 || sim_alloc(c, &mai, &c->lagm)) { vkDestroyBuffer(c->dev, c->lagb, 0); c->lagb = 0; c->cfg.lag_mb = 0; logs(c, "udr: lag memory failed - lag off\n"); return; }
        vkBindBufferMemory(c->dev, c->lagb, c->lagm, 0); logs(c, "udr: DEV artificial GPU lag active (lag_mb)\n"); }
    for (u32 k = 0; k < 4; k++) { full_barrier(c); vkCmdFillBuffer(c->cb, c->lagb, 0, VK_WHOLE_SIZE, k); }
    full_barrier(c);
}
static int submit_async(UdrCtx *c, int wait) {
    if (c->lost) return 0;
    if (c->recording) {
        if (c->in_pass) { fail(c, "submit inside a pass (missing END_PASS)", 0, c->cmd); end_pass_if_open(c); }
        lag_record(c);   /* w46_3 (dev, off unless lag_mb) */
        up_flush(c); gd_flush(c); /* w47 S7 (dev, off: nothing owed); w47 gd2 */ if (c->hi_ok) { VkMemoryBarrier hb_ = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT}; vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb_, 0, 0, 0, 0); }   /* w50 UNIFIED: GPU writes into imported game memory are made visible to the host before the submission completes */ if (c->ts_ok) vkCmdWriteTimestamp(c->cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->tsq, 1);
        VkResult r = vkEndCommandBuffer(c->cb); c->recording = 0;
        if (r) { note_lost(c, r, "vkEndCommandBuffer"); fail(c, "vkEndCommandBuffer", r, 0); return 0; }
        u64 v = c->tl_next + 1;
        u64 lw = 0; VkPipelineStageFlags lst = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;   /* w46_4 (lag_ms): a submission with a marker waits for the host-released value */
        if (c->lag_thr && c->mk_has) { u32 tq = c->lq_tail;
            if (tq - __atomic_load_n(&c->lq_head, __ATOMIC_ACQUIRE) < 64) { lw = ++c->lag_v; c->lq_v[tq & 63] = lw; c->lq_due[tq & 63] = c->h.ticks() + (u64)c->cfg.lag_ms * 1000000ull;
                __atomic_store_n(&c->lq_tail, tq + 1, __ATOMIC_RELEASE); c->st.lag_submits++; }
            else c->st.lag_full++; }
        VkSemaphore ws[3]; u64 wv[3]; VkPipelineStageFlags wst[3]; u32 nw = 0;   /* w46 P3: + the present's acquire semaphore (x_wait) and present semaphore (x_sig); without them as before */
        if (lw) { ws[nw] = c->lagtl; wv[nw] = lw; wst[nw++] = lst; }
        if (c->x_wait) { ws[nw] = c->x_wait; wv[nw] = 0; wst[nw++] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT; }
        VkSemaphore ss[2] = {c->tl, c->x_sig}; u64 sv[2] = {v, 0}; u32 ns = c->x_sig ? 2u : 1u;
        VkTimelineSemaphoreSubmitInfo ts = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, 0, nw, nw ? wv : 0, ns, sv};
        VkCommandBuffer fcbs_[2]; u32 nfc_ = fup_close(c, fcbs_);   /* w50 FRESHUP */
        VkCommandBuffer *cbp_ = fcbs_;
        if (c->ce_on && nfc_ == 2) { u64 cev_ = ce_submit(c, fcbs_[0], c->tl_next);   /* n269 COPYENG: copies on the transfer queue, this submission waits for them */
            if (cev_) { ws[nw] = c->cetl; wv[nw] = cev_; wst[nw++] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT; ts.waitSemaphoreValueCount = nw; ts.pWaitSemaphoreValues = wv; }
            cbp_ = &fcbs_[1]; nfc_ = 1; }   /* n273: the transfer-pool fcb is never submitted on the graphics queue (a failed copy submit is a lost device: logged by ce_submit) */
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts, nw, nw ? ws : 0, nw ? wst : 0, nfc_, cbp_, ns, ss};
        r = vkQueueSubmit(c->q, 1, &si, VK_NULL_HANDLE); if (r) { note_lost(c, r, "vkQueueSubmit"); fail(c, "vkQueueSubmit", r, 0); return 0; }
        if (udr_ev) udr_ev(42, 1, v);
        c->tl_next = v; c->st.timeline_value = v; c->st.submits++;
        UdrSlot *s = &c->slot[c->cur]; s->busy = 1; s->val = v;
        if (c->mk_has) { s->mk_tag = c->mk_pend; s->mk_has = 1; c->mk_has = 0;
            __atomic_store_n(&c->mkq[c->mkq_n++ & 7], ((u64)s->mk_tag << 32) | (u32)v, __ATOMIC_RELEASE); }
        c->pipe_bound = 0; c->binds_dirty = 1; c->push_dirty = 1;
        if (!wait) {   /* switch to the next slot */
            c->st.async_submits++;
            u32 nx = (c->cur + 1) % UDR_NSLOT;
            slot_save(c, s);
            while (__atomic_exchange_n(&c->arb_lk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
            s->arb_done = 0; s->arb_ready = s->narb ? 1u : 0u; __atomic_store_n(&c->arb_lk, 0, __ATOMIC_RELEASE);   /* w50 ARB poll: deliverable from now on */
            if (!slot_make(c, &c->slot[nx])) { slot_load(c, s); wait = 1; }   /* (no second slot: synchronous for this submit, logged by slot_make) */
            else {
                if (c->slot[nx].busy) {
                    u64 t0 = c->h.ticks ? c->h.ticks() : 0;
                    if (tl_counter(c) < c->slot[nx].val) { c->st.async_slot_waits++;
                        VkResult wr = wait_value(c, c->slot[nx].val, "vkWaitSemaphores (busy slot)"); if (wr) { note_lost(c, wr, "vkWaitSemaphores (busy slot)"); slot_load(c, s); fail(c, "vkWaitSemaphores", wr, 0); return 0; }
                        if (c->h.ticks) c->st.async_slot_wait_ns += c->h.ticks() - t0; }
                    slot_load(c, &c->slot[nx]); slot_retire_live(c, &c->slot[nx]);
                } else slot_load(c, &c->slot[nx]);
                c->cur = nx;
            }
        }
        if (!wait) { c->st.timeline_done = tl_counter(c);
#ifdef UDR_WITH_VMA
            vma_poll(c);   /* w46 M4: contract rule 3b */
#endif
            return 1; }
    }
    /* synchronous: wait for the last value, then every slot is free */
    if (c->tl_next > c->tl_retired) {
        c->st.async_sync_waits++;
        VkResult wr = wait_value(c, c->tl_next, "vkWaitSemaphores (submit)"); if (wr) { note_lost(c, wr, "vkWaitSemaphores (submit)"); fail(c, "vkWaitSemaphores", wr, 0); return 0; }
        for (u32 k = 1; k <= UDR_NSLOT; k++) { u32 i = (c->cur + k) % UDR_NSLOT; if (i == c->cur || !c->slot[i].busy) continue; slot_retire_stored(c, i); }
        if (c->slot[c->cur].busy) slot_retire_live(c, &c->slot[c->cur]);
    }
    c->stage_used = 0; c->st.timeline_done = c->tl_next;
    return 1;
}
static int any_in_flight(const UdrCtx *c) { for (u32 i = 0; i < UDR_NSLOT; i++) if (c->slot[i].busy) return 1; return 0; }

/* ---------------------------------------------------------------- views */
/* swz: UdrBinding.swizzle (the T#'s DST_SEL, 0 = identity), sampled views only */
static VkComponentSwizzle swz_comp(u32 sel) {
    static const VkComponentSwizzle map[8] = {VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO,
                                              VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A};
    return map[sel & 7];
}
static VkImageView image_view(UdrCtx *c, Res *r, u32 base_mip, u32 nmip, u32 base_layer, u32 nlayer, u32 fmt, int as_target, u32 swz) {
    if (base_mip >= r->mips) base_mip = r->mips - 1;
    if (!nmip) nmip = r->mips - base_mip;
    if (base_mip + nmip > r->mips) {   /* w60_200: a view asking for more levels than the image has (n352: 10 of 9; VUID-...-01718) is clamped to the image, counted */
        static volatile long n_mipclamp; long k = __atomic_add_fetch(&n_mipclamp, 1, __ATOMIC_RELAXED);
        if (k <= 4) { char m[128]; u32 o = 0; const char *t = "udr: image view mip range clamped to the image (levels asked "; while (*t) m[o++] = *t++;
            u32 v = base_mip + nmip; if (v >= 10) m[o++] = (char)('0' + v / 10 % 10); m[o++] = (char)('0' + v % 10); t = ", image has "; while (*t) m[o++] = *t++;
            v = r->mips; if (v >= 10) m[o++] = (char)('0' + v / 10 % 10); m[o++] = (char)('0' + v % 10); m[o++] = ')'; m[o++] = 10; m[o] = 0; logs(c, m); }
        nmip = r->mips - base_mip; }
    if (!nlayer) nlayer = r->layers - base_layer;
    if (!fmt) fmt = r->fmt;
    u32 farr = (swz & UDR_SWZ_VIEW_ARRAY) && !as_target;   /* w60_227: the shader samples it as an array */
    swz &= 0xFFF; if (swz == 0xFAC || as_target) swz = 0;   /* X=R Y=G Z=B W=A is the identity */
    u64 key = (u64)base_mip | ((u64)nmip << 8) | ((u64)base_layer << 16) | ((u64)(nlayer & 0xFFF) << 32) | ((u64)fmt << 44) | ((u64)as_target << 52) | ((u64)farr << 53);
    for (u32 i = 0; i < r->nviews; i++) if (r->views[i].key == key && r->views[i].swz == swz) return r->views[i].view;
    VkImageViewType vt = r->type == UDR_IMG_3D ? VK_IMAGE_VIEW_TYPE_3D : (r->type == UDR_IMG_CUBE && !as_target && nlayer % 6 == 0 && !(c->cfg.flags & UDR_CFG_CUBE_AS_ARRAY)) ?
        (nlayer > 6 ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE) : (nlayer > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D);
    if (farr && vt != VK_IMAGE_VIEW_TYPE_3D) vt = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    VkImageAspectFlags asp = r->aspect;
    if (!as_target && (asp & VK_IMAGE_ASPECT_DEPTH_BIT)) asp = VK_IMAGE_ASPECT_DEPTH_BIT;   /* sampling depth+stencil: the depth part */
    VkComponentMapping cm = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
    if (swz) { cm.r = swz_comp(swz); cm.g = swz_comp(swz >> 3); cm.b = swz_comp(swz >> 6); cm.a = swz_comp(swz >> 9); }
    VkImageViewCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, 0, 0, r->img, vt, g_fmt[fmt].vk, cm,
        {asp, base_mip, nmip, base_layer, nlayer}};
    VkImageViewUsageCreateInfo vuc = {VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, 0, 0};   /* audit w8 STORRT: an EXTENDED_USAGE image's view keeps only the usages its format supports */
    if (r->xu) { VkFormatProperties vp; vkGetPhysicalDeviceFormatProperties(c->pd, g_fmt[fmt].vk, &vp); VkFormatFeatureFlags vf = vp.optimalTilingFeatures;
        VkImageUsageFlags vu = r->vku & (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        if ((r->vku & VK_IMAGE_USAGE_SAMPLED_BIT) && (vf & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) vu |= VK_IMAGE_USAGE_SAMPLED_BIT;
        if ((r->vku & VK_IMAGE_USAGE_STORAGE_BIT) && (vf & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) vu |= VK_IMAGE_USAGE_STORAGE_BIT;
        if ((r->vku & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && (vf & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) vu |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (vu != r->vku) { vuc.usage = vu; ci.pNext = &vuc; __atomic_add_fetch(&udr_stor_ext_n[1], 1, __ATOMIC_RELAXED); } }
    VkImageView v; VkResult vr = vkCreateImageView(c->dev, &ci, 0, &v);
    if (vr) { fail(c, "vkCreateImageView", vr, 0); return 0; }
    if (r->nviews == 8) {   /* n231 VIEWDEFER: the evicted view may still be referenced by descriptors of the command buffer being recorded or of
                               submissions in flight -> destroyed with the live slot's dead list (after that submission completed), like op_destroy */
        VkImageView ov = r->views[0].view; for (int i = 1; i < 8; i++) r->views[i - 1] = r->views[i]; r->nviews = 7;
        if (!c->recording && !(c->async && any_in_flight(c))) vkDestroyImageView(c->dev, ov, 0);
        else { Res z; m_zero(&z, sizeof z); z.nviews = 1; z.views[0].view = ov; udr_view_deferred++;
            if (c->ndead == c->cdead) { u32 n2 = c->cdead ? c->cdead * 2 : 256; Res *d2 = (Res *)c->h.alloc((u64)n2 * sizeof(Res));
                if (!d2) { submit_wait(c); vkDestroyImageView(c->dev, ov, 0); goto vd_done; }
                if (c->dead) { m_copy(d2, c->dead, (u64)c->ndead * sizeof(Res)); c->h.free(c->dead); } c->dead = d2; c->cdead = n2; }
            c->dead[c->ndead++] = z; }
        vd_done:; }
    r->views[r->nviews].key = key; r->views[r->nviews].swz = swz; r->views[r->nviews].view = v; r->nviews++;
    return v;
}

/* ---------------------------------------------------------------- transfers */
static void gd_inval(UdrCtx *c, UdrId id, u64 off, u64 n) {   /* w47 G-DIFF: our own write into the kept region: its shadow pages are no longer valid (op order) */
    if (!c->gd_kept || !c->gd_valid || id != c->gd_ring || off >= c->gd_kept || !n) return;
    u64 e = off + n > c->gd_kept ? c->gd_kept : off + n; for (u64 q = off >> 12; q <= (e - 1) >> 12; q++) c->gd_valid[q] = 0; c->gd_n[3]++;
    if (c->gd_vbuf && c->gd_arseen && c->gd_st == 1 && !c->in_pass && begin(c)) vkCmdFillBuffer(c->cb, c->gd_vbuf, (off >> 12) * 4, (((e - 1) >> 12) - (off >> 12) + 1) * 4, 0);   /* w47 gd3: same, on the GPU (barriers: gd_flush m0 / m1) */
}
static void op_buffer_write(UdrCtx *c, const UdrBufferWrite *a, const u8 *data, u64 avail) {
    Res *r = res_get(c, a->buffer, R_BUFFER);
    if (!r || a->bytes > avail || a->offset + a->bytes > r->size) { fail(c, "BUFFER_WRITE: bad buffer or range", 0, a->buffer); return; }
    Res *gsh = 0;   /* w50 GDSHADOW: the caller keeps the G-DIFF mirror; the same bytes go into the shadow and the pages stay valid */
    if (a->pad == 0x47445348u && c->gd_kept && a->buffer == c->gd_ring && a->offset + a->bytes <= c->gd_kept) gsh = res_get(c, c->gd_shadow, R_BUFFER);
    if (!gsh) gd_inval(c, a->buffer, a->offset, a->bytes);
    if (!a->bytes) return;
    if (c->cfg.freshup && a->pad == UDR_BW_FRESH && !gsh && c->fcb) {   /* w50 FRESHUP: copied at the start of this submission, no barrier pair of its own */
        if (!stage_ensure(c, (a->bytes + 15) & ~15ull) || !begin(c)) return;
        if (!c->frec) { VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, 0, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, 0};
            if (vkBeginCommandBuffer(c->fcb, &bi)) { fail(c, "vkBeginCommandBuffer (fresh uploads)", 0, 0); return; }
            VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
            vkCmdPipelineBarrier(c->fcb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, 0, 0, 0);   /* after earlier submissions (safety; the producer frees ranges only after their GPU work) */
            c->frec = 1; }
        m_copy(c->stage_map + c->stage_used, data, a->bytes);
        if (!c->fup_rg) c->fup_rg = (VkBufferCopy *)c->h.alloc(sizeof(VkBufferCopy) * 8192);
        VkBufferCopy bc = {c->stage_used, a->offset, a->bytes};
        if (!c->fup_rg) vkCmdCopyBuffer(c->fcb, c->stage, r->buf, 1, &bc);
        else { if (c->fup_nr && (c->fup_nr >= 8192 || c->fup_src != c->stage || c->fup_dst != r->buf)) fup_flush_rg(c);
            VkBufferCopy *l = c->fup_nr ? &c->fup_rg[c->fup_nr - 1] : 0;
            if (l && l->srcOffset + l->size == bc.srcOffset && l->dstOffset + l->size == bc.dstOffset) l->size += bc.size;   /* contiguous in both: one region */
            else { c->fup_rg[c->fup_nr++] = bc; c->fup_src = c->stage; c->fup_dst = r->buf; } }
        c->stage_used += (a->bytes + 15) & ~15ull; c->st.uploads_bytes += a->bytes; udr_upb[0] += a->bytes; udr_upn[0]++; c->fup_n++; udr_fup_n++; udr_fup_bytes += a->bytes; return; }
    if (c->in_pass) { fail(c, "BUFFER_WRITE inside a pass", 0, a->buffer); return; }
    if (!stage_ensure(c, (a->bytes + 15) & ~15ull) || !begin(c)) return;
    m_copy(c->stage_map + c->stage_used, data, a->bytes);
    if (c->cfg.upbatch) {   /* w47 S7 (dev, off by default): one opening barrier for a run of uploads; the closing one in up_flush */
        int ov = c->up_n >= 32; for (u32 i = 0; i < c->up_n && !ov; i++) if (c->up_r[i].id == a->buffer && a->offset < c->up_r[i].hi && a->offset + a->bytes > c->up_r[i].lo) ov = 1;
        if (c->up_pend && ov) up_flush(c);   /* a second write of the same bytes is ordered by a barrier, as before */
        if (!c->up_pend) { full_barrier(c); c->st.barriers_auto++; }
        VkBufferCopy bc = {c->stage_used, a->offset, a->bytes}; vkCmdCopyBuffer(c->cb, c->stage, r->buf, 1, &bc); if (gsh) vkCmdCopyBuffer(c->cb, c->stage, gsh->buf, 1, &bc);
        c->up_r[c->up_n].id = a->buffer; c->up_r[c->up_n].lo = a->offset; c->up_r[c->up_n].hi = a->offset + a->bytes; c->up_n++; c->up_pend = 1;
        c->stage_used += (a->bytes + 15) & ~15ull; c->st.uploads_bytes += a->bytes; { u32 k_ = a->bytes <= 4096 ? 4 : a->bytes <= 65536 ? 5 : a->bytes <= (1u << 20) ? 6 : 7; udr_upb[1] += a->bytes; udr_upn[1]++; udr_upb[k_] += a->bytes; udr_upn[k_]++; } return; }
    if (c->sb_on) { sb_up_pre(c, r, a->buffer, a->offset, a->offset + a->bytes);   /* w47 SB (dev, OFF): scoped barrier before, the closing one owed (sb_post_flush) */
        VkBufferCopy bc = {c->stage_used, a->offset, a->bytes}; vkCmdCopyBuffer(c->cb, c->stage, r->buf, 1, &bc); if (gsh) vkCmdCopyBuffer(c->cb, c->stage, gsh->buf, 1, &bc);
        c->stage_used += (a->bytes + 15) & ~15ull; c->st.uploads_bytes += a->bytes; { u32 k_ = a->bytes <= 4096 ? 4 : a->bytes <= 65536 ? 5 : a->bytes <= (1u << 20) ? 6 : 7; udr_upb[1] += a->bytes; udr_upn[1]++; udr_upb[k_] += a->bytes; udr_upn[k_]++; } return; }
    full_barrier(c); c->st.barriers_auto++;   /* uploads are ordered after everything before them ... */
    VkBufferCopy bc = {c->stage_used, a->offset, a->bytes}; vkCmdCopyBuffer(c->cb, c->stage, r->buf, 1, &bc); if (gsh) vkCmdCopyBuffer(c->cb, c->stage, gsh->buf, 1, &bc);
    full_barrier(c); c->st.barriers_auto++;   /* ... and visible to everything after them */
    c->stage_used += (a->bytes + 15) & ~15ull; c->st.uploads_bytes += a->bytes; { u32 k_ = a->bytes <= 4096 ? 4 : a->bytes <= 65536 ? 5 : a->bytes <= (1u << 20) ? 6 : 7; udr_upb[1] += a->bytes; udr_upn[1]++; udr_upb[k_] += a->bytes; udr_upn[k_]++; }
}
static void op_image_write(UdrCtx *c, const UdrImageWrite *a, const u8 *data, u64 avail) {
    Res *r = res_get(c, a->image, R_IMAGE);
    u32 mip = a->mip & ~UDR_WRITE_STENCIL; int sten = (a->mip & UDR_WRITE_STENCIL) != 0;
    if (!r || a->bytes > avail || mip >= r->mips || a->layer >= r->layers || !a->w || !a->h || (sten && !(r->aspect & VK_IMAGE_ASPECT_STENCIL_BIT))) { fail(c, "IMAGE_WRITE: bad image or region", 0, a->image); return; }
    FmtInfo fs = g_fmt[r->fmt]; if (sten) { fs.bytes = 1; fs.block = 1; fs.aspect = VK_IMAGE_ASPECT_STENCIL_BIT | VK_IMAGE_ASPECT_DEPTH_BIT; }
    const FmtInfo *fi = &fs;
    u32 bw = (a->w + fi->block - 1) / fi->block, bh = (a->h + fi->block - 1) / fi->block, d = a->d ? a->d : 1;
    u64 need = (u64)a->row_bytes * bh * d;
    if (c->in_pass) { fail(c, "IMAGE_WRITE inside a pass", 0, a->image); return; }
    if (a->row_bytes < (u64)bw * fi->bytes || need > a->bytes || (a->row_bytes % fi->bytes)) { fail(c, "IMAGE_WRITE: data too small", 0, a->image); return; }
    if (!stage_ensure(c, (need + 15) & ~15ull) || !begin(c)) return;
    m_copy(c->stage_map + c->stage_used, data, need);
    if (c->sb_on) sb_up_pre(c, r, a->image, 0, ~0ull); else {   /* w47 SB (dev, OFF) */
    full_barrier(c); c->st.barriers_auto++; }
    VkBufferImageCopy bic = {c->stage_used, a->row_bytes / fi->bytes * fi->block, bh * fi->block, {sten ? VK_IMAGE_ASPECT_STENCIL_BIT : fi->aspect & ~VK_IMAGE_ASPECT_STENCIL_BIT, mip, a->layer, 1},
        {(i32)a->x, (i32)a->y, (i32)a->z}, {a->w, a->h, d}};
    vkCmdCopyBufferToImage(c->cb, c->stage, r->img, VK_IMAGE_LAYOUT_GENERAL, 1, &bic);
    if (!c->sb_on) {   /* w47 SB: the closing barrier is owed (sb_post_flush) */
    full_barrier(c); c->st.barriers_auto++; }
    c->stage_used += (need + 15) & ~15ull; c->st.uploads_bytes += need; udr_upb[2] += need; udr_upn[2]++;
}
static void op_buffer_fill(UdrCtx *c, const UdrBufferFill *a) {
    Res *r = res_get(c, a->buffer, R_BUFFER);
    if (!r || a->offset + a->bytes > r->size || (a->offset & 3)) { fail(c, "BUFFER_FILL: bad buffer or range", 0, a->buffer); return; }
    gd_inval(c, a->buffer, a->offset, a->bytes ? a->bytes : r->size - a->offset);
    if (c->in_pass) { fail(c, "BUFFER_FILL inside a pass", 0, a->buffer); return; }
    if (!begin(c)) return;
    sb_xfer(c, 0, 0, 0, r, a->offset, a->bytes ? a->offset + ((a->bytes + 3) & ~3ull) : r->size);   /* w47 SB (off: returns) */
    vkCmdFillBuffer(c->cb, r->buf, a->offset, a->bytes ? ((a->bytes + 3) & ~3ull) : VK_WHOLE_SIZE, a->value);
    mark_write(c, r, UDR_OP_BUFFER_FILL, 0);
}
static void op_buffer_copy(UdrCtx *c, const UdrBufferCopy *a) {
    Res *s = res_get(c, a->src, R_BUFFER), *d = res_get(c, a->dst, R_BUFFER);
    if (!s || !d || a->src_offset + a->bytes > s->size || a->dst_offset + a->bytes > d->size) { fail(c, "BUFFER_COPY: bad buffers or range", 0, a->src); return; }
    gd_inval(c, a->dst, a->dst_offset, a->bytes);
    if (c->in_pass) { fail(c, "BUFFER_COPY inside a pass", 0, a->src); return; }
    if (!begin(c)) return;
    check_read(c, a->src, s, UDR_OP_BUFFER_COPY, 0);
    sb_xfer(c, s, a->src_offset, a->src_offset + a->bytes, d, a->dst_offset, a->dst_offset + a->bytes);   /* w47 SB (off: returns) */
    VkBufferCopy bc = {a->src_offset, a->dst_offset, a->bytes}; vkCmdCopyBuffer(c->cb, s->buf, d->buf, 1, &bc); udr_upb[3] += a->bytes; udr_upn[3]++;   /* n269 UPSTAT */
    mark_write(c, d, UDR_OP_BUFFER_COPY, 0);
}
static void op_image_to_buffer(UdrCtx *c, const UdrImageToBuffer *a) {
    Res *s = res_get(c, a->image, R_IMAGE), *d = res_get(c, a->buffer, R_BUFFER);
    int dep = s && (s->aspect & VK_IMAGE_ASPECT_DEPTH_BIT);   /* C5: a depth image copies its DEPTH aspect (D16: 2 bytes a texel, D32 / D32 + S8: 4 bytes; core Vulkan) */
    u64 tb = !s ? 0 : !dep ? g_fmt[s->fmt].bytes : (s->fmt == UDR_FMT_D16_UNORM || s->fmt == UDR_FMT_D16_UNORM_S8_UINT) ? 2 : 4;
    if (!s || !d || !a->w || !a->h || a->mip >= s->mips || a->layer >= s->layers || a->w > s->w || a->h > s->h || a->row_texels < a->w || (!dep && g_fmt[s->fmt].block != 1)
        || a->offset + ((u64)a->row_texels * (a->h - 1) + a->w) * tb > d->size) { fail(c, "IMAGE_TO_BUFFER: bad image, buffer or range", 0, a->image); return; }
    gd_inval(c, a->buffer, a->offset, ((u64)a->row_texels * (a->h - 1) + a->w) * tb);
    if (c->in_pass) { fail(c, "IMAGE_TO_BUFFER inside a pass", 0, a->image); return; }
    if (!begin(c)) return;
    check_read(c, a->image, s, UDR_OP_IMAGE_TO_BUFFER, 0);
    VkBufferImageCopy bic = {a->offset, a->row_texels, 0, {dep ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, a->mip, a->layer, 1}, {0, 0, 0}, {a->w, a->h, 1}};
    sb_xfer(c, s, 0, ~0ull, d, a->offset, a->offset + ((u64)a->row_texels * (a->h - 1) + a->w) * tb);   /* w47 SB (off: returns) */
    vkCmdCopyImageToBuffer(c->cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->buf, 1, &bic);
    mark_write(c, d, UDR_OP_IMAGE_TO_BUFFER, 0);
}
static void op_buffer_to_image(UdrCtx *c, const UdrImageToBuffer *a) {   /* C5: buffer -> colour image (rows of row_texels texels) */
    Res *d = res_get(c, a->image, R_IMAGE), *s = res_get(c, a->buffer, R_BUFFER);
    int dep = d && (d->aspect & VK_IMAGE_ASPECT_DEPTH_BIT);   /* w60_208: a depth image takes its depth aspect (4 bytes per texel for D32 / D32S8, 2 for D16) */
    u64 tb = d ? (dep ? (d->fmt == UDR_FMT_D16_UNORM || d->fmt == UDR_FMT_D16_UNORM_S8_UINT ? 2 : 4) : g_fmt[d->fmt].bytes) : 0;
    if (!s || !d || !a->w || !a->h || a->mip >= d->mips || a->layer >= d->layers || a->w > d->w || a->h > d->h || a->row_texels < a->w || (!dep && g_fmt[d->fmt].block != 1)
        || a->offset + ((u64)a->row_texels * (a->h - 1) + a->w) * tb > s->size) { fail(c, "BUFFER_TO_IMAGE: bad image, buffer or range", 0, a->image); return; }
    if (c->in_pass) { fail(c, "BUFFER_TO_IMAGE inside a pass", 0, a->image); return; }
    if (!begin(c)) return;
    check_read(c, a->buffer, s, UDR_OP_BUFFER_TO_IMAGE, 0);
    VkBufferImageCopy bic = {a->offset, a->row_texels, 0, {dep ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, a->mip, a->layer, 1}, {0, 0, 0}, {a->w, a->h, 1}};
    sb_xfer(c, s, a->offset, a->offset + ((u64)a->row_texels * (a->h - 1) + a->w) * tb, d, 0, ~0ull);   /* w47 SB (off: returns) */
    vkCmdCopyBufferToImage(c->cb, s->buf, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &bic);
    mark_write(c, d, UDR_OP_BUFFER_TO_IMAGE, 0);
}
static void op_image_copy(UdrCtx *c, const UdrImageCopy *a) {
    Res *s = res_get(c, a->src, R_IMAGE), *d = res_get(c, a->dst, R_IMAGE);
    if (!s || !d || a->src_mip >= s->mips || a->dst_mip >= d->mips) { fail(c, "IMAGE_COPY: bad images", 0, a->src); return; }
    if (c->in_pass) { fail(c, "IMAGE_COPY inside a pass", 0, a->src); return; }
    if (!begin(c)) return;
    check_read(c, a->src, s, UDR_OP_IMAGE_COPY, 0);
    sb_xfer(c, s, 0, ~0ull, d, 0, ~0ull);   /* w47 SB (off: returns) */
    if (s->fmt != d->fmt && s->aspect == VK_IMAGE_ASPECT_COLOR_BIT && d->aspect == VK_IMAGE_ASPECT_COLOR_BIT) {   /* w60_174: formats differ (e.g. B8G8R8A8 -> R8G8B8A8): a blit converts per channel (both formats are mandatory blit formats) */
        VkImageBlit bl = {{s->aspect, a->src_mip, a->src_layer, 1}, {{(i32)a->sx, (i32)a->sy, 0}, {(i32)(a->sx + a->w), (i32)(a->sy + a->h), 1}},
                          {d->aspect, a->dst_mip, a->dst_layer, 1}, {{(i32)a->dx, (i32)a->dy, 0}, {(i32)(a->dx + a->w), (i32)(a->dy + a->h), 1}}};
        vkCmdBlitImage(c->cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_NEAREST);
        mark_write(c, d, UDR_OP_IMAGE_COPY, 0); return; }
    VkImageCopy ic = {{s->aspect, a->src_mip, a->src_layer, 1}, {(i32)a->sx, (i32)a->sy, 0}, {d->aspect, a->dst_mip, a->dst_layer, 1}, {(i32)a->dx, (i32)a->dy, 0}, {a->w, a->h, 1}};
    vkCmdCopyImage(c->cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &ic);
    mark_write(c, d, UDR_OP_IMAGE_COPY, 0);
}
static void op_image_clear(UdrCtx *c, const UdrImageClear *a) {
    Res *r = res_get(c, a->image, R_IMAGE);
    if (!r || a->mip >= r->mips || a->layer >= r->layers) { fail(c, "IMAGE_CLEAR: bad image", 0, a->image); return; }
    if (c->in_pass) { fail(c, "IMAGE_CLEAR inside a pass", 0, a->image); return; }
    if (!begin(c)) return;
    sb_xfer(c, 0, 0, 0, r, 0, ~0ull);   /* w47 SB (off: returns) */
    VkImageSubresourceRange sr = {r->aspect, a->mip, 1, a->layer, 1};
    if (r->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) { VkClearDepthStencilValue v = {a->depth, a->stencil}; vkCmdClearDepthStencilImage(c->cb, r->img, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &sr); }
    else { VkClearColorValue v; m_copy(v.float32, a->color, 16); vkCmdClearColorImage(c->cb, r->img, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &sr); }
    mark_write(c, r, UDR_OP_IMAGE_CLEAR, 0);
}

/* ---------------------------------------------------------------- passes */
static const VkAttachmentLoadOp k_load[] = {VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_DONT_CARE};
static void end_pass_if_open(UdrCtx *c) {
    if (!c->in_pass) return;
    vkCmdEndRendering(c->cb); c->in_pass = 0;
    for (u32 i = 0; i < c->pass.ncolor; i++) { Res *r = res_get(c, c->pass.color[i].image, R_IMAGE); if (r) mark_write(c, r, UDR_OP_END_PASS, 0); }
    if (c->pass.depth.image && !c->pass.depth.read_only) { Res *r = res_get(c, c->pass.depth.image, R_IMAGE); if (r) mark_write(c, r, UDR_OP_END_PASS, 0); }
}
static void op_begin_pass(UdrCtx *c, const UdrBeginPass *a) {
    if (c->in_pass) { fail(c, "BEGIN_PASS while a pass is open", 0, c->cmd); end_pass_if_open(c); }
    if (a->ncolor > UDR_MAX_TARGETS || !a->width || !a->height) { fail(c, "BEGIN_PASS: bad description", 0, c->cmd); return; }
    if (!begin(c)) return;
    /* Render-target writes are ordered on the PS4 without any request from the game (the colour / depth pipeline
       keeps draw order), also from one "pass" to the next. Vulkan needs a barrier between two renderings that use the
       same attachment, so the backend adds it. (Reading a render target as a texture is different: there the game
       asks for a cache flush, and the IR must contain the barrier.) */
    int need = 0;
    for (u32 i = 0; i < a->ncolor; i++) { Res *r = res_get(c, a->color[i].image, R_IMAGE); if (r && r->wr_epoch == c->epoch && r->wr_op == UDR_OP_END_PASS) need = 1; }
    if (a->depth.image) { Res *r = res_get(c, a->depth.image, R_IMAGE); if (r && r->wr_epoch == c->epoch && r->wr_op == UDR_OP_END_PASS) need = 1; }
    if (c->sb_on) { sb_pass_barrier(c, a, need); sb_pass_mark(c, a); } else   /* w47 SB (dev, OFF) */
    if (need) { full_barrier(c); c->st.barriers_auto++; }
    VkRenderingAttachmentInfo ca[UDR_MAX_TARGETS], da; m_zero(&da, sizeof da);
    for (u32 i = 0; i < a->ncolor; i++) {
        const UdrColorTarget *t = &a->color[i];
        if (!t->image) {   /* an unused slot (a gap in the PS4 MRT list): no image view, nothing loaded or stored */
            VkRenderingAttachmentInfo none = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, 0, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL, VK_RESOLVE_MODE_NONE, 0, VK_IMAGE_LAYOUT_UNDEFINED,
                VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, {{{0}}}};
            ca[i] = none; continue;
        }
        Res *r = res_get(c, t->image, R_IMAGE);
        if (!r || !(r->usage & UDR_USE_COLOR)) { fail(c, "BEGIN_PASS: color target is not a color image", 0, t->image); return; }
        if (t->load == UDR_LOAD_LOAD && r->wr_op != UDR_OP_END_PASS) check_read(c, t->image, r, UDR_OP_BEGIN_PASS, 0);
        VkRenderingAttachmentInfo ai = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, 0, image_view(c, r, t->mip, 1, t->layer, 1, t->view_format < UDR_FMT_COUNT ? t->view_format : 0, 1, 0), VK_IMAGE_LAYOUT_GENERAL,
            VK_RESOLVE_MODE_NONE, 0, VK_IMAGE_LAYOUT_UNDEFINED, k_load[t->load % 3], t->store == UDR_STORE_DONTCARE ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE, {{{0}}}};
        m_copy(ai.clearValue.color.float32, t->clear, 16);
        ca[i] = ai;
    }
    int has_d = a->depth.image != 0, has_s = 0;
    if (has_d) {
        const UdrDepthTarget *t = &a->depth; Res *r = res_get(c, t->image, R_IMAGE);
        if (!r || !(r->usage & UDR_USE_DEPTH)) { fail(c, "BEGIN_PASS: depth target is not a depth image", 0, t->image); return; }
        if (t->load == UDR_LOAD_LOAD && r->wr_op != UDR_OP_END_PASS) check_read(c, t->image, r, UDR_OP_BEGIN_PASS, 0);
        has_s = (r->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
        VkRenderingAttachmentInfo ai = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, 0, image_view(c, r, t->mip, 1, t->layer, 1, 0, 1, 0), VK_IMAGE_LAYOUT_GENERAL,
            VK_RESOLVE_MODE_NONE, 0, VK_IMAGE_LAYOUT_UNDEFINED, k_load[t->load % 3], t->store == UDR_STORE_DONTCARE ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE, {{{0}}}};
        ai.clearValue.depthStencil.depth = t->clear_depth; ai.clearValue.depthStencil.stencil = t->clear_stencil;
        da = ai;
    }
    VkRenderingAttachmentInfo sa = da;
    if (has_s) { sa.loadOp = k_load[a->depth.stencil_load % 3]; sa.storeOp = a->depth.stencil_store == UDR_STORE_DONTCARE ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE; }
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, 0, 0, {{0, 0}, {a->width, a->height}}, 1, 0, a->ncolor, ca, has_d ? &da : 0, has_s ? &sa : 0};
    gpc_mark(c, 1);   /* w50 GPUCAT: pass work from here (its barrier counted before) */
    vkCmdBeginRendering(c->cb, &ri);
    c->in_pass = 1; c->pass = *a; c->have_viewport = c->have_scissor = 0; c->pipe_bound = 0; c->st.passes++;
}

/* ---------------------------------------------------------------- draws */
static int bind_for_command(UdrCtx *c, Res *p, u32 op) {
    if (!c->pipe_bound) { vkCmdBindPipeline(c->cb, p->compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS, p->pipe); c->pipe_bound = 1; c->binds_dirty = c->push_dirty = 1; }
    /* hazards: everything this command reads */
    for (u32 i = 0; i < p->nbind; i++) {
        const UdrBindingDesc *bd = &p->bind[i];
        if (bd->binding >= UDR_MAX_BINDINGS || !(c->bind_valid & (1ull << bd->binding))) { fail(c, "draw/dispatch: pipeline binding not bound", 0, bd->binding); return 0; }
        const UdrBinding *b = &c->binds[bd->binding];
        Res *r = b->type == UDR_BIND_SAMPLER ? 0 : res_get(c, b->id, (b->type == UDR_BIND_UNIFORM_BUFFER || b->type == UDR_BIND_STORAGE_BUFFER) ? R_BUFFER : R_IMAGE);
        if (b->type != UDR_BIND_SAMPLER && !r) { fail(c, "draw/dispatch: bound resource does not exist", 0, b->id); return 0; }
        u32 acc = bd->access ? bd->access : (bd->type == UDR_BIND_STORAGE_BUFFER || bd->type == UDR_BIND_STORAGE_IMAGE) ? (UDR_ACCESS_READ | UDR_ACCESS_WRITE) : UDR_ACCESS_READ;
        if (r && (acc & (UDR_ACCESS_READ | UDR_ACCESS_ATOMIC))) check_read(c, b->id, r, op, (acc & UDR_ACCESS_ATOMIC) && !(acc & UDR_ACCESS_READ));
        if (r && c->sb_on) sb_mark_bind(c, p, bd, b);   /* w47 SB */
        if (r && c->in_pass) {   /* sampling an attachment of the open pass: a feedback loop the IR must not contain */
            for (u32 k = 0; k < c->pass.ncolor; k++) if (c->pass.color[k].image == b->id) { fail(c, "draw reads an image that is a color target of the open pass", 0, b->id); return 0; }
        }
    }
    if (c->binds_dirty && p->nbind) {
        if (c->dsets_in_pool >= 4000) { fail(c, "descriptor pool exhausted within one submit", 0, c->cmd); return 0; }
        VkDescriptorSet ds; VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, 0, c->dpool, 1, &p->dsl};
        VkResult vr = vkAllocateDescriptorSets(c->dev, &ai, &ds); if (vr) { fail(c, "vkAllocateDescriptorSets", vr, 0); return 0; }
        c->dsets_in_pool++; c->st.descriptor_sets++;
        VkWriteDescriptorSet w[UDR_MAX_BINDINGS]; VkDescriptorImageInfo ii[UDR_MAX_BINDINGS]; VkDescriptorBufferInfo bi[UDR_MAX_BINDINGS];
        for (u32 i = 0; i < p->nbind; i++) {
            const UdrBinding *b = &c->binds[p->bind[i].binding];
            if (b->type != p->bind[i].type) { fail(c, "draw/dispatch: binding type differs from the pipeline layout", 0, p->bind[i].binding); return 0; }
            VkWriteDescriptorSet x = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, ds, p->bind[i].binding, 0, 1, k_desc[b->type], 0, 0, 0};
            if (b->type == UDR_BIND_UNIFORM_BUFFER || b->type == UDR_BIND_STORAGE_BUFFER) {
                Res *r = res_get(c, b->id, R_BUFFER);
                bi[i].buffer = r->buf; bi[i].offset = b->offset; bi[i].range = b->range ? b->range : VK_WHOLE_SIZE; x.pBufferInfo = &bi[i];
            } else {
                Res *r = b->type == UDR_BIND_SAMPLER ? 0 : res_get(c, b->id, R_IMAGE);
                Res *s = (b->type == UDR_BIND_SAMPLER) ? res_get(c, b->id, R_SAMPLER) : (b->type == UDR_BIND_COMBINED) ? res_get(c, b->sampler, R_SAMPLER) : 0;
                if ((b->type == UDR_BIND_SAMPLER || b->type == UDR_BIND_COMBINED) && !s) { fail(c, "draw/dispatch: sampler does not exist", 0, b->sampler); return 0; }
                ii[i].sampler = s ? s->smp : 0;
                ii[i].imageView = r ? image_view(c, r, b->base_mip, b->mip_count, b->base_layer, b->layer_count, b->view_format, 0, b->type == UDR_BIND_STORAGE_IMAGE ? 0 : b->swizzle) : 0;
                ii[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL; x.pImageInfo = &ii[i];
            }
            w[i] = x;
        }
        vkUpdateDescriptorSets(c->dev, p->nbind, w, 0, 0);
        vkCmdBindDescriptorSets(c->cb, p->compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS, p->layout, 0, 1, &ds, 0, 0);
        c->binds_dirty = 0;
    }
    if (c->push_dirty && p->push_bytes) {
        vkCmdPushConstants(c->cb, p->layout, p->pstages ? p->pstages : p->compute ? VK_SHADER_STAGE_COMPUTE_BIT : (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT), 0, p->push_bytes, c->push);
        c->push_dirty = 0;
    }
    return 1;
}
static void after_command(UdrCtx *c, Res *p, u32 op) {   /* storage writes of this command */
    for (u32 i = 0; i < p->nbind; i++) {
        const UdrBindingDesc *bd = &p->bind[i];
        u32 acc = bd->access ? bd->access : (bd->type == UDR_BIND_STORAGE_BUFFER || bd->type == UDR_BIND_STORAGE_IMAGE) ? (UDR_ACCESS_READ | UDR_ACCESS_WRITE) : UDR_ACCESS_READ;
        if (!(acc & (UDR_ACCESS_WRITE | UDR_ACCESS_ATOMIC))) continue;
        const UdrBinding *b = &c->binds[bd->binding];
        Res *r = res_get(c, b->id, (b->type == UDR_BIND_STORAGE_BUFFER) ? R_BUFFER : R_IMAGE);
        if (r) mark_write(c, r, op, !(acc & UDR_ACCESS_WRITE));
    }
}
static Res *cur_pipeline(UdrCtx *c, int compute) {
    Res *p = res_get(c, c->cur_pipe, R_PIPELINE);
    if (!p) { fail(c, "draw/dispatch without a pipeline", 0, c->cmd); return 0; }
    if (p->compute != compute) { fail(c, compute ? "dispatch with a graphics pipeline" : "draw with a compute pipeline", 0, c->cur_pipe); return 0; }
    return p;
}
static int draw_prologue(UdrCtx *c, Res **pp, u32 op) {
    if (!c->in_pass) { fail(c, "draw outside a pass", 0, c->cmd); return 0; }
    Res *p = cur_pipeline(c, 0); if (!p) return 0;
    if (p->ncolor != c->pass.ncolor) { fail(c, "draw: pipeline target count differs from the pass", 0, c->cur_pipe); return 0; }
    for (u32 i = 0; i < p->ncolor; i++) { Res *t = res_get(c, c->pass.color[i].image, R_IMAGE); u32 vf = c->pass.color[i].view_format ? c->pass.color[i].view_format : t ? t->fmt : 0;
        if (t && vf != p->color_format[i]) { fail(c, "draw: pipeline target format differs from the pass", 0, i); return 0; }
        if (!c->pass.color[i].image && p->color_format[i] != UDR_FMT_UNDEFINED) { fail(c, "draw: pipeline writes a target slot the pass leaves empty", 0, i); return 0; } }
    if (!c->have_viewport) { VkViewport v = {0, 0, (f32)c->pass.width, (f32)c->pass.height, 0, 1}; vkCmdSetViewport(c->cb, 0, 1, &v); c->have_viewport = 1; }
    if (!c->have_scissor) { VkRect2D s = {{0, 0}, {c->pass.width, c->pass.height}}; vkCmdSetScissor(c->cb, 0, 1, &s); c->have_scissor = 1; }
    if (!bind_for_command(c, p, op)) return 0;
    *pp = p; return 1;
}
static void op_draw(UdrCtx *c, const UdrDraw *a) {
    Res *p; if (!draw_prologue(c, &p, UDR_OP_DRAW)) { g_udr_rej_draw++; return; }
    vkCmdDraw(c->cb, a->vertex_count, a->instance_count ? a->instance_count : 1, a->first_vertex, a->first_instance);
    after_command(c, p, UDR_OP_DRAW); c->st.draws++;
}
static void op_draw_indexed(UdrCtx *c, const UdrDrawIndexed *a) {
    Res *ib = res_get(c, a->index_buffer, R_BUFFER);
    if (!ib || a->offset + (u64)(a->first_index + a->index_count) * (a->index_32bit ? 4 : 2) > ib->size) { fail(c, "DRAW_INDEXED: bad index buffer or range", 0, a->index_buffer); return; }
    Res *p; if (!draw_prologue(c, &p, UDR_OP_DRAW_INDEXED)) { g_udr_rej_draw++; return; }
    check_read(c, a->index_buffer, ib, UDR_OP_DRAW_INDEXED, 0);
    sb_mark(c, ib, 0, a->offset, ib->size, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT);   /* w47 SB (off: returns) */
    vkCmdBindIndexBuffer(c->cb, ib->buf, a->offset, a->index_32bit ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
    vkCmdDrawIndexed(c->cb, a->index_count, a->instance_count ? a->instance_count : 1, a->first_index, a->vertex_offset, a->first_instance);
    after_command(c, p, UDR_OP_DRAW_INDEXED); c->st.draws++;
}
static void op_dispatch(UdrCtx *c, const UdrDispatch *a) {
    if (c->in_pass) { fail(c, "dispatch inside a pass", 0, c->cmd); return; }
    if (!begin(c)) return;
    Res *p = cur_pipeline(c, 1);
    if (p && c->sb_on && c->sb_seg != c->sb_fseg && sb_pipe_conf(c, p, c->binds, c->bind_valid, c->sb_seg)) { full_barrier(c); c->st.barriers_auto++; SBN(c, SB_CU_OP); }   /* w47 SB */
    if (!p || !bind_for_command(c, p, UDR_OP_DISPATCH)) { g_udr_rej_disp++; return; }
    vkCmdDispatch(c->cb, a->x, a->y, a->z);
    after_command(c, p, UDR_OP_DISPATCH); c->st.dispatches++;
}
static void op_barrier(UdrCtx *c, const UdrBarrier *a, const UdrId *ids, u64 avail) {
    if (c->in_pass) { fail(c, "BARRIER inside a pass (end the pass first)", 0, c->cmd); return; }
    if (!begin(c)) return;
    full_barrier(c); c->st.barriers_ir++;
    if (a->kind == UDR_BARRIER_ALL || !a->count) { c->epoch++; return; }
    for (u32 i = 0; i < a->count && (u64)(i + 1) * 4 <= avail; i++) { if (ids[i] < c->nres) c->res[ids[i]].wr_epoch = 0; }
}
/* n434 FRING (agent GROUND, dev; only fed with --ngf-c5-probe-from 883): 48 x 27 single texels of a pass's colour target copied into a
   host ring of 2048 slots. No submit and no CPU wait: the runtime reads it only after the exposure target has spiked (white menu flash). */
void *volatile udr_fring_map; unsigned udr_fring_info[2048][3];
static void fring_copy(UdrCtx *c, Res *r, const UdrReadback *a, u32 q) {
    static VkBuffer b; static VkDeviceMemory m; static VkBufferImageCopy bic[48 * 27]; static int dead;
    const FmtInfo *fi = &g_fmt[r->fmt]; u32 w = r->w >> a->mip, h = r->h >> a->mip; const u64 ss = 48 * 27 * 8;
    udr_fring_info[q][0] = 0;
    if (dead || w < 480 || h < 27 || fi->block != 1 || fi->bytes > 8 || !(fi->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) return;
    if (!b) { VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, ss * 2048, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, 0};
        void *p = 0; dead = 1;
        if (vkCreateBuffer(c->dev, &bci, 0, &b)) return;
#ifdef UDR_WITH_VMA
        if (c->vma) { void *va = 0; if (vma_host_buf(c, b, &m, &p, &va)) return; } else
#endif
        { VkMemoryRequirements mr; vkGetBufferMemoryRequirements(c->dev, b, &mr);
          int t = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
          if (t < 0) t = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
          VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr.size, (u32)t};
          if (t < 0 || sim_alloc(c, &mai, &m) || vkBindBufferMemory(c->dev, b, m, 0) || vkMapMemory(c->dev, m, 0, VK_WHOLE_SIZE, 0, &p)) return; }
        dead = 0; __atomic_store_n(&udr_fring_map, p, __ATOMIC_RELEASE); }
    if (!begin(c)) return;
    full_barrier(c); c->st.barriers_auto++;
    for (u32 y = 0; y < 27; y++) for (u32 x = 0; x < 48; x++) { VkBufferImageCopy v = {q * ss + (u64)(y * 48 + x) * fi->bytes, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, a->mip, a->layer, 1},
        {(int)(x * w / 48 + w / 96), (int)(y * h / 27 + h / 54), 0}, {1, 1, 1}}; bic[y * 48 + x] = v; }
    vkCmdCopyImageToBuffer(c->cb, r->img, VK_IMAGE_LAYOUT_GENERAL, b, 48 * 27, bic);
    { VkMemoryBarrier hr = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT}; vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hr, 0, 0, 0, 0); }
    udr_fring_info[q][0] = w; udr_fring_info[q][1] = h; udr_fring_info[q][2] = r->fmt;
}
static void op_readback(UdrCtx *c, const UdrReadback *a) {
    Res *r = res_get(c, a->image, R_IMAGE);
    if (!r || a->mip >= r->mips || (a->layer != UDR_READBACK_ALL && a->layer >= r->layers)) { fail(c, "READBACK: bad image", 0, a->image); return; }
    if (c->in_pass) { fail(c, "READBACK inside a pass", 0, a->image); return; }
    if ((a->tag & 0xFFFFF000u) == 0x4E500000u) { if (a->layer != UDR_READBACK_ALL) fring_copy(c, r, a, a->tag & 2047); return; }   /* n434 FRING */
    const FmtInfo *fi = &g_fmt[r->fmt];
    u32 w = r->w >> a->mip, h = r->h >> a->mip; if (!w) w = 1; if (!h) h = 1;
    u32 bw = (w + fi->block - 1) / fi->block, bh = (h + fi->block - 1) / fi->block;
    u64 bytes = (u64)bw * bh * fi->bytes;
    if (a->layer == UDR_READBACK_ALL) {   /* whole level: all layers / slices, then stencil */
        u32 layers = r->layers ? r->layers : 1, d3 = r->type == UDR_IMG_3D ? (r->d >> a->mip ? r->d >> a->mip : 1) : 1;
        u64 main = bytes * layers * d3, sten = (fi->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ? (u64)w * h * layers * d3 : 0;
        if (!submit_wait(c) || !stage_ensure(c, main + sten) || !begin(c)) return;
        full_barrier(c); c->st.barriers_auto++;
        VkBufferImageCopy bic = {0, 0, 0, {fi->aspect & ~VK_IMAGE_ASPECT_STENCIL_BIT, a->mip, 0, r->type == UDR_IMG_3D ? 1 : layers}, {0, 0, 0}, {w, h, d3}};
        vkCmdCopyImageToBuffer(c->cb, r->img, VK_IMAGE_LAYOUT_GENERAL, c->stage, 1, &bic);
        if (sten) { bic.bufferOffset = main; bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT; vkCmdCopyImageToBuffer(c->cb, r->img, VK_IMAGE_LAYOUT_GENERAL, c->stage, 1, &bic); }
        { VkMemoryBarrier hr_ = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT}; vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hr_, 0, 0, 0, 0); }   /* audit w5 F3: the copy's writes made available to the host before the wait (a fence / semaphore wait is no host domain operation) */
        if (!submit_wait(c)) return;
        if (c->h.readback) c->h.readback(c->h.user, a->tag, w, h, r->fmt, c->stage_map, main + sten);
        return;
    }
    if (udr_async_readback && c->async && c->narb < 16 && !(fi->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) && begin(c) && ((c->stage_used + 255) & ~255ull) + bytes <= c->stage_size) {   /* w50 ARB (dev): no GPU drain */
        u64 off = (c->stage_used + 255) & ~255ull;
        full_barrier(c); c->st.barriers_auto++;
        VkBufferImageCopy bic = {off, 0, 0, {fi->aspect, a->mip, a->layer, 1}, {0, 0, 0}, {w, h, 1}};
        vkCmdCopyImageToBuffer(c->cb, r->img, VK_IMAGE_LAYOUT_GENERAL, c->stage, 1, &bic);
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, 0, 0, 0);
        c->stage_used = off + bytes; c->arb[c->narb].tag = a->tag; c->arb[c->narb].w = w; c->arb[c->narb].h = h; c->arb[c->narb].fmt = r->fmt; c->arb[c->narb].off = off; c->arb[c->narb].bytes = bytes; c->narb++;
        udr_async_rb_n++; return; }
    if (!submit_wait(c) || !stage_ensure(c, bytes) || !begin(c)) return;
    full_barrier(c); c->st.barriers_auto++;   /* readbacks are ordered after everything before them */
    VkBufferImageCopy bic = {0, 0, 0, {fi->aspect & ~VK_IMAGE_ASPECT_STENCIL_BIT, a->mip, a->layer, 1}, {0, 0, 0}, {w, h, 1}};
    vkCmdCopyImageToBuffer(c->cb, r->img, VK_IMAGE_LAYOUT_GENERAL, c->stage, 1, &bic);
    { VkMemoryBarrier hr_ = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT}; vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hr_, 0, 0, 0, 0); }   /* audit w5 F3: the copy's writes made available to the host before the wait (a fence / semaphore wait is no host domain operation) */
    if (!submit_wait(c)) return;
    if (c->h.readback) c->h.readback(c->h.user, a->tag, w, h, r->fmt, c->stage_map, bytes);
}

/* w60_221 (P1d): the host ring (host-visible + coherent, cached when the device has it; core Vulkan on every vendor) */
#define HRB(c) ((c)->hring_bytes ? (c)->hring_bytes : (udr_u64)UDR_HOST_RING_BYTES)   /* w60_259 B */
static int hring_ensure(UdrCtx *c) {
    if (c->hring) return 1;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, HRB(c), VK_BUFFER_USAGE_TRANSFER_DST_BIT | (c->gd_kept ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT : 0), VK_SHARING_MODE_EXCLUSIVE, 0, 0};   /* w47 G-DIFF: + storage */
    VkResult r = vkCreateBuffer(c->dev, &bci, 0, &c->hring); if (r) { c->hring = 0; fail(c, "host ring buffer", r, HRB(c)); return 0; }
#ifdef UDR_WITH_VMA
    if (c->vma) { void *p = 0; if ((r = vma_host_buf(c, c->hring, &c->hring_mem, &p, &c->hring_va))) { vkDestroyBuffer(c->dev, c->hring, 0); c->hring = 0; fail(c, "host ring memory (VMA)", r, HRB(c)); return 0; }
        __atomic_store_n(&c->hring_map, p, __ATOMIC_RELEASE); return 1; }   /* w46 M4 */
#endif
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(c->dev, c->hring, &mr);
    int t = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (t < 0) t = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr.size, (u32)t};
    if (t < 0 || (r = sim_alloc(c, &mai, &c->hring_mem))) { vkDestroyBuffer(c->dev, c->hring, 0); c->hring = 0; fail(c, "host ring memory", r, HRB(c)); return 0; }
    vkBindBufferMemory(c->dev, c->hring, c->hring_mem, 0);
    void *p = 0; r = vkMapMemory(c->dev, c->hring_mem, 0, VK_WHOLE_SIZE, 0, &p);
    if (r) { vkDestroyBuffer(c->dev, c->hring, 0); sim_free(c, c->hring_mem); c->hring = 0; fail(c, "map host ring", r, 0); return 0; }
    __atomic_store_n(&c->hring_map, p, __ATOMIC_RELEASE); return 1;
}
/* ---------------------------------------------------------------- w47 G-DIFF (--ngf-mem-gdiff, dev, OFF; user 10.64 / 10.65)
   Write-back pieces of the kept region are compared on the GPU with a shadow of what was last copied out (or of what we last wrote
   there ourselves: those pages are 'not valid' and copied whole). Only changed 4 KB pages reach the host ring; a flag per page says
   which. Everything runs in command order on this thread, so the shadow's validity follows the order of the GPU work exactly. */
int udr_set_gdiff(UdrCtx *c, UdrId ring, UdrId shadow, udr_u64 kept, udr_u32 nf) {
    if (!c || c->hring || c->gd_kept || !ring || !shadow || !kept || (kept & 4095) || !nf) return 0;
    c->gd_valid = (u8 *)c->h.alloc(kept >> 12); if (!c->gd_valid) return 0; for (u64 i_ = 0; i_ < (kept >> 12); i_++) c->gd_valid[i_] = 0;
    c->gd_ring = ring; c->gd_shadow = shadow; c->gd_nf = nf; c->gd_kept = kept; return 1;
}
const volatile udr_u32 *udr_gdiff_flags(const UdrCtx *c) { return c && c->gd_st == 1 ? c->gd_flags : 0; }
udr_u32 udr_gdiff_pending(const UdrCtx *c) { return c ? __atomic_load_n(&c->gd_nwg, __ATOMIC_RELAXED) : 0; }
void udr_gdiff_stats(const UdrCtx *c, udr_u64 *o) { for (int i = 0; i < 8; i++) o[i] = c ? c->gd_n[i] : 0; if (c) { o[5] = (udr_u64)(i64)c->gd_st; o[6] = c->gd_nb; o[7] = c->gd_wgmax; } }
static int gd_init(UdrCtx *c) {   /* first diff piece: flags (host memory), pipeline, descriptor set; any failure = -1 for the run (pieces copied whole) */
    if (c->gd_st) return c->gd_st == 1;
    c->gd_st = -1;
    Res *rk = res_get(c, c->gd_ring, R_BUFFER), *rs = res_get(c, c->gd_shadow, R_BUFFER);
    if (!rk || !rs || rk->size < c->gd_kept || rs->size < c->gd_kept || !hring_ensure(c)) { fail(c, "G-DIFF: ring / shadow / host ring", 0, 0); return 0; }
    u64 fb = ((u64)c->gd_nf + 2048) * 4; VkResult r;   /* w47 gd3: + 2048 arena counters */
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, fb, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, 0};
    if ((r = vkCreateBuffer(c->dev, &bci, 0, &c->gd_fbuf))) { c->gd_fbuf = 0; fail(c, "G-DIFF flags buffer", r, fb); return 0; }
    void *map = 0;
#ifdef UDR_WITH_VMA
    if (c->vma) { if ((r = vma_host_buf(c, c->gd_fbuf, &c->gd_fmem, &map, &c->gd_fva))) { fail(c, "G-DIFF flags memory (VMA)", r, fb); return 0; } }
    else
#endif
    { VkMemoryRequirements mr; vkGetBufferMemoryRequirements(c->dev, c->gd_fbuf, &mr);
      int ty = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
      if (ty < 0) ty = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
      VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr.size, (u32)ty};
      if (ty < 0 || (r = sim_alloc(c, &mai, &c->gd_fmem))) { fail(c, "G-DIFF flags memory", r, fb); return 0; }
      vkBindBufferMemory(c->dev, c->gd_fbuf, c->gd_fmem, 0);
      if ((r = vkMapMemory(c->dev, c->gd_fmem, 0, VK_WHOLE_SIZE, 0, &map))) { fail(c, "G-DIFF map flags", r, 0); return 0; } }
    c->gd_flags = (volatile u32 *)map; for (u64 i_ = 0; i_ < (u64)c->gd_nf + 2048; i_++) c->gd_flags[i_] = 0;
    VkShaderModuleCreateInfo smi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, sizeof spv_w47_gdiff3, spv_w47_gdiff3};
    if ((r = vkCreateShaderModule(c->dev, &smi, 0, &c->gd_sm))) { fail(c, "G-DIFF shader", r, 0); return 0; }
    VkDescriptorSetLayoutBinding b[6]; for (u32 i = 0; i < 6; i++) { VkDescriptorSetLayoutBinding x = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, 0}; b[i] = x; }
    VkDescriptorSetLayoutCreateInfo dli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, 0, 0, 6, b};
    if ((r = vkCreateDescriptorSetLayout(c->dev, &dli, 0, &c->gd_dsl))) { fail(c, "G-DIFF set layout", r, 0); return 0; }
    VkPushConstantRange pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4};
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 1, &c->gd_dsl, 1, &pcr};
    if ((r = vkCreatePipelineLayout(c->dev, &pli, 0, &c->gd_pl))) { fail(c, "G-DIFF pipeline layout", r, 0); return 0; }
    VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, 0, 0, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_COMPUTE_BIT, c->gd_sm, "main", 0}, c->gd_pl, 0, -1};
    if ((r = vkCreateComputePipelines(c->dev, 0, 1, &cpi, 0, &c->gd_pipe))) { fail(c, "G-DIFF pipeline", r, 0); return 0; }
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 6};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, 0, 0, 1, 1, &ps};
    if ((r = vkCreateDescriptorPool(c->dev, &dpi, 0, &c->gd_dp))) { fail(c, "G-DIFF descriptor pool", r, 0); return 0; }
    VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, 0, c->gd_dp, 1, &c->gd_dsl};
    if ((r = vkAllocateDescriptorSets(c->dev, &dai, &c->gd_ds))) { fail(c, "G-DIFF descriptor set", r, 0); return 0; }
    { u64 tbb = sizeof c->gd_tab; VkBufferCreateInfo tci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, tbb, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, 0};   /* w47 gd2: batch table (device memory, filled by vkCmdUpdateBuffer = recorded in the command buffer) */
      if ((r = vkCreateBuffer(c->dev, &tci, 0, &c->gd_tbuf))) { c->gd_tbuf = 0; fail(c, "G-DIFF table buffer", r, tbb); return 0; }
      VkMemoryRequirements mr; vkGetBufferMemoryRequirements(c->dev, c->gd_tbuf, &mr); int ty = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      if (ty < 0) ty = mem_type(c, mr.memoryTypeBits, 0);
      VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr.size, (u32)ty};
      if (ty < 0 || (r = sim_alloc(c, &mai, &c->gd_tmem))) { fail(c, "G-DIFF table memory", r, tbb); return 0; }
      vkBindBufferMemory(c->dev, c->gd_tbuf, c->gd_tmem, 0);
      c->gd_stamp = (u32 *)c->h.alloc((c->gd_kept >> 12) * 4); if (!c->gd_stamp) { fail(c, "G-DIFF batch stamps", 0, 0); return 0; }
      for (u64 i_ = 0; i_ < (c->gd_kept >> 12); i_++) c->gd_stamp[i_] = 0; c->gd_bid = 1; c->gd_nwg = 0; }
    { u64 vbb = (c->gd_kept >> 12) * 4; VkBufferCreateInfo vci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, vbb, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, 0};   /* w47 gd3 validity */
      if ((r = vkCreateBuffer(c->dev, &vci, 0, &c->gd_vbuf))) { c->gd_vbuf = 0; fail(c, "G-DIFF validity buffer", r, vbb); return 0; }
      VkMemoryRequirements mr; vkGetBufferMemoryRequirements(c->dev, c->gd_vbuf, &mr); int ty = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      if (ty < 0) ty = mem_type(c, mr.memoryTypeBits, 0);
      VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr.size, (u32)ty};
      if (ty < 0 || (r = sim_alloc(c, &mai, &c->gd_vmem))) { fail(c, "G-DIFF validity memory", r, vbb); return 0; }
      vkBindBufferMemory(c->dev, c->gd_vbuf, c->gd_vmem, 0); }
    VkDescriptorBufferInfo bi[6] = {{rk->buf, 0, c->gd_kept}, {rs->buf, 0, c->gd_kept}, {c->hring, 0, VK_WHOLE_SIZE}, {c->gd_fbuf, 0, VK_WHOLE_SIZE}, {c->gd_tbuf, 0, VK_WHOLE_SIZE}, {c->gd_vbuf, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet wd[6]; for (u32 i = 0; i < 6; i++) { VkWriteDescriptorSet x = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, c->gd_ds, i, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 0, &bi[i], 0}; wd[i] = x; }
    vkUpdateDescriptorSets(c->dev, 6, wd, 0, 0);
    c->gd_st = 1;
    if (c->recording && !c->gd_vinit) { c->gd_vinit = 1; vkCmdFillBuffer(c->cb, c->gd_vbuf, 0, VK_WHOLE_SIZE, 0);   /* w47 gd3: nothing valid yet */
        VkMemoryBarrier mv = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
        vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mv, 0, 0, 0, 0); }
    return 1;
}
static void gd_flush(UdrCtx *c) {   /* w47 gd2: the queued pieces in ONE dispatch. Nothing was recorded between them (any other op flushes first), so the
   kept region holds exactly what each piece saw in gd1; no two queued pieces share a page (a shared page flushes first), so the result is gd1's. */
    if (!c->gd_nwg) return;
    u32 nwg = c->gd_nwg; c->gd_nwg = 0; c->gd_bid++; if (!c->gd_bid) { for (u64 i_ = 0; i_ < (c->gd_kept >> 12); i_++) c->gd_stamp[i_] = 0; c->gd_bid = 1; }
    if (!c->recording) { fail(c, "G-DIFF: batch without a recording", 0, nwg); return; }
    VkMemoryBarrier m0 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &m0, 0, 0, 0, 0);
    for (u64 o = 0, nb = (u64)nwg * 32; o < nb; o += 65536) vkCmdUpdateBuffer(c->cb, c->gd_tbuf, o, nb - o < 65536 ? nb - o : 65536, (const u8 *)c->gd_tab + o);   /* w47 gd3b: <= 64 KB per update (spec); batches back to gd2s's 2730 pages */
    VkMemoryBarrier mt = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mt, 0, 0, 0, 0);
    vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->gd_pipe);
    vkCmdBindDescriptorSets(c->cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->gd_pl, 0, 1, &c->gd_ds, 0, 0);
    u32 nf = c->gd_nf; vkCmdPushConstants(c->cb, c->gd_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &nf);
    vkCmdDispatch(c->cb, nwg, 1, 1);
    c->pipe_bound = 0; c->binds_dirty = c->push_dirty = 1;   /* the game's next dispatch binds its own pipeline / resources again */
    VkMemoryBarrier m1 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT | VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &m1, 0, 0, 0, 0);
    c->gd_nb++; if (nwg > c->gd_wgmax) c->gd_wgmax = nwg;
}
static void gd_copy(UdrCtx *c, Res *r, const UdrCopyToHost *a) {   /* one diff piece (inside one 64 KB span): queued for the batch (gd2) */
    u64 ko = a->offset, n = a->bytes, e = ko + n;
    u32 np = (u32)(((e + 4095) >> 12) - (ko >> 12)), force = 0, conflict = 0;
    for (u64 q = ko >> 12; q <= (e - 1) >> 12; q++) { if (!c->gd_valid[q]) force = 1; if (c->gd_stamp[q] == c->gd_bid) conflict = 1; }
    if (conflict || c->gd_nwg + np > GD_TABW) gd_flush(c);
    u32 fi = ((a->pad >> 1) & 0x7FFFFu) % c->gd_nf, ar = (a->pad >> 20) & 1, ci = a->pad >> 21, ap = ar ? (u32)(a->host_off >> 32) : 0;   /* w47 gd3 */
    if (ar) { force = 0; c->gd_arseen = 1; }   /* arena pieces: validity per page on the GPU (gd3); gd3b: GPU validity fills only from the first arena piece on (the buffer starts all 0 = not valid, only arena compares set it) */
    for (u32 j = 0; j < np; j++) { u32 *w = c->gd_tab + (u64)c->gd_nwg++ * 8; w[0] = (u32)ko; w[1] = (u32)a->host_off; w[2] = (u32)n; w[3] = fi; w[4] = force; w[5] = j; w[6] = ap; w[7] = ci; }
    for (u64 q = ko >> 12; q <= (e - 1) >> 12; q++) c->gd_stamp[q] = c->gd_bid;
    if (!ar) for (u64 q = (ko + 4095) >> 12; q < e >> 12; q++) c->gd_valid[q] = 1;   /* whole pages only: a partly covered page stays 'not valid' (copied whole) */
    c->gd_n[0]++; if (force) c->gd_n[1]++; c->gd_n[2] += n; (void)r;
}
static void op_copy_to_host(UdrCtx *c, const UdrCopyToHost *a) {   /* no wait: completion is a later marker's */
    Res *r = res_get(c, a->buffer, R_BUFFER);
    int gda = (a->pad & 1) && ((a->pad >> 20) & 1);   /* w47 gd3 arena piece: host_off = arena base | arena pages << 32 */
    if (!r || !a->bytes || a->offset + a->bytes > r->size || (gda ? (a->host_off & 0xFFFFFFFFull) + ((a->host_off >> 32) << 12) > HRB(c) : a->host_off + a->bytes > HRB(c))) { fail(c, "COPY_TO_HOST: bad range", 0, a->buffer); return; }
    if (c->in_pass) { fail(c, "COPY_TO_HOST inside a pass", 0, a->buffer); return; }
    if (!hring_ensure(c) || !begin(c)) return;
    if ((a->pad & 1) && c->gd_kept && a->buffer == c->gd_ring && a->offset + a->bytes <= c->gd_kept && !(a->offset & 3) && !(a->bytes & 3) && !(a->host_off & 3)) {   /* w47 G-DIFF */
        if (gd_init(c)) { gd_copy(c, r, a); return; }
        c->gd_n[4]++; }
    if (gda) { c->gd_n[4]++; return; }   /* w47 gd3: an arena piece is never copied whole (the drain defers its pages: no flags) */   /* not available: copied whole below (the drain treats every page as flag 2) */
    gd_flush(c);   /* w47 gd2: queued pieces first (order kept) */
    VkBufferMemoryBarrier b0 = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, 0, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, r->buf, a->offset, a->bytes};
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 1, &b0, 0, 0);
    sb_mark(c, r, 0, a->offset, a->offset + a->bytes, VK_PIPELINE_STAGE_TRANSFER_BIT);   /* w47 SB (off: returns): its own barrier above orders earlier writes; later writers see this read */
    VkBufferCopy bc = {a->offset, a->host_off, a->bytes};
    vkCmdCopyBuffer(c->cb, r->buf, c->hring, 1, &bc);
    VkBufferMemoryBarrier b1 = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, c->hring, a->host_off, a->bytes};
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, 0, 1, &b1, 0, 0);
}
void *udr_host_ring(const UdrCtx *c) { return c ? __atomic_load_n(&c->hring_map, __ATOMIC_ACQUIRE) : 0; }
void udr_set_mem_fallback(UdrCtx *c, int on) { if (c) c->mf_off = !on; }   /* n295 */
int udr_set_host_ring_bytes(UdrCtx *c, udr_u64 n) { if (!c || c->hring || n < (1ull << 20)) return 0; c->hring_bytes = n; return 1; }   /* w60_259 B: before the first COPY_TO_HOST only */
static void op_readback_buffer(UdrCtx *c, const UdrReadbackBuffer *a) {
    Res *r = res_get(c, a->buffer, R_BUFFER);
    if (!r || !a->bytes || a->offset + a->bytes > r->size) { fail(c, "READBACK_BUFFER: bad range", 0, a->buffer); return; }
    if (c->in_pass) { fail(c, "READBACK_BUFFER inside a pass", 0, a->buffer); return; }
    if (!submit_wait(c) || !stage_ensure(c, a->bytes) || !begin(c)) return;
    full_barrier(c); c->st.barriers_auto++;
    VkBufferCopy bc = {a->offset, 0, a->bytes};
    vkCmdCopyBuffer(c->cb, r->buf, c->stage, 1, &bc);
    { VkMemoryBarrier hr_ = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT}; vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hr_, 0, 0, 0, 0); }   /* audit w5 F3: the copy's writes made available to the host before the wait (a fence / semaphore wait is no host domain operation) */
    if (!submit_wait(c)) return;
    if (c->h.readback) c->h.readback(c->h.user, a->tag, 0, 0, 0, c->stage_map, a->bytes);
}

/* ---------------------------------------------------------------- n411 PERF (experimental; udr_dz, set by the runtime from switch 0x7fa = 1 route / 0x7fb = 2 verify; 0 = nothing here runs)
   Depth-copy route. Today a depth image reaches its sampled R32F / R16 image as IMAGE_TO_BUFFER (depth aspect -> staging buffer) [BARRIER]
   BUFFER_TO_IMAGE (staging buffer -> colour image): 27 pairs a frame, a 1080p pair 0.51 ms of GPU time. With udr_dz = 1 such a pair (found by looking
   ahead in the same record batch: same buffer, offset, w, h, row_texels; D32F / D32F+S8 -> R32F or D16 / D16+S8 -> R16_UNORM; mip 0) is done at the
   BUFFER_TO_IMAGE record as ONE full-screen pass: fragment (x, y) = texelFetch of the depth aspect at (x, y), render area w x h, load LOAD. Same place
   in the stream, same destination texels; the staging buffer is not filled (every user of it writes it before reading). Stencil: the pass reads a
   depth-aspect view and writes a colour image only (as the old pair: DEPTH aspect only). MSAA: UDR images are single-sample. Everything else stays on
   the old route (counted). udr_dz = 2 (verify): the old route runs unchanged (the destination holds its texels); then the pass writes a scratch image
   of the destination format and a compute shader compares scratch and destination texel by texel (bit patterns), adding mismatches atomically to a
   host-visible counter (0 = R32F, 1 = R16). Control: on the first compare of each format the scratch is also compared with an image cleared to a
   constant (counters 2 / 3: must be about w x h = the compare can see differences). */
int udr_dz; unsigned long long udr_dz_n[16];   /* 0 pairs through the pass, 1 depth image->buffer with no partner in the batch, 2 format pair not covered, 3 mip / usage / size not covered, 4 pass not possible -> old route, 5 / 6 verify compares R32F / R16, 7 verify not compared, 8 / 9 texels compared, 10 / 11 control texels */
/* SPIR-V assembled with spirv-as from hand-written assembly (sources: W/agents/perf/n411_spvasm.txt): vs = full-screen triangle, fs = texelFetch(.r) at the fragment, cs = texel compare with an atomic counter */
static const u32 spv_n411_dz_vs[] = {0x7230203,0x10300,0x70000,0x1c,0x0,0x20011,0x1,0x3000e,0x0,0x1,0x7000f,0x0,0x1,0x6e69616d,0x0,0x2,0x3,0x40047,0x2,0xb,0x2a,0x40047,0x3,0xb,0x0,0x20013,0x4,0x30021,0x5,0x4,0x40015,0x6,0x20,0x1,0x30016,0x7,0x20,0x40017,0x8,0x7,0x4,0x40020,0x9,0x1,0x6,0x40020,0xa,0x3,0x8,0x4003b,0x9,0x2,0x1,0x4003b,0xa,0x3,0x3,0x4002b,0x6,0xb,0x1,0x4002b,0x6,0xc,0x2,0x4002b,0x7,0xd,0x0,0x4002b,0x7,0xe,0x3f800000,0x4002b,0x7,0xf,0x40000000,0x50036,0x4,0x1,0x0,0x5,0x200f8,0x10,0x4003d,0x6,0x11,0x2,0x500c4,0x6,0x12,0x11,0xb,0x500c7,0x6,0x13,0x12,0xc,0x500c7,0x6,0x14,0x11,0xc,0x4006f,0x7,0x15,0x13,0x4006f,0x7,0x16,0x14,0x50085,0x7,0x17,0x15,0xf,0x50085,0x7,0x18,0x16,0xf,0x50083,0x7,0x19,0x17,0xe,0x50083,0x7,0x1a,0x18,0xe,0x70050,0x8,0x1b,0x19,0x1a,0xd,0xe,0x3003e,0x3,0x1b,0x100fd,0x10038};
static const u32 spv_n411_dz_fs[] = {0x7230203,0x10300,0x70000,0x19,0x0,0x20011,0x1,0x3000e,0x0,0x1,0x7000f,0x4,0x1,0x6e69616d,0x0,0x2,0x3,0x30010,0x1,0x7,0x40047,0x2,0xb,0xf,0x40047,0x3,0x1e,0x0,0x40047,0x4,0x22,0x0,0x40047,0x4,0x21,0x0,0x20013,0x5,0x30021,0x6,0x5,0x40015,0x7,0x20,0x1,0x30016,0x8,0x20,0x40017,0x9,0x8,0x4,0x40017,0xa,0x8,0x2,0x40017,0xb,0x7,0x2,0x90019,0xc,0x8,0x1,0x0,0x0,0x0,0x1,0x0,0x3001b,0xd,0xc,0x40020,0xe,0x0,0xd,0x4003b,0xe,0x4,0x0,0x40020,0xf,0x1,0x9,0x4003b,0xf,0x2,0x1,0x40020,0x10,0x3,0x9,0x4003b,0x10,0x3,0x3,0x4002b,0x7,0x11,0x0,0x50036,0x5,0x1,0x0,0x6,0x200f8,0x12,0x4003d,0x9,0x13,0x2,0x7004f,0xa,0x14,0x13,0x13,0x0,0x1,0x4006e,0xb,0x15,0x14,0x4003d,0xd,0x16,0x4,0x40064,0xc,0x17,0x16,0x7005f,0x9,0x18,0x17,0x15,0x2,0x11,0x3003e,0x3,0x18,0x100fd,0x10038};
static const u32 spv_n411_dz_cs[] = {0x7230203,0x10300,0x70000,0x41,0x0,0x20011,0x1,0x3000e,0x0,0x1,0x6000f,0x5,0x1,0x6e69616d,0x0,0x2,0x60010,0x1,0x11,0x8,0x8,0x1,0x40047,0x2,0xb,0x1c,0x40047,0x3,0x22,0x0,0x40047,0x3,0x21,0x0,0x40047,0x4,0x22,0x0,0x40047,0x4,0x21,0x1,0x40047,0x5,0x22,0x0,0x40047,0x5,0x21,0x2,0x40047,0x6,0x6,0x4,0x30047,0x7,0x2,0x50048,0x7,0x0,0x23,0x0,0x30047,0x8,0x2,0x50048,0x8,0x0,0x23,0x0,0x50048,0x8,0x1,0x23,0x4,0x50048,0x8,0x2,0x23,0x8,0x20013,0x9,0x30021,0xa,0x9,0x20014,0xb,0x40015,0xc,0x20,0x1,0x40015,0xd,0x20,0x0,0x30016,0xe,0x20,0x40017,0xf,0xe,0x4,0x40017,0x10,0xd,0x3,0x40017,0x11,0xd,0x2,0x40017,0x12,0xc,0x2,0x90019,0x13,0xe,0x1,0x0,0x0,0x0,0x1,0x0,0x3001b,0x14,0x13,0x40020,0x15,0x0,0x14,0x4003b,0x15,0x3,0x0,0x4003b,0x15,0x4,0x0,0x3001d,0x6,0xd,0x3001e,0x7,0x6,0x40020,0x16,0xc,0x7,0x4003b,0x16,0x5,0xc,0x40020,0x17,0xc,0xd,0x5001e,0x8,0xd,0xd,0xd,0x40020,0x18,0x9,0x8,0x4003b,0x18,0x19,0x9,0x40020,0x1a,0x9,0xd,0x40020,0x1b,0x1,0x10,0x4003b,0x1b,0x2,0x1,0x4002b,0xc,0x1c,0x0,0x4002b,0xc,0x1d,0x1,0x4002b,0xc,0x1e,0x2,0x4002b,0xd,0x1f,0x0,0x4002b,0xd,0x20,0x1,0x50036,0x9,0x1,0x0,0xa,0x200f8,0x21,0x4003d,0x10,0x22,0x2,0x50051,0xd,0x23,0x22,0x0,0x50051,0xd,0x24,0x22,0x1,0x50041,0x1a,0x25,0x19,0x1c,0x4003d,0xd,0x26,0x25,0x50041,0x1a,0x27,0x19,0x1d,0x4003d,0xd,0x28,0x27,0x500b0,0xb,0x29,0x23,0x26,0x500b0,0xb,0x2a,0x24,0x28,0x500a7,0xb,0x2b,0x29,0x2a,0x300f7,0x2c,0x0,0x400fa,0x2b,0x2d,0x2c,0x200f8,0x2d,0x7004f,0x11,0x2e,0x22,0x22,0x0,0x1,0x4007c,0x12,0x2f,0x2e,0x4003d,0x14,0x30,0x3,0x40064,0x13,0x31,0x30,0x7005f,0xf,0x32,0x31,0x2f,0x2,0x1c,0x4003d,0x14,0x33,0x4,0x40064,0x13,0x34,0x33,0x7005f,0xf,0x35,0x34,0x2f,0x2,0x1c,0x50051,0xe,0x36,0x32,0x0,0x50051,0xe,0x37,0x35,0x0,0x4007c,0xd,0x38,0x36,0x4007c,0xd,0x39,0x37,0x500ab,0xb,0x3a,0x38,0x39,0x300f7,0x3b,0x0,0x400fa,0x3a,0x3c,0x3b,0x200f8,0x3c,0x50041,0x1a,0x3d,0x19,0x1e,0x4003d,0xd,0x3e,0x3d,0x60041,0x17,0x3f,0x5,0x1c,0x3e,0x700ea,0xd,0x40,0x3f,0x20,0x1f,0x20,0x200f9,0x3b,0x200f8,0x3b,0x200f9,0x2c,0x200f8,0x2c,0x100fd,0x10038};
static struct { int st; VkShaderModule vs, fs, cs; VkSampler smp; VkDescriptorSetLayout dsl, cdsl; VkPipelineLayout pl, cpl; VkPipeline pipe[2], cpipe; VkBuffer cbuf; VkDeviceMemory cmem; volatile u32 *cnt;
    const u8 *partner; UdrImageToBuffer src; struct { u32 key, w, h; VkImage img; VkDeviceMemory mem; VkImageView view; } scr[24]; u32 nscr; int ctl[2]; } g_dz;
unsigned udr_dz_mis(int i) { return g_dz.cnt && i >= 0 && i < 16 ? g_dz.cnt[i] : 0; }
static int dz_fi(const Res *s, const Res *d) {   /* 0 = D32F -> R32F, 1 = D16 -> R16, -1 = not covered */
    if ((s->fmt == UDR_FMT_D32_FLOAT || s->fmt == UDR_FMT_D32_FLOAT_S8_UINT) && d->fmt == UDR_FMT_R32_FLOAT) return 0;
    if ((s->fmt == UDR_FMT_D16_UNORM || s->fmt == UDR_FMT_D16_UNORM_S8_UINT) && d->fmt == UDR_FMT_R16_UNORM) return 1;
    return -1; }
static int dz_init(UdrCtx *c) {
    if (g_dz.st) return g_dz.st == 1;
    g_dz.st = -1; VkResult r;
    logs(c, dev_has_ext(c, "VK_KHR_maintenance8") ? "udr: n411 PERF depth-copy route: the driver REPORTS VK_KHR_maintenance8 (depth -> colour vkCmdCopyImage; not used, the full-screen pass is the route)\n"
                                                  : "udr: n411 PERF depth-copy route: the driver does NOT report VK_KHR_maintenance8; the full-screen pass is the route\n");
    VkShaderModuleCreateInfo m0 = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, sizeof spv_n411_dz_vs, spv_n411_dz_vs}, m1 = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, sizeof spv_n411_dz_fs, spv_n411_dz_fs},
        m2 = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, sizeof spv_n411_dz_cs, spv_n411_dz_cs};
    if ((r = vkCreateShaderModule(c->dev, &m0, 0, &g_dz.vs)) || (r = vkCreateShaderModule(c->dev, &m1, 0, &g_dz.fs)) || (r = vkCreateShaderModule(c->dev, &m2, 0, &g_dz.cs))) { fail(c, "n411 depth route: shader module", r, 0); return 0; }
    VkSamplerCreateInfo sci; m_zero(&sci, sizeof sci); sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO; sci.magFilter = sci.minFilter = VK_FILTER_NEAREST; sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if ((r = vkCreateSampler(c->dev, &sci, 0, &g_dz.smp))) { fail(c, "n411 depth route: sampler", r, 0); return 0; }
    VkDescriptorSetLayoutBinding b0 = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, 0};
    VkDescriptorSetLayoutCreateInfo dli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, 0, 0, 1, &b0};
    if ((r = vkCreateDescriptorSetLayout(c->dev, &dli, 0, &g_dz.dsl))) { fail(c, "n411 depth route: set layout", r, 0); return 0; }
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 1, &g_dz.dsl, 0, 0};
    if ((r = vkCreatePipelineLayout(c->dev, &pli, 0, &g_dz.pl))) { fail(c, "n411 depth route: pipeline layout", r, 0); return 0; }
    for (int fi = 0; fi < 2; fi++) {
        VkPipelineShaderStageCreateInfo ss[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_VERTEX_BIT, g_dz.vs, "main", 0}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_FRAGMENT_BIT, g_dz.fs, "main", 0}};
        VkPipelineVertexInputStateCreateInfo vi; m_zero(&vi, sizeof vi); vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        VkPipelineInputAssemblyStateCreateInfo ia; m_zero(&ia, sizeof ia); ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO; ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp; m_zero(&vp, sizeof vp); vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO; vp.viewportCount = 1; vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs; m_zero(&rs, sizeof rs); rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO; rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms; m_zero(&ms, sizeof ms); ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO; ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState ba; m_zero(&ba, sizeof ba); ba.colorWriteMask = 0xF;
        VkPipelineColorBlendStateCreateInfo cbs; m_zero(&cbs, sizeof cbs); cbs.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO; cbs.attachmentCount = 1; cbs.pAttachments = &ba;
        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}; VkPipelineDynamicStateCreateInfo dsi = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, 0, 0, 2, dyn};
        VkFormat cf = fi ? VK_FORMAT_R16_UNORM : VK_FORMAT_R32_SFLOAT;
        VkPipelineRenderingCreateInfo prc = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, 0, 0, 1, &cf, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED};
        VkGraphicsPipelineCreateInfo gp; m_zero(&gp, sizeof gp); gp.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO; gp.pNext = &prc; gp.stageCount = 2; gp.pStages = ss; gp.pVertexInputState = &vi; gp.pInputAssemblyState = &ia;
        gp.pViewportState = &vp; gp.pRasterizationState = &rs; gp.pMultisampleState = &ms; gp.pColorBlendState = &cbs; gp.pDynamicState = &dsi; gp.layout = g_dz.pl; gp.basePipelineIndex = -1;
        if ((r = vkCreateGraphicsPipelines(c->dev, 0, 1, &gp, 0, &g_dz.pipe[fi]))) { fail(c, "n411 depth route: pipeline", r, (u64)fi); return 0; } }
    if (udr_dz == 2) {
        VkDescriptorSetLayoutBinding cb3[3] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, 0}, {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, 0}, {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, 0}};
        VkDescriptorSetLayoutCreateInfo cdl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, 0, 0, 3, cb3};
        if ((r = vkCreateDescriptorSetLayout(c->dev, &cdl, 0, &g_dz.cdsl))) { fail(c, "n411 verify: set layout", r, 0); return 0; }
        VkPushConstantRange pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 12};
        VkPipelineLayoutCreateInfo cpli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 1, &g_dz.cdsl, 1, &pcr};
        if ((r = vkCreatePipelineLayout(c->dev, &cpli, 0, &g_dz.cpl))) { fail(c, "n411 verify: pipeline layout", r, 0); return 0; }
        VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, 0, 0, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_COMPUTE_BIT, g_dz.cs, "main", 0}, g_dz.cpl, 0, -1};
        if ((r = vkCreateComputePipelines(c->dev, 0, 1, &cpi, 0, &g_dz.cpipe))) { fail(c, "n411 verify: pipeline", r, 0); return 0; }
        VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, 64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, 0};
        if ((r = vkCreateBuffer(c->dev, &bci, 0, &g_dz.cbuf))) { fail(c, "n411 verify: counter buffer", r, 0); return 0; }
        VkMemoryRequirements mr; vkGetBufferMemoryRequirements(c->dev, g_dz.cbuf, &mr);
        int ty = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr.size, (u32)ty}; void *map = 0;
        if (ty < 0 || (r = sim_alloc(c, &mai, &g_dz.cmem))) { fail(c, "n411 verify: counter memory", r, 0); return 0; }
        vkBindBufferMemory(c->dev, g_dz.cbuf, g_dz.cmem, 0);
        if ((r = vkMapMemory(c->dev, g_dz.cmem, 0, VK_WHOLE_SIZE, 0, &map))) { fail(c, "n411 verify: map", r, 0); return 0; }
        g_dz.cnt = (volatile u32 *)map; for (int i = 0; i < 16; i++) g_dz.cnt[i] = 0; }
    g_dz.st = 1; return 1;
}
static int dz_pass(UdrCtx *c, Res *s, u32 smip, u32 slayer, VkImageView dview, u32 w, u32 h, int fi) {   /* outside a pass, recording: depth aspect of s -> the colour view, texel for texel */
    if (c->dsets_in_pool >= 4000) return 0;
    VkDescriptorSet ds; VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, 0, c->dpool, 1, &g_dz.dsl};
    if (vkAllocateDescriptorSets(c->dev, &ai, &ds)) return 0;
    c->dsets_in_pool++; c->st.descriptor_sets++;
    VkDescriptorImageInfo ii = {g_dz.smp, image_view(c, s, smip, 1, slayer, 1, 0, 0, 0), VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wd = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, 0, 0};
    vkUpdateDescriptorSets(c->dev, 1, &wd, 0, 0);
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, 0, dview, VK_IMAGE_LAYOUT_GENERAL, VK_RESOLVE_MODE_NONE, 0, VK_IMAGE_LAYOUT_UNDEFINED, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE, {{{0}}}};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, 0, 0, {{0, 0}, {w, h}}, 1, 0, 1, &ca, 0, 0};
    vkCmdBeginRendering(c->cb, &ri);
    vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dz.pipe[fi]);
    vkCmdBindDescriptorSets(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dz.pl, 0, 1, &ds, 0, 0);
    VkViewport vp = {0, 0, (float)w, (float)h, 0, 1}; VkRect2D sc = {{0, 0}, {w, h}};
    vkCmdSetViewport(c->cb, 0, 1, &vp); vkCmdSetScissor(c->cb, 0, 1, &sc);
    vkCmdDraw(c->cb, 3, 1, 0, 0);
    vkCmdEndRendering(c->cb);
    c->pipe_bound = 0; c->have_viewport = c->have_scissor = 0;
    return 1;
}
static int dz_scratch(UdrCtx *c, u32 key, int fi, u32 w, u32 h) {   /* verify only: a colour image of the destination format (index, -1 = none) */
    for (u32 i = 0; i < g_dz.nscr; i++) if (g_dz.scr[i].key == key && g_dz.scr[i].w == w && g_dz.scr[i].h == h) return (int)i;
    if (g_dz.nscr >= 24) return -1;
    u32 i = g_dz.nscr; VkResult r; VkFormat cf = fi ? VK_FORMAT_R16_UNORM : VK_FORMAT_R32_SFLOAT;
    VkImageCreateInfo ici; m_zero(&ici, sizeof ici); ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO; ici.imageType = VK_IMAGE_TYPE_2D; ici.format = cf; ici.extent.width = w; ici.extent.height = h; ici.extent.depth = 1;
    ici.mipLevels = 1; ici.arrayLayers = 1; ici.samples = VK_SAMPLE_COUNT_1_BIT; ici.tiling = VK_IMAGE_TILING_OPTIMAL; ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if ((r = vkCreateImage(c->dev, &ici, 0, &g_dz.scr[i].img))) return -1;
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(c->dev, g_dz.scr[i].img, &mr); int ty = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT); if (ty < 0) ty = mem_type(c, mr.memoryTypeBits, 0);
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr.size, (u32)ty};
    if (ty < 0 || sim_alloc(c, &mai, &g_dz.scr[i].mem)) return -1;
    vkBindImageMemory(c->dev, g_dz.scr[i].img, g_dz.scr[i].mem, 0);
    VkImageViewCreateInfo vci; m_zero(&vci, sizeof vci); vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO; vci.image = g_dz.scr[i].img; vci.viewType = VK_IMAGE_VIEW_TYPE_2D; vci.format = cf;
    vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; vci.subresourceRange.levelCount = 1; vci.subresourceRange.layerCount = 1;
    if (vkCreateImageView(c->dev, &vci, 0, &g_dz.scr[i].view)) return -1;
    VkImageMemoryBarrier ib = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, 0, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        g_dz.scr[i].img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, 0, 0, 0, 1, &ib);
    g_dz.scr[i].key = key; g_dz.scr[i].w = w; g_dz.scr[i].h = h; g_dz.nscr++; return (int)i;
}
static int dz_cmp(UdrCtx *c, VkImageView va, VkImageView vb, u32 w, u32 h, u32 idx) {
    if (c->dsets_in_pool >= 4000) return 0;
    VkDescriptorSet ds; VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, 0, c->dpool, 1, &g_dz.cdsl};
    if (vkAllocateDescriptorSets(c->dev, &ai, &ds)) return 0;
    c->dsets_in_pool++; c->st.descriptor_sets++;
    VkDescriptorImageInfo ia = {g_dz.smp, va, VK_IMAGE_LAYOUT_GENERAL}, ib = {g_dz.smp, vb, VK_IMAGE_LAYOUT_GENERAL}; VkDescriptorBufferInfo bi = {g_dz.cbuf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet wd[3] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ia, 0, 0}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, ds, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ib, 0, 0},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, ds, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 0, &bi, 0}};
    vkUpdateDescriptorSets(c->dev, 3, wd, 0, 0);
    u32 pc[3] = {w, h, idx};
    vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dz.cpipe);
    vkCmdBindDescriptorSets(c->cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dz.cpl, 0, 1, &ds, 0, 0);
    vkCmdPushConstants(c->cb, g_dz.cpl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12, pc);
    vkCmdDispatch(c->cb, (w + 7) / 8, (h + 7) / 8, 1);
    full_barrier(c); c->pipe_bound = 0;
    return 1;
}
static void op_image_to_buffer(UdrCtx *c, const UdrImageToBuffer *a);
static void op_buffer_to_image(UdrCtx *c, const UdrImageToBuffer *a);
static int dz_pair(UdrCtx *c, const u8 *self, const UdrImageToBuffer *a, const u8 *p, const u8 *e) {   /* at IMAGE_TO_BUFFER: 1 = the record is skipped (the pass runs at its partner) */
    g_dz.partner = 0;
    if (c->in_pass) return 0;
    Res *s = res_get(c, a->image, R_IMAGE), *sb = res_get(c, a->buffer, R_BUFFER);
    if (!s || !sb || !(s->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) return 0;   /* colour image -> buffer: not ours */
    const UdrImageToBuffer *b = 0; const u8 *bp = 0;
    while (p + 8 <= e) { const UdrRec *rec = (const UdrRec *)p; u32 len = rec->size; if (len < 8 || (len & 3) || p + len > e) break;
        if (rec->op == UDR_OP_BARRIER || rec->op == UDR_OP_NOP) { p += len; continue; }
        if (rec->op == UDR_OP_BUFFER_TO_IMAGE && len >= 8 + sizeof(UdrImageToBuffer)) { b = (const UdrImageToBuffer *)(p + 8); bp = p; }
        break; }
    if (!b || b->buffer != a->buffer || b->offset != a->offset || b->w != a->w || b->h != a->h || b->row_texels != a->row_texels) { udr_dz_n[1]++; return 0; }
    Res *d = res_get(c, b->image, R_IMAGE);
    if (!d || (d->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) { udr_dz_n[1]++; return 0; }
    int fi = dz_fi(s, d); if (fi < 0) { udr_dz_n[2]++; return 0; }
    u64 tb = fi ? 2 : 4;
    if (a->mip || b->mip || a->layer >= s->layers || b->layer >= d->layers || !a->w || !a->h || a->w > s->w || a->h > s->h || a->w > d->w || a->h > d->h || a->row_texels < a->w
        || a->offset + ((u64)a->row_texels * (a->h - 1) + a->w) * tb > sb->size || !(d->usage & UDR_USE_COLOR) || !(s->vku & VK_IMAGE_USAGE_SAMPLED_BIT) || !(d->vku & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
        || (udr_dz == 2 && !(d->vku & VK_IMAGE_USAGE_SAMPLED_BIT))) { udr_dz_n[3]++; return 0; }
    (void)self; g_dz.partner = bp; g_dz.src = *a;
    return udr_dz == 1;
}
static void dz_sb(UdrCtx *c, Res *s, Res *d) {   /* scoped barriers (accepted set): as sb_xfer does for the old pair - the old full barrier when the pass depends on an access the replaced barriers left unordered; then the two accesses with their real stages */
    if (!c->sb_on) return;
    if (c->sb_seg != c->sb_fseg && (sb_conf(c, s, 0, 0, ~0ull, c->sb_seg) || sb_conf(c, d, 1, 0, ~0ull, c->sb_seg))) { full_barrier(c); c->st.barriers_auto++; SBN(c, SB_CU_OP); }
    sb_mark(c, s, 0, 0, ~0ull, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT); sb_mark(c, d, 1, 0, ~0ull, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
}
static void dz_exec(UdrCtx *c, const UdrImageToBuffer *b) {   /* at the partner BUFFER_TO_IMAGE */
    UdrImageToBuffer a = g_dz.src; g_dz.partner = 0;
    Res *s = res_get(c, a.image, R_IMAGE), *d = res_get(c, b->image, R_IMAGE); int fi = s && d ? dz_fi(s, d) : -1;
    if (udr_dz == 2) {   /* verify: the old route as it is, then pass -> scratch, compare with the destination */
        op_buffer_to_image(c, b);
        int si = -1;
        if (fi < 0 || c->in_pass || !c->recording || !dz_init(c) || (si = dz_scratch(c, (u32)fi, fi, a.w, a.h)) < 0) { udr_dz_n[7]++; return; }
        full_barrier(c);
        if (!dz_pass(c, s, 0, a.layer, g_dz.scr[si].view, a.w, a.h, fi)) { udr_dz_n[7]++; return; }
        int ci = -1;
        if (!g_dz.ctl[fi]) { g_dz.ctl[fi] = 1; ci = dz_scratch(c, 0x100u + (u32)fi, fi, a.w, a.h);
            if (ci >= 0) { VkClearColorValue cv; m_zero(&cv, sizeof cv); cv.float32[0] = 0.123f; VkImageSubresourceRange sr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}; vkCmdClearColorImage(c->cb, g_dz.scr[ci].img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &sr); } }
        full_barrier(c);
        if (!dz_cmp(c, g_dz.scr[si].view, image_view(c, d, 0, 1, b->layer, 1, 0, 0, 0), a.w, a.h, (u32)fi)) { udr_dz_n[7]++; return; }
        udr_dz_n[5 + fi]++; udr_dz_n[8 + fi] += (u64)a.w * a.h;
        if (ci >= 0 && dz_cmp(c, g_dz.scr[si].view, g_dz.scr[ci].view, a.w, a.h, 2u + (u32)fi)) udr_dz_n[10 + fi] += (u64)a.w * a.h;
        return; }
    if (fi < 0 || c->in_pass || !begin(c) || !dz_init(c) || (dz_sb(c, s, d), 0) || !dz_pass(c, s, 0, a.layer, image_view(c, d, 0, 1, b->layer, 1, 0, 1, 0), a.w, a.h, fi)) {   /* not possible: the old pair, here */
        udr_dz_n[4]++; if (c->in_pass) { fail(c, "BUFFER_TO_IMAGE inside a pass", 0, b->image); return; }
        op_image_to_buffer(c, &a); if (c->recording) full_barrier(c); op_buffer_to_image(c, b); return; }
    check_read(c, a.image, s, UDR_OP_IMAGE_TO_BUFFER, 0);
    mark_write(c, d, UDR_OP_BUFFER_TO_IMAGE, 0);
    udr_dz_n[0]++;
}

/* ---------------------------------------------------------------- record loop */
#define NEED(T) if (len < 8 + sizeof(T)) { fail(c, "record too short", 0, rec->op); break; }
int udr_mk_split = 1; unsigned long long udr_mk_stat[4];   /* n280 MKSPLIT (set by the loader): 0 markers, 1 found a command buffer recording (records after the FLUSH), 2 split submits, 3 deferred to a pass end */
int udr_opprof_on; unsigned long long udr_opprof_t[128], udr_opprof_n[128];   /* w50 (--ngf-udr-opprof, dev): cycles from one IR record to the next, by op (backend thread only) */
udr_u64 udr_execute(UdrCtx *c, const void *ir, udr_u64 bytes) {
    const u8 *p = (const u8 *)ir, *e = p + bytes; unsigned long long w50_t = 0; int w50_op = -1;
    g_dz.partner = 0;   /* n411 PERF: a pair never spans two batches */
    if (bytes >= 8 && p[0] == 'U' && p[1] == 'D' && p[2] == 'R' && p[3] == 'I' && p[4] == 'R' && p[5] == '0' && p[6] == '0' && p[7] == '1') p += 8;
    while (p + 8 <= e) {
        const UdrRec *rec = (const UdrRec *)p; u32 len = rec->size;
        if (len < 8 || (len & 3) || p + len > e) { fail(c, "malformed record", 0, (u64)(p - (const u8 *)ir)); break; }
        const u8 *pl = p + 8; u64 plen = len - 8;
        if (udr_opprof_on) { unsigned long long w50_n = __builtin_ia32_rdtsc(); if (w50_op >= 0) { udr_opprof_t[w50_op] += w50_n - w50_t; udr_opprof_n[w50_op]++; } w50_t = w50_n; w50_op = (int)(rec->op & 127); }
        int pfw_ = udr_ev && (rec->op == UDR_OP_READBACK || rec->op == UDR_OP_FLUSH || rec->op == UDR_OP_MARKER || rec->op == UDR_OP_READBACK_BUFFER || rec->op == UDR_OP_PRESENT); if (pfw_) udr_ev(40, rec->op, 0);   /* n409 PERF */
        c->cmd++; c->st.records++;
        if (udr_gpucat) { u32 op_ = rec->op, k_ = 0xFF;   /* w50 GPUCAT */
            if (op_ == UDR_OP_BEGIN_PASS) k_ = 1; else if (op_ == UDR_OP_END_PASS) k_ = 0; else if (c->in_pass) k_ = 0xFF;
            else if (op_ == UDR_OP_BUFFER_WRITE || op_ == UDR_OP_IMAGE_WRITE) k_ = 2;
            else if (op_ == UDR_OP_BUFFER_COPY) k_ = 3; else if (op_ == UDR_OP_IMAGE_COPY || op_ == UDR_OP_IMAGE_TO_BUFFER || op_ == UDR_OP_BUFFER_TO_IMAGE) k_ = 7;
            else if (op_ == UDR_OP_BUFFER_FILL || op_ == UDR_OP_IMAGE_CLEAR) k_ = 4; else if (op_ == UDR_OP_DISPATCH) k_ = 5;
            else if (op_ == UDR_OP_READBACK || op_ == UDR_OP_READBACK_BUFFER || op_ == UDR_OP_COPY_TO_HOST || op_ == UDR_OP_PRESENT) k_ = 6;
            if (k_ == 7 && !c->in_pass) { u32 cl_ = 0; u64 tx_ = 0; Res *ri_ = 0;   /* n409 PERF: copy sub-kind */
                if (op_ == UDR_OP_IMAGE_COPY && plen >= sizeof(UdrImageCopy)) { const UdrImageCopy *a_ = (const UdrImageCopy *)pl; ri_ = res_get(c, a_->src, R_IMAGE); Res *rd_ = res_get(c, a_->dst, R_IMAGE); tx_ = (u64)a_->w * a_->h;
                    cl_ = ((ri_ && (ri_->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) || (rd_ && (rd_->aspect & VK_IMAGE_ASPECT_DEPTH_BIT))) ? 1 : 0; }
                else if (op_ != UDR_OP_IMAGE_COPY && plen >= sizeof(UdrImageToBuffer)) { const UdrImageToBuffer *a_ = (const UdrImageToBuffer *)pl; ri_ = res_get(c, a_->image, R_IMAGE); tx_ = (u64)a_->w * a_->h;
                    int dp_ = ri_ && (ri_->aspect & VK_IMAGE_ASPECT_DEPTH_BIT); cl_ = op_ == UDR_OP_IMAGE_TO_BUFFER ? (dp_ ? 2 : 4) : (dp_ ? 3 : 5); }
                u32 sz_ = tx_ >= 4000000 ? 0 : tx_ >= 1500000 ? 1 : tx_ >= 300000 ? 2 : 3; k_ = 8 + cl_ * 4 + sz_; if (udr_opprof_on) udr_pfc_n[cl_ * 4 + sz_]++; }
            if (k_ != 0xFF && k_ != 1) gpc_mark(c, k_); }
        if (c->up_pend && rec->op != UDR_OP_BUFFER_WRITE && rec->op != UDR_OP_NOP) up_flush(c);   /* w47 S7 (dev, off: never pending) */
        if (c->gd_nwg && rec->op != UDR_OP_COPY_TO_HOST && rec->op != UDR_OP_NOP) gd_flush(c);   /* w47 gd2: queued compare pieces before any other op */
        if (c->sb_on) {   /* w47 SB (dev, OFF): the IR after this record (pass scan); the owed closing barrier of an upload run; off with G-DIFF */
            c->sb_p = p + len; c->sb_e = e;
            if (c->sb_post && rec->op != UDR_OP_BUFFER_WRITE && rec->op != UDR_OP_IMAGE_WRITE && rec->op != UDR_OP_NOP && rec->op != UDR_OP_MARKER && rec->op != UDR_OP_FLUSH) sb_post_flush(c);
            if (c->gd_kept && !c->sb_gdlog) { c->sb_gdlog = 1; logs(c, "udr: w47 SB (--ngf-barrier-scoped): stays ON with G-DIFF - its batches order themselves (ALL_COMMANDS -> compute / transfer before, compute -> ALL_COMMANDS after; buffer accesses only)\n"); } }   /* w47 sb3 */
        switch (rec->op) {
        case UDR_OP_NOP: break;
        case UDR_OP_MARKER: NEED(UdrMarker) { u32 tg = ((const UdrMarker *)pl)->tag;   /* w60_195: completed when the GPU work recorded before it has finished */
            if (tg & 0x80000000u) { tg &= 0x7FFFFFFFu;   /* w50 EARLYLBL (dev, OFF unless the producer emits one): split the GPU submission here; the tag completes with ITS timeline value */
                c->ek_n++; if (c->recording) { c->ek_split++; if (c->async) submit_async(c, 0); else submit_wait(c); }
                if (c->async && c->tl_next > tl_counter(c)) { u32 i_ = __atomic_load_n(&c->ekq_n, __ATOMIC_RELAXED); __atomic_store_n(&c->ekq[i_ & 63], ((u64)tg << 32) | (u32)c->tl_next, __ATOMIC_RELEASE); __atomic_store_n(&c->ekq_n, i_ + 1, __ATOMIC_RELEASE); }
                else __atomic_store_n(&c->ek_done, tg, __ATOMIC_RELEASE);   /* every earlier submission has completed */
                break; }
            udr_mk_stat[0]++;
            if (c->recording) { c->mk_pend = tg; c->mk_has = 1; udr_mk_stat[1]++;   /* n280 MKSPLIT: records reached this command buffer after the producer's FLUSH (another thread's */
                if (udr_mk_split) { if (c->in_pass) { c->mk_after_pass = 1; udr_mk_stat[3]++; }   /* records between FLUSH and MARKER): without a submit here the tag waits for the NEXT flush - */
                                    else { udr_mk_stat[2]++; if (c->async) submit_async(c, 0); else submit_wait(c); } } }   /* a label the game waits on is then held until a safety timeout (10-20 s freeze) */
            else if (c->async && c->lag_thr) { if (begin(c)) { c->mk_pend = tg; c->mk_has = 1; c->st.lag_mkcb++; submit_async(c, 0); } }   /* w46_4b: lag_ms reaches post-FLUSH markers (own lagged submission) */
            else if (c->async && c->tl_next > c->tl_retired) { mk_slot_tag(c, tg, c->tl_next); __atomic_store_n(&c->mkq[c->mkq_n++ & 7], ((u64)tg << 32) | (u32)c->tl_next, __ATOMIC_RELEASE); }   /* w46_2: done with the last submission (w46 port: its slot carries the tag) */
            else { mk_gns_put(c, tg); __atomic_store_n(&c->mk_done, tg, __ATOMIC_RELEASE); } }   /* nothing pending: every earlier submission was fence-waited */
            break;
        case UDR_OP_IMAGE_CREATE: NEED(UdrImageCreate) op_image_create(c, (const UdrImageCreate *)pl); break;
        case UDR_OP_BUFFER_CREATE: NEED(UdrBufferCreate) op_buffer_create(c, (const UdrBufferCreate *)pl); break;
        case UDR_OP_BUFFER_ADOPT: NEED(UdrBufferAdopt) op_buffer_adopt(c, (const UdrBufferAdopt *)pl); break;   /* w47 HOSTIMPORT */
        case UDR_OP_SAMPLER_CREATE: NEED(UdrSamplerCreate) op_sampler_create(c, (const UdrSamplerCreate *)pl); break;
        case UDR_OP_SHADER_CREATE: NEED(UdrShaderCreate) op_shader_create(c, (const UdrShaderCreate *)pl, (const u32 *)(pl + sizeof(UdrShaderCreate)), plen - sizeof(UdrShaderCreate)); break;
        case UDR_OP_PIPELINE_CREATE: NEED(UdrPipelineCreate) op_pipeline_create(c, (const UdrPipelineCreate *)pl, 0, 0); break;
        case UDR_OP_PIPELINE_CREATE_TESS: NEED(UdrPipelineCreateTess) op_pipeline_create(c, &((const UdrPipelineCreateTess *)pl)->base, (const UdrPipelineCreateTess *)pl, 0); break;
        case UDR_OP_PIPELINE_CREATE_GS: NEED(UdrPipelineCreateGs) op_pipeline_create(c, &((const UdrPipelineCreateGs *)pl)->base, 0, (const UdrPipelineCreateGs *)pl); break;   /* w60_214 */
        case UDR_OP_DESTROY: NEED(UdrDestroy) op_destroy(c, ((const UdrDestroy *)pl)->id); break;
        case UDR_OP_BUFFER_WRITE: NEED(UdrBufferWrite) op_buffer_write(c, (const UdrBufferWrite *)pl, pl + sizeof(UdrBufferWrite), plen - sizeof(UdrBufferWrite)); break;
        case UDR_OP_IMAGE_WRITE: NEED(UdrImageWrite) op_image_write(c, (const UdrImageWrite *)pl, pl + sizeof(UdrImageWrite), plen - sizeof(UdrImageWrite)); break;
        case UDR_OP_BUFFER_FILL: NEED(UdrBufferFill) op_buffer_fill(c, (const UdrBufferFill *)pl); break;
        case UDR_OP_BUFFER_COPY: NEED(UdrBufferCopy) op_buffer_copy(c, (const UdrBufferCopy *)pl); break;
        case UDR_OP_IMAGE_COPY: NEED(UdrImageCopy) op_image_copy(c, (const UdrImageCopy *)pl); break;
        case UDR_OP_IMAGE_CLEAR: NEED(UdrImageClear) op_image_clear(c, (const UdrImageClear *)pl); break;
        case UDR_OP_IMAGE_TO_BUFFER: NEED(UdrImageToBuffer) if (udr_dz && dz_pair(c, p, (const UdrImageToBuffer *)pl, p + len, e)) break;   /* n411 PERF (0x7fa): done at the partner record */ op_image_to_buffer(c, (const UdrImageToBuffer *)pl); break;
        case UDR_OP_BUFFER_TO_IMAGE: NEED(UdrImageToBuffer) if (udr_dz && g_dz.partner == p) { dz_exec(c, (const UdrImageToBuffer *)pl); break; }   /* n411 PERF */ op_buffer_to_image(c, (const UdrImageToBuffer *)pl); break;
        case UDR_OP_BEGIN_PASS: NEED(UdrBeginPass) op_begin_pass(c, (const UdrBeginPass *)pl); break;
        case UDR_OP_END_PASS: if (!c->in_pass) fail(c, "END_PASS without a pass", 0, c->cmd); end_pass_if_open(c);
            if (c->mk_after_pass) { c->mk_after_pass = 0; if (c->recording && c->mk_has) { udr_mk_stat[2]++; if (c->async) submit_async(c, 0); else submit_wait(c); } }   /* n280 MKSPLIT: deferred to the pass end */
            break;
        case UDR_OP_BIND_PIPELINE: NEED(UdrBindPipeline) { UdrId id = ((const UdrBindPipeline *)pl)->pipeline; if (id != c->cur_pipe) { c->cur_pipe = id; c->pipe_bound = 0; } } break;
        case UDR_OP_BIND_RESOURCES: { NEED(UdrBindResources)
            u32 n = ((const UdrBindResources *)pl)->count; const UdrBinding *b = (const UdrBinding *)(pl + sizeof(UdrBindResources));
            if ((u64)n * sizeof(UdrBinding) + sizeof(UdrBindResources) > plen) { fail(c, "BIND_RESOURCES: truncated", 0, n); break; }
            for (u32 i = 0; i < n; i++) { if (b[i].binding >= UDR_MAX_BINDINGS) { fail(c, "BIND_RESOURCES: binding out of range", 0, b[i].binding); continue; }
                c->binds[b[i].binding] = b[i]; c->bind_valid |= 1ull << b[i].binding; }
            c->binds_dirty = 1; break; }
        case UDR_OP_PUSH_CONSTANTS: { NEED(UdrPushConstants) const UdrPushConstants *a = (const UdrPushConstants *)pl;
            if (a->offset + a->bytes > 128 || a->bytes > plen - sizeof *a) { fail(c, "PUSH_CONSTANTS: out of range", 0, a->offset); break; }
            m_copy(c->push + a->offset, pl + sizeof *a, a->bytes); c->push_dirty = 1; break; }
        case UDR_OP_SET_VIEWPORT: { NEED(UdrViewport) if (!c->in_pass) { fail(c, "SET_VIEWPORT outside a pass", 0, 0); break; }
            const UdrViewport *v = (const UdrViewport *)pl; VkViewport vv = {v->x, v->y, v->w, v->h, v->min_depth, v->max_depth}; vkCmdSetViewport(c->cb, 0, 1, &vv); c->have_viewport = 1; break; }
        case UDR_OP_SET_SCISSOR: { NEED(UdrScissor) if (!c->in_pass) { fail(c, "SET_SCISSOR outside a pass", 0, 0); break; }
            const UdrScissor *s = (const UdrScissor *)pl; VkRect2D r = {{s->x, s->y}, {s->w, s->h}}; vkCmdSetScissor(c->cb, 0, 1, &r); c->have_scissor = 1; break; }
        case UDR_OP_CLEAR_ATTACHMENTS: { NEED(UdrClearAttachments) if (!c->in_pass) { fail(c, "CLEAR_ATTACHMENTS outside a pass", 0, 0); break; }
            const UdrClearAttachments *a = (const UdrClearAttachments *)pl; VkClearAttachment ca[UDR_MAX_TARGETS + 1]; u32 n = 0;
            for (u32 i = 0; i < c->pass.ncolor && i < UDR_MAX_TARGETS; i++) if (a->color_mask & (1u << i)) {
                VkClearAttachment x = {VK_IMAGE_ASPECT_COLOR_BIT, i, {{{0}}}}; m_copy(x.clearValue.color.float32, a->color, 16); ca[n++] = x; }
            if (a->aspects && c->pass.depth.image) {
                Res *dr = res_get(c, c->pass.depth.image, R_IMAGE);
                VkImageAspectFlags asp = ((a->aspects & 1) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | ((a->aspects & 2) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
                if (dr) asp &= dr->aspect;
                if (asp) { VkClearAttachment x = {asp, 0, {{{0}}}}; x.clearValue.depthStencil.depth = a->depth; x.clearValue.depthStencil.stencil = a->stencil; ca[n++] = x; }
            }
            VkClearRect cr = {{{a->x, a->y}, {a->w, a->h}}, 0, 1};
            if (n && a->w && a->h) vkCmdClearAttachments(c->cb, n, ca, 1, &cr);
            break; }
        case UDR_OP_SET_BLEND_CONSTANTS: NEED(UdrBlendConstants) if (begin(c)) vkCmdSetBlendConstants(c->cb, ((const UdrBlendConstants *)pl)->c); break;
        case UDR_OP_SET_STENCIL_REF: NEED(UdrStencilRef) if (begin(c)) vkCmdSetStencilReference(c->cb, VK_STENCIL_FACE_FRONT_AND_BACK, ((const UdrStencilRef *)pl)->ref); break;
        case UDR_OP_SET_DEPTH_BOUNDS: { NEED(UdrDepthBounds) const UdrDepthBounds *db = (const UdrDepthBounds *)pl;   /* w60_172: only when the device has depthBounds (else no pipeline enables the test) */
            float lo = db->min, hi = db->max; if (!(lo >= 0.0f)) lo = 0.0f; if (lo > 1.0f) lo = 1.0f; if (!(hi >= 0.0f)) hi = 0.0f; if (hi > 1.0f) hi = 1.0f;
            if (c->depth_bounds_ok && begin(c)) vkCmdSetDepthBounds(c->cb, lo, hi); break; }
        case UDR_OP_DRAW: NEED(UdrDraw) op_draw(c, (const UdrDraw *)pl); break;
        case UDR_OP_DRAW_INDEXED: NEED(UdrDrawIndexed) op_draw_indexed(c, (const UdrDrawIndexed *)pl); break;
        case UDR_OP_DISPATCH: NEED(UdrDispatch) op_dispatch(c, (const UdrDispatch *)pl); break;
        case UDR_OP_BARRIER: NEED(UdrBarrier) op_barrier(c, (const UdrBarrier *)pl, (const UdrId *)(pl + sizeof(UdrBarrier)), plen - sizeof(UdrBarrier)); break;
        case UDR_OP_READBACK: NEED(UdrReadback) op_readback(c, (const UdrReadback *)pl); break;
        case UDR_OP_READBACK_BUFFER: NEED(UdrReadbackBuffer) op_readback_buffer(c, (const UdrReadbackBuffer *)pl); break;
        case UDR_OP_COPY_TO_HOST: NEED(UdrCopyToHost) op_copy_to_host(c, (const UdrCopyToHost *)pl); break;
        case UDR_OP_PRESENT: NEED(UdrPresent) { const UdrPresent *a = (const UdrPresent *)pl; udr_present_region(c, a->image, a->src_w, a->src_h, a->readback_tag); } break;   /* w46 P3 M5 */
        case UDR_OP_FLUSH: if (c->async) submit_async(c, 0); else submit_wait(c); break;   /* w46_2 */
        default: fail(c, "unknown record", 0, rec->op); break;
        }
        if (pfw_) udr_ev(41, rec->op, 0);   /* n409 PERF */
        p += len;
    }
    if (udr_opprof_on && w50_op >= 0) { udr_opprof_t[w50_op] += __builtin_ia32_rdtsc() - w50_t; udr_opprof_n[w50_op]++; }
    return c->st.errors;
}

/* ---------------------------------------------------------------- device */
/* N77 (development only, UDR_CFG_VALIDATE): Khronos validation messages of THIS instance, with the calling thread, to the host log */
#ifdef _WIN32
__declspec(dllimport) unsigned long __stdcall GetCurrentThreadId(void);
#endif
static volatile udr_u32 g_udr_val_n;
static void udr_cat(char *b, udr_u32 *k, udr_u32 cap, const char *t) { while (t && *t && *k + 2 < cap) b[(*k)++] = *t++; }
static void udr_catu(char *b, udr_u32 *k, udr_u32 cap, unsigned long long v) { char t[24]; int n = 0; do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v); while (n && *k + 2 < cap) b[(*k)++] = t[--n]; }
static VkBool32 VKAPI_PTR udr_val_cb(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type, const VkDebugUtilsMessengerCallbackDataEXT *d, void *user) {
    (void)type; UdrCtx *c = (UdrCtx *)user; udr_u32 n = __atomic_add_fetch(&g_udr_val_n, 1, __ATOMIC_RELAXED);
    /* w60_202: counted per message id (N355: one benign warning filled the 2000-line log, so later ids could be hidden); the first
       20 of each id are logged in full, then a count line at 100 / 1000 / 10000 / 100000; ids beyond the table: the old global cap */
    { static volatile udr_u32 ids[256], cnt[256]; udr_u32 id = d ? (udr_u32)d->messageIdNumber : 0, h = (id * 2654435761u) >> 24, m = 0, slot = 256;
      for (udr_u32 q = 0; q < 256; q++, h = (h + 1) & 255) { udr_u32 e = ids[h];
          if (e == id + 1) { slot = h; break; }
          if (!e) { udr_u32 z = 0; if (__atomic_compare_exchange_n(&ids[h], &z, id + 1, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) || z == id + 1) { slot = h; break; } } }
      if (slot < 256) { m = __atomic_add_fetch(&cnt[slot], 1, __ATOMIC_RELAXED);
          if (m > 20) { if (m == 100 || m == 1000 || m == 10000 || m == 100000) { char t[256]; udr_u32 j = 0; udr_cat(t, &j, sizeof t, "VALCOUNT ");
                  udr_cat(t, &j, sizeof t, d && d->pMessageIdName ? d->pMessageIdName : "-"); udr_cat(t, &j, sizeof t, " reached "); udr_catu(t, &j, sizeof t, m); t[j++] = '\n'; t[j] = 0; logs(c, t); }
              return VK_FALSE; } }
      else if (n > 2000) return VK_FALSE; }
    char b[2048]; udr_u32 k = 0;
    udr_cat(b, &k, sizeof b, "VAL #"); udr_catu(b, &k, sizeof b, n);
#ifdef _WIN32
    udr_cat(b, &k, sizeof b, " tid "); udr_catu(b, &k, sizeof b, GetCurrentThreadId());
#endif
    udr_cat(b, &k, sizeof b, sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? " ERROR " : sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT ? " WARNING " : " INFO ");
    udr_cat(b, &k, sizeof b, d && d->pMessageIdName ? d->pMessageIdName : "-"); udr_cat(b, &k, sizeof b, ": "); udr_cat(b, &k, sizeof b, d ? d->pMessage : "");
    b[k++] = '\n'; b[k] = 0; logs(c, b);
    return VK_FALSE;
}
/* w41_p0 (P0, UDR_CFG_DEVICE_SELECT): every GPU is examined (udr_device.c), reported to the host log with why it was or was not
   chosen, and the best usable one is used: the gpu setting first, then complete features, discrete, the most video memory.
   The minimum is unchanged (Vulkan 1.3, dynamicRendering, a graphics + compute queue family); prefer_device still restricts. */
static void udr_pick_device(UdrCtx *c) {
    UdrDevFns f; if (!udr_dev_fns(&f, (void *)vkGetInstanceProcAddr, (void *)c->inst)) { logs(c, "udr: device query entry points missing\n"); return; }
    { PFN_vkEnumerateInstanceVersion ev = (PFN_vkEnumerateInstanceVersion)vkGetInstanceProcAddr(0, "vkEnumerateInstanceVersion"); u32 iv = 0; if (ev) ev(&iv);
      char t[96]; Str s = {t, 0, sizeof t}; s_put(&s, "udr: Vulkan loader "); s_dec(&s, VK_API_VERSION_MAJOR(iv)); s_put(&s, "."); s_dec(&s, VK_API_VERSION_MINOR(iv)); s_put(&s, "."); s_dec(&s, VK_API_VERSION_PATCH(iv)); s_put(&s, "\n"); logs(c, t); }
    VkPhysicalDevice pds[16]; u32 n = 16; if (vkEnumeratePhysicalDevices(c->inst, &n, pds) < 0) n = 0; if (n > 16) n = 16;
    UdrDevCaps dc[16];   /* review fix 3: on the stack (~22 KB), no allocation that could fail */
    if (c->surf) logs(c, "udr: NOTE device selection ranks for offscreen rendering; presentation support is not part of the choice (P3)\n");   /* review fix 4 */
    for (u32 i = 0; i < n; i++) udr_dev_query(&f, (void *)pds[i], &dc[i]);
    int hit = 0, b = udr_dev_pick(dc, n, c->cfg.gpu_sel, c->cfg.prefer_device, &hit);
    { char t[2048]; for (u32 i = 0; i < n; i++) { udr_dev_report(&dc[i], i, b >= 0 ? &dc[b] : 0, b, hit, c->cfg.gpu_sel, c->cfg.prefer_device, t, sizeof t); logs(c, t); } }
    if (udr_gpu_sel_active(c->cfg.gpu_sel) && !hit) { char t[200]; Str s = {t, 0, sizeof t}; s_put(&s, "udr: gpu setting \""); s_put(&s, c->cfg.gpu_sel); s_put(&s, "\": no usable GPU matched - automatic choice\n"); logs(c, t); }
    if (!n) logs(c, "udr: no Vulkan GPU found (install the current driver for the graphics card)\n");
    if (b >= 0) { const UdrDevCaps *d = &dc[b];
        c->pd = pds[b]; c->qfam = d->qfam; { Str s = {c->dev_name, 0, sizeof c->dev_name}; s_put(&s, d->name); }
        c->max_storage_range = d->max_storage_range; c->dev_feat = d->feat;
        { VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(c->pd, &pp); c->max_aniso = pp.limits.maxSamplerAnisotropy;   /* (the exact float, as before) */
          c->ids.vendor = pp.vendorID; c->ids.device = pp.deviceID; c->ids.driver = pp.driverVersion; c->ids.api = pp.apiVersion; m_copy(c->ids.uuid, pp.pipelineCacheUUID, 16); } }
}
UdrCtx *udr_create(const UdrHost *host, const UdrConfig *cfg) {
    if (!host || !host->alloc || !host->free) return 0;
    UdrCtx *c = (UdrCtx *)host->alloc(sizeof(UdrCtx)); if (!c) return 0;
    m_zero(c, sizeof *c); c->h = *host; if (cfg) c->cfg = *cfg; else c->cfg.flags = UDR_CFG_HAZARD_REPORT;
    c->epoch = 1; c->p3 = (c->cfg.flags & UDR_CFG_P3_PRESENT) != 0;   /* w46 P3 */
    c->sb_on = (c->cfg.flags & UDR_CFG_SCOPED_BARRIER) != 0; c->sb_seg = c->sb_fseg = 1;   /* w47 SB (dev, OFF) */
    vkGetInstanceProcAddr = host->vk_get_instance_proc_addr ? (PFN_vkGetInstanceProcAddr)host->vk_get_instance_proc_addr() : 0;
    if (!vkGetInstanceProcAddr) { fail(c, "no Vulkan loader", 0, 0); host->free(c); return 0; }
    vkCreateInstance = (PFN_vkCreateInstance)vkGetInstanceProcAddr(0, "vkCreateInstance");
    VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO, 0, "Until Dawn", 1, "udr", UDR_IR_VERSION, VK_API_VERSION_1_3};
    const char *iext[3] = {"VK_KHR_surface", "VK_KHR_win32_surface", 0}; int want_present = host->present_hwnd != 0;
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, 0, 0, &ai, 0, 0, want_present ? 2u : 0u, want_present ? iext : 0};
    int val = (c->cfg.flags & UDR_CFG_VALIDATE) != 0; const char *vlayer = "VK_LAYER_KHRONOS_validation";
    int prof = (c->cfg.flags & UDR_CFG_VK_PROFILE) && c->cfg.vk_profile_dir && c->cfg.vk_profile_name;   /* w60_228v (dev): simulated capabilities */
    const char *layers[2]; udr_u32 nlay = 0; if (val) layers[nlay++] = vlayer; if (prof) layers[nlay++] = "VK_LAYER_KHRONOS_profiles";   /* first = nearest the application: validation checks against the SIMULATED limits */
    const char *vext[3]; udr_u32 nve = 0;
    if (val) { if (want_present) { vext[nve++] = iext[0]; vext[nve++] = iext[1]; } vext[nve++] = "VK_EXT_debug_utils";
               ici.enabledExtensionCount = nve; ici.ppEnabledExtensionNames = vext; }
    if (nlay) { ici.enabledLayerCount = nlay; ici.ppEnabledLayerNames = layers; }
    VkValidationFeatureEnableEXT vfen[1] = {VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT};   /* w60_199 (P1c): synchronization validation */
    static const int32_t dup_lim = 1000;   /* w60_200: the layer prints only 10 messages per id by default (N352 showed exactly 10 of each) */
    static const VkBool32 lim_off = VK_FALSE, lim_on = VK_TRUE;   /* w60_201: N353 still showed 10 per id with the limit alone: switch the limiting off */
    static const char *const sim_caps[2] = {"SIMULATE_FEATURES_BIT", "SIMULATE_PROPERTIES_BIT"};   /* not the API version: the real driver's stays */
    const char *pdir = c->cfg.vk_profile_dir, *pname = c->cfg.vk_profile_name;
    VkLayerSettingEXT lset[7] = {{"VK_LAYER_KHRONOS_validation", "duplicate_message_limit", VK_LAYER_SETTING_TYPE_INT32_EXT, 1, &dup_lim},
                                 {"VK_LAYER_KHRONOS_validation", "enable_message_limit", VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &lim_off},
                                 {"VK_LAYER_KHRONOS_profiles", "profile_dirs", VK_LAYER_SETTING_TYPE_STRING_EXT, 1, &pdir},
                                 {"VK_LAYER_KHRONOS_profiles", "profile_name", VK_LAYER_SETTING_TYPE_STRING_EXT, 1, &pname},
                                 {"VK_LAYER_KHRONOS_profiles", "simulate_capabilities", VK_LAYER_SETTING_TYPE_STRING_EXT, 2, sim_caps},
                                 {"VK_LAYER_KHRONOS_profiles", "emulate_portability", VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &lim_off},
                                 {"VK_LAYER_KHRONOS_profiles", "profile_emulation", VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &lim_on}};
    int vsync = val && (c->cfg.flags & UDR_CFG_VALIDATE_SYNC);
    VkLayerSettingsCreateInfoEXT lsci = {VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT, 0, 0, vsync ? lset : lset + 2};
    lsci.settingCount = (vsync ? 2u : 0u) + (prof ? 5u : 0u);   /* (validation entries only with sync, as before w60_228v) */
    VkValidationFeaturesEXT vf = {VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT, &lsci, 1, vfen, 0, 0};
    if (vsync) { ici.pNext = &vf; logs(c, "udr: synchronization validation requested\n"); }
    else if (prof) ici.pNext = &lsci;
    if (prof) { logs(c, "udr: SIMULATED CAPABILITIES (Vulkan Profiles layer, profile "); logs(c, pname); logs(c, " from "); logs(c, pdir);
                logs(c, ") - reported limits / features are simulated on this GPU; NOT real AMD / Intel hardware validation\n"); }
    VkResult r = vkCreateInstance ? vkCreateInstance(&ici, 0, &c->inst) : VK_ERROR_INITIALIZATION_FAILED;
    if (r && prof) { fail(c, "vkCreateInstance with the Vulkan Profiles layer (--ngf-vk-profile) - no fallback to the real capabilities", r, 0); host->free(c); return 0; }
    if (r && val) { logs(c, "udr: VALIDATION requested but the instance could not be created with it - continuing WITHOUT validation\n"); val = 0;
                    ici.pNext = 0; ici.enabledLayerCount = 0; ici.ppEnabledLayerNames = 0; ici.enabledExtensionCount = want_present ? 2u : 0u; ici.ppEnabledExtensionNames = want_present ? iext : 0;
                    r = vkCreateInstance(&ici, 0, &c->inst); }
    if (r) { fail(c, "vkCreateInstance (Vulkan 1.3 needed)", r, 0); host->free(c); return 0; }
#define UDR_LI(f) f = (PFN_##f)vkGetInstanceProcAddr(c->inst, #f);
    UDR_VK_INST(UDR_LI)
    if (val) {   /* N77: the messenger (development only) */
        PFN_vkCreateDebugUtilsMessengerEXT cm = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(c->inst, "vkCreateDebugUtilsMessengerEXT");
        VkDebugUtilsMessengerCreateInfoEXT mi = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, 0, 0,
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT, udr_val_cb, c};
        VkDebugUtilsMessengerEXT m = 0;
        if (cm && cm(c->inst, &mi, 0, &m) == VK_SUCCESS) logs(c, "udr: Khronos VALIDATION layer active on this instance (development only)\n");
        else logs(c, "udr: validation layer loaded but the debug messenger failed\n");
    }
    vkDestroyInstance_ = vkDestroyInstance;
    if (want_present) {
        UDR_VK_INST_PRESENT(UDR_LI)
        vkCreateWin32SurfaceKHR_ = (UdrPfnCreateWin32Surface)vkGetInstanceProcAddr(c->inst, "vkCreateWin32SurfaceKHR");
        UdrWin32SurfaceCreateInfo sci = {(VkStructureType)1000009000 /* VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR */, 0, 0, host->present_hinstance, host->present_hwnd};
        VkResult sr = vkCreateWin32SurfaceKHR_ ? vkCreateWin32SurfaceKHR_(c->inst, &sci, 0, &c->surf) : VK_ERROR_EXTENSION_NOT_PRESENT;
        if (sr) { c->surf = 0; logs(c, "udr: no window surface; presentation off\n"); }
    }
    u32 n = 8; VkPhysicalDevice pds[8];
    if (c->cfg.flags & UDR_CFG_DEVICE_SELECT) udr_pick_device(c);   /* w41_p0 (P0, dev, default off): scored choice, gpu setting, hardware report */
    else vkEnumeratePhysicalDevices(c->inst, &n, pds);
    for (int pass = (c->p3 && c->surf) ? 0 : 1; pass < 2 && !c->pd && !(c->cfg.flags & UDR_CFG_DEVICE_SELECT); pass++) {   /* w46 P3: with a window, first a GPU whose queue can present (pass 0); pass 1 = the rule before P3 */
    if (pass == 1 && c->p3 && c->surf) logs(c, "udr: P3 no GPU queue can present to the window - first suitable GPU (presentation off)\n");
    for (u32 i = 0; i < n && !c->pd && !(c->cfg.flags & UDR_CFG_DEVICE_SELECT); i++) {
        if (cfg && cfg->prefer_device && i + 1 != cfg->prefer_device) continue;
        VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(pds[i], &pp);
        if (pp.apiVersion < VK_API_VERSION_1_3) continue;
        VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, 0};
        VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13, {0}};
        vkGetPhysicalDeviceFeatures2(pds[i], &f2);
        if (!f13.dynamicRendering) continue;
        u32 nq = 16; VkQueueFamilyProperties qp[16]; vkGetPhysicalDeviceQueueFamilyProperties(pds[i], &nq, qp);
        for (u32 q = 0; q < nq; q++) if ((qp[q].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) {
            if (!pass) { VkBool32 ps = 0; if (vkGetPhysicalDeviceSurfaceSupportKHR(pds[i], q, c->surf, &ps) != VK_SUCCESS || !ps) continue; }   /* w46 P3 */
            c->pd = pds[i]; c->qfam = q; break; }
        if (c->pd) { Str s = {c->dev_name, 0, sizeof c->dev_name}; s_put(&s, pp.deviceName); c->max_aniso = pp.limits.maxSamplerAnisotropy; c->max_storage_range = pp.limits.maxStorageBufferRange;
            c->ids.vendor = pp.vendorID; c->ids.device = pp.deviceID; c->ids.driver = pp.driverVersion; c->ids.api = pp.apiVersion; m_copy(c->ids.uuid, pp.pipelineCacheUUID, 16); }
    }
    }   /* w46 P3: pass loop */
    if (c->p3 && c->surf && c->pd && (c->cfg.flags & UDR_CFG_DEVICE_SELECT)) {   /* w46 P3: the scored pick ranks offscreen use; with a window its queue must also present */
        VkBool32 ps = 0; vkGetPhysicalDeviceSurfaceSupportKHR(c->pd, c->qfam, c->surf, &ps);
        if (!ps) { u32 nq = 16; VkQueueFamilyProperties qp[16]; vkGetPhysicalDeviceQueueFamilyProperties(c->pd, &nq, qp); int got = 0;
            for (u32 q = 0; q < nq && !got; q++) if ((qp[q].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) {
                VkBool32 s2 = 0; if (vkGetPhysicalDeviceSurfaceSupportKHR(c->pd, q, c->surf, &s2) == VK_SUCCESS && s2) { c->qfam = q; got = 1; } }
            logs(c, got ? "udr: P3 the chosen GPU presents from another graphics + compute queue family\n" : "udr: P3 the chosen GPU cannot present to the window (presentation off; choose another GPU with the gpu setting)\n"); } }
    if (!c->pd) { fail(c, "no Vulkan 1.3 device with dynamic rendering", 0, n); vkDestroyInstance_(c->inst, 0); host->free(c); return 0; }
    vkGetPhysicalDeviceMemoryProperties(c->pd, &c->mp);
    if (c->cfg.sim_vram_mb) {   /* w46 M6 item 2: the simulated heap = the LARGEST device-local heap (udr_early_vram / udr_device.c's vram figure) */
        u64 best = 0; for (u32 i = 0; i < c->mp.memoryHeapCount; i++) if ((c->mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && c->mp.memoryHeaps[i].size > best) { best = c->mp.memoryHeaps[i].size; c->sim_heap = (int)i; }
        char sb[256]; Str ss = {sb, 0, sizeof sb};
        if (best) { u64 lim = (u64)c->cfg.sim_vram_mb << 20; c->sim_limit = lim < best ? lim : best; c->st.sim_on = 1; c->st.sim_heap = (u64)c->sim_heap; c->st.sim_limit = c->sim_limit;
            s_put(&ss, "udr: DEV --udr-sim-vram-mb: device-local heap "); s_dec(&ss, (u64)c->sim_heap); s_put(&ss, " ("); s_dec(&ss, best >> 20); s_put(&ss, " MB) simulated as ");
            s_dec(&ss, c->sim_limit >> 20); s_put(&ss, " MB (udr allocations past it refused, VMA heap limit, budgets capped; w46 M6)\n"); }
        else s_put(&ss, "udr: DEV --udr-sim-vram-mb: no device-local heap - simulation off\n");
        sb[ss.n < sizeof sb ? ss.n : sizeof sb - 1] = 0; logs(c, sb); }
    VkPhysicalDeviceFeatures2 want = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, 0, {0}};
    VkPhysicalDeviceVulkan13Features w13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, 0};
    VkPhysicalDeviceFeatures2 have = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, 0, {0}}; vkGetPhysicalDeviceFeatures2(c->pd, &have);
    want.pNext = &w13; w13.dynamicRendering = VK_TRUE; w13.shaderDemoteToHelperInvocation = VK_TRUE;   /* w50 S1: core in Vulkan 1.3 (the game's per-quad pixel mask) */
    VkPhysicalDeviceVulkan12Features w12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, 0};   /* w46_2: timelineSemaphore only with UDR_CFG_ASYNC */
    if (c->cfg.flags & UDR_CFG_ASYNC) { VkPhysicalDeviceVulkan12Features h12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, 0}; VkPhysicalDeviceFeatures2 hf = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &h12, {0}};
        vkGetPhysicalDeviceFeatures2(c->pd, &hf);
        if (h12.timelineSemaphore) { w12.timelineSemaphore = VK_TRUE; w13.pNext = &w12; c->async = 1; logs(c, "udr: timelineSemaphore supported and enabled (asynchronous submission, UDR_CFG_ASYNC)\n"); }
        else logs(c, "udr: asynchronous submission requested but the device has no timelineSemaphore - SYNCHRONOUS submission (one fence per submit)\n"); }
    want.features.fragmentStoresAndAtomics = have.features.fragmentStoresAndAtomics; want.features.vertexPipelineStoresAndAtomics = have.features.vertexPipelineStoresAndAtomics;
    want.features.independentBlend = have.features.independentBlend; want.features.depthClamp = have.features.depthClamp; c->depth_clamp_ok = have.features.depthClamp != 0;
    logs(c, c->depth_clamp_ok ? "udr: depthClamp supported and enabled (draws with Z clipping disabled can be depth-clamped)\n" : "udr: the device has no depthClamp - FALLBACK: draws with Z clipping disabled are clipped at the near / far planes\n");   /* w46_m9_12 (cross-vendor: detected, reported) */
    want.features.depthBiasClamp = have.features.depthBiasClamp; c->bias_clamp_ok = have.features.depthBiasClamp != 0;
    want.features.depthBounds = have.features.depthBounds; c->depth_bounds_ok = have.features.depthBounds != 0; c->ids.depth_bounds = c->depth_bounds_ok;   /* NGF C3: the PS4's DB depth bounds test (dynamic min / max) */   /* the PS4's polygon offset clamp */
    want.features.tessellationShader = have.features.tessellationShader; c->tess_ok = have.features.tessellationShader != 0; c->ids.tess = c->tess_ok;   /* w60_190: native tessellation (detected, reported) */
    want.features.geometryShader = have.features.geometryShader; c->gs_ok = have.features.geometryShader != 0; c->ids.gs = c->gs_ok;   /* w60_214: native geometry stage (detected, reported) */
    if (have.features.sparseBinding && have.features.sparseResidencyBuffer) {   /* n615: detected, never required */
        u32 nq = 16; VkQueueFamilyProperties qp[16]; vkGetPhysicalDeviceQueueFamilyProperties(c->pd, &nq, qp);
        if (c->qfam < nq && (qp[c->qfam].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT)) { want.features.sparseBinding = VK_TRUE; want.features.sparseResidencyBuffer = VK_TRUE; c->sparse_ok = 1; } }
    logs(c, c->sparse_ok ? "udr: n615 sparse buffers supported (the kept region can grow at run time)\n" : "udr: n615 no sparse buffer support (the kept region has its full size from the start)\n");
    { VkPhysicalDeviceProperties gp; vkGetPhysicalDeviceProperties(c->pd, &gp); c->gs_maxv = gp.limits.maxGeometryOutputVertices; c->gs_maxc = gp.limits.maxGeometryOutputComponents; c->gs_maxtot = gp.limits.maxGeometryTotalOutputComponents;
      if (!c->gs_ok) c->gs_maxv = c->gs_maxc = c->gs_maxtot = 0; c->ids.gs_maxv = c->gs_maxv; c->ids.gs_maxc = c->gs_maxc; c->ids.gs_maxtot = c->gs_maxtot; }
    logs(c, c->gs_ok ? "udr: geometryShader supported (native geometry stage available)\n" : "udr: geometryShader NOT supported by this GPU / driver - geometry-shader effects (fur, fibres) cannot be drawn natively\n");
    logs(c, c->tess_ok ? "udr: tessellationShader supported (native tessellation available)\n" : "udr: tessellationShader NOT supported by this GPU / driver - tessellated geometry cannot be drawn natively\n");
    want.features.samplerAnisotropy = have.features.samplerAnisotropy; c->aniso = have.features.samplerAnisotropy != 0; want.features.textureCompressionBC = have.features.textureCompressionBC;
    want.features.imageCubeArray = have.features.imageCubeArray; want.features.shaderImageGatherExtended = have.features.shaderImageGatherExtended;   /* texel offsets of *_O samples (STATUS 41) */ want.features.shaderStorageImageWriteWithoutFormat = have.features.shaderStorageImageWriteWithoutFormat;
    want.features.shaderStorageImageReadWithoutFormat = have.features.shaderStorageImageReadWithoutFormat; want.features.shaderInt64 = have.features.shaderInt64;   /* translated game programs */
    float prio = 1.0f; VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, c->qfam, 1, &prio};
    VkDeviceQueueCreateInfo qcis_[2]; qcis_[0] = qci; u32 nqci_ = 1;   /* n269 COPYENG: + one queue of a transfer-only family when asked and present */
    if (c->cfg.copyeng && c->cfg.freshup) { u32 nq = 16; VkQueueFamilyProperties qp[16]; vkGetPhysicalDeviceQueueFamilyProperties(c->pd, &nq, qp);
        for (u32 q = 0; q < nq; q++) if ((qp[q].queueFlags & VK_QUEUE_TRANSFER_BIT) && !(qp[q].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) && qp[q].queueCount && q != c->qfam) {
            c->tqfam = q; qcis_[1] = qci; qcis_[1].queueFamilyIndex = q; nqci_ = 2; break; }
        if (nqci_ < 2) { udr_ce_fallback = 1; logs(c, "udr: COPYENG requested but the device has no transfer-only queue family - uploads stay on the graphics queue\n"); } }
    if (c->surf) { VkBool32 ps = 0; vkGetPhysicalDeviceSurfaceSupportKHR(c->pd, c->qfam, c->surf, &ps); c->present_ok = ps != 0; if (!ps) logs(c, "udr: the queue cannot present to the window; presentation off\n"); }
    const char *dext[6]; u32 ndext = 0; if (c->present_ok) dext[ndext++] = "VK_KHR_swapchain";
    if (c->cfg.flags & UDR_CFG_HOSTIMPORT) { c->hi_why = "the device has no VK_EXT_external_memory_host";   /* w47 HOSTIMPORT: detected, never required */
        if (dev_has_ext(c, "VK_EXT_external_memory_host")) { dext[ndext++] = "VK_EXT_external_memory_host"; c->hi_want = 1; } }
#ifdef UDR_WITH_VMA
    if ((c->cfg.flags & UDR_CFG_VMA) && dev_has_ext(c, "VK_EXT_memory_budget")) { dext[ndext++] = "VK_EXT_memory_budget"; c->budget_ext = 1; }   /* w46 M4: detected, never required */
#endif
    VkPhysicalDeviceRobustness2FeaturesKHR rb2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT, 0};   /* n202 ROBUST (UDR_CFG_ROBUST, dev, OFF) */
    if (c->cfg.flags & UDR_CFG_ROBUST) {
        VkPhysicalDeviceRobustness2FeaturesKHR h2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT, 0}; VkPhysicalDeviceFeatures2 hf = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &h2, {0}};
        want.features.robustBufferAccess = have.features.robustBufferAccess;
        if (dev_has_ext(c, "VK_EXT_robustness2")) { vkGetPhysicalDeviceFeatures2(c->pd, &hf); rb2.robustBufferAccess2 = h2.robustBufferAccess2 && have.features.robustBufferAccess; rb2.robustImageAccess2 = h2.robustImageAccess2;
            if (rb2.robustBufferAccess2 || rb2.robustImageAccess2) { dext[ndext++] = "VK_EXT_robustness2"; rb2.pNext = want.pNext; want.pNext = &rb2; } }
        logs(c, rb2.robustImageAccess2 ? "udr: ROBUST (dev): robustBufferAccess + robustness2 (buffers / images out of range read 0) enabled\n" : (want.features.robustBufferAccess ? "udr: ROBUST (dev): robustBufferAccess only (no VK_EXT_robustness2 image robustness)\n" : "udr: ROBUST (dev): not supported by this device\n")); }
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &want, 0, nqci_, qcis_, 0, 0, ndext, ndext ? dext : 0, 0};
    if ((r = vkCreateDevice(c->pd, &dci, 0, &c->dev))) { fail(c, "vkCreateDevice", r, 0); vkDestroyInstance_(c->inst, 0); host->free(c); return 0; }
#define UDR_LD(f) f = (PFN_##f)vkGetDeviceProcAddr(c->dev, #f);
    UDR_VK_DEV(UDR_LD)
    if (c->hi_want) hi_setup(c);   /* w47 HOSTIMPORT (UDR_CFG_HOSTIMPORT, dev, OFF) */
    if (c->present_ok) { UDR_VK_DEV_PRESENT(UDR_LD) VkFenceCreateInfo afi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, 0, 0}; vkCreateFence(c->dev, &afi, 0, &c->acq_fence); }
    vkGetDeviceQueue(c->dev, c->qfam, 0, &c->q);
    {   /* GPU timing (core Vulkan; skipped on a queue without timestamp bits) */
        u32 nq = 16; VkQueueFamilyProperties qp[16]; vkGetPhysicalDeviceQueueFamilyProperties(c->pd, &nq, qp); VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(c->pd, &pp);
        u32 bits = c->qfam < nq ? qp[c->qfam].timestampValidBits : 0;
        if (bits && pp.limits.timestampPeriod > 0) { VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, 0, 0, VK_QUERY_TYPE_TIMESTAMP, udr_gpucat ? UDR_GPC_N : 2, 0};
            if (vkCreateQueryPool(c->dev, &qi, 0, &c->tsq) == VK_SUCCESS) { c->ts_ok = 1; c->ts_period = pp.limits.timestampPeriod; c->ts_mask = bits >= 64 ? ~0ull : ((1ull << bits) - 1); } }
        c->st.gpu_ts = c->ts_ok ? 1 : 0; }
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, 0, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, c->qfam};
    vkCreateCommandPool(c->dev, &cpi, 0, &c->pool);
    if (nqci_ == 2) {   /* n269 COPYENG */
        VkCommandPoolCreateInfo tpi = cpi; tpi.queueFamilyIndex = c->tqfam;
        VkSemaphoreTypeCreateInfo cst = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, 0, VK_SEMAPHORE_TYPE_TIMELINE, 0}; VkSemaphoreCreateInfo csi = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &cst, 0};
        if (vkCreateCommandPool(c->dev, &tpi, 0, &c->tpool) == VK_SUCCESS && vkCreateSemaphore(c->dev, &csi, 0, &c->cetl) == VK_SUCCESS) {
            vkGetDeviceQueue(c->dev, c->tqfam, 0, &c->tq); c->qf2[0] = c->qfam; c->qf2[1] = c->tqfam; c->ce_on = 1; udr_ce_on = c->cfg.copyeng; udr_ce_fam = c->tqfam;
            logs(c, c->cfg.copyeng >= 2 ? "udr: COPYENG on (dev): fresh uploads on the transfer queue, concurrent with rendering\n" : "udr: COPYENG on (dev): fresh uploads on the transfer queue, after the previous graphics submission\n"); }
        else { udr_ce_fallback = 2; logs(c, "udr: COPYENG: transfer pool / semaphore failed - uploads stay on the graphics queue\n"); } }
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, c->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    vkAllocateCommandBuffers(c->dev, &cai, &c->cb);
    { VkCommandBufferAllocateInfo fai_ = cai; if (c->ce_on) fai_.commandPool = c->tpool;   /* n269 COPYENG */
      if (c->cfg.freshup && vkAllocateCommandBuffers(c->dev, &fai_, &c->fcb)) c->fcb = 0; }   /* w50 FRESHUP */
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, 0, 0}; vkCreateFence(c->dev, &fci, 0, &c->fence);
#ifdef UDR_WITH_VMA
    if (c->cfg.flags & UDR_CFG_VMA) vma_start(c);   /* w46 M4 (dev feasibility): before the first allocation (staging below) */
#else
    if (c->cfg.flags & UDR_CFG_VMA) logs(c, "udr: --udr-vma requested but this build has no VMA (built without UDR_WITH_VMA) - old allocator\n");
#endif
    VkDescriptorPoolSize ps[6] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 65536}, {VK_DESCRIPTOR_TYPE_SAMPLER, 16384}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16384},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 8192}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 16384}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 32768}};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, 0, 0, 4096, 6, ps};
    if ((r = vkCreateDescriptorPool(c->dev, &dpi, 0, &c->dpool))) { fail(c, "vkCreateDescriptorPool", r, 0); udr_destroy(c); return 0; }
    if (!stage_ensure(c, 64ull << 20)) { udr_destroy(c); return 0; }
    if (c->async) {   /* w46_2: the timeline (initial value 0) and slot 0 = the objects made above */
        VkSemaphoreTypeCreateInfo stc = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, 0, VK_SEMAPHORE_TYPE_TIMELINE, 0};
        VkSemaphoreCreateInfo sci2 = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &stc, 0};
        if ((r = vkCreateSemaphore(c->dev, &sci2, 0, &c->tl))) { c->tl = 0; c->async = 0; fail(c, "timeline semaphore - SYNCHRONOUS submission", r, 0); }
        else { slot_save(c, &c->slot[0]); c->slot[0].made = 1; c->cur = 0; c->st.async_on = 1; {
            char t[96]; Str s = {t, 0, sizeof t}; s_put(&s, "udr: asynchronous submission on a timeline semaphore, "); s_dec(&s, UDR_NSLOT); s_put(&s, " command buffers in flight\n"); logs(c, t); } }
        if (c->async) lag_start(c);   /* w46_4 (dev, lag_ms) */
    }
    return c;
}
void udr_finish(UdrCtx *c) { if (c) { end_pass_if_open(c); submit_wait(c); } }
void udr_flush(UdrCtx *c) { if (!c) return; end_pass_if_open(c); if (c->async) submit_async(c, 0); else submit_wait(c); }   /* w46_2 */
udr_u64 udr_timeline_done(const UdrCtx *c) { return !c ? 0 : c->async ? tl_counter(c) : c->st.submits; }   /* w46_2 */
udr_u64 udr_timeline_last(const UdrCtx *c) { return !c ? 0 : c->async ? c->tl_next : c->st.submits; }   /* w46_2 */
int udr_wait_gpu(UdrCtx *c, udr_u32 timeout_us) {   /* w46 M6 item 3 (udr.h): GPU-completion wake-up instead of a sleep poll */
    if (!c) return -1;
    UdrStats *st = &c->st; __atomic_fetch_add(&st->wake_waits, 1, __ATOMIC_RELAXED);
    if (!c->async || !c->tl || __atomic_load_n(&c->lost, __ATOMIC_ACQUIRE)) { __atomic_fetch_add(&st->wake_na, 1, __ATOMIC_RELAXED); return -1; }
    u64 v = tl_counter(c) + 1;   /* the next value to complete (a submission in flight, or the next one made: host waits may precede the signal) */
    VkSemaphoreWaitInfo wi = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, 0, 0, 1, &c->tl, &v};
    VkResult r = vkWaitSemaphores(c->dev, &wi, (u64)timeout_us * 1000);
    if (r == VK_SUCCESS) { __atomic_fetch_add(&st->wake_done, 1, __ATOMIC_RELAXED); return 1; }
    if (r == VK_TIMEOUT) { __atomic_fetch_add(&st->wake_timeouts, 1, __ATOMIC_RELAXED); return 0; }
    __atomic_fetch_add(&st->wake_na, 1, __ATOMIC_RELAXED); return -1;   /* (device lost etc.: the submit paths note it; the caller falls back to its poll) */
}
udr_u64 udr_present_cpu_ns(const UdrCtx *c) { return c ? __atomic_load_n(&c->st.pr_cpu_ns, __ATOMIC_RELAXED) : 0; }   /* w46 M8 item 2 (any thread) */
void udr_present_counts(const UdrCtx *c, udr_u64 *calls, udr_u64 *shown, udr_u64 *acq_ns) {   /* w46_m9 (any thread; counters written by the presenting thread) */
    *calls = c ? __atomic_load_n(&c->st.pr_calls, __ATOMIC_RELAXED) : 0; *shown = c ? __atomic_load_n(&c->st.pr_shown, __ATOMIC_RELAXED) : 0;
    *acq_ns = c ? __atomic_load_n(&c->st.pr_acq_ns, __ATOMIC_RELAXED) : 0; }
/* w50 ARB poll (any thread): deliver the asynchronous image read-backs of submitted slots whose timeline value has completed, without
   waiting for the backend to retire the slot (S4 waits for exposure read-backs; a lazily retired slot held them up to 200 ms). */
int udr_poll_arb(UdrCtx *c) {
    if (!c || !c->async || !udr_async_readback) return 0;
    int n = 0; while (__atomic_exchange_n(&c->arb_lk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    u64 done = tl_counter(c);
    for (u32 i = 0; i < UDR_NSLOT; i++) { UdrSlot *s = &c->slot[i];
        if (!s->arb_ready || s->arb_done || !s->val || s->val > done) continue;
        for (u32 j = 0; j < s->narb && j < 16; j++) if (c->h.readback) { c->h.readback(c->h.user, s->arb[j].tag, s->arb[j].w, s->arb[j].h, s->arb[j].fmt, s->stage_map + s->arb[j].off, s->arb[j].bytes); n++; }
        s->arb_done = 1; }
    __atomic_store_n(&c->arb_lk, 0, __ATOMIC_RELEASE); return n;
}
udr_u32 udr_early_done(const UdrCtx *c) {   /* w50 EARLYLBL: the last early tag whose submission's timeline value has completed (any thread) */
    if (!c) return 0; u32 d = __atomic_load_n(&c->ek_done, __ATOMIC_ACQUIRE); u64 done = tl_counter(c);
    for (u32 i = 0; i < 64; i++) { u64 e = __atomic_load_n(&c->ekq[i], __ATOMIC_ACQUIRE); if (!e) continue; u32 v = (u32)e, tg = (u32)(e >> 32); if ((i32)(v - (u32)done) <= 0 && (i32)(tg - d) > 0) d = tg; }
    return d; }
void udr_early_stats(const UdrCtx *c, udr_u64 *n, udr_u64 *split) { if (!c) return; *n = c->ek_n; *split = c->ek_split; }
int udr_recording_state(const UdrCtx *c) { return !c ? -1 : (c->recording ? 1 : 0) | (c->in_pass ? 2 : 0) | (c->mk_has ? 4 : 0); }   /* n280 diag (racy read, diagnostics only) */
udr_u32 udr_marker_done(const UdrCtx *c) {
    if (!c) return 0;
    u32 d = __atomic_load_n(&c->mk_done, __ATOMIC_ACQUIRE);
    if (!c->async) return d;
    u64 done = tl_counter(c);   /* w46_2: a marker is done once its submission's timeline value has completed (no retire needed) */
    for (u32 i = 0; i < 8; i++) { u64 e = __atomic_load_n(&c->mkq[i], __ATOMIC_ACQUIRE); if (!e) continue;
        u32 v = (u32)e, tg = (u32)(e >> 32); if ((i32)(v - (u32)done) <= 0 && (i32)(tg - d) > 0) d = tg; }
    return d;
}
int udr_marker_gpu_ns(const UdrCtx *c, udr_u32 tag, udr_u64 *ns) {   /* w60_248 */
    if (!c || !c->ts_ok) return -1; u32 i = tag & 255; if (!tag || __atomic_load_n(&c->mk_gns[i].tag, __ATOMIC_ACQUIRE) != tag) return 0;
    u64 v = c->mk_gns[i].ns; if (__atomic_load_n(&c->mk_gns[i].tag, __ATOMIC_ACQUIRE) != tag || v == ~0ull) return 0; *ns = v; return 1; }   /* w60_195 (any thread) */
const UdrStats *udr_stats(const UdrCtx *c) {
    UdrStats *st = (UdrStats *)&c->st; st->pool_bytes = st->pool_used = 0; st->stage_bytes = c->stage_size; st->mf_on = c->mf_off ? 0 : 1;
    for (u32 i = 0; i < c->nmpool; i++) { u64 f = 0; for (u32 j = 0; j < c->mpool[i].nfr; j++) f += c->mpool[i].fr[j].size; st->pool_bytes += c->mpool[i].size; st->pool_used += c->mpool[i].used - f; }
    st->live_images = st->live_image_bytes = st->live_buffers = st->live_buffer_bytes = 0;
    for (u32 i = 0; i < c->nres; i++) {
        if (c->res[i].kind == R_IMAGE) { st->live_images++; st->live_image_bytes += c->res[i].psize; }
        else if (c->res[i].kind == R_BUFFER) { st->live_buffers++; st->live_buffer_bytes += c->res[i].psize; }
    }
#ifdef UDR_WITH_VMA
    if (c->vma) { UdrVmaStats v; udr_vma_stats((UdrVma *)c->vma, &v);   /* w46 M4: O(VMA blocks) */
        st->vma_allocs = v.allocs; st->vma_frees = v.frees; st->vma_fails = v.fails; st->vma_dedicated = v.dedicated; st->vma_alloc_ns = v.alloc_ns; st->vma_free_ns = v.free_ns;
        st->vma_blocks = v.blocks; st->vma_block_bytes = v.block_bytes; st->vma_peak_block_bytes = v.peak_block_bytes; st->vma_live_bytes = v.live_bytes;
        st->vma_budget = v.budget; st->vma_usage = v.usage; st->pool_bytes = v.block_bytes; st->pool_used = v.live_bytes;
        st->vma_dm_allocs = v.dm_allocs; st->vma_dm_frees = v.dm_frees; st->vma_dm_alloc_bytes = v.dm_alloc_bytes; st->vma_trim_on = (c->cfg.flags & UDR_CFG_VMA_TRIM) ? 1 : 0;   /* w46 M5 */
        st->vma_trims = v.trims; st->vma_trims_pressure = v.trims_pressure; st->vma_trim_bytes = v.trim_bytes; st->vma_trim_probes = v.trim_probes; st->vma_trim_miss = v.trim_miss;
        st->rt_pending = c->rt_npend;   /* w46 M7 item 5: the release module's VK_OBJECT counters */
        if (c->cfg.retire) c->cfg.retire->stats(&st->rt_enq, &st->rt_rel, &st->rt_hw, &st->rt_waits, &st->rt_timeouts, &st->rt_ooo, &st->rt_hard_fail); }
#endif
    return &c->st;
}
udr_u32 udr_hazards(const UdrCtx *c, const UdrHazard **list) { *list = c->haz; return c->nhaz; }
const char *udr_device_name(const UdrCtx *c) { return c->dev_name; }
udr_u64 udr_early_vram(void *gipa, const char *sel, char *name, int cap) { return udr_dev_early_vram(gipa, sel, name, cap); }   /* w46 M5 item 4 (udr.h) */
udr_u64 udr_max_storage_range(const UdrCtx *c) { return c->max_storage_range; }
int udr_dev_limits(const UdrCtx *c, udr_u64 *max_alloc, udr_u64 *max_buffer, udr_u64 *dl_heap_total, udr_u64 *dl_heap_max) {   /* w60_263: read at run time, any vendor */
    *max_alloc = *max_buffer = *dl_heap_total = *dl_heap_max = 0; if (!c || !c->inst || !c->pd || !vkGetInstanceProcAddr) return 0;
    PFN_vkGetPhysicalDeviceProperties2 gp = (PFN_vkGetPhysicalDeviceProperties2)vkGetInstanceProcAddr(c->inst, "vkGetPhysicalDeviceProperties2");
    PFN_vkGetPhysicalDeviceMemoryProperties gm = (PFN_vkGetPhysicalDeviceMemoryProperties)vkGetInstanceProcAddr(c->inst, "vkGetPhysicalDeviceMemoryProperties");
    if (!gp || !gm) return 0;
    VkPhysicalDeviceMaintenance4Properties m4 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_PROPERTIES, 0};
    VkPhysicalDeviceMaintenance3Properties m3 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES, c->ids.api >= VK_API_VERSION_1_3 ? (void *)&m4 : 0};
    VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &m3};
    gp(c->pd, &p2); *max_alloc = m3.maxMemoryAllocationSize; *max_buffer = c->ids.api >= VK_API_VERSION_1_3 ? m4.maxBufferSize : 0;
    VkPhysicalDeviceMemoryProperties mp; gm(c->pd, &mp);
    for (u32 i = 0; i < mp.memoryHeapCount && i < VK_MAX_MEMORY_HEAPS; i++) if (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) { *dl_heap_total += mp.memoryHeaps[i].size; if (mp.memoryHeaps[i].size > *dl_heap_max) *dl_heap_max = mp.memoryHeaps[i].size; }
    return 1;
}
const char *udr_last_error(const UdrCtx *c) { return c->err; }
void udr_destroy(UdrCtx *c) {
    if (!c) return;
    if (c->dev) {
        if (c->recording) { vkEndCommandBuffer(c->cb); c->recording = 0; }
        lag_stop(c);   /* w46_4: release every lagged submission before the idle wait */
        note_lost(c, vkDeviceWaitIdle(c->dev), "vkDeviceWaitIdle (destroy)");
        if (c->lagtl) { vkDestroySemaphore(c->dev, c->lagtl, 0); c->lagtl = 0; }
        free_dead(c);
        if (c->hi_tab) { u32 n = c->hi_n < UDR_HI_N ? c->hi_n : UDR_HI_N - 1;   /* w47 HOSTIMPORT: the device is idle; adopted buffers are cleared from their resources first */
            for (u32 i = 1; i < c->nres; i++) if (c->res[i].kind == R_BUFFER && c->res[i].buf) for (u32 k = 1; k <= n; k++) if (c->hi_tab[k].b == c->res[i].buf) { c->res[i].buf = 0; break; }
            for (u32 k = 1; k <= n; k++) { if (c->hi_tab[k].b) vkDestroyBuffer(c->dev, c->hi_tab[k].b, 0); if (c->hi_tab[k].m) vkFreeMemory(c->dev, c->hi_tab[k].m, 0); }
            c->h.free(c->hi_tab); c->hi_tab = 0; }
#ifdef UDR_WITH_VMA
        if (c->vma && c->cfg.retire) {   /* w46 M7 item 5: the device is idle: the due ones through the module, then the module lets go of
                                            this context and udr frees what is left itself (its serial may not be emitted yet; idle = safe) */
            c->cfg.retire->poll(); c->cfg.retire->unbind();
            for (u32 i = 0; i < c->rt_cap; i++) if (c->rt_res[i].kind) { udr_retire_free(i, (u64)c); c->st.rt_destroy_freed++; } }
#endif
        if (c->async) for (u32 i = 0; i < UDR_NSLOT; i++) { UdrSlot *s = &c->slot[i]; if (i == c->cur || !s->made) continue;   /* w46_2: the stored slots (the live one is in the fields) */
            UdrSlot live; slot_save(c, &live); slot_load(c, s); free_dead(c); if (c->dead) c->h.free(c->dead);
            if (c->dpool) vkDestroyDescriptorPool(c->dev, c->dpool, 0); if (c->tsq) vkDestroyQueryPool(c->dev, c->tsq, 0);
#ifdef UDR_WITH_VMA
            if (c->stage && c->stage_va) { vkDestroyBuffer(c->dev, c->stage, 0); udr_vma_free((UdrVma *)c->vma, c->stage_va); c->stage = 0; c->stage_va = 0; }
#endif
            if (c->stage) { vkUnmapMemory(c->dev, c->stage_mem); vkDestroyBuffer(c->dev, c->stage, 0); sim_free(c, c->stage_mem); }
            slot_load(c, &live); }
        if (c->tl) vkDestroySemaphore(c->dev, c->tl, 0);
        if (c->lagb) { vkDestroyBuffer(c->dev, c->lagb, 0); sim_free(c, c->lagm); }   /* w46_3 */
        for (u32 i = 0; i < c->nres; i++) if (c->res[i].kind) res_free(c, &c->res[i]);
#ifdef UDR_WITH_VMA
        if (c->stage && c->stage_va) { vkDestroyBuffer(c->dev, c->stage, 0); udr_vma_free((UdrVma *)c->vma, c->stage_va); c->stage = 0; c->stage_va = 0; }
        if (c->hring && c->hring_va) { vkDestroyBuffer(c->dev, c->hring, 0); udr_vma_free((UdrVma *)c->vma, c->hring_va); c->hring = 0; c->hring_map = 0; c->hring_va = 0; }
#endif
        if (c->stage) { vkUnmapMemory(c->dev, c->stage_mem); vkDestroyBuffer(c->dev, c->stage, 0); sim_free(c, c->stage_mem); }
        if (c->hring) { vkUnmapMemory(c->dev, c->hring_mem); vkDestroyBuffer(c->dev, c->hring, 0); sim_free(c, c->hring_mem); c->hring = 0; c->hring_map = 0; }   /* w60_221 */
        if (c->dpool) vkDestroyDescriptorPool(c->dev, c->dpool, 0);
        if (c->fence) vkDestroyFence(c->dev, c->fence, 0);
        if (c->tsq) vkDestroyQueryPool(c->dev, c->tsq, 0);
        if (c->acq_fence) vkDestroyFence(c->dev, c->acq_fence, 0);
        for (u32 i = 0; i < 8 && c->pr_sems; i++) { vkDestroySemaphore(c->dev, c->pr_acq[i], 0); vkDestroySemaphore(c->dev, c->pr_done[i], 0); }   /* w46 P3 */
        if (c->sw) vkDestroySwapchainKHR(c->dev, c->sw, 0);
        if (c->pool) vkDestroyCommandPool(c->dev, c->pool, 0);
        for (u32 i = 0; i < c->nmpool; i++) { sim_free(c, c->mpool[i].mem); if (c->mpool[i].fr) c->h.free(c->mpool[i].fr); }
#ifdef UDR_WITH_VMA
        if (c->vma) { udr_vma_destroy((UdrVma *)c->vma); c->vma = 0; }   /* w46 M4: every VMA allocation is freed above */
        if (c->rt_res) { c->h.free(c->rt_res); c->rt_res = 0; }
#endif
        vkDestroyDevice(c->dev, 0);
    }
    if (c->surf) vkDestroySurfaceKHR(c->inst, c->surf, 0);
    if (c->inst) vkDestroyInstance_(c->inst, 0);
    if (c->res) c->h.free(c->res);
    if (c->dead) c->h.free(c->dead);
    if (c->sim_tab) c->h.free(c->sim_tab);   /* w46 M6 item 2 */
    c->h.free(c);
}

/* ---------------------------------------------------------------- presentation */
static int fmt_is_srgb(u32 f) { return f == UDR_FMT_R8G8B8A8_SRGB || f == UDR_FMT_B8G8R8A8_SRGB; }
/* the swapchain: B8G8R8A8 with the encoding of the image shown (an sRGB image into an sRGB swapchain, a UNORM one into a
   UNORM swapchain, so the blit copies the stored values); FIFO, as the game paces its flips itself */
static const char *pm_name(u32 m) { return m == UDR_PM_MAILBOX ? "MAILBOX" : m == UDR_PM_IMMEDIATE ? "IMMEDIATE" : m == UDR_PM_FIFO_RELAXED ? "FIFO_RELAXED" : "FIFO"; }   /* w46 P3 */
static VkPresentModeKHR pm_vk(u32 m) { return m == UDR_PM_MAILBOX ? VK_PRESENT_MODE_MAILBOX_KHR : m == UDR_PM_IMMEDIATE ? VK_PRESENT_MODE_IMMEDIATE_KHR : m == UDR_PM_FIFO_RELAXED ? VK_PRESENT_MODE_FIFO_RELAXED_KHR : VK_PRESENT_MODE_FIFO_KHR; }
static int sw_make(UdrCtx *c, VkFormat want) {
    VkSurfaceCapabilitiesKHR caps; vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c->pd, c->surf, &caps);
    VkSurfaceFormatKHR fmts[32]; u32 nf = 32; vkGetPhysicalDeviceSurfaceFormatsKHR(c->pd, c->surf, &nf, fmts);
    if (!nf) { fail(c, "present: the window offers no surface format", 0, 0); return 0; }
    VkSurfaceFormatKHR sf = fmts[0]; int found = 0;
    for (u32 i = 0; i < nf; i++) if (fmts[i].format == want) { sf = fmts[i]; found = 1; }
    if (!found) for (u32 i = 0; i < nf; i++) if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM) sf = fmts[i];
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == 0xFFFFFFFFu) { ext.width = 1920; ext.height = 1080; }
    if (!ext.width || !ext.height) return 2;   /* minimised */
    u32 n = caps.minImageCount + 1; if (caps.maxImageCount && n > caps.maxImageCount) n = caps.maxImageCount; if (n > 8) n = 8;
    VkPresentModeKHR pmode = VK_PRESENT_MODE_FIFO_KHR;   /* FIFO: always supported (the only mode before P3) */
    if (c->p3) { u32 wm = c->cfg.present_mode <= UDR_PM_FIFO_RELAXED ? c->cfg.present_mode : UDR_PM_FIFO; int ok = wm == UDR_PM_FIFO;   /* w46 P3: the setting, if this window / driver offers it */
        VkPresentModeKHR m[16]; u32 nm = 16; if (vkGetPhysicalDeviceSurfacePresentModesKHR(c->pd, c->surf, &nm, m) < 0) nm = 0;
        for (u32 i = 0; i < nm && i < 16; i++) if (m[i] == pm_vk(wm)) ok = 1;
        if (ok) { pmode = pm_vk(wm); c->st.pr_mode = wm; }
        else { c->st.pr_mode = UDR_PM_FIFO; if (!c->st.pr_mode_fallback++) { char t[160]; Str q = {t, 0, sizeof t}; s_put(&q, "udr: P3 present mode "); s_put(&q, pm_name(wm)); s_put(&q, " not offered for this window - FIFO\n"); logs(c, t); } }
        c->st.pr_recreate++; }
    VkSwapchainKHR old = c->sw;
    VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, 0, 0, c->surf, n, sf.format, sf.colorSpace, ext, 1,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, 0, caps.currentTransform,
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, pmode, VK_TRUE, old};
    VkResult r = vkCreateSwapchainKHR(c->dev, &ci, 0, &c->sw);
    if (old) vkDestroySwapchainKHR(c->dev, old, 0);
    if (r) { c->sw = 0; fail(c, "vkCreateSwapchainKHR", r, 0); return 0; }
    c->sw_fmt = sf.format; c->sw_ext = ext; c->sw_n = 8; vkGetSwapchainImagesKHR(c->dev, c->sw, &c->sw_n, c->sw_img);
    char t[160]; Str q = {t, 0, sizeof t}; s_put(&q, "udr: swapchain "); s_dec(&q, ext.width); s_put(&q, "x"); s_dec(&q, ext.height); s_put(&q, " format "); s_dec(&q, (u64)sf.format);
    s_put(&q, ", "); s_dec(&q, c->sw_n); s_put(&q, " images"); if (c->p3) { s_put(&q, ", present mode "); s_put(&q, pm_name((u32)c->st.pr_mode)); } s_put(&q, "\n"); logs(c, t);
    return 1;
}
/* w46 P3 M5 (UDR_CFG_P3_PRESENT): the present path. Asynchronous with UDR_CFG_ASYNC (no readback tag): the frame's recorded work is
   submitted on its own, then acquire (binary semaphore, timeout acquire_ms) -> copy command buffer waiting on it and signalling the image's
   present semaphore on the timeline -> vkQueuePresentKHR waiting on that semaphore; no CPU wait. Otherwise synchronous as before, with
   the timeout / mode / recovery rules. Returns 1 shown, 2 skipped (minimised, acquire timeout, OUT_OF_DATE), 0 failed. */
static int pr_sems_make(UdrCtx *c) {
    if (c->pr_sems) return 1;
    VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, 0, 0};
    for (u32 i = 0; i < 8; i++) if (vkCreateSemaphore(c->dev, &sci, 0, &c->pr_acq[i]) || vkCreateSemaphore(c->dev, &sci, 0, &c->pr_done[i])) {
        logs(c, "udr: P3 present semaphores failed - synchronous present\n"); for (u32 k = 0; k <= i; k++) { if (c->pr_acq[k]) vkDestroySemaphore(c->dev, c->pr_acq[k], 0); if (c->pr_done[k]) vkDestroySemaphore(c->dev, c->pr_done[k], 0); c->pr_acq[k] = c->pr_done[k] = 0; } return 0; }
    for (u32 i = 0; i < 8; i++) c->pr_acq_val[i] = 0;
    c->pr_sems = 1; return 1;
}
static int pr_recreate(UdrCtx *c, VkFormat want) {   /* after OUT_OF_DATE / SUBOPTIMAL: idle, new swapchain, fresh semaphores (a present that failed may leave one signalled) */
    if (!submit_wait(c)) return 0;
    if (note_lost(c, vkDeviceWaitIdle(c->dev), "vkDeviceWaitIdle (present)")) return 0;
    if (c->pr_sems) { for (u32 i = 0; i < 8; i++) { vkDestroySemaphore(c->dev, c->pr_acq[i], 0); vkDestroySemaphore(c->dev, c->pr_done[i], 0); c->pr_acq[i] = c->pr_done[i] = 0; } c->pr_sems = 0; }
    return sw_make(c, want) == 0 ? 0 : 1;   /* minimised (2): the next present tries again */
}
static int present_p3(UdrCtx *c, Res *r, u32 src_w, u32 src_h, u32 readback_tag) {
    VkFormat want = fmt_is_srgb(r->fmt) ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM;
    end_pass_if_open(c);
    if (!c->sw || c->sw_fmt != want) {
        if (!submit_wait(c)) return 0;
        if (note_lost(c, vkDeviceWaitIdle(c->dev), "vkDeviceWaitIdle (present)")) return 0;
        int k = sw_make(c, want); if (k == 2) { c->st.pr_skip_min++; return 2; } if (k != 1) { c->st.pr_fail++; return 0; } }
    { VkSurfaceCapabilitiesKHR caps; if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c->pd, c->surf, &caps) == VK_SUCCESS && (!caps.currentExtent.width || !caps.currentExtent.height)) { c->st.pr_skip_min++; return 2; } }   /* minimised: nothing to show */
    int as = c->async && c->tl && !readback_tag && pr_sems_make(c);
    u64 to = (u64)(c->cfg.acquire_ms ? c->cfg.acquire_ms : 1000u) * 1000000ull;
    u32 idx = 0, ai = c->pr_acq_i & 7; VkResult ar;
    u64 t_acq = c->h.ticks ? c->h.ticks() : 0;   /* w46_m9: acquire wait (UdrStats pr_acq_ns) */
#define PR_ACQ_DONE() do { if (c->h.ticks) __atomic_add_fetch(&c->st.pr_acq_ns, c->h.ticks() - t_acq, __ATOMIC_RELAXED); } while (0)
    if (c->cfg.acq_test_every && c->st.pr_calls % c->cfg.acq_test_every == 0) ar = VK_TIMEOUT;   /* dev test knob: the timeout path without a real timeout */
    else if (as) {
        if (c->recording && !submit_async(c, 0)) return 0;   /* the frame's work in its own submission: only the copy waits for the image */
        if (c->pr_acq_val[ai] > tl_counter(c)) { VkResult wr = wait_value(c, c->pr_acq_val[ai], "vkWaitSemaphores (acquire semaphore reuse)"); if (wr) { note_lost(c, wr, "vkWaitSemaphores (acquire semaphore reuse)"); fail(c, "vkWaitSemaphores", wr, 0); return 0; } }
        ar = vkAcquireNextImageKHR(c->dev, c->sw, to, c->pr_acq[ai], 0, &idx);
    } else {
        if (!submit_wait(c)) return 0;
        vkResetFences(c->dev, 1, &c->acq_fence);
        ar = vkAcquireNextImageKHR(c->dev, c->sw, to, 0, c->acq_fence, &idx);
    }
    if (ar == VK_ERROR_OUT_OF_DATE_KHR) { c->st.pr_ood++; return pr_recreate(c, want) ? 2 : 0; }
    if (ar == VK_TIMEOUT || ar == VK_NOT_READY) { PR_ACQ_DONE();   /* no image in time (e.g. a laptop's hybrid GPU path): this frame is not shown, the game goes on */
        if (c->st.pr_skip_acq++ < 3) { char t[120]; Str q = {t, 0, sizeof t}; s_put(&q, "udr: P3 no swapchain image within "); s_dec(&q, to / 1000000); s_put(&q, " ms - frame skipped\n"); logs(c, t); }
        return 2; }
    if (ar < 0) { note_lost(c, ar, "vkAcquireNextImageKHR"); fail(c, "vkAcquireNextImageKHR", ar, 0); c->st.pr_fail++; return 0; }
    int subopt = ar == VK_SUBOPTIMAL_KHR;
    if (!as) { VkResult wr = wait_fence(c, c->acq_fence, "vkWaitForFences (acquire)"); if (wr) { note_lost(c, wr, "vkWaitForFences (acquire)"); fail(c, "vkWaitForFences (acquire)", wr, 0); c->st.pr_fail++; return 0; } }
    PR_ACQ_DONE();
#undef PR_ACQ_DONE
    VkExtent2D e = c->sw_ext; u64 rb_bytes = (u64)e.width * e.height * 4;
    if (readback_tag && !stage_ensure(c, rb_bytes)) return 0;
    if (!begin(c)) return 0;
    full_barrier(c);
    VkImage si = c->sw_img[idx];
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, si, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 1, &b);
    u32 sw = src_w && src_w <= r->w ? src_w : r->w, sh = src_h && src_h <= r->h ? src_h : r->h, dw = e.width, dh = (u32)((u64)e.width * sh / sw);
    if (dh > e.height) { dh = e.height; dw = (u32)((u64)e.height * sw / sh); }
    i32 ox = (i32)(e.width - dw) / 2, oy = (i32)(e.height - dh) / 2;
    VkClearColorValue black = {{0, 0, 0, 1}};
    vkCmdClearColorImage(c->cb, si, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &b.subresourceRange);
    VkMemoryBarrier tb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &tb, 0, 0, 0, 0);
    VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(i32)sw, (i32)sh, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{ox, oy, 0}, {ox + (i32)dw, oy + (i32)dh, 1}}};
    vkCmdBlitImage(c->cb, r->img, VK_IMAGE_LAYOUT_GENERAL, si, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, (dw == sw && dh == sh) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    VkImageLayout last = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    if (readback_tag) {
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT; b.oldLayout = last; b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 1, &b);
        VkBufferImageCopy bic = {c->stage_used, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {e.width, e.height, 1}};
        vkCmdCopyImageToBuffer(c->cb, si, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, c->stage, 1, &bic);
        last = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    }
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT; b.dstAccessMask = 0; b.oldLayout = last; b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, 0, 0, 0, 1, &b);
    full_barrier(c);   /* the blit's read of the frame's image before any later write of it (later submissions, queue order) */
    u64 rb_off = c->stage_used;
    if (as) { c->x_wait = c->pr_acq[ai]; c->x_sig = c->pr_done[idx]; int ok = submit_async(c, 0); c->x_wait = c->x_sig = 0; if (!ok) { c->st.pr_fail++; return 0; }
        c->pr_acq_val[ai] = c->tl_next; c->pr_acq_i++; }
    else {
        if (!submit_wait(c)) return 0;
        if (readback_tag && c->h.readback) c->h.readback(c->h.user, readback_tag, e.width, e.height, c->sw_fmt == VK_FORMAT_B8G8R8A8_SRGB ? UDR_FMT_B8G8R8A8_SRGB : UDR_FMT_B8G8R8A8_UNORM, c->stage_map + rb_off, rb_bytes);
    }
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, 0, as ? 1u : 0u, as ? &c->pr_done[idx] : 0, 1, &c->sw, &idx, 0};
    VkResult pr = vkQueuePresentKHR(c->q, &pi);
    if (pr == VK_ERROR_OUT_OF_DATE_KHR) { c->st.pr_ood++; return pr_recreate(c, want) ? 2 : 0; }
    if (pr < 0) { note_lost(c, pr, "vkQueuePresentKHR"); fail(c, "vkQueuePresentKHR", pr, 0); c->st.pr_fail++; return 0; }
    c->st.pr_shown++; if (as) c->st.pr_async++;
    if (pr == VK_SUBOPTIMAL_KHR || subopt) { c->st.pr_subopt++; if (!pr_recreate(c, want)) return 0; }
    return 1;
}
int udr_present(UdrCtx *c, UdrId image, udr_u32 readback_tag) { return udr_present_region(c, image, 0, 0, readback_tag); }
int udr_present_region(UdrCtx *c, UdrId image, udr_u32 src_w, udr_u32 src_h, udr_u32 readback_tag) {
    if (!c || !c->present_ok) return 0;
    if (c->lost) return 0;   /* device lost: no new work */
    Res *r = res_get(c, image, R_IMAGE);
    if (!r) { fail(c, "present: no such image", 0, image); return 0; }
    if (c->p3) { c->st.pr_calls++; u64 t0 = c->h.ticks ? c->h.ticks() : 0; int k = present_p3(c, r, src_w, src_h, readback_tag); if (c->h.ticks) __atomic_add_fetch(&c->st.pr_cpu_ns, c->h.ticks() - t0, __ATOMIC_RELAXED); return k; }   /* (atomic: w46 M8 udr_present_cpu_ns) */   /* w46 P3 (dev); below: unchanged */
    end_pass_if_open(c);
    if (!submit_wait(c)) return 0;
    VkFormat want = fmt_is_srgb(r->fmt) ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM;
    if (!c->sw || c->sw_fmt != want) { if (note_lost(c, vkDeviceWaitIdle(c->dev), "vkDeviceWaitIdle (present)")) return 0; int k = sw_make(c, want); if (k != 1) return k == 2 ? 2 : 0; }
    u32 idx = 0;
    vkResetFences(c->dev, 1, &c->acq_fence);
    VkResult ar = vkAcquireNextImageKHR(c->dev, c->sw, 1000000000ull, 0, c->acq_fence, &idx);
    if (ar == VK_ERROR_OUT_OF_DATE_KHR) { if (note_lost(c, vkDeviceWaitIdle(c->dev), "vkDeviceWaitIdle (present)")) return 0; sw_make(c, want); return 2; }
    if (ar < 0) { note_lost(c, ar, "vkAcquireNextImageKHR"); fail(c, "vkAcquireNextImageKHR", ar, 0); return 0; }
    { VkResult wr = wait_fence(c, c->acq_fence, "vkWaitForFences (acquire)"); if (wr) { note_lost(c, wr, "vkWaitForFences (acquire)"); fail(c, "vkWaitForFences (acquire)", wr, 0); return 0; } }
    VkExtent2D e = c->sw_ext; u64 rb_bytes = (u64)e.width * e.height * 4;
    if (readback_tag && !stage_ensure(c, rb_bytes)) return 0;
    if (!begin(c)) return 0;
    full_barrier(c);
    VkImage si = c->sw_img[idx];
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, si, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 1, &b);
    /* letterbox: the image scaled to the window with its aspect ratio kept (1:1 when the sizes are equal) */
    u32 sw = src_w && src_w <= r->w ? src_w : r->w, sh = src_h && src_h <= r->h ? src_h : r->h, dw = e.width, dh = (u32)((u64)e.width * sh / sw);
    if (dh > e.height) { dh = e.height; dw = (u32)((u64)e.height * sw / sh); }
    i32 ox = (i32)(e.width - dw) / 2, oy = (i32)(e.height - dh) / 2;
    VkClearColorValue black = {{0, 0, 0, 1}};
    vkCmdClearColorImage(c->cb, si, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &b.subresourceRange);
    VkMemoryBarrier tb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &tb, 0, 0, 0, 0);
    VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(i32)sw, (i32)sh, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{ox, oy, 0}, {ox + (i32)dw, oy + (i32)dh, 1}}};
    vkCmdBlitImage(c->cb, r->img, VK_IMAGE_LAYOUT_GENERAL, si, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, (dw == sw && dh == sh) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    VkImageLayout last = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    if (readback_tag) {
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT; b.oldLayout = last; b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 1, &b);
        VkBufferImageCopy bic = {c->stage_used, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {e.width, e.height, 1}};
        vkCmdCopyImageToBuffer(c->cb, si, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, c->stage, 1, &bic);
        last = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    }
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT; b.dstAccessMask = 0; b.oldLayout = last; b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, 0, 0, 0, 1, &b);
    u64 rb_off = c->stage_used;
    if (!submit_wait(c)) return 0;   /* the copy has finished: the present needs no semaphore */
    if (readback_tag && c->h.readback) c->h.readback(c->h.user, readback_tag, e.width, e.height, c->sw_fmt == VK_FORMAT_B8G8R8A8_SRGB ? UDR_FMT_B8G8R8A8_SRGB : UDR_FMT_B8G8R8A8_UNORM, c->stage_map + rb_off, rb_bytes);
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, 0, 0, 0, 1, &c->sw, &idx, 0};
    VkResult pr = vkQueuePresentKHR(c->q, &pi);
    if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR) { if (note_lost(c, vkDeviceWaitIdle(c->dev), "vkDeviceWaitIdle (present)")) return 0; sw_make(c, want); return pr == VK_SUBOPTIMAL_KHR ? 1 : 2; }
    if (pr < 0) { note_lost(c, pr, "vkQueuePresentKHR"); fail(c, "vkQueuePresentKHR", pr, 0); return 0; }
    c->st.submits += 0;
    return 1;
}
