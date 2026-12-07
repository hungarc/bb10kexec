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
 *      timer-IRQ ISR (InterruptAttach) on CPU0. CPU1-3 are parked beforehand by three
 *      SCHED_FIFO-255 threads pinned with _NTO_TCTL_RUNMASK (the timer IRQ only fires
 *      on CPU0, so the ISR cannot park them).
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
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/stat.h>
#include <sys/syspage.h>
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
	munmap(dst, (size + 0xFFF) & ~(size_t)0xFFF);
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

/* ------------------------------------------------------------ timer ISR hook
 * InterruptHookIdle2() returns EBUSY on BB10 (its power manager owns the one
 * idle slot), so we attach to the system-timer IRQ instead. InterruptAttach()
 * handlers run in privileged mode, in this process's address space, with the
 * IRQ masked - so g_tramp (a VA of ours) is directly callable from here.
 * Everything touched below must be static data / locked memory: no libc, no
 * printf, no malloc inside the ISR. */

static volatile uint32_t g_go, g_ready, g_parked, g_tfail, g_abort, g_seen, g_fire, g_fired;
static uint32_t g_ttb, g_entry, g_dtb;
static void (*g_tramp)(uint32_t, uint32_t, uint32_t);

/* Runs on CPU0 only (IRQ 48 is not delivered elsewhere). Jumps once CPU1-3 are parked. */
static const struct sigevent *isr_hook(void *area, int id)
{
	uint32_t cpu;
	(void)area; (void)id;

	__asm__ volatile("mrc p15, 0, %0, c0, c0, 5" : "=r"(cpu));
	cpu &= 3;
	__sync_fetch_and_or(&g_seen, 1u << cpu);   /* survey (informational) */
	if (!g_fire || cpu != 0 || g_parked < 3)
		return NULL;
	if (__sync_lock_test_and_set(&g_fired, 1)) /* only one jump */
		return NULL;
	/* trampoline.S: clean caches, MMU off, GICD off (0xF9000000), relocate, boot */
	g_tramp(g_ttb, g_entry, g_dtb);
	for (;;) ;                                 /* not reached */
	return NULL;
}

/* One per secondary core: pinned, SCHED_FIFO max, IO privity; on g_go masks
 * IRQs and sleeps in wfi forever. */
static void *park_thread(void *arg)
{
	uintptr_t mask = (uintptr_t)arg;
	struct sched_param sp;

	if (ThreadCtl(_NTO_TCTL_IO, 0) == -1 ||
	    ThreadCtl(_NTO_TCTL_RUNMASK, (void *)mask) == -1) {
		__sync_fetch_and_add(&g_tfail, 1);
		return NULL;
	}
	memset(&sp, 0, sizeof(sp));
	sp.sched_priority = sched_get_priority_max(SCHED_FIFO);
	if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0) {
		__sync_fetch_and_add(&g_tfail, 1);
		return NULL;
	}
	usleep(2000);                              /* let the scheduler migrate us */
	__sync_fetch_and_add(&g_ready, 1);
	while (!g_go) {
		if (g_abort)
			return NULL;
		usleep(1000);
	}
	InterruptDisable();
	__asm__ volatile("cpsid aif" ::: "memory");
	__sync_fetch_and_add(&g_parked, 1);
	for (;;)
		__asm__ volatile("dsb\n\twfi" ::: "memory");
	return NULL;
}

/* ------------------------------------------------------------------- main */

