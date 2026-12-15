/*
 * axml: compile a textual AndroidManifest.xml into Android binary XML.
 *
 *   axml [-r ids.txt] AndroidManifest.xml out.bin
 *
 * Supports the subset of XML that manifests (and adaptive icons) use: elements,
 * attributes, namespace declarations, comments, <?xml?> prolog, standard entities.
 * android:* attributes are mapped to framework resource IDs and typed
 * (bool/int/enum/flags/string/reference) from a built-in table. A reference is
 * a raw id, e.g. android:theme="@0x01030007", or one of the app's own resources
 * by name, android:icon="@mipmap/icon", looked up in the ids file arsc -i wrote.
 */
#define _POSIX_C_SOURCE 200809L   /* POSIX.1-2008 on top of C99: strdup, strndup, strtok_r */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdint.h>

#define ANDROID_NS "http://schemas.android.com/apk/res/android"
#define NONE 0xffffffffU

enum { T_ANY, T_STR, T_INT, T_BOOL, T_REF, T_ENUM, T_FLAGS };
enum { RV_REF = 0x01, RV_STRING = 0x03, RV_DEC = 0x10, RV_HEX = 0x11, RV_BOOL = 0x12 };

typedef struct { const char *name; uint32_t val; } sym;

static const sym orient_syms[] = {
    {"unspecified", (uint32_t)-1}, {"landscape", 0}, {"portrait", 1}, {"user", 2}, {"behind", 3},
    {"sensor", 4}, {"nosensor", 5}, {"sensorLandscape", 6}, {"sensorPortrait", 7},
    {"reverseLandscape", 8}, {"reversePortrait", 9}, {"fullSensor", 10}, {"userLandscape", 11},
    {"userPortrait", 12}, {"fullUser", 13}, {"locked", 14}, {0, 0}};
static const sym launch_syms[] = {
    {"standard", 0}, {"singleTop", 1}, {"singleTask", 2}, {"singleInstance", 3}, {0, 0}};
static const sym config_syms[] = {
    {"mcc", 0x1}, {"mnc", 0x2}, {"locale", 0x4}, {"touchscreen", 0x8}, {"keyboard", 0x10},
    {"keyboardHidden", 0x20}, {"navigation", 0x40}, {"orientation", 0x80}, {"screenLayout", 0x100},
    {"uiMode", 0x200}, {"screenSize", 0x400}, {"smallestScreenSize", 0x800}, {"density", 0x1000},
    {"layoutDirection", 0x2000}, {"colorMode", 0x4000}, {"grammaticalGender", 0x8000},
    {"fontWeightAdjustment", 0x10000000}, {"fontScale", 0x40000000}, {0, 0}};

typedef struct { const char *name; uint32_t id; int type; const sym *syms; } attrdef;
static const attrdef attrs[] = {
    {"theme", 0x01010000, T_REF, 0},
    {"label", 0x01010001, T_STR, 0},
    {"icon", 0x01010002, T_REF, 0},
    {"name", 0x01010003, T_STR, 0},
    {"hasCode", 0x0101000c, T_BOOL, 0},
    {"debuggable", 0x0101000f, T_BOOL, 0},
    {"exported", 0x01010010, T_BOOL, 0},
    {"launchMode", 0x0101001d, T_ENUM, launch_syms},
    {"screenOrientation", 0x0101001e, T_ENUM, orient_syms},
    {"configChanges", 0x0101001f, T_FLAGS, config_syms},
    {"value", 0x01010024, T_ANY, 0},
    {"mimeType", 0x01010026, T_STR, 0},
    {"scheme", 0x01010027, T_STR, 0},
    {"host", 0x01010028, T_STR, 0},
    {"pathPattern", 0x0101002c, T_STR, 0},
    {"minSdkVersion", 0x0101020c, T_INT, 0},
    {"versionCode", 0x0101021b, T_INT, 0},
    {"versionName", 0x0101021c, T_STR, 0},
    {"targetSdkVersion", 0x01010270, T_INT, 0},
    {"maxSdkVersion", 0x01010271, T_INT, 0},
    {"glEsVersion", 0x01010281, T_INT, 0},
    {"required", 0x0101028e, T_BOOL, 0},
    {"drawable", 0x01010199, T_REF, 0},
    {"hardwareAccelerated", 0x010102d3, T_BOOL, 0},
    {"extractNativeLibs", 0x010104ea, T_BOOL, 0},
    {"resizeableActivity", 0x010104f6, T_BOOL, 0},
    {"compileSdkVersion", 0x01010572, T_INT, 0},
    {0, 0, 0, 0}};

