/* share's web server (server.h). What it answers:
 *
 *   GET  /              the page (assets/page.html), which asks for the rest
 *   POST /login         the code, as the body: 204 and the cookie that all below needs
 *   GET  /list/DIR      what is in a directory, as JSON
 *   GET  /files/PATH    a file, or a Range of it
 *   PUT  /files/PATH    the body becomes a new file; if the name is taken, as "name (1).ext".
 *                       The answer says which
 *
 * Names that start with a dot are not shown, read or written, "..", of course, included. Each
 * connection carries one request. An upload grows in a hidden file beside its place and gets its
 * name once it is whole. */
#include "server.h"
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_CONNS 32
#define MAX_HEAD 8192
#define MAX_PATH 1024                   /* of share_event.path */
#define MAX_NAME 240                    /* 255, less what ".part31-" or " (999)" adds */
#define CHUNK (256 << 10)               /* what one browser gets or gives before the next one's turn */
#define HEAD_MS 10000                   /* for a whole request to come */
#define STALL_MS 60000                  /* for a transfer to move at all */
#define LINGER_MS 10000                 /* for the browser to close, after the answer */
#define TELL_MS 200                     /* from one SHARE_MOVED to the next */
#define TRIES 5                         /* wrong codes in a row, and then a wait */
#define LOCK_MS 30000

enum { FREE, HEAD, CODE, UPLOAD, SEND, LINGER };
typedef struct {
    int state, fd;
    char peer[16];
    int64_t deadline;
    char in[MAX_HEAD + 1];              /* the request's head, and what came with it */
    size_t in_size, head_size;
    char *out;                          /* the answer: its head, and its body if that is no file */
    size_t out_size, out_sent;
    /* the file on its way */
    int file;                           /* -1: none */
    int up, id;
    char path[MAX_PATH];
    char part[MAX_PATH + 300];          /* an upload's hidden file, "" if there is none */
    off_t at;                           /* in the file */
    int64_t left, total, told;
} conn;

typedef struct {
    const share_config *cfg;
    conn conns[MAX_CONNS];
    int ids, wrong;
    int64_t locked;                     /* no code is looked at until then */
    char chunk[CHUNK];
} server;

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void tell(server *s, conn *c, int what)
{
    share_event e = { .what = what };
    memcpy(e.peer, c->peer, sizeof e.peer);
    if (what >= SHARE_STARTED) {
        e.id = c->id;
        e.up = c->up;
        e.done = c->total - c->left;
        e.total = c->total;
        memcpy(e.path, c->path, sizeof e.path);
    }
    c->told = now_ms();
    s->cfg->tell(s->cfg->user, &e);
}

/* ------------------------------------------------------------------ the answer */

typedef struct { char *p; size_t n, cap; int failed; } text;

static void add(text *t, const char *s, size_t n)
{
    if (t->n + n > t->cap) {
        size_t cap = 2 * (t->n + n) + 1024;
        char *p = t->failed ? NULL : realloc(t->p, cap);
        if (!p) { t->failed = 1; return; }
        t->p = p;
        t->cap = cap;
    }
    memcpy(t->p + t->n, s, n);
    t->n += n;
}

__attribute__((format(printf, 2, 3)))
static void addf(text *t, const char *fmt, ...)
{
    char s[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    if (n < 0 || n >= (int)sizeof s) t->failed = 1;
    else add(t, s, (size_t)n);
}

static void add_json(text *t, const char *s)
{
    add(t, "\"", 1);
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch < ' ') addf(t, "\\u%04x", ch);
        else if (ch == '"' || ch == '\\') addf(t, "\\%c", ch);
        else add(t, s, 1);
    }
    add(t, "\"", 1);
}

/* the file it had, if any, is done with: an upload that is not whole goes */
static void drop_file(server *s, conn *c)
{
    if (c->file < 0) return;
    close(c->file);
    c->file = -1;
    if (*c->part) unlink(c->part);
    *c->part = 0;
    tell(s, c, SHARE_FAILED);
}

