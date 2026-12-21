#ifndef _CAPK_UNISTD_H
#define _CAPK_UNISTD_H
#include <sys/types.h>
#define STDIN_FILENO 0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4
ssize_t read(int fd, void *buf, size_t n);
ssize_t write(int fd, const void *buf, size_t n);
ssize_t pread(int fd, void *buf, size_t n, off_t off);
ssize_t readlink(const char *path, char *buf, size_t n);
pid_t tcgetpgrp(int fd);
int close(int fd);
off_t lseek(int fd, off_t off, int whence);
int ftruncate(int fd, off_t size);
int pipe(int fds[2]);
int pipe2(int fds[2], int flags);
int dup(int fd);
int dup2(int fd, int fd2);
int fsync(int fd);
int unlink(const char *path);
int rmdir(const char *path);
int access(const char *path, int mode);
extern char **environ;
pid_t fork(void);                       /* in an app, only to call execve soon after: other threads hold locks */
int execve(const char *path, char *const argv[], char *const envp[]);
pid_t setsid(void);
int chdir(const char *path);
void _exit(int status) __attribute__((noreturn));
pid_t getpid(void);
pid_t gettid(void);
unsigned sleep(unsigned seconds);
int usleep(useconds_t usec);
#endif
