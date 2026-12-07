/* Host unit test for fdt_min.h (big-endian /chosen initrd props). make test */
#include <stdio.h>
#include <stdlib.h>
#include "fdt_min.h"
static uint8_t b[4096];
static size_t put(size_t o,const void*d,size_t n){memcpy(b+o,d,n);return o+n;}
static size_t p32(size_t o,uint32_t v){fdt_wr32(b+o,v);return o+4;}
int main(void){
	size_t o=40+16, st=o;           /* header(40) + empty rsvmap(16) */
	o=p32(o,1); o=p32(o,0);         /* root "" */
	o=p32(o,1); o=put(o,"chosen\0\0",8);
	o=p32(o,2); o=p32(o,2); o=p32(o,9);
	size_t ss=o, sz=o-st; o=put(o,"model\0",6);
	fdt_wr32(b,FDT_MAGIC); fdt_wr32(b+4,(uint32_t)o); fdt_wr32(b+8,(uint32_t)st); fdt_wr32(b+12,(uint32_t)ss);
	fdt_wr32(b+16,40); fdt_wr32(b+20,17); fdt_wr32(b+24,16); fdt_wr32(b+32,6); fdt_wr32(b+36,(uint32_t)sz);
	if(fdt_check(b,sizeof b)) return 1;
	if(fdt_chosen_set_addr(b,"linux,initrd-start",0x02000000,1)) return 2;
	if(fdt_chosen_set_addr(b,"linux,initrd-end",0x02345678,1)) return 3;
	if(fdt_chosen_set_addr(b,"linux,initrd-start",0x02100000,1)) return 4; /* overwrite */
	uint32_t node=fdt_find_root_child(b,"chosen"); if(!node) return 5;
	/* props are inserted at node start, so the 2nd (end) comes first */
	if(fdt_rd32(b+node)!=FDT_PROP||fdt_rd32(b+node+12)!=0x02345678) return 6;
	uint32_t n2=node+16; if(fdt_rd32(b+n2)!=FDT_PROP||fdt_rd32(b+n2+12)!=0x02100000) return 7;
	if(b[node+12]!=0x02||b[node+13]!=0x34||b[node+14]!=0x56||b[node+15]!=0x78) return 8; /* big-endian bytes */
	if(fdt_rd32(b+4)!=o+12+12+16+6+0 && fdt_rd32(b+4)<=o) return 9;
	puts("fdt test OK (big-endian, insert + overwrite)"); return 0; }
