/*
 * stubgen: write a link-time stub shared library (ELF64) from a symbol list.
 *
 *   stubgen [-a ABI] -o out/libc.so libc.syms
 *
 * ABI is an Android ABI name: arm64-v8a (the default) or x86_64.
 *
 * The stub only has to satisfy the linker: it carries a SONAME (the output's file name)
 * and a dynamic symbol table. Functions point at a `ret`; data objects at zeroed bytes.
 * At run time the device's real library is loaded instead, so the stub's code never runs.
 *
 * Symbol list: one name per line, `#` comments; a data object is `NAME object SIZE`.
 */
#define _POSIX_C_SOURCE 200809L   /* POSIX.1-2008 on top of C99: strdup */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void die(const char *m, const char *a) { fprintf(stderr, "stubgen: %s%s\n", m, a ? a : ""); exit(1); }

typedef struct { char *name; int is_obj; uint64_t size, value; uint32_t stroff; } sym;
static sym *syms;
static int nsyms;

/* growable byte buffer; output is little-endian, written byte by byte */
typedef struct { uint8_t *p; size_t n, cap; } buf;
static void put(buf *b, const void *d, size_t n)
{
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2 + 256;
        if (!(b->p = realloc(b->p, b->cap))) die("out of memory", NULL);
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void zeros(buf *b, size_t n) { static const uint8_t z[64]; while (n) { size_t k = n < 64 ? n : 64; put(b, z, k); n -= k; } }
static void pad(buf *b, size_t align) { zeros(b, (align - b->n % align) % align); }
static void wle(buf *b, uint64_t v, int n) { uint8_t t[8]; for (int i = 0; i < n; i++) t[i] = (uint8_t)(v >> 8 * i); put(b, t, n); }
static void w16(buf *b, uint64_t v) { wle(b, v, 2); }
static void w32(buf *b, uint64_t v) { wle(b, v, 4); }
static void w64(buf *b, uint64_t v) { wle(b, v, 8); }
static size_t addstr(buf *b, const char *s) { size_t o = b->n; put(b, s, strlen(s) + 1); return o; }

static void read_syms(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) die("cannot open ", path);
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *h = strchr(line, '#');
        if (h) *h = 0;
        char name[256], kind[32];
        unsigned long long size = 0;
        int n = sscanf(line, "%255s %31s %llu", name, kind, &size);
        if (n <= 0) continue;
        if (n != 1 && !(n == 3 && !strcmp(kind, "object") && size > 0)) die("bad line: ", line);
        for (int i = 0; i < nsyms; i++) if (!strcmp(syms[i].name, name)) die("duplicate symbol ", name);
        if (!(syms = realloc(syms, (size_t)(nsyms + 1) * sizeof *syms))) die("out of memory", NULL);
        sym *s = &syms[nsyms++];
        memset(s, 0, sizeof *s);
        if (!(s->name = strdup(name))) die("out of memory", NULL);
        s->is_obj = n == 3;
        s->size = n == 3 ? size : 4;
    }
    fclose(f);
    if (!nsyms) die("no symbols in ", path);
}

static uint32_t elf_hash(const char *s)
{
    uint32_t h = 0, g;
    while (*s) {
        h = (h << 4) + (uint8_t)*s++;
        if ((g = h & 0xf0000000u)) h ^= g >> 24;
        h &= ~g;
    }
    return h;
}

enum { SH_NULL, SH_HASH, SH_DYNSYM, SH_DYNSTR, SH_TEXT, SH_DATA, SH_DYNAMIC, SH_SHSTRTAB, SH_COUNT };

