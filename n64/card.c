#include <rdk.h>
#include <string.h>
#include "card.h"

enum { NOTE = 0x10800000, TABLE = NOTE + 0x200, FILE_AT = NOTE + 0x1000, CHECK = NOTE + 0x100000,      /* in the cartridge */
       SECTOR = 512, SLOT = 1 + PLACE_SIZE / SECTOR, SECTORS = 1 + 2 * SLOT, WORDS = 16,
       NOTE_MARK = 0x504C4143, FILE_MARK = 0x41363450, SLOT_MARK = 0x534C4F54, EMULATOR = 0x47454E53 };
enum { REGS = 0x1FFF0000, STATUS = REGS, DATA = REGS + 4, KEY = REGS + 0x10, BUSY = 1u << 31, FAILED = 1 << 30, ROM_WRITE = 1 };
#define PI ((volatile uint32_t *)0xA4600000)
#define TICKS (46875 * 3000)            /* no answer for this long: give up */

typedef struct { uint32_t mark, version, wanted, now, sectors, id[2], table, rest[7], sum; } note_t;
typedef struct { uint32_t mark, version, id[2], slot, rest[10], sum; } file_t;
typedef struct { uint32_t mark, count, id[2], bytes, body[2], game[2], layout, when, view, view_size, emulator, rest, sum; } slot_t;
_Static_assert(sizeof(note_t) == 4 * WORDS && sizeof(file_t) == 4 * WORDS && sizeof(slot_t) == 4 * WORDS, "the menu has the same");

static note_t note;
static bool open;
static slot_t slots[2];
static uint32_t game[2], table[(SECTORS + 3) & ~3] __attribute__((aligned(16)));
static uint32_t piece[1024] __attribute__((aligned(16)));

static bool pi_done(void) {
    for (uint32_t t = TICKS_READ(); PI[4] & 3; ) if (TICKS_READ() - t > TICKS) return false;
    return true;
}
static uint32_t get(uint32_t at) { return pi_done() ? *(volatile uint32_t *)(0xA0000000 | at) : 0; }
static void set(uint32_t at, uint32_t v) { if (pi_done()) *(volatile uint32_t *)(0xA0000000 | at) = v; pi_done(); }
static bool move(void *ram, uint32_t at, uint32_t n, bool to_cart) {
    data_cache_hit_writeback_invalidate(ram, n);
    if (!pi_done()) return false;
    PI[0] = PhysicalAddr(ram); PI[1] = at;
    PI[to_cart ? 2 : 3] = n - 1;
    const bool ok = pi_done();
    PI[4] = 2;                          /* clear its interrupt */
    return ok;
}
static bool idle(void) {
    for (uint32_t t = TICKS_READ(); get(STATUS) & BUSY; ) if (TICKS_READ() - t > TICKS) return false;
    return true;
}
static bool command(char id, uint32_t a, uint32_t b) {
    if (!idle()) return false;
    set(DATA, a); set(DATA + 4, b); set(STATUS, id);
    return idle() && !(get(STATUS) & FAILED);
}
static void unlock(void) { set(KEY, 0); set(KEY, 0x5F554E4C); set(KEY, 0x4F434B5F); }
static void lock(void) { idle(); set(KEY, 0xFFFFFFFF); }

static uint32_t sum(const void *of) {
    const uint32_t *w = of;
    uint32_t h = 2166136261u;
    for (int i = 0; i < WORDS - 1; i++) h = (h ^ w[i]) * 16777619u;
    return h;
}
static void add(uint32_t to[2], const uint32_t *w, uint32_t bytes) { uint32_t a = to[0], b = to[1]; for (uint32_t i = 0; i < bytes / 4; i++) { a += w[i]; b += a; } to[0] = a; to[1] = b; }

/* Sectors of the file to the cartridge or back. Those that follow each other on the card go in one command */
static bool sectors(bool write, uint32_t cart, uint32_t from, uint32_t n) {
    while (n) {
        uint32_t run = 1;
        while (run < n && table[from + run] == table[from] + run) run++;
        if (!command('I', table[from], 0) || !command(write ? 'S' : 's', cart, run)) return false;
        from += run; n -= run; cart += run * SECTOR;
    }
    return true;
}
/* Is what the card has there still the menu's file? Nothing may be written to a card that was changed */
static bool same_file(void) {
    if (!sectors(false, CHECK, 0, 1) || !move(piece, CHECK, SECTOR, false)) return false;
    const file_t *f = (const file_t *)piece;
    return f->mark == FILE_MARK && f->sum == sum(f) && f->id[0] == note.id[0] && f->id[1] == note.id[1] && f->slot == SLOT;
}
static bool cart_sum(uint32_t at, uint32_t to[2]) {
    to[0] = to[1] = 0;
    for (uint32_t i = 0; i < PLACE_SIZE; i += sizeof piece) { if (!move(piece, at + i, sizeof piece, false)) return false; add(to, piece, sizeof piece); }
    return true;
}
static uint32_t slot_at(int k) { return 1 + k * SLOT; }
static int newest(void) {
    if (!slots[0].mark || !slots[1].mark) return slots[0].mark ? 0 : slots[1].mark ? 1 : -1;
    return (int32_t)(slots[1].count - slots[0].count) > 0;
}

