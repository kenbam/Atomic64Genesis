// many: frames with as many writes for the voices as the RSP keeps, 1791, and more. The job may change nothing in main memory
// but its block and its samples. 16000 is the most a frame can hold: a 68000 needs 8 of its 128000 cycles for a write.
// It goes past fit.c, which would hold back most of them, and doesn't check the sound: the RSP leaves some writes out.
#include "run.h"
#include <algorithm>

int main() {
    bool bad = false;
    for (int count : {1791, 1792, 1793, 16000}) for (int jitter = 0; jitter < 4; jitter++) {
        static Both both;
        both.reset(0, 1); both.r.fits = false;
        both.r.jitter = jitter; both.r.watch = true; both.r.strays = 0;
        for (auto i = Runner::BLOCK + R_BYTES; i < Runner::NOTES; i++) both.r.mem[i] = both.r.dice();
        int loudest = 0;
        for (int frame = 0; frame < 4; frame++) {               // the first has all writes, inside its job
            if (!frame) for (int i = 0; i < count; i++) {
                const uint32_t x = both.r.dice();
                const int voice = (x >> 9) % 3, pitch = x >> 14 & 1 ? 0xA0 : 0xA4;
                const int reg = (x >> 12 & 3 ? 0x30 + (x >> 14) % 6 * 16 + (x >> 20 & 3) * 4 : pitch) + voice;
                const uint32_t time = uint64_t(i) * 895000 / count, bank = (x >> 8 & 1) << 8;
                if (i < 6) both.write(time, (i & 1) << 8 | (0xB4 + i / 2), 0xC0);       // both sides on
                else if (!(x >> 28)) both.write(time, 0x28, (x >> 20 & 0xF0) | bank >> 6 | voice);
                else both.write(time, bank | reg, x >> 24);
            }
            both.frame();
            for (int i = 0; i < both.r.n * 2; i++) loudest = std::max(loudest, abs(both.r.out(i)));
        }
        printf("%d writes, transfers %d: %d bytes changed outside", count, jitter, both.r.strays);
        if (both.r.strays) printf(", from the block's start + %x on", both.r.stray - Runner::BLOCK);
        printf("; loudest sample %d\n", loudest);
        bad |= both.r.strays > 0 || !loudest;
    }
    return bad;
}
