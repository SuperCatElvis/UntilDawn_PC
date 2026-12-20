/* udr_device.c - native GPU choice, capability query and hardware report (udr_device.h). Ours.
 * w41_p0 (P0, NGF_NATIVE_AUDIT s7 / D3): extracted from the renderer's earlier device code (STATUS 88 device query, t121 gpu
 * setting, w6_disp early video-memory query, the pipeline-cache header check) into an independent module. Inputs are plain
 * Vulkan queries of the PC's GPUs; no PS4 state, no E6 types or globals. Cross-vendor: NVIDIA / AMD / Intel / others, every
 * feature detected at run time; no vendor extension is required. No C library. */
#include "udr_device.h"
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include "vulkan/vulkan_core.h"

static void udd_zero(void *d, udr_u64 n) { unsigned char *a = (unsigned char *)d; while (n--) *a++ = 0; }
static void udd_cpy(char *d, const char *s, int cap) { int k = 0; while (s && s[k] && k + 1 < cap) { d[k] = s[k]; k++; } if (cap > 0) d[k] = 0; }
typedef struct { char *b; udr_u32 n, cap; } UddS;
static void udd_s(UddS *s, const char *t) { while (t && *t && s->n + 1 < s->cap) s->b[s->n++] = *t++; if (s->cap) s->b[s->n] = 0; }
static void udd_d(UddS *s, udr_u64 v) { char t[24]; int i = 23; t[i] = 0; do { t[--i] = (char)('0' + v % 10); v /= 10; } while (v); udd_s(s, t + i); }
static void udd_x(UddS *s, udr_u64 v) { char t[20]; int i = 19; t[i] = 0; do { t[--i] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v); t[--i] = 'x'; t[--i] = '0'; udd_s(s, t + i); }
static int udd_eqi(const char *a, const char *b) { while (*a && *b) { if ((*a | 0x20) != (*b | 0x20)) return 0; a++; b++; } return !*a && !*b; }