static void hang_up(server *s, conn *c)
{
    drop_file(s, c);
    close(c->fd);
    free(c->out);
    c->out = NULL;
    c->state = FREE;
}

/* extra: more header lines, each with its "\r\n". size: of the body, which may be a file's */
static void start_answer(text *t, int status, const char *type, const char *extra, int64_t size)
{
    static const struct { int status; const char *name; } names[] = {
        { 200, "OK" }, { 201, "Created" }, { 204, "No Content" }, { 206, "Partial Content" },
        { 400, "Bad Request" }, { 401, "Unauthorized" }, { 403, "Forbidden" }, { 404, "Not Found" },
        { 405, "Method Not Allowed" }, { 411, "Length Required" },
        { 416, "Range Not Satisfiable" }, { 429, "Too Many Requests" },
        { 431, "Request Header Fields Too Large" }, { 500, "Internal Server Error" },
        { 507, "Insufficient Storage" },
    };
    const char *name = "Error";
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (names[i].status == status) name = names[i].name;
    addf(t, "HTTP/1.1 %d %s\r\nConnection: close\r\nX-Content-Type-Options: nosniff\r\n"
         "Referrer-Policy: no-referrer\r\n", status, name);
    if (status != 204) addf(t, "Content-Type: %s\r\nContent-Length: %lld\r\n", type, (long long)size);
    add(t, extra, strlen(extra));
    add(t, "\r\n", 2);
}

static void send_text(server *s, conn *c, text *t)
{
    if (t->failed) { free(t->p); hang_up(s, c); return; }
    c->out = t->p;
    c->out_size = t->n;
    c->out_sent = 0;
    c->state = SEND;
    c->deadline = now_ms() + STALL_MS;
}

static void answer(server *s, conn *c, int status, const char *type, const char *extra,
                   const char *body, size_t size)
{
    text t = { 0 };
    start_answer(&t, status, type, extra, (int64_t)size);
    add(&t, body, size);
    send_text(s, c, &t);
}

/* a sentence, which the page shows as it is */
static void refuse(server *s, conn *c, int status, const char *why)
{
    answer(s, c, status, "text/plain; charset=utf-8", "", why, strlen(why));
}

static void refuse_errno(server *s, conn *c, int e)
{
    switch (e) {
    case ENOENT: case ENOTDIR:
        refuse(s, c, 404, "There is no such file or folder on the phone.");
        break;
    case EACCES: case EPERM:
        refuse(s, c, 403, *c->in == 'P' ? "The phone does not allow this file in this folder. Download takes any file."
               : "The phone does not let Share see this. If it shows ALLOW FILES, tap that.");
        break;
    case ENOSPC: case EDQUOT: case EFBIG:
        refuse(s, c, 507, "The phone has no room for this file.");
        break;
    default:
        refuse(s, c, 500, strerror(e));
    }
}

/* ------------------------------------------------------------------ the request */

/* a header's value, and how long it is; NULL if there is none */
static const char *header(const conn *c, const char *name, size_t *n)
{
    size_t len = strlen(name);
    for (const char *h = strstr(c->in, "\r\n"); h && h[2] != '\r'; h = strstr(h, "\r\n")) {
        h += 2;
        if (strncasecmp(h, name, len) || h[len] != ':') continue;
        h += len + 1;
        h += strspn(h, " \t");
        *n = strcspn(h, "\r");
        while (*n && (h[*n - 1] == ' ' || h[*n - 1] == '\t')) --*n;
        return h;
    }
    return NULL;
}

/* a number that is all of the n bytes at s, or -1 */
static int64_t number(const char *s, size_t n)
{
    int64_t v = 0;
    if (!n || n > 18) return -1;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        v = v * 10 + s[i] - '0';
    }
    return v;
}

static int hex(char ch)
{
    const char *at = ch ? strchr("0123456789abcdef", ch | 0x20) : NULL;
    return at ? (int)(at - "0123456789abcdef") : -1;
}

