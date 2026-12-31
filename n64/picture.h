/* Contra's picture on the console, to measure what lists and uploads cost. */
#ifndef PICTURE_H
#define PICTURE_H
#include <stdint.h>
#include <rdk.h>
#ifndef FIELD
#define FIELD 783500        /* ticks of a field, 59.83 a second. FIELD=N in the build: only to test the sound against an output that is too fast or too slow */
#endif
#include <stdbool.h>
/* Waits while `busy`, but not for ever: after a quarter of a second it stops with a message on the screen */
#define WAIT(busy, what, a, b) do { uint32_t since_ = TICKS_READ(); while (busy) \
    assertf(TICKS_READ() - since_ < 46875 * 250, "Atomic64 Genesis waited too long for " what ", state %08lx %08lx", (uint32_t)(a), (uint32_t)(b)); } while (0)
typedef struct {
    uint32_t cells, tiles, dwords, sprites;     /* cells drawn into the two planes, tiles written back, size of the list */
    uint32_t t_planes, t_list;                  /* ticks */
    uint32_t rdp;                               /* RDP clocks (62.5 MHz) of the picture before */
    uint32_t rsp;                               /* RCP clocks (62.5 MHz) the RSP drew cells */
    uint32_t wait_rsp;                          /* ticks the CPU waited for the cells */
    uint32_t wait;                              /* ticks the CPU waited for the RDP */
    bool whole;                                 /* the tests: wait for the cells however many there are */
} picture_t;
extern picture_t pic;
void picture_start(void);       /* takes over the screen; interrupts have to be off */
void picture_interrupt(void);   /* from now on finished pictures go on the screen by themselves. After cpu68_start() */
void picture_new(void);         /* everything in the video memory is new */
bool picture(void);             /* builds and starts the picture of the frame that just ended. false: so many cells are new that they are
                                   drawn during the next frames, and the last picture stays */
void md_poll(void);                /* every few ms: the RSP's next job, and the sound's output */
void picture_show(void);        /* waits for the RDP and shows the last one from the next blank on */
uint16_t *picture_page(void);     /* the picture on the screen after picture_start(), for a page of text, uncached */
const uint16_t *picture_last(void);     /* 320 by 240 */
/* For the panel, while the RDP is still: the pages after the one on the screen, 1 or 2, to draw into with the CPU, and to show one, 320 wide */
bool picture_narrow(void);      /* only the first 256 of each line are shown, as wide as 320 */
uint16_t *picture_spare(int n);
uint16_t *picture_fourth(void);     /* one more, never on the screen. The next picture overwrites it */
void picture_turn(int n);
void picture_settle(void);      /* waits until the last picture is on the screen */
/* The rhythm of the screen, for the main loop */
int32_t picture_phase(void);    /* ticks since the gap between two fields began. Below 0: until it begins */
extern uint32_t picture_unseen; /* pictures that a newer one replaced before the gap came */
#endif
