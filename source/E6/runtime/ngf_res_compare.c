/* ngf_res_compare.c - v0.6.0 M-C C2: DEV-ONLY comparison of NGF's linear texel uploads with E6's. Ours. Not linked into production.
   Included after ngf_res.c in e3_loader.c. Off unless --ngf-res-compare (which also turns --ngf-res on).

   The ONLY file that touches both sides: E6 calls ngf_res_cmp_e6 once per texture upload (e6_vk.c, the main upload path, right
   before vkCmdCopyBufferToImage) with the linear texels it is about to copy; this file hashes them (the same 64-bit function
   NGF uses) and looks the level up in NGF's upload journal (g_nr_j, filled by ngf_res.c; ngf_res.c knows nothing about this
   file). The journal is keyed by the MEMORY ADDRESS OF THE LEVEL (T# base + level offset) and the mip number, because the T# base
   of a streamed surface moves as mips arrive while the levels keep their addresses; entries of destroyed images / dropped levels
   are removed, so a reused address is not compared with a dead surface.
   Classes: match; mismatch (split: VkFormat differs / element dimensions differ / same format and dimensions = the ones that
   matter); only-E6 (no journal entry: by the family of the NGF surface at that address; a POOL surface is GPU-written (render
   target memory sampled as a texture) and is "not comparable at upload"); only-NGF (journal entries E6 never asked for, counted
   at the report). Caveats: E6 uploads when a draw samples the texture, NGF when the engine event happens, so a level that changed
   in between can mismatch on timing alone; the pending-fill upload path of E6 (GPU work in flight) is not hooked. */
