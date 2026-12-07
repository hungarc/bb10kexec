/* bare-metal QNX stand-in: MMU+caches on, dirty garbage in cache at 0x8000, then runs tramp_start via an alias VA */
#include <stdint.h>
#include "config.h"
extern const uint8_t tramp_start[], tramp_end[];
extern const uint8_t kern_start[], kern_end[];
#define UART (*(volatile uint32_t *)0x10009000)
static void puts_(const char *s){ while(*s) UART = *s++; }
static void cp(volatile uint8_t *d, const uint8_t *s, uint32_t n){ while(n--) *d++ = *s++; }
void main_c(void)
{
	volatile uint32_t *qtt = (volatile uint32_t *)0x00400000;      /* "QNX" table */
	volatile uint32_t *ttb = (volatile uint32_t *)TTB_ADDR;
	uint32_t i, ksz = kern_end - kern_start;
	puts_("harness: build QNX-like map\n");
	for (i = 0; i < 4096; i++) qtt[i] = 0;
	for (i = 0; i < 256; i++) qtt[i] = (i << 20) | 0xC0E;         /* 0..256MB cached WB */
	qtt[0x100] = 0x10000000 | 0xC02;                                /* devices */
	qtt[0x500] = (TRAMPOLINE_ADDR) | 0xC02;                         /* VA_t alias, uncached */
	__asm__ volatile("mcr p15,0,%0,c2,c0,0\n mcr p15,0,%1,c3,c0,0\n mov r0,#0\n mcr p15,0,r0,c8,c7,0\n dsb\n isb"
			 :: "r"(0x00400000), "r"(0xFFFFFFFF) : "r0");
	{ uint32_t s; __asm__ volatile("mrc p15,0,%0,c1,c0,0":"=r"(s)); s |= 0x1005; /* M C I */
	  __asm__ volatile("mcr p15,0,%0,c1,c0,0\n isb"::"r"(s)); }
	/* stale dirty QNX data at the final kernel location, in the D-cache */
	for (i = 0; i < ksz + 64; i += 4) *(volatile uint32_t *)(ZIMAGE_ADDR + i) = 0xDEADBEEF;
	/* staged images, written through the CACHED map and never cleaned (worst case) */
	cp((volatile uint8_t *)STAGING_ADDR, kern_start, ksz);
	for (i = 0; i < 64; i += 4) *(volatile uint32_t *)(STAGE_DTB + i) = 0;
	*(volatile uint32_t *)STAGE_DTB = 0xD00DFEED;
	for (i = 0; i < RDSZ; i += 4) *(volatile uint32_t *)(STAGE_RAMDISK + i) = 0x11111111;
	*(volatile uint32_t *)STAGE_RAMDISK = 0x52414D44;
	*(volatile uint32_t *)(STAGE_RAMDISK + RDSZ - 4) = 0xBADC0DE5;
	/* what bb10_kexec.c does: trampoline + 2-section identity table + reloc table, via VA_t */
	volatile uint8_t *tva = (volatile uint8_t *)0x50000000;
	cp(tva, tramp_start, tramp_end - tramp_start);
	volatile uint32_t *rt = (volatile uint32_t *)(tva + RELOC_TBL_OFF);
	rt[0]=STAGE_ZIMAGE; rt[1]=ZIMAGE_ADDR; rt[2]=(ksz+15)&~15u;
	rt[3]=STAGE_DTB;    rt[4]=DTB_ADDR;    rt[5]=64;
	rt[6]=STAGE_RAMDISK;rt[7]=RAMDISK_ADDR;rt[8]=(RDSZ+15)&~15u;
	rt[9]=rt[10]=rt[11]=0;
	for (i = 0; i < 4096; i++) ttb[i] = 0;
	ttb[0x500] = (TRAMPOLINE_ADDR & 0xFFF00000u) | 0xC02u;
	ttb[TRAMPOLINE_ADDR >> 20] = (TRAMPOLINE_ADDR & 0xFFF00000u) | 0xC02u;
	puts_("harness: jumping to trampoline\n");
	((void (*)(uint32_t,uint32_t,uint32_t))(uintptr_t)0x50000000)(TTB_ADDR, ZIMAGE_ADDR, DTB_ADDR);
	puts_("harness: RETURNED (bad)\n");
	for(;;);
}
