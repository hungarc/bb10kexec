/* Minimal stand-in for QNX <sys/neutrino.h>; ONLY for host syntax checks. */
#ifndef QNX_STUB_NEUTRINO_H
#define QNX_STUB_NEUTRINO_H
#include <stdint.h>
#define _NTO_TCTL_IO 1
struct syspage_entry;
struct _idle_hook;
int ThreadCtl(int cmd, void *data);
int InterruptHookIdle2(void (*handler)(uint32_t *, struct syspage_entry *, struct _idle_hook *), unsigned flags);
#endif