int main(int argc, char **argv)
{
	int survey_only = (argc > 1 && strcmp(argv[1], "-s") == 0);
	int iid, t, i;
	pthread_t th[3];
	const char *dir;
	char path[256];
	uint32_t zsize = 0, dsize = 0, rsize = 0;  /* sizes of staged images */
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
	{
		/* NOTE: the GIC distributor must NOT be touched here - QNX still needs
		 * IRQs for the SD/eMMC reads below. trampoline.S quiesces it. */
		volatile uint32_t *mpm2 = (volatile uint32_t *)map_phys(MPM2_WDT_BASE, 0x1000);
		if (mpm2) { mpm2[0x08 / 4] = 0; LOG("OK : MPM2 WDT disabled\n"); }
	}
	LOG("OK : WDT @0x%08x EN=0\n", (unsigned)WDT_BASE);

	/* 2. Load images into the STAGING area only (live QNX RAM stays untouched) */
	snprintf(path, sizeof(path), "%szImage", dir);
	if (load_to_phys(path, STAGE_ZIMAGE, ZIMAGE_MAX, &zsize)) return 4;
	snprintf(path, sizeof(path), "%spassport.dtb", dir);
	if (load_to_phys(path, STAGE_DTB, DTB_MAX - 0x1000, &dsize)) return 4;
	snprintf(path, sizeof(path), "%sramdisk.img", dir);
	if (load_to_phys(path, STAGE_RAMDISK, RAMDISK_MAX, &rsize)) return 4;
	{
		volatile uint8_t *z = (volatile uint8_t *)map_phys(STAGE_ZIMAGE, 0x1000);
		uint32_t magic = z ? (uint32_t)z[0x24] | (uint32_t)z[0x25] << 8 |
				 (uint32_t)z[0x26] << 16 | (uint32_t)z[0x27] << 24 : 0;
		if (magic != 0x016F2818u) { LOG("ERR: zImage magic 0x%08x != 0x016f2818\n", magic); return 4; }
	}

	/* 3. Patch /chosen in the staged DTB; initrd props point at the FINAL address */
	dtb = (uint8_t *)map_phys(STAGE_DTB, DTB_MAX);
	if (!dtb) { LOG("ERR: remap DTB\n"); return 5; }
	if (fdt_check(dtb, DTB_MAX - 0x1000)) { LOG("ERR: passport.dtb is not a valid FDT\n"); return 5; }
	if (fdt_chosen_set_addr(dtb, "linux,initrd-start", RAMDISK_ADDR, 1) ||
	    fdt_chosen_set_addr(dtb, "linux,initrd-end", (uint64_t)RAMDISK_ADDR + rsize, 1)) {
		LOG("ERR: could not patch /chosen initrd properties\n");
		return 5;
	}
	dsize = fdt_rd32(dtb + H_TOTALSIZE);
	LOG("OK : initrd 0x%08x-0x%08x written to /chosen, dtb now %u bytes\n",
	    (unsigned)RAMDISK_ADDR, (unsigned)RAMDISK_ADDR + rsize, (unsigned)dsize);

	/* 4. Trampoline + identity page table */
	if (tlen > MB1) { LOG("ERR: trampoline too large\n"); return 6; }
	tva = (uint8_t *)map_phys_exec_1mb_aligned(TRAMPOLINE_ADDR);
	ttb = (uint32_t *)map_phys(TTB_ADDR, 0x4000);
	if (!tva || !ttb) { LOG("ERR: map trampoline/TTB failed\n"); return 6; }
	if (tlen >= RELOC_TBL_OFF) { LOG("ERR: trampoline overlaps reloc table\n"); return 6; }
	memcpy(tva, tramp_start, tlen);
	{
		/* {src,dst,len} x3 + terminator; len rounded up to 16 (reloc_loop step) */
		volatile uint32_t *rt = (volatile uint32_t *)(tva + RELOC_TBL_OFF);
		rt[0] = STAGE_ZIMAGE;  rt[1] = ZIMAGE_ADDR;  rt[2] = (zsize + 15u) & ~15u;
		rt[3] = STAGE_DTB;     rt[4] = DTB_ADDR;     rt[5] = (dsize + 15u) & ~15u;
		rt[6] = STAGE_RAMDISK; rt[7] = RAMDISK_ADDR; rt[8] = (rsize + 15u) & ~15u;
		rt[9] = rt[10] = rt[11] = 0;
		LOG("OK : reloc table: zImage %u, dtb %u, ramdisk %u bytes\n", zsize, dsize, rsize);
	}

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

	/* 5. Arm: attach to the system timer IRQ (kernel-mode ISR) */
	if (mlockall(MCL_CURRENT | MCL_FUTURE) == -1)
		LOG("WARN: mlockall failed: %s\n", strerror(errno));
	{
		int irq = (int)SYSPAGE_ENTRY(qtime)->intr;
		g_go = 0;
		iid = InterruptAttach(irq, isr_hook, NULL, 0, 0);
		if (iid == -1) {
			LOG("ERR: InterruptAttach(irq %d) failed: %s\n", irq, strerror(errno));
			return 7;
		}
		LOG("OK : ISR attached to timer irq %d (id %d)\n", irq, iid);
	}
	/* the ISR must be handled by CPU0: pin the main thread there too */
	if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)0x1) == -1)
		LOG("WARN: RUNMASK(main) failed: %s\n", strerror(errno));
	for (t = 0; t < 10 && !(g_seen & 1u); t++)
		usleep(100000);
	LOG("%s: timer ISR seen on CPU mask 0x%x (only CPU0 is needed now)\n",
	    (g_seen & 1u) ? "OK " : "ERR", (unsigned)g_seen);
	if (!(g_seen & 1u) || survey_only) {
		InterruptDetach(iid);
		if (survey_only) LOG("OK : -s survey only, nothing was changed\n");
		return (g_seen & 1u) ? 0 : 8;
	}

	/* 6. start the three parking threads (they idle until g_go) */
	for (i = 0; i < 3; i++) {
		if (pthread_create(&th[i], NULL, park_thread, (void *)(uintptr_t)(2u << i)) != 0) {
			LOG("ERR: pthread_create(CPU%d): %s\n", i + 1, strerror(errno));
			g_abort = 1; InterruptDetach(iid); return 9;
		}
	}
	for (t = 0; t < 300 && g_ready < 3 && !g_tfail; t++)
		usleep(10000);
	if (g_ready != 3) {
		LOG("ERR: park threads not ready (ready=%u fail=%u) - aborting, nothing parked\n",
		    (unsigned)g_ready, (unsigned)g_tfail);
		g_abort = 1; InterruptDetach(iid); return 9;
	}
	LOG("OK : 3 park threads ready (RUNMASK 0x2/0x4/0x8, SCHED_FIFO %d)\n",
	    sched_get_priority_max(SCHED_FIFO));

	/* 7. park CPU1-3, confirm, then let the CPU0 ISR jump */
	LOG("OK : parking CPU1-3 now (if the log stops here, QNX died while parking)\n");
	g_go = 1;
	for (t = 0; t < 200 && g_parked < 3; t++)
		usleep(10000);
	if (g_parked < 3) {
		LOG("ERR: only %u/3 secondary CPUs parked - NOT jumping, reboot the phone\n",
		    (unsigned)g_parked);
		return 10;
	}
	LOG("OK : CPU1-3 parked (g_parked=3) - arming jump on next CPU0 timer tick\n");
	g_fire = 1;
	for (;;)
		sleep(1);
	return 0;
}
