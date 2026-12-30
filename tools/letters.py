#!/usr/bin/env python3
"""Draws the letters of the panel into n64/letters.h: letters.py Firple-Bold.ttf. Needs ImageMagick. Only for a change of the letters."""
import os
import subprocess
import sys

HERE = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
FONT = os.path.abspath(sys.argv[1]).replace(os.sep, '/')
SIZES = {'large': 17, 'small': 11}
FROM, TO = 32, 127
out = ['/* Made by tools/letters.py from Firple Bold. Four bits for each pixel, the left one in the high half */']
for name, size in SIZES.items():
    def magick(*args):
        return subprocess.run(['magick', '-density', '72', '-background', 'black', '-fill', 'white', '-font', FONT, '-pointsize', str(size), *args], stdout=subprocess.PIPE, check=True).stdout
    step = round(int(magick('label:' + 'M' * 20, '-format', '%w', 'info:')) / 20)      # all are equally wide
    wide, high, base = (step + 3) & ~1, size + 5, size
    bits, places = [], []
    for code in range(FROM, TO):
        text = {'\\': '\\\\', '%': '%%'}.get(chr(code), chr(code))
        page = bytes(wide * high) if code == 32 else magick('-size', f'{wide}x{high}', 'xc:black', '-annotate', f'+1+{base}', text, '-colorspace', 'gray', '-depth', '8', 'gray:-')
        rows = [y for y in range(high) if any(v > 8 for v in page[y * wide:(y + 1) * wide])] or [0]
        first, n = rows[0], rows[-1] + 1 - rows[0]
        places.append((len(bits), first, n))
        dots = [min(v + 8 >> 4, 15) for v in page[first * wide:(first + n) * wide]]
        bits += [a << 4 | b for a, b in zip(dots[::2], dots[1::2])]
    out.append(f'static const uint8_t {name}_bits[] = {{{",".join(map(str, bits))}}};')
    out.append(f'static const letters_t {name} = {{{name}_bits, {wide}, {step}, {{{",".join("{%d,%d,%d}" % p for p in places)}}}}};')
with open(os.path.join(HERE, 'n64', 'letters.h'), 'w', newline='\n') as f:
    f.write('\n'.join(out) + '\n')
