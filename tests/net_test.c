/* runtime/net.c on the host: capk_http_get against a small server in this program, on
 * 127.0.0.1. The ALooper is faked: the test waits on the fd net.c registers and calls its
 * callback, as the main thread's looper would. */
#define TEST "net"
#include "check.h"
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
static char last_request[4096];
static char sent[1 << 20];                      /* the body of the last request */
static size_t nsent;

/* what to answer, by the path asked for */
static void respond(int fd, const char *path)
{
    char buf[8192];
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
    } else if (!strcmp(path, "/none")) {          /* a status without a body, said to be long */
        snprintf(buf, sizeof buf, "HTTP/1.0 204 No Content\r\nContent-Length: 9\r\n\r\n");
        send(fd, buf, strlen(buf), MSG_NOSIGNAL);
    } else if (!strcmp(path, "/slow")) {
        usleep(600000);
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
        sscanf(last_request, "%*s %255s", path);
        if (!strcmp(path, "/refused")) {          /* an answer before the body has come, and no more reading */
            static const char r[] = "HTTP/1.0 413 Too Large\r\nContent-Length: 3\r\n\r\nno!";
            send(fd, r, sizeof r - 1, MSG_NOSIGNAL);
            shutdown(fd, SHUT_RD);
            usleep(200000);
            close(fd);
            continue;
        }
        char *body = strstr(last_request, "\r\n\r\n"), *length = strstr(last_request, "\r\nContent-Length: ");
        size_t want = body && length && length < body ? strtoul(length + 18, NULL, 10) : 0;
        nsent = 0;
        if (body) {
            nsent = n - (size_t)(body + 4 - last_request);
            memcpy(sent, body + 4, nsent);
            body[4] = 0;
            while (nsent < want && nsent < sizeof sent && (k = recv(fd, sent + nsent, sizeof sent - nsent, 0)) > 0) nsent += (size_t)k;
        }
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

/* ask for url and run the "looper" until the answer comes */
static int ask(const char *url, const capk_http_request *q)
{
    answered = 0;
    if (q ? capk_http_send(&app, url, q, on_response, &app) : capk_http_get(&app, url, on_response, &app)) return -1;
    while (!answered) {
        struct pollfd p = { loop_fd, POLLIN, 0 };
        if (poll(&p, 1, 20000) != 1) { printf("FAIL: no answer for %s\n", url); fails++; return -1; }
        loop_cb(loop_fd, ALOOPER_EVENT_INPUT, loop_data);
    }
    CHECK(answered == 1, "one answer for %s, got %d", url, answered);
    return 0;
}

static int get(const char *url) { return ask(url, NULL); }

/* the request's line in the last request, whole and only once */
static int line_sent(const char *line)
{
    char all[256];
    snprintf(all, sizeof all, "\r\n%s\r\n", line);
    const char *at = strstr(last_request, all);
    return at && !strstr(at + 2, all);
}

static void test_send(void)
{
    char url[128], none[128];
    snprintf(url, sizeof url, "http://127.0.0.1:%d/hello", port);

    /* a body, with a type, headers of the app's and one in place of capk's */
    char json[] = "{\"a\": \"\xc3\xa9\"}", more[] = "Authorization: Bearer x.y\naccept: text/plain\r\n";
    capk_http_request q = { .headers = more, .type = "application/json", .body = json, .size = strlen(json) };
    ask(url, &q);
    CHECK(got.status == 200 && got.size == 11, "status %d, error %s", got.status, got_error);
    CHECK(!strncmp(last_request, "POST /hello HTTP/1.0\r\nHost: ", 28), "[%.60s]", last_request);
    CHECK(line_sent("Content-Length: 11") && line_sent("Content-Type: application/json") && line_sent("Authorization: Bearer x.y")
          && line_sent("accept: text/plain") && !strstr(last_request, "Accept: ") && line_sent("User-Agent: capk"), "[%s]", last_request);
    CHECK(nsent == 11 && !memcmp(sent, json, 11), "%zu bytes of a body", nsent);

    /* all of it is copied before it returns */
    answered = 0;
    CHECK(!capk_http_send(&app, url, &q, on_response, &app), "it does not start");
    memset(json, 'x', sizeof json - 1);
    memset(more, 'x', sizeof more - 1);
    while (!answered) {
        struct pollfd p = { loop_fd, POLLIN, 0 };
        if (poll(&p, 1, 20000) != 1) break;
        loop_cb(loop_fd, ALOOPER_EVENT_INPUT, loop_data);
    }
    CHECK(sent[0] == '{' && line_sent("Authorization: Bearer x.y"), "it was not copied");

    /* methods: with no body the length is said to be 0, but not for GET */
    ask(url, &(capk_http_request){ .method = "DELETE" });
    CHECK(!strncmp(last_request, "DELETE /hello ", 14) && line_sent("Content-Length: 0") && !strstr(last_request, "Content-Type"), "[%s]", last_request);
    ask(url, &(capk_http_request){ .body = "", .size = 0 });
    CHECK(!strncmp(last_request, "POST ", 5) && line_sent("Content-Length: 0"), "an empty body [%s]", last_request);
    ask(url, &(capk_http_request){ 0 });
    CHECK(!strncmp(last_request, "GET ", 4) && !strstr(last_request, "Content-"), "[%s]", last_request);

    /* a form */
    capk_http_field f[3] = { { .name = "a b", .value = "1&2=3+4%\r\n" }, { .name = "\xc3\xa9", .value = "~*-._Zz9" }, { .name = "none" } };
    ask(url, &(capk_http_request){ .fields = f, .nfields = 3 });
    static const char form[] = "a+b=1%262%3D3%2B4%25%0D%0A&%C3%A9=%7E*-._Zz9&none=";
    CHECK(nsent == sizeof form - 1 && !memcmp(sent, form, nsent), "form [%.*s]", (int)nsent, sent);
    CHECK(line_sent("Content-Type: application/x-www-form-urlencoded"), "[%s]", last_request);

    /* with a file: a name cannot end its quotes, and the bytes come as they are */
    f[1] = (capk_http_field){ .name = "up", .value = "a\"b\r\n.jpg", .file = "\0\r\n--x", .size = 6, .type = "image/jpeg" };
    ask(url, &(capk_http_request){ .fields = f, .nfields = 2 });
    char edge[64] = "", want[600];
    const char *at = strstr(last_request, "Content-Type: multipart/form-data; boundary=");
    if (at) sscanf(at + 44, "%63s", edge);
    int n = snprintf(want, sizeof want, "--%s\r\nContent-Disposition: form-data; name=\"a b\"\r\n\r\n1&2=3+4%%\r\n\r\n--%s\r\nContent-Disposition: form-data; "
                     "name=\"up\"; filename=\"a%%22b%%0D%%0A.jpg\"\r\nContent-Type: image/jpeg\r\n\r\n", edge, edge);
    memcpy(want + n, "\0\r\n--x", 6);
    n += 6;
    n += snprintf(want + n, sizeof want - (size_t)n, "\r\n--%s--\r\n", edge);
    CHECK(*edge && nsent == (size_t)n && !memcmp(sent, want, nsent), "multipart, %zu bytes, not %d: [%.*s]", nsent, n, (int)nsent, sent);

    /* a large one, and one that the server does not want all of */
    char *big = malloc(12 << 20);
    for (int i = 0; i < 12 << 20; i++) big[i] = (char)(i * 7 + i / 251);
    ask(url, &(capk_http_request){ .method = "PUT", .body = big, .size = 1000000 });
    CHECK(got.status == 200 && nsent == 1000000 && !memcmp(sent, big, nsent), "PUT: %d, %zu bytes", got.status, nsent);
    snprintf(none, sizeof none, "http://127.0.0.1:%d/refused", port);
    ask(none, &(capk_http_request){ .body = big, .size = 12 << 20 });
    CHECK(got.status == 413 || strstr(got_error, "cannot send") , "refused: %d %s", got.status, got_error);
    free(big);

    /* what is wrong is not sent, and says so */
    static const struct { capk_http_request q; const char *error; } bad[] = {
        { { .method = "GET /x HTTP/1.0\r\n" }, "bad method" }, { { .method = "" }, "bad method" }, { { .method = "ABCDEFGHIJKLMNOPQ" }, "bad method" },
        { { .headers = "no colon" }, "bad header: no" }, { { .headers = "A b: c" }, "bad header: A" }, { { .headers = "A: b\x01" }, "bad header: A" },
        { { .headers = ": x" }, "bad header" }, { { .headers = "A: b\ncontent-length: 3" }, "Content-Length is not" }, { { .headers = "Host: x" }, "Host is not" },
        { { .type = "a\r\nB: c", .body = "x", .size = 1 }, "bad Content-Type" } };
    last_request[0] = 0;
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        ask(url, &bad[i].q);
        CHECK(got.status == 0 && strstr(got_error, bad[i].error), "bad %zu: %d [%s]", i, got.status, got_error);
    }
    f[1].type = "a\nb";
    ask(url, &(capk_http_request){ .fields = f, .nfields = 2 });
    CHECK(strstr(got_error, "bad type"), "a file's type [%s]", got_error);
    CHECK(!last_request[0], "something was sent: [%s]", last_request);

    /* the app's time to wait; and answers that have no body, on a connection that is cut */
    snprintf(none, sizeof none, "http://127.0.0.1:%d/slow", port);
    ask(none, &(capk_http_request){ .timeout_ms = 150 });
    CHECK(got.status == 0 && got.ms >= 140 && got.ms < 550, "timeout: %d after %d ms", got.status, got.ms);
    tls_cut = 1;
    snprintf(none, sizeof none, "https://127.0.0.1:%d/none", port);
    ask(none, &(capk_http_request){ .method = "DELETE" });
    CHECK(got.status == 204 && got.size == 0, "204: %d [%s]", got.status, got_error);
    snprintf(none, sizeof none, "https://127.0.0.1:%d/short", port);
    ask(none, &(capk_http_request){ .method = "HEAD" });
    CHECK(got.status == 200, "HEAD: %d [%s]", got.status, got_error);
    tls_cut = 0;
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

    /* fails still answer, with status 0 and a reason */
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

    test_send();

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
    if (fails) { printf("net: %d fails\n", fails); return 1; }
    printf("net: all checks passed\n");
    return 0;
}
