"""mkrom.py PLAYER.z64 GAME.md OUT.z64: puts a game behind the player.

The game is a Genesis ROM in the normal byte order (the file has "SEGA" at 0x100), at most 2 MB.
The file gets the player, then at 0x200000 a header and the state of the machine at power on,
and at 0x300000 the game. The state needs only the first words of the game: the stack and the start."""
import struct, sys

MAGIC = b'GENP'
STATE_WORDS = 128
STATE_SIZE = 0x22300            # md.h: START_SIZE
PLAYER_MAX = 0x200000


def power_on_state(game):
    w = [0] * STATE_WORDS
    w[0] = 0x4D445354           # "MDST"
    w[4 + 15], w[20] = struct.unpack_from('>II', game)      # stack pointer and start address
    w[21] = 0x2700              # status register
    w[100] = 0xA0               # version register: overseas, NTSC
    return struct.pack('>%dI' % STATE_WORDS, *w).ljust(STATE_SIZE, b'\0')


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    player = open(sys.argv[1], 'rb').read()
    game = open(sys.argv[2], 'rb').read()
    if len(player) > PLAYER_MAX:
        sys.exit('the player is larger than 2 MB')
    if len(game) > 0x200000:
        sys.exit('the game is larger than 2 MB')
    if len(game) < 0x200 or b'SEGA' not in game[0x100:0x108]:
        sys.exit('not a Genesis ROM in the normal byte order (no "SEGA" at 0x100)')
    data = bytearray(player.ljust(PLAYER_MAX, b'\0'))
    data += MAGIC + struct.pack('>IIII', 1, STATE_SIZE, 0, len(game)) + bytes(12)
    data += power_on_state(game)
    data = data.ljust(0x300000, b'\0') + game
    data = data.ljust((len(data) + 0xFFFF) & ~0xFFFF, b'\0')
    open(sys.argv[3], 'wb').write(data)


main()
