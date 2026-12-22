#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p out
aarch64-linux-gnu-gcc -O2 -Wall -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie -no-pie -nostdlib -mgeneral-regs-only -mstrict-align -ffixed-x18 -Wl,--build-id=none -Wl,-T,h6vid53.ld h6vid53.c -o out/v.elf
aarch64-linux-gnu-objcopy -O binary out/v.elf out/H6VID53.BIN
python3 - <<'PY'
from PIL import Image
r,g,b=Image.open('splash.png').convert('RGB').split()
x=Image.new('L',r.size,255)
Image.merge('RGBA',(b,g,r,x)).tobytes()
open('out/SPLASH53.RAW','wb').write(Image.merge('RGBA',(b,g,r,x)).tobytes())
PY
mkimage -A arm64 -O linux -T script -C none -n 'R59 H6 boot' -d boot-r59.cmd out/boot.scr
cp out/boot.scr out/boot.scr.uimg
