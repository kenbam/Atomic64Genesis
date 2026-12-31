# Atomic64 Genesis

A Sega Genesis emulator for the Nintendo 64. It is made for a SummerCart64. Other flashcarts are untested.

**[Download the latest build](https://github.com/kenbam/Atomic64Genesis/releases/tag/latest-build)**, for [Atomic64Menu](https://github.com/kenbam/Atomic64Menu). It is replaced with every tested build.

**It is a work in progress.** One game, Contra: Hard Corps, has been tested at length, and 533 games ran for about 45 seconds each in an N64 emulator. 530 of them started. The other three are the later QuackShot, Virtua Racing, which has no track, and the Japanese Golden Axe III, which refuses an American console like the real one. Three-button pads work. Games with a battery save. No game is included.

## What it measured

On a console, in four scenes of that game, 600 frames each, with a picture left out whenever a frame takes too long and without sound:

| Scene | pictures a second | CPU a frame, mean | longest |
|---|---|---|---|
| start | 59.6 | 10.3 ms | 54.1 ms |
| robots | 59.8 | 9.4 ms | 14.8 ms |
| road | 58.4 | 14.7 ms | 19.2 ms |
| sky | 59.7 | 11.1 ms | 19.4 ms |

These numbers come from an earlier build with libdragon and without sound.

With sound and the RDK, a recorded play of 116 seconds from power on ran twice on a console: full speed, no gap in the sound, and 116 of 6,960 pictures left out. That was a test build with the same emulator and another main program than the player here.

Against Genesis Plus GX on a PC, the main memory without its stack was equal in 574 to 600 of the 600 frames, and the sound processor's memory in 529 to 578. The rest are small differences in time between the two processors.

## Build

You need the toolchain of the [Reality Development Kit](https://github.com/n64brew/realitydevkit) (RDK), built from commit `9f395229289d958aa879eb2206f86d0891c6b18e`, `make` and Python 3. Nothing else is downloaded.

    export N64_INST=/path/to/the/rdk/toolchain
    make GAME=/path/to/game.md

`make` alone builds the player, `n64/atomic64genesis.z64`. One file is enough for all games: a menu loads the player to the start of the cartridge's memory and the game, as it is, to 0x200000. The player finds it there and starts it like at power on. A menu can write `GSIZ` and the size of the file as a 32-bit number to 0x1FFFF0. Without it the size comes from the game's header.

Saves are in the 32 KB of SRAM of the N64 cartridge. The player writes them there half a second after the game's last change, and does nothing else to the cartridge. The menu has to turn on the SRAM. Atomic64Menu 1.4.0 does that only for games of up to 2 MB, newer versions for all.

The kind of memory comes from the game's header. In games of more than 2 MB it is in front of the ROM at 0x200000 while bit 0 of the register at 0xA130F1 is set, or always if the game never uses that register. The serial chips are the X24C01 and those with two-wire addressing, up to 8 KB. How a game talks to its chip shows which one it is.

With `GAME=` the build also makes `genesis.z64`, the player with that game behind it, for those without such a menu. `tools/mkrom.py` does the same without a build.

A game can be a plain ROM (`.md`, `.bin`, `.gen`) or an `.smd` file, and at most 4 MB. For no game, a larger one or something else, the player shows a page that says so.

Start `genesis.z64` from a SummerCart64, or in an emulator. Controls: the stick or D-pad, A is C, B is B, Z, L or R is A, Start is Start. The second controller is the second player.

`make -C sound test` builds and runs the sound tests on a PC. They need no game and no console.

## How it works

- `m64k/` is a 68000 interpreter. `jit68/` translates the 68000's code to MIPS while the game runs, and falls back to the interpreter for what it can't translate.
- `z80/` is a Z80 interpreter for the second processor and `z80/z80jit.c` translates its code.
- `md.c` is the machine around them: memory map, the picture chip as far as the processors can tell, the timers of the sound chip, controllers and the order of a frame.
- `n64/picture.c` draws the picture: the RSP turns tiles into cells and the RDP copies them to the screen. `sound/` makes the sound of the YM2612 and the PSG on the RSP, from the frame's list of register writes, and `sound/ring.c` feeds the audio output.
- Hot code and data have fixed places in the cache. The order of the code is in `n64/code_order.ld`.

`sound/README.md` has the details of the sound.

## Keep a place and go back to it

Hold Z, R and Start for half a second. The game stops, and a panel opens over it:

- **Save here** keeps this moment. There is one place, so it replaces the one before.
- **Go back** goes to the kept place. The small picture shows where that is.
- **Continue**, or B, closes the panel.
- **Exit** goes to the menu, once a save of the game is on the SD card. Only on a SummerCart64.

If the game was started from Atomic64Menu on a SummerCart64, the place goes to the SD card, and the panel says "on the card". The menu's page of the game has "Continue" then, also after the console was off. Otherwise the place is gone when the console is off, and the panel says "until power off". The game's own saves are apart from it: going back doesn't change them.

`docs/development/place-file.md` of Atomic64Menu has the format of the file. When the meaning of something in the state changes, raise `LAYOUT` in `n64/keep.c`.

## What is missing

- Games of more than 4 MB, and bank switching.
- The 3D chip in the cartridge of Virtua Racing. The game runs, but without its track.
- Two three-button pads. No six-button pad, mouse or light gun.
- Saves of `.smd` files of more than 2 MB, with Atomic64Menu.
- QuackShot in its later version, whose cartridge is wired differently.
- Some games, such as Buck Rogers and NHL 96, have a battery that their header doesn't name. Atomic64Menu knows ten of them, and keeps their saves in versions after 1.4.0.
- Busy games leave out pictures. In the N64 emulator 5 of the 533 left out more than 30 percent: OutRunners, OutRun, Virtua Racing, Virtua Fighter 2 and Lotus Turbo Challenge.
- Some YM2612 features no tested game uses: the envelope shapes of registers 90 to 9E, the test registers, and timer A pressing keys of voice 3.
- The longest run with sound on a console was 116 seconds.
- On an Analogue 3D an earlier build stopped with an error a few seconds after the start. On an N64 the same file runs. The cause is not known.
- Sega CD and 32X are not supported.
- The comparison with a 68000 on a PC (Musashi) is not in this repository.

## Credits

| Project | Author | License | Used for |
|---|---|---|---|
| m64k in [N64-NEOGEO-mvs64](https://github.com/mike-r129/N64-NEOGEO-mvs64), commit `d11e3e1a823d9c8da760a5cbb4a36aace0eb6194` | Giovanni Bajo, changes by mike-r129 | MIT (`m64k/LICENSE`) | 68000 interpreter, changed here |
| [N64-Z80](https://github.com/mike-r129/N64-Z80), commit `db55991622bfba22ae04d7fa5e53fe006137f842` | mike-r129 | MIT (`z80/LICENSE`) | Z80 interpreter, changed where the Genesis differs (marked "CHANGED for the Genesis") |
| [z80](https://github.com/superzazu/z80) | Nicolas Allemand | MIT (`z80/reference/z80.LICENSE`) | reference core and cycle tables of the Z80 |
| [ares](https://github.com/ares-emulator/ares), commit `0aafd85789215e84e1e43415c07d4c88461b7899` | ares team, Near et al | ISC (`sound/sim/LICENSE-ares`) | `sound/sim/` follows its RSP pipeline model |
| [Firple](https://github.com/negset/Firple) Bold, 6.200 | negset, from Fira Code and IBM Plex Sans JP | SIL Open Font License 1.1 (`n64/LICENSE-Firple`) | the letters of the panel, `n64/letters.h`, drawn by `tools/letters.py` |
| [Reality Development Kit](https://github.com/n64brew/realitydevkit), commit `9f395229289d958aa879eb2206f86d0891c6b18e`, successor of [libdragon](https://github.com/DragonMinded/libdragon) | N64brew, Jennifer Taylor, Giovanni Bajo and others | Unlicense | everything that talks to the N64. Not in this repository |

[Nuked-OPN2](https://github.com/nukeykt/Nuked-OPN2) (LGPL-2.1-or-later) and [Genesis Plus GX](https://github.com/ekeeke/Genesis-Plus-GX) (non-commercial license) were used as references, as separate programs. None of their code is here.

## License

MIT, see [LICENSE](LICENSE), Copyright (c) 2026 kenbam. The parts in the table keep their own licenses.