/* the n bytes at s, %-decoded, into d; 0 if they do not fit or are not text */
static int decode(char *d, size_t size, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        int ch = (unsigned char)s[i];
        if (ch == '%') {
            int a = i + 2 < n ? hex(s[i + 1]) : -1, b = a >= 0 ? hex(s[i + 2]) : -1;
            if (b < 0) return 0;
            ch = a << 4 | b;
            i += 2;
        }
        if (ch < ' ' || ch == 0x7f || size < 2) return 0;
        *d++ = (char)ch;
        size--;
    }
    *d = 0;
    return 1;
}

/* a path inside the root: names between single slashes, none of which starts with a dot */
static int safe(const char *path)
{
    for (;;) {
        size_t n = strcspn(path, "/");
        if (!n || *path == '.') return 0;
        if (!path[n]) return 1;
        path += n + 1;
    }
}

static int same(const char *a, const char *b, size_t n)        /* takes as long whatever they are */
{
    int diff = 0;
    for (size_t i = 0; i < n; i++) diff |= a[i] ^ b[i];
    return !diff;
}

static int signed_in(server *s, conn *c)
{
    size_t n, len = strlen(s->cfg->key);
    const char *v = header(c, "Cookie", &n), *end = v ? v + n : NULL;
    while (v && v < end) {
        v += strspn(v, "; ");
        size_t k = strcspn(v, ";\r");
        if (k == 6 + len && !strncmp(v, "share=", 6) && same(v + 6, s->cfg->key, len)) return 1;
        v += k;
    }
    return 0;
}

static void log_in(server *s, conn *c)
{
    const char *code = c->in + c->head_size;
    size_t n = c->in_size - c->head_size;
    if (now_ms() < s->locked) {
        refuse(s, c, 429, "Too many wrong codes. Wait half a minute.");
    } else if (n != strlen(s->cfg->code) || !same(code, s->cfg->code, n)) {
        if (++s->wrong == TRIES) {
            s->wrong = 0;
            s->locked = now_ms() + LOCK_MS;
            tell(s, c, SHARE_LOCKED);
        }
        refuse(s, c, 403, "That is not the code on the phone.");
    } else {
        char cookie[128];
        s->wrong = 0;
        snprintf(cookie, sizeof cookie, "Set-Cookie: share=%s; Path=/; HttpOnly; SameSite=Strict\r\n", s->cfg->key);
        tell(s, c, SHARE_SIGNED_IN);
        answer(s, c, 204, "", cookie, "", 0);
    }
}

static void send_list(server *s, conn *c)
{
    char full[2 * MAX_PATH + 300];
    snprintf(full, sizeof full, "%s/%s", s->cfg->root, c->path);
    DIR *d = opendir(full);
    if (!d) { refuse_errno(s, c, errno); return; }
    text list = { 0 }, t = { 0 };
    add(&list, "[", 1);
    for (struct dirent *e; (e = readdir(d));) {
        struct statx st;
        if (*e->d_name == '.') continue;
        snprintf(full, sizeof full, "%s/%s/%s", s->cfg->root, c->path, e->d_name);
        if (statx(AT_FDCWD, full, 0, STATX_TYPE | STATX_SIZE | STATX_MTIME, &st)) continue;
        if (!S_ISDIR(st.stx_mode) && !S_ISREG(st.stx_mode)) continue;
        addf(&list, "%s{\"dir\":%s,\"size\":%llu,\"time\":%lld,\"name\":", list.n > 1 ? "," : "",
             S_ISDIR(st.stx_mode) ? "true" : "false", (unsigned long long)st.stx_size,
             (long long)st.stx_mtime.tv_sec);
        add_json(&list, e->d_name);
        add(&list, "}", 1);
    }
    closedir(d);
    add(&list, "]", 1);
    start_answer(&t, 200, "application/json", "Cache-Control: no-store\r\n", (int64_t)list.n);
    if (list.failed) t.failed = 1;
    else add(&t, list.p, list.n);
    free(list.p);
    send_text(s, c, &t);
}

/* what the browser may show itself; the rest it saves. Nothing that can hold a script, HTML and
   SVG say: it would run as part of share's page */
