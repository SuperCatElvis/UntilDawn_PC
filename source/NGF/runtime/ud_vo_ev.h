/* ud_vo_ev.h - w46_p2p3 M5 item 4 (audit D2 / N2; --ngf-vo-ev, dev, default OFF): the video-out flip-event registry owned by the
   video-out module (ud_videoout.c) instead of the event table in e5_gpu.c's fake-GPU section, which it shared with E6's end-of-pipe
   interrupt path. Same capacity (16), same ident / filter, same event data; delivery goes through the native kernel event queue
   (e4_threads.c) via the caller's fire function. Header-only so the host test (tests\vo_ev_host_test.c) runs the same code. */
#ifndef UD_VO_EV_H
#define UD_VO_EV_H
typedef struct { u64 eq; u64 ident; short filter; } UdVoEv;
typedef struct { UdVoEv r[16]; int n; } UdVoEvs;
static int ud_vo_ev_add(UdVoEvs *s, u64 eq, u64 ident, short filter) {
    if (s->n >= 16) return 0;
    s->r[s->n].eq = eq; s->r[s->n].ident = ident; s->r[s->n].filter = filter; s->n++; return 1;
}
static i64 ud_vo_ev_data(i64 arg, u64 flip_count) { return (arg << 16) | (i64)((flip_count & 0xF) << 12); }
static void ud_vo_ev_fire_all(const UdVoEvs *s, i64 data, void (*fire)(u64, u64, short, i64)) {
    for (int i = 0; i < s->n; i++) fire(s->r[i].eq, s->r[i].ident, s->r[i].filter, data);
}
#endif
