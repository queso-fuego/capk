#ifndef _CAPK_SYS_RANDOM_H
#define _CAPK_SYS_RANDOM_H
#include <sys/types.h>
/* random bytes fit for keys; up to 256 come all at once */
ssize_t getrandom(void *buf, size_t n, unsigned int flags);
#endif
