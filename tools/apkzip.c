/*
 * apkzip: write an uncompressed, aligned zip suitable for an APK.
 *
 *   apkzip -o out.apk AndroidManifest.xml=build/manifest.bin lib/arm64-v8a/libmain.so=build/libmain.so ...
 *
 * Every entry is STORED. Data of *.so entries starts on a 16 KiB boundary
 * (so the platform can mmap them directly, page-size agnostic); everything
 * else is 4-byte aligned (like zipalign). Padding goes in an extra field
 * (id 0xD935, the same one zipalign/apksigner use). Timestamps are fixed
 * so the output is reproducible.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static void die(const char *m, const char *a) { fprintf(stderr, "apkzip: %s%s\n", m, a ? a : ""); exit(1); }

static uint32_t crc_table[256];
static void crc_init(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320U ^ (c >> 1) : c >> 1;
        crc_table[i] = c;
    }
}
static uint32_t crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xffffffffU;
    while (n--) c = crc_table[(c ^ *p++) & 0xff] ^ (c >> 8);
    return c ^ 0xffffffffU;
}

static FILE *out;
static uint32_t pos;
static void put(const void *d, size_t n)
{
    if (fwrite(d, 1, n, out) != n) die("write failed", NULL);
    pos += (uint32_t)n;
}
static void p16(uint16_t v) { uint8_t b[2] = {v, v >> 8}; put(b, 2); }
static void p32(uint32_t v) { uint8_t b[4] = {v, v >> 8, v >> 16, v >> 24}; put(b, 4); }

typedef struct { const char *name; uint32_t crc, size, off; uint16_t extra; } entry;

#define DOS_TIME 0
#define DOS_DATE ((0 << 9) | (1 << 5) | 1) /* 1980-01-01 */

static int ends_with(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcmp(s + a - b, suf);
}

int main(int argc, char **argv)
{
    const char *outpath = NULL;
    int first = 1;
    if (argc > 2 && !strcmp(argv[1], "-o")) { outpath = argv[2]; first = 3; }
    if (!outpath || first >= argc) {
        fprintf(stderr, "usage: apkzip -o out.apk name=path [name=path ...]\n");
        return 2;
    }
    crc_init();
    out = fopen(outpath, "wb");
    if (!out) die("cannot create ", outpath);

    int n = argc - first;
    entry *e = calloc(n, sizeof *e);
    static const uint8_t zeros[16384];

    for (int i = 0; i < n; i++) {
        char *arg = argv[first + i], *eq = strchr(arg, '=');
        if (!eq) die("expected name=path: ", arg);
        *eq = 0;
        for (int j = 0; j < i; j++)
            if (!strcmp(e[j].name, arg)) die("duplicate entry ", arg);
        e[i].name = arg;
        FILE *f = fopen(eq + 1, "rb");
        if (!f) die("cannot open ", eq + 1);
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t *data = malloc(sz ? sz : 1);
        if (fread(data, 1, sz, f) != (size_t)sz) die("read failed: ", eq + 1);
        fclose(f);

        uint32_t align = ends_with(arg, ".so") ? 16384 : 4;
        uint16_t nl = (uint16_t)strlen(arg);
        uint32_t base = pos + 30 + nl + 6;            /* 6 = extra header + alignment field */
        uint32_t pad = (align - base % align) % align;

        e[i].crc = crc32(data, sz);
        e[i].size = (uint32_t)sz;
        e[i].off = pos;
        e[i].extra = (uint16_t)(6 + pad);

        p32(0x04034b50); p16(10); p16(0); p16(0);      /* sig, version, flags, STORED */
        p16(DOS_TIME); p16(DOS_DATE);
        p32(e[i].crc); p32(e[i].size); p32(e[i].size);
        p16(nl); p16(e[i].extra);
        put(arg, nl);
        p16(0xd935); p16((uint16_t)(2 + pad)); p16((uint16_t)align);
        put(zeros, pad);
        put(data, sz);
        free(data);
    }

    uint32_t cd = pos;
    for (int i = 0; i < n; i++) {
        uint16_t nl = (uint16_t)strlen(e[i].name);
        p32(0x02014b50); p16(0x031e); p16(10); p16(0); p16(0);
        p16(DOS_TIME); p16(DOS_DATE);
        p32(e[i].crc); p32(e[i].size); p32(e[i].size);
        p16(nl); p16(0); p16(0);                       /* name, extra, comment lengths */
        p16(0); p16(0); p32(0100644U << 16);           /* disk, internal attr, external attr */
        p32(e[i].off);
        put(e[i].name, nl);
    }
    uint32_t cdsize = pos - cd;
    p32(0x06054b50); p16(0); p16(0); p16((uint16_t)n); p16((uint16_t)n);
    p32(cdsize); p32(cd); p16(0);
    if (fclose(out)) die("close failed", NULL);
    printf("wrote %s: %d entries, %u bytes\n", outpath, n, pos);
    return 0;
}
