#!/usr/bin/env bash
# Build build/bb10_kexec with the BerryCore gcc-9.3.0 QNX toolchain (WSL Ubuntu).
# NOTE: CLAUDE.md had two typos (literal "\$TC" and PATH="TC/bin:PATH"); fixed here.
set -euo pipefail
TC="${TC:-/mnt/e/BerryCore/toolchain/extracted/gcc-9.3.0-berrycore}"
export QNX_PREBUILT="$TC"
export QNX_PREBUILT_GCCLIB="$TC/x86_64-linux/arm-blackberry-qnx8eabi/lib64/gcc/arm-blackberry-qnx8eabi/4.6.3"
export QNX_INC="$TC/include"
export QNX_TARGET="$TC"
export PATH="$TC/bin:$PATH"
export QNX_CC="$TC/bin/arm-blackberry-qnx8eabi-gcc-9.3.0"
[ -x "$QNX_CC" ] || { echo "ERROR: $QNX_CC not found (is /mnt/e mounted in WSL? set TC=...)"; exit 1; }
cd "$(dirname "$0")"
make clean >/dev/null
make kexec QNX_CC="$QNX_CC"
ls -l build/bb10_kexec

# publish into 03_SD_READY/boot_android/ (looked up next to / above this tree, or $SD_READY)
for d in "${SD_READY:-}" ./03_SD_READY ../03_SD_READY; do
  if [ -n "$d" ] && [ -d "$d/boot_android" ]; then
    cp -f build/bb10_kexec "$d/boot_android/bb10_kexec" && echo "copied -> $d/boot_android/bb10_kexec"; break
  fi
done