static const char *type_of(const char *path)
{
    static const char *const types[][2] = {
        { "jpg", "image/jpeg" }, { "jpeg", "image/jpeg" }, { "png", "image/png" }, { "gif", "image/gif" },
        { "webp", "image/webp" }, { "avif", "image/avif" }, { "mp4", "video/mp4" }, { "webm", "video/webm" },
        { "mp3", "audio/mpeg" }, { "m4a", "audio/mp4" }, { "ogg", "audio/ogg" }, { "opus", "audio/ogg" },
        { "flac", "audio/flac" }, { "wav", "audio/wav" }, { "pdf", "application/pdf" },
        { "txt", "text/plain; charset=utf-8" },
    };
    const char *dot = strrchr(path, '.');
    for (size_t i = 0; dot && i < sizeof types / sizeof *types; i++)
        if (!strcasecmp(dot + 1, types[i][0])) return types[i][1];
    return NULL;
}

/* "Range: bytes=A-B", "A-" or "-N" of a file of size bytes: 1 and *from, *to (the byte after), 0
   if all of it is to be sent, -1 if there is no such part */
static int range(const conn *c, int64_t size, const char *tag, int64_t *from, int64_t *to)
{
    size_t n, k;
    const char *r = header(c, "Range", &n), *same_as = header(c, "If-Range", &k);
    if (!r || n < 7 || strncmp(r, "bytes=", 6)) return 0;
    if (same_as && (k != strlen(tag) || strncmp(same_as, tag, k))) return 0;    /* the file changed */
    r += 6;
    n -= 6;
    size_t dash = strcspn(r, "-\r");
    if (dash >= n) return 0;
    int64_t a = number(r, dash), b = number(r + dash + 1, n - dash - 1);
    if ((dash && a < 0) || (n > dash + 1 && b < 0)) return 0;                   /* several, or nonsense */
    if (!dash) {
        if (b < 0) return 0;
        a = b < size ? size - b : 0;
        b = b ? size : 0;
    } else {
        b = b < 0 || b >= size ? size : b + 1;
    }
    *from = a;
    *to = b;
    return a < b ? 1 : -1;
}

