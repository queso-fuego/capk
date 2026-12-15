/* runtime/net.c on the host: capk_http_get against a small server in this program, on
 * 127.0.0.1. The ALooper is faked: the test waits on the fd net.c registers and calls its
 * callback, as the main thread's looper would. */
#include "capk.h"
#include <android/looper.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

/* ------------------------------------------------------------------ fakes */

static int loop_fd = -1;
static ALooper_callbackFunc loop_cb;
static void *loop_data;
ALooper *ALooper_forThread(void) { return (ALooper *)&loop_fd; }
int ALooper_addFd(ALooper *l, int fd, int ident, int events, ALooper_callbackFunc cb, void *data)
{
    (void)l; (void)ident; (void)events;
    loop_fd = fd; loop_cb = cb; loop_data = data;
    return 1;
}
int ALooper_removeFd(ALooper *l, int fd) { (void)l; (void)fd; return 1; }
int __android_log_print(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag; (void)fmt;          /* net.c logs each failure; the test checks them */
    return 0;
}

/* TLS (jni.c's, on a device) as a plain socket to the test's server: net.c's https path,
   with "TLSv1.3 FAKE" as what it spoke. With tls_cut, the server's close comes as an error,
   as from a server that closes without TLS's close_notify. */
struct capk__tls { int fd; };
static int tls_cut, tls_port;
int capk__java_ready(capk_app *a) { (void)a; return 0; }
capk__tls *capk__tls_open(const char *host, int port, int timeout_ms, char *err, size_t n,
                          char *proto, size_t pn)
{
    (void)timeout_ms;
    tls_port = port;
    struct sockaddr_in sa = { 0 };
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = htons((uint16_t)port);
    int fd = strcmp(host, "127.0.0.1") || port == 443 ? -1 : socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof sa)) {
        if (fd >= 0) close(fd);
        snprintf(err, n, "fake: no TLS to %s port %d", host, port);
        return NULL;
    }
    capk__tls *t = malloc(sizeof *t);
    t->fd = fd;
    snprintf(proto, pn, "TLSv1.3 FAKE");
    return t;
}
int capk__tls_write(capk__tls *t, const void *p, size_t n, const char *host, char *err, size_t en)
{
    if (send(t->fd, p, n, MSG_NOSIGNAL) == (ssize_t)n) return 0;
    snprintf(err, en, "fake: cannot send to %s", host);
    return -1;
}
long capk__tls_read(capk__tls *t, void *p, size_t n, const char *host, char *err, size_t en)
{
    ssize_t k = recv(t->fd, p, n, 0);
    if (k > 0 || (k == 0 && !tls_cut)) return (long)k;
    snprintf(err, en, "TLS: failed with %s (cut)", host);
    return -1;
}
void capk__tls_close(capk__tls *t) { close(t->fd); free(t); }

/* ------------------------------------------------------------------ the server */

static int port;
static char last_request[2048];

/* what to answer, by the path asked for */
static void respond(int fd, const char *path)
{
    char buf[4096];
    if (!strcmp(path, "/hello")) {
        static const char r[] = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nX-Test:  spaced \r\n"
                                "\r\nhello\0world";
        send(fd, r, sizeof r - 1, MSG_NOSIGNAL);
    } else if (!strcmp(path, "/moved")) {
        snprintf(buf, sizeof buf, "HTTP/1.0 301 Moved Permanently\r\nlocation: /hello\r\n\r\n");
        send(fd, buf, strlen(buf), MSG_NOSIGNAL);
    } else if (!strcmp(path, "/big")) {           /* 1 MiB in small pieces */
        snprintf(buf, sizeof buf, "HTTP/1.0 200 OK\r\n\r\n");
        send(fd, buf, strlen(buf), MSG_NOSIGNAL);
        for (int i = 0; i < 1024; i++) {
            memset(buf, 'a' + i % 26, 1024);
            send(fd, buf, 1024, MSG_NOSIGNAL);
        }
    } else if (!strcmp(path, "/sized") || !strcmp(path, "/short")) {
        snprintf(buf, sizeof buf, "HTTP/1.0 200 OK\r\nContent-length: %d\r\n\r\nhello",
                 path[2] == 'i' ? 5 : 10);
        send(fd, buf, strlen(buf), MSG_NOSIGNAL);
    } else if (!strcmp(path, "/junk")) {
        send(fd, "hello there", 11, MSG_NOSIGNAL);
    } else if (!strcmp(path, "/nothing")) {
        /* close without a word */
    } else {                                      /* echo the request */
        snprintf(buf, sizeof buf, "HTTP/1.0 404 Not Found\r\n\r\n%s", last_request);
        send(fd, buf, strlen(buf), MSG_NOSIGNAL);
    }
}

static void *server(void *arg)
{
    int ls = *(int *)arg;
    for (;;) {
        int fd = accept(ls, NULL, NULL);
        if (fd < 0) return NULL;
        size_t n = 0;
        ssize_t k;
        while (n < sizeof last_request - 1 && (k = recv(fd, last_request + n, sizeof last_request - 1 - n, 0)) > 0) {
            n += (size_t)k;
            last_request[n] = 0;
            if (strstr(last_request, "\r\n\r\n")) break;
        }
        last_request[n] = 0;
        char path[256] = "";
        sscanf(last_request, "GET %255s", path);
        respond(fd, path);
        close(fd);
    }
}

