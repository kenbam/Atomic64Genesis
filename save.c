#include "save.h"

uint8_t save_ram[SAVE_SIZE] __attribute__((aligned(16)));
uint64_t save_changed;
uint32_t save_writes;
static bool serial;
static struct { bool scl, sda, out, reading, more; uint8_t state, bits, shift, at; } ee = {.out = true};
enum { IDLE, ADDRESS, READ, WRITE };
static uint32_t from, to;       /* `to` is the last byte */
static int every, half;         /* 2: every other byte, the even ones (half 0) or the odd ones (half 1) */

bool save_find(const uint8_t *h, uint32_t rom_size) {
    every = 0;
    serial = false;
    if (h[0x1B0] != 'R' || h[0x1B1] != 'A') return false;
    from = h[0x1B4] << 24 | h[0x1B5] << 16 | h[0x1B6] << 8 | h[0x1B7];
    to = h[0x1B8] << 24 | h[0x1B9] << 16 | h[0x1BA] << 8 | h[0x1BB];
    serial = h[0x1B2] == 0xE8 && to == from && rom_size <= 0x200000;       /* always at 0x200001. Sports Talk Baseball says so in decimal */
    if (serial) return true;
    if (from < rom_size || from >= 0x400000 || to <= from || !(h[0x1B2] & 0x40)) return false;
    int kind = h[0x1B2] >> 3 & 3;        /* 0 all bytes, 1 serial memory, 2 the even ones, 3 the odd ones */
    if (kind == 1) return false;
    half = (from & 1) || kind == 3;
    every = half || kind == 2 ? 2 : 1;
    from &= ~1u;
    if (to - from >= (uint32_t)SAVE_SIZE * every) to = from + SAVE_SIZE * every - 1;
    to |= 1;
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
/* X24C01, 128 bytes: bit 0 is the data line and bit 1 the clock. After a start come 7 bits of address and 1 for reading, then bytes, each with an acknowledge */
static void serial_write(uint32_t v) {
    bool scl = v & 2, sda = v & 1;
    if (scl && ee.scl && sda != ee.sda) {
        ee.state = sda ? IDLE : ADDRESS;
        ee.bits = 0; ee.out = true;
    } else if (scl && !ee.scl) {
        if (ee.state == READ) ee.more = !sda;
        else if (ee.bits < 8) { ee.shift = ee.shift << 1 | sda; ee.bits++; }
    } else if (!scl && ee.scl && ee.state != IDLE) {
        if (ee.state == READ) {
            if (++ee.bits == 9) {
                if (ee.more) { ee.at = (ee.at + 1) & 127; ee.bits = 0; } else ee.state = IDLE;
            }
        } else if (ee.bits == 8) {
            if (ee.state == ADDRESS) { ee.at = ee.shift >> 1; ee.reading = ee.shift & 1; }
            else { put(ee.at, ee.shift); ee.at = (ee.at & ~3) | ((ee.at + 1) & 3); }
            ee.bits = 9; ee.out = false;
        } else if (ee.bits == 9) {
            ee.bits = 0; ee.out = true;
            if (ee.state == ADDRESS) ee.state = ee.reading ? READ : WRITE;
        }
        if (ee.state == READ) ee.out = ee.bits < 8 ? save_ram[ee.at] >> (7 - ee.bits) & 1 : true;
    }
    ee.scl = scl; ee.sda = sda;
}
uint32_t save_read(uint32_t a, int size) {
    if (serial) return (a & 0xFFFFFE) != 0x200000 || (size == 1 && !(a & 1)) ? 0 : ee.state == READ ? ee.out : ee.out && ee.sda;
    uint32_t v = 0;
    for (int i = 0; i < size; i++) { uint8_t *p = place(a + i); v = v << 8 | (p ? *p : 0xFF); }
    return v;
}
void save_write(uint32_t a, uint32_t v, int size) {
    if (serial) { if ((a & 0xFFFFFE) == 0x200000 && (size > 1 || (a & 1))) serial_write(v); return; }
    for (int i = 0; i < size; i++) {
        uint8_t *p = place(a + i), b = v >> 8 * (size - 1 - i);
        if (p) put(p - save_ram, b);
    }
}
