/*
 * arsc: write resources.arsc, the table Android looks resource ids up in, for a few resources
 * (a launcher icon needs three).
 *
 *   arsc -p PACKAGE -o resources.arsc [-i ids.txt] TYPE/NAME[@QUALIFIERS]=VALUE...
 *
 * VALUE is a file in the APK (res/...) or a color, #RRGGBB or #AARRGGBB. QUALIFIERS, joined
 * with '-', are a density (ldpi mdpi tvdpi hdpi xhdpi xxhdpi xxxhdpi nodpi anydpi) and/or a
 * minimum SDK (v26). One NAME may have several values with different qualifiers.
 *
 * Ids are 0x7fTTEEEE: types and names are numbered from 1 and 0 in the order they first
 * appear. -i writes them as lines "TYPE/NAME 0x7f010000", which axml -r reads to turn
 * "@TYPE/NAME" into an id.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define MAXRES 64

static void die(const char *m, const char *a)
{
    fprintf(stderr, "arsc: %s%s\n", m, a ? a : "");
    exit(1);
}

/* ---------------- input ---------------- */
typedef struct {
    int type, key;                 /* index into types[], keys[] */
    uint16_t density, sdk;
    uint8_t vtype;                 /* Res_value type: string (a path) or an ARGB color */
    uint32_t data;                 /* string index or color */
} res;
static res rs[MAXRES];
static int nres;
static const char *types[MAXRES], *keys[MAXRES], *strs[MAXRES];
static int ntypes, nkeys, nstrs;
static int key_type[MAXRES], key_entry[MAXRES];    /* each key belongs to one type */
static int type_entries[MAXRES];

enum { RV_STRING = 0x03, RV_COLOR_ARGB8 = 0x1c };
enum { CONFIG_DENSITY = 0x0100, CONFIG_VERSION = 0x0400 };

static int find(const char **list, int *n, const char *s)
{
    for (int i = 0; i < *n; i++) if (!strcmp(list[i], s)) return i;
    if (*n == MAXRES) die("too many resources", NULL);
    list[*n] = s;
    return (*n)++;
}

static void qualifiers(res *r, char *q)
{
    static const struct { const char *name; uint16_t dpi; } dens[] = {
        {"ldpi", 120}, {"mdpi", 160}, {"tvdpi", 213}, {"hdpi", 240}, {"xhdpi", 320},
        {"xxhdpi", 480}, {"xxxhdpi", 640}, {"nodpi", 0xffff}, {"anydpi", 0xfffe}};
    for (char *t = strtok(q, "-"); t; t = strtok(NULL, "-")) {
        size_t i;
        for (i = 0; i < sizeof dens / sizeof *dens; i++)
            if (!strcmp(t, dens[i].name)) { r->density = dens[i].dpi; break; }
        if (i < sizeof dens / sizeof *dens) continue;
        char *end;
        long v = t[0] == 'v' ? strtol(t + 1, &end, 10) : 0;
        if (v < 1 || v > 0xffff || *end) die("unknown qualifier: ", t);
        r->sdk = (uint16_t)v;
    }
}

static void parse(char *arg)
{
    char *eq = strchr(arg, '='), *slash = strchr(arg, '/');
    if (!eq || !slash || slash > eq || slash == arg) die("expected TYPE/NAME[@QUALIFIERS]=VALUE: ", arg);
    *eq = 0; *slash = 0;
    char *name = slash + 1, *at = strchr(name, '@'), *value = eq + 1;
    if (at) *at = 0;
    if (!*name) die("empty resource name", NULL);
    res *r = &rs[nres];
    if (nres == MAXRES) die("too many resources", NULL);
    memset(r, 0, sizeof *r);
    if (at) qualifiers(r, at + 1);
    r->type = find(types, &ntypes, arg);
    int before = nkeys;
    r->key = find(keys, &nkeys, name);
    if (r->key == before) {                    /* a new name: the next entry of its type */
        key_type[r->key] = r->type;
        key_entry[r->key] = type_entries[r->type]++;
    } else if (key_type[r->key] != r->type) {
        die("a name used in two types: ", name);   /* keys are shared; keep it simple */
    }
    for (int i = 0; i < nres; i++)
        if (rs[i].key == r->key && rs[i].density == r->density && rs[i].sdk == r->sdk)
            die("the same resource and qualifiers twice: ", name);
    if (value[0] == '#') {
        char *end;
        size_t n = strlen(value + 1);
        unsigned long c = strtoul(value + 1, &end, 16);
        if (*end || (n != 6 && n != 8)) die("colors are #RRGGBB or #AARRGGBB: ", value);
        r->vtype = RV_COLOR_ARGB8;
        r->data = (uint32_t)c | (n == 6 ? 0xff000000u : 0);
    } else {
        if (!*value) die("empty value for ", name);
        r->vtype = RV_STRING;
        r->data = (uint32_t)find(strs, &nstrs, value);
    }
    nres++;
}

