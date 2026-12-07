/* QNX-only mmap additions; ONLY for host syntax checks. */
#ifndef QNX_STUB_MMAN_H
#define QNX_STUB_MMAN_H
#include_next <sys/mman.h>
#define PROT_NOCACHE 0x8000
#define MAP_PHYS 0x10000
#define NOFD (-1)
void *mmap_device_memory(void *addr, size_t len, int prot, int flags, uint64_t physical);
void *mmap64(void *addr, size_t len, int prot, int flags, int fd, uint64_t off);
#endif
