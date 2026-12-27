/* ngf_lim_rep.c - n363: the report of ngf_lim.c (after ngf_mem.c: reads its peaks) */
static void lim_report(void) {
    g_lim[LIM_TEXW].n = g_n339_c[2];
    g_lim[LIM_SAMPLED].n = g_n363_smp; g_lim[LIM_SAMPLED].amax = g_n363_smpmax;
    u32 ns = 0; for (u32 s = 0; s < LIM_N; s++) if (g_lim[s].n) ns++;
    say("  NGF LIMITS LEDGER (L = lost, D = replaced by an assumption, V = not fully verified): "); say_dec(ns); say(" of "); say_dec(LIM_N); say(" sites hit\n");
    for (u32 s = 0; s < LIM_N; s++) { if (!g_lim[s].n) continue; char c[3] = {g_lim_nm[s].cl, ' ', 0};
        say("    "); say(c); say_dec((i64)g_lim[s].n); say("  "); say(g_lim_nm[s].name); say("; largest asked "); say_dec((i64)g_lim[s].amax);
        if (g_lim[s].n > LIM_DETAIL) say(" (examples from the first 4096)"); say("\n");
        for (u32 i = 0; i < g_lim[s].ne; i++) { const LimE *e = &g_lim[s].e[i]; say("        "); say_hex(e->key); say(" x "); say_dec((i64)e->n); say(", asked "); say_dec((i64)e->ask); say(", limit "); say_dec((i64)e->lim);
            say(", flips "); say_dec(e->f0); say(" to "); say_dec(e->f1); say(" ("); say_dec(e->nfl); say(" flips), shader "); say_hex(e->ps); say(", line "); say_dec(e->line); say("\n"); }
        if (g_lim[s].lost) { say("        LEDGER LOSS: examples not recorded (site busy) "); say_dec((i64)g_lim[s].lost); say("\n"); }
        if (g_lim[s].other) { say("        other keys "); say_dec((i64)g_lim[s].other); say("\n"); } }
    static const u8 rj[] = {C5R_NOVK, C5R_NOXPC, C5R_UNRES, C5R_IMG, C5R_BUFRD, C5R_RING, C5R_RT, C5R_RTFMT, C5R_DEP, C5R_DEPFMT, C5R_IDX, C5R_XFULL, C5R_BFULL, C5R_NOREC, C5R_TWFULL, C5R_FBNO, C5R_XOP, C5R_DCLNO,
        C5R_CSPROG, C5R_CSSCR, C5R_CSFAIL, C5R_CSNB, C5R_CSNOREC, C5R_CFBAD, C5R_STALE, C5R_CALV, C5R_SDNO, C5R_LWXD, C5R_BKFULL};
    for (u32 i = 0; i < sizeof rj; i++) if (g_c5_n[rj[i]]) { say("    refused / skipped: "); say_dec((i64)g_c5_n[rj[i]]); say("  "); say(g_c5_rn[rj[i]]); say("\n"); }
    if (g_g2s_loops_over) { say("    L shader analysis: backward branches beyond the loop table "); say_dec((i64)g_g2s_loops_over); say("\n"); }
    lim_gauge("write-tracking baselines", g_nm_hw_pbin, NM_PB_N / 2); lim_gauge("GPU-written range list", g_nm_ivpk, NM_IVCAP);
    lim_gauge("written ranges per check", g_nm_wfpk, OW_GROW() ? NM_WMAX : NM_WF_N); lim_gauge("release queue", g_nm_umpk, OW_GROW() ? NM_GMAX : NM_UM_N); lim_gauge("dirty pages per check", g_nm_candpk, OW_GROW() ? NM_CMAX : NM_CAND_N);
    if (g_ow_c) { lim_gauge("owner claims (grows)", g_ow_nc, OW_CN / 4 * 3); lim_gauge("owner pages (grows)", g_ow_np, OW_PN / 4 * 3); }
    say("    n494 lists grown (intervals / written ranges / releases / dirty pages / owner tables): "); for (u32 i = 0; i < 5; i++) { say_dec((i64)g_nm_ggr[i]); say(i < 4 ? " / " : "\n"); }
    lim_gauge("bias tables", g_nm_hw_tb, NM_TB_N);
    lim_gauge("depth twins (now)", g_c5_ntw, 512);
    /* balance: every operation asked for must be recorded, or refused with a counted reason; what is left over is the silent part */
    { u64 rs = 0; static const u8 cr[] = {C5R_CSPROG, C5R_CSSCR, C5R_CSPEND, C5R_CSFAIL, C5R_CSNB}; for (u32 i = 0; i < sizeof cr; i++) rs += g_c5_n[cr[i]];
      say("    BALANCE dispatches: seen in the window "); say_dec((i64)g_c5_n[C5R_CSW]); say(", recorded "); say_dec((i64)g_c5_n[C5R_CSREC]); say(", refused for a compute reason "); say_dec((i64)rs); say(", executed "); say_dec((i64)g_c5_n[C5R_CSEXEC]);
      say("; not explained by these "); say_dec((i64)g_c5_n[C5R_CSW] - (i64)g_c5_n[C5R_CSREC] - (i64)rs); say("\n"); }
    { u64 tr = 0, gr = 0; for (u32 i = C5T_NOFEAT; i <= C5T_UDF; i++) tr += g_c5_tn[i]; for (u32 i = C5G_NOFEAT; i <= C5G_UDF; i++) gr += g_c5_gn[i];
      say("    BALANCE tessellated draws: seen "); say_dec((i64)g_c5_tn[C5T_WIN]); say(", recorded "); say_dec((i64)g_c5_tn[C5T_REC]); say(", refused "); say_dec((i64)tr); say("; geometry-shader draws: seen "); say_dec((i64)g_c5_gn[C5G_WIN]); say(", recorded "); say_dec((i64)g_c5_gn[C5G_REC]); say(", refused "); say_dec((i64)gr); say("\n"); }
    { u64 en = g_ngf_kind_n[0] + g_ngf_kind_n[1] + g_ngf_kind_n[2];   /* the three draw entry points of the game */
      say("    BALANCE draws: game calls "); say_dec((i64)en); say(", recorded "); say_dec((i64)g_c5_n[C5R_REC]); say(", refused geometry / tessellation "); say_dec((i64)(g_c5_n[C5R_NOREC])); say(", difference "); say_dec((i64)en - (i64)g_c5_n[C5R_REC] - (i64)g_c5_n[C5R_NOREC]); say(" (includes draws before the window opened and in flight at the end)\n"); }
    say("    BALANCE execution: list entries "); say_dec((i64)g_ngf_draws_total); say(", recorded "); say_dec((i64)g_c5_n[C5R_REC]); say(", executed "); say_dec((i64)g_c5_n[C5R_EXEC]); say(", submitted without a record "); say_dec((i64)g_c5_n[C5R_NOREC]); say("\n");
    say("  NGF LIMITS LEDGER END\n");
}
