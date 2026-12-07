#ifndef BB10_KEXEC_CONFIG_H
#define BB10_KEXEC_CONFIG_H

#ifdef __ASSEMBLER__
#define U(x) x
#else
#define U(x) x##UL
#endif

#define RAM_BASE         U(0x00000000)
/* Final (Linux) physical layout - only touched AFTER the MMU is off. */
#ifndef ZIMAGE_ADDR
#define ZIMAGE_ADDR      U(0x00008000)
#define TTB_ADDR         U(0x01C00000)   /* 16KB, 16KB aligned                  */
#define TRAMPOLINE_ADDR  U(0x01D00000)   /* 1MB aligned, 1MB section            */
#define DTB_ADDR         U(0x01E00000)
#define RAMDISK_ADDR     U(0x02000000)
#endif

/* Staging area: everything is loaded here while QNX is still alive (QNX never
 * sees writes to 0x8000..0x6000000), then copied to the final layout by the
 * trampoline with MMU + caches OFF.  Layout: zImage | dtb | ramdisk. */
#ifndef STAGING_ADDR
#define STAGING_ADDR     U(0x28000000)
#endif
#define STAGE_ZIMAGE     (STAGING_ADDR)                     /* up to ZIMAGE_MAX 28MB */
#define STAGE_DTB        (STAGING_ADDR + U(0x02000000))     /* 32MB in, 2MB slot     */
#define STAGE_RAMDISK    (STAGING_ADDR + U(0x02200000))     /* 34MB in, 64MB slot    */

/* Hand-off block: up to 4 {src,dst,len} words + 0-length terminator, placed
 * inside the trampoline's own 1MB section (written by bb10_kexec.c, read by
 * trampoline.S through its physical address). Trampoline code must stay < 32KB. */
#define RELOC_TBL_OFF    U(0x8000)
#define RELOC_TBL_ADDR   (TRAMPOLINE_ADDR + RELOC_TBL_OFF)

/* MSM8974AA Watchdogs & Interrupt Controller */
#define WDT_BASE         U(0xF9017000)   /* Krait CPU0 WDT */
#define WDT_EN_OFF       U(0x08)
#define MPM2_WDT_BASE    U(0xFC4AA000)   /* MSM8974 Global MPM2 WDT */
#ifndef GICD_BASE
#define GICD_BASE        U(0xF9000000)   /* GIC Distributor */
#endif

#define MB1              U(0x00100000)
#define ZIMAGE_MAX       (TTB_ADDR - ZIMAGE_ADDR)
#define DTB_MAX          (RAMDISK_ADDR - DTB_ADDR)
#define RAMDISK_MAX      U(0x04000000)

#define BOOT_DIR_SD      "/accounts/1000/removable/sdcard/boot_android/"
#define BOOT_DIR_EMMC    "/accounts/1000/shared/boot_android/"

#endif
