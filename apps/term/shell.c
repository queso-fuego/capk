/* Shells on pseudo-terminals: each a pair of files, of which the shell has one, that is a terminal to it, and the
 * app the other, where it reads what the shell writes and writes what is typed. */
#include "capk.h"
#include "shell.h"
#include <android/looper.h>
#include <dirent.h>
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

struct shell {
    int fd;                                     /* the app's end */
    pid_t pid;
    void (*on_out)(void *user, const char *s, size_t n);
    void (*on_ended)(void *user, int status);
    void *user;
    char *queue;                                /* what the shell has yet to read */
    size_t queued, room;
    char home[512];
    unsigned number;                            /* no other has had it */
    shell *next;
};
static shell *all;                              /* those that run */
static unsigned started;

static int on_fd(int f, int events, void *data);
static void watch(shell *t, int events) { ALooper_addFd(ALooper_forThread(), t->fd, ALOOPER_POLL_CALLBACK, events, on_fd, t); }

static void drop(shell *t)
{
    shell **p = &all;
    while (*p != t) p = &(*p)->next;
    *p = t->next;
    ALooper_removeFd(ALooper_forThread(), t->fd);
    close(t->fd);
    free(t->queue);
    free(t);
}

/* what is there, but no more than a frame has time for, so that a program that never stops writing can be
   stopped; 0: no more will come */
static int take(shell *t, size_t most)
{
    char s[16384];
    while (most) {
        ssize_t n = read(t->fd, s, sizeof s < most ? sizeof s : most);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) return 1;
        if (n <= 0) return 0;                   /* EIO: nobody has the other end open any more */
        t->on_out(t->user, s, (size_t)n);
        most -= (size_t)n;
    }
    return 1;
}

static void flush(shell *t)
{
    size_t k = 0;
    while (k < t->queued) {
        ssize_t n = write(t->fd, t->queue + k, t->queued - k);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        k += (size_t)n;
    }
    if (k < t->queued) memmove(t->queue, t->queue + k, t->queued - k);
    t->queued -= k;
}

static int on_fd(int f, int events, void *data)
{
    shell *t = data;
    (void)f;
    if (events & ALOOPER_EVENT_OUTPUT) {
        flush(t);
        if (!t->queued) watch(t, ALOOPER_EVENT_INPUT);
    }
    /* without the other end there is nothing to wait for: the rest is up to on_exit */
    return !(events & (ALOOPER_EVENT_INPUT | ALOOPER_EVENT_HANGUP | ALOOPER_EVENT_ERROR)) || take(t, 256 << 10);
}

typedef struct { pid_t pid; int status; unsigned number; } child;
static void wait_for(void *data)                /* on a thread */
{
    child *c = data;
    while (waitpid(c->pid, &c->status, 0) < 0 && errno == EINTR) {}
}
static void on_exit_of(void *data)
{
    child c = *(child *)data;
    free(data);
    shell *t = all;
    while (t && t->number != c.number) t = t->next;
    if (!t) return;                             /* shell_stop has seen to it */
    take(t, 4 << 20);
    void (*ended)(void *user, int status) = t->on_ended;
    void *user = t->user;
    drop(t);
    ended(user, WIFEXITED(c.status) ? WEXITSTATUS(c.status) : 128 + WTERMSIG(c.status));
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

shell *shell_start(const char *home, const char *dir, int cols, int rows,
                   void (*out)(void *user, const char *s, size_t n), void (*ended)(void *user, int status), void *user)
{
    char path[64], own[3000];
    int fd = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    child *c = malloc(sizeof *c);
    shell *made = calloc(1, sizeof *made);
    char *real = realpath(home, NULL);          /* Android's name for it goes through a link, and the shell shows the other */
    if (real) home = real;
    char **env = environment(home, own, sizeof own);
    if (fd < 0 || !c || !made || !env || grantpt(fd) || unlockpt(fd) || ptsname_r(fd, path, sizeof path)) goto failed;
    struct termios t;
    if (!tcgetattr(fd, &t)) { t.c_iflag |= IUTF8; tcsetattr(fd, TCSANOW, &t); }
    struct winsize w = { .ws_row = (unsigned short)rows, .ws_col = (unsigned short)cols };
    ioctl(fd, TIOCSWINSZ, &w);
    fcntl(fd, F_SETFL, O_RDWR | O_NONBLOCK);

    char *const argv[] = { (char *)"sh", NULL };
    pid_t pid = fork();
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
        if ((!dir || chdir(dir)) && chdir(home)) {}                     /* it starts in / then */
        execve(SHELL, argv, env);
        _exit(127);
    }
    *made = (shell){ .fd = fd, .pid = pid, .on_out = out, .on_ended = ended, .user = user, .number = ++started, .next = all };
    all = made;
    snprintf(made->home, sizeof made->home, "%s", home);
    free(env);
    free(real);
    *c = (child){ .pid = pid, .number = made->number };
    if (capk_thread(wait_for, on_exit_of, c)) { free(c); LOGE("term: nobody waits for the shell's end"); }
    watch(made, ALOOPER_EVENT_INPUT);
    LOGI("term: a shell runs, %d x %d", cols, rows);
    return made;
failed:;
    int why = errno;
    free(c);
    free(made);
    free(env);
    free(real);
    if (fd >= 0) close(fd);
    LOGE("term: no shell: %s", strerror(why));
    errno = why;
    return NULL;
}

