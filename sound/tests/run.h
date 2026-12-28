// The job as the console does it: sound.c and the programs of rsp/rsp.c in the simulator. Next to it the model, with the same writes.
#pragma once
extern "C" {
#include "../sound.h"
#include "../model/decode.h"
}
#include "../sim/rsp.h"
#include "../model/voices.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

enum { FRAME = 896040 };
struct Runner {
    enum { BLOCK = 0x10000, NOTES = 0x20000, SAMPLES = 0x40000, OUT = 0x50000 };
    std::vector<uint8_t> mem;
    uint8_t imem[4096] = {};
    uint64_t cycles = 0, stalls = 0, part[3] = {};
    uint32_t junk = 1, jitter = 0;      // jitter: not 0 for transfers of random length
    int n = 0;                          // samples of the last job
    bool watch = false;                 // counts the bytes that a job changes outside its block and its samples
    int strays = 0, stray = 0;          // how many, and the address of the first
    uint32_t dice() { junk ^= junk << 13; junk ^= junk >> 17; return junk ^= junk << 5; }
    static void put32(uint8_t* p, uint32_t x) { for (int i = 0; i < 4; i++) p[i] = x >> (24 - i * 8); }
    Runner() : mem(0x80000) {}
    void reset(int start, int count) {
        sound_prepare(&mem[BLOCK], start, count);
        for (int i = 0; i < 4096; i++) imem[i] = dice();
        for (int i = 0; i < PART_BYTES / 4; i++) put32(imem + PART_FIRST + i * 4, sound_code[i]);
        for (int i = 0; i < 4; i++) put32(imem + PART_LOADER + i * 4, sound_loader[i]);
    }
    const uint8_t* state() const { return &mem[BLOCK]; }
    int out(int i) const { return int16_t(mem[OUT + i * 2] << 8 | mem[OUT + i * 2 + 1]); }     // left and right in turn
    bool fits = true;                   // false: the RSP gets all writes at once, however many
    std::vector<uint32_t> passed;       // the writes of the last job, without those that wait for the next
    void run(std::vector<uint32_t> notes, const std::vector<uint32_t>& samples) {
        if (fits) {
            uint32_t own[FIT_MOST + 16]; int note_n = notes.size();
            const uint32_t *list = sound_list(notes.data(), &note_n, own);
            notes = std::vector<uint32_t>(list, list + note_n);
        }
        passed = notes;
        for (int i = 0; i < 64; i++) put32(&mem[NOTES + (notes.size() + i) * 4], dice()), put32(&mem[SAMPLES + (samples.size() + i) * 4], dice());
        for (size_t i = 0; i < notes.size(); i++) put32(&mem[NOTES + i * 4], notes[i]);
        for (size_t i = 0; i < samples.size(); i++) put32(&mem[SAMPLES + i * 4], samples[i]);
        uint32_t job[8];
        n = sound_job(job, BLOCK, SAMPLES, samples.size(), NOTES, notes.size(), OUT);
        Rsp rsp(mem.data(), mem.size());
        // Memory, registers and flags hold whatever ran before
        for (auto& x : rsp.dmem) x = dice();
        memcpy(rsp.imem, imem, 4096);
        for (int i = 0; i < 8; i++) put32(rsp.dmem + H_RAM + i * 4, job[i]);
        for (int i = 1; i < 32; i++) rsp.r[i] = dice();
        for (auto& v : rsp.v) for (auto& e : v.e) e = dice();
        rsp.vcol = dice(); rsp.vcoh = dice(); rsp.vccl = dice(); rsp.vcch = dice(); rsp.vce = dice();
        if (jitter) rsp.jitter = jitter++;
        rsp.mark = PART_FIRST;
        std::vector<uint8_t> before; if (watch) before = mem;
        rsp.run(PART_START);
        if (rsp.failed) exit(1);
        for (int i = 0; i < int(before.size()); i++) {
            const bool own = (i >= BLOCK && i < BLOCK + R_BYTES) || (i >= OUT && i < OUT + n * 4);
            if (!own && mem[i] != before[i] && !strays++) stray = i;
        }
        if (memcmp(rsp.imem, imem, 4096)) puts("the first program is not back"), exit(1);
        for (int i = 0; i < 3; i++) part[i] = rsp.marks[i] - (i ? rsp.marks[i - 1] : 0);       // each with loading the next
        cycles = rsp.cycles; stalls = rsp.stalls;
    }
};

// Takes the writes of a frame, then plays them on both
struct Both {
    Runner r;
    sound_t s; fm::Voices v;
    std::vector<uint32_t> notes, samples;
    int16_t out[SOUND_BLOCKS * 48];     // of the model
    int first = 0, wrong = 0;           // the last frame's differences
    void reset(int start, int count) { r.reset(start, count); sound_reset(&s, start, count); memcpy(v.m, s.state, 4096); }
    void write(uint32_t time, int reg, int value) {
        if (reg == 0x2A) samples.push_back(time << 8 | value); else notes.push_back(time / 32 << 17 | reg << 8 | value);
    }
    void frame() {
        r.run(notes, samples);
        sound_begin(&s, FRAME);
        size_t k = 0;
        auto sample = [&] { sound_write(&s, samples[k] >> 8, 0x2A, samples[k] & 255); k++; };
        for (uint32_t e : r.passed) {
            const uint32_t time = (e >> 17) * 32;
            while (k < samples.size() && samples[k] >> 8 < time) sample();
            sound_write(&s, time, e >> 8 & 511, e & 255);
        }
        while (k < samples.size()) sample();
        sound_end(&s, FRAME);
        v.job(s.events, s.blocks, s.count, s.psg, s.dac, out);
        wrong = 0;
        if (r.n != s.blocks * 24) printf("%d samples, model %d\n", r.n, s.blocks * 24), exit(1);
        for (int i = 0; i < r.n * 2; i++) if (r.out(i) != out[i] && !wrong++) first = i / 2;
        notes.clear(); samples.clear();
    }
    // The inputs of the voices around a sample, from both
    void show(int sample) {
        const uint8_t* b = r.state();
        auto half = [&](int at) { return int16_t(b[at] << 8 | b[at + 1]); };
        for (int i = sample; i < sample + 6 && i < r.n; i++)
            printf("%d: %d %d, model %d %d; PSG %d, model %d; samples %d, model %d\n", i, r.out(i * 2), r.out(i * 2 + 1), out[i * 2], out[i * 2 + 1], half(R_INPUT + i / 24 * 96 + i % 24 * 2), s.psg[i], half(R_INPUT + 48 + i / 24 * 96 + i % 24 * 2), s.dac[i]);
        const uint32_t *to = s.events, *next = to + s.first / 4;
        for (int k = 0; k <= sample / 24; k++) {
            const uint32_t size = to[0];
            if (getenv("SHOW")[0] == "2"[0] || k + 1 >= sample / 24)
            for (int list = 0, m = 1, at = 0; list < 2; list++, m++) {
                at = R_EVENTS + k * EV_MOST + (list ? EV_MOST - 4 : 0);
                for (;; m++, at += list ? -4 : 4) {
                    const uint32_t x = uint32_t(half(at)) << 16 | uint16_t(half(at + 2)), y = to[m];
                    printf("block %d %s: %08x, model %08x%s\n", k, list ? "voices" : "envelopes", x, y, x == y ? "" : " <--");
                    if (!x || !y) { while (to[m]) m++; break; }
                }
            }
            to = next; next += size / 4;
        }
    }
};
