# BlackBerry Passport kexec toolchain
QNX_CC   ?= arm-blackberry-qnx8eabi-gcc-9.3.0
LINUX_CC ?= arm-linux-gnueabihf-gcc
HOST_CC  ?= $(LINUX_CC)
CFLAGS_C = -std=gnu99 -O2 -Wall -Wextra -static
ARCH     = -march=armv7-a -marm -mfloat-abi=soft
ARCH_LNX = -march=armv7-a -mfpu=vfpv3-d16 -marm

.PHONY: all kexec tools check pack clean test verify-qnx sim dtb
all: kexec tools

# --- real build with the BB10 NDK (QNX 8.0 EABI) toolchain ---
# Real QNX build. No stub headers are used here. Needs the BB10 NDK on PATH
# (source bbndk-env.sh) or QNX_CC=/path/to/arm-blackberry-qnx8eabi-gcc-9.3.0
kexec: build/bb10_kexec
build/bb10_kexec: src/bb10_kexec.c src/trampoline.S src/config.h src/fdt_min.h
	@command -v $(QNX_CC) >/dev/null || { echo "ERROR: $(QNX_CC) not found. Install the BB10 NDK (see Dockerfile) and source bbndk-env.sh"; exit 1; }
	@mkdir -p build
	$(QNX_CC) $(CFLAGS_C) $(ARCH) -Isrc -o $@ src/bb10_kexec.c src/trampoline.S
	@$(MAKE) --no-print-directory verify-qnx

verify-qnx:
	@file build/bb10_kexec; file build/bb10_kexec | grep -q "ARM" || { echo "not an ARM ELF"; exit 1; }
	@readelf -h build/bb10_kexec | grep -E "OS/ABI|Machine" || true

test:
	gcc -std=gnu99 -Wall -Wextra -Isrc tools/test_fdt.c -o build/test_fdt && build/test_fdt

tools: build/mount_loop_boot
build/mount_loop_boot: tools/mount_loop_boot.c
	@mkdir -p build
	$(LINUX_CC) $(CFLAGS_C) $(ARCH_LNX) -o $@ $<

# --- syntax / assembly check that works without the QNX SDK (uses stub headers) ---
check:
	@mkdir -p build
	$(HOST_CC) -std=gnu99 -Wall -Wextra $(ARCH_LNX) -Itools/qnx_stub -Isrc -fsyntax-only src/bb10_kexec.c
	$(HOST_CC) $(ARCH) -Isrc -c src/trampoline.S -o build/trampoline_check.o
	$(HOST_CC) -std=gnu99 -Wall -Wextra $(ARCH_LNX) -fsyntax-only tools/mount_loop_boot.c
	$(MAKE) --no-print-directory test
	python3 -m py_compile tools/pack_sd_boot.py
	@echo "CHECK OK"

pack: build/mount_loop_boot
	python3 tools/pack_sd_boot.py

clean:
	rm -rf build/*

# QEMU (realview-pb-a8) check of trampoline.S: MMU/cache hand-off + staging relocation
sim:
	tests/run.sh ../src/trampoline.S ../src

# usage: make dtb IN=passport.dtb OUT=passport_patched.dtb
dtb:
	python3 tools/patch_dtb.py $(IN) -o $(OUT)
