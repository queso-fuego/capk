/* apps/share's server on the host: a real one on 127.0.0.1, over a directory made here, and
 * requests like a browser's and unlike. share_test DIR */
#define TEST "share"
#include "check.h"
#include "server.h"
#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#define KEY "0123456789abcdef0123456789abcdef"
#define COOKIE "Cookie: a=b; share=" KEY "; c=d\r\n"
#define PAGE "<!DOCTYPE html>the page"

/* ------------------------------------------------------------------ the server */

static char root[512];
static int port;
static share_config cfg;
static int stop_pipe[2];
static pthread_t thread;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int told[SHARE_FAILED + 1];
static share_event last;

static void tell(void *user, const share_event *e)
{
    (void)user;
    pthread_mutex_lock(&lock);
    told[e->what]++;
    last = *e;
    pthread_mutex_unlock(&lock);
}
static int count(int what)
{
    pthread_mutex_lock(&lock);
    int n = told[what];
    pthread_mutex_unlock(&lock);
    return n;
}
static int wait_count(int what, int n)
{
    for (int i = 0; i < 500 && count(what) < n; i++) usleep(10000);
    return count(what) == n;
}

static void *serve(void *arg) { (void)arg; share_serve(&cfg); return NULL; }
static void start(void)
{
    port = 18080;
    cfg = (share_config){ .root = root, .code = "482913", .key = KEY, .page = PAGE, .page_size = strlen(PAGE), .tell = tell };
    cfg.listener = share_listen(htonl(INADDR_LOOPBACK), &port);
    if (cfg.listener < 0 || pipe(stop_pipe)) { perror("share_listen"); exit(1); }
    cfg.stop = stop_pipe[0];
    memset(told, 0, sizeof told);
    pthread_create(&thread, NULL, serve, NULL);
}
static void stop(void)
{
    if (write(stop_pipe[1], "", 1) != 1) exit(1);
    pthread_join(thread, NULL);
    close(stop_pipe[0]);
    close(stop_pipe[1]);
}

/* ------------------------------------------------------------------ the browser */

static int dial(void)
{
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((uint16_t)port);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct timeval t = { 5, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
    if (connect(fd, (struct sockaddr *)&a, sizeof a)) { perror("connect"); exit(1); }
    return fd;
}

static void put(int fd, const void *p, size_t n)
{
    for (const char *s = p; n;) {
        ssize_t k = send(fd, s, n, MSG_NOSIGNAL);
        if (k <= 0) return;
        s += k;
        n -= (size_t)k;
    }
}

static char *reply, *body;              /* the last answer, and where its body starts */
static size_t reply_size, body_size;
static int status;

static int finish(int fd)               /* reads the answer to its end: the status */
{
    size_t cap = 0;
    ssize_t k;
    reply_size = 0;
    do {
        if (reply_size + 65536 + 1 > cap) reply = realloc(reply, cap = 2 * cap + 65536 + 1);
        k = recv(fd, reply + reply_size, cap - reply_size - 1, 0);
        if (k > 0) reply_size += (size_t)k;
    } while (k > 0);
    close(fd);
    reply[reply_size] = 0;
    body = strstr(reply, "\r\n\r\n");
    body = body ? body + 4 : reply + reply_size;
    body_size = reply_size - (size_t)(body - reply);
    status = !strncmp(reply, "HTTP/1.1 ", 9) ? atoi(reply + 9) : 0;
    if (k < 0) status = -1;             /* cut off, or nothing for 5 seconds */
    return status;
}

__attribute__((format(printf, 1, 2)))
static int ask(const char *fmt, ...)    /* a request without a body; its "\r\n" at the end comes here */
{
    char s[12000];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s, sizeof s - 3, fmt, ap);
    va_end(ap);
    strcpy(s + n, "\r\n");
    int fd = dial();
    put(fd, s, strlen(s));
    return finish(fd);
}
static int get(const char *path, const char *headers) { return ask("GET %s HTTP/1.1\r\nHost: x\r\n" COOKIE "%s", path, headers); }
static int log_in(const char *code)
{
    return ask("POST /login HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", strlen(code), code);
}
static int upload(const char *path, const void *d, size_t n)
{
    char head[2048];
    snprintf(head, sizeof head, "PUT /files/%s HTTP/1.1\r\n" COOKIE "Content-Length: %zu\r\n\r\n", path, n);
    int fd = dial();
    put(fd, head, strlen(head));
    put(fd, d, n);
    return finish(fd);
}
static int has(const char *what) { return strstr(reply, what) != NULL; }

