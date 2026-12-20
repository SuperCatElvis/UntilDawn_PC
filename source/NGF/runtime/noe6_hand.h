/* noe6_hand.h - w36 noe6 experiment: hand-written E6 stand-ins (macros) for -DUD_NO_E6 */
__declspec(dllimport) int WINAPI GetThreadTimes(void *, u64 *, u64 *, u64 *, u64 *);   /* (was declared by e6_defer.c; ngf.c / ngf_shader.c use it) */
static void ngf_res_cmp_report(void) {}   /* ngf_res_compare.c (NGF vs E6 upload compare, dev) is not in this exe */
#include "e6_tile.c"   /* KEPT (real code): CPU texture detiling = game-data conversion, used by NGF (ngf_c5.c c5_dyntex) and ud_skipprompt.c */
