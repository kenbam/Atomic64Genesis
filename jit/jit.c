#include "jit.h"
#include <string.h>
#include <rdk.h>

uint32_t *jit_at;

void jit_visible(uint32_t *from, uint32_t *to) {
    data_cache_hit_writeback(from, (to - from) * 4);
    inst_cache_hit_invalidate(from, (to - from) * 4);
}

void jit_clear(jit_t *j) {
    /* Only what the blocks put into the tables: emptying them whole takes 2.5 ms */
    if (j->table) for (int i = 0; i < j->block_n; i++) {
        const jit_block *b = &j->blocks[i];
        j->table[b->pc] = 0;
        for (int k = 0; k < b->spans; k++) memset(j->kind + b->span[k].from, 0, b->span[k].to - b->span[k].from);
    }
    j->next = j->code;
    j->site_n = j->block_n = 0;
    j->clears++;
    if (j->cleared) j->cleared();
}

bool jit_room(jit_t *j) {
    if (j->next + 2048 < j->end && j->site_n + 128 < j->site_max && j->block_n < j->block_max) return true;
    jit_clear(j);
    return false;
}

void jit_begin(jit_t *j) { jit_at = j->next; }

void jit_site_add(jit_t *j, const uint32_t *ra, jit_site s) {
    s.ra = (uint32_t)ra;
    int i = j->site_n++;
    for (; i > 0 && j->sites[i - 1].ra > s.ra; i--) j->sites[i] = j->sites[i - 1];
    j->sites[i] = s;
}

const jit_site *jit_site_find(const jit_t *j, uint32_t ra) {
    int lo = 0, hi = j->site_n;
    while (lo < hi) { int m = (lo + hi) / 2; if (j->sites[m].ra < ra) lo = m + 1; else hi = m; }
    return lo < j->site_n && j->sites[lo].ra == ra ? &j->sites[lo] : 0;
}

uint32_t *jit_end(jit_t *j, jit_block b) {
    b.code = j->next;
    assertf(jit_at < j->end, "no room for code");
    jit_visible(j->next, jit_at);
    j->next = jit_at;
    /* Blocks that still jump to an older translation of the same place find the way here */
    if (j->table) for (int i = 0; i < j->block_n; i++) if (j->blocks[i].dead && j->blocks[i].pc == b.pc) {
        j->blocks[i].code[0] = jit_jump(b.code);
        j->blocks[i].code[1] = 0;
        jit_visible(j->blocks[i].code, j->blocks[i].code + 2);
    }
    j->blocks[j->block_n++] = b;
    if (j->table) j->table[b.pc] = b.code;
    j->made++;
    return b.code;
}

void jit_link(jit_t *j, uint32_t *from, const uint32_t *to) {
    if (from < j->code || from >= j->next) return;
    *from = jit_jump(to);
    jit_visible(from, from + 1);
}

static void drop(jit_t *j, jit_block *b) {
    b->dead = true;
    j->removed++;
    j->table[b->pc] = 0;
    b->code[0] = jit_jump(j->gone);
    b->code[1] = 0x34080000 | b->pc;        /* ori t0, zero, pc */
    jit_visible(b->code, b->code + 2);
}

void jit_drop(jit_t *j, uint32_t pages) {
    for (int i = 0; i < j->block_n; i++) if (!j->blocks[i].dead && j->blocks[i].stores & pages) drop(j, &j->blocks[i]);
}

void jit_wrote(jit_t *j, uint32_t at, bool number) {
    bool any = false;
    for (int i = 0; i < j->block_n; i++) {
        jit_block *b = &j->blocks[i];
        if (b->dead) continue;
        for (int k = 0; k < b->spans; k++) if (at >= b->span[k].from && at < b->span[k].to) {
            any = true;
            drop(j, b);
            break;
        }
    }
    if (!any) j->kind[at] = 0;          /* its block went earlier */
    else if (number) j->live[at] = 1, j->kind[at] = 0;
    else if (j->hits[at] < JIT_GIVE_UP) j->hits[at]++;
}
