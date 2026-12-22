/* capk HTTP: ask an http:// or https:// URL for something, or send it something, on a worker thread (name lookup and a slow server
 * block, and the main thread must not), then give the response to the app on the main
 * thread, through a pipe its ALooper watches. https's bytes go through Android's TLS, by JNI
 * (jni.c); the request and the response are made and read here all the same. The app needs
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
#include <unistd.h>

#define TIMEOUT_MS 15000                  /* to connect, and between bytes received, unless the app says */
#define MAX_RESPONSE (16 << 20)

typedef struct { char *d; size_t n, cap; int bad; } bytes;     /* bad: out of memory */

typedef struct job {
    capk_app *app;
    capk_http_fn *fn;
    void *user;
    char *url, *host, *port, *path;
    char method[16];
    bytes more, body;                     /* the app's header lines, and what is sent after the headers */
    int has_body, timeout;
    int https;
    capk__tls *tls;                       /* https's connection, while there is one */
    char proto[96];                       /* and what it spoke */
    char *data;                           /* the raw response, then cut into headers and body */
    size_t size;
    int64_t start_ns;
    char error[200];
    capk_http_response r;
} job;

__attribute__((format(printf, 2, 3)))
static void fail(job *j, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(j->error, sizeof j->error, fmt, ap);
    va_end(ap);
}

static void add(bytes *b, const void *p, size_t n)
{
    if (b->bad || !n) return;
    if (n > b->cap - b->n) {
        size_t cap = b->cap * 2 > b->n + n ? b->cap * 2 : b->n + n;
        char *d = cap < n ? NULL : realloc(b->d, cap);
        if (!d) { b->bad = 1; return; }
        b->d = d;
        b->cap = cap;
    }
    memcpy(b->d + b->n, p, n);
    b->n += n;
}
static void adds(bytes *b, const char *s) { add(b, s, strlen(s)); }

/* a letter of a header's name, or of a method */
static int token(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c && strchr("!#$%&'*+-.^_`|~", c));
}

/* 1 if name is among the header lines */
static int has(const bytes *lines, const char *name)
{
    size_t len = strlen(name);
    for (size_t i = 0; i < lines->n;) {
        const char *s = lines->d + i, *e = memchr(s, '\n', lines->n - i);     /* each ends with one */
        if ((size_t)(e - s) > len && s[len] == ':' && !strncasecmp(s, name, len)) return 1;
        i += (size_t)(e - s) + 1;
    }
    return 0;
}

/* the app's header lines, checked: what a user typed must not become a line, or a request, of its own */
static int take_headers(job *j, const char *s)
{
    while (s && *s) {
        size_t n = strcspn(s, "\r\n"), name = 0;
        while (name < n && token(s[name])) name++;
        int ok = !n || (name && name < n && s[name] == ':');
        for (size_t i = name; i < n; i++) ok &= (unsigned char)s[i] >= ' ' ? s[i] != 0x7f : s[i] == '\t';
        if (!ok) { fail(j, "bad header: %.*s", (int)(name < 40 ? name : 40), s); return -1; }
        if (n) { add(&j->more, s, n); adds(&j->more, "\r\n"); }
        s += n;
        if (*s == '\r') s++;
        if (*s == '\n') s++;
    }
    static const char *const own[] = { "Host", "Content-Length", "Transfer-Encoding" };
    for (int i = 0; i < 3; i++)
        if (has(&j->more, own[i])) { fail(j, "%s is not the app's to send", own[i]); return -1; }
    return 0;
}

/* a form's text: letters and digits, + for a space, the rest in %XX */
static void add_form(bytes *b, const char *s)
{
    for (; *s; s++) {
        char hex[4];
        unsigned char c = (unsigned char)*s;
        if (c < 0x80 && ((token(*s) && !strchr("!#$%&'+^`|~", *s)))) add(b, s, 1);
        else if (c == ' ') add(b, "+", 1);
        else { snprintf(hex, sizeof hex, "%%%02X", c); add(b, hex, 3); }
    }
}

