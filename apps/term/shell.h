/* A shell on a pseudo-terminal (shell.c). Main thread only; one at a time. */
#ifndef SHELL_H
#define SHELL_H
#include <stddef.h>

/* Start one, in the folder home, on a terminal of that size. out gets what it writes, ended its exit status,
   or 128 + the signal that ended it, after the last of that. 0, or -1 with the reason in errno. */
int  shell_start(const char *home, int cols, int rows, void (*out)(const char *s, size_t n), void (*ended)(int status));
int  shell_runs(void);
void shell_write(const char *s, size_t n);      /* as if typed; what it does not read yet waits */
void shell_size(int cols, int rows);
void shell_stop(void);                          /* as when a terminal's window is closed */
#endif
