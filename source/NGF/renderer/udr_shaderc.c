/* udr_shaderc.c - native shader compiler core (see udr_shaderc.h). Ours. */
#include "udr_shaderc.h"
/* freestanding (no C library): the caller gives the allocator */
static void m_set(void *d, int v, udr_u64 n) { unsigned char *p = (unsigned char *)d; while (n--) *p++ = (unsigned char)v; }
static void m_cpy(void *d, const void *s, udr_u64 n) { unsigned char *a = (unsigned char *)d; const unsigned char *b = (const unsigned char *)s; while (n--) *a++ = *b++; }
static void err_set(UdrShadercOut *o, int step, const char *a, int with_num, udr_u32 num) {
    udr_u32 k = 0; o->stage_failed = step;
    while (*a && k < sizeof o->err - 12) o->err[k++] = *a++;
    if (with_num) { o->err[k++] = ' '; for (int sh = 28; sh >= 0; sh -= 4) { if ((num >> sh) == 0 && sh) continue; o->err[k++] = "0123456789abcdef"[(num >> sh) & 15]; } }
    o->err[k] = 0;
}
static udr_u32 nu_of(udr_u32 use) {
    return use == UDR_USE_IMAGE ? G2S_NU_IMAGE : use == UDR_USE_SAMPLER ? G2S_NU_SAMPLER : use == UDR_USE_CBUF ? G2S_NU_CBUF
         : use == UDR_USE_TABLE ? G2S_NU_TABLE : G2S_NU_BUFFER;
}
/* NGF C3 (verification of "reads nothing but the code"): what the translator asked of its memory callback. refused = requests
   outside [code_addr, code_addr + code_bytes) (the code address is a placeholder, not a game address); read_bytes = served. */
unsigned long long udr_shaderc_rd_refused, udr_shaderc_rd_served, udr_shaderc_rd_bytes, udr_shaderc_tag, udr_shaderc_refusal_other;
unsigned long long udr_shaderc_refused_cls[5];   /* N43: refusals per class, ALL of them (the range table keeps only the first 64 distinct) */
/* N43: the placeholder code address is PER PROGRAM (derived from a hash of its code bytes), so gcn2spv's address-keyed decode cache
   never takes one program's cached length for another's (N42: that was every class-0 refusal at offset 0). Still not a game address. */
typedef struct { const UdrShadercIn *in; u64 base; } TrCtx;
static u64 tr_place(const UdrShadercIn *in) {
    u64 h = 1469598103934665603ull; const unsigned char *c = (const unsigned char *)in->code;
    for (udr_u32 i = 0; i < in->code_bytes; i++) { h ^= c[i]; h *= 1099511628211ull; }
    h ^= in->code_bytes; h *= 1099511628211ull;
    return 0x7f00000000ull + ((h & 0xffffffffull) << 8);   /* N43: 32 hash bits (16 bits collided once in ch1); slots may overlap - only the base must differ */
}
UdrShadercRefusal udr_shaderc_refusal[UDR_SHADERC_REFUSALS]; unsigned udr_shaderc_nrefusal;
/* every DISTINCT refused range is kept once (by its place relative to the code end, its length, the asking stage and its class) with a count and the
   first program (udr_shaderc_tag, set by the caller) that asked. Classes: 0 straddles the end of the code (a look-ahead past the last instruction),
   1 between the code end and the footer (the block of metadata / constant tables), 2 the footer, 3 beyond the footer, 4 below the placeholder code
   address (an address, not an offset: not program-relative at all). */