/* a name between quotes in a part's header */
static void add_quoted(bytes *b, const char *s)
{
    add(b, "\"", 1);
    for (; *s; s++) {
        if (*s == '"') adds(b, "%22");
        else if (*s == '\r') adds(b, "%0D");
        else if (*s == '\n') adds(b, "%0A");
        else add(b, s, 1);
    }
    add(b, "\"", 1);
}

/* the fields as a browser sends a form; type gets the Content-Type */
static void add_fields(job *j, const capk_http_field *f, int n, char *type, size_t tn)
{
    bytes *b = &j->body;
    int files = 0;
    for (int i = 0; i < n; i++) files |= f[i].file != NULL;
    if (!files) {
        for (int i = 0; i < n; i++) {
            if (i) add(b, "&", 1);
            add_form(b, f[i].name);
            add(b, "=", 1);
            add_form(b, f[i].value ? f[i].value : "");
        }
        snprintf(type, tn, "application/x-www-form-urlencoded");
        return;
    }
    char edge[48];                          /* between the parts: not to be in any of them */
    uint64_t r = (uint64_t)capk_now_ns() ^ (uintptr_t)j;
    for (int again = 1; again;) {
        r = r * 6364136223846793005u + 1442695040888963407u;
        snprintf(edge, sizeof edge, "--capk-%016llx", (unsigned long long)r);
        again = 0;
        for (int i = 0; i < n; i++) {
            const char *d = f[i].file ? f[i].file : f[i].value ? f[i].value : "";
            again |= memmem(d, f[i].file ? f[i].size : strlen(d), edge, strlen(edge)) != NULL;
        }
    }
    for (int i = 0; i < n; i++) {
        const char *value = f[i].value ? f[i].value : "";
        adds(b, edge);
        adds(b, "\r\nContent-Disposition: form-data; name=");
        add_quoted(b, f[i].name);
        if (f[i].file) {
            const char *t = f[i].type ? f[i].type : "application/octet-stream";
            if (t[strcspn(t, "\r\n")]) { fail(j, "bad type of a file"); return; }
            adds(b, "; filename=");
            add_quoted(b, value);
            adds(b, "\r\nContent-Type: ");
            adds(b, t);
        }
        adds(b, "\r\n\r\n");
        if (f[i].file) add(b, f[i].file, f[i].size);
        else adds(b, value);
        adds(b, "\r\n");
    }
    adds(b, edge);
    adds(b, "--\r\n");
    snprintf(type, tn, "multipart/form-data; boundary=%s", edge + 2);
}

/* a copy of what the app asks, checked; the error is set if something is wrong with it */
static void take_request(job *j, const capk_http_request *q)
{
    int fields = q->fields && q->nfields > 0;
    j->has_body = q->body || fields;
    const char *m = q->method ? q->method : j->has_body ? "POST" : "GET";
    size_t n = 0;
    while (token(m[n])) n++;
    if (!n || m[n] || n >= sizeof j->method) { fail(j, "bad method"); return; }
    memcpy(j->method, m, n + 1);
    if (strcmp(m, "GET") && strcmp(m, "HEAD")) j->has_body = 1;       /* its length is said, also if it is 0 */
    if (q->timeout_ms > 0) j->timeout = q->timeout_ms;
    if (take_headers(j, q->headers)) return;
    char form[96] = "";
    if (fields) add_fields(j, q->fields, q->nfields, form, sizeof form);
    else if (q->body) add(&j->body, q->body, q->size);
    const char *type = fields ? form : q->type;
    if (type && type[strcspn(type, "\r\n")]) { fail(j, "bad Content-Type"); return; }
    if (type && *type && (fields || !has(&j->more, "Content-Type"))) {
        if (has(&j->more, "Content-Type")) { fail(j, "Content-Type is not the app's to send with fields"); return; }
        adds(&j->more, "Content-Type: ");
        adds(&j->more, type);
        adds(&j->more, "\r\n");
    }
    if (j->more.bad || j->body.bad) fail(j, "out of memory");
}