static int file_is(const char *name, const void *d, size_t n)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", root, name);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char *p = malloc(n + 1);
    int ok = fread(p, 1, n + 1, f) == n && !memcmp(p, d, n);
    fclose(f);
    free(p);
    return ok;
}
static int files_in(const char *name)   /* hidden ones too */
{
    char path[1024];
    int n = 0;
    snprintf(path, sizeof path, "%s/%s", root, name);
    DIR *d = opendir(path);
    while (d && readdir(d)) n++;
    if (d) closedir(d);
    return n - 2;
}
static void make(const char *name, const void *d, size_t n)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", root, name);
    if (d) write_file(path, d, n);
    else if (mkdir(path, 0777)) { perror(path); exit(1); }
}

/* ------------------------------------------------------------------ the tests */

static void test_door(void)
{
    CHECK(ask("GET / HTTP/1.1\r\n") == 200 && !strcmp(body, PAGE) && has("Content-Security-Policy:"), "the page: %d", status);
    CHECK(ask("GET /list HTTP/1.1\r\n") == 401, "a list without the code: %d", status);
    CHECK(ask("GET /files/a.txt HTTP/1.1\r\n") == 401 && !has("hello"), "a file without the code: %d", status);
    CHECK(ask("PUT /files/new HTTP/1.1\r\nContent-Length: 0\r\n") == 401, "an upload without the code: %d", status);
    CHECK(ask("GET /list HTTP/1.1\r\nCookie: share=%.31s0\r\n", KEY) == 401, "a wrong cookie: %d", status);
    CHECK(ask("GET /list HTTP/1.1\r\nCookie: share=\r\n") == 401, "an empty cookie: %d", status);
    CHECK(ask("GET /list HTTP/1.1\r\nCookie: xshare=" KEY "\r\n") == 401, "another name's cookie: %d", status);
    CHECK(log_in("000000") == 403 && !has("Set-Cookie"), "a wrong code: %d", status);
    CHECK(log_in("48291") == 403 && log_in("") == 403 && log_in("4829130") == 403, "half a code: %d", status);
    CHECK(log_in("482913") == 204 && has("Set-Cookie: share=" KEY "; Path=/; HttpOnly; SameSite=Strict\r\n"),
          "the code: %d", status);
    CHECK(count(SHARE_SIGNED_IN) == 1 && count(SHARE_LOCKED) == 0, "what was told");
    for (int i = 0; i < 4; i++) log_in("111111");
    CHECK(log_in("482913") == 204, "four wrong codes, then the right one: %d", status);
    /* the code in pieces, as a slow network brings it */
    int fd = dial();
    put(fd, "POST /login HTTP/1.1\r\nContent-Length: 6\r\n\r", 42);
    usleep(50000);
    put(fd, "\n482", 4);
    usleep(50000);
    put(fd, "913", 3);
    CHECK(finish(fd) == 204, "the code in pieces: %d", status);
}

static void test_lock(void)
{
    for (int i = 0; i < 5; i++) CHECK(log_in("111111") == 403, "wrong code %d: %d", i, status);
    CHECK(log_in("482913") == 429, "the right code after five wrong ones: %d", status);
    CHECK(count(SHARE_LOCKED) == 1, "that is told");
    CHECK(get("/list", "") == 200, "who is in stays in: %d", status);
}

