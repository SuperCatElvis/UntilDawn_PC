/* p5_cpu_test.c - w42_p5 (v0.6.0 P5) CPU-only test of the load-time patches, run natively on this PC (no game files, no GPU):
 *   X5  --int3-static: the four detour forms of patch_int3 (jcc before the int3 with replayed instructions, jcc + cave,
 *       forward cover, forward cover with a final jmp through a cave, pre-cover, a rewritten branch source) on synthetic code:
 *       paths that skip the int3 give the original results with no hit (in-process); every path that reaches an int3 is run
 *       in a child process (this exe --hit K) and must end as in the game: GAME ASSERTION logged, exit 3 (no continue path
 *       exists any more: the dev-only continue option is removed from the source, v0.6.0 P5); all-or-nothing
 *       refusal when one byte differs;
 *   X3  patch_extrq: exact-byte (FNV) check of a synthetic site; detour result = reference on 100,000 operands;
 *   X3  ISA: a short (formerly trap) MOVBE site detoured through a cave, result checked;
 *   M5  --nx-data: game data memory committed PAGE_READWRITE (not executable) and still write-watched; default unchanged.
 * Build (Windows, LLVM): see tools\build_p5_test.ps1 in the w42_p5 worker folder. Exit 0 = every check passed. */
#define E3_NO_MAIN
#include "../e3_loader.c"
static int g_fail, g_pass;
static void ck(const char *what, int ok) { say(ok ? "PASS " : "FAIL "); say(what); say("\n"); if (ok) g_pass++; else g_fail++; }
typedef u64 (*fn1)(u64);
static u8 *emit(u8 *w, const char *hex) {   /* "48 89 c8 ..." */
    while (*hex) { while (*hex == ' ') hex++; if (!*hex) break; int h = 0; for (int k = 0; k < 2; k++) { char c = *hex++; h = h * 16 + (c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10); } *w++ = (u8)h; }
    return w;
}
static u64 hits_at(u32 id) { return g_int3_hits ? g_int3_hits[id] : 0; }
static int hit_child(int k) {   /* run this exe again with --hit K: the path through int3 K; returns the child's exit code */
    char self[600], cmd[700]; plat_exe_path(self, sizeof self); int n = 0;
    cmd[n++] = '"'; for (const char *q = self; *q && n < 640; q++) cmd[n++] = *q; cmd[n++] = '"';
    const char *a = " --hit "; while (*a) cmd[n++] = *a++; cmd[n++] = (char)('0' + k); cmd[n] = 0;
    return plat_run_child(cmd);
}
int e3_main(int argc, char **argv) {
    int hit = -1; for (int i = 1; i + 1 < argc; i++) if (str_eq(argv[i], "--hit")) hit = argv[i + 1][0] - '0';
    if (hit < 0) say("p5_cpu_test (w42_p5)\n");
    /* ---------------- X5: synthetic module: code at m, stubs after m->size (as the loader lays the image out) */
    Module M; h_memset(&M, 0, sizeof M); M.size = 0x10000;
    M.base = (u8 *)plat_alloc_rwx(M.size + 0x100000); if (!M.base) { say("no memory\n"); return 2; }
    mem_fill(M.base, 0xcc, M.size);
    u8 *b = M.base;
    /* f1 @0x100: mov rax,rcx; test rcx,rcx; jne +1; int3; add rax,5; ret   (kind 1, cover = test + jne + int3, pj 3) */
    emit(b + 0x100, "48 89 c8 48 85 c9 75 01 cc 48 83 c0 05 c3");
    /* f2 @0x200: mov rax,rcx; test rcx,rcx; jne +1; int3; add rax,6; ret + 0x40 bytes later a 5-byte cave (kind 1 via cave) */
    emit(b + 0x200, "48 89 c8 48 85 c9 75 01 cc 48 83 c0 06 c3");
    /* f3 @0x300: mov rax,rcx; int3; add rax,1; ret   (kind 2, cover int3 + add = 5) */
    emit(b + 0x300, "48 89 c8 cc 48 83 c0 01 c3");
    /* f4 @0x400: mov rax,rcx; int3; jmp +4; int3 x4; add rax,2; ret   (kind 2 with final jmp, cover 3 -> cave) */
    emit(b + 0x400, "48 89 c8 cc eb 04 cc cc cc cc 48 83 c0 02 c3");
    /* f5 @0x500: mov rax,rcx; add rax,3; int3; ret   (kind 3: pre-cover [0x500, 0x508), int3 at +7) */
    emit(b + 0x500, "48 89 c8 48 83 c0 03 cc c3");
    /* f6 @0x600: mov rax,rcx; test rcx,rcx; je rel32 fail; ret; fail(@0x60f): int3; add rax,9; ret   (kind 4, source rewritten) */
    emit(b + 0x600, "48 89 c8 48 85 c9 0f 84 03 00 00 00 c3 cc cc cc 48 83 c0 09 c3");
    /* f7 @0x700: flags + many registers live across the int3: mov rax,rcx; mov rdx,rcx; mov r8,rcx; mov r11,rcx; cmp rcx,5;
       int3; seta cl; movzx ecx,cl; add rax,rdx; add rax,r8; add rax,r11; add rax,rcx; ret  (kind 2: 4x + (x > 5): flags and registers kept) */
    emit(b + 0x700, "48 89 c8 48 89 ca 49 89 c8 49 89 cb 48 83 f9 05 cc 0f 97 c1 0f b6 c9 48 01 d0 4c 01 c0 4c 01 d8 48 01 c8 c3");
    Int3Site T[8]; Int3Cave C[3]; h_memset(T, 0, sizeof T); h_memset(C, 0, sizeof C);
    T[0] = (Int3Site){0x103, 1, 6, 5, 3, 0, 0, 5, 0x109, 0};          /* test(3) jne(2) int3: va = test, pj 3, jcc -> 0x109 */
    T[1] = (Int3Site){0x206, 1, 3, 2, 0, 0, 0, 5, 0x209, 0};          /* jne + int3 = 3 bytes: cave */
    C[0] = (Int3Cave){0x206, 0x240, 0};
    T[2] = (Int3Site){0x303, 2, 5, 0, 0, 4, 0, 0, 0, 0};              /* int3 + add (4 bytes tail) */
    T[3] = (Int3Site){0x403, 2, 3, 0, 0, 0, 1, 0, 0x40a, 0};          /* int3 + jmp short -> 0x40a: cave, br 1 */
    C[1] = (Int3Cave){0x403, 0x440, 0};
    T[4] = (Int3Site){0x500, 3, 8, 7, 7, 0, 0, 0, 0, 0};              /* pre-cover */
    T[5] = (Int3Site){0x606, 4, 6, 0, 0, 0, 0, 4, 0x60f, 0};          /* je rel32 -> int3 at 0x60f */
    T[6] = (Int3Site){0x710, 2, 7, 0, 0, 6, 0, 0, 0, 0};              /* int3 + seta cl (3) + movzx ecx,cl (3) */
    for (int i = 0; i < 7; i++) T[i].h = rdtsc_fnv(b + T[i].va, T[i].cover);
    for (int i = 0; i < 2; i++) C[i].h = rdtsc_fnv(b + C[i].cave, 5);
    fn1 f1 = (fn1)(b + 0x100), f2 = (fn1)(b + 0x200), f3 = (fn1)(b + 0x300), f4 = (fn1)(b + 0x400), f5 = (fn1)(b + 0x500), f6 = (fn1)(b + 0x600), f7 = (fn1)(b + 0x700);
    /* all-or-nothing: one wrong hash -> nothing written */
    { u32 keep = T[3].h; T[3].h ^= 1; g_int3_test_tab = T; g_int3_test_caves = C; g_stub_w = b + M.size;
      u32 h0 = rdtsc_fnv(b, M.size); int r = patch_int3(&M); ck("int3: one byte of the table wrong -> refused (-1), nothing written", r == -1 && rdtsc_fnv(b, M.size) == h0); T[3].h = keep; }
    g_int3_test_tab = T; g_int3_test_caves = C; g_stub_w = b + M.size;
    if (hit >= 0) {   /* child: apply the table, take path K through its int3; the process must end in int3_hit (exit 3) */
        if (patch_int3(&M) != 0) return 7;
        switch (hit) { case 0: f1(0); break; case 1: f2(0); break; case 2: f3(1); break; case 3: f4(5); break;
                       case 4: f5(1); break; case 5: f6(0); break; case 6: f7(9); break; }
        say("child: returned from an int3 path - the assertion did not stop the process\n"); return 9;
    }
    ck("int3: synthetic table applied (7 sites, 2 caves)", patch_int3(&M) == 0 && g_int3_applied == 7 && g_int3_caved == 2);
    ck("int3 kind 1 (jcc + replayed test): path skipping the int3 -> x+5, no hit", f1(7) == 12 && hits_at(0) == 0);
    ck("int3 kind 1 via cave: path skipping the int3 -> x+6, no hit", f2(4) == 10 && hits_at(1) == 0);
    ck("int3 kind 4 (branch source rewritten): path skipping the int3 -> x, no hit", f6(3) == 3 && hits_at(5) == 0);
    { static const char *kn[7] = {"kind 1 (jcc + replayed test)", "kind 1 via cave", "kind 2 (forward cover)", "kind 2 + final jmp through a cave",
                                   "kind 3 (pre-cover)", "kind 4 (branch source rewritten)", "kind 2 with flags + registers live"};
      for (int k = 0; k < 7; k++) { int ec = hit_child(k); char m[160]; int n = 0;
          for (const char *q = "int3 "; *q; q++) m[n++] = *q; for (const char *q = kn[k]; *q; q++) m[n++] = *q;
          for (const char *q = ": a path through the int3 ends the process as a GAME ASSERTION (child exit 3)"; *q; q++) m[n++] = *q; m[n] = 0;
          ck(m, ec == 3); } }
    ck("int3: no hit recorded in this process (no continue path)", g_int3_total == 0);
    /* ---------------- X3: patch_extrq exact-byte check on a synthetic site (as ud_compat) */
    { static const u8 code[] = {0x66, 0x48, 0x0f, 0x6e, 0xc1, 0x66, 0x48, 0x0f, 0x6e, 0xca, 0x66, 0x0f, 0x79, 0xc1, 0x66, 0x48, 0x0f, 0x7e, 0xc0, 0xc3};
      u8 *m = (u8 *)plat_alloc_rwx(1 << 20); mem_copy(m, code, sizeof code);
      ExtrqSite s2[2] = {{10, 4, 9, 0, 1, 0}, {0, 0, 0, 0, 0, 0}}; s2[0].h = extrq_fnv(m + 10, 9) ^ 1;
      Module fake; h_memset(&fake, 0, sizeof fake); fake.base = m; fake.size = 4096; g_stub_w = 0; g_eboot_ver = 103;
      g_test_sites = s2; int n0 = patch_extrq(&fake);
      SysCpu Cc; sys_cpu_detect(&Cc);
      ck("EXTRQ: a site whose bytes differ is refused (no detour; fatal without SSE4a, native with it)", (n0 == -1 && !Cc.has_sse4a) || (n0 == 0 && Cc.has_sse4a));
      s2[0].h ^= 1; g_extrq_patched = 0; int n1 = patch_extrq(&fake); g_test_sites = 0;
      ck("EXTRQ: exact bytes -> detoured", n1 == 1);
      u64 (*xf)(u64, u64) = (u64 (*)(u64, u64))m; int bad = 0; u64 rng = 0x9E3779B97F4A7C15ull;
      for (int i = 0; i < 100000; i++) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; u64 v = rng, ctl = i < 4096 ? (u64)((i & 63) | ((i >> 6) & 63) << 8) : (rng >> 17) & 0x3F3F;
          u32 len = ctl & 63, idx = (ctl >> 8) & 63; u64 ref = v >> idx; if (len) ref = len < 64 ? ref & ((1ull << len) - 1) : ref;
          if (xf(v, ctl) != ref) bad++; }
      ck("EXTRQ detour = reference on 100,000 operands (incl. every len / idx corner)", bad == 0); }
    /* ---------------- X3 ISA: a 4-byte MOVBE site (formerly a UD2 trap site) detoured by jmp rel8 to a 5-byte cave */
    { emit(b + 0x800, "0f 38 f0 01 c3");   /* movbe eax,[rcx]; ret */
      IsaSite s; h_memset(&s, 0, sizeof s); s.va = 0x800; s.kind = ISA_MOVBE; s.len = 4; s.cover = 4; s.w = 32; s.rm = 1; s.mem = 1; s.base = 1; s.index = 0xFF;
      u8 *st = (u8 *)(((u64)g_stub_w + 64 + 15) & ~15ull), *f2h = 0; u8 *e = isa_emit_stub(st, &s, b + 0x800, &f2h, 0);
      isa_write_site(b + 0x800, &s, st, b + 0x840);
      u32 x = 0x11223344u; u64 (*f8)(u32 *) = (u64 (*)(u32 *))(b + 0x800);
      ck("ISA MOVBE via cave: site = jmp rel8 to the cave, cave = jmp rel32 to the stub, no UD2", e && b[0x800] == 0xEB && b[0x801] == 0x3E && b[0x840] == 0xE9 && !(b[0x802] == 0x0F && b[0x803] == 0x0B));
      ck("ISA MOVBE via cave: result = byte-swapped load", (u32)f8(&x) == 0x44332211u); }
    /* ---------------- X1: the game's RDTSCP reader on the game clock (--rdtscp-native) */
    { Module R; h_memset(&R, 0, sizeof R); R.size = 0x8c0000; R.base = (u8 *)plat_alloc_rwx(R.size + 0x10000);
      if (R.base) {
        emit(R.base + 0x8b93b0, "0f 01 f9 89 c0 48 c1 e2 20 48 09 d0 c3");   /* the game's reader (v1.00 = v1.03) */
        ck("RDTSCP reader: cover bytes match the loader's FNV", rdtsc_fnv(R.base + rdtscp_site[0], rdtscp_site[1]) == rdtscp_site[2]);
        u64 (*rf)(void) = (u64 (*)(void))(R.base + 0x8b93b0);
        rdtscp_apply(&R, R.base + R.size);
        u64 sv = g_tsc_mul; g_tsc_mul = 1ull << 32;   /* multiplier 1.0: the detour then returns the host TSC itself */
        u64 t0 = __builtin_ia32_rdtsc(), v = rf(), t1 = __builtin_ia32_rdtsc();
        g_tsc_mul = 1ull << 31;                        /* 0.5: half of it */
        u64 h0 = __builtin_ia32_rdtsc() >> 1, v2 = rf(), h1 = (__builtin_ia32_rdtsc() >> 1) + 1;
        g_tsc_mul = sv;
        ck("RDTSCP reader detoured: jmp at the site, result = scaled counter (x1.0 and x0.5)", R.base[0x8b93b0] == 0xe9 && v >= t0 && v <= t1 && v2 >= h0 && v2 <= h1);
      } }
    /* ---------------- M5: data protection and write watch */
    { u8 *p = (u8 *)plat_alloc_at((void *)0x7f0000000ull, 1 << 20);
      ck("M5 default: game data PAGE_EXECUTE_READWRITE (as before)", p && plat_query_prot((u64)p) == 0x40);
      g_data_prot = 0x04; g_nx_data = 1;
      u8 *q = (u8 *)plat_reserve_at((void *)0x7f0200000ull, 1 << 20); int okc = q && plat_commit(q, 1 << 16);
      ck("M5 --nx-data: committed game data is PAGE_READWRITE (not executable)", okc && plat_query_prot((u64)q) == 0x04);
      if (okc) { q[0x3000] = 1; void *pg[16]; u64 cnt = 16; u32 gran = 0; int r = (int)GetWriteWatch(1, q, 1 << 16, pg, &cnt, &gran);
        ck("M5 --nx-data: MEM_WRITE_WATCH still on (the write is reported)", r == 0 && cnt == 1 && pg[0] == (void *)(q + 0x3000)); }
      u8 *z = (u8 *)plat_alloc_data(1 << 16); ck("M5 --nx-data: plat_alloc_data is PAGE_READWRITE", z && plat_query_prot((u64)z) == 0x04);
      ck("M5: module images stay executable (plat_alloc_rwx)", plat_query_prot((u64)M.base) == 0x40);
      g_data_prot = 0x40; g_nx_data = 0; }
    say(g_fail ? "RESULT: FAIL (" : "RESULT: PASS ("); say_dec(g_pass); say(" passed, "); say_dec(g_fail); say(" failed)\n");
    return g_fail ? 1 : 0;
}
