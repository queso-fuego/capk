/* Shells, each on a pseudo-terminal of its own (shell.c). Main thread only. */
#ifndef SHELL_H
#define SHELL_H
#include <stddef.h>

typedef struct shell shell;
/* Start one, in the folder dir (NULL: home), on a terminal of that size. out gets what it writes; ended its exit
   status, or 128 + the signal that ended it, after the last of that, and the shell is then gone. NULL, with the
   reason in errno, if it does not start. */
shell *shell_start(const char *home, const char *dir, int cols, int rows,
                   void (*out)(void *user, const char *s, size_t n), void (*ended)(void *user, int status), void *user);
void shell_write(shell *t, const char *s, size_t n);    /* as if typed; what it does not read yet waits */
void shell_size(shell *t, int cols, int rows);
void shell_stop(shell *t);                      /* as when a terminal's window is closed; ended is not called, and t is gone */

/* 1 if a program runs in it, and name is that program's; else 0, and name is the folder's that the shell is in */
int  shell_name(const shell *t, char *name, size_t n);
int  shell_busy(const shell *t);                 /* 0: it waits at its prompt; else how many programs run, behind too, but not those that ctrl z stopped */
int  shell_dir(const shell *t, char *dir, size_t n);    /* the folder that it, or the program in it, is in: 0, or -1 */
#endif