static void test_list(void)
{
    CHECK(get("/list", "") == 200 && has("application/json"), "the list: %d", status);
    CHECK(*body == '[' && body[body_size - 1] == ']', "not a list: %s", body);
    CHECK(has("{\"dir\":true,") && has("\"name\":\"sub\"}"), "no folder: %s", body);
    CHECK(has("{\"dir\":false,\"size\":5,\"time\":") && has("\"name\":\"a.txt\"}"), "no file: %s", body);
    CHECK(has("\"name\":\"q\\\"\\\\\\u0001\xc3\xa9.txt\"}"), "a name with a quote, a backslash and more: %s", body);
    CHECK(!has(".hidden") && !has("\"..\""), "hidden names: %s", body);
    CHECK(get("/list/sub", "") == 200 && has("\"name\":\"deep\""), "a folder's list: %d", status);
    CHECK(get("/list/empty", "") == 200 && !strcmp(body, "[]"), "an empty folder: %s", body);
    CHECK(get("/list/none", "") == 404 && get("/list/a.txt", "") == 404, "no folder: %d", status);
}

static void test_files(void)
{
    CHECK(get("/files/a.txt", "") == 200 && !strcmp(body, "hello") && has("Content-Type: text/plain"), "a file: %d", status);
    CHECK(has("Content-Length: 5\r\n") && has("Content-Disposition: inline"), "its headers: %s", reply);
    char tag[64] = "", more[256];
    sscanf(strstr(reply, "ETag: ") ? strstr(reply, "ETag: ") : "", "ETag: %63s", tag);
    CHECK(get("/files/x.html", "") == 200 && has("application/octet-stream") && has("Content-Disposition: attachment")
          && has("nosniff"), "HTML is not shown by the browser: %s", reply);
    CHECK(get("/files/q%22%5c%01%c3%a9.txt", "") == 400, "a name with a control character: %d", status);
    CHECK(get("/files/b%20%25%C3%A9.bin?x=/../", "") == 200 && !strcmp(body, "odd")
          && has("filename*=UTF-8''%62%20%25%C3%A9%2E%62%69%6E"), "an encoded name: %d %s", status, reply);
    CHECK(get("/files/none.bin", "") == 200 && !body_size, "an empty file: %d", status);
    CHECK(wait_count(SHARE_DONE, count(SHARE_STARTED)), "all downloads end");

    CHECK(get("/files/a.txt", "Range: bytes=1-3\r\n") == 206 && !strcmp(body, "ell") && has("Content-Range: bytes 1-3/5\r\n"),
          "a range: %d %s", status, body);
    CHECK(get("/files/a.txt", "range:bytes=3-\r\n") == 206 && !strcmp(body, "lo"), "from 3 on: %d %s", status, body);
    CHECK(get("/files/a.txt", "Range: bytes=-2\r\n") == 206 && !strcmp(body, "lo"), "the last two: %d %s", status, body);
    CHECK(get("/files/a.txt", "Range: bytes=-99\r\n") == 206 && !strcmp(body, "hello"), "the last 99: %d %s", status, body);
    CHECK(get("/files/a.txt", "Range: bytes=2-99\r\n") == 206 && !strcmp(body, "llo"), "2 to 99: %d %s", status, body);
    CHECK(get("/files/a.txt", "Range: bytes=5-\r\n") == 416 && has("bytes */5"), "past the end: %d", status);
    CHECK(get("/files/a.txt", "Range: bytes=-0\r\n") == 416, "the last none: %d", status);
    CHECK(get("/files/none.bin", "Range: bytes=0-\r\n") == 416, "part of an empty file: %d", status);
    CHECK(get("/files/a.txt", "Range: bytes=0-1,3-4\r\n") == 200 && get("/files/a.txt", "Range: bytes=-\r\n") == 200
          && get("/files/a.txt", "Range: bytes=x-2\r\n") == 200 && get("/files/a.txt", "Range: bytes=1\r\n") == 200,
          "ranges it does not do: %d", status);
    snprintf(more, sizeof more, "Range: bytes=1-\r\nIf-Range: %s\r\n", tag);
    CHECK(*tag && get("/files/a.txt", more) == 206, "If-Range with the tag %s: %d", tag, status);
    CHECK(get("/files/a.txt", "Range: bytes=1-\r\nIf-Range: \"0\"\r\n") == 200 && !strcmp(body, "hello"),
          "If-Range with another tag: %d", status);
}

