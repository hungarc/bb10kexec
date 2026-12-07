/* mount_loop_boot.c - runs inside the Android ramdisk (/sbin) before init.
 * Static ARMv7 Linux binary. Looks for loop-image rootfs parts on the SD card
 * (/dev/block/mmcblk1p1), falls back to eMMC userdata, attaches
 * system/userdata/cache images to loop0..2 and mounts them.
 * Log: boot_log.txt inside the boot_android directory that was used.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/loop.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <unistd.h>

#define SD_DEV    "/dev/block/mmcblk1p1"
#define EMMC_DEV  "/dev/block/platform/msm_sdcc.1/by-name/userdata"
#define SD_MNT    "/mnt/sd"
#define EMMC_MNT  "/mnt/emmc"
#define SD_DIR    SD_MNT "/boot_android"
#define EMMC_DIR  EMMC_MNT "/media/0/boot_android"

static char logbuf[32768];
static size_t loglen;

static void L(const char *fmt, ...)
{
	va_list ap;
	char line[512];
	int n;

	va_start(ap, fmt);
	n = vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	if (n < 0) return;
	if ((size_t)n >= sizeof(line)) n = sizeof(line) - 1;
	if (loglen + (size_t)n < sizeof(logbuf)) {
		memcpy(logbuf + loglen, line, (size_t)n);
		loglen += (size_t)n;
	}
	{
		int k = open("/dev/kmsg", O_WRONLY);
		if (k >= 0) { (void)!write(k, line, (size_t)n); close(k); }
	}
}

static void flush_log(const char *dir)
{
	char p[256];
	int fd;
	snprintf(p, sizeof(p), "%s/boot_log.txt", dir ? dir : "/");
	fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 && dir) fd = open("/boot_log.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0) { (void)!write(fd, logbuf, loglen); fsync(fd); close(fd); }
}

static int exists(const char *p) { struct stat st; return stat(p, &st) == 0; }

static int try_mount(const char *dev, const char *mnt, const char *types, unsigned long fl)
{
	char t[64], *s, *save = NULL;
	mkdir(mnt, 0755);
	snprintf(t, sizeof(t), "%s", types);
	for (s = strtok_r(t, ",", &save); s; s = strtok_r(NULL, ",", &save)) {
		if (mount(dev, mnt, s, fl, "") == 0) {
			L("mount %s -> %s (%s) OK\n", dev, mnt, s);
			return 0;
		}
		L("mount %s as %s failed: %s\n", dev, s, strerror(errno));
	}
	return -1;
}

static int loop_attach(int idx, const char *img)
{
	char node[64];
	int lfd, ffd;

	snprintf(node, sizeof(node), "/dev/block/loop%d", idx);
	mkdir("/dev/block", 0755);
	if (!exists(node) && mknod(node, S_IFBLK | 0600, makedev(7, idx)) != 0)
		L("mknod %s: %s\n", node, strerror(errno));
	lfd = open(node, O_RDWR);
	if (lfd < 0) { L("open %s: %s\n", node, strerror(errno)); return -1; }
	ffd = open(img, O_RDWR);
	if (ffd < 0) ffd = open(img, O_RDONLY);
	if (ffd < 0) { L("open %s: %s\n", img, strerror(errno)); close(lfd); return -1; }
	if (ioctl(lfd, LOOP_SET_FD, ffd) != 0) {
		L("LOOP_SET_FD %s <- %s: %s\n", node, img, strerror(errno));
		close(lfd); close(ffd);
		return -1;
	}
	close(ffd); close(lfd);
	L("loop%d <- %s\n", idx, img);
	return 0;
}

static int setup_from(const char *dir)
{
	static const char *img[3] = { "system.img", "userdata.img", "cache.img" };
	static const char *mnt[3] = { "/system", "/data", "/cache" };
	static const unsigned long fl[3] = { MS_RDONLY, MS_NOATIME, MS_NOATIME };
	char p[300], dev[64];
	int i;

	for (i = 0; i < 3; i++) {
		snprintf(p, sizeof(p), "%s/%s", dir, img[i]);
		if (!exists(p)) { L("missing %s\n", p); return -1; }
	}
	for (i = 0; i < 3; i++) {
		snprintf(p, sizeof(p), "%s/%s", dir, img[i]);
		if (loop_attach(i, p)) return -1;
		snprintf(dev, sizeof(dev), "/dev/block/loop%d", i);
		if (try_mount(dev, mnt[i], "ext4", fl[i])) return -1;
	}
	return 0;
}

int main(void)
{
	int i, rc = 1;
	const char *used = NULL;

	mkdir("/mnt", 0755);
	mkdir("/dev", 0755);
	mkdir("/dev/block", 0755);
	for (i = 0; i < 3; i++) {   /* early-init: kernel may not have made them yet */
		char node[64];
		snprintf(node, sizeof(node), "/dev/block/loop%d", i);
		if (!exists(node) && mknod(node, S_IFBLK | 0600, makedev(7, i)) != 0)
			L("mknod %s: %s\n", node, strerror(errno));
	}
	L("mount_loop_boot start\n");

	/* wait up to 5 s for the SD card */
	for (i = 0; i < 50 && !exists(SD_DEV); i++) usleep(100000);
	if (exists(SD_DEV)) {
		L("found %s after ~%d ms\n", SD_DEV, i * 100);
		if (!try_mount(SD_DEV, SD_MNT, "vfat,exfat,ext4,f2fs", 0) &&
		    exists(SD_DIR "/system.img") && exists(SD_DIR "/userdata.img") &&
		    exists(SD_DIR "/cache.img")) {
			used = SD_DIR;
			if (setup_from(SD_DIR) == 0) rc = 0;
		} else {
			L("SD has no complete boot_android/ - falling back to eMMC\n");
		}
	} else {
		L("%s not present after 5 s - falling back to eMMC\n", SD_DEV);
	}

	if (rc != 0) {
		/* the SD attempt may have left partial mounts; undo before retrying */
		umount2("/cache", MNT_DETACH); umount2("/data", MNT_DETACH); umount2("/system", MNT_DETACH);
		if (!try_mount(EMMC_DEV, EMMC_MNT, "ext4,f2fs", 0)) {
			used = EMMC_DIR;
			if (setup_from(EMMC_DIR) == 0) rc = 0;
		}
	}
	L(rc == 0 ? "RESULT: OK (%s)\n" : "RESULT: FAILED (last dir: %s)\n", used ? used : "none");
	flush_log(used);
	return rc;
}
