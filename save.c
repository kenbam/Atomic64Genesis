#include <string.h>
#include "save.h"
#include "state.h"

uint8_t save_ram[SAVE_SIZE] __attribute__((aligned(16)));
uint64_t save_changed;
uint32_t save_writes;
bool save_in_rom, save_open;
static enum { PARALLEL, SEGA, ACCLAIM } wiring;
/* Serial memory. The X24C01 takes an address of 7 bits right after a start, the others a byte 1010xxx0 first */
static struct { bool scl, sda, out, reading, more; uint8_t state, bits, shift; uint32_t at; } ee = {.out = true};
static struct { enum { UNKNOWN, X24C01, X24C02 } kind; bool wide; int count; uint8_t block, byte[2 + 64]; } chip;     /* wide: the address has two bytes */
enum { IDLE, ADDRESS, READ, WRITE };
static uint32_t from, to;       /* `to` is the last byte */
static int every, half;         /* 2: every other byte, the even ones (half 0) or the odd ones (half 1) */

static uint32_t long_at(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
/* Acclaim's code for its large cartridges begins with LEA $200000,A0 and LEA $200001,A1. NBA Jam Tournament Edition has nothing in its header, but the code in its first 4 KB, which is all that the menu looks at */
static bool acclaim_code(const uint8_t *rom) {
    for (uint32_t a = 0x200; a + 12 <= 0x1000; a += 2) if (long_at(rom + a) == 0x41F90020 && long_at(rom + a + 4) == 0x000043F9 && long_at(rom + a + 8) == 0x00200001) return true;
    return false;
}
static bool uses_switch(const uint8_t *rom, uint32_t size) {
    for (uint32_t a = 0x200; a + 4 <= size; a += 2) if (rom[a + 1] == 0xA1 && rom[a + 2] == 0x30 && (rom[a + 3] & 0xFE) == 0xF0 && !rom[a]) return true;
    return false;
}
bool save_find(const uint8_t *rom, uint32_t rom_size) {
    const uint8_t *h = rom;
    const bool large = rom_size > 0x200000;
    every = 0;
    wiring = PARALLEL;
    memset(&chip, 0, sizeof chip);
    save_in_rom = false; save_open = true;
    /* Sonic 3 on top of Sonic & Knuckles: the upper cartridge has the memory */
    if (large && (h[0x1B0] != 'R' || h[0x1B1] != 'A') && rom_size >= 0x200200) h += 0x200000;
    const bool named = h[0x1B0] == 'R' && h[0x1B1] == 'A';
    from = long_at(h + 0x1B4); to = long_at(h + 0x1B8);
    if (large && ((named && h[0x1B2] == 0xE8 && from >> 1 == 0x100000) || acclaim_code(rom))) {
        wiring = ACCLAIM;
        save_in_rom = true; save_open = false;
        return true;
    }
    if (!named) {
        /* Starflight, NHL 96 and others have a battery and don't say so. The memory is at the odd addresses, and Madden NFL 98 uses all 32 KB */
        if (rom_size > 0x200000) return false;
        from = 0x200000; to = 0x20FFFF; every = 2; half = 1;
        return true;
    }
    if (h[0x1B2] == 0xE8 && to == from && !large) { wiring = SEGA; return true; }       /* always at 0x200001. Sports Talk Baseball says so in decimal */
    if (from < 0x200000 || from >= 0x400000 || to <= from || !(h[0x1B2] & 0x40)) return false;
    int kind = h[0x1B2] >> 3 & 3;        /* 0 all bytes, 1 serial memory, 2 the even ones, 3 the odd ones */
    if (kind == 1) return false;
    if (from < rom_size) {
        if (from >> 16 != 0x20) return false;
        /* The game puts the memory in front of the ROM with a register. Triple Play never does: there the memory is always in front */
        save_in_rom = true;
        save_open = !uses_switch(rom, rom_size);
        if (to > 0x20FFFF) to = 0x20FFFF;
    }
    half = (from & 1) || kind == 3;
    every = half || kind == 2 ? 2 : 1;
    from &= ~1u;
    if (to - from >= (uint32_t)SAVE_SIZE * every) to = from + SAVE_SIZE * every - 1;
    to |= 1;
    return true;
}
bool save_switch(uint32_t v) {
    if (!save_in_rom || wiring != PARALLEL || save_open == (v & 1)) return false;
    save_open = v & 1;
    return true;
}
static uint8_t *place(uint32_t a) {
    if (!every || a < from || a > to || (every == 2 && (a & 1) != (uint32_t)half)) return 0;
    return &save_ram[(a - from) / every];
}
static void put(int i, uint8_t b) {
    if (save_ram[i] == b) return;
    save_ram[i] = b;
    save_changed |= 1ull << i / SAVE_BLOCK;
    save_writes++;
}
static void whole_byte(uint8_t b) {     /* from the game. Sets ee.out to false if the chip takes it */
    if (ee.state == ADDRESS) {
        if (!chip.kind) chip.kind = (b & 0xF0) == 0xA0 ? X24C02 : X24C01;
        ee.reading = b & 1;
        if (chip.kind == X24C01) ee.at = b >> 1;
        else {
            if ((b & 0xF0) != 0xA0) { ee.state = IDLE; return; }
            if (!ee.reading) { chip.count = 0; chip.block = b >> 1 & 7; }
        }
    } else if (chip.kind == X24C01) { put(ee.at, b); ee.at = (ee.at & ~3) | ((ee.at + 1) & 3); }
    else if (chip.count < (int)sizeof chip.byte) chip.byte[chip.count++] = b;
    ee.out = false;
}
/* A start or a stop after a write to the larger chips. A start comes after the address alone, and shows how long it is. With a stop the chip keeps the data */
static void end_of_write(bool stop) {
    if (chip.kind != X24C02 || ee.state != WRITE || !chip.count) return;
    if (!stop) chip.wide = chip.count == 2;
    const int n = chip.wide ? 2 : 1;
    if (chip.count < n) return;
    ee.at = chip.wide ? (chip.byte[0] & 31) << 8 | chip.byte[1] : chip.block << 8 | chip.byte[0];
    if (stop) for (int i = n; i < chip.count; i++, ee.at++) put(ee.at & (SAVE_SIZE - 1), chip.byte[i]);
    chip.count = 0;
}
/* After a start come 7 bits of address and 1 for reading, then bytes, each with an acknowledge */
static void serial_write(bool scl, bool sda) {
    if (scl && ee.scl && sda != ee.sda) {
        end_of_write(sda);
        ee.state = sda ? IDLE : ADDRESS;
        ee.bits = 0; ee.out = true;
    } else if (scl && !ee.scl) {
        if (ee.state == READ) ee.more = !sda;
        else if (ee.bits < 8) { ee.shift = ee.shift << 1 | sda; ee.bits++; }
    } else if (!scl && ee.scl && ee.state != IDLE) {
        const uint32_t last = chip.kind == X24C01 ? 127 : chip.wide ? 0x1FFF : 0x7FF;
        if (ee.state == READ) {
            if (++ee.bits == 9) {
                if (ee.more) { ee.at = (ee.at + 1) & last; ee.bits = 0; } else ee.state = IDLE;
            }
        } else if (ee.bits == 8) {
            whole_byte(ee.shift);
            ee.bits = 9;
        } else if (ee.bits == 9) {
            ee.bits = 0; ee.out = true;
            if (ee.state == ADDRESS) ee.state = ee.reading ? READ : WRITE;
        }
        if (ee.state == READ) ee.out = ee.bits < 8 ? save_ram[ee.at & last] >> (7 - ee.bits) & 1 : true;
    }
    ee.scl = scl; ee.sda = sda;
}
/* Acclaim's large cartridges have the clock on bit 8 and the data on bit 0. A whole word also says what is at 200000: 1 the ROM, 0 the chip */
static bool acclaim_write(uint32_t a, uint32_t v, int size) {
    if (size > 1) {
        serial_write(v >> 8 & 1, v & 1);
        const bool open = !(v & 1), changed = open != save_open;
        save_open = open;
        return changed;
    }
    if (a & 1) serial_write(ee.scl, v & 1); else serial_write(v & 1, ee.sda);
    return false;
}
uint32_t save_read(uint32_t a, int size) {
    if (wiring != PARALLEL) {
        if ((a & 0xFFFFFE) != 0x200000 || (size == 1 && !(a & 1))) return 0;
        const uint32_t line = ee.state == READ ? ee.out : ee.out && ee.sda;
        return line << (wiring == SEGA && chip.kind == X24C02);     /* NBA Jam reads bit 1 */
    }
    uint32_t v = 0;
    for (int i = 0; i < size; i++) { uint8_t *p = place(a + i); v = v << 8 | (p ? *p : 0xFF); }
    return v;
}
bool save_write(uint32_t a, uint32_t v, int size) {
    if (wiring != PARALLEL) {
        if ((a & 0xFFFFFE) != 0x200000) return false;
        if (wiring == ACCLAIM) return acclaim_write(a, v, size);
        if (size > 1 || (a & 1)) serial_write(v & 2, v & 1);
        return false;
    }
    if (!save_open) return false;
    for (int i = 0; i < size; i++) {
        uint8_t *p = place(a + i), b = v >> 8 * (size - 1 - i);
        if (p) put(p - save_ram, b);
    }
    return false;
}
void save_parts(state_part part) { part(&save_open, sizeof save_open); part(&ee, sizeof ee); part(&chip, sizeof chip); }
