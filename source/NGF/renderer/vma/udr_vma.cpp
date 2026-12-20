// udr_vma.cpp - the ONE C++ translation unit of udr: hosts AMD's Vulkan Memory Allocator (vk_mem_alloc.h v3.5.0, MIT; licence in
// vma\LICENSE.txt, provenance + sha256 in bench\agents\w46_p2p3\third_party\MANIFEST.md) behind the C API in udr_vma.h.
// w46_p2p3 milestone 4 item 1 (P1CR_PLAN S5), dev option --udr-vma (UDR_CFG_VMA), default OFF.
// Freestanding: -ffreestanding -fno-exceptions -fno-rtti -fno-threadsafe-statics -nostdinc++, include path vma\shim only.
// Everything VMA would take from the C++ standard library is configured below: mutexes (spin + SwitchToThread, kernel32 is
// already imported), atomics (__atomic builtins), min / max / sort (local templates), aligned malloc (udr's host allocator),
// asserts off, stats strings off (no snprintf), Vulkan entry points fetched dynamically through the two loader functions udr
// already has (no static Vulkan import: the exe keeps its import set).
#include "../../runtime/vk/vulkan/vulkan_core.h"
#include <cstdint>
#include <cstring>
#include <utility>

#define NDEBUG 1
#define VMA_VULKAN_HEADERS_ALREADY_INCLUDED 1
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#define VMA_STATS_STRING_ENABLED 0
#define VMA_EXTERNAL_MEMORY_WIN32 0
#define VMA_USE_STL_SHARED_MUTEX 0
#define VMA_CPP20 0
#define VMA_CONFIGURATION_USER_INCLUDES_H "udr_vma_cfg.h"
#define VMA_ASSERT(expr) ((void)0)
#define VMA_HEAVY_ASSERT(expr) ((void)0)
#define VMA_ASSERT_LEAK(expr) ((void)0)
#define VMA_NULL nullptr

extern "C" __declspec(dllimport) int __stdcall SwitchToThread(void);

