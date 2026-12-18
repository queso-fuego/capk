#ifndef _CAPK_SYS_SENDFILE_H
#define _CAPK_SYS_SENDFILE_H
#include <sys/types.h>
/* from file in, at *off (moved on by what was sent), to the socket out */
ssize_t sendfile(int out, int in, off_t *off, size_t n);
#endif