static const char *src_name;
static int line = 1;
static void die(const char *m, const char *a)
{
    fprintf(stderr, "axml: %s:%d: %s%s\n", src_name, line, m, a ? a : "");
    exit(1);
}

/* ---------------- string pool ---------------- */
static char **pool;
static uint32_t *pool_res;   /* resource id for first nres entries */
static int npool, nres, cap_pool;

static int intern(const char *s)
{
    for (int i = 0; i < npool; i++) if (!strcmp(pool[i], s)) return i;
    if (npool == cap_pool) {
        cap_pool = cap_pool * 2 + 16;
        pool = realloc(pool, cap_pool * sizeof *pool);
    }
    pool[npool] = strdup(s);
    return npool++;
}

/* ---------------- parsed document ---------------- */
typedef struct {
    char *prefix, *name, *value;   /* prefix may be NULL */
    const char *uri;               /* resolved namespace URI or NULL */
    const attrdef *def;
} xattr;

typedef struct {
    enum { N_NS_START, N_START, N_END, N_NS_END } kind;
    int line;
    char *name;                    /* element name, or ns prefix */
    char *uri;                     /* ns uri */
    xattr *at; int nat;
} xnode;

static xnode *nodes;
static int nnodes, capnodes;
static xnode *add_node(int kind)
{
    if (nnodes == capnodes) { capnodes = capnodes * 2 + 32; nodes = realloc(nodes, capnodes * sizeof *nodes); }
    xnode *n = &nodes[nnodes++];
    memset(n, 0, sizeof *n);
    n->kind = kind;
    n->line = line;
    return n;
}

/* namespace scope stack */
static struct { char *prefix, *uri; int depth; } nss[64];
static int nns;
static const char *ns_lookup(const char *prefix)
{
    for (int i = nns - 1; i >= 0; i--) if (!strcmp(nss[i].prefix, prefix)) return nss[i].uri;
    return NULL;
}

/* ---------------- tiny XML parser ---------------- */
static const char *p;

static void skip_ws(void) { while (isspace((unsigned char)*p)) { if (*p == '\n') line++; p++; } }

static char *read_name(void)
{
    const char *s = p;
    while (*p && (isalnum((unsigned char)*p) || strchr("_-.:", *p))) p++;
    if (p == s) die("expected a name", NULL);
    return strndup(s, p - s);
}

