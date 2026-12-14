#ifndef _CAPK_SYS_STAT_H
#define _CAPK_SYS_STAT_H
/* only making directories: capk declares no struct stat */
#include <sys/types.h>
int mkdir(const char *path, mode_t mode);
#endif