int main(int argc, char **argv)
{
    /* Android ABI -> ELF e_machine, and a 4-byte function body that returns */
    static const struct { const char *abi; uint16_t machine; uint32_t ret; } abis[] = {
        {"arm64-v8a", 183, 0xd65f03c0},             /* EM_AARCH64; ret */
        {"x86_64",    62,  0xccccccc3},             /* EM_X86_64; ret, int3 x3 */
    };
    int a = 0;
    if (argc == 6 && !strcmp(argv[1], "-a")) {
        for (a = 0; a < (int)(sizeof abis / sizeof *abis) && strcmp(abis[a].abi, argv[2]); a++) {}
        if (a == (int)(sizeof abis / sizeof *abis)) die("unknown ABI (want arm64-v8a or x86_64): ", argv[2]);
        argc -= 2; argv += 2;
    }
    if (argc != 4 || strcmp(argv[1], "-o")) die("usage: stubgen [-a ABI] -o out/libNAME.so NAME.syms", NULL);
    const char *out = argv[2], *soname = strrchr(out, '/') ? strrchr(out, '/') + 1 : out;
    read_syms(argv[3]);

    /* section contents first; symbol values are section-relative until laid out */
    buf dynstr = {0}, text = {0}, data = {0}, shstr = {0};
    addstr(&dynstr, "");
    uint64_t soname_off = addstr(&dynstr, soname);
    for (int i = 0; i < nsyms; i++) {
        sym *s = &syms[i];
        s->stroff = (uint32_t)addstr(&dynstr, s->name);
        if (s->is_obj) { pad(&data, 8); s->value = data.n; zeros(&data, s->size); }
        else { s->value = text.n; w32(&text, abis[a].ret); }
    }
    if (!data.n) zeros(&data, 8);

    /* layout (file offset == address):
       [ehdr][phdr x3][.hash][.dynsym][.dynstr][.text]  page  [.data][.dynamic][.shstrtab][shdrs] */
    const uint64_t PAGE = 0x4000;
    uint64_t nbucket = (uint64_t)nsyms | 1, nchain = (uint64_t)nsyms + 1;
    uint64_t off_hash = 64 + 3 * 56, sz_hash = 4 * (2 + nbucket + nchain);
    uint64_t off_dynsym = (off_hash + sz_hash + 7) & ~7ull, sz_dynsym = 24 * nchain;
    uint64_t off_dynstr = off_dynsym + sz_dynsym;
    uint64_t off_text = (off_dynstr + dynstr.n + 15) & ~15ull;
    uint64_t end_rx = off_text + text.n;
    uint64_t off_data = (end_rx + PAGE - 1) & ~(PAGE - 1);
    uint64_t off_dynamic = (off_data + data.n + 7) & ~7ull, sz_dynamic = 16 * 7;
    uint64_t end_rw = off_dynamic + sz_dynamic;

    buf f = {0};
    static const uint8_t ident[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1};   /* 64-bit, LE, v1 */
    put(&f, ident, 16);
    w16(&f, 3); w16(&f, abis[a].machine); w32(&f, 1); /* ET_DYN, e_machine, EV_CURRENT */
    w64(&f, 0); w64(&f, 64);                        /* e_entry, e_phoff */
    size_t shoff_at = f.n; w64(&f, 0);              /* e_shoff, patched below */
    w32(&f, 0); w16(&f, 64); w16(&f, 56); w16(&f, 3);
    w16(&f, 64); w16(&f, SH_COUNT); w16(&f, SH_SHSTRTAB);

    const struct { uint32_t type, flags; uint64_t off, size, align; } ph[3] = {
        {1, 5, 0, end_rx, PAGE},                    /* PT_LOAD R+X */
        {1, 6, off_data, end_rw - off_data, PAGE},  /* PT_LOAD R+W */
        {2, 6, off_dynamic, sz_dynamic, 8},         /* PT_DYNAMIC */
    };
    for (int i = 0; i < 3; i++) {
        w32(&f, ph[i].type); w32(&f, ph[i].flags);
        w64(&f, ph[i].off); w64(&f, ph[i].off); w64(&f, ph[i].off);
        w64(&f, ph[i].size); w64(&f, ph[i].size); w64(&f, ph[i].align);
    }

    /* .hash */
    uint32_t *bucket = calloc(nbucket, 4), *chain = calloc(nchain, 4);
    if (!bucket || !chain) die("out of memory", NULL);
    for (uint32_t i = 1; i < nchain; i++) {
        uint32_t b = elf_hash(syms[i - 1].name) % nbucket;
        chain[i] = bucket[b];
        bucket[b] = i;
    }
    if (f.n != off_hash) die("layout error: .hash", NULL);
    w32(&f, nbucket); w32(&f, nchain);
    for (uint64_t i = 0; i < nbucket; i++) w32(&f, bucket[i]);
    for (uint64_t i = 0; i < nchain; i++) w32(&f, chain[i]);

    /* .dynsym */
    pad(&f, 8);
    if (f.n != off_dynsym) die("layout error: .dynsym", NULL);
    zeros(&f, 24);
    for (int i = 0; i < nsyms; i++) {
        const sym *s = &syms[i];
        w32(&f, s->stroff);
        uint8_t info[2] = {(uint8_t)(1 << 4 | (s->is_obj ? 1 : 2)), 0};   /* GLOBAL OBJECT/FUNC, default vis */
        put(&f, info, 2);
        w16(&f, s->is_obj ? SH_DATA : SH_TEXT);
        w64(&f, s->value + (s->is_obj ? off_data : off_text));
        w64(&f, s->size);
    }

    /* .dynstr, .text, .data, .dynamic */
    put(&f, dynstr.p, dynstr.n);
    pad(&f, 16);
    if (f.n != off_text) die("layout error: .text", NULL);
    put(&f, text.p, text.n);
    zeros(&f, off_data - f.n);
    put(&f, data.p, data.n);
    pad(&f, 8);
    if (f.n != off_dynamic) die("layout error: .dynamic", NULL);
    const uint64_t dyn[7][2] = {{14, soname_off}, {4, off_hash}, {5, off_dynstr}, {6, off_dynsym},
                                {10, dynstr.n}, {11, 24}, {0, 0}};   /* SONAME HASH STRTAB SYMTAB STRSZ SYMENT */
    for (int i = 0; i < 7; i++) { w64(&f, dyn[i][0]); w64(&f, dyn[i][1]); }

    /* .shstrtab + section headers (linkers read .dynsym/.dynstr/.dynamic through these) */
    static const char *names[SH_COUNT] = {"", ".hash", ".dynsym", ".dynstr", ".text", ".data", ".dynamic", ".shstrtab"};
    uint32_t nm[SH_COUNT];
    for (int i = 0; i < SH_COUNT; i++) nm[i] = (uint32_t)addstr(&shstr, names[i]);
    uint64_t off_shstr = f.n;
    put(&f, shstr.p, shstr.n);
    pad(&f, 8);
    uint64_t shoff = f.n;
    for (int i = 0; i < 8; i++) f.p[shoff_at + i] = (uint8_t)(shoff >> 8 * i);
    const struct { uint32_t type; uint64_t flags, addr, off, size; uint32_t link, info; uint64_t align, entsize; } sh[SH_COUNT] = {
        [SH_HASH]     = {5,  2, off_hash, off_hash, sz_hash, SH_DYNSYM, 0, 4, 4},
        [SH_DYNSYM]   = {11, 2, off_dynsym, off_dynsym, sz_dynsym, SH_DYNSTR, 1, 8, 24},
        [SH_DYNSTR]   = {3,  2, off_dynstr, off_dynstr, dynstr.n, 0, 0, 1, 0},
        [SH_TEXT]     = {1,  6, off_text, off_text, text.n, 0, 0, 16, 0},
        [SH_DATA]     = {1,  3, off_data, off_data, data.n, 0, 0, 8, 0},
        [SH_DYNAMIC]  = {6,  3, off_dynamic, off_dynamic, sz_dynamic, SH_DYNSTR, 0, 8, 16},
        [SH_SHSTRTAB] = {3,  0, 0, off_shstr, shstr.n, 0, 0, 1, 0},
    };
    for (int i = 0; i < SH_COUNT; i++) {
        w32(&f, nm[i]); w32(&f, sh[i].type); w64(&f, sh[i].flags); w64(&f, sh[i].addr);
        w64(&f, sh[i].off); w64(&f, sh[i].size); w32(&f, sh[i].link); w32(&f, sh[i].info);
        w64(&f, sh[i].align); w64(&f, sh[i].entsize);
    }

    FILE *o = fopen(out, "wb");
    if (!o || fwrite(f.p, 1, f.n, o) != f.n || fclose(o)) die("cannot write ", out);
    printf("wrote %s: %d symbols, %zu bytes\n", out, nsyms, f.n);
    return 0;
}
