/* ud_pace.h - w46_p2p3 milestone 5 item 3 (P2 S5, P2_DESIGN 2.7): the display-rate pacing arithmetic of ud_videoout.c's do_flip as two
   pure functions, so the game (vo_pace) and the host tests use the same code. No game state, no OS calls, no E6 / PM4.
   Schedule: one flip per interval ticks; a flip that comes early waits until *next; a late one moves the schedule (no catch-up burst). */
#ifndef UD_PACE_H
#define UD_PACE_H
/* the tick to wait for before this flip (0 = no wait: no cap, or the deadline has passed) */
static u64 ud_pace_target(u64 next, u64 interval, u64 now) { return interval && next > now ? next : 0; }
/* after the (possible) wait, at time now: the next flip's deadline */
static u64 ud_pace_advance(u64 next, u64 interval, u64 now) { return next + interval > now ? next + interval : now + interval; }
#endif
