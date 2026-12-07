/* bb10_kexec.c - QNX (BB10 10.3.3) -> Linux hot-loader for BlackBerry Passport.
 *
 * Flow:
 *   1. ThreadCtl(_NTO_TCTL_IO)  (needs root)
 *   2. disable MSM8974 watchdog
 *   3. locate boot_android/ on SD card (preferred) or eMMC shared storage
 *   4. load zImage / passport.dtb / ramdisk.img to fixed physical RAM
 *      (mapped PROT_NOCACHE, so nothing dirty is left in the QNX caches)
 *   5. patch /chosen linux,initrd-start/end in the DTB (own FDT code)
 *   6. build 1MB-section identity L1 table, copy trampoline, and from a kernel
 *      idle hook: park CPU1-3 in WFI, CPU0 jumps to the trampoline.
 *
 * Build: see Makefile (arm-unknown-nto-qnx8.0.0eabi-gcc -static).
 * WARNING: this overwrites live RAM that QNX may own. Run from a clean boot,
 * with nothing important open. Test with the debug cable / charger attached.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/stat.h>
#include <unistd.h>

#include "config.h"
#include "fdt_min.h"

extern const uint8_t tramp_start[];
extern const uint8_t tramp_end[];

static FILE *g_log;

static void logf_(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	if (g_log) {
		va_start(ap, fmt);
		vfprintf(g_log, fmt, ap);
		va_end(ap);
		fflush(g_log);
		fsync(fileno(g_log));
	}
}
#define LOG(...) logf_(__VA_ARGS__)

/* ---------------------------------------------------------------- mapping */

static void *map_phys(uint64_t pa, size_t len)
{
	void *p = mmap_device_memory(NULL, (len + 0xFFF) & ~(size_t)0xFFF,
				     PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, pa);
	return p == MAP_FAILED ? NULL : p;
}

/* Executable, uncached mapping of exactly 1MB at a 1MB-aligned VA. */
static void *map_phys_exec_1mb_aligned(uint64_t pa)
{
	static const uintptr_t hints[] = { 0x50000000u, 0x60000000u, 0x70000000u,
					   0x30000000u, 0x40000000u, 0x20000000u };
	unsigned i;

	for (i = 0; i < sizeof(hints) / sizeof(hints[0]); i++) {
		void *p = mmap64((void *)hints[i], MB1,
				 PROT_READ | PROT_WRITE | PROT_EXEC | PROT_NOCACHE,
				 MAP_SHARED | MAP_PHYS | MAP_FIXED, NOFD, pa);
		if (p != MAP_FAILED) {
			if (((uintptr_t)p & (MB1 - 1)) == 0)
				return p;
			munmap(p, MB1);
		}
	}
	return NULL;
}

/* ------------------------------------------------------------------ files */

static int file_size(const char *path, uint32_t *size)
{
	struct stat st;
	if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0)
		return -1;
	*size = (uint32_t)st.st_size;
	return 0;
}

/* Read 'path' into physical memory at 'pa' (at most 'max' bytes). */
static int load_to_phys(const char *path, uint32_t pa, uint32_t max,
			uint32_t *out_size)
{
	uint32_t size, done = 0;
	uint8_t *dst;
	int fd;

	if (file_size(path, &size) != 0) {
		LOG("ERR: cannot stat %s (%s)\n", path, strerror(errno));
		return -1;
	}
	if (size > max) {
		LOG("ERR: %s is %u bytes, limit %u\n", path, size, max);
		return -1;
	}
	dst = (uint8_t *)map_phys(pa, size);
	if (!dst) {
		LOG("ERR: map phys 0x%08x (%u bytes) failed: %s\n", pa, size, strerror(errno));
		return -1;
	}
	fd = open(path, O_RDONLY);
	if (fd < 0) {
		LOG("ERR: open %s: %s\n", path, strerror(errno));
		return -1;
	}
	while (done < size) {
		uint32_t chunk = size - done;
		ssize_t n;
		if (chunk > 0x100000) chunk = 0x100000;
		n = read(fd, dst + done, chunk);
		if (n <= 0) {
			LOG("ERR: read %s at %u: %s\n", path, done, strerror(errno));
			close(fd);
			return -1;
		}
		done += (uint32_t)n;
	}
	close(fd);
	LOG("OK : %-12s -> phys 0x%08x  (%u bytes)\n", path, pa, size);
	*out_size = size;
	return 0;
}

static const char *pick_boot_dir(void)
{
	static const char *dirs[] = { BOOT_DIR_SD, BOOT_DIR_EMMC };
	static const char *need[] = { "zImage", "passport.dtb", "ramdisk.img" };
	unsigned d, f;
	char path[256];

	for (d = 0; d < 2; d++) {
		int ok = 1;
		for (f = 0; f < 3; f++) {
			uint32_t sz;
			snprintf(path, sizeof(path), "%s%s", dirs[d], need[f]);
			if (file_size(path, &sz) != 0) { ok = 0; break; }
		}
		if (ok) return dirs[d];
	}
	return NULL;
}

/* -------------------------------------------------------------- idle hook */

static volatile uint32_t g_go, g_parked;
static uint32_t g_ttb, g_entry, g_dtb;
static void (*g_tramp)(uint32_t, uint32_t, uint32_t);

/* Runs in kernel (privileged) context on every idle CPU. */
static void idle_hook(uint32_t *state, struct syspage_entry *sp,
		      struct _idle_hook *h)
{
	uint32_t cpu;
	(void)state; (void)sp; (void)h;

