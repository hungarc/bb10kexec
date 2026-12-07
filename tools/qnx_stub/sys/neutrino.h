/* Minimal stand-in for QNX <sys/neutrino.h>; ONLY for host syntax checks. */
#ifndef QNX_STUB_NEUTRINO_H
#define QNX_STUB_NEUTRINO_H
#include <stdint.h>
#define _NTO_TCTL_IO 1
#define _NTO_TCTL_RUNMASK 2
int InterruptDisable(void);
struct syspage_entry;
struct sigevent;
int ThreadCtl(int cmd, void *data);
int InterruptAttach(int intr, const struct sigevent *(*handler)(void *area, int id),
		    const void *area, int size, unsigned flags);
int InterruptDetach(int id);
#endif