static char *decode(const char *s, size_t n)
{
    char *o = malloc(n + 1), *q = o;
    for (size_t i = 0; i < n;) {
        if (s[i] == '\n') line++;
        if (s[i] != '&') { *q++ = s[i++]; continue; }
        static const struct { const char *e; char c; } ents[] = {
            {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
        size_t k;
        for (k = 0; k < 5; k++) {
            size_t l = strlen(ents[k].e);
            if (i + l <= n && !strncmp(s + i, ents[k].e, l)) { *q++ = ents[k].c; i += l; break; }
        }
        if (k == 5) die("unsupported entity", NULL);
    }
    *q = 0;
    return o;
}

static void split_qname(char *q, char **prefix, char **local)
{
    char *c = strchr(q, ':');
    if (c) { *c = 0; *prefix = q; *local = c + 1; }
    else { *prefix = NULL; *local = q; }
}

static void parse(const char *text)
{
    char *stack[64];
    int depth = 0, seen_root = 0;
    p = text;
    for (;;) {
        skip_ws();
        if (!*p) break;
        if (*p != '<') die("text content is not supported", NULL);
        if (!strncmp(p, "<?", 2)) { const char *e = strstr(p, "?>"); if (!e) die("unterminated <?", NULL); p = e + 2; continue; }
        if (!strncmp(p, "<!--", 4)) {
            const char *e = strstr(p, "-->");
            if (!e) die("unterminated comment", NULL);
            for (; p < e; p++) if (*p == '\n') line++;
            p = e + 3;
            continue;
        }
        if (p[1] == '/') {                               /* end tag */
            p += 2;
            char *nm = read_name();
            skip_ws();
            if (*p++ != '>') die("expected '>'", NULL);
            if (!depth || strcmp(stack[depth - 1], nm)) die("mismatched end tag ", nm);
            depth--;
            add_node(N_END)->name = nm;
            while (nns && nss[nns - 1].depth == depth + 1) {
                xnode *n = add_node(N_NS_END);
                n->name = nss[nns - 1].prefix; n->uri = nss[nns - 1].uri;
                nns--;
            }
            continue;
        }
        /* start tag */
        if (depth == 0 && seen_root) die("multiple root elements", NULL);
        seen_root = 1;
        p++;
        int start_line = line;
        char *nm = read_name();
        xattr *at = NULL; int nat = 0;
        for (;;) {
            skip_ws();
            if (*p == '/' || *p == '>') break;
            char *an = read_name();
            skip_ws();
            if (*p++ != '=') die("expected '=' after ", an);
            skip_ws();
            char qc = *p++;
            if (qc != '"' && qc != '\'') die("expected quoted value for ", an);
            const char *vs = p;
            while (*p && *p != qc) p++;
            if (!*p) die("unterminated attribute value", NULL);
            char *val = decode(vs, p - vs);
            p++;
            if (!strncmp(an, "xmlns:", 6)) {
                if (nns == 64) die("too many namespaces", NULL);
                nss[nns].prefix = strdup(an + 6); nss[nns].uri = val; nss[nns].depth = depth + 1; nns++;
                xnode *n = add_node(N_NS_START);
                n->name = nss[nns - 1].prefix; n->uri = val; n->line = start_line;
                continue;
            }
            if (!strcmp(an, "xmlns")) die("default namespaces are not supported", NULL);
            at = realloc(at, (nat + 1) * sizeof *at);
            memset(&at[nat], 0, sizeof *at);
            split_qname(an, &at[nat].prefix, &at[nat].name);
            at[nat].value = val;
            nat++;
        }
        for (int i = 0; i < nat; i++) {
            if (!at[i].prefix) continue;
            at[i].uri = ns_lookup(at[i].prefix);
            if (!at[i].uri) die("unknown namespace prefix ", at[i].prefix);
            if (!strcmp(at[i].uri, ANDROID_NS)) {
                for (const attrdef *d = attrs; d->name; d++)
                    if (!strcmp(d->name, at[i].name)) at[i].def = d;
                if (!at[i].def) die("unknown android attribute (add it to the table in axml.c): ", at[i].name);
            }
        }
        if (strchr(nm, ':')) die("prefixed element names are not supported: ", nm);
        xnode *n = add_node(N_START);
        n->name = nm; n->at = at; n->nat = nat; n->line = start_line;
        if (*p == '/') {
            p++;
            if (*p++ != '>') die("expected '>'", NULL);
            add_node(N_END)->name = nm;
            while (nns && nss[nns - 1].depth == depth + 1) {
                xnode *e = add_node(N_NS_END);
                e->name = nss[nns - 1].prefix; e->uri = nss[nns - 1].uri;
                nns--;
            }
        } else {
            p++;
            if (depth == 64) die("nesting too deep", NULL);
            stack[depth++] = nm;
        }
    }
    if (depth) die("unclosed element ", stack[depth - 1]);
    if (!seen_root) die("no root element", NULL);
}

/* ---------------- value typing ---------------- */
static int parse_int(const char *s, uint32_t *out, int *hex)
{
    char *end;
    if (!*s) return -1;
    long long v = strtoll(s, &end, 0);
    if (*end) return -1;
    *out = (uint32_t)v;
    *hex = !strncmp(s, "0x", 2) || !strncmp(s, "0X", 2);
    return 0;
}

/* the app's resource ids, from arsc -i: lines "TYPE/NAME 0x7f010000" */
static struct { char name[128]; uint32_t id; } ids[64];
static int nids;
static const char *ids_name;
static void read_ids(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); exit(1); }
    char nm[128];
    unsigned long id;
    while (nids < 64 && fscanf(f, "%127s %lx", nm, &id) == 2) {
        strcpy(ids[nids].name, nm);
        ids[nids++].id = (uint32_t)id;
    }
    if (!feof(f) && nids < 64) { fprintf(stderr, "axml: %s: bad line\n", path); exit(1); }
    fclose(f);
    ids_name = path;
}

