#!/bin/bash
# usage: run.sh <trampoline.S> <include-dir> [extra -D flags]
set -e
CC=arm-linux-gnueabihf-gcc; OC=arm-linux-gnueabihf-objcopy
TR=$1; INC=$2; shift 2
D="-DIMG=0x30008 -DRDSZ=0x40000 -DSTAGING_ADDR=0x08000000 -DGICD_BASE=0x1E001000 $@"
cd "$(dirname "$0")"
$CC -march=armv7-a -mfloat-abi=soft -nostdlib -I$INC $D -static -Ttext=0x8000 -Wl,--build-id=none -Wl,--no-dynamic-linker -o kernel.elf stub_kernel.S
$OC -O binary kernel.elf kernel.bin
$CC -march=armv7-a -mfloat-abi=soft -nostdlib -ffreestanding -O1 -I$INC $D -T link.ld -o harness.elf start.S harness.c $TR
QEMU_AUDIO_DRV=none timeout 20 qemu-system-arm -M realview-pb-a8 -m 256M -display none -audio none -serial stdio -monitor none -kernel harness.elf 2>&1 | grep -v "^\(ALSA\|alsa\|\[\)" | tr -d '\r' | head -20 || true