/* root is DIR/root, and DIR/secret is what nobody may get at */
static void test_escapes(void)
{
    static const char *const paths[] = {
        "../secret", "%2e%2e/secret", "sub/../../secret", "sub/%2E./%2e%2e/secret", "/../secret", "sub//deep",
        "sub%2f..%2f..%2fsecret", "./a.txt", ".hidden", "sub/.hidden", "a.txt%00", "a.txt/", "", "%", "%4", "%zz", "a%0d%0ab",
    };
    char p[128];
    for (size_t i = 0; i < sizeof paths / sizeof *paths; i++) {
        snprintf(p, sizeof p, "/files/%s", paths[i]);
        CHECK((get(p, "") == 404 || status == 400) && !has("secret"), "GET %s: %d", p, status);
        CHECK(upload(paths[i], "x", 1) == 404 || status == 400, "PUT %s: %d", p, status);
        if (!*paths[i]) continue;
        snprintf(p, sizeof p, "/list/%s", paths[i]);
        CHECK(get(p, "") == 404 || status == 400, "GET %s: %d", p, status);
    }
    CHECK(get("/files/sub", "") == 404, "a folder as a file: %d", status);
}

static void test_uploads(void)
{
    int n = files_in("up");
    CHECK(upload("up/new%20one.txt", "first", 5) == 201 && !strcmp(body, "{\"name\":\"new one.txt\"}")
          && file_is("up/new one.txt", "first", 5), "an upload: %d %s", status, body);
    CHECK(!strcmp(last.path, "up/new one.txt") && last.up && last.what == SHARE_DONE, "what is told: %s", last.path);
    CHECK(upload("up/new%20one.txt", "second", 6) == 201 && has("new one (1).txt") && file_is("up/new one (1).txt", "second", 6)
          && file_is("up/new one.txt", "first", 5), "the same name again: %d %s", status, body);
    CHECK(!strcmp(last.path, "up/new one (1).txt"), "what is told: %s", last.path);
    CHECK(upload("up/noext", "a", 1) == 201 && upload("up/noext", "b", 1) == 201 && file_is("up/noext (1)", "b", 1),
          "no extension: %d %s", status, body);
    CHECK(upload("up/empty", "", 0) == 201 && file_is("up/empty", "", 0), "an empty file: %d", status);
    CHECK(upload("up/a%3Ab%3F.txt", "x", 1) == 201 && file_is("up/a_b_.txt", "x", 1), "characters Android has no names with: %d", status);
    CHECK(upload("top.txt", "x", 1) == 201 && file_is("top.txt", "x", 1), "at the top: %d", status);
    CHECK(upload("none/x", "x", 1) == 404 && upload("a.txt/x", "x", 1) == 404, "into no folder: %d", status);
    char name[400];
    memset(name, 'n', sizeof name);
    memcpy(name, "up/", 3);
    name[3 + 240] = 0;
    CHECK(upload(name, "x", 1) == 201 && upload(name, "x", 1) == 201, "a long name, twice: %d", status);
    name[3 + 240] = 'n';
    name[3 + 241] = 0;
    CHECK(upload(name, "x", 1) == 400, "a name that is too long: %d", status);
    n += 8;
    CHECK(files_in("up") == n, "%d files, not %d", files_in("up"), n);

    CHECK(ask("PUT /files/up/x HTTP/1.1\r\n" COOKIE) == 411, "no length: %d", status);
    CHECK(ask("PUT /files/up/x HTTP/1.1\r\n" COOKIE "Content-Length: 3\r\nTransfer-Encoding: chunked\r\n") == 411, "chunks: %d", status);
    CHECK(ask("PUT /files/up/x HTTP/1.1\r\n" COOKIE "Content-Length: -3\r\n") == 400
          && ask("PUT /files/up/x HTTP/1.1\r\n" COOKIE "Content-Length: 99999999999999999999\r\n") == 400, "nonsense lengths: %d", status);
    CHECK(ask("PUT /list/up HTTP/1.1\r\n" COOKIE "Content-Length: 0\r\n") == 405
          && ask("DELETE /files/a.txt HTTP/1.1\r\n" COOKIE) == 405, "what cannot be done: %d", status);

    /* curl waits for this before it sends a large body */
    int fd = dial();
    char s[512];
    snprintf(s, sizeof s, "PUT /files/up/expect HTTP/1.1\r\n" COOKIE "Content-Length: 4\r\nExpect: 100-continue\r\n\r\n");
    put(fd, s, strlen(s));
    ssize_t k = recv(fd, s, sizeof s - 1, 0);
    s[k > 0 ? k : 0] = 0;
    CHECK(!strcmp(s, "HTTP/1.1 100 Continue\r\n\r\n"), "100-continue: %s", s);
    put(fd, "body", 4);
    CHECK(finish(fd) == 201 && file_is("up/expect", "body", 4), "and then: %d", status);
    n++;

    /* the browser goes away in the middle: nothing is left */
    int failed = count(SHARE_FAILED);
    fd = dial();
    snprintf(s, sizeof s, "PUT /files/up/cut HTTP/1.1\r\n" COOKIE "Content-Length: 1000\r\n\r\npart");
    put(fd, s, strlen(s));
    usleep(50000);
    CHECK(files_in("up") == n + 1 && get("/list/up", "") == 200 && !has("cut"), "a file that is not whole is hidden");
    close(fd);
    CHECK(wait_count(SHARE_FAILED, failed + 1) && files_in("up") == n, "a cut upload leaves %d files, not %d", files_in("up"), n);

    /* refused, and the answer still arrives though the browser sends on */
    size_t size = 8 << 20;
    char *big = calloc(1, size);
    CHECK(upload("none/big", big, size) == 404 && has("no such"), "the refusal of a large upload: %d", status);
    free(big);
}