	if (!g_go)
		return;
	__asm__ volatile("mrc p15, 0, %0, c0, c0, 5" : "=r"(cpu));
	cpu &= 3;
	if (cpu != 0) {
		__sync_fetch_and_add(&g_parked, 1);
		for (;;)
			__asm__ volatile("cpsid aif\n\twfi" ::: "memory");
	}
	/* CPU0: give the other cores a bounded window to park */
	{
		volatile uint32_t spin;
		for (spin = 0; spin < 20000000u && g_parked < 3; spin++)
			;
	}
	g_tramp(g_ttb, g_entry, g_dtb);
	for (;;) ; /* not reached */
}

/* ------------------------------------------------------------------- main */

int main(void)
{
	const char *dir;
	char path[256];
	uint32_t zsize = 0, dsize = 0, rsize = 0;
	volatile uint32_t *wdt;
	uint32_t *ttb;
	uint8_t *tva, *dtb;
	size_t tlen = (size_t)(tramp_end - tramp_start);

	if (ThreadCtl(_NTO_TCTL_IO, 0) == -1) {
		fprintf(stderr, "ThreadCtl(_NTO_TCTL_IO) failed (%s). Run as root.\n",
			strerror(errno));
		return 1;
	}

	dir = pick_boot_dir();
	if (!dir) {
		fprintf(stderr, "No boot_android/ with zImage+passport.dtb+ramdisk.img on SD or eMMC\n");
		return 2;
	}
	snprintf(path, sizeof(path), "%skexec_log.txt", dir);
	g_log = fopen(path, "w");
	LOG("bb10_kexec: using %s\n", dir);

	/* 1. Disable watchdog */
	wdt = (volatile uint32_t *)map_phys(WDT_BASE, 0x1000);
	if (!wdt) { LOG("ERR: map WDT failed\n"); return 3; }
	wdt[WDT_EN_OFF / 4] = 0;
	LOG("OK : WDT @0x%08x EN=0\n", (unsigned)WDT_BASE);

	/* 2. Load images */
	snprintf(path, sizeof(path), "%szImage", dir);
	if (load_to_phys(path, ZIMAGE_ADDR, ZIMAGE_MAX, &zsize)) return 4;
	snprintf(path, sizeof(path), "%spassport.dtb", dir);
	if (load_to_phys(path, DTB_ADDR, DTB_MAX - 0x1000, &dsize)) return 4;
	snprintf(path, sizeof(path), "%sramdisk.img", dir);
	if (load_to_phys(path, RAMDISK_ADDR, RAMDISK_MAX, &rsize)) return 4;

	/* 3. Patch /chosen in the DTB that now sits in RAM */
	dtb = (uint8_t *)map_phys(DTB_ADDR, DTB_MAX);
	if (!dtb) { LOG("ERR: remap DTB\n"); return 5; }
	if (fdt_check(dtb, DTB_MAX - 0x1000)) { LOG("ERR: passport.dtb is not a valid FDT\n"); return 5; }
	if (fdt_chosen_set_addr(dtb, "linux,initrd-start", RAMDISK_ADDR, 1) ||
	    fdt_chosen_set_addr(dtb, "linux,initrd-end", (uint64_t)RAMDISK_ADDR + rsize, 1)) {
		LOG("ERR: could not patch /chosen initrd properties\n");
		return 5;
	}
	LOG("OK : initrd 0x%08x-0x%08x written to /chosen, dtb now %u bytes\n",
	    (unsigned)RAMDISK_ADDR, (unsigned)RAMDISK_ADDR + rsize,
	    (unsigned)fdt_rd32(dtb + H_TOTALSIZE));

	/* 4. Trampoline + identity page table */
	if (tlen > MB1) { LOG("ERR: trampoline too large\n"); return 6; }
	tva = (uint8_t *)map_phys_exec_1mb_aligned(TRAMPOLINE_ADDR);
	ttb = (uint32_t *)map_phys(TTB_ADDR, 0x4000);
	if (!tva || !ttb) { LOG("ERR: map trampoline/TTB failed\n"); return 6; }
	memcpy(tva, tramp_start, tlen);

	if ((TTB_ADDR & 0x3FFFu) || (TRAMPOLINE_ADDR & (MB1 - 1))) {
		LOG("ERR: TTB must be 16KB aligned and trampoline 1MB aligned\n");
		return 6;
	}
	memset(ttb, 0, 0x4000);
	/* section, AP=11, domain 0, strongly-ordered: no cache side effects */
	ttb[(uintptr_t)tva >> 20] = (TRAMPOLINE_ADDR & 0xFFF00000u) | 0xC02u; /* VA_t alias */
	ttb[TRAMPOLINE_ADDR >> 20] = (TRAMPOLINE_ADDR & 0xFFF00000u) | 0xC02u; /* identity   */
	LOG("OK : trampoline %u bytes @phys 0x%08x (VA %p), TTB @phys 0x%08x\n",
	    (unsigned)tlen, (unsigned)TRAMPOLINE_ADDR, (void *)tva, (unsigned)TTB_ADDR);

	g_tramp = (void (*)(uint32_t, uint32_t, uint32_t))(void *)tva;
	g_ttb = TTB_ADDR;
	g_entry = ZIMAGE_ADDR;
	g_dtb = DTB_ADDR;

	/* 5. Arm: hook runs in kernel mode when a CPU goes idle */
	if (InterruptHookIdle2(idle_hook, 0) == -1) {
		LOG("ERR: InterruptHookIdle2 failed: %s\n", strerror(errno));
		return 7;
	}
	LOG("OK : idle hook installed - jumping to Linux...\n");
	g_go = 1;
	for (;;)
		sleep(1);
	return 0;
}
