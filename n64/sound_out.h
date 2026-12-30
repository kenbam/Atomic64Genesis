/* Hands the frame's sound to sound/ring.h and shares the RSP with the picture. The RSP is polled: interrupts stay off here. */
#ifndef SOUND_OUT_H
#define SOUND_OUT_H
#include <stdint.h>
#include <stdbool.h>
void sound_begin(void);         /* after picture_start() */
void sound_new(void);           /* a frame has ended: its lists wait until the picture lets them in */
void sound_let_in(void);        /* they may go to the RSP now */
void sound_end(void);           /* before the next frame. If the ring has no room, they wait for it */
void sound_rest(void);          /* plays all that is left, then the RSP and the output are still */
bool sound_runs(void);          /* starts a waiting job. false: the RSP is free for the picture */
void sound_look(void);          /* the tests: counts `shapes` and `csm` */
bool sound_short(void);         /* less than two frames ahead: leave out a picture */
typedef struct {
    uint32_t cpu, rsp;          /* ticks since the last sound_new(), without looking in vain. `rsp` ends when somebody looks, so it is too long rather than too short */
    uint32_t full;              /* times that the ring had no room */
    uint32_t left_out;          /* frames whose sound had no room, ever. Must stay 0 */
    uint32_t shapes, csm;       /* writes that the sound program ignores, ever */
} sound_times_t;
extern sound_times_t sound_times;
#endif
