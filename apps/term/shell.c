/* A shell on a pseudo-terminal: a pair of files, of which the shell has one, that is a terminal to it, and the
 * app the other, where it reads what the shell writes and writes what is typed. */
#include "capk.h"
#include "shell.h"
#include <android/looper.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#ifndef SHELL
#define SHELL "/system/bin/sh"
#endif

static int fd = -1;                             /* the app's end; -1: none */
static pid_t pid;                               /* 0: it has ended */
static void (*on_out)(const char *s, size_t n);
static void (*on_ended)(int status);
static char *queue;                             /* what the shell has yet to read */
static size_t queued, room;

static int on_fd(int f, int events, void *data);
static void watch(int events) { ALooper_addFd(ALooper_forThread(), fd, ALOOPER_POLL_CALLBACK, events, on_fd, NULL); }

static void close_fd(void)
{
    if (fd < 0) return;
    ALooper_removeFd(ALooper_forThread(), fd);
    close(fd);
    fd = -1;
    free(queue);
    queue = NULL;
    queued = room = 0;
}

/* what is there, but no more than a frame has time for, so that a program that never stops writing can be
   stopped; 0: no more will come */
static int take(size_t most)
{
    char s[16384];
    while (most) {
        ssize_t n = read(fd, s, sizeof s < most ? sizeof s : most);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) return 1;
        if (n <= 0) return 0;                   /* EIO: nobody has the other end open any more */
        on_out(s, (size_t)n);
        most -= (size_t)n;
    }
    return 1;
}

static void flush(void)
{
    size_t k = 0;
    while (k < queued) {
        ssize_t n = write(fd, queue + k, queued - k);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        k += (size_t)n;
    }
    if (k < queued) memmove(queue, queue + k, queued - k);
    queued -= k;
}

static int on_fd(int f, int events, void *data)
{
    (void)f; (void)data;
    if (events & ALOOPER_EVENT_OUTPUT) {
        flush();
        if (!queued) watch(ALOOPER_EVENT_INPUT);
    }
    /* without the other end there is nothing to wait for: the rest is up to on_exit */
    return !(events & (ALOOPER_EVENT_INPUT | ALOOPER_EVENT_HANGUP | ALOOPER_EVENT_ERROR)) || take(256 << 10);
}

typedef struct { pid_t pid; int status; } child;
static void wait_for(void *data)                /* on a thread */
{
    child *c = data;
    while (waitpid(c->pid, &c->status, 0) < 0 && errno == EINTR) {}
}
static void on_exit_of(void *data)
{
    child c = *(child *)data;
    free(data);
    if (c.pid != pid) return;                   /* shell_stop has seen to it */
    pid = 0;
    if (fd >= 0) take(4 << 20);
    close_fd();
    on_ended(WIFEXITED(c.status) ? WEXITSTATUS(c.status) : 128 + WTERMSIG(c.status));
}

/* the app's environment, but for these */
static char **environment(const char *home, char *own, size_t n)
{
    static const char *const names[] = { "TERM", "COLORTERM", "LANG", "HOME", "TMPDIR", "ENV", "SHELL", "PWD", "OLDPWD", NULL };
    char rc[600];
    size_t count = 0, k = 0, at = 0;
    while (environ && environ[count]) count++;
    char **env = calloc(count + 8, sizeof *env);
    if (!env) return NULL;
    for (size_t i = 0; i < count; i++) {
        int own_one = 0;
        for (int j = 0; names[j]; j++) {
            size_t len = strlen(names[j]);
            own_one |= !strncmp(environ[i], names[j], len) && environ[i][len] == '=';
        }
        if (!own_one) env[k++] = environ[i];
    }
    snprintf(rc, sizeof rc, "%s/.shrc", home);
    const char *const own_ones[][2] = {
        { "TERM", "xterm-256color" }, { "COLORTERM", "truecolor" }, { "LANG", "C.UTF-8" }, { "HOME", home },
        { "TMPDIR", home }, { "SHELL", SHELL }, { "ENV", access(rc, R_OK) ? NULL : rc },
    };
    for (size_t i = 0; i < sizeof own_ones / sizeof *own_ones; i++) {
        if (!own_ones[i][1]) continue;
        int len = snprintf(own + at, n - at, "%s=%s", own_ones[i][0], own_ones[i][1]);
        if (len < 0 || (size_t)len >= n - at) break;
        env[k++] = own + at;
        at += (size_t)len + 1;
    }
    return env;
}

int shell_start(const char *home, int cols, int rows, void (*out)(const char *s, size_t n), void (*ended)(int status))
{
    shell_stop();
    char path[64], own[3000];
    fd = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    child *c = malloc(sizeof *c);
    char *real = realpath(home, NULL);          /* Android's name for it goes through a link, and the shell shows the other */
    if (real) home = real;
    char **env = environment(home, own, sizeof own);
    if (fd < 0 || !c || !env || grantpt(fd) || unlockpt(fd) || ptsname_r(fd, path, sizeof path)) goto failed;
    struct termios t;
    if (!tcgetattr(fd, &t)) { t.c_iflag |= IUTF8; tcsetattr(fd, TCSANOW, &t); }
    shell_size(cols, rows);
    fcntl(fd, F_SETFL, O_RDWR | O_NONBLOCK);

    char *const argv[] = { (char *)"sh", NULL };
    pid = fork();
    if (pid < 0) goto failed;
    if (!pid) {
        /* From here to execve only system calls: another thread may hold a lock, as malloc's, that nobody is
           left to let go of. The app's files are not for the shell, nor are the signals it ignores. */
        setsid();
        int tty = open(path, O_RDWR);
        if (tty < 0 || ioctl(tty, TIOCSCTTY, 0) < 0) _exit(126);
        for (int i = 0; i < 3; i++) dup2(tty, i);
        for (int i = 3; i < 4096; i++) close(i);
        for (int i = 1; i < 32; i++) signal(i, SIG_DFL);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        if (chdir(home)) {}                     /* it starts in / then */
        execve(SHELL, argv, env);
        _exit(127);
    }
    free(env);
    free(real);
    on_out = out;
    on_ended = ended;
    *c = (child){ .pid = pid };
    if (capk_thread(wait_for, on_exit_of, c)) { free(c); LOGE("term: nobody waits for the shell's end"); }
    watch(ALOOPER_EVENT_INPUT);
    LOGI("term: a shell runs, %d x %d", cols, rows);
    return 0;
failed:;
    int why = errno;
    free(c);
    free(env);
    free(real);
    if (fd >= 0) close(fd);
    fd = -1;
    pid = 0;
    LOGE("term: no shell: %s", strerror(why));
    errno = why;
    return -1;
}

int shell_runs(void) { return pid > 0; }

void shell_write(const char *s, size_t n)
{
    if (fd < 0 || !n) return;
    if (queued + n > room) {
        size_t more = (queued + n) * 2;
        char *q = more > 16 << 20 ? NULL : realloc(queue, more);
        if (!q) { LOGE("term: the shell reads nothing, %zu bytes are lost", n); return; }
        queue = q;
        room = more;
    }
    memcpy(queue + queued, s, n);
    queued += n;
    flush();
    if (queued) watch(ALOOPER_EVENT_INPUT | ALOOPER_EVENT_OUTPUT);
}

void shell_size(int cols, int rows)
{
    struct winsize w = { .ws_row = (unsigned short)rows, .ws_col = (unsigned short)cols };
    if (fd >= 0) ioctl(fd, TIOCSWINSZ, &w);
}

void shell_stop(void)
{
    if (pid > 0) kill(pid, SIGHUP);
    pid = 0;
    close_fd();
}
