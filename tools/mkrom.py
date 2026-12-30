"""mkrom.py PLAYER.z64 GAME OUT.z64: the player with a game behind it, for those who don't use a menu that does this.

The game is a plain Genesis ROM (.md, .bin, .gen) or an .smd file, at most 4 MB."""
import sys

AT, MOST = 0x200000, 0x400000

if len(sys.argv) != 4:
    sys.exit(__doc__)
player, game = (open(name, 'rb').read() for name in sys.argv[1:3])
if len(player) > AT - 16:
    sys.exit('the player is larger than 2 MB')
if len(game) - (512 if len(game) % 1024 == 512 else 0) > MOST:
    sys.exit('the game is larger than 4 MB')
# Right below the game: how large it is. The header of some games says less
note = b'GSIZ' + len(game).to_bytes(4, 'big') + bytes(8)
data = player.ljust(AT - len(note), b'\0') + note + game
open(sys.argv[3], 'wb').write(data.ljust(AT + max(len(game), 0x200000) + 0x10000, b'\0'))
