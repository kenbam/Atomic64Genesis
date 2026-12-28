// ring: ring.c with a made-up emulator, RSP and audio output for ten minutes. Time is in microseconds.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <deque>
extern "C" {
#include "../ring.h"
}
#ifndef STEER
#define STEER ring_steer()
#endif
static double now, rsp_until, field = 1e6 / 59.826;
static double clocks = 48.681818;           // of the output's clock in a microsecond
static int divider_, bad, more;             // more: periods that the output takes for each buffer beyond its samples
static struct { const uint32_t *at; int n; double end; } ai[2];
static int ai_n, blink;                     // blink: so many reads show nothing after a change to the next buffer
static uint32_t expected, made;             // samples: each is a number, the next one after the last
static uint32_t *outs[64]; static int out_at, out_run;
static const uint32_t *lists[64];

static void output() {                      // brings the output up to now
    while (ai_n && ai[0].end <= now) {
        for (int i = 0; i < ai[0].n; i++) if (ai[0].at[i] != expected++) bad++;
        ai[0] = ai[1]; if (--ai_n) blink = 5;
    }
}
static double length(int n) { return (n + more) * divider_ / clocks; }
extern "C" {
void sound_init() {}
uint32_t ai_state() { output(); return blink && blink-- ? 0 : ai_n == 2 ? 3u << 30 : ai_n << 30; }
uint32_t ai_left() { output(); return ai_n ? uint32_t((ai[0].end - now) * clocks / divider_) * 4 : 0; }
void ai_play(const uint32_t *at, int bytes) {
    output();
    if (ai_n == 2 || uintptr_t(at) % 8 || (uintptr_t(at) + bytes) % 0x2000 == 0) bad++;
    ai[ai_n] = {at, bytes / 4, (ai_n ? ai[0].end : now) + length(bytes / 4)}; ai_n++;
}
void ai_rate(int divider, int bit) {
    if (divider_ && abs(divider - divider_) > 2) bad++;             // never more than one step
    divider_ = divider + (divider & 1);         // as on a console
    if (bit < 1 || bit > 16 || 66 * bit > divider) bad++;
}
int rsp_busy() { return now < rsp_until; }
void sound_ready(sound_job_t *job, const uint32_t *samples, int, const uint32_t *, int, uint32_t *out) {
    static int base; const int blocks = (base + 112005) / 3024; base += 112005 - blocks * 3024;
    job->n = blocks * 24; outs[out_at] = out; lists[out_at++ % 64] = samples; out_at %= 64;
}
void sound_start(const sound_job_t *job) {
    const int k = out_run++ % 64;
    if (*lists[k] != uint32_t(out_run)) bad++;      // the list was used again too early
    for (int i = 0; i < job->n; i++) outs[k][i] = made++;
    rsp_until = now + 3700;
}
}
// off: the output's clock in percent. slow: every so many frames the emulator takes `extra` ms more, and catches up afterwards.
// wobble: a frame takes 5 to 17 ms instead of 13.
struct Case { const char *name; double off; int more, wobble, slow; double extra, picture; };
static int span, turned;                    // after the first minute: steps used, and turns
static bool run(const Case &c, bool calm, bool print = true) {
    const int frames = 36000;
    now = rsp_until = 0; ai_n = blink = expected = made = bad = out_at = out_run = divider_ = 0;
    clocks = 48.681818 * (1 + c.off / 100); more = c.more;
    ring_init(53184);                       // 888.93 samples, 59.83 frames a second
    static uint32_t set[RING_LISTS]; double next_ai = 0, ready = 0, pictures = 0, begin = 1; uint32_t dice = 1; int refused = 0, taken = 0, low = 9999, high = 0, before = 0;
    for (int frame = 0; frame < frames;) {
        now += 100;
        if (now >= next_ai) { ring_feed(); next_ai = now + 3600; }
        if (ring_run()) ; else if (pictures > 0) { const double part = pictures < 3900 ? pictures : 3900; rsp_until = now + part; pictures -= part; }
        if (begin && now >= begin) { if (now - begin < 200) STEER; begin = 0; }
        if (now < ready) continue;
        set[taken % RING_LISTS] = taken + 1;
        if (ring_add(&set[taken % RING_LISTS], 1, 0, 0)) taken++; else refused++;       // its sound is left out
        if (frame == 3600) before = ring_counts.turns;
        if (frame > 3600) low = std::min(low, divider_), high = std::max(high, divider_);
        frame++; if (pictures <= 0) pictures = c.picture;
        dice = dice * 1664525 + 1013904223;
        const double due = frame * field, cost = (c.wobble ? 5000 + (dice >> 8) % 12000 : 13000) + (c.slow && frame % c.slow == 0 ? c.extra * 1000 : 0);
        begin = due; ready = (now > due ? now : due) + cost;
    }
    span = (high - low) / 2; turned = ring_counts.turns - before;
    if (print) printf("%-44s gaps %u, lowest %u, left out %d, wrong %d, turns %u, steps %d to %d\n", c.name, ring_counts.gaps, ring_counts.lowest, refused, bad, ring_counts.turns, ring_counts.least, ring_counts.most);
    return bad || (calm && (ring_counts.gaps || refused));
}
int main() {
    field = 783500 / 46.875;
    const Case calm[] = {{"exact", 0, 0, 0, 0, 0, 2700}, {"frames of 5 to 17 ms", 0, 0, 1, 0, 0, 2700}, {"a period more for each buffer", 0, 1, 1, 0, 0, 2700}, {"0.3 % faster", .3, 0, 1, 0, 0, 2700}, {"0.3 % slower", -.3, 0, 1, 0, 0, 2700},
        {"output 0.5 % slower", -.5, 0, 1, 0, 0, 2700}, {"0.5 % slower, and a period more", -.5, 1, 1, 0, 0, 2700}, {"0.2 % slower", -.2, 0, 1, 0, 0, 2700},
        {"0.07 % slower", -.07, 0, 1, 0, 0, 2700}, {"0.07 % faster", .07, 0, 1, 0, 0, 2700}, {"0.2 % faster", .2, 0, 1, 0, 0, 2700}, {"0.5 % faster", .5, 0, 1, 0, 0, 2700}};
    const Case rough[] = {{"every 50th frame 24 ms more", 0, 1, 0, 50, 24, 2700}, {"picture of 89 ms in portions", 0, 1, 0, 0, 0, 89000}, {"every 200th frame 74 ms more: must have gaps", 0, 1, 0, 200, 74, 2700}};
    int failed = 0;
    for (const Case &c : calm) failed += run(c, true);
    for (const Case &c : rough) { failed += run(c, false); failed += &c < rough + 2 ? ring_counts.gaps > 0 : !ring_counts.gaps; }
    // Any clock within 0.6 %: after a minute the rate stays at one step or changes between two neighbors, and rarely
    int widest = 0, most = 0; double at = 0;
    for (int off = -60; off <= 60; off++) for (int wobble = 0; wobble < 2; wobble++) {
        failed += run({"", off / 100., 0, wobble, 0, 0, 2700}, true, false);
        if (span > widest) widest = span;
        if (turned > most) most = turned, at = off / 100.;
    }
    printf("clocks from -0.6 to 0.6 %%: at most %d steps apart, %d turns in nine minutes (at %.2f %%)\n", widest, most, at);
    failed += widest > 1 || most > 150;
    printf("%d failed\n", failed);
    return failed;
}
