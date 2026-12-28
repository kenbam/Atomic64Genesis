// song SEEDS [EXTRA]: made-up music, the RSP in the simulator against the model, bit for bit, and its cycles. EXTRA: see song.h.
#include "run.h"
static Both both;
#define SONG_WRITE both.write
#include "song.h"

int main(int argc, char** argv) {
    if (getenv("JITTER")) both.r.jitter = atoi(getenv("JITTER"));
    const int extra = argc > 2 ? atoi(argv[2]) : 7;
    int bad = 0, jobs = 0; double part[3] = {}, worst[3] = {}, sum = 0, most = 0, waits = 0;
    for (int seed = 0; seed < atoi(argv[1]); seed++) {
        dice_t dice = {uint32_t(seed) * 7919 + 1};
        both.reset(-(seed % 3), 1 + seed * 37 % 4095);
        for (int frame = 0; frame < 12; frame++) {
            song_frame(&dice, frame, extra);
            both.frame();
            const Runner& r = both.r;
            sum += r.cycles; waits += r.stalls; most = std::max(most, double(r.cycles)); jobs++;
            for (int i = 0; i < 3; i++) part[i] += r.part[i], worst[i] = std::max(worst[i], double(r.part[i]));
            if (!both.wrong) continue;
            printf("seed %d frame %d: %d of %d values differ, first in sample %d\n", seed, frame, both.wrong, r.n * 2, both.first);
            if (getenv("SHOW")) both.show(both.first);
            if (++bad > 6) return 1;
            break;
        }
    }
    printf("%d jobs, %d wrong; mean %.3f ms, most %.3f ms, waits %.0f cycles\n", jobs, bad, sum / jobs / 62500, most / 62500, waits / jobs);
    const char* names[3] = {"PSG and samples", "registers", "voices"};
    for (int i = 0; i < 3; i++) printf("%s: mean %.3f, most %.3f\n", names[i], part[i] / jobs / 62500, worst[i] / 62500);
    return bad != 0;
}