/* ---------------- output ---------------- */
typedef struct { uint8_t *p; size_t n, cap; } buf;
static buf out;
static void need(size_t k)
{
    if (out.n + k <= out.cap) return;
    while (out.n + k > out.cap) out.cap = out.cap ? out.cap * 2 : 4096;
    if (!(out.p = realloc(out.p, out.cap))) die("out of memory", NULL);
}
static void b8(uint32_t v) { need(1); out.p[out.n++] = (uint8_t)v; }
static void b16(uint32_t v) { b8(v); b8(v >> 8); }
static void b32(uint32_t v) { b16(v); b16(v >> 16); }
static void set32(size_t at, uint32_t v)
{
    for (int i = 0; i < 4; i++) out.p[at + i] = (uint8_t)(v >> 8 * i);
}

static size_t chunk_start(uint16_t type, uint16_t header)
{
    size_t at = out.n;
    b16(type); b16(header); b32(0);
    return at;
}
static void chunk_end(size_t at) { set32(at + 4, (uint32_t)(out.n - at)); }

/* a UTF-8 string pool (ResStringPool) */
static void string_pool(const char **s, int n)
{
    size_t at = chunk_start(0x0001, 28);
    b32((uint32_t)n); b32(0); b32(0x100);             /* count, no styles, UTF-8 */
    b32(n ? 28 + 4 * (uint32_t)n : 0); b32(0);        /* strings start, styles start */
    size_t offs = out.n, data = offs + 4 * (size_t)n;
    for (int i = 0; i < n; i++) b32(0);
    for (int i = 0; i < n; i++) {
        set32(offs + 4 * (size_t)i, (uint32_t)(out.n - data));
        size_t len = strlen(s[i]), u16 = 0;
        for (size_t k = 0; k < len; k++) {             /* length in UTF-16 units */
            unsigned char ch = (unsigned char)s[i][k];
            if ((ch & 0xc0) != 0x80) u16 += ch >= 0xf0 ? 2 : 1;
        }
        if (len > 0x7fff) die("string too long", NULL);
        if (u16 > 0x7f) b8(0x80 | u16 >> 8);
        b8(u16 & 0xff);
        if (len > 0x7f) b8(0x80 | len >> 8);
        b8(len & 0xff);
        for (size_t k = 0; k < len; k++) b8((unsigned char)s[i][k]);
        b8(0);
    }
    while (out.n % 4) b8(0);
    chunk_end(at);
}

/* ResTable_config, 64 bytes: all "any" except density (offset 14) and sdkVersion (24) */
static void config(uint16_t density, uint16_t sdk)
{
    uint8_t c[64] = { 64 };
    c[14] = (uint8_t)density; c[15] = (uint8_t)(density >> 8);
    c[24] = (uint8_t)sdk; c[25] = (uint8_t)(sdk >> 8);
    for (int i = 0; i < 64; i++) b8(c[i]);
}