static void send_file(server *s, conn *c)
{
    char full[2 * MAX_PATH], tag[48], extra[4096];
    struct statx st;
    snprintf(full, sizeof full, "%s/%s", s->cfg->root, c->path);
    if (statx(AT_FDCWD, full, 0, STATX_TYPE | STATX_SIZE | STATX_MTIME, &st)) { refuse_errno(s, c, errno); return; }
    if (!S_ISREG(st.stx_mode)) { refuse_errno(s, c, ENOENT); return; }
    int fd = open(full, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { refuse_errno(s, c, errno); return; }

    int64_t size = (int64_t)st.stx_size, from = 0, to = size;
    snprintf(tag, sizeof tag, "\"%llx-%llx.%x\"", (unsigned long long)size,
             (unsigned long long)st.stx_mtime.tv_sec, st.stx_mtime.tv_nsec);
    int part = range(c, size, tag, &from, &to);
    if (part < 0) {
        close(fd);
        snprintf(extra, sizeof extra, "Content-Range: bytes */%lld\r\n", (long long)size);
        answer(s, c, 416, "text/plain", extra, "", 0);
        return;
    }
    const char *type = type_of(c->path), *name = strrchr(c->path, '/');
    int n = snprintf(extra, sizeof extra, "Accept-Ranges: bytes\r\nETag: %s\r\nCache-Control: private, no-cache\r\n", tag);
    if (part) n += snprintf(extra + n, sizeof extra - (size_t)n, "Content-Range: bytes %lld-%lld/%lld\r\n",
                            (long long)from, (long long)to - 1, (long long)size);
    n += snprintf(extra + n, sizeof extra - (size_t)n, "Content-Disposition: %s; filename*=UTF-8''",
                  type ? "inline" : "attachment");
    for (const char *p = name ? name + 1 : c->path; *p && n < (int)sizeof extra - 8; p++)
        n += sprintf(extra + n, "%%%02X", (unsigned char)*p);
    strcpy(extra + n, "\r\n");

    text t = { 0 };
    start_answer(&t, part ? 206 : 200, type ? type : "application/octet-stream", extra, to - from);
    c->file = fd;
    c->up = 0;
    c->id = ++s->ids;
    c->at = from;
    c->left = c->total = to - from;
    tell(s, c, SHARE_STARTED);
    send_text(s, c, &t);
}

/* ------------------------------------------------------------------ uploads */

/* the upload is whole: it takes its name, or the next one that is free */
static void finish_upload(server *s, conn *c)
{
    char dir[2 * MAX_PATH], rel[MAX_PATH], full[2 * MAX_PATH + MAX_PATH];
    int e = close(c->file) ? errno : 0, fd = -1;
    c->file = -1;
    const char *slash = strrchr(c->path, '/'), *name = slash ? slash + 1 : c->path, *dot = strrchr(name, '.');
    int stem = dot && dot > name ? (int)(dot - name) : (int)strlen(name);
    snprintf(dir, sizeof dir, "%.*s", (int)(name - c->path), c->path);
    for (int i = 0; !e && i < 1000; i++) {
        char more[16] = "";
        if (i) snprintf(more, sizeof more, " (%d)", i);
        if (snprintf(rel, sizeof rel, "%s%.*s%s%s", dir, stem, name, more, name + stem) >= (int)sizeof rel) e = ENAMETOOLONG;
        snprintf(full, sizeof full, "%s/%s", s->cfg->root, rel);
        /* making it is the only sure way to see whether it is there: Android hides other apps'
           files, but this still says EEXIST */
        if (!e && (fd = open(full, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666)) >= 0) break;
        if (!e && errno != EEXIST) e = errno;
    }
    if (fd >= 0) {
        close(fd);
        unlink(full);                   /* Android's media database wants no rename over a file it knows */
        if (rename(c->part, full)) e = errno;
    } else if (!e) {
        e = EEXIST;
    }
    if (e) {
        unlink(c->part);
        *c->part = 0;
        tell(s, c, SHARE_FAILED);
        refuse_errno(s, c, e);
        return;
    }
    *c->part = 0;
    memcpy(c->path, rel, sizeof rel);
    tell(s, c, SHARE_DONE);
    text t = { 0 };
    add(&t, "{\"name\":", 8);
    add_json(&t, c->path + strlen(dir));
    add(&t, "}", 1);
    if (t.failed) hang_up(s, c);
    else answer(s, c, 201, "application/json", "", t.p, t.n);
    free(t.p);
}

static void take(server *s, conn *c, const char *p, size_t n)
{
    if ((int64_t)n > c->left) n = (size_t)c->left;
    while (n) {
        ssize_t k = write(c->file, p, n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) {
            int e = k < 0 ? errno : ENOSPC;
            drop_file(s, c);
            refuse_errno(s, c, e);
            return;
        }
        p += k;
        n -= (size_t)k;
        c->left -= k;
    }
    c->deadline = now_ms() + STALL_MS;
    if (!c->left) finish_upload(s, c);
    else if (now_ms() >= c->told + TELL_MS) tell(s, c, SHARE_MOVED);
}

static void start_upload(server *s, conn *c, int64_t size)
{
    char *slash = strrchr(c->path, '/'), *name = slash ? slash + 1 : c->path;
    if (strlen(name) > MAX_NAME) { refuse(s, c, 400, "The file's name is too long."); return; }
    for (char *p = name; *p; p++) if (strchr("\"*:<>?\\|", *p)) *p = '_';      /* as Android does */
    /* hidden, but with the extension: Android looks at that for what may go where. No other
       connection has this one's number */
    snprintf(c->part, sizeof c->part, "%s/%.*s.part%d-%s", s->cfg->root, (int)(name - c->path), c->path,
             (int)(c - s->conns), name);
    c->file = open(c->part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (c->file < 0) {
        int e = errno;
        *c->part = 0;
        refuse_errno(s, c, e);
        return;
    }
    size_t n;
    const char *expect = header(c, "Expect", &n);
    if (expect && n == 12 && !strncasecmp(expect, "100-continue", 12))
        send(c->fd, "HTTP/1.1 100 Continue\r\n\r\n", 25, MSG_NOSIGNAL);
    c->state = UPLOAD;
    c->up = 1;
    c->id = ++s->ids;
    c->left = c->total = size;
    tell(s, c, SHARE_STARTED);
    take(s, c, c->in + c->head_size, c->in_size - c->head_size);
}

/* ------------------------------------------------------------------ connections */

/* the head is all there */
static void route(server *s, conn *c)
{
    static const char page_headers[] =
        "Cache-Control: no-cache\r\n"
        "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
        "connect-src 'self'; img-src data:; base-uri 'none'; form-action 'none'; frame-ancestors 'none'\r\n";
    size_t m = strcspn(c->in, " \r"), n, len = 0;
    const char *target = c->in + m + 1, *body = header(c, "Content-Length", &len);
    int64_t size = body ? number(body, len) : 0;
    char path[MAX_PATH + 8];
    if (c->in[m] != ' ' || *target != '/' || strncmp(target + (n = strcspn(target, " \r")), " HTTP/1.", 8)
        || !decode(path, sizeof path, target, strcspn(target, "? \r")) || size < 0) {
        refuse(s, c, 400, "The request makes no sense.");
        return;
    }
    int get = m == 3 && !strncmp(c->in, "GET", 3), put = m == 3 && !strncmp(c->in, "PUT", 3);
    if (!strcmp(path, "/") && get) {
        answer(s, c, 200, "text/html; charset=utf-8", page_headers, s->cfg->page, s->cfg->page_size);
        return;
    }
    if (!strcmp(path, "/login") && m == 4 && !strncmp(c->in, "POST", 4)) {
        if (size > 64) { refuse(s, c, 400, "That is not the code on the phone."); return; }
        c->left = size;
        c->state = CODE;
        return;
    }
    if (!signed_in(s, c)) { refuse(s, c, 401, "Type the code that the phone shows."); return; }
    int list = !strcmp(path, "/list") || !strncmp(path, "/list/", 6), files = !strncmp(path, "/files/", 7);
    if (!list && !files) { refuse(s, c, 404, "There is no such page."); return; }
    if (!get && !(files && put)) { refuse(s, c, 405, "That cannot be done here."); return; }
    const char *rel = path + (files ? 7 : path[5] ? 6 : 5);
    if (strlen(rel) >= sizeof c->path || !(safe(rel) || (list && !*rel))) { refuse_errno(s, c, ENOENT); return; }
    strcpy(c->path, rel);
    if (list) send_list(s, c);
    else if (get) send_file(s, c);
    else if (!body || header(c, "Transfer-Encoding", &n)) refuse(s, c, 411, "The file's size is missing.");
    else start_upload(s, c, size);
}

static void receive(server *s, conn *c)
{
    char *to = s->chunk;
    size_t room = CHUNK;
    if (c->state == HEAD || c->state == CODE) {
        to = c->in + c->in_size;
        room = MAX_HEAD - c->in_size;
    }
    ssize_t k = recv(c->fd, to, room, 0);
    if (k < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (k <= 0) { hang_up(s, c); return; }              /* closed, in the middle or after the answer */
    if (c->state == UPLOAD) { take(s, c, to, (size_t)k); return; }
    if (c->state == LINGER) return;                     /* what nobody wants */
    c->in_size += (size_t)k;
    c->in[c->in_size] = 0;
    if (c->state == HEAD) {
        char *end = strstr(c->in, "\r\n\r\n");
        if (!end && c->in_size < MAX_HEAD) return;
        if (!end) { refuse(s, c, 431, "The request is too long."); return; }
        c->head_size = (size_t)(end + 4 - c->in);
        route(s, c);
    }
    if (c->state == CODE) {
        if ((int64_t)(c->in_size - c->head_size) >= c->left) {
            c->in_size = c->head_size + (size_t)c->left;
            log_in(s, c);
        } else if (c->in_size == MAX_HEAD) {
            hang_up(s, c);
        }
    }
}

static void transmit(server *s, conn *c)
{
    ssize_t k;
    if (c->out_sent < c->out_size) {
        k = send(c->fd, c->out + c->out_sent, c->out_size - c->out_sent, MSG_NOSIGNAL);
        if (k > 0) c->out_sent += (size_t)k;
    } else if (c->file >= 0 && c->left) {
        k = sendfile(c->fd, c->file, &c->at, c->left < CHUNK ? (size_t)c->left : CHUNK);
        if (k > 0) c->left -= k;
        else if (!k) { hang_up(s, c); return; }         /* the file got shorter */
    } else {
        k = 0;
    }
    if (k < 0) {
        if (errno != EAGAIN && errno != EINTR) hang_up(s, c);
        return;
    }
    c->deadline = now_ms() + STALL_MS;
    if (c->file >= 0 && !c->left) {
        close(c->file);
        c->file = -1;
        tell(s, c, SHARE_DONE);
    } else if (c->file >= 0 && now_ms() >= c->told + TELL_MS) {
        tell(s, c, SHARE_MOVED);
    }
    if (c->out_sent < c->out_size || c->file >= 0) return;
    /* closing with something unread would reset the connection, and the answer could be lost: the
       browser closes first */
    shutdown(c->fd, SHUT_WR);
    c->state = LINGER;
    c->deadline = now_ms() + LINGER_MS;
}

/* 0 if it makes no sense to try again at once */
static int welcome(server *s)
{
    struct sockaddr_in from;
    socklen_t len = sizeof from;
    int fd = accept4(s->cfg->listener, (struct sockaddr *)&from, &len, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (fd < 0) return errno == EAGAIN || errno == EINTR || errno == ECONNABORTED;
    conn *c = s->conns;
    while (c->state != FREE) c++;                       /* there is one, or the listener was not polled */
    c->state = HEAD;
    c->fd = fd;
    c->file = -1;
    *c->part = 0;
    c->in_size = 0;
    c->deadline = now_ms() + HEAD_MS;
    inet_ntop(AF_INET, &from.sin_addr, c->peer, sizeof c->peer);
    return 1;
}

int share_listen(uint32_t addr, int *port)
{
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), on = 1;
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);      /* the last run's connections may linger */
    for (int i = 0; i < 10; i++) {
        struct sockaddr_in a = { 0 };
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = addr;
        a.sin_port = htons((uint16_t)(*port + i));
        if (bind(fd, (struct sockaddr *)&a, sizeof a)) {
            if (errno == EADDRINUSE) continue;
            break;
        }
        if (listen(fd, 16)) break;
        *port += i;
        return fd;
    }
    close(fd);
    return -1;
}

void share_serve(const share_config *cfg)
{
    server *s = calloc(1, sizeof *s);
    int64_t rest = 0;                                   /* accept fails: not before then */
    if (s) s->cfg = cfg;
    while (s) {
        struct pollfd p[MAX_CONNS + 2];
        conn *of[MAX_CONNS + 2];
        int n = 2;
        
        for (conn *c = s->conns; c < s->conns + MAX_CONNS; c++) {
            if (c->state == FREE) continue;
            of[n] = c;
            p[n++] = (struct pollfd){ c->fd, c->state == SEND ? POLLOUT : POLLIN, 0 };
        }
        int full = n == MAX_CONNS + 2 || now_ms() < rest;
        p[0] = (struct pollfd){ cfg->stop, POLLIN, 0 };
        p[1] = (struct pollfd){ full ? -1 : cfg->listener, POLLIN, 0 };
        if (poll(p, (nfds_t)n, n > 2 || full ? 500 : -1) < 0 && errno != EINTR) break;
        if (p[0].revents) break;
        for (int i = 2; i < n; i++) {
            conn *c = of[i];
            if (p[i].revents && c->state == SEND) transmit(s, c);
            else if (p[i].revents) receive(s, c);
            if (c->state != FREE && now_ms() > c->deadline) hang_up(s, c);
        }
        if (p[1].revents && !welcome(s)) rest = now_ms() + 500;
    }
    for (int i = 0; s && i < MAX_CONNS; i++)
        if (s->conns[i].state != FREE) hang_up(s, &s->conns[i]);
    free(s);
    close(cfg->listener);
}