/* large files both ways, with others served meanwhile */
static void test_many(void)
{
    size_t size = 40 << 20;
    char *big = malloc(size), s[512];
    for (size_t i = 0; i < size; i++) big[i] = (char)(i * 2654435761u >> 13);
    make("big.bin", big, size);
    int slow = dial();                  /* asks for it and does not read yet */
    put(slow, s, (size_t)snprintf(s, sizeof s, "GET /files/big.bin HTTP/1.1\r\n" COOKIE "\r\n"));
    int half = dial();                  /* sends half of one */
    put(half, s, (size_t)snprintf(s, sizeof s, "PUT /files/up/half.bin HTTP/1.1\r\n" COOKIE "Content-Length: %zu\r\n\r\n", size));
    put(half, big, size / 2);
    int idle[40];                       /* more than the server takes at once, and silent */
    for (int i = 0; i < 20; i++) idle[i] = dial();
    CHECK(get("/files/a.txt", "") == 200 && !strcmp(body, "hello"), "a small file meanwhile: %d", status);
    CHECK(upload("up/big.bin", big, size) == 201 && file_is("up/big.bin", big, size), "a large upload meanwhile: %d", status);
    for (int i = 20; i < 40; i++) idle[i] = dial();
    CHECK(finish(slow) == 200 && body_size == size && !memcmp(body, big, size), "the slow download: %d, %zu bytes", status, body_size);
    put(half, big + size / 2, size - size / 2);
    CHECK(finish(half) == 201 && file_is("up/half.bin", big, size), "the other half: %d", status);
    for (int i = 0; i < 40; i++) close(idle[i]);
    CHECK(get("/list", "") == 200, "after a crowd: %d", status);
    CHECK(count(SHARE_MOVED) > 0 || size < 1 << 20, "progress is told");

    /* the rest of a download that broke off */
    CHECK(get("/files/big.bin", "Range: bytes=30000000-\r\n") == 206 && body_size == size - 30000000
          && !memcmp(body, big + 30000000, body_size), "the rest: %d", status);
    free(big);
}