/* ------------------------------------------------------------------ the client */

static capk_app app;
static int answered;
static capk_http_response got;
static char got_xtest[64], got_location[64];
static char got_url[256], got_error[256], got_headers[1024], got_tls[64], *got_body;

static void on_response(capk_app *a, void *user, const capk_http_response *r)
{
    CHECK(a == &app && user == &app, "fn gets the app and the user pointer");
    answered++;
    got = *r;
    snprintf(got_url, sizeof got_url, "%s", r->url);
    snprintf(got_error, sizeof got_error, "%s", r->error ? r->error : "");
    snprintf(got_headers, sizeof got_headers, "%s", r->headers);
    snprintf(got_tls, sizeof got_tls, "%s", r->tls ? r->tls : "(none)");
    free(got_body);
    got_body = malloc(r->size + 1);
    memcpy(got_body, r->body, r->size + 1);       /* the 0 after the body is part of the deal */
    CHECK(r->body[r->size] == 0, "the body is 0-terminated");
    if (!capk_http_header(r, "x-test", got_xtest, sizeof got_xtest)) strcpy(got_xtest, "(none)");
    if (!capk_http_header(r, "Location", got_location, sizeof got_location)) strcpy(got_location, "(none)");
    char small[4];
    if (capk_http_header(r, "X-TEST", small, sizeof small))
        CHECK(!strcmp(small, "spa"), "a value cut to the buffer: [%s]", small);
}

/* get url and run the "looper" until the answer comes */
static int get(const char *url)
{
    answered = 0;
    if (capk_http_get(&app, url, on_response, &app)) return -1;
    while (!answered) {
        struct pollfd p = { loop_fd, POLLIN, 0 };
        if (poll(&p, 1, 20000) != 1) { printf("FAIL: no answer for %s\n", url); failures++; return -1; }
        loop_cb(loop_fd, ALOOPER_EVENT_INPUT, loop_data);
    }
    CHECK(answered == 1, "one answer for %s, got %d", url, answered);
    return 0;
}

