/* config.h - BlackBerry Passport (Q30 / SQW100, MSM8974AA) kexec memory map.
 *
 * hw_info.txt was not present when this file was generated, so the safe
 * defaults from the project spec are used. If you later produce hw_info.txt
 * (e.g. from /proc/... or the QNX syspage), re-check that every region below
 * is free RAM and does not overlap Modem / TrustZone carve-outs.
 */
#ifndef BB10_KEXEC_CONFIG_H
#define BB10_KEXEC_CONFIG_H

#ifdef __ASSEMBLER__
#define U(x) x
#else
#define U(x) x##UL
#endif

#define RAM_BASE         U(0x00000000)
#define ZIMAGE_ADDR      U(0x00008000)   /* kernel text offset 0x8000          */
#define TTB_ADDR         U(0x01C00000)   /* 16KB identity L1 table (1MB slot)  */
#define TRAMPOLINE_ADDR  U(0x01D00000)   /* 1MB aligned: trampoline + section  */
#define DTB_ADDR         U(0x01E00000)
#define RAMDISK_ADDR     U(0x02000000)
#define WDT_BASE         U(0xF9017000)   /* MSM8974 Krait WDT                  */
#define WDT_EN_OFF       U(0x08)

#define MB1              U(0x00100000)
#define ZIMAGE_MAX       (TTB_ADDR - ZIMAGE_ADDR)   /* ~28MB */
#define DTB_MAX          (RAMDISK_ADDR - DTB_ADDR)  /* 2MB, room to grow /chosen */
#define RAMDISK_MAX      U(0x04000000)              /* 64MB */

#define BOOT_DIR_SD      "/accounts/1000/removable/sdcard/boot_android/"
#define BOOT_DIR_EMMC    "/accounts/1000/shared/boot_android/"

#endif
