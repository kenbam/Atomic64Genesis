#ifndef CPU68_H
#define CPU68_H
#include <stdint.h>
extern uint32_t traps68, traps80, ticks68, ticks80;
void cpu68_save_start(void);    /* after save_find() */
int cpu68_waits(uint32_t *to);
#endif
