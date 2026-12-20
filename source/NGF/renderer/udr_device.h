/* udr_device.h - native GPU choice, capability query and hardware report for the UD renderer (udr). Ours.
 * P0 (NGF_NATIVE_AUDIT s7 / D3): built from the renderer's earlier device code (device query, scored choice, the gpu setting,
 * early video-memory query, pipeline-cache header check) as an independent module: plain Vulkan queries of the PC's GPUs, no
 * PS4 state, no E6 types. Cross-vendor: every capability is detected at run time; nothing vendor-specific is required.
 * No C library is used (the backend's rule). Compiled inside udr_vk.c (#include "udr_device.c") until the build lists it. */
#ifndef UDR_DEVICE_H
#define UDR_DEVICE_H
#include "udr_ir.h"
/* w41_p0 review fix 5: static while udr_vk.c #includes the .c (udr_vk.c defines UDR_DEVICE_API static); empty when built on its own */
#ifndef UDR_DEVICE_API
#define UDR_DEVICE_API
#endif

/* features NGF uses when the device offers them (UdrDevCaps.feat) */
enum {
    UDR_DF_DYNREND = 1 << 0,        /* dynamicRendering (Vulkan 1.3): REQUIRED */
    UDR_DF_FRAG_STORES = 1 << 1,    /* fragmentStoresAndAtomics: the game's pixel shaders write memory (hair fragment lists) */
    UDR_DF_VTX_STORES = 1 << 2,     /* vertexPipelineStoresAndAtomics */
    UDR_DF_INDEP_BLEND = 1 << 3,    /* independentBlend: per-target blend state */
    UDR_DF_BC = 1 << 4,             /* textureCompressionBC: the game's textures */
    UDR_DF_STORIMG_NOFMT = 1 << 5,  /* shaderStorageImageRead/WriteWithoutFormat */
    UDR_DF_TESS = 1 << 6,           /* tessellationShader: native tessellation */
    UDR_DF_GS = 1 << 7,             /* geometryShader: native geometry stage (fur, fibres) */
    UDR_DF_ANISO = 1 << 8,          /* samplerAnisotropy */
    UDR_DF_CUBE_ARRAY = 1 << 9,     /* imageCubeArray */
    UDR_DF_GATHER_EXT = 1 << 10,    /* shaderImageGatherExtended (texel offsets) */
    UDR_DF_DEPTH_CLAMP = 1 << 11,
    UDR_DF_BIAS_CLAMP = 1 << 12,
    UDR_DF_DEPTH_BOUNDS = 1 << 13,
    UDR_DF_SUBGROUP = 1 << 14,      /* basic + ballot + shuffle + quad subgroup operations in fragment and compute shaders (append counters, quad swizzles) */
    UDR_DF_SWAPCHAIN = 1 << 15,     /* VK_KHR_swapchain (presentation; not needed offscreen) */
};
/* what a complete picture needs (a device missing one is still usable, but ranked after complete ones and reported) */
#define UDR_DF_FULL (UDR_DF_FRAG_STORES | UDR_DF_INDEP_BLEND | UDR_DF_BC | UDR_DF_STORIMG_NOFMT | UDR_DF_TESS | UDR_DF_GS | UDR_DF_SUBGROUP)

typedef struct {
    char name[256], driver_name[256], driver_info[256];
    char why[256];      /* not usable: the missing requirements ("" = usable) */
    char lacks[256];    /* usable, but these UDR_DF_FULL features are missing ("" = complete) */
    udr_u32 vendor, device, api, driver_ver, type, qfam;   /* type: VkPhysicalDeviceType; qfam: first graphics + compute queue family */
    unsigned char uuid[16];                                /* pipelineCacheUUID */
    udr_u64 vram, host_heap;                               /* largest device-local heap; largest heap that is not device-local (system memory the GPU uses) */
    udr_u32 max_push_const, max_storage_range, max_aniso, gs_maxv, sg_size, sg_ops, sg_stages, ts_bits;
    udr_u32 feat;                                          /* UDR_DF_* the device offers */
    int ok, full, discrete;
} UdrDevCaps;

/* Vulkan instance-level entry points the module uses (resolved from vkGetInstanceProcAddr) */
typedef struct { void *gipa, *inst; void *props, *props2, *feats2, *qfp, *memp, *exts, *enumpd; } UdrDevFns;

/* fills fns from a loader's vkGetInstanceProcAddr and an instance; 0 if a needed entry point is missing */
UDR_DEVICE_API int udr_dev_fns(UdrDevFns *f, void *vk_get_instance_proc_addr, void *instance);
/* the capabilities of one physical device against NGF's requirements */
UDR_DEVICE_API void udr_dev_query(const UdrDevFns *f, void *physical_device, UdrDevCaps *c);
/* does a gpu setting name device i ("1": its index in the list) or part of its name ("radeon", "RTX 5050")? "" / "auto": no */
UDR_DEVICE_API int udr_gpu_sel_match(const char *sel, udr_u32 i, udr_u32 ndev, const char *name);
/* the choice (pure, testable without a GPU): among usable devices (and only device prefer_device - 1 when prefer_device != 0),
   the gpu setting first, then complete (UDR_DF_FULL) before incomplete, then the device type (discrete > integrated > virtual >
   CPU / other: a software rasterizer never wins on its reported memory), then the most video memory;
   the earlier one on a tie. Returns the index or -1; *sel_hit = 1 when the gpu setting decided. */
UDR_DEVICE_API int udr_dev_pick(const UdrDevCaps *c, udr_u32 n, const char *sel, udr_u32 prefer_device, int *sel_hit);
/* the hardware report of device idx (CHOSEN, or the reason against `best`); prefer_device as given to udr_dev_pick; returns the length */
UDR_DEVICE_API udr_u32 udr_dev_report(const UdrDevCaps *c, udr_u32 idx, const UdrDevCaps *best, int best_idx, int sel_hit, const char *sel, udr_u32 prefer_device, char *out, udr_u32 cap);
/* is a gpu setting given at all (not 0 / "" / "auto")? */
UDR_DEVICE_API int udr_gpu_sel_active(const char *sel);
/* early query (before the renderer starts): the video memory of the GPU the same choice (udr_dev_pick, as udr_create with
   UDR_CFG_DEVICE_SELECT) would use; makes and destroys its own
   instance. 0: unknown. name receives that GPU's name. */
UDR_DEVICE_API udr_u64 udr_dev_early_vram(void *vk_get_instance_proc_addr, const char *sel, char *name, int cap);
/* a VkPipelineCache file's header (VK_PIPELINE_CACHE_HEADER_VERSION_ONE): returns 0 when it is not a known header; *same = 1 when
   it names this vendor, device and pipelineCacheUUID (a driver update changes the UUID: the file is then not given to the driver) */
UDR_DEVICE_API int udr_pcache_header_check(const void *data, udr_u64 n, udr_u32 vendor, udr_u32 device, const unsigned char *uuid, int *same);
#endif