int main(void)
{
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa = { 0 };
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof sa;
    if (ls < 0 || bind(ls, (struct sockaddr *)&sa, sizeof sa) || listen(ls, 8)
        || getsockname(ls, (struct sockaddr *)&sa, &len)) {
        printf("net: SKIP: no loopback socket (%s)\n", strerror(errno));
        return 0;
    }
    port = ntohs(sa.sin_port);
    pthread_t t;
    pthread_create(&t, NULL, server, &ls);
    pthread_detach(t);
    char url[256];

    /* a response, its headers and a body with a 0 byte in it */
    snprintf(url, sizeof url, "http://127.0.0.1:%d/hello", port);
    get(url);
    CHECK(got.status == 200 && !got.error, "status %d error %s", got.status, got_error);
    CHECK(!strcmp(got_url, url), "url %s", got_url);
    CHECK(got.size == 11 && !memcmp(got_body, "hello\0world", 11), "body of %zu bytes", got.size);
    CHECK(!strcmp(got_headers, "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nX-Test:  spaced "),
          "headers [%s]", got_headers);
    CHECK(!strcmp(got_xtest, "spaced"), "x-test [%s]", got_xtest);   /* any case, trimmed */
    CHECK(!strcmp(got_location, "(none)"), "no location [%s]", got_location);
    CHECK(got.ms >= 0 && got.ms < 20000, "ms %d", got.ms);

    /* the request itself: HTTP/1.0, Host with the port, a fragment left out, "?" gets a "/" */
    snprintf(url, sizeof url, "http://127.0.0.1:%d/echo/a%%20b?x=1#frag", port);
    get(url);
    CHECK(got.status == 404, "status %d", got.status);
    char want[256];
    snprintf(want, sizeof want, "GET /echo/a%%20b?x=1 HTTP/1.0\r\nHost: 127.0.0.1:%d\r\n", port);
    CHECK(!strncmp(got_body, want, strlen(want)), "request [%.80s]", got_body);
    snprintf(url, sizeof url, "http://127.0.0.1:%d/a b\r\nX: 1\xc3\xa9", port);   /* stays one line */
    get(url);
    CHECK(!strncmp(got_body, "GET /a%20b%0D%0AX:%201%C3%A9 HTTP/1.0\r\n", 39), "request [%.50s]", got_body);
    snprintf(url, sizeof url, "http://127.0.0.1:%d?q", port);
    get(url);
    CHECK(!strncmp(got_body, "GET /?q HTTP/1.0\r\n", 18), "request [%.40s]", got_body);
    snprintf(url, sizeof url, "http://localhost:%d", port);   /* a name to look up, no path */
    get(url);
    snprintf(want, sizeof want, "GET / HTTP/1.0\r\nHost: localhost:%d\r\n", port);
    if (got.status) CHECK(!strncmp(got_body, want, strlen(want)), "request [%.60s]", got_body);
    else printf("net: note: localhost did not resolve here (%s)\n", got_error);

    /* a redirect is handed over as it is, Location found in any case */
    snprintf(url, sizeof url, "http://127.0.0.1:%d/moved", port);
    get(url);
    CHECK(got.status == 301 && got.size == 0, "status %d size %zu", got.status, got.size);
    CHECK(!strcmp(got_location, "/hello"), "location [%s]", got_location);

    /* a large body, sent in pieces */
    snprintf(url, sizeof url, "http://127.0.0.1:%d/big", port);
    get(url);
    int ok = got.size == 1 << 20;
    for (size_t i = 0; ok && i < got.size; i++) ok = got_body[i] == 'a' + (int)(i / 1024) % 26;
    CHECK(ok, "1 MiB body, got %zu bytes", got.size);

    /* failures still answer, with status 0 and a reason */
    static const struct { const char *path, *error; } bad[] = {
        { "/junk", "not an HTTP response" },
        { "/nothing", "empty response" },
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        snprintf(url, sizeof url, "http://127.0.0.1:%d%s", port, bad[i].path);
        get(url);
        CHECK(got.status == 0 && strstr(got_error, bad[i].error) && got.size == 0 && !*got_headers,
              "%s: status %d error [%s]", bad[i].path, got.status, got_error);
    }
    static const struct { const char *url, *error; } bad_urls[] = {
        { "https://127.0.0.1/", "fake: no TLS to 127.0.0.1 port 443" },
        { "ftp://example.com/", "not an http:// address" },
        { "example.com", "not an http:// address" },
        { "http://", "bad address" },
        { "http:///path", "bad address" },
        { "http://[::1", "bad address" },
        { "http://127.0.0.1:/", "bad address" },
        { "http://127.0.0.1:80abc/", "bad address" },
        { "http://a b/", "bad address" },
        { "http://user@host/", "bad address" },
        { "http://127.0.0.1:1/", "cannot connect to 127.0.0.1" },
        { "http://no-such-host.invalid/", "cannot look up no-such-host.invalid" },
    };
    for (size_t i = 0; i < sizeof bad_urls / sizeof *bad_urls; i++) {
        get(bad_urls[i].url);
        CHECK(got.status == 0 && strstr(got_error, bad_urls[i].error), "%s: status %d error [%s]",
              bad_urls[i].url, got.status, got_error);
        CHECK(!strcmp(got_url, bad_urls[i].url), "url %s", got_url);
    }

    /* https, through the fake TLS: the same response, with what TLS spoke; http has none */
    snprintf(url, sizeof url, "https://127.0.0.1:%d/hello", port);
    get(url);
    CHECK(got.status == 200 && got.size == 11 && !memcmp(got_body, "hello\0world", 12)
          && !strcmp(got_tls, "TLSv1.3 FAKE") && tls_port == port,
          "https: status %d size %zu tls %s port %d error [%s]", got.status, got.size, got_tls,
          tls_port, got_error);
    CHECK(!strncmp(last_request, "GET /hello HTTP/1.0\r\n", 21), "https request [%.40s]", last_request);
    snprintf(url, sizeof url, "http://127.0.0.1:%d/hello", port);
    get(url);
    CHECK(got.status == 200 && !strcmp(got_tls, "(none)"), "http has no tls: %s", got_tls);
    /* the connection cut instead of closed: the end if Content-Length is all there, or else
       an error */
    tls_cut = 1;
    static const struct { const char *path; int ok; } cut[] = {
        { "/sized", 1 }, { "/short", 0 }, { "/hello", 0 },
    };
    for (size_t i = 0; i < sizeof cut / sizeof *cut; i++) {
        snprintf(url, sizeof url, "https://127.0.0.1:%d%s", port, cut[i].path);
        get(url);
        if (cut[i].ok)
            CHECK(got.status == 200 && got.size == 5 && !strcmp(got_body, "hello") && !*got_error,
                  "%s cut: status %d size %zu error [%s]", cut[i].path, got.status, got.size, got_error);
        else
            CHECK(got.status == 0 && strstr(got_error, "(cut)") && !strcmp(got_tls, "(none)"),
                  "%s cut: status %d error [%s]", cut[i].path, got.status, got_error);
    }
    tls_cut = 0;

    /* several at once: each answers once */
    answered = 0;
    int asked = 0;
    for (int i = 0; i < 8; i++) {
        snprintf(url, sizeof url, "http://127.0.0.1:%d/hello", port);
        asked += capk_http_get(&app, url, on_response, &app) == 0;
    }
    while (answered < asked) {
        struct pollfd p = { loop_fd, POLLIN, 0 };
        if (poll(&p, 1, 20000) != 1) break;
        loop_cb(loop_fd, ALOOPER_EVENT_INPUT, loop_data);
    }
    CHECK(asked == 8 && answered == 8, "asked %d, answered %d", asked, answered);

    free(got_body);
    if (failures) { printf("net: %d failures\n", failures); return 1; }
    printf("net: all checks passed\n");
    return 0;
}