static void test_nonsense(void)
{
    CHECK(ask("hello\r\n") == 400 && ask("GET\r\n") == 400 && ask("GET / \r\n") == 400 && ask(" / HTTP/1.1\r\n") == 401,
          "no request: %d", status);
    CHECK(ask("GET http://x/ HTTP/1.1\r\n") == 400 && ask("GET / HTTP/2.0\r\n") == 400, "another protocol: %d", status);
    char *s = malloc(10001);
    memset(s, 'a', 10000);
    s[10000] = 0;
    CHECK(ask("GET / HTTP/1.1\r\nX: %s\r\n", s) == 431, "a long header: %d", status);
    CHECK(ask("GET /files/%.1100s HTTP/1.1\r\n" COOKIE, s) >= 400, "a long path: %d", status);
    free(s);
    /* requests with bytes changed: whatever the answer, the server goes on */
    static const char *const good[] = {
        "GET /files/b%20%25%C3%A9.bin HTTP/1.1\r\n" COOKIE "Range: bytes=1-2\r\nIf-Range: \"x\"\r\n\r\n",
        "PUT /files/junk/x%20y HTTP/1.1\r\n" COOKIE "Content-Length: 4\r\nExpect: 100-continue\r\n\r\nbody",
        "POST /login HTTP/1.1\r\nContent-Length: 6\r\n\r\n482913", "GET /list/sub HTTP/1.1\r\n" COOKIE "\r\n",
    };
    unsigned seed = 1;
    for (int i = 0; i < 4000; i++) {
        char r[512];
        size_t n = strlen(good[i % 4]);
        memcpy(r, good[i % 4], n);
        for (int k = 0; k < 1 + i % 3; k++) {
            seed = seed * 1103515245 + 12345;
            r[(seed >> 8) % n] = seed >> 20 & 1 ? (char)(seed >> 16) : " \r\n%/.:-0;\""[(seed >> 16) % 11];
        }
        int fd = dial();
        put(fd, r, n);
        shutdown(fd, SHUT_WR);
        char in[256];
        while (recv(fd, in, sizeof in, 0) > 0) {}
        close(fd);
    }
    CHECK(get("/files/a.txt", "") == 200 && !strcmp(body, "hello"), "after the nonsense: %d", status);
}

static void test_stop(void)
{
    char s[512];
    int n = files_in("up"), failed = count(SHARE_FAILED), second = port, taken;
    int down = dial(), up = dial();
    put(down, s, (size_t)snprintf(s, sizeof s, "GET /files/big.bin HTTP/1.1\r\n" COOKIE "\r\n"));
    put(up, s, (size_t)snprintf(s, sizeof s, "PUT /files/up/never HTTP/1.1\r\n" COOKIE "Content-Length: 1000\r\n\r\npart"));
    usleep(100000);
    taken = share_listen(htonl(INADDR_LOOPBACK), &second);
    CHECK(taken >= 0 && second > port, "the next port while this one is taken: %d", second);
    close(taken);
    stop();
    CHECK(count(SHARE_FAILED) == failed + 2, "both transfers fail: %d", count(SHARE_FAILED) - failed);
    CHECK(files_in("up") == n, "the upload leaves nothing");
    CHECK(finish(down) && finish(up) <= 0, "and the browsers see an end");
    int was = port;
    start();                            /* the same port at once: what is bookmarked goes on working */
    CHECK(port == was, "port %d, not %d", port, was);
    CHECK(get("/list", "") == 200, "a second run: %d", status);
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    snprintf(root, sizeof root, "%s", argv[1]);
    make("secret", "secret", 6);
    make("root", NULL, 0);
    snprintf(root, sizeof root, "%s/root", argv[1]);
    static const char *const dirs[] = { "sub", "sub/deep", "empty", "up", "junk" };
    for (int i = 0; i < 5; i++) make(dirs[i], NULL, 0);
    make("a.txt", "hello", 5);
    make("x.html", "<script>", 8);
    make("none.bin", "", 0);
    make("b %\xc3\xa9.bin", "odd", 3);
    make("q\"\\\x01\xc3\xa9.txt", "q", 1);
    make(".hidden", "secret", 6);
    make("sub/.hidden", "secret", 6);

    start();
    test_door();
    test_list();
    test_files();
    test_escapes();
    test_uploads();
    test_many();
    test_nonsense();
    test_stop();
    test_lock();
    stop();
    free(reply);
    if (fails) { printf("share: %d of %d checks failed\n", fails, checks); return 1; }
    printf("ok   share: all %d checks passed (ASan + UBSan)\n", checks);
    return 0;
}
