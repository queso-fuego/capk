/* capk and the main thread's looper, which waits for whatever comes next: work that another
 * thread is done with, through a pipe, and timers, each a timerfd. */
#include "capk.h"
#include <android/looper.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

static int64_t clock_ns(clockid_t id)
{
    struct timespec t;
    clock_gettime(id, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}
int64_t capk_now_ns(void) { return clock_ns(CLOCK_MONOTONIC); }
int64_t capk_boot_ns(void) { return clock_ns(CLOCK_BOOTTIME); }

/* ------------------------------------------------------------------ threads */

typedef struct { capk_call *fn; void *data; } message;          /* goes through the pipe in one piece */
typedef struct { capk_call *work, *done; void *data; } job;
static int post_pipe[2] = { -1, -1 };   /* per process, as the main thread's looper is */

static int on_post(int fd, int events, void *data)
{
    (void)events; (void)data;
    message m;
    while (read(fd, &m, sizeof m) == (ssize_t)sizeof m) m.fn(m.data);
    return 1;
}

static int open_pipe(void)              /* the first time, on the main thread */
{
    if (post_pipe[0] >= 0) return 0;
    if (pipe2(post_pipe, O_CLOEXEC) < 0) { LOGE("loop: no pipe: %s", strerror(errno)); return -1; }
    fcntl(post_pipe[0], F_SETFL, O_NONBLOCK);
    ALooper_addFd(ALooper_forThread(), post_pipe[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_post, NULL);
    return 0;
}

int capk_post(capk_call *fn, void *data)
{
    message m = { fn, data };
    if (open_pipe()) return -1;
    if (write(post_pipe[1], &m, sizeof m) == (ssize_t)sizeof m) return 0;
    LOGE("loop: cannot post to the main thread: %s", strerror(errno));
    return -1;
}

static void *run(void *arg)
{
    job j = *(job *)arg;
    free(arg);
    j.work(j.data);
    capk_post(j.done, j.data);
    return NULL;
}

int capk_thread(capk_call *work, capk_call *done, void *data)
{
    job *j = open_pipe() ? NULL : malloc(sizeof *j);
    if (!j) return -1;
    *j = (job){ work, done, data };
    pthread_t t;
    if (pthread_create(&t, NULL, run, j)) { LOGE("loop: cannot start a thread"); free(j); return -1; }
    pthread_detach(t);
    return 0;
}

/* ------------------------------------------------------------------ timers */

static int on_timer(int fd, int events, void *data)
{
    (void)events;
    capk_timer *t = data;
    uint64_t n;
    if (read(fd, &n, sizeof n) != (ssize_t)sizeof n) return 1;  /* stopped or started again just now */
    t->on = 0;
    t->fn(t->data);             /* the last of it: t may be gone after this */
    return 1;
}

static int set_timer(capk_timer *t, int ms)                     /* 0: off */
{
    struct itimerspec it = { { 0, 0 }, { ms / 1000, ms % 1000 * 1000000L } };
    return timerfd_settime(t->fd, 0, &it, NULL);
}

int capk_timer_start(capk_timer *t, int ms, capk_call *fn, void *data)
{
    if (!t->made) {
        t->fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
        if (t->fd < 0) { LOGE("loop: no timer: %s", strerror(errno)); return -1; }
        ALooper_addFd(ALooper_forThread(), t->fd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_timer, t);
        t->made = 1;
    }
    t->fn = fn;
    t->data = data;
    t->on = !set_timer(t, ms > 0 ? ms : 1);
    return t->on ? 0 : -1;
}

void capk_timer_stop(capk_timer *t)
{
    if (t->made) set_timer(t, 0);
    t->on = 0;
}

void capk_timer_free(capk_timer *t)
{
    if (t->made) {
        ALooper_removeFd(ALooper_forThread(), t->fd);
        close(t->fd);
    }
    t->made = t->on = 0;
}
