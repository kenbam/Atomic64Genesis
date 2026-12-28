#!/bin/sh
# Builds the three programs of the job and writes them to rsp/rsp.c, with the constants: compiles, assembles and puts the
# instructions into an order with fewer waits.
# TOOLCHAIN: prefix of the MIPS tools. INCLUDE: folder with the RDK's rsp.inc. ROUNDS: how hard schedule.cpp tries.
# The programs stand behind the first 0x228 bytes, which belong to the program for the picture.
set -e
cd "$(dirname "$0")/.."
out=${OUT:-build}; mkdir -p "$out"
as="-mabi=32 -Wa,--fatal-warnings -I$INCLUDE -nostartfiles -Wl,-Tdata=0x04000000 -Wl,-e_start"
# No constants or variables in memory, no multiplication, division or branch-likely. The three registers are decode.c's.
cc="-march=mips2 -mabi=32 -Os -Wall -G0 -mno-abicalls -fno-pic -ffreestanding -fno-builtin -fno-jump-tables -mno-branch-likely
    -fno-delete-null-pointer-checks --param=min-pagesize=0 -fno-tree-scev-cprop -ffixed-22 -ffixed-23 -ffixed-30"
c++ -O2 -w -o "$out/schedule" tools/schedule.cpp sim/rsp.cpp
text() {        # NAME START FILES...: links and orders a program from START on
    name=$1; start=$2; shift 2
    "${TOOLCHAIN}gcc" $as -Wl,-Ttext=0x04002$start -o "$out/$name.elf" "$@"
    "${TOOLCHAIN}objcopy" -O binary -j .text "$out/$name.elf" "$out/only.bin"
    if "${TOOLCHAIN}objdump" -h "$out/$name.elf" | grep -q " \.rodata\| \.sdata\| \.bss"; then echo "$name: has data"; exit 1; fi
    if "${TOOLCHAIN}objdump" -d "$out/$name.elf" | grep -w "mult\|multu\|div\|divu\|mflo\|mfhi\|[ls]w[lr]\|t[a-z]*q"; then echo "$name: has instructions that the RSP lacks"; exit 1; fi
    [ $(($(wc -c < "$out/only.bin") + 0x$start)) -le 4096 ] || echo "$name is too long by $(($(wc -c < "$out/only.bin") + 0x$start - 4096)) bytes"
    { head -c $((0x$start)) /dev/zero; cat "$out/only.bin"; head -c 8192 /dev/zero; } > "$out/long.bin"; head -c 8192 "$out/long.bin" > "$out/$name.plain.bin"
}
text loader ff0 -march=mips1 rsp/loader.S
"${TOOLCHAIN}gcc" $cc -fno-guess-branch-probability -fno-move-loop-invariants -fno-thread-jumps -fno-optimize-sibling-calls -S -o "$out/samples.s" rsp/samples.c; "${TOOLCHAIN}gcc" $cc -fno-move-loop-invariants -S -o "$out/decode.s" rsp/decode.c
# part() never returns, so it needs no registers saved. A save behind a jump makes room for the instruction before the jump.
python3 - "$out/samples.s" "$out/decode.s" <<'PY'
import re, sys
for name in sys.argv[1:]:
    lines = open(name).read().split('\n')
    at = lines.index('part:')
    while '.end\tpart' not in lines[at]:
        if re.match(r'\tsw\t\$(1[6-9]|2[0-3]|31),\d+\(\$sp\)$', lines[at]):
            if re.match(r'\tjal\t', lines[at - 1]):
                assert re.match(r'\t(li|addiu|move|sw)\t', lines[at - 2])
                lines[at - 2:at + 1] = [lines[at - 1], lines[at - 2]]
            else: del lines[at]; at -= 1
        at += 1
    open(name, 'w').write('\n'.join(lines))
PY
text samples 228 -march=mips2 -DFIRST rsp/part.S "$out/samples.s"
text decode 228 -march=mips2 rsp/part.S "$out/decode.s"
text fm 228 -march=mips1 rsp/fm.S
for name in samples decode fm; do
    anchors="228 1000"; [ $name != samples ] || anchors="228 240 1000"
    echo $name; FAR=1 "$out/schedule" "$out/$name.plain.bin" "$out/$name.text.bin" "${ROUNDS:-300}" $anchors
    [ -z "$(tail -c +4081 "$out/$name.text.bin" | head -c 16 | tr -d '\0')" ] || { echo "$name is too long"; exit 1; }
done
"${TOOLCHAIN}objcopy" -O binary -j .data "$out/fm.elf" "$out/fm.data.bin"
"${TOOLCHAIN}gcc" $cc -c -o "$out/tables.o" rsp/tables.c; "${TOOLCHAIN}objcopy" -O binary -j .rodata "$out/tables.o" "$out/tables.bin"
python3 - "$out" <<'PY'
import struct, sys
read = lambda name: open(f'{sys.argv[1]}/{name}.bin', 'rb').read()
f = open('rsp/rsp.c', 'w', newline='\n')
f.write('// Made by rsp/build.sh. Do not edit.\n#include "../sound.h"\n')
def write(name, b):
    w = struct.unpack(f'>{len(b) // 4}I', b)
    f.write(f'\nconst uint32_t {name}[{len(w)}] = {{\n')
    for i in range(0, len(w), 8): f.write('    ' + ' '.join(f'0x{x:08x},' for x in w[i:i + 8]) + '\n')
    f.write('};\n')
write('sound_code', b''.join(read(n + '.text')[0x228:0xFF0] for n in ('samples', 'decode', 'fm')))
write('sound_loader', read('loader.plain')[0xFF0:0x1000])
data, tables = read('fm.data').ljust(0x940, b'\0'), read('tables')
write('sound_constants', data[0x250:0x280]); write('sound_patterns', data[0x900:0x940])
write('sound_tables', tables[:0x120]); write('sound_volume', tables[0x120:0x140]); write('sound_pairs', tables[0x140:0x1D0])
PY