UDR_DEVICE_API int udr_dev_fns(UdrDevFns *f, void *gipa_, void *inst) {
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)gipa_; VkInstance in = (VkInstance)inst;
    udd_zero(f, sizeof *f); if (!gipa || !in) return 0;
    f->gipa = gipa_; f->inst = inst;
    f->props = (void *)gipa(in, "vkGetPhysicalDeviceProperties");
    f->props2 = (void *)gipa(in, "vkGetPhysicalDeviceProperties2");
    f->feats2 = (void *)gipa(in, "vkGetPhysicalDeviceFeatures2");
    f->qfp = (void *)gipa(in, "vkGetPhysicalDeviceQueueFamilyProperties");
    f->memp = (void *)gipa(in, "vkGetPhysicalDeviceMemoryProperties");
    f->exts = (void *)gipa(in, "vkEnumerateDeviceExtensionProperties");
    f->enumpd = (void *)gipa(in, "vkEnumeratePhysicalDevices");
    return f->props && f->qfp && f->memp && f->exts && f->enumpd;   /* props2 / feats2: Vulkan 1.1+ instances (checked per use) */
}
static int udd_has_ext(const UdrDevFns *f, VkPhysicalDevice pd, const char *name) {
    PFN_vkEnumerateDeviceExtensionProperties ex = (PFN_vkEnumerateDeviceExtensionProperties)f->exts;
    static VkExtensionProperties e[512]; static volatile int lk; int r = 0; udr_u32 n = 512;   /* (start-up only; the lock guards the static list) */
    if (!ex) return 0;
    while (__atomic_exchange_n(&lk, 1, __ATOMIC_ACQUIRE)) { }
    if (ex(pd, 0, &n, e) >= 0)
        for (udr_u32 i = 0; i < n && !r; i++) { const char *a = e[i].extensionName, *b = name; while (*a && *a == *b) { a++; b++; } if (!*a && !*b) r = 1; }
    __atomic_store_n(&lk, 0, __ATOMIC_RELEASE);
    return r;
}
UDR_DEVICE_API void udr_dev_query(const UdrDevFns *f, void *pd_, UdrDevCaps *c) {
    VkPhysicalDevice pd = (VkPhysicalDevice)pd_;
    udd_zero(c, sizeof *c); c->qfam = 0xFFFFFFFFu;
    VkPhysicalDeviceProperties p0; ((PFN_vkGetPhysicalDeviceProperties)f->props)(pd, &p0);   /* 1.0 call: safe before the version is known */
    udd_cpy(c->name, p0.deviceName, sizeof c->name);
    c->vendor = p0.vendorID; c->device = p0.deviceID; c->api = p0.apiVersion; c->driver_ver = p0.driverVersion; c->type = (udr_u32)p0.deviceType;
    for (int i = 0; i < 16; i++) c->uuid[i] = p0.pipelineCacheUUID[i];
    c->discrete = p0.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    c->max_push_const = p0.limits.maxPushConstantsSize; c->max_storage_range = p0.limits.maxStorageBufferRange; c->max_aniso = (udr_u32)p0.limits.maxSamplerAnisotropy;
    c->gs_maxv = p0.limits.maxGeometryOutputVertices;
    UddS w = {c->why, 0, sizeof c->why}, l = {c->lacks, 0, sizeof c->lacks};
    { VkPhysicalDeviceMemoryProperties mp; ((PFN_vkGetPhysicalDeviceMemoryProperties)f->memp)(pd, &mp);
      for (udr_u32 i = 0; i < mp.memoryHeapCount && i < VK_MAX_MEMORY_HEAPS; i++) {
          if (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) { if (mp.memoryHeaps[i].size > c->vram) c->vram = mp.memoryHeaps[i].size; }
          else if (mp.memoryHeaps[i].size > c->host_heap) c->host_heap = mp.memoryHeaps[i].size; } }
    { VkQueueFamilyProperties qp[32]; udr_u32 nq = 32; ((PFN_vkGetPhysicalDeviceQueueFamilyProperties)f->qfp)(pd, &nq, qp);
      for (udr_u32 q = 0; q < nq && q < 32; q++) if ((qp[q].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) { c->qfam = q; c->ts_bits = qp[q].timestampValidBits; break; } }
    if (c->api < VK_API_VERSION_1_3) { udd_s(&w, "driver supports Vulkan "); udd_d(&w, VK_API_VERSION_MAJOR(c->api)); udd_s(&w, "."); udd_d(&w, VK_API_VERSION_MINOR(c->api)); udd_s(&w, " (1.3 needed; a driver update may add it); "); }
    else if (f->props2 && f->feats2) {
        VkPhysicalDeviceVulkan11Properties p11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES, 0};
        VkPhysicalDeviceVulkan12Properties p12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES, &p11};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &p12};
        ((PFN_vkGetPhysicalDeviceProperties2)f->props2)(pd, &p2);
        udd_cpy(c->driver_name, p12.driverName, sizeof c->driver_name); udd_cpy(c->driver_info, p12.driverInfo, sizeof c->driver_info);
        c->sg_size = p11.subgroupSize; c->sg_ops = p11.subgroupSupportedOperations; c->sg_stages = p11.subgroupSupportedStages;
        VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, 0};
        VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
        ((PFN_vkGetPhysicalDeviceFeatures2)f->feats2)(pd, &f2);
        const VkPhysicalDeviceFeatures *b = &f2.features; udr_u32 ft = 0;
        if (f13.dynamicRendering) ft |= UDR_DF_DYNREND;
        if (b->fragmentStoresAndAtomics) ft |= UDR_DF_FRAG_STORES;
        if (b->vertexPipelineStoresAndAtomics) ft |= UDR_DF_VTX_STORES;
        if (b->independentBlend) ft |= UDR_DF_INDEP_BLEND;
        if (b->textureCompressionBC) ft |= UDR_DF_BC;
        if (b->shaderStorageImageReadWithoutFormat && b->shaderStorageImageWriteWithoutFormat) ft |= UDR_DF_STORIMG_NOFMT;
        if (b->tessellationShader) ft |= UDR_DF_TESS;
        if (b->geometryShader) ft |= UDR_DF_GS;
        if (b->samplerAnisotropy) ft |= UDR_DF_ANISO;
        if (b->imageCubeArray) ft |= UDR_DF_CUBE_ARRAY;
        if (b->shaderImageGatherExtended) ft |= UDR_DF_GATHER_EXT;
        if (b->depthClamp) ft |= UDR_DF_DEPTH_CLAMP;
        if (b->depthBiasClamp) ft |= UDR_DF_BIAS_CLAMP;
        if (b->depthBounds) ft |= UDR_DF_DEPTH_BOUNDS;
        { udr_u32 ops = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT | VK_SUBGROUP_FEATURE_QUAD_BIT,
                  st = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
          if ((c->sg_ops & ops) == ops && (c->sg_stages & st) == st) ft |= UDR_DF_SUBGROUP; }
        if (udd_has_ext(f, pd, "VK_KHR_swapchain")) ft |= UDR_DF_SWAPCHAIN;
        c->feat = ft;
        if (!(ft & UDR_DF_DYNREND)) udd_s(&w, "no dynamicRendering; ");
    } else udd_s(&w, "the Vulkan instance has no vkGetPhysicalDeviceFeatures2; ");
    if (c->qfam == 0xFFFFFFFFu) udd_s(&w, "no queue family with graphics and compute; ");
    if (!(c->feat & UDR_DF_GS)) c->gs_maxv = 0;
    static const struct { udr_u32 bit; const char *name; } k_full[] = {
        {UDR_DF_FRAG_STORES, "fragmentStoresAndAtomics"}, {UDR_DF_INDEP_BLEND, "independentBlend"}, {UDR_DF_BC, "BC textures"},
        {UDR_DF_STORIMG_NOFMT, "storage images without format"}, {UDR_DF_TESS, "tessellationShader"}, {UDR_DF_GS, "geometryShader"},
        {UDR_DF_SUBGROUP, "subgroup ballot/shuffle/quad in fragment+compute"}};
    c->ok = c->why[0] == 0;
    if (c->ok) for (unsigned i = 0; i < sizeof k_full / sizeof k_full[0]; i++) if (!(c->feat & k_full[i].bit)) { udd_s(&l, k_full[i].name); udd_s(&l, "; "); }
    c->full = c->ok && (c->feat & UDR_DF_FULL) == UDR_DF_FULL;
}