void card_open(const uint8_t *rom, uint32_t size) {
    if (get(NOTE) != NOTE_MARK || !move(piece, NOTE, SECTOR, false)) return;
    memcpy(&note, piece, sizeof note);
    if (note.sum != sum(&note) || note.version != 1 || note.sectors != SECTORS || !move(table, TABLE, sizeof table, false)) return;
    uint32_t t[2] = {0, 0};
    add(t, table, 4 * SECTORS);
    if (t[1] != note.table) return;
    open = true;
    add(game, (const uint32_t *)rom, size);
    for (int k = 0; k < 2; k++) {
        if (!move(piece, FILE_AT + slot_at(k) * SECTOR, SECTOR, false)) continue;
        memcpy(&slots[k], piece, sizeof slots[k]);
        uint32_t b[2];
        const slot_t *s = &slots[k];
        if (s->mark != SLOT_MARK || s->sum != sum(s) || s->id[0] != note.id[0] || s->id[1] != note.id[1] || s->bytes != PLACE_SIZE
            || !cart_sum(FILE_AT + (slot_at(k) + 1) * SECTOR, b) || b[0] != s->body[0] || b[1] != s->body[1]) slots[k].mark = 0;
    }
    /* It is for this start only */
    unlock();
    if (command('C', ROM_WRITE, 1)) set(NOTE, 0);
    command('C', ROM_WRITE, 0);
    lock();
}
bool card_wanted(void) { return open && note.wanted; }
bool card_load(uint8_t *to, uint32_t layout, uint32_t *age) {
    const int k = newest();
    if (k < 0) return false;
    const slot_t *s = &slots[k];
    if (s->emulator != EMULATOR || s->layout != layout || s->game[0] != game[0] || s->game[1] != game[1]) return false;
    uint32_t b[2] = {0, 0};
    if (!move(to, FILE_AT + (slot_at(k) + 1) * SECTOR, PLACE_SIZE, false)) return false;
    add(b, (const uint32_t *)to, PLACE_SIZE);
    *age = s->when && note.now > s->when ? note.now - s->when : 0;
    return b[0] == s->body[0] && b[1] == s->body[1];
}

static bool store(uint8_t *from, slot_t *s, int k) {
    const uint32_t cart = FILE_AT + slot_at(k) * SECTOR, first = slot_at(k);
    uint32_t b[2];
    if (!command('C', ROM_WRITE, 1) || !same_file()) return false;
    if (!move(from, cart + SECTOR, PLACE_SIZE, true) || !sectors(true, cart + SECTOR, first + 1, SLOT - 1)) return false;
    /* What the card has now, not what it should have */
    if (!sectors(false, CHECK, first + 1, SLOT - 1) || !cart_sum(CHECK, b) || b[0] != s->body[0] || b[1] != s->body[1]) return false;
    /* The head goes last. Until it is there the other slot counts */
    memset(piece, 0, SECTOR); memcpy(piece, s, sizeof *s);
    if (!move(piece, cart, SECTOR, true) || !sectors(true, cart, first, 1)) return false;
    return sectors(false, CHECK, first, 1) && move(piece, CHECK, SECTOR, false) && !memcmp(piece, s, sizeof *s);
}
bool card_store(uint8_t *from, uint32_t layout, uint32_t seconds, uint32_t view, uint32_t view_size) {
    if (!open) return false;
    const int last = newest(), k = last == 0;
    slot_t s = {.mark = SLOT_MARK, .count = last < 0 ? 1 : slots[last].count + 1, .id = {note.id[0], note.id[1]}, .bytes = PLACE_SIZE, .game = {game[0], game[1]},
        .layout = layout, .when = note.now ? note.now + seconds : 0, .view = view, .view_size = view_size, .emulator = EMULATOR};
    add(s.body, (const uint32_t *)from, PLACE_SIZE);
    s.sum = sum(&s);
    unlock();
    const bool ok = store(from, &s, k);
    command('C', ROM_WRITE, 0);
    lock();
    slots[k] = s;
    if (!ok) slots[k].mark = 0;
    return ok;
}