/* http[s]://host[:port][/path], host may be [v6 address] */
static int parse_url(job *j)
{
    const char *u = j->url;
    j->https = !strncmp(u, "https://", 8);
    if (!j->https && strncmp(u, "http://", 7)) { fail(j, "not an http:// address: %s", u); return -1; }
    u += j->https ? 8 : 7;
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
        j->port = strdup(j->https ? "443" : "80");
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
static int wait_for(const job *j, int fd, short events)
{
    struct pollfd p = { fd, events, 0 };
    int n;
    do n = poll(&p, 1, j->timeout); while (n < 0 && errno == EINTR);
    if (n == 0) errno = ETIMEDOUT;
    return n > 0 ? 0 : -1;
}

/* without the INTERNET permission the lookup only says "no address" and socket() fails with
   EPERM or EACCES, so ask for a socket first, to say what is wrong */
static int no_permission(job *j)
{
    int probe = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (probe < 0 && (errno == EPERM || errno == EACCES)) {
        fail(j, "no network access: the manifest needs the INTERNET permission");
        return 1;
    }
    if (probe >= 0) close(probe);
    return 0;
}

static int connect_to(job *j)
{
    if (no_permission(j)) return -1;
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
            if (errno != EINPROGRESS || wait_for(j, fd, POLLOUT) < 0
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

/* send n bytes, over TLS or not; 0, or -1 with the error set */
static int put(job *j, int fd, const char *p, size_t n)
{
    if (j->tls) return capk__tls_write(j->tls, p, n, j->host, j->error, sizeof j->error);
    for (size_t sent = 0; sent < n;) {
        ssize_t k = send(fd, p + sent, n - sent, MSG_NOSIGNAL);
        if (k > 0) { sent += (size_t)k; continue; }
        if (k < 0 && (errno == EINTR || (errno == EAGAIN && wait_for(j, fd, POLLOUT) == 0))) continue;
        fail(j, "cannot send to %s: %s", j->host, strerror(k < 0 ? errno : EPIPE));
        return -1;
    }
    return 0;
}

/* receive up to n bytes: how many, 0 when the server has closed, or -1 with the error set */
static long get(job *j, int fd, char *p, size_t n)
{
    if (j->tls) return capk__tls_read(j->tls, p, n, j->host, j->error, sizeof j->error);
    for (;;) {
        ssize_t k = recv(fd, p, n, 0);
        if (k >= 0) return (long)k;
        if (errno == EINTR) continue;
        if (errno == EAGAIN && wait_for(j, fd, POLLIN) == 0) continue;
        fail(j, "cannot receive from %s: %s", j->host, strerror(errno));
        return -1;
    }
}

/* 1 if the response has all the body its Content-Length says: a server that closes without
   TLS's close_notify cuts the connection, and that is then the end all the same */
static int complete(job *j)
{
    j->data[j->size] = 0;
    char *end = strstr(j->data, "\r\n\r\n");
    if (!end) return 0;
    char *sp = strchr(j->data, ' ');
    int status = sp && sp < end ? atoi(sp + 1) : 0;
    if (!strcmp(j->method, "HEAD") || status == 204 || status == 304) return 1;       /* never a body */
    for (char *h = strstr(j->data, "\r\n"); h && h < end; h = strstr(h + 2, "\r\n")) {
        if (strncasecmp(h + 2, "Content-Length:", 15)) continue;
        char *e;
        unsigned long long n = strtoull(h + 17, &e, 10);
        return e != h + 17 && n == (unsigned long long)(j->data + j->size - (end + 4));
    }
    return 0;
}

static int exchange(job *j, int fd)
{
    bytes q = { 0 };
    char line[64];
    /* HTTP/1.0: the server sends the body as is (never chunked) and then closes */
    int v6 = strchr(j->host, ':') != NULL, usual_port = !strcmp(j->port, j->https ? "443" : "80");
    adds(&q, j->method);
    adds(&q, " ");
    adds(&q, j->path);
    adds(&q, v6 ? " HTTP/1.0\r\nHost: [" : " HTTP/1.0\r\nHost: ");
    adds(&q, j->host);
    adds(&q, v6 ? "]" : "");
    adds(&q, usual_port ? "" : ":");
    adds(&q, usual_port ? "" : j->port);
    adds(&q, "\r\n");
    static const char *const usual[][2] = {
        { "User-Agent", "capk" }, { "Accept", "*/*" }, { "Accept-Encoding", "identity" } };
    for (int i = 0; i < 3; i++) {
        if (has(&j->more, usual[i][0])) continue;
        snprintf(line, sizeof line, "%s: %s\r\n", usual[i][0], usual[i][1]);
        adds(&q, line);
    }
    add(&q, j->more.d, j->more.n);
    if (j->has_body) {
        snprintf(line, sizeof line, "Content-Length: %zu\r\n", j->body.n);
        adds(&q, line);
    }
    adds(&q, "\r\n");
    int unsent = q.bad;
    if (q.bad) fail(j, "out of memory");
    else unsent = put(j, fd, q.d, q.n);
    free(q.d);
    if (unsent) return -1;
    /* a server may answer (too large, not allowed) and close before it has all of the body */
    unsent = put(j, fd, j->body.d, j->body.n);
    char why[sizeof j->error];
    memcpy(why, j->error, sizeof why);
    j->error[0] = 0;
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
        long k = get(j, fd, j->data + j->size, cap - j->size - 1);
        if (k > 0) { j->size += (size_t)k; continue; }
        if (k == 0) break;                            /* the server closed: all there */
        if ((j->tls || unsent) && j->size && complete(j)) { j->error[0] = 0; break; }
        if (unsent) memcpy(j->error, why, sizeof why);
        return -1;
    }
    if (unsent && !j->size) { memcpy(j->error, why, sizeof why); return -1; }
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

static void worker(void *arg)
{
    job *j = arg;
    if (j->https) {
        if (!no_permission(j)
            && (j->tls = capk__tls_open(j->host, atoi(j->port), j->timeout, j->error,
                                        sizeof j->error, j->proto, sizeof j->proto))) {
            if (!exchange(j, -1)) parse_response(j);
            capk__tls_close(j->tls);
            j->tls = NULL;
            j->r.tls = j->proto;
        }
    } else {
        int fd = connect_to(j);
        if (fd >= 0) {
            if (!exchange(j, fd)) parse_response(j);
            close(fd);
        }
    }
}

static void free_job(job *j)
{
    free(j->url); free(j->host); free(j->port); free(j->path); free(j->data); free(j->more.d); free(j->body.d);
    free(j);
}

static void on_done(void *data)
{
    job *j = data;
    const char *m = strcmp(j->method, "GET") ? j->method : "", *gap = *m ? " " : "";
    int shown = (int)strcspn(j->url, "?");      /* what is asked may be the user's own business: not in the log */
    if (j->error[0]) {
        j->r.status = 0;
        j->r.error = j->error;
        j->r.headers = j->r.body = "";
        j->r.size = 0;
        j->r.tls = NULL;
        LOGE("http: %s%s%.*s: %s", m, gap, shown, j->url, j->error);
    }
    j->r.url = j->url;
    j->r.ms = (int)((capk_now_ns() - j->start_ns) / 1000000);
    if (!j->error[0])
        LOGI("http: %s%s%.*s: %d, %zu bytes in %d ms%s%s", m, gap, shown, j->url, j->r.status, j->r.size, j->r.ms,
             j->r.tls ? ", " : "", j->r.tls ? j->r.tls : "");
    j->fn(j->app, j->user, &j->r);
    free_job(j);
}

int capk_http_get(capk_app *a, const char *url, capk_http_fn *fn, void *user)
{
    return capk_http_send(a, url, &(capk_http_request){ 0 }, fn, user);
}

int capk_http_send(capk_app *a, const char *url, const capk_http_request *q, capk_http_fn *fn, void *user)
{
    job *j = calloc(1, sizeof *j);
    if (!j || !(j->url = strdup(url))) { free(j); LOGE("http: out of memory"); return -1; }
    j->app = a;
    j->fn = fn;
    j->user = user;
    j->start_ns = capk_now_ns();
    j->timeout = TIMEOUT_MS;
    take_request(j, q);
    if (!j->error[0] && !parse_url(j) && j->https && capk__java_ready(a))
        fail(j, "https needs Java, and there is none");
    if (!j->error[0]) {
        if (!capk_thread(worker, on_done, j)) return 0;
        fail(j, "cannot start a thread");
    }
    if (!capk_post(on_done, j)) return 0;               /* an answer too, after this returns */
    free_job(j);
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
