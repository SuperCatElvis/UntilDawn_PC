/* syscheck_host_test.c - Linux host test of the CPU-side compatibility code (STATUS 88): CPU feature detection on this
   machine, and (when the CPU has SSE4a) the real EXTRQ against the independent reference on 1,000,000 operands. The EXTRQ trap
   emulation this test also checked is deleted (v0.6.0 P5 / audit X3: every EXTRQ site is detoured at load). Build: gcc -O1 -o syscheck_host_test syscheck_host_test.c */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64; typedef int32_t i32; typedef int64_t i64;
#include "e3_syscheck.h"
static u64 extrq_ref(u64 v, u64 ctl) { u32 len = ctl & 63, idx = (ctl >> 8) & 63; v >>= idx; if (!len) return v; return len < 64 ? v & ((1ull << len) - 1) : v; }
static u64 rng = 0x9E3779B97F4A7C15ull; static u64 rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }
int main(void) {
    SysCpu C; sys_cpu_detect(&C); char d[400]; sys_cpu_describe(&C, d, sizeof d);
    printf("cpu: %s\nrequired features present: %s %s\n", d, C.ok ? "yes" : "NO:", C.missing);
    int bad = 0;
    if (C.has_sse4a) {
        int b2 = 0;
        for (long i = 0; i < 1000000; i++) { u64 v = rnd(), ctl = i < 4096 ? (u64)((i & 63) | ((i >> 6) & 63) << 8) : (rnd() & 0x3F3F); u64 r;
            __asm__ volatile("movq %1, %%xmm0\n movq %2, %%xmm1\n extrq %%xmm1, %%xmm0\n movq %%xmm0, %0" : "=r"(r) : "r"(v), "r"(ctl) : "xmm0", "xmm1");
            if (r != extrq_ref(v, ctl)) b2++; }
        printf("native EXTRQ (this AMD CPU) vs reference: %d mismatches -> %s\n", b2, b2 ? "FAIL" : "PASS"); bad += b2;
    } else printf("native EXTRQ: not available on this CPU (no SSE4a), skipped\n");
    return bad ? 1 : 0;
}