static void package(const char *name)
{
    size_t at = chunk_start(0x0200, 288);
    b32(0x7f);
    size_t len = strlen(name);
    if (len >= 128) die("package name too long: ", name);
    for (size_t i = 0; i < 128; i++) b16(i < len ? (unsigned char)name[i] : 0);
    size_t type_strings = out.n;
    b32(0); b32((uint32_t)ntypes);                    /* type strings, last public type */
    size_t key_strings = out.n;
    b32(0); b32((uint32_t)nkeys);                     /* key strings, last public key */
    b32(0);                                           /* type id offset */
    set32(type_strings, (uint32_t)(out.n - at));
    string_pool(types, ntypes);
    set32(key_strings, (uint32_t)(out.n - at));
    string_pool(keys, nkeys);

    for (int t = 0; t < ntypes; t++) {
        uint32_t ne = (uint32_t)type_entries[t];
        size_t spec = chunk_start(0x0202, 16);        /* ResTable_typeSpec */
        b8((uint32_t)t + 1); b8(0); b16(0); b32(ne);
        for (int k = 0; k < nkeys; k++) {
            if (key_type[k] != t) continue;
            uint32_t flags = 0;
            for (int i = 0; i < nres; i++)
                if (rs[i].key == k)
                    flags |= (rs[i].density ? CONFIG_DENSITY : 0) | (rs[i].sdk ? CONFIG_VERSION : 0);
            b32(flags);
        }
        chunk_end(spec);
        /* entry ids follow key order within the type, so the flags above are in id order */

        /* one ResTable_type per distinct configuration, in the order they first appear */
        for (int i = 0; i < nres; i++) {
            if (rs[i].type != t) continue;
            int seen = 0;
            for (int j = 0; j < i; j++)
                seen |= rs[j].type == t && rs[j].density == rs[i].density && rs[j].sdk == rs[i].sdk;
            if (seen) continue;
            size_t ty = chunk_start(0x0201, 20 + 64);
            b8((uint32_t)t + 1); b8(0); b16(0); b32(ne);
            b32(20 + 64 + 4 * ne);                    /* entries start */
            config(rs[i].density, rs[i].sdk);
            size_t offs = out.n, entries = offs + 4 * ne, at_entry = 0;
            for (uint32_t e = 0; e < ne; e++) b32(0xffffffffu);
            for (int j = i; j < nres; j++) {
                const res *r = &rs[j];
                if (r->type != t || r->density != rs[i].density || r->sdk != rs[i].sdk) continue;
                set32(offs + 4 * (size_t)key_entry[r->key], (uint32_t)at_entry);
                b16(8); b16(0); b32((uint32_t)r->key);  /* ResTable_entry */
                b16(8); b8(0); b8(r->vtype); b32(r->data); /* Res_value */
                at_entry = out.n - entries;
            }
            chunk_end(ty);
        }
    }
    chunk_end(at);
}

int main(int argc, char **argv)
{
    const char *pkg = NULL, *outname = NULL, *idsname = NULL;
    int i = 1;
    for (; i + 1 < argc && argv[i][0] == '-'; i += 2) {
        if (!strcmp(argv[i], "-p")) pkg = argv[i + 1];
        else if (!strcmp(argv[i], "-o")) outname = argv[i + 1];
        else if (!strcmp(argv[i], "-i")) idsname = argv[i + 1];
        else break;
    }
    if (!pkg || !outname || i == argc) {
        fprintf(stderr, "usage: arsc -p PACKAGE -o resources.arsc [-i ids.txt] "
                        "TYPE/NAME[@QUALIFIERS]=VALUE...\n");
        return 2;
    }
    for (; i < argc; i++) parse(argv[i]);

    size_t at = chunk_start(0x0002, 12);              /* ResTable_header */
    b32(1);                                           /* one package */
    string_pool(strs, nstrs);
    package(pkg);
    chunk_end(at);

    FILE *f = fopen(outname, "wb");
    if (!f || fwrite(out.p, 1, out.n, f) != out.n || fclose(f)) { perror(outname); return 1; }
    if (idsname) {
        f = fopen(idsname, "w");
        if (!f) { perror(idsname); return 1; }
        for (int k = 0; k < nkeys; k++)
            fprintf(f, "%s/%s 0x7f%02x%04x\n", types[key_type[k]], keys[k], key_type[k] + 1,
                    key_entry[k]);
        if (fclose(f)) { perror(idsname); return 1; }
    }
    printf("wrote %s: %zu bytes, %d resources in %d types\n", outname, out.n, nkeys, ntypes);
    return 0;
}