static void type_value(xattr *a, uint8_t *type, uint32_t *data, uint32_t *raw)
{
    int t = a->def ? a->def->type : T_STR;
    const char *v = a->value;
    int hex;
    *raw = NONE;
    if (t == T_ANY) {
        if (!strcmp(v, "true") || !strcmp(v, "false")) t = T_BOOL;
        else if (v[0] == '@') t = T_REF;
        else if (!parse_int(v, data, &hex)) t = T_INT;
        else t = T_STR;
    }
    switch (t) {
    case T_STR:
        *type = RV_STRING; *data = *raw = (uint32_t)intern(v);
        return;
    case T_BOOL:
        if (!strcmp(v, "true")) *data = NONE;
        else if (!strcmp(v, "false")) *data = 0;
        else die("expected true/false for ", a->name);
        *type = RV_BOOL;
        return;
    case T_INT:
        if (parse_int(v, data, &hex)) die("expected an integer for ", a->name);
        *type = hex ? RV_HEX : RV_DEC;
        return;
    case T_REF:
        *type = RV_REF;
        if (!strncmp(v, "@0x", 3) && !parse_int(v + 1, data, &hex)) return;
        if (v[0] == '@' && strchr(v, '/')) {
            for (int i = 0; i < nids; i++)
                if (!strcmp(ids[i].name, v + 1)) { *data = ids[i].id; return; }
            die(ids_name ? "no such resource in the ids file: " : "no ids file (-r) to look up ", v);
        }
        die("references are @0x01030007 or @type/name: ", v);
        return;
    case T_ENUM:
        for (const sym *s = a->def->syms; s->name; s++)
            if (!strcmp(s->name, v)) { *type = RV_DEC; *data = s->val; return; }
        die("unknown value for enum attribute: ", v);
        return;
    case T_FLAGS: {
        if (!parse_int(v, data, &hex)) { *type = RV_HEX; return; }
        char *copy = strdup(v), *save, *tok;
        *data = 0;
        for (tok = strtok_r(copy, "|", &save); tok; tok = strtok_r(NULL, "|", &save)) {
            const sym *s;
            for (s = a->def->syms; s->name; s++) if (!strcmp(s->name, tok)) break;
            if (!s->name) die("unknown flag: ", tok);
            *data |= s->val;
        }
        free(copy);
        *type = RV_HEX;
        return;
    }
    }
}