void shell_write(shell *t, const char *s, size_t n)
{
    if (!n) return;
    if (t->queued + n > t->room) {
        size_t more = (t->queued + n) * 2;
        char *q = more > 16 << 20 ? NULL : realloc(t->queue, more);
        if (!q) { LOGE("term: the shell reads nothing, %zu bytes are lost", n); return; }
        t->queue = q;
        t->room = more;
    }
    memcpy(t->queue + t->queued, s, n);
    t->queued += n;
    flush(t);
    if (t->queued) watch(t, ALOOPER_EVENT_INPUT | ALOOPER_EVENT_OUTPUT);
}

void shell_size(shell *t, int cols, int rows)
{
    struct winsize w = { .ws_row = (unsigned short)rows, .ws_col = (unsigned short)cols };
    ioctl(t->fd, TIOCSWINSZ, &w);
}

void shell_stop(shell *t)
{
    kill(t->pid, SIGHUP);
    drop(t);
}

/* ------------------------------------------------------------------ what it does */

static pid_t in_front(const shell *t)           /* the program that has the terminal, or the shell */
{
    pid_t p = tcgetpgrp(t->fd);
    return p > 0 ? p : t->pid;
}

int shell_dir(const shell *t, char *dir, size_t n)
{
    char path[64];
    pid_t who[2] = { in_front(t), t->pid };     /* the first of a group may have ended before the others */
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "/proc/%d/cwd", (int)who[i]);
        ssize_t k = readlink(path, dir, n - 1);
        if (k > 0) { dir[k] = 0; return 0; }
    }
    return -1;
}

int shell_busy(const shell *t)
{
    DIR *d = opendir("/proc");
    int n = 0;
    for (struct dirent *e; d && (e = readdir(d)); ) {
        char path[300], s[400], state;
        int p = atoi(e->d_name), session;
        if (p <= 0 || p == t->pid) continue;
        snprintf(path, sizeof path, "/proc/%d/stat", p);
        int f = open(path, O_RDONLY | O_CLOEXEC);
        ssize_t k = f < 0 ? -1 : read(f, s, sizeof s - 1);
        if (f >= 0) close(f);
        if (k <= 0) continue;
        s[k] = 0;
        const char *after = strrchr(s, ')');    /* its name may have anything in it */
        if (after && sscanf(after + 1, " %c %*d %*d %d", &state, &session) == 2 && session == t->pid) n += !strchr("ZXTt", state);
    }
    if (d) closedir(d);
    /* None: the shell may do something itself, as a loop does, also between its programs. At its prompt it has the
       keys come one by one, and lines else. */
    struct termios line;
    return n ? n : !tcgetattr(t->fd, &line) && line.c_lflag & ICANON ? 1 : 0;
}

int shell_name(const shell *t, char *name, size_t n)
{
    char path[1024];
    pid_t p = in_front(t);
    if (p != t->pid) {
        snprintf(path, sizeof path, "/proc/%d/comm", (int)p);
        int f = open(path, O_RDONLY | O_CLOEXEC);
        ssize_t k = f < 0 ? -1 : read(f, name, n - 1);
        if (f >= 0) close(f);
        while (k > 0 && name[k - 1] == '\n') k--;
        if (k > 0) name[k] = 0;
        else snprintf(name, n, "...");
        return 1;
    }
    if (shell_dir(t, path, sizeof path)) { snprintf(name, n, "sh"); return 0; }
    const char *last = strrchr(path, '/');
    snprintf(name, n, "%s", !strcmp(path, t->home) ? "~" : last && last[1] ? last + 1 : path);
    return 0;
}
