/* Reading a zip file: its directory at the end, and one file in it at a time, unpacked with
 * Android's zlib. It is read as it is needed, not mapped or loaded: a book can be 100 MB of
 * pictures, and a mapped file that changes under the app would kill it. No zip64. */
#include "epub.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }

static int read_at(int fd, void *d, size_t n, int64_t at)
{
    for (size_t got = 0; got < n; ) {
        ssize_t k = pread(fd, (char *)d + got, n - got, (off_t)(at + (int64_t)got));
        if (k <= 0) return -1;
        got += (size_t)k;
    }
    return 0;
}

/* the directory's n entries in d; the names are copied */
static int entries(zip *z, const uint8_t *d, size_t size, int n)
{
    if (!(z->e = calloc((size_t)n + 1, sizeof *z->e))) return -1;
    size_t at = 0;
    while (z->n < n && at + 46 <= size && le32(d + at) == 0x02014b50) {
        const uint8_t *p = d + at;
        size_t name = le16(p + 28), next = at + 46 + name + le16(p + 30) + le16(p + 32);
        if (next > size) break;
        zip_entry *e = &z->e[z->n];
        e->encrypted = le16(p + 8) & 1;
        e->method = (int)le16(p + 10);
        e->crc = le32(p + 16);
        e->packed = le32(p + 20);
        e->size = le32(p + 24);
        e->at = le32(p + 42);
        if (!(e->name = malloc(name + 1))) return -1;
        memcpy(e->name, p + 46, name);
        e->name[name] = 0;
        z->n++;
        at = next;
    }
    return z->n ? 0 : -1;
}

zip *zip_open(const char *path)
{
    zip *z = calloc(1, sizeof *z);
    uint8_t *tail = NULL, *dir = NULL;
    if (!z) return NULL;
    z->fd = open(path, O_RDONLY | O_CLOEXEC);
    z->size = z->fd < 0 ? -1 : (int64_t)lseek(z->fd, 0, SEEK_END);
    if (z->size < 22) goto bad;
    /* the end record: 22 bytes, then a comment of up to 64 KiB */
    size_t n = z->size < 22 + 65535 ? (size_t)z->size : 22 + 65535, at = n - 22;
    if (!(tail = malloc(n)) || read_at(z->fd, tail, n, z->size - (int64_t)n)) goto bad;
    while (le32(tail + at) != 0x06054b50) if (!at--) goto bad;
    uint32_t count = le16(tail + at + 10), size = le32(tail + at + 12), off = le32(tail + at + 16);
    if (!size || (int64_t)off + size > z->size) goto bad;
    if (!(dir = malloc(size)) || read_at(z->fd, dir, size, off) || entries(z, dir, size, (int)count))
        goto bad;
    free(dir);
    free(tail);
    return z;
bad:
    free(dir);
    free(tail);
    zip_close(z);
    return NULL;
}

void zip_close(zip *z)
{
    if (!z) return;
    if (z->fd >= 0) close(z->fd);
    for (int i = 0; z->e && i <= z->n; i++) free(z->e[i].name);
    free(z->e);
    free(z);
}

int zip_find(const zip *z, const char *name)
{
    for (int i = 0; i < z->n; i++) if (!strcmp(z->e[i].name, name)) return i;
    for (int i = 0; i < z->n; i++) if (!strcasecmp(z->e[i].name, name)) return i;
    return -1;
}

char *zip_read(const zip *z, int i, size_t max, int head, size_t *size)
{
    if (i < 0 || i >= z->n) return NULL;
    const zip_entry *e = &z->e[i];
    uint8_t h[30];
    if (e->encrypted || (e->method != 0 && e->method != 8)) return NULL;
    if (read_at(z->fd, h, sizeof h, e->at) || le32(h) != 0x04034b50) return NULL;
    int64_t at = (int64_t)e->at + 30 + le16(h + 26) + le16(h + 28);
    if (at + e->packed > z->size || (e->method == 0 && e->size != e->packed)) return NULL;
    size_t n = e->size;
    if (n > max) {
        if (!head) return NULL;
        n = max;
    }
    /* deflate packs at most 1032 to 1: a size beyond that is a lie, and not worth its memory */
    if (e->method == 8 && n / 1040 > e->packed) return NULL;
    char *d = malloc(n + 1);
    if (!d) return NULL;
    d[n] = 0;
    *size = n;
    if (!n) return d;
    if (e->method == 0) {
        if (read_at(z->fd, d, n, at)) goto bad;
    } else {
        z_stream s;
        uint8_t in[16384];
        memset(&s, 0, sizeof s);
        if (inflateInit2(&s, -15) != Z_OK) goto bad;            /* raw deflate, no zlib header */
        s.next_out = (Bytef *)d;
        s.avail_out = (uInt)n;
        int r = Z_OK;
        for (size_t left = e->packed; r == Z_OK && s.avail_out; ) {
            if (!s.avail_in) {
                size_t k = left < sizeof in ? left : sizeof in;
                if (!k || read_at(z->fd, in, k, at)) break;
                at += (int64_t)k;
                left -= k;
                s.next_in = in;
                s.avail_in = (uInt)k;
            }
            r = inflate(&s, Z_NO_FLUSH);
        }
        inflateEnd(&s);
        if (s.avail_out) goto bad;
    }
    if (n == e->size && crc32(0, (const Bytef *)d, (uInt)n) != e->crc) goto bad;
    return d;
bad:
    free(d);
    return NULL;
}