/* ---------------- output ---------------- */
typedef struct { uint8_t *p; size_t n, cap; } buf;
static void bput(buf *b, const void *d, size_t n)
{
    if (b->n + n > b->cap) { b->cap = (b->n + n) * 2 + 256; b->p = realloc(b->p, b->cap); }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void b16(buf *b, uint16_t v) { uint8_t t[2] = {v, v >> 8}; bput(b, t, 2); }
static void b32(buf *b, uint32_t v) { uint8_t t[4] = {v, v >> 8, v >> 16, v >> 24}; bput(b, t, 4); }
static void set32(buf *b, size_t at, uint32_t v) { uint8_t *t = b->p + at; t[0] = v; t[1] = v >> 8; t[2] = v >> 16; t[3] = v >> 24; }

/* UTF-8 -> UTF-16 code units */
static size_t to_utf16(const char *s, uint16_t *o)
{
    size_t n = 0;
    const unsigned char *u = (const unsigned char *)s;
    while (*u) {
        uint32_t c;
        if (*u < 0x80) c = *u++;
        else if ((*u & 0xe0) == 0xc0) { c = (*u++ & 0x1f) << 6; c |= *u++ & 0x3f; }
        else if ((*u & 0xf0) == 0xe0) { c = (*u++ & 0x0f) << 12; c |= (*u++ & 0x3f) << 6; c |= *u++ & 0x3f; }
        else { c = (*u++ & 0x07) << 18; c |= (*u++ & 0x3f) << 12; c |= (*u++ & 0x3f) << 6; c |= *u++ & 0x3f; }
        if (c >= 0x10000) { c -= 0x10000; o[n++] = 0xd800 | (c >> 10); o[n++] = 0xdc00 | (c & 0x3ff); }
        else o[n++] = (uint16_t)c;
    }
    return n;
}

static int str_or_none(const char *s) { return s ? intern(s) : -1; }

static int cmp_attr(const void *x, const void *y)
{
    const xattr *a = x, *b = y;
    if (a->def && b->def) return a->def->id < b->def->id ? -1 : a->def->id > b->def->id;
    if (a->def) return -1;
    if (b->def) return 1;
    return strcmp(a->name, b->name);
}

int main(int argc, char **argv)
{
    if (argc == 5 && !strcmp(argv[1], "-r")) { read_ids(argv[2]); argv += 2; argc -= 2; }
    if (argc != 3) { fprintf(stderr, "usage: axml [-r ids.txt] AndroidManifest.xml out.bin\n"); return 2; }
    src_name = argv[1];
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *text = calloc(1, len + 1);
    if (fread(text, 1, len, f) != (size_t)len) die("read error", NULL);
    fclose(f);

    parse(text);

    /* Pool: android attribute names (with resource ids) first, sorted by id */
    for (const attrdef *d = attrs; d->name; d++) {
        int used = 0;
        for (int i = 0; i < nnodes && !used; i++)
            for (int j = 0; j < nodes[i].nat; j++) if (nodes[i].at[j].def == d) used = 1;
        if (!used) continue;
        intern(d->name);
        pool_res = realloc(pool_res, (nres + 1) * sizeof *pool_res);
        pool_res[nres++] = d->id;
    }
    if (npool != nres) die("internal: resource name collision", NULL);

    /* Body chunks; this also interns the remaining strings */
    buf body = {0};
    for (int i = 0; i < nnodes; i++) {
        xnode *n = &nodes[i];
        line = n->line;
        switch (n->kind) {
        case N_NS_START: case N_NS_END:
            b16(&body, n->kind == N_NS_START ? 0x0100 : 0x0101); b16(&body, 16); b32(&body, 24);
            b32(&body, n->line); b32(&body, NONE);
            b32(&body, intern(n->name)); b32(&body, intern(n->uri));
            break;
        case N_START:
            qsort(n->at, n->nat, sizeof *n->at, cmp_attr);
            b16(&body, 0x0102); b16(&body, 16); b32(&body, 36 + 20 * n->nat);
            b32(&body, n->line); b32(&body, NONE);
            b32(&body, NONE); b32(&body, intern(n->name));
            b16(&body, 20); b16(&body, 20); b16(&body, (uint16_t)n->nat);
            b16(&body, 0); b16(&body, 0); b16(&body, 0);   /* id, class, style index */
            for (int j = 0; j < n->nat; j++) {
                xattr *a = &n->at[j];
                uint8_t type = 0; uint32_t data = 0, raw;
                int nsidx = str_or_none(a->uri);
                b32(&body, nsidx < 0 ? NONE : (uint32_t)nsidx);
                b32(&body, intern(a->name));
                type_value(a, &type, &data, &raw);
                b32(&body, raw);
                b16(&body, 8); uint8_t z = 0; bput(&body, &z, 1); bput(&body, &type, 1);
                b32(&body, data);
            }
            break;
        case N_END:
            b16(&body, 0x0103); b16(&body, 16); b32(&body, 24);
            b32(&body, n->line); b32(&body, NONE);
            b32(&body, NONE); b32(&body, intern(n->name));
            break;
        }
    }

    /* String pool chunk (UTF-16) */
    buf sp = {0}, strs = {0};
    uint32_t *offs = malloc(npool * sizeof *offs);
    for (int i = 0; i < npool; i++) {
        uint16_t *u = malloc((strlen(pool[i]) + 1) * 2 * sizeof *u);
        size_t n = to_utf16(pool[i], u);
        offs[i] = (uint32_t)strs.n;
        if (n > 0x7fff) { b16(&strs, 0x8000 | (uint16_t)(n >> 16)); b16(&strs, (uint16_t)n); }
        else b16(&strs, (uint16_t)n);
        for (size_t k = 0; k < n; k++) b16(&strs, u[k]);
        b16(&strs, 0);
        free(u);
    }
    while (strs.n % 4) { uint8_t z = 0; bput(&strs, &z, 1); }
    uint32_t sp_hdr = 28, strings_start = sp_hdr + 4 * npool;
    b16(&sp, 0x0001); b16(&sp, 28); b32(&sp, strings_start + (uint32_t)strs.n);
    b32(&sp, npool); b32(&sp, 0); b32(&sp, 0);            /* count, styles, flags (UTF-16) */
    b32(&sp, strings_start); b32(&sp, 0);
    for (int i = 0; i < npool; i++) b32(&sp, offs[i]);
    bput(&sp, strs.p, strs.n);

    /* Resource map */
    buf rm = {0};
    b16(&rm, 0x0180); b16(&rm, 8); b32(&rm, 8 + 4 * nres);
    for (int i = 0; i < nres; i++) b32(&rm, pool_res[i]);

    buf out = {0};
    b16(&out, 0x0003); b16(&out, 8); b32(&out, 0);
    bput(&out, sp.p, sp.n);
    bput(&out, rm.p, rm.n);
    bput(&out, body.p, body.n);
    set32(&out, 4, (uint32_t)out.n);

    f = fopen(argv[2], "wb");
    if (!f || fwrite(out.p, 1, out.n, f) != out.n || fclose(f)) { perror(argv[2]); return 1; }
    printf("wrote %s: %zu bytes, %d strings, %d attribute ids\n", argv[2], out.n, npool, nres);
    return 0;
}
