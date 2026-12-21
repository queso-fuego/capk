#ifndef _CAPK_SYS_WAIT_H
#define _CAPK_SYS_WAIT_H
#include <sys/types.h>
#define WNOHANG 1
#define WTERMSIG(s) ((s) & 0x7f)
#define WEXITSTATUS(s) (((s) & 0xff00) >> 8)
#define WIFEXITED(s) (WTERMSIG(s) == 0)
pid_t waitpid(pid_t pid, int *status, int options);
#endif