UDR_DEVICE_API int udr_gpu_sel_active(const char *sel) { return sel && sel[0] && !udd_eqi(sel, "auto"); }
UDR_DEVICE_API int udr_gpu_sel_match(const char *sel, udr_u32 i, udr_u32 ndev, const char *name) {
    if (!udr_gpu_sel_active(sel)) return 0;
    int all_digits = 1; for (const char *q = sel; *q; q++) if (*q < '0' || *q > '9') all_digits = 0;
    if (all_digits) { udr_u32 v = 0; for (const char *q = sel; *q && v < 100000; q++) v = v * 10 + (udr_u32)(*q - '0'); if (v < ndev) return v == i; }   /* a number below the GPU count is an index; otherwise part of a name ("5050") */
    for (const char *h = name; *h; h++) { const char *a = h, *b = sel; while (*a && *b && ((*a | 0x20) == (*b | 0x20))) { a++; b++; } if (!*b) return 1; }
    return 0;
}
/* review fix 1: device type rank (discrete 3 > integrated 2 > virtual 1 > CPU / other 0) above video memory: software rasterizers
   report system RAM as device memory and must never outrank a real GPU */
static udr_u32 udd_trank(const UdrDevCaps *c) { return c->type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : c->type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : c->type == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU ? 1 : 0; }
static udr_u64 udd_score(const UdrDevCaps *c) { return (c->full ? 1ull << 62 : 0) + ((udr_u64)udd_trank(c) << 59) + ((c->vram >> 20) & ((1ull << 59) - 1)); }
UDR_DEVICE_API int udr_dev_pick(const UdrDevCaps *c, udr_u32 n, const char *sel, udr_u32 prefer_device, int *sel_hit) {
    int best = -1; udr_u64 bs = 0;
    for (udr_u32 i = 0; i < n; i++) {
        if (prefer_device && i + 1 != prefer_device) continue;
        if (!c[i].ok) continue;
        udr_u64 s = udd_score(&c[i]); if (udr_gpu_sel_match(sel, i, n, c[i].name)) s |= 1ull << 63;
        if (best < 0 || s > bs) { best = (int)i; bs = s; }
    }
    if (sel_hit) *sel_hit = best >= 0 && (bs >> 63);
    return best;
}
static const char *udd_vendor(udr_u32 id) { return id == 0x10DE ? "NVIDIA" : id == 0x1002 ? "AMD" : id == 0x8086 ? "Intel" : id == 0x13B5 ? "ARM" : id == 0x5143 ? "Qualcomm" : id == 0x10005 ? "Mesa" : "other"; }
static const char *udd_type(udr_u32 t) { return t == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? "discrete" : t == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? "integrated" : t == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU ? "virtual" : t == VK_PHYSICAL_DEVICE_TYPE_CPU ? "CPU (software)" : "other"; }
UDR_DEVICE_API udr_u32 udr_dev_report(const UdrDevCaps *c, udr_u32 idx, const UdrDevCaps *best, int best_idx, int sel_hit, const char *sel, udr_u32 prefer_device, char *out, udr_u32 cap) {
    UddS t = {out, 0, cap}; if (cap) out[0] = 0;
    udd_s(&t, "udr: GPU "); udd_d(&t, idx); udd_s(&t, ": "); udd_s(&t, c->name); udd_s(&t, " ["); udd_s(&t, udd_vendor(c->vendor)); udd_s(&t, " "); udd_x(&t, c->vendor); udd_s(&t, ":"); udd_x(&t, c->device); udd_s(&t, "] ");
    udd_s(&t, udd_type(c->type)); udd_s(&t, ", Vulkan "); udd_d(&t, VK_API_VERSION_MAJOR(c->api)); udd_s(&t, "."); udd_d(&t, VK_API_VERSION_MINOR(c->api)); udd_s(&t, "."); udd_d(&t, VK_API_VERSION_PATCH(c->api));
    udd_s(&t, ", driver "); udd_s(&t, c->driver_name[0] ? c->driver_name : "?"); udd_s(&t, " "); udd_s(&t, c->driver_info); udd_s(&t, " (raw "); udd_x(&t, c->driver_ver); udd_s(&t, ")\n");
    udd_s(&t, "udr:   memory: device-local "); udd_d(&t, c->vram >> 20); udd_s(&t, " MB, other heap (system memory for the GPU) "); udd_d(&t, c->host_heap >> 20);
    udd_s(&t, " MB; limits: push constants "); udd_d(&t, c->max_push_const); udd_s(&t, " B, storage buffer range "); udd_d(&t, c->max_storage_range >> 20); udd_s(&t, " MB, anisotropy "); udd_d(&t, c->max_aniso);
    udd_s(&t, ", GS output vertices "); udd_d(&t, c->gs_maxv); udd_s(&t, "; subgroups size "); udd_d(&t, c->sg_size); udd_s(&t, " ops "); udd_x(&t, c->sg_ops); udd_s(&t, " stages "); udd_x(&t, c->sg_stages);
    udd_s(&t, "; timestamp bits "); udd_d(&t, c->ts_bits); udd_s(&t, "; features "); udd_x(&t, c->feat); udd_s(&t, "\n");
    if (!c->ok) { udd_s(&t, "udr:   NOT USABLE: "); udd_s(&t, c->why); udd_s(&t, "\n"); return t.n; }
    if (c->lacks[0]) { udd_s(&t, "udr:   usable, incomplete picture - lacks: "); udd_s(&t, c->lacks); udd_s(&t, "\n"); }
    if (best_idx == (int)idx) { udd_s(&t, "udr:   CHOSEN"); udd_s(&t, sel_hit ? " (gpu setting \"" : " (automatic: complete features, discrete, then most video memory)"); if (sel_hit) { udd_s(&t, sel); udd_s(&t, "\")"); } udd_s(&t, "\n"); }
    else {   /* review fix 2: the reason in the order udr_dev_pick decides */
        udd_s(&t, "udr:   not chosen: ");
        if (prefer_device && idx + 1 != prefer_device) udd_s(&t, "the host asked for another device (prefer_device)");
        else if (!best) udd_s(&t, "no device chosen");
        else if (sel_hit) udd_s(&t, "the gpu setting names another GPU");
        else if (best->full && !c->full) udd_s(&t, "lacks features the chosen GPU has");
        else if (udd_trank(best) > udd_trank(c)) { udd_s(&t, "device type "); udd_s(&t, udd_type(c->type)); udd_s(&t, " ranks below the chosen GPU's ("); udd_s(&t, udd_type(best->type)); udd_s(&t, ")"); }
        else if ((best->vram >> 20) > (c->vram >> 20)) udd_s(&t, "less video memory");
        else udd_s(&t, "an equal GPU comes first in the list");
        udd_s(&t, "\n");
    }
    return t.n;
}
UDR_DEVICE_API udr_u64 udr_dev_early_vram(void *gipa_, const char *sel, char *name, int cap) {
    if (cap > 0) name[0] = 0;
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)gipa_; if (!gipa) return 0;
    PFN_vkCreateInstance ci = (PFN_vkCreateInstance)gipa(0, "vkCreateInstance"); if (!ci) return 0;
    VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO, 0, "Until Dawn", 1, "udr", 1, VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, 0, 0, &ai, 0, 0, 0, 0};
    VkInstance in = 0; if (ci(&ici, 0, &in) != VK_SUCCESS || !in) return 0;
    PFN_vkDestroyInstance di = (PFN_vkDestroyInstance)gipa(in, "vkDestroyInstance");
    udr_u64 vram = 0; UdrDevFns f;
    if (udr_dev_fns(&f, gipa_, in)) {
        VkPhysicalDevice pds[16]; udr_u32 n = 16;
        if (((PFN_vkEnumeratePhysicalDevices)f.enumpd)(in, &n, pds) >= 0) {
            UdrDevCaps c[16]; for (udr_u32 i = 0; i < n && i < 16; i++) udr_dev_query(&f, pds[i], &c[i]);
            int b = udr_dev_pick(c, n < 16 ? n : 16, sel, 0, 0);
            if (b >= 0) { vram = c[b].vram; udd_cpy(name, c[b].name, cap); }
        }
    }
    if (di) di(in, 0);
    return vram;
}
UDR_DEVICE_API int udr_pcache_header_check(const void *data, udr_u64 n, udr_u32 vendor, udr_u32 device, const unsigned char *uuid, int *same) {
    const unsigned char *d = (const unsigned char *)data; if (same) *same = 0;
    if (!d || n < 32) return 0;
    udr_u32 hlen = *(const udr_u32 *)d, hver = *(const udr_u32 *)(d + 4), vend = *(const udr_u32 *)(d + 8), devid = *(const udr_u32 *)(d + 12);
    if (hlen < 32 || hver != 1 /* VK_PIPELINE_CACHE_HEADER_VERSION_ONE */) return 0;
    int s = vend == vendor && devid == device; for (int i = 0; i < 16; i++) if (d[16 + i] != uuid[i]) s = 0;
    if (same) *same = s;
    return 1;
}
