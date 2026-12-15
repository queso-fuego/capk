#ifndef _CAPK_SYS_MMAN_H
#define _CAPK_SYS_MMAN_H
/* mapping a file into memory, read-only: enough to read a large file (a font) in place */
#include <stddef.h>
#include <sys/types.h>
#define PROT_READ 0x1
#define MAP_SHARED 0x01
#define MAP_PRIVATE 0x02
#define MAP_FAILED ((void *)-1)
void *mmap(void *addr, size_t size, int prot, int flags, int fd, off_t offset);
int munmap(void *addr, size_t size);
#endif
