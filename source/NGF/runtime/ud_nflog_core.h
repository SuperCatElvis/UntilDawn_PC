/* ud_nflog_core.h - w46 M8 item 2 (--ngf-flog, development, default OFF): the platform-free part of NGF's native frame log.
   Fixed per-flip record, CSV formatting, 10 us histograms (exact percentiles to 10 us, any run length), hitch counts.
   No E6 state, no PS4 state, no allocation here (the caller hands in the histogram memory). Host-tested by tests\nflog_host_test.c.
   Columns (us unless named; -1 = not available):
     flip      the game's flip number
     t_ms      ms since the first logged flip
     dt        flip-to-flip interval on the flip path (the frame time the display gets)
     fcpu      CPU time of the thread that runs the flip path, since the previous flip (QueryThreadCycleTime at the TSC rate)
     ngfcpu    NGF resource / recording work on game threads in this interval (ngf_res g_nr_t_cpu)
     back      NGF backend thread in this interval: execute + GPU waits (ngf_res g_nr_t_back)
     gpu       GPU execution time (udr timestamps) of the NGF frames whose marker completed in this interval (sum)
     gpun      number of NGF frames (markers) that completed in this interval
     pres      CPU time inside udr's present path in this interval
     s4lat     mean submit -> label-write latency of the S4 writes completed in this interval (-1: none)
     logw      time the previous log write took on this thread (the log's own cost, shown, not hidden)
   w46_m9 (coordinator 6 Dec: NGF-only CPU / GPU / present measurement), appended columns:
     rec       NGF hook work on game threads (ngf.c probe: state decode + C5 recording; g_ngf_ticks)
     sub       NGF submit handling on the game's submit thread (ngf_on_submit: C5 submit records + S2 / S4 submit)
     c5f       C5 flip execution on the game's flip-call thread (ngf_c5_flip: frame emission to the backend)
     pask      presents asked (udr P3 present path, --ngf-present-win) in this interval
     pshow     presents shown in this interval
     aqw       swapchain image acquire wait in this interval (udr pr_acq_ns)
     s4hold    S4 completion thread: labels held for write-back, holds that ENDED in this interval
     s4open    ms the current label hold has been open at this flip (0 = none; the live view of a stall)
     s4ww      S4 waitOnAddress host waits in this interval
     fwait     game flip call waiting on NGF frames in flight (S4 sc_flip_wait) in this interval */
#ifndef UD_NFLOG_CORE_H
#define UD_NFLOG_CORE_H
enum { NFL_COLS = 21, NFL_HRES_US = 10, NFL_HB = 100000 /* 10 us buckets up to 1 s; above = the last bucket, max kept exactly */ };
enum { NFM_DT, NFM_FCPU, NFM_NGFCPU, NFM_BACK, NFM_GPU /* per NGF frame */, NFM_PRES, NFM_S4LAT, NFM_NGFGT /* rec + sub + c5f */, NFM_AQW, NFM_S4HOLD, NFM_FWAIT, NFL_NM };
#define NFL_NA 0xFFFFFFFFu
typedef struct { u32 v[NFL_COLS]; } NflRec;
typedef struct {
    u32 *h[NFL_NM];                 /* NFL_HB counters each (caller memory) */
    u64 n[NFL_NM], max[NFL_NM];
    u64 hitch33, hitch50, hitch100; /* dt > 33.3 / 50 / 100 ms */
    u64 recs, gpu_missing, gpu_lost; /* records; NGF frames whose GPU time was not available (no timestamps / not found); markers skipped (> 256 behind) */
} NflStats;
static const char *const k_nfl_cols = "flip,t_ms,dt,fcpu,ngfcpu,back,gpu,gpun,pres,s4lat,logw,rec,sub,c5f,pask,pshow,aqw,s4hold,s4open,s4ww,fwait\n";

static void nfl_init(NflStats *s, u32 *mem /* NFL_NM * NFL_HB u32, zeroed */) {
    for (int m = 0; m < NFL_NM; m++) { s->h[m] = mem + (u64)m * NFL_HB; s->n[m] = s->max[m] = 0; }
    s->hitch33 = s->hitch50 = s->hitch100 = s->recs = s->gpu_missing = s->gpu_lost = 0;
}
static void nfl_add(NflStats *s, int m, u64 us) {
    u64 b = us / NFL_HRES_US; if (b >= NFL_HB) b = NFL_HB - 1;
    s->h[m][b]++; s->n[m]++; if (us > s->max[m]) s->max[m] = us;
}
/* the record's histogram part (gpu is added per NGF frame by the caller: nfl_add(s, NFM_GPU, ...)) */
static void nfl_account(NflStats *s, const NflRec *r) {
    s->recs++;
    u32 dt = r->v[2]; nfl_add(s, NFM_DT, dt);
    if (dt > 33333) s->hitch33++;
    if (dt > 50000) s->hitch50++;
    if (dt > 100000) s->hitch100++;
    if (r->v[3] != NFL_NA) nfl_add(s, NFM_FCPU, r->v[3]);
    if (r->v[4] != NFL_NA) nfl_add(s, NFM_NGFCPU, r->v[4]);
    if (r->v[5] != NFL_NA) nfl_add(s, NFM_BACK, r->v[5]);
    if (r->v[8] != NFL_NA) nfl_add(s, NFM_PRES, r->v[8]);
    if (r->v[9] != NFL_NA) nfl_add(s, NFM_S4LAT, r->v[9]);
    nfl_add(s, NFM_NGFGT, (u64)r->v[11] + r->v[12] + r->v[13]);   /* w46_m9 */
    if (r->v[16] != NFL_NA) nfl_add(s, NFM_AQW, r->v[16]);
    if (r->v[17] != NFL_NA) nfl_add(s, NFM_S4HOLD, r->v[17]);
    if (r->v[20] != NFL_NA) nfl_add(s, NFM_FWAIT, r->v[20]);
}
/* percentile p (0..1000 per mille) in us: the lower edge of the bucket that holds the p-th value (10 us resolution); 0 if empty */
static u64 nfl_pct(const NflStats *s, int m, u32 pm) {
    if (!s->n[m]) return 0;
    u64 want = (s->n[m] * pm + 999) / 1000; if (!want) want = 1;
    u64 acc = 0;
    for (u64 b = 0; b < NFL_HB; b++) { acc += s->h[m][b]; if (acc >= want) return b == NFL_HB - 1 ? s->max[m] : b * NFL_HRES_US; }
    return s->max[m];
}
/* one CSV line into t (at most ~140 chars); returns its length */
static int nfl_fmt(const NflRec *r, char *t, int cap) {
    int n = 0;
    for (int k = 0; k < NFL_COLS; k++) {
        char b[24]; int bn = 0; u32 v = r->v[k];
        if (k && n < cap - 1) t[n++] = ',';
        if (v == NFL_NA) { b[bn++] = '-'; b[bn++] = '1'; }
        else { char d[12]; int dn = 0; do { d[dn++] = (char)('0' + v % 10); v /= 10; } while (v); while (dn) b[bn++] = d[--dn]; }
        for (int i = 0; i < bn && n < cap - 1; i++) t[n++] = b[i];
    }
    if (n < cap - 1) t[n++] = '\n';
    t[n] = 0; return n;
}
#endif
