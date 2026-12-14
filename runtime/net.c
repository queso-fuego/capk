/* capk HTTP: GET a plain http:// URL on a worker thread (name lookup and a slow server
 * block, and the main thread must not), then give the response to the app on the main
 * thread, through a pipe its ALooper watches. No TLS, so no https://. The app needs
 * <uses-permission android:name="android.permission.INTERNET"/>. */
#include "capk.h"
#include <android/looper.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define LOOPER_ID_NET 5
#define TIMEOUT_MS 15000                  /* to connect, and between bytes received */
#define MAX_RESPONSE (16 << 20)

typedef struct job {
    capk_app *app;
    capk_http_fn *fn;
    void *user;
    char *url, *host, *port, *path;
    char *data;                           /* the raw response, then cut into headers and body */
    size_t size;
    int64_t start_ns;
    char error[200];
    capk_http_response r;
} job;

static int done_pipe[2] = { -1, -1 };

static int64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

__attribute__((format(printf, 2, 3)))
static void fail(job *j, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(j->error, sizeof j->error, fmt, ap);
    va_end(ap);
}

/* http://host[:port][/path], host may be [v6 address] */
static int parse_url(job *j)
{
    const char *u = j->url;
    if (!strncmp(u, "https://", 8)) { fail(j, "https is not supported (capk has no TLS)"); return -1; }
    if (strncmp(u, "http://", 7)) { fail(j, "not an http:// address: %s", u); return -1; }
    u += 7;
    const char *host_end, *rest;
    if (*u == '[') {
        host_end = strchr(u, ']');
        if (!host_end) { fail(j, "bad address: %s", j->url); return -1; }
        j->host = strndup(u + 1, (size_t)(host_end - u - 1));
        rest = host_end + 1;
    } else {
        host_end = u + strcspn(u, ":/?#");
        j->host = strndup(u, (size_t)(host_end - u));
        rest = host_end;
    }
    if (*rest == ':') {
        size_t n = strspn(rest + 1, "0123456789");
        j->port = strndup(rest + 1, n);
        rest += 1 + n;
    } else {
        j->port = strdup("80");
    }
    if (*rest && !strchr("/?#", *rest)) { fail(j, "bad address: %s", j->url); return -1; }
    /* the path, "/" first if it starts with "?"; spaces, control bytes and non-ASCII are sent
       %-encoded, so the request line stays one line; the #fragment stays with the browser */
    size_t n = strcspn(rest, "#");
    j->path = malloc(3 * n + 2);
    if (j->path) {
        char *d = j->path;
        if (*rest != '/') *d++ = '/';
        for (size_t i = 0; i < n; i++) {
            unsigned char ch = (unsigned char)rest[i];
            if (ch > ' ' && ch < 0x7f) *d++ = (char)ch;
            else d += sprintf(d, "%%%02X", ch);
        }
        *d = 0;
    }
    if (!j->host || !j->port || !j->path) { fail(j, "out of memory"); return -1; }
    int host_ok = *j->host != 0;
    for (const char *h = j->host; *h; h++)
        if ((unsigned char)*h <= ' ' || *h == 0x7f || *h == '/' || *h == '@') host_ok = 0;
    if (!host_ok || !*j->port) { fail(j, "bad address: %s", j->url); return -1; }
    return 0;
}

/* wait until fd is ready for events; 0, or -1 on timeout or error */
static int wait_for(int fd, short events)
{
    struct pollfd p = { fd, events, 0 };
    int n;
    do n = poll(&p, 1, TIMEOUT_MS); while (n < 0 && errno == EINTR);
    if (n == 0) errno = ETIMEDOUT;
    return n > 0 ? 0 : -1;
}

static int connect_to(job *j)
{
    /* without the INTERNET permission the lookup only says "no address" and socket() fails
       with EPERM or EACCES, so ask for a socket first, to say what is wrong */
    int probe = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (probe < 0 && (errno == EPERM || errno == EACCES)) {
        fail(j, "no network access: the manifest needs the INTERNET permission");
        return -1;
    }
    if (probe >= 0) close(probe);
    struct addrinfo hints, *list = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_ADDRCONFIG;
    int e = getaddrinfo(j->host, j->port, &hints, &list);
    if (e) { fail(j, "cannot look up %s: %s", j->host, gai_strerror(e)); return -1; }
    int fd = -1, err = 0;
    for (struct addrinfo *ai = list; ai && fd < 0; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC | SOCK_NONBLOCK, ai->ai_protocol);
        if (fd < 0) { err = errno; continue; }
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) < 0) {
            int so = 0;
            socklen_t len = sizeof so;
            if (errno != EINPROGRESS || wait_for(fd, POLLOUT) < 0
                || getsockopt(fd, SOL_SOCKET, SO_ERROR, &so, &len) < 0 || so) {
                err = so ? so : errno;
                close(fd);
                fd = -1;
            }
        }
    }
    freeaddrinfo(list);
    if (fd < 0)
        fail(j, "cannot connect to %s: %s", j->host, strerror(err ? err : ECONNREFUSED));
    return fd;
}

