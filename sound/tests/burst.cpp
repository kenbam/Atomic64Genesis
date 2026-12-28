// burst: more writes at once than a job has room for. None may be lost and none may overtake another: what the jobs get is
// compared with what was written, and at the end every register and key of the RSP and the model with the last value written.
#include "run.h"
#include <algorithm>

struct Case { const char* name; int count, gap, end, frames; };     // gap: master clocks from one write to the next. frames: with the same again
static Both both;
static std::vector<uint32_t> sent;
static uint8_t reg[512], keys[8];

static void write(int time, int r, int x) {
    both.write(time, r, x);
    sent.push_back(r << 8 | x);
    if (r == 0x1FF) return;
    if (r == 0x28) { keys[x & 7] = x >> 4; return; }
    const int low = r & 255;
    if ((low & 0xF4) == 0xA4) { reg[r | 3] = x; return; }           // waits for the low part
    reg[r] = x;
    if ((low & 0xF4) == 0xA0) reg[r + 4] = reg[r | 7];
}
// kind 0: whole instruments, each with its key off before and on behind. 1: any register. 2: one value after the other to one register.
// 3: mostly pitches, the slow oscillator and voice 3's mode, some of which make no events and still need room
static void any(int kind, int i, int time) {
    const uint32_t x = both.r.dice(); const int v = kind ? (x >> 8) % 6 : i / 30 % 6, bank = v / 3 << 8, c = v % 3, key = c | v / 3 << 2, q = kind == 1 ? (x >> 12) % 34 : kind == 3 ? "\x1A\x1B\x1B\x1B\x1C\x1E\x1E\x1F"[x >> 12 & 7] : i % 30, y = x >> 24;
    if (kind == 2) write(time, 0x40, i & 127);
    else if (q == 0) write(time, 0x28, kind ? (y & 0xF0) | key : key);
    else if (q < 25) write(time, bank | (0x30 + (q - 1) / 4 * 16 + (q - 1) % 4 * 4 + c), y);
    else if (q < 29) write(time, bank | ((q == 25 ? 0xB0 : q == 26 ? 0xB4 : q == 27 ? 0xA4 : 0xA0) + c), y);
    else if (q == 29) write(time, 0x28, 0xF0 | key);
    else if (q == 30) write(time, 0x22, y & 15);
    else if (q == 31) write(time, 0x27, y & 0xC0);
    else if (q == 32) write(time, (y & 1 ? 0xAC : 0xA8) + c, y >> 1);
    else write(time, 0x1FF, y);
}

int main() {
    std::vector<Case> cases;
    for (int gap : {300, 600, 1200, 2400}) for (int end : {895900, 700000}) for (int n : {50, 70, 220, 320, 700, 1024, 3000}) if (n * gap < end) cases.push_back({end > 800000 ? "burst at the end" : "burst earlier", n, gap, end, 1});
    cases.push_back({"a whole frame, address and value each time", 8000, 112, 896000, 1});      // 2 * 8 of the 68000's cycles
    cases.push_back({"600 a frame, ten frames", 600, 1490, 896000, 10});
    cases.push_back({"1024 a frame, ten frames", 1024, 870, 896000, 10});
    const std::vector<Case> values = {{"a whole frame, values only", 16000, 56, 896030, 1}};
    int bad = 0;
    for (int kind = 0; kind < 4; kind++) {
        for (const Case& c : kind == 2 ? values : cases) for (int seed = 0; seed < (c.count > 2000 || c.frames > 1 ? 3 : 8); seed++) {
            both.reset(-(seed % 3), 1 + seed * 37); both.r.watch = true; both.r.strays = 0; both.r.jitter = seed & 1;
            for (int i = 0; i < seed * 100 + c.count % 97; i++) both.r.dice();
            memset(reg, 0, sizeof reg); memset(keys, 0, sizeof keys); sent.clear();
            std::vector<uint32_t> got; int frame = 0, wrong = 0; bool idle = false;
            for (; frame < 400 && !idle; frame++) {
                if (frame < c.frames) for (int i = 0; i < c.count; i++) any(kind, i, c.end - (c.count - i) * c.gap);
                both.frame();
                if (both.wrong && getenv("SHOW")) { printf("frame %d\n", frame); both.show(both.first); return 1; }
                wrong += both.wrong;
                for (uint32_t w : both.r.passed) got.push_back(w & 0x1FFFF);
                idle = frame >= c.frames + 1 && got.size() == sent.size() && both.r.passed.empty();
            }
            int r = 0, m = 0;
            const uint8_t* d = both.r.state() + R_DECODE - 0x250;
            for (int i = 0; i < 512; i++) {
                const int low = i & 255; const bool op = low >= 0x30 && low < 0x90, voice = low >= 0xA0 && low < 0xB7;
                if (!(i == 0x22 || i == 0x27 || ((op || voice) && (i & 3) != 3)) || (i >= 0x1A8 && i < 0x1B0)) continue;
                r += d[0x280 + i] != reg[i]; m += both.s.reg[i] != reg[i];
            }
            for (int v = 0; v < 6; v++) for (int row = 0; row < 4; row++) r += d[0x740 + row * 8 + v] != (keys[v % 3 | v / 3 << 2] >> row & 1);
            const bool order = got == sent, fail = r || m || !order || wrong || fit_lost || both.s.lost || both.r.strays || !idle;
            bad += fail;
            if (fail || !seed) printf("%s %s, %d writes, one every %.1f us: wrong registers RSP %d, model %d; %s; %d samples differ; %u waited, for up to %d frames; lost %u\n", kind == 0 ? "instruments," : kind == 1 ? "any registers," : kind == 2 ? "one register," : "pitches and modes,", c.name, c.count, c.gap / 53.693, r, m, order ? "order kept" : "ORDER CHANGED", wrong, fit_waits, frame - c.frames - 1, fit_lost);
        }
    }
    printf("%d wrong\n", bad);
    return bad != 0;
}