#ifndef UD_NO_NATIVE
typedef struct { u64 laddr, h6, hn; u32 mip, fam, e6vk, ngfvk, e6ew, e6eh, e6sl, nw, nh, nslices, e6tm, ngftm; } CmpEx;
static u64 g_cmp_match[NR_NFAM + 1], g_cmp_mis[NR_NFAM + 1], g_cmp_only_e6[NR_NFAM + 1], g_cmp_levels, g_cmp_gpu, g_cmp_mis_fmt, g_cmp_mis_dim, g_cmp_mis_same, g_cmp_mis_same_asset, g_cmp_mis_late;
static struct { u32 vk, tm; u64 n; } g_cmp_hist[16];   /* same format + dims ASSET mismatches by (E6 VkFormat, tile mode) */
static CmpEx g_cmp_ex[3][10]; static u32 g_cmp_nex[3]; static volatile u32 g_cmp_lk;   /* 0: same format + dims, 1: format differs, 2: dims differ */
static NrJ *cmp_get(u64 laddr, u32 mip) {   /* g_nr_lk held */
    u32 h = nr_jh(laddr, mip);
    for (u32 n = 0; n < 64; n++, h = (h + 1) & (NR_JN - 1)) { NrJ *e = &g_nr_j[h]; if (!e->hash) return 0; if (e->base == laddr && e->mip == mip) return e; }
    return 0;
}
static void ngf_res_cmp_e6(u64 addr, u32 vkfmt, u32 first, u32 nlev, const u8 *lin, const void *levels, u32 bpe) {
    if (!g_nr_j || !lin) return;
    const MipLevel *L = (const MipLevel *)levels; u64 off = 0;
    for (u32 i = first; i < nlev && i < 16; i++) {
        u64 size = (u64)L[i].ew * L[i].eh * L[i].slices * bpe / 8, laddr = addr + L[i].off;
        u64 h = ngf_res_hash64(lin + off, size); if (!h) h = 1;
        off += (size + 15) & ~15ull;
        nr_lock();
        NrJ *e = cmp_get(laddr, i); NrJ c; h_memset(&c, 0, sizeof c); if (e) { c = *e; e->matched = 1; }
        nr_unlock();
        int fam = -1; if (!e) fam = ngf_res_family_at(laddr);   /* no journal entry: which NGF surface (if any) holds this address */
        feas_lock(&g_cmp_lk);
        g_cmp_levels++;
        if (!e) { if (fam == NR_F_POOL) g_cmp_gpu++; else g_cmp_only_e6[fam < 0 ? NR_NFAM : (u32)fam]++; }
        else {
            u32 f = c.fam < NR_NFAM ? c.fam : NR_NFAM, nvk = udr_format_vk(c.fmt);
            int cls = nvk != vkfmt ? 1 : (c.ew != L[i].ew || c.eh != L[i].eh || c.slices != L[i].slices) ? 2 : 0;
            if (c.hash == h) g_cmp_match[f]++;
            else {
                g_cmp_mis[f]++;
                if (f == NR_F_DEFAULT) { g_cmp_mis_late++; feas_unlock(&g_cmp_lk); continue; }   /* written after creation (see below): not a de-tiling question */
                if (cls == 1) g_cmp_mis_fmt++; else if (cls == 2) g_cmp_mis_dim++; else { g_cmp_mis_same++; if (f == NR_F_ASSET) g_cmp_mis_same_asset++; }
                if (cls == 0 && f == NR_F_ASSET) { int q = -1; for (int k = 0; k < 16; k++) if (g_cmp_hist[k].n && g_cmp_hist[k].vk == vkfmt && g_cmp_hist[k].tm == L[i].tm) q = k; if (q < 0) for (int k = 0; k < 16 && q < 0; k++) if (!g_cmp_hist[k].n) { g_cmp_hist[k].vk = vkfmt; g_cmp_hist[k].tm = L[i].tm; q = k; } if (q >= 0) g_cmp_hist[q].n++; }
                if ((cls != 0 || f == NR_F_ASSET) && g_cmp_nex[cls] < 10) { CmpEx *x = &g_cmp_ex[cls][g_cmp_nex[cls]++]; x->laddr = laddr; x->mip = i; x->fam = f; x->h6 = h; x->hn = c.hash; x->e6vk = vkfmt; x->ngfvk = nvk; x->e6ew = L[i].ew; x->e6eh = L[i].eh; x->e6sl = L[i].slices; x->nw = c.ew; x->nh = c.eh; x->nslices = c.slices; x->e6tm = L[i].tm; x->ngftm = c.tm; }
            }
        }
        feas_unlock(&g_cmp_lk);
    }
}
static void ngf_res_cmp_report(void) {
    if (!g_ngf_res_cmp || !g_nr_j) return;
    u64 only_ngf[NR_NFAM + 1] = {0}, journal = 0;
    nr_lock();
    for (u32 k = 0; k < NR_JN; k++) { NrJ *e = &g_nr_j[k]; if (!e->hash || e->base == ~0ull) continue; journal++; if (!e->matched) only_ngf[e->fam < NR_NFAM ? e->fam : NR_NFAM]++; }
    nr_unlock();
    say("NGF vs E6 texel upload comparison (--ngf-res-compare; E6 levels hashed "); say_dec((i64)g_cmp_levels); say(", NGF journal entries alive "); say_dec((i64)journal); say("):\n");
    u64 tm = 0, tx = 0, to = 0, tn = 0;
    for (u32 f = 0; f <= NR_NFAM; f++) {
        say("      "); say(f < NR_NFAM ? g_nr_fam_name[f] : "no NGF surface at this address"); say(": match "); say_dec((i64)g_cmp_match[f]); say(", mismatch "); say_dec((i64)g_cmp_mis[f]); say(", only-E6 "); say_dec((i64)g_cmp_only_e6[f]); say(", only-NGF "); say_dec((i64)only_ngf[f]); say("\n");
        tm += g_cmp_match[f]; tx += g_cmp_mis[f]; to += g_cmp_only_e6[f]; tn += only_ngf[f];
    }
    say("      total: match "); say_dec((i64)tm); say(", mismatch "); say_dec((i64)tx); say(", only-E6 "); say_dec((i64)to); say(", only-NGF "); say_dec((i64)tn);
    say("; GPU-written, not comparable at upload (the address is an RT-pool surface) "); say_dec((i64)g_cmp_gpu); say("\n");
    say("      default-family mismatches classed as written after creation (our upload is the content at creation; E6 hashes a later, changing content; these surfaces are linear R8 render-target sized): "); say_dec((i64)g_cmp_mis_late); say("\n");
    say("      asset mismatches with the same format and dimensions, by (E6 VkFormat, tile mode):"); for (int k = 0; k < 16; k++) if (g_cmp_hist[k].n) { say(" ["); say_dec(g_cmp_hist[k].vk); say(" / tm "); say_dec(g_cmp_hist[k].tm); say(": "); say_dec((i64)g_cmp_hist[k].n); say("]"); } say("\n");
    say("      mismatches by cause: VkFormat differs "); say_dec((i64)g_cmp_mis_fmt); say(", element dimensions differ "); say_dec((i64)g_cmp_mis_dim); say(", SAME format and dimensions (default family excluded) "); say_dec((i64)g_cmp_mis_same); say(" (of those asset "); say_dec((i64)g_cmp_mis_same_asset); say(")\n");
    static const char *const cn[3] = {"same format + dims (the ones that matter)", "format differs", "dimensions differ"};
    for (int c = 0; c < 3; c++) for (u32 k = 0; k < g_cmp_nex[c]; k++) { const CmpEx *x = &g_cmp_ex[c][k];
        say("      ["); say(cn[c]); say("] "); say_dec(k + 1); say(": level address "); say_hex(x->laddr); say(" mip "); say_dec(x->mip); say(" ["); say(g_nr_fam_name[x->fam < NR_NFAM ? x->fam : 0]); say("] E6 vkformat "); say_dec(x->e6vk); say(" "); say_dec(x->e6ew); say("x"); say_dec(x->e6eh); say("x"); say_dec(x->e6sl);
        say(" tile mode "); say_dec(x->e6tm); say(" hash "); say_hex(x->h6); say("; NGF vkformat "); say_dec(x->ngfvk); say(" "); say_dec(x->nw); say("x"); say_dec(x->nh); say("x"); say_dec(x->nslices); say(" tile mode "); say_dec(x->ngftm); say(" hash "); say_hex(x->hn); say("\n"); }
    say("      VRAM: NGF live images (backend) "); say_dec((i64)(g_nr_snap_ok ? g_nr_stat.live_image_bytes >> 20 : 0)); say(" MB, estimate "); say_dec((i64)(g_nr_vram_est >> 20)); say(" MB (peak "); say_dec((i64)(g_nr_vram_peak >> 20));
    say(" MB); E6 images (all, render targets included) "); say_dec((i64)(V.img_bytes >> 20)); say(" MB (peak "); say_dec((i64)(V.img_bytes_peak >> 20)); say(" MB)\n");
}
#else
static void ngf_res_cmp_e6(unsigned long long addr, unsigned int vkfmt, unsigned int first, unsigned int nlev, const unsigned char *lin, const void *levels, unsigned int bpe) { (void)addr; (void)vkfmt; (void)first; (void)nlev; (void)lin; (void)levels; (void)bpe; }
static void ngf_res_cmp_report(void) {}
#endif