static int exchange(job *j, int fd)
{
    char req[4096];
    /* HTTP/1.0: the server sends the body as is (never chunked) and then closes */
    int v6 = strchr(j->host, ':') != NULL, port80 = !strcmp(j->port, "80");
    int n = snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s%s%s%s%s\r\n"
                     "User-Agent: capk\r\nAccept: */*\r\nAccept-Encoding: identity\r\n\r\n",
                     j->path, v6 ? "[" : "", j->host, v6 ? "]" : "", port80 ? "" : ":",
                     port80 ? "" : j->port);
    if (n < 0 || n >= (int)sizeof req) { fail(j, "address too long"); return -1; }
    for (int sent = 0; sent < n;) {
        ssize_t k = send(fd, req + sent, (size_t)(n - sent), MSG_NOSIGNAL);
        if (k > 0) { sent += (int)k; continue; }
        if (k < 0 && (errno == EINTR || (errno == EAGAIN && wait_for(fd, POLLOUT) == 0))) continue;
        fail(j, "cannot send to %s: %s", j->host, strerror(k < 0 ? errno : EPIPE));
        return -1;
    }
    size_t cap = 0;
    for (;;) {
        if (j->size + 4096 + 1 > cap) {
            if (cap >= MAX_RESPONSE) { fail(j, "response larger than 16 MiB"); return -1; }
            size_t c = cap ? cap * 2 : 16384;
            char *d = realloc(j->data, c);
            if (!d) { fail(j, "out of memory"); return -1; }
            j->data = d;
            cap = c;
        }
        ssize_t k = recv(fd, j->data + j->size, cap - j->size - 1, 0);
        if (k > 0) { j->size += (size_t)k; continue; }
        if (k == 0) break;                            /* the server closed: all there */
        if (errno == EINTR) continue;
        if (errno == EAGAIN && wait_for(fd, POLLIN) == 0) continue;
        fail(j, "cannot receive from %s: %s", j->host, strerror(errno));
        return -1;
    }
    if (!j->size) { fail(j, "empty response from %s", j->host); return -1; }
    j->data[j->size] = 0;
    return 0;
}

/* split "HTTP/1.x NNN reason\r\nheaders\r\n\r\nbody" */
static void parse_response(job *j)
{
    char *d = j->data, *end = strstr(d, "\r\n\r\n");
    size_t skip = 4;
    if (!end) { end = strstr(d, "\n\n"); skip = 2; }     /* a sloppy server */
    if (strncmp(d, "HTTP/", 5) || !end) { fail(j, "not an HTTP response from %s", j->host); return; }
    char *sp = strchr(d, ' ');
    j->r.status = sp && sp < end ? atoi(sp + 1) : 0;
    if (j->r.status < 100) { fail(j, "bad status line from %s", j->host); return; }
    *end = 0;
    j->r.headers = d;
    j->r.body = end + skip;
    j->r.size = j->size - (size_t)(end + skip - d);
}

static void *worker(void *arg)
{
    job *j = arg;
    int fd = connect_to(j);
    if (fd >= 0) {
        if (!exchange(j, fd)) parse_response(j);
        close(fd);
    }
    if (write(done_pipe[1], &j, sizeof j) != (ssize_t)sizeof j)
        LOGE("http: cannot hand back the response to %s", j->url);
    return NULL;
}

static int on_done(int fd, int events, void *data)
{
    (void)events; (void)data;
    job *j;
    while (read(fd, &j, sizeof j) == (ssize_t)sizeof j) {
        if (j->error[0]) {
            j->r.status = 0;
            j->r.error = j->error;
            j->r.headers = j->r.body = "";
            j->r.size = 0;
            LOGE("http: %s: %s", j->url, j->error);
        }
        j->r.url = j->url;
        j->r.ms = (int)((now_ns() - j->start_ns) / 1000000);
        j->fn(j->app, j->user, &j->r);
        free(j->url); free(j->host); free(j->port); free(j->path); free(j->data);
        free(j);
    }
    return 1;
}

int capk_http_get(capk_app *a, const char *url, capk_http_fn *fn, void *user)
{
    if (done_pipe[0] < 0) {
        if (pipe2(done_pipe, O_CLOEXEC) < 0) { LOGE("http: no pipe: %s", strerror(errno)); return -1; }
        fcntl(done_pipe[0], F_SETFL, O_NONBLOCK);
        ALooper_addFd(ALooper_forThread(), done_pipe[0], LOOPER_ID_NET, ALOOPER_EVENT_INPUT,
                      on_done, NULL);
    }
    job *j = calloc(1, sizeof *j);
    if (!j || !(j->url = strdup(url))) { free(j); LOGE("http: out of memory"); return -1; }
    j->app = a;
    j->fn = fn;
    j->user = user;
    j->start_ns = now_ns();
    pthread_t t;
    if (parse_url(j)) {                                 /* answer through the pipe all the same */
        if (write(done_pipe[1], &j, sizeof j) == (ssize_t)sizeof j) return 0;
    } else if (pthread_create(&t, NULL, worker, j) == 0) {
        pthread_detach(t);
        return 0;
    } else {
        fail(j, "cannot start a thread");
        if (write(done_pipe[1], &j, sizeof j) == (ssize_t)sizeof j) return 0;
    }
    free(j->url); free(j->host); free(j->port); free(j->path); free(j);
    return -1;
}

const char *capk_http_header(const capk_http_response *r, const char *name, char *buf, size_t n)
{
    size_t len = strlen(name);
    const char *line = strchr(r->headers, '\n');      /* past the status line */
    for (; line; line = strchr(line, '\n')) {
        line++;
        if (strncasecmp(line, name, len) || line[len] != ':') continue;
        const char *v = line + len + 1, *e;
        while (*v == ' ' || *v == '\t') v++;
        for (e = v; *e && *e != '\r' && *e != '\n'; e++) {}
        while (e > v && (e[-1] == ' ' || e[-1] == '\t')) e--;
        size_t k = (size_t)(e - v) < n ? (size_t)(e - v) : n - 1;
        memcpy(buf, v, k);
        buf[k] = 0;
        return buf;
    }
    return NULL;
}