namespace udrvma {
template <class T> static inline T vmin(const T &a, const T &b) { return b < a ? b : a; }
template <class T> static inline T vmax(const T &a, const T &b) { return a < b ? b : a; }
template <class It, class Cmp> static void vsort(It b, It e, Cmp cmp)   // insertion sort: VMA sorts block lists (tens of entries)
{
    if (b == e) return;
    for (It i = b + 1; i != e; ++i) { auto x = std::move(*i); It j = i; while (j != b && cmp(x, *(j - 1))) { *j = std::move(*(j - 1)); --j; } *j = std::move(x); }
}
struct Mutex {   // short critical sections (VMA metadata updates); single udr backend thread in practice
    volatile int v = 0;
    void Lock() { while (__atomic_exchange_n(&v, 1, __ATOMIC_ACQUIRE)) SwitchToThread(); }
    void Unlock() { __atomic_store_n(&v, 0, __ATOMIC_RELEASE); }
    bool TryLock() { return __atomic_exchange_n(&v, 1, __ATOMIC_ACQUIRE) == 0; }
};
struct RWMutex {
    Mutex m;
    void LockRead() { m.Lock(); } void UnlockRead() { m.Unlock(); } bool TryLockRead() { return m.TryLock(); }
    void LockWrite() { m.Lock(); } void UnlockWrite() { m.Unlock(); } bool TryLockWrite() { return m.TryLock(); }
};
template <class T> struct Atomic {   // the subset of std::atomic VMA uses
    T v;
    Atomic() : v() {}
    Atomic(T x) : v(x) {}
    Atomic(const Atomic &) = delete; Atomic &operator=(const Atomic &) = delete;
    T load(int = 0) const { return __atomic_load_n(&v, __ATOMIC_SEQ_CST); }
    void store(T x, int = 0) { __atomic_store_n(&v, x, __ATOMIC_SEQ_CST); }
    operator T() const { return load(); }
    T operator=(T x) { store(x); return x; }
    T fetch_add(T x, int = 0) { return __atomic_fetch_add(&v, x, __ATOMIC_SEQ_CST); }
    T fetch_sub(T x, int = 0) { return __atomic_fetch_sub(&v, x, __ATOMIC_SEQ_CST); }
    T operator++() { return __atomic_add_fetch(&v, (T)1, __ATOMIC_SEQ_CST); }
    T operator--() { return __atomic_sub_fetch(&v, (T)1, __ATOMIC_SEQ_CST); }
    T operator++(int) { return fetch_add((T)1); }
    T operator--(int) { return fetch_sub((T)1); }
    T operator+=(T x) { return __atomic_add_fetch(&v, x, __ATOMIC_SEQ_CST); }
    T operator-=(T x) { return __atomic_sub_fetch(&v, x, __ATOMIC_SEQ_CST); }
    T exchange(T x, int = 0) { return __atomic_exchange_n(&v, x, __ATOMIC_SEQ_CST); }
    bool compare_exchange_strong(T &e, T x, int = 0, int = 0) { return __atomic_compare_exchange_n(&v, &e, x, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
    bool compare_exchange_weak(T &e, T x, int = 0, int = 0) { return __atomic_compare_exchange_n(&v, &e, x, true, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
};
struct AtomicBool {
    Atomic<unsigned char> a;
    AtomicBool() : a((unsigned char)0) {}
    AtomicBool(bool x) : a((unsigned char)(x ? 1 : 0)) {}
    bool load(int = 0) const { return a.load() != 0; }
    void store(bool x, int = 0) { a.store(x ? 1 : 0); }
    operator bool() const { return load(); }
    bool operator=(bool x) { store(x); return x; }
    bool exchange(bool x, int = 0) { return a.exchange(x ? 1 : 0) != 0; }
    bool compare_exchange_strong(bool &e, bool x, int = 0, int = 0) { unsigned char ee = e ? 1 : 0; bool r = a.compare_exchange_strong(ee, x ? 1 : 0); e = ee != 0; return r; }
    bool compare_exchange_weak(bool &e, bool x, int = 0, int = 0) { return compare_exchange_strong(e, x); }
};
static void *(*g_alloc)(unsigned long long);
static void (*g_free)(void *);
static void *amalloc(size_t size, size_t align)   // aligned host memory from udr's allocator (header keeps the base pointer)
{
    if (!g_alloc) return nullptr;
    if (align < sizeof(void *)) align = sizeof(void *);
    unsigned char *base = (unsigned char *)g_alloc((unsigned long long)size + align + sizeof(void *));
    if (!base) return nullptr;
    uintptr_t p = ((uintptr_t)base + sizeof(void *) + align - 1) & ~(uintptr_t)(align - 1);
    ((void **)p)[-1] = base;
    return (void *)p;
}
static void afree(void *p) { if (p && g_free) g_free(((void **)p)[-1]); }
}

#define VMA_MIN(a, b) (udrvma::vmin((a), (b)))
#define VMA_MAX(a, b) (udrvma::vmax((a), (b)))
#define VMA_SORT(b, e, cmp) udrvma::vsort((b), (e), (cmp))
#define VMA_MUTEX udrvma::Mutex
#define VMA_RW_MUTEX udrvma::RWMutex
#define VMA_ATOMIC_UINT32 udrvma::Atomic<uint32_t>
#define VMA_ATOMIC_UINT64 udrvma::Atomic<uint64_t>
#define VMA_ATOMIC_BOOL udrvma::AtomicBool
#define VMA_SYSTEM_ALIGNED_MALLOC(size, alignment) udrvma::amalloc((size), (alignment))
#define VMA_SYSTEM_ALIGNED_FREE(ptr) udrvma::afree(ptr)

#define VMA_IMPLEMENTATION
#include "vk_mem_alloc.h"

#include "udr_vma.h"

// C++ runtime pieces the freestanding TU references: VMA's polymorphic metadata classes get deleting destructors (which name the
// global operator delete) and vtables (which name _purecall). VMA never calls either: it destroys objects with an explicit
// destructor call + its own free (vma_delete). Both are therefore traps that must never run.
void operator delete(void *, size_t) noexcept { __builtin_trap(); }
void operator delete(void *) noexcept { __builtin_trap(); }
extern "C" int _purecall(void) { __builtin_trap(); }

struct UdrTrimSlot { uint32_t id, since, has; };   // w46 M5: per memory type, the empty block seen and the frame it was first seen empty
struct UdrVma { VmaAllocator a; UdrVmaStats st; UdrTrimSlot tr[VK_MAX_MEMORY_TYPES]; };
// w46 M5: every vkAllocateMemory / vkFreeMemory VMA makes (blocks + dedicated), counted through VMA's public device-memory callbacks
static void VKAPI_PTR dm_alloc_cb(VmaAllocator, uint32_t, VkDeviceMemory, VkDeviceSize size, void *u) { UdrVmaStats *s = (UdrVmaStats *)u; s->dm_allocs++; s->dm_alloc_bytes += size; }
static void VKAPI_PTR dm_free_cb(VmaAllocator, uint32_t, VkDeviceMemory, VkDeviceSize size, void *u) { UdrVmaStats *s = (UdrVmaStats *)u; s->dm_frees++; s->dm_free_bytes += size; }
static unsigned long long (*g_ticks)(void);
static inline unsigned long long tnow() { return g_ticks ? g_ticks() : 0; }

extern "C" void udr_vma_set_ticks(unsigned long long (*ticks)(void)) { g_ticks = ticks; }

extern "C" int udr_vma_create(const UdrVmaInit *in, UdrVma **out)
{
    *out = nullptr;
    if (!in || !in->alloc || !in->free || !in->gipa || !in->gdpa) return VK_ERROR_INITIALIZATION_FAILED;
    udrvma::g_alloc = in->alloc; udrvma::g_free = in->free;
    UdrVma *v = (UdrVma *)udrvma::amalloc(sizeof(UdrVma), 16);
    if (!v) return VK_ERROR_OUT_OF_HOST_MEMORY;
    memset(v, 0, sizeof *v);
    VmaVulkanFunctions fn; memset(&fn, 0, sizeof fn);
    fn.vkGetInstanceProcAddr = in->gipa; fn.vkGetDeviceProcAddr = in->gdpa;
    VmaAllocatorCreateInfo ci; memset(&ci, 0, sizeof ci);
    ci.flags = in->budget_ext ? VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT : 0;
    ci.physicalDevice = in->physical_device; ci.device = in->device; ci.instance = in->instance;
    ci.vulkanApiVersion = in->api_version; ci.pVulkanFunctions = &fn;
    ci.preferredLargeHeapBlockSize = in->block_bytes;
    VkDeviceSize lim[VK_MAX_MEMORY_HEAPS];   // w46 M6 item 2: simulated heap size (VMA refuses past it and caps its budget to it; VMA copies the array)
    if (in->heap_limit && in->heap_limit_index >= 0 && in->heap_limit_index < VK_MAX_MEMORY_HEAPS) {
        for (int i = 0; i < VK_MAX_MEMORY_HEAPS; i++) lim[i] = VK_WHOLE_SIZE;
        lim[in->heap_limit_index] = in->heap_limit; ci.pHeapSizeLimit = lim; }
    VmaDeviceMemoryCallbacks dmc; memset(&dmc, 0, sizeof dmc); dmc.pfnAllocate = dm_alloc_cb; dmc.pfnFree = dm_free_cb; dmc.pUserData = &v->st;   // w46 M5
    ci.pDeviceMemoryCallbacks = &dmc;
    VkResult r = vmaCreateAllocator(&ci, &v->a);
    if (r != VK_SUCCESS) { udrvma::afree(v); return r; }
    *out = v; return VK_SUCCESS;
}

extern "C" void udr_vma_destroy(UdrVma *v) { if (!v) return; vmaDestroyAllocator(v->a); udrvma::afree(v); }

extern "C" int udr_vma_alloc(UdrVma *v, const VkMemoryRequirements *mr, VkBuffer buf, VkImage img, unsigned int kind, UdrVmaBlock *o)
{
    memset(o, 0, sizeof *o);
    unsigned long long t0 = tnow();
    VmaAllocationCreateInfo ac; memset(&ac, 0, sizeof ac);
    ac.usage = VMA_MEMORY_USAGE_UNKNOWN;
    if (kind == UDR_VMA_HOST_CACHED) {
        ac.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
        ac.requiredFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        ac.preferredFlags = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    } else ac.preferredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    VmaAllocation a = nullptr; VmaAllocationInfo ai; memset(&ai, 0, sizeof ai);
    VkResult r = buf ? vmaAllocateMemoryForBuffer(v->a, buf, &ac, &a, &ai)
               : img ? vmaAllocateMemoryForImage(v->a, img, &ac, &a, &ai)
                     : vmaAllocateMemory(v->a, mr, &ac, &a, &ai);
    v->st.alloc_ns += tnow() - t0;
    if (r != VK_SUCCESS) { v->st.fails++; return r; }
    o->alloc = a; o->mem = ai.deviceMemory; o->off = ai.offset; o->size = ai.size; o->map = ai.pMappedData; o->type = ai.memoryType;
    VmaAllocationInfo2 a2; memset(&a2, 0, sizeof a2); vmaGetAllocationInfo2(v->a, a, &a2); o->dedicated = a2.dedicatedMemory ? 1u : 0u;
    v->st.allocs++; if (o->dedicated) v->st.dedicated++;
    return VK_SUCCESS;
}

extern "C" void udr_vma_free(UdrVma *v, void *a)
{
    if (!v || !a) return;
    unsigned long long t0 = tnow();
    vmaFreeMemory(v->a, (VmaAllocation)a);
    v->st.free_ns += tnow() - t0; v->st.frees++;
}

extern "C" void udr_vma_frame(UdrVma *v, unsigned int f) { if (v) vmaSetCurrentFrameIndex(v->a, f); }

extern "C" void udr_vma_stats(UdrVma *v, UdrVmaStats *s)
{
    if (!v) { memset(s, 0, sizeof *s); return; }
    VmaTotalStatistics ts; memset(&ts, 0, sizeof ts); vmaCalculateStatistics(v->a, &ts);
    v->st.blocks = ts.total.statistics.blockCount; v->st.block_bytes = ts.total.statistics.blockBytes;
    v->st.live_allocs = ts.total.statistics.allocationCount; v->st.live_bytes = ts.total.statistics.allocationBytes;
    if (v->st.block_bytes > v->st.peak_block_bytes) v->st.peak_block_bytes = v->st.block_bytes;
    const VkPhysicalDeviceMemoryProperties *mp = nullptr; vmaGetMemoryProperties(v->a, &mp);
    VmaBudget b[VK_MAX_MEMORY_HEAPS]; memset(b, 0, sizeof b); vmaGetHeapBudgets(v->a, b);
    v->st.budget = v->st.usage = 0;
    if (mp) for (uint32_t h = 0; h < mp->memoryHeapCount; h++) if (mp->memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) { v->st.budget += b[h].budget; v->st.usage += b[h].usage; }
    *s = v->st;
}

// w46 M5 item 1: per memory type breakdown (VMA's own public members: m_pBlockVectors, GetBlock, m_pMetadata; dedicated via the
// per-type statistics). Read locks as VMA's own statistics use them. O(blocks).
extern "C" int udr_vma_detail(UdrVma *v, UdrVmaTypeInfo *out, int max)
{
    if (!v || !out || max <= 0) return 0;
    VmaAllocator A = v->a; int n = 0;
    VmaTotalStatistics ts; memset(&ts, 0, sizeof ts); vmaCalculateStatistics(A, &ts);
    for (uint32_t t = 0; t < A->m_MemProps.memoryTypeCount && n < max; t++) {
        UdrVmaTypeInfo ti; memset(&ti, 0, sizeof ti);
        ti.type = t; ti.heap = A->m_MemProps.memoryTypes[t].heapIndex;
        ti.device_local = (A->m_MemProps.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ? 1u : 0u;
        ti.host_visible = (A->m_MemProps.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) ? 1u : 0u;
        VmaBlockVector *bv = A->m_pBlockVectors[t];
        if (bv) {
            VmaMutexLockRead lock(bv->GetMutex(), A->m_UseMutex);
            for (size_t i = 0; i < bv->GetBlockCount(); i++) {
                VmaDeviceMemoryBlock *b = bv->GetBlock(i); VkDeviceSize sz = b->m_pMetadata->GetSize();
                ti.blocks++; ti.block_bytes += sz; ti.used_bytes += sz - b->m_pMetadata->GetSumFreeSize();
                if (b->m_pMetadata->IsEmpty()) { ti.empty_blocks++; ti.empty_bytes += sz; }
                if (ti.nsizes < 16) ti.sizes[ti.nsizes++] = sz;
            }
        }
        // memoryType[t] = blocks + dedicated (VMA counts a dedicated allocation as a block of its own)
        const VmaStatistics &s = ts.memoryType[t].statistics;
        if (s.blockCount > ti.blocks) { ti.dedicated = s.blockCount - ti.blocks; ti.dedicated_bytes = s.blockBytes - ti.block_bytes; }
        if (ti.blocks || ti.dedicated) out[n++] = ti;
    }
    return n;
}

// w46 M5 item 1: explicit empty-block release (--udr-vma-trim). VMA keeps ONE empty block per memory type as hysteresis
// (VmaBlockVector::Free) and has no public "release empty blocks" call. Trim drives VMA's OWN release rule instead of touching its
// internals: when a type has an empty block, a 256-byte probe allocation is placed (NEVER_ALLOCATE: never a new block, never dedicated)
// and freed again; a free that leaves its block non-empty while an empty block exists makes VMA delete its last block if that one is
// empty (the empty block sorts last: most free space). VMA's own budget bookkeeping and vkFreeMemory path are used unchanged.
// Policy: a type's empty block is released once it has been empty for >= min_frames consecutive frames (vmaSetCurrentFrameIndex
// clock), or at once when its heap's usage is >= pressure_pct % of the budget. Returns the number of blocks released.
static int trim_type(UdrVma *v, uint32_t t)
{
    VmaAllocator A = v->a;
    for (int k = 0; k < 4; k++) {   // bounded: VMA sorts its block list one step per call
        VmaAllocationCreateInfo ac; memset(&ac, 0, sizeof ac);
        ac.flags = VMA_ALLOCATION_CREATE_NEVER_ALLOCATE_BIT; ac.memoryTypeBits = 1u << t;
        VkMemoryRequirements mr; mr.size = 256; mr.alignment = 256; mr.memoryTypeBits = 1u << t;
        VmaAllocation pa = nullptr; VmaAllocationInfo ai; memset(&ai, 0, sizeof ai);
        unsigned long long f0 = v->st.dm_frees;
        if (vmaAllocateMemory(A, &mr, &ac, &pa, &ai) != VK_SUCCESS) { v->st.trim_miss++; return 0; }
        vmaFreeMemory(A, pa); v->st.trim_probes++;
        if (v->st.dm_frees != f0) return 1;
    }
    v->st.trim_miss++; return 0;
}
extern "C" int udr_vma_trim(UdrVma *v, unsigned int frame, unsigned int min_frames, unsigned int pressure_pct)
{
    if (!v) return 0;
    VmaAllocator A = v->a; int released = 0;
    VmaBudget bud[VK_MAX_MEMORY_HEAPS]; memset(bud, 0, sizeof bud); vmaGetHeapBudgets(A, bud);
    for (uint32_t t = 0; t < A->m_MemProps.memoryTypeCount; t++) {
        VmaBlockVector *bv = A->m_pBlockVectors[t]; UdrTrimSlot *ts = &v->tr[t];
        if (!bv) continue;
        uint32_t eid = 0, has = 0;
        { VmaMutexLockRead lock(bv->GetMutex(), A->m_UseMutex);
          for (size_t i = 0; i < bv->GetBlockCount(); i++) { VmaDeviceMemoryBlock *b = bv->GetBlock(i); if (b->m_pMetadata->IsEmpty()) { eid = b->GetId(); has = 1; break; } } }
        if (!has) { ts->has = 0; continue; }
        if (!ts->has || ts->id != eid) { ts->has = 1; ts->id = eid; ts->since = frame; }
        const VmaBudget &hb = bud[A->m_MemProps.memoryTypes[t].heapIndex];
        int pressure = pressure_pct && hb.budget && hb.usage * 100 >= hb.budget * (unsigned long long)pressure_pct;
        if ((int)(frame - ts->since) < (int)min_frames && !pressure) continue;
        unsigned long long b0 = v->st.dm_free_bytes;
        if (trim_type(v, t)) { released++; v->st.trims++; v->st.trim_bytes += v->st.dm_free_bytes - b0; if (pressure) v->st.trims_pressure++; ts->has = 0; }
    }
    return released;
}