static void refusal_note(const UdrShadercIn *in, u64 base, u64 a, u32 n) {
    long long off = (long long)(a - base); unsigned len = 4u * n, cls;
    unsigned fp = in->sig ? in->sig->footer_pos : 0;
    if (a < base) { cls = 4; off = (long long)a; }
    else if (off < (long long)in->code_bytes) cls = 0;
    else if (fp && off < (long long)fp) cls = 1;
    else if (fp && off < (long long)fp + 32) cls = 2;
    else cls = 3;
    udr_shaderc_refused_cls[cls]++;
    long long rel = cls == 4 ? off : off - (long long)in->code_bytes;
    for (unsigned i = 0; i < udr_shaderc_nrefusal; i++) { UdrShadercRefusal *r = &udr_shaderc_refusal[i];
        if (r->rel_end == rel && r->len == len && r->stage == (unsigned)in->stage && r->cls == cls) { r->n++; return; } }
    if (udr_shaderc_nrefusal >= UDR_SHADERC_REFUSALS) { udr_shaderc_refusal_other++; return; }
    UdrShadercRefusal *r = &udr_shaderc_refusal[udr_shaderc_nrefusal++];
    r->tag = udr_shaderc_tag; r->off = off; r->rel_end = rel; r->len = len; r->stage = (unsigned)in->stage; r->code_bytes = in->code_bytes; r->footer_pos = fp; r->cls = cls; r->n = 1;
}
static int tr_read(void *ctx, u64 a, u32 *out, u32 n) {   /* the translator may read the program's code and nothing else */
    const TrCtx *X = (const TrCtx *)ctx; const UdrShadercIn *in = X->in;
    const u64 base = X->base;
    if (a < base || a + 4ull * n > base + in->code_bytes) { udr_shaderc_rd_refused++; refusal_note(in, base, a, n); return 0; }
    m_cpy(out, (const unsigned char *)in->code + (a - base), 4ull * n); udr_shaderc_rd_served++; udr_shaderc_rd_bytes += 4ull * n; return 1;
}
/* why a program's resources could not be traced: the first unresolved uses (byte offset in the code, use, reason) */
void udr_shaderc_untraced_msg(const UdrResMap *m, char *err, udr_u32 n) {
    const char *h = m->decode_error ? "undecodable instruction" : "resource use with untraced descriptor origin:";
    udr_u32 k = 0, shown = 0;
    while (*h && k + 1 < n) err[k++] = *h++;
    if (!m->decode_error) for (udr_u32 i = 0; i < m->nuse && shown < 3; i++) {
        const UdrResUse *u = &m->use[i]; if (!u->why || !u->access) continue;
        const char *w = udr_res_why_name(u->why), *un = udr_res_use_name(u->use);
        if (k + 48 >= n) break;
        err[k++] = ' '; err[k++] = '@';
        for (int sh = 28; sh >= 0; sh -= 4) { if ((u->pc >> sh) == 0 && sh) continue; err[k++] = "0123456789abcdef"[(u->pc >> sh) & 15]; }
        err[k++] = ' '; while (*un && k + 24 < n) err[k++] = *un++; err[k++] = ' ';
        while (*w && k + 2 < n) err[k++] = *w++;
        err[k++] = ';'; shown++;
    }
    err[k] = 0;
}
int udr_shaderc_compile(const UdrShadercIn *in, UdrShadercOut *o) {
    m_set(o, 0, sizeof *o);
    udr_res_record_tables = 1;
    udr_res_set_fetch(in->fetch_code, in->fetch_bytes);
    int traced = udr_shader_resources_cfg(in->code, in->code_bytes, in->sig, &o->map, in->alloc, in->free);
    udr_res_set_fetch(0, 0);
    if (!traced) { udr_shaderc_untraced_msg(&o->map, o->err, sizeof o->err); o->stage_failed = 1; return 0; }
    if (in->gsn_mode) {   /* w60_214: the ES -> GS / GS -> copy-VS hand-offs become interface variables (gcn2spv gsn_ring_op): no binding */
        udr_u32 k = 0;
        for (udr_u32 i = 0; i < o->map.nuse; i++) { const UdrResUse *u = &o->map.use[i];
            if (u->use == UDR_USE_BUFFER && u->pc + 8 <= in->code_bytes) {
                udr_u32 w0 = ((const udr_u32 *)in->code)[u->pc / 4], w1 = ((const udr_u32 *)in->code)[u->pc / 4 + 1], op = (w0 >> 18) & 0x7F;
                int ring = (w0 >> 26) == 0x38 && ((op >= 24 && op <= 31) || (in->gsn_mode == 2 && op >= 12 && op <= 15 && ((w0 >> 12) & 1) && !((w0 >> 13) & 1) && ((w0 >> 14) & 1) && ((w1 >> 22) & 1)));
                if (ring) continue; }
            if (k != i) o->map.use[k] = *u; k++; }
        o->map.nuse = k;
    }
    if (in->tess_mode == 6) {   /* v0.6.0 P0 (audit D7): the HS's buffer stores are its tessellation-factor stores, translated to
           gl_TessLevel* (gcn2spv nt_tf_store); they need no binding - the factor buffer is not bound or read at all */
        udr_u32 k = 0;
        for (udr_u32 i = 0; i < o->map.nuse; i++) { const UdrResUse *u = &o->map.use[i];
            if (u->use == UDR_USE_BUFFER && u->pc + 8 <= in->code_bytes) {   /* w60_191c: exactly the stores nt_tf_store translates: MUBUF BUFFER_STORE_DWORD / X2 / X3 / X4 (ops 28-31) */
                udr_u32 w0 = ((const udr_u32 *)in->code)[u->pc / 4], op = (w0 >> 18) & 0x7F;
                if ((w0 >> 26) == 0x38 && op >= 28 && op <= 31) continue; }
            if (k != i) o->map.use[k] = *u; k++; }
        o->map.nuse = k;
    }
    if (!udr_bind_plan(&o->map, &o->plan)) { err_set(o, 2, "binding plan incomplete", 0, 0); return 0; }
    for (udr_u32 j = 0; j < o->plan.nbind; j++) o->binding_use[j] = 0;
    for (udr_u32 i = 0; i < o->map.nuse; i++) if (o->plan.use_binding[i] != UDR_PLAN_NONE) o->binding_use[o->plan.use_binding[i]] = o->map.use[i].use;
    G2SNative *N = &o->nat;
    for (udr_u32 i = 0; i < o->map.nuse; i++) {
        if (o->plan.use_binding[i] == UDR_PLAN_NONE) continue;
        if (N->nuse >= G2S_NAT_USES) { err_set(o, 2, "too many resource uses", 0, 0); return 0; }
        N->use[N->nuse].pc = o->map.use[i].pc; N->use[N->nuse].use = (u16)nu_of(o->map.use[i].use);
        N->use[N->nuse].binding = (u16)(in->binding_base + o->plan.b[o->plan.use_binding[i]].binding); N->nuse++;
    }
    for (udr_u32 j = 0; j < o->plan.nbind; j++) {
        udr_u32 use = o->binding_use[j];
        if (use != UDR_USE_IMAGE && use != UDR_USE_SAMPLER && use != UDR_USE_BUFFER) continue;
        udr_u32 w[8] = {0};
        if (!in->shape || !in->shape(in->ctx, &o->plan.b[j], use, w)) { err_set(o, 3, "no shape for binding", 1, in->binding_base + o->plan.b[j].binding); return 0; }
        if (use == UDR_USE_IMAGE) { w[0] = 0; w[1] &= ~0x3Fu; } else if (use == UDR_USE_BUFFER) { w[0] = 0; w[1] &= ~0xFFFu; }   /* shapes only */
        N->shape[N->nshape].binding = in->binding_base + o->plan.b[j].binding; m_cpy(N->shape[N->nshape].w, w, sizeof w); N->nshape++;
    }
    if ((in->tess_mode && in->tess_mode < 7) || in->gs_mode || in->gsn_mode) {   /* (w60_214: the ES / GS user-data buffer) */   /* scratch / counts and index buffers are bindings outside the plan: register them for memory helpers (w60_190: native LS / HS (5, 6): their user-data buffer; the DS (7) uses none) */
        udr_u32 ex[2] = {in->gs_mode == 1 ? 0xFFFF : in->tess_binding, (in->tess_mode == 1 || in->tess_mode == 4 || in->gs_mode == 1) ? in->index_binding : 0xFFFF};
        for (int k = 0; k < 2; k++) if (ex[k] != 0xFFFF) {
            if (N->nuse >= G2S_NAT_USES) { err_set(o, 2, "too many resource uses", 0, 0); return 0; }
            N->use[N->nuse].pc = 0xFFFFFFFFu; N->use[N->nuse].use = G2S_NU_BUFFER; N->use[N->nuse].binding = (u16)ex[k]; N->nuse++;
        }
    }
    G2SIn g; m_set(&g, 0, sizeof g);
    g.stage = in->stage == UDRC_PS ? G2S_PS : in->stage == UDRC_CS ? G2S_CS : G2S_VS;
    TrCtx trx; trx.in = in; trx.base = tr_place(in);
    g.code_addr = trx.base; g.read = tr_read; g.ctx = (void *)&trx;
    g.n_user = in->ty ? in->ty_nuser : (in->rsrc2 >> 1) & 0x1F; g.rsrc1 = in->rsrc1; g.rsrc2 = in->rsrc2;
    if (in->ty) { g.ty = 1; g.ty_nvgpr = in->ty_nvgpr; g.ty_vcc = in->ty_vcc; g.ty_interp = in->ty_interp; for (int k = 0; k < 32; k++) { g.ty_in_loc[k] = in->ty_in_loc[k]; g.ty_in_fl[k] = in->ty_in_fl[k]; } g.ty_cs_lds_dw = in->ty_cs_lds_dw; g.ty_cs_tidig = in->ty_cs_tidig; g.ty_cs_tgid = in->ty_cs_tgid; g.ty_cs_tgsize = in->ty_cs_tgsize; }   /* R1-b; C5 typed compute */
    g.ps_input_ena = in->ps_input_ena; g.ps_input_addr = in->ps_input_addr; g.ps_in_control = in->ps_in_control; g.ps_early_z = in->ps_early_z; g.ps_quad_mask = in->ps_quad_mask; g.ps_cb_slots = in->ps_cb_slots; g.ps_nokill = in->ps_nokill; g.vs_bigpos = in->vs_bigpos;
    for (int k = 0; k < 32; k++) g.ps_input_cntl[k] = in->ps_input_cntl[k];
    for (int k = 0; k < 8; k++) g.ps_mrt_int[k] = in->ps_mrt_int[k];   /* w60_204 */
    for (int k = 0; k < 3; k++) g.cs_threads[k] = in->cs_threads[k];
    g.fix_z = in->fix_z; g.native = N; g.fetch_code = (const u32 *)in->fetch_code; g.fetch_bytes = in->fetch_bytes;
    g.tess_mode = in->tess_mode; g.tess_stride = in->tess_stride; g.tess_ppt = in->tess_ppt; g.tess_cp = in->tess_cp; g.tess_base = 0;
    g.nat_tess_binding = in->tess_binding; g.nat_index_binding = in->index_binding; g.tess_ocp = in->tess_ocp; g.tess_nloc = in->tess_nloc; g.tess_maxl = in->tess_maxl; g.tess_minl = in->tess_minl; g.tess_part = in->tess_part; g.tess_topo = in->tess_topo; g.tess_flags = in->tess_flags; g.tess_pcbase = in->tess_pcbase; g.tess_pcbytes = in->tess_pcbytes; g.tess_tf_bytes = in->tess_tf_bytes; g.nat_no_contract = in->no_contract; g.nat_quad_branch = in->quad_branch; g.nat_live_exec = in->live_exec; g.dbg_pc = in->dbg_pc; g.dbg_regs = in->dbg_regs;
    g.gs_mode = in->gs_mode; g.gs_vpp = in->gs_vpp; g.gs_esgs_itemsize = in->gs_esgs_itemsize; g.gs_maxv = in->gs_maxv;
    g.gs_ring_is = in->gs_ring_is; g.gs_ring_es = in->gs_ring_es; g.gs_ring_stride = in->gs_ring_stride; g.gs_wave_bytes = in->gs_wave_bytes;
    g.gsn_mode = in->gsn_mode; g.gsn_nloc = in->gsn_nloc; g.gsn_vpp = in->gsn_vpp; g.gsn_maxv = in->gsn_maxv; g.gsn_ncomp = in->gsn_ncomp; g.gsn_oprim = in->gsn_oprim;
    g.gsn_ninst = in->gsn_ninst; g.gsn_nparam = in->gsn_nparam; g.gsn_flags = in->gsn_flags; for (int k = 0; k < 4 + 4 * 32; k++) g.gsn_map[k] = in->gsn_map[k];   /* w60_214 */
    if (in->gsn_mode) g.nat_tess_binding = in->tess_binding;
    if (!g2s_translate(&g, &o->spv)) { err_set(o, 4, o->spv.err, 0, 0); return 0; }
    return 1;
}
void udr_shaderc_free(UdrShadercOut *o) { g2s_free(&o->spv); }
