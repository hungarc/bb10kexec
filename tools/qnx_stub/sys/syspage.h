/* stub of QNX <sys/syspage.h> for host syntax checks only */
#ifndef QNX_STUB_SYSPAGE_H
#define QNX_STUB_SYSPAGE_H
#include <stdint.h>
struct qtime_entry { uint32_t intr; };
extern struct qtime_entry *_stub_qtime;
#define SYSPAGE_ENTRY(x) (_stub_##x)
#endif
