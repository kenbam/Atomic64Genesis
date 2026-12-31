/* The boot loader of the SC64 starts the menu after a RESET. This does what RESET does: it puts the boot loader in the place of the ROM and starts it with the RAM
   left on. */
#include <rdk.h>
#include "to_menu.h"

enum { REGS = 0x1FFF0000, STATUS = REGS, DATA = REGS + 4, NAME = REGS + 0xC, KEY = REGS + 0x10, SC64 = 0x53437632, BUSY = 1u << 31, FAILED = 1 << 30 };
enum { BOOT_LOADER = 0, BOOT_MODE = 5, START_MENU = 0 };
enum { ROM = 0x10000000, CIC_6102 = 0x3F, TICKS_A_MS = 46875 };
#define R(a) (*(volatile uint32_t *)(0xA0000000 | (a)))
#define PI ((volatile uint32_t *)0xA4600000)
#define SP ((volatile uint32_t *)0xA4040000)
#define VI ((volatile uint32_t *)0xA4400000)
#define AI ((volatile uint32_t *)0xA4500000)
#define DMEM ((volatile uint32_t *)0xA4000000)
#define IMEM ((volatile uint32_t *)0xA4001000)

/* Until (*reg & mask) == 0, but not for ever */
static bool clear(volatile uint32_t *reg, uint32_t mask, uint32_t ms) {
    for (uint32_t t = TICKS_READ(); *reg & mask; ) if (TICKS_READ() - t > ms * TICKS_A_MS) return false;
    return true;
}
static uint32_t get(uint32_t a) { clear(&PI[4], 3, 100); return R(a); }
static void set(uint32_t a, uint32_t v) { clear(&PI[4], 3, 100); R(a) = v; clear(&PI[4], 3, 100); }
static bool idle(void) {
    for (uint32_t t = TICKS_READ(); get(STATUS) & BUSY; ) if (TICKS_READ() - t > 1000 * TICKS_A_MS) return false;
    return true;
}
static bool command(char id, uint32_t a, uint32_t b) {
    if (!idle()) return false;
    set(DATA, a); set(DATA + 4, b); set(STATUS, id);
    return idle() && !(get(STATUS) & FAILED);
}
static void unlock(void) { set(KEY, 0); set(KEY, 0x5F554E4C); set(KEY, 0x4F434B5F); }
static void lock(void) { idle(); set(KEY, 0xFFFFFFFF); }

bool to_menu_can(void) {
    unlock();
    const bool can = get(NAME) == SC64;
    lock();
    return can;
}
/* The SC64 writes a battery save to the card about a second after the last change */
static bool saves_done(void) {
    wait_ms(50);
    for (int i = 0; i < 400; i++) {
        if (!command('w', 0, 0)) return false;
        if (!get(DATA)) return true;
        wait_ms(10);
    }
    return false;
}

static __attribute__((noreturn)) void start(void) {
    *(volatile uint32_t *)0xA430000C = 0x555;           /* no interrupts */
    SP[4] = 0x00AAAAAE;                                 /* the RSP stands, all its signals are off */
    clear(&SP[6], 1, 100);
    SP[7] = 0;
    /* A branch it was stopped in would still be taken by the next program */
    for (int i = 0; i < 1024; i++) IMEM[i] = 0x0000000D;
    *(volatile uint32_t *)0xA4080000 = 0;
    SP[4] = 5;
    wait_ms(1);
    SP[4] = 0x00AAAAAE;
    *(volatile uint32_t *)0xA4080000 = 0;
    PI[4] = 3;
    for (uint32_t t = TICKS_READ(); VI[4] > 1 && TICKS_READ() - t < 100 * TICKS_A_MS; ) {}
    VI[3] = 0x3FF; VI[9] = 0; VI[4] = 0;
    AI[0] = 0; AI[1] = 0;
    clear((volatile uint32_t *)0xA410000C, 0x20, 100);  /* the RDP is done */

    PI[5] = 0xFF; PI[6] = 0xFF; PI[7] = 0x0F; PI[8] = 3;
    const uint32_t speed = get(ROM);
    PI[5] = speed & 0xFF; PI[6] = speed >> 8 & 0xFF; PI[7] = speed >> 16 & 15; PI[8] = speed >> 20 & 3;
    for (int i = 16; i < 1024; i++) DMEM[i] = get(ROM + 4 * i);

    const int tv = get_tv_type();
    register uint32_t s3 asm("s3") = 0, s4 asm("s4") = tv, s5 asm("s5") = 1, s6 asm("s6") = CIC_6102, s7 asm("s7") = tv == TV_PAL ? 6 : tv == TV_NTSC ? 1 : 4;
    register uint32_t ra asm("t4") = tv == TV_NTSC ? 0xA4001550 : 0xA4001554;
    asm volatile(".set push\n.set noreorder\n.set noat\n.set hardfloat\n"
        "li $t0, 0x34000000\nmtc0 $t0, $12\nnop\nnop\nnop\nctc1 $zero, $f31\n"
        "li $sp, 0xA4001FF0\nmove $ra, $t4\nli $t3, 0xA4000040\n"
        "move $at, $zero\nmove $v0, $zero\nmove $v1, $zero\nmove $a0, $zero\nmove $a1, $zero\nmove $a2, $zero\nmove $a3, $zero\n"
        "move $t0, $zero\nmove $t1, $zero\nmove $t2, $zero\nmove $t4, $zero\nmove $gp, $zero\nmove $fp, $zero\n"
        "jr $t3\nnop\n.set pop\n" :: "r"(s3), "r"(s4), "r"(s5), "r"(s6), "r"(s7), "r"(ra));
    __builtin_unreachable();
}
void to_menu(void) {
    unlock();
    if (saves_done() && command('C', BOOT_MODE, START_MENU)) {
        if (command('C', BOOT_LOADER, 1)) start();
        command('C', BOOT_LOADER, 0);                   /* its answer may have come too late, and the player needs the cartridge */
    }
    lock();
}
