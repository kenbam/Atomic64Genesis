# The Genesis' sound on the RSP

The YM2612 with its sample channel, vibrato and tremolo, and the PSG. The CPU only hands over the frame's list of register writes. The RSP does the rest in three programs that load one another:

1. `rsp/samples.c` makes the PSG's samples from the edges of its waves, and the sample channel's from its writes. It passes the other writes on.
2. `rsp/decode.c` turns them into a list of changes for each 24 samples. It also runs the slow oscillator for vibrato and tremolo.
3. `rsp/fm.S` plays the 24 operators with their envelopes and mixes.

`sound.h` is all that a program needs, `sound.c` the CPU's part with `fit.c`. `ring.h` adds the audio output with three frames ahead. It follows the difference between the emulator's clock and the output's in steps of 0.22 %, because the output of a console rounds an odd number of clocks a sample up. `layout.h` says where what lies. `rsp/build.sh` builds the three and writes `rsp/rsp.c`. Each fits between 0x228 and 0xFF0 of the RSP's program memory. The two in C are compiled for the MIPS II without multiplications, which `rsp/part.S` has as a routine for the vector unit.

- `model/voices.h` does the same as `rsp/fm.S` on the PC, bit for bit, and `model/decode.c` with `model/psg.c` the same as the two others, written another way. `model/fm.h` is an independent model without vibrato that decodes the registers itself. It can also calculate with the chip's own arithmetic.
- `tools/schedule.cpp` orders the instructions and `sim/` counts cycles. Both were first written for n64-snes-audio by the same author. `sim/` follows the pipeline model of [ares](https://github.com/ares-emulator/ares) (v148, commit `0aafd85789215e84e1e43415c07d4c88461b7899`), ISC license (`sim/LICENSE-ares`). Added here: `vabs`, and `FAR=1` for programs in which different address registers never meet.

Not there yet: the envelope shapes of registers 90 to 9E, the test registers, and timer A pressing keys of voice 3. No game that was tried uses them.

## Many writes at once

The RSP takes a limited number of changes in each 24 samples and moves the rest to the next 24, but it can't take them past the end of its job. `fit.c` counts on the CPU how much room each write needs at most. From the first write without room on, all wait for the next frame, in their order. None is lost, unless more than 16384 are waiting. No write in the scenes of games that were tried has to wait.

## How long it takes

Milliseconds of the RSP for a frame of 889 samples, in the simulator, all equal to the model in every sample:

| Recorded scene | mean | 95 % | most |
| --- | --- | --- | --- |
| action game, busiest scene | 3.6 | 4.0 | 4.4 |
| the same game, three other scenes | 3.4 to 3.5 | 3.6 to 3.7 | 4.1 to 4.4 |
| two games without PSG | 2.9 to 3.0 | 2.9 to 3.4 | 3.0 to 3.6 |
| three games with PSG | 3.9 to 4.1 | 4.5 to 4.9 | 5.0 to 5.6 |

The voices take 2.7 ms of it whatever they play. The most goes to frames in which several instruments change. A noise at the pitch of a third PSG voice with period 0 has two or three edges in a sample and costs about 0.3 ms. What costs more than it should is vibrato on all voices at the two fastest speeds, 2 ms.

## Tests

- `tests/song.cpp` compares the three programs with the model on made-up music and shows the time of each.
- `tests/many.cpp` has frames of 1791 to 16000 writes for the voices and checks that a job changes nothing outside its own memory.
- `tests/burst.cpp` writes more than a job has room for: up to 16000 writes in a frame, the most that a 68000 can do. It checks that all arrive, in their order, and compares every register and sample with the model.
- `tests/ring.cpp` runs `ring.c` for ten minutes with a made-up emulator, RSP and audio output, with late frames and long pictures. It checks the order of the samples and counts gaps. In twelve more cases the output is up to 0.5 % too fast or too slow: no gap, and no frame may wait for room.

## An odd divider plays like the next even one

The output of a console divides its video clock, 48,681,818 Hz on an NTSC console, by the number in `AI_DACRATE` plus one. An odd divider gives the rate of the next even one. An emulator can play the odd one exactly, as gopher64 does, so the sound then runs away from the picture only on a console, by 0.07 % to 0.11 % with the dividers below. It was measured on one NTSC console:

| Divider set | Bit clock divider (`AI_BITRATE` + 1) | Clocks a sample, measured |
| --- | --- | --- |
| 914 | 13 | 913.99 |
| 915 | 8, 12, 13 | 915.99 |
| 917 | 13 | 917.99 |
| 1101 | 16 | 1101.99 |
| 1103 | 8, 16 | 1103.99 |
| 1105 | 16 | 1105.99 |
| 1485 | 16 | 1485.99 |
| 1523 | 16 | 1523.99 |
| 1524 | 16 | 1523.99 |
| 1525 | 16 | 1525.99 |
| 1527 | 16 | 1527.99 |

The missing 0.01 is there with every divider, so it comes from the clocks and not from the rounding. The length of a buffer changes nothing (96 to 1824 samples tried). `ring.c` only sets even dividers.

## How close it is to the chips

The FM part was compared with files made by [Nuked-OPN2](https://github.com/nukeykt/Nuked-OPN2) (Nuke.YKT, LGPL-2.1-or-later), the PSG with those of [Genesis Plus GX](https://github.com/ekeeke/Genesis-Plus-GX) (Charles MacDonald, Eke-Eke, non-commercial license). They ran as separate programs on the PC, and none of their code is here.

- With the chip's own arithmetic instead of the RSP's single notes are equal to the last bit.
- With the RSP's arithmetic, envelopes and phases are still equal. The waves differ by what rounding does.
- In eight scenes of games of 10 to 20 seconds no third of an octave is more than 1 dB louder or quieter than with the chip's arithmetic. Moving all writes by up to two samples, 56 microseconds, changes it as much.
- Six notes with different vibrato and tremolo, five seconds long at five speeds, differ from the reference by -31 to -53 dB, at the two fastest speeds by -23 to -48 dB. Those two run in larger steps, 24 samples, because each step costs time.
- The PSG differs by -53 dB in a game without noise. A noise has another sequence than in the chip, because here it stands still while its volume is 0.

A key or a new pitch counts from its exact sample. Envelopes, total levels and algorithms change at the nearest step of three samples, because the program works in such steps.

Voices with strong feedback are chaotic: change all volumes by 0.05 % and the wave is another one after some hundred samples. Such voices can only be compared by how they sound, not sample by sample.
