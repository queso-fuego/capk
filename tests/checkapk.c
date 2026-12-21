/*
 * checkapk: verify a capk-built APK (host tool, used by `make check`).
 *
 *   checkapk [-q] app.apk ...   verify each APK; exit 1 if any fails
 *   checkapk -t app.apk         tamper test: corrupt copies in memory, each must be rejected
 *   checkapk -k                 known-answer tests for the SHA-256 / RSA code it relies on
 *   checkapk -l lib.so x.syms   every symbol in a platform/lib list is exported by lib.so
 *
 * Checks:
 *   zip       entries STORED, sizes agree, CRC-32 matches, .so data 16 KiB aligned, rest 4,
 *             no duplicate names
 *   v2-sig    APK Signing Block parsed, content digest recomputed (chunked SHA-256),
 *             RSA PKCS#1 v1.5 signature over signed-data verified, cert key == signer key
 *   manifest  binary XML decoded: package, NativeActivity, lib_name=main, MAIN; hasCode=true,
 *             and the receivers capk.Wake and capk.Widget,
 *             services capk.Play, capk.Follow, capk.Record and capk.Stay and provider capk.Share declared, the last
 *             closed to other apps but for the files they are given
 *   dex       classes.dex, with the two classes for screen readers: header, size and checksum, only capk's classes in
 *             it, their native methods exported by each libmain.so
 *   res       resources.arsc (needed if the manifest has android:icon): chunks nest inside
 *             their parents, and every value that names a res/ file is an entry of the APK
 *   elf       each lib/ABI/libmain.so (at least one; ABI arm64-v8a or x86_64): ET_DYN for
 *             that ABI's machine, PT_LOADs aligned >= 16 KiB, exports
 *             ANativeActivity_onCreate, DT_NEEDED only Android system libraries
 *
 * The zip / signing-block / DER / binary-XML / ELF parsing here is written separately
 * from tools/ (so a misreading of the format in one is not repeated in the other). The
 * SHA-256 and RSA modexp come from tools/ and are pinned by known-answer tests (-k).
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../tools/rsa.h"
#include "../tools/sha256.h"

typedef const uint8_t *P;
static char err[256];   /* reason for the latest failure */
static char info[512];  /* summary of the latest success */
static char first_err[256]; /* reason for the first failing check of a run */
static int silent;       /* tamper mode: print nothing per check */
/* where check_v2 found things, for the tamper test */
static size_t at_digest, at_sig, at_pubkey;

static int fail(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); vsnprintf(err, sizeof err, fmt, ap); va_end(ap);
    return -1;
}
static void note(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); vsnprintf(info, sizeof info, fmt, ap); va_end(ap);
}
#define NEED(c, ...) do { if (!(c)) return fail(__VA_ARGS__); } while (0)

static uint16_t u16(P p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t u32(P p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t u64(P p) { return u32(p) | (uint64_t)u32(p + 4) << 32; }

/* ================================================================ zip */

typedef struct { char name[256]; size_t off, size; } zentry;
static zentry ents[1024];
static int nents;

static uint32_t crc32(P p, size_t n)
{
    uint32_t c = 0xffffffffu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & -(c & 1));
    }
    return ~c;
}

static long find_eocd(P d, size_t len)
{
    if (len < 22) return -1;
    size_t lo = len > 22 + 65535 ? len - 22 - 65535 : 0;
    for (size_t i = len - 22 + 1; i-- > lo;)
        if (u32(d + i) == 0x06054b50 && i + 22 + u16(d + i + 20) == len) return (long)i;
    return -1;
}

static const zentry *zfind(const char *name)
{
    for (int i = 0; i < nents; i++) if (!strcmp(ents[i].name, name)) return &ents[i];
    return NULL;
}

static int check_zip(P d, size_t len)
{
    nents = 0;
    long e = find_eocd(d, len);
    NEED(e >= 0, "no end of central directory");
    uint32_t count = u16(d + e + 10), cdsize = u32(d + e + 12), cdoff = u32(d + e + 16);
    NEED((size_t)cdoff + cdsize == (size_t)e, "central directory not directly before EOCD");
    NEED(count > 0 && count <= sizeof ents / sizeof ents[0], "entry count %u", count);
    size_t o = cdoff;
    for (uint32_t i = 0; i < count; i++) {
        NEED(o + 46 <= (size_t)e && u32(d + o) == 0x02014b50, "bad central directory entry %u", i);
        uint32_t method = u16(d + o + 10), crc = u32(d + o + 16), csz = u32(d + o + 20), usz = u32(d + o + 24);
        uint32_t nl = u16(d + o + 28), xl = u16(d + o + 30), cl = u16(d + o + 32), lh = u32(d + o + 42);
        NEED(nl < sizeof ents[0].name && o + 46 + nl <= (size_t)e, "bad name length");
        zentry *z = &ents[nents++];
        memcpy(z->name, d + o + 46, nl); z->name[nl] = 0;
        for (int j = 0; j < nents - 1; j++) NEED(strcmp(ents[j].name, z->name), "%s: duplicate entry", z->name);
        NEED(method == 0, "%s: not STORED (method %u)", z->name, method);
        NEED(csz == usz, "%s: stored but sizes differ", z->name);
        NEED((size_t)lh + 30 <= cdoff && u32(d + lh) == 0x04034b50, "%s: bad local header", z->name);
        NEED(u16(d + lh + 26) == nl && !memcmp(d + lh + 30, z->name, nl), "%s: local name differs", z->name);
        z->off = lh + 30 + nl + u16(d + lh + 28);
        z->size = usz;
        NEED(z->off + z->size <= cdoff, "%s: data overruns", z->name);
        size_t al = strlen(z->name) > 3 && !strcmp(z->name + strlen(z->name) - 3, ".so") ? 16384 : 4;
        NEED(z->off % al == 0, "%s: data at %zu not %zu-aligned", z->name, z->off, al);
        NEED(crc32(d + z->off, z->size) == crc, "%s: CRC mismatch", z->name);
        o += 46 + nl + xl + cl;
    }
    note("%d entries, aligned, CRCs ok", nents);
    return 0;
}

/* ================================================================ DER */

typedef struct { int tag; P start, val, next; size_t len; } der;

static int der_get(P p, P end, der *t)
{
    if (end - p < 2) return -1;
    t->start = p;
    t->tag = *p++;
    size_t len = *p++;
    if (len & 0x80) {
        int n = len & 0x7f;
        if (n < 1 || n > 4 || end - p < n) return -1;
        for (len = 0; n--;) len = len << 8 | *p++;
    }
    if ((size_t)(end - p) < len) return -1;
    t->val = p; t->len = len; t->next = p + len;
    return 0;
}

/* SubjectPublicKeyInfo -> RSA n, e */
static int spki_rsa(P s, size_t slen, rsa_key *k)
{
    static const uint8_t rsa_oid[] = {0x2a,0x86,0x48,0x86,0xf7,0x0d,0x01,0x01,0x01};
    der a, alg, oid, bits, seq, n, e;
    if (der_get(s, s + slen, &a) || a.tag != 0x30) return -1;
    if (der_get(a.val, a.next, &alg) || alg.tag != 0x30) return -1;
    if (der_get(alg.val, alg.next, &oid) || oid.tag != 6 || oid.len != sizeof rsa_oid ||
        memcmp(oid.val, rsa_oid, sizeof rsa_oid)) return -1;
    if (der_get(alg.next, a.next, &bits) || bits.tag != 3 || bits.len < 1 || bits.val[0]) return -1;
    if (der_get(bits.val + 1, bits.next, &seq) || seq.tag != 0x30) return -1;
    if (der_get(seq.val, seq.next, &n) || n.tag != 2) return -1;
    if (der_get(n.next, seq.next, &e) || e.tag != 2) return -1;
    while (n.len && !n.val[0]) n.val++, n.len--;
    while (e.len && !e.val[0]) e.val++, e.len--;
    if (!n.len || n.len > RSA_MAX_BYTES || !e.len || e.len > RSA_MAX_BYTES) return -1;
    memset(k, 0, sizeof *k);
    memcpy(k->n, n.val, k->nlen = n.len);
    memcpy(k->e, e.val, k->elen = e.len);
    return 0;
}

/* X.509 certificate -> its SubjectPublicKeyInfo element (whole TLV) and CN, if any */
static int cert_spki(P c, size_t clen, P *spki, size_t *slen, char *cn, size_t cnmax)
{
    der cert, tbs, f;
    if (der_get(c, c + clen, &cert) || cert.tag != 0x30) return -1;
    if (der_get(cert.val, cert.next, &tbs) || tbs.tag != 0x30) return -1;
    P p = tbs.val;
    if (der_get(p, tbs.next, &f)) return -1;
    if (f.tag == 0xa0) { p = f.next; }                     /* [0] version */
    for (int i = 0; i < 5; i++) {                          /* serial, sigalg, issuer, validity, subject */
        if (der_get(p, tbs.next, &f)) return -1;
        if (i == 4 && cnmax) {                             /* subject: find CN (2.5.4.3) */
            cn[0] = 0;
            for (P q = f.val; q + 5 < f.next; q++)
                if (q[0] == 6 && q[1] == 3 && q[2] == 0x55 && q[3] == 4 && q[4] == 3) {
                    der s;
                    if (!der_get(q + 5, f.next, &s)) {
                        size_t n = s.len < cnmax - 1 ? s.len : cnmax - 1;
                        memcpy(cn, s.val, n); cn[n] = 0;
                    }
                    break;
                }
        }
        p = f.next;
    }
    if (der_get(p, tbs.next, &f) || f.tag != 0x30) return -1;
    *spki = f.start; *slen = (size_t)(f.next - f.start);
    return 0;
}

/* ================================================================ v2 signature */

/* uint32-length-prefixed slice at *p within [.., end) */
static int lp(P *p, P end, P *val, size_t *len)
{
    if (end - *p < 4) return -1;
    uint32_t n = u32(*p);
    if ((size_t)(end - *p - 4) < n) return -1;
    *val = *p + 4; *len = n; *p += 4 + n;
    return 0;
}

static void chunk_digests(const P seg[3], const size_t segn[3], uint8_t out[32])
{
    uint32_t chunks = 0;
    for (int i = 0; i < 3; i++) chunks += (uint32_t)((segn[i] + (1 << 20) - 1) >> 20);
    sha256_ctx top;
    sha256_init(&top);
    uint8_t hdr[5] = {0x5a, chunks, chunks >> 8, chunks >> 16, chunks >> 24};
    sha256_update(&top, hdr, 5);
    for (int i = 0; i < 3; i++)
        for (size_t o = 0; o < segn[i]; o += 1 << 20) {
            size_t n = segn[i] - o < (1 << 20) ? segn[i] - o : 1 << 20;
            uint8_t h[5] = {0xa5, n, n >> 8, n >> 16, n >> 24}, dg[32];
            sha256_ctx c;
            sha256_init(&c);
            sha256_update(&c, h, 5);
            sha256_update(&c, seg[i] + o, n);
            sha256_final(&c, dg);
            sha256_update(&top, dg, 32);
        }
    sha256_final(&top, out);
}

static int check_v2(P d, size_t len)
{
    long e = find_eocd(d, len);
    NEED(e >= 0, "no EOCD");
    size_t cdoff = u32(d + e + 16);
    NEED(cdoff >= 32 && cdoff <= (size_t)e, "CD offset out of range");
    NEED(!memcmp(d + cdoff - 16, "APK Sig Block 42", 16), "no APK Signing Block");
    uint64_t sz = u64(d + cdoff - 24);
    NEED(sz >= 24 && sz + 8 <= cdoff, "signing block size out of range");
    size_t blk = cdoff - (size_t)sz - 8;
    NEED(u64(d + blk) == sz, "signing block sizes disagree");

    P v2 = NULL; size_t v2n = 0;
    for (P p = d + blk + 8, end = d + cdoff - 24; p < end;) {
        NEED(end - p >= 12, "truncated id-value pair");
        uint64_t n = u64(p);
        NEED(n >= 4 && n <= (uint64_t)(end - p - 8), "id-value pair overruns");
        if (u32(p + 8) == 0x7109871a) { v2 = p + 12; v2n = (size_t)n - 4; }
        p += 8 + n;
    }
    NEED(v2, "no v2 signature scheme block");

    P q = v2, signers, signer, signed_, sigs, pub, dig, certs, x;
    size_t nsigners, nsigner, nsigned, nsigs, npub, ndig, ncerts, nx;
    NEED(!lp(&q, v2 + v2n, &signers, &nsigners), "bad signers");
    q = signers;
    NEED(!lp(&q, signers + nsigners, &signer, &nsigner), "no signer");
    NEED(q == signers + nsigners, "expected exactly 1 signer");
    q = signer;
    NEED(!lp(&q, signer + nsigner, &signed_, &nsigned) && !lp(&q, signer + nsigner, &sigs, &nsigs) &&
         !lp(&q, signer + nsigner, &pub, &npub), "bad signer layout");
    q = signed_;
    NEED(!lp(&q, signed_ + nsigned, &dig, &ndig) && !lp(&q, signed_ + nsigned, &certs, &ncerts),
         "bad signed-data layout");

    at_pubkey = (size_t)(pub - d);
    rsa_key key;
    NEED(!spki_rsa(pub, npub, &key), "signer public key is not RSA");
    q = certs;
    NEED(!lp(&q, certs + ncerts, &x, &nx), "no certificate");
    P cspki; size_t ncspki; char cn[64];
    NEED(!cert_spki(x, nx, &cspki, &ncspki, cn, sizeof cn), "cannot parse certificate");
    NEED(ncspki == npub && !memcmp(cspki, pub, npub), "certificate key != signer key");

    /* signatures: every one must be 0x0103 (RSA PKCS#1 v1.5 SHA-256) and verify */
    uint8_t h[32], want[32] = {0};
    int nsig = 0, have_digest = 0;
    sha256(signed_, nsigned, h);
    for (P s = sigs; s < sigs + nsigs;) {
        P one, sig; size_t none, nsig_;
        NEED(!lp(&s, sigs + nsigs, &one, &none) && none >= 8, "bad signature record");
        uint32_t algo = u32(one);
        P r = one + 4;
        NEED(!lp(&r, one + none, &sig, &nsig_), "bad signature value");
        NEED(algo == 0x0103, "signature algorithm 0x%04x not supported by checkapk", algo);
        at_sig = (size_t)(sig - d);
        NEED(nsig_ == key.nlen, "signature length %zu != key length %zu", nsig_, key.nlen);
        NEED(!rsa_verify_sha256(&key, h, sig), "signature does not verify");
        nsig++;
    }
    NEED(nsig, "no signatures");
    for (P s = dig; s < dig + ndig;) {
        P one, v; size_t none, nv;
        NEED(!lp(&s, dig + ndig, &one, &none) && none >= 8, "bad digest record");
        P r = one + 4;
        NEED(!lp(&r, one + none, &v, &nv), "bad digest value");
        if (u32(one) == 0x0103 && nv == 32) { memcpy(want, v, 32); have_digest = 1; at_digest = (size_t)(v - d); }
    }
    NEED(have_digest, "no SHA-256 content digest");

    /* recompute: [0, blk) + central directory + EOCD with CD offset := blk */
    size_t eocdn = len - (size_t)e;
    uint8_t *eocd = malloc(eocdn);
    NEED(eocd, "out of memory");
    memcpy(eocd, d + e, eocdn);
    eocd[16] = blk; eocd[17] = blk >> 8; eocd[18] = blk >> 16; eocd[19] = blk >> 24;
    const P seg[3] = {d, d + cdoff, eocd};
    const size_t segn[3] = {blk, (size_t)e - cdoff, eocdn};
    uint8_t got[32];
    chunk_digests(seg, segn, got);
    free(eocd);
    NEED(!memcmp(got, want, 32), "content digest mismatch (APK changed after signing)");
    note("v2 ok, %d sig, RSA-%zu, cert CN=%s", nsig, key.nlen * 8, cn);
    return 0;
}

/* ================================================================ binary XML */

#define MAXSTR 512
#define MAXEL 64
#define MAXAT 16
static char *strs[MAXSTR];
static int nstrs;
typedef struct { const char *name; int bool_, has_bool; uint32_t int_; int has_int; const char *s; } attr;
typedef struct { const char *tag; attr a[MAXAT]; int na; } elem;
static elem els[MAXEL];
static int nels;

static void free_strs(void) { for (int i = 0; i < nstrs; i++) free(strs[i]); nstrs = 0; }

static int read_pool(P b, size_t n, size_t o, size_t hsize)
{
    NEED(o + 28 <= n, "short string pool");
    uint32_t cnt = u32(b + o + 8), flags = u32(b + o + 16), start = u32(b + o + 20), csz = u32(b + o + 4);
    NEED(cnt <= MAXSTR && o + hsize + 4 * cnt <= n && start < csz, "bad string pool");
    for (uint32_t k = 0; k < cnt; k++) {
        size_t s = o + start + u32(b + o + hsize + 4 * k), ln;
        NEED(s + 4 <= o + csz, "string %u out of range", k);
        char *out;
        if (flags & 0x100) {                              /* UTF-8 */
            s += b[s] & 0x80 ? 2 : 1;                     /* skip UTF-16 length */
            ln = b[s++];
            if (ln & 0x80) ln = (ln & 0x7f) << 8 | b[s++];
            NEED(s + ln <= o + csz, "string %u overruns", k);
            out = malloc(ln + 1);
            memcpy(out, b + s, ln); out[ln] = 0;
        } else {                                          /* UTF-16LE, keep ASCII only */
            ln = u16(b + s); s += 2;
            if (ln & 0x8000) { ln = (ln & 0x7fff) << 16 | u16(b + s); s += 2; }
            NEED(s + 2 * ln <= o + csz, "string %u overruns", k);
            out = malloc(ln + 1);
            for (size_t i = 0; i < ln; i++) { uint16_t c = u16(b + s + 2 * i); out[i] = c < 128 ? (char)c : '?'; }
            out[ln] = 0;
        }
        strs[nstrs++] = out;
    }
    return 0;
}

static const char *S(int32_t i) { return i >= 0 && i < nstrs ? strs[i] : NULL; }

static int decode_axml(P b, size_t n)
{
    free_strs(); nels = 0;
    NEED(n >= 8 && u16(b) == 3 && u16(b + 2) == 8, "not binary XML");
    NEED(u32(b + 4) == n, "XML size field != entry size");
    for (size_t o = 8; o < n;) {
        NEED(o + 8 <= n, "truncated chunk");
        uint16_t type = u16(b + o), hsize = u16(b + o + 2);
        uint32_t csize = u32(b + o + 4);
        NEED(csize >= 8 && csize <= n - o, "bad chunk at %zu", o);
        if (type == 0x0001) {
            if (read_pool(b, n, o, hsize)) return -1;
        } else if (type == 0x0102) {
            NEED(nels < MAXEL && hsize + 20u <= csize, "bad start element");
            P x = b + o + hsize;
            elem *el = &els[nels++];
            el->tag = S((int32_t)u32(x + 4));
            uint16_t astart = u16(x + 8), asize = u16(x + 10), acount = u16(x + 12);
            NEED(el->tag && acount <= MAXAT && asize >= 20 &&
                 hsize + astart + (size_t)acount * asize <= csize, "bad attributes");
            el->na = acount;
            for (int k = 0; k < acount; k++) {
                P a = x + astart + k * asize;
                attr *at = &el->a[k];
                const char *ns = S((int32_t)u32(a));
                at->name = S((int32_t)u32(a + 4));
                NEED(at->name, "attribute without name");
                if (ns && strcmp(ns, "http://schemas.android.com/apk/res/android")) at->name = "?";
                uint8_t dtype = a[15];
                uint32_t dval = u32(a + 16);
                at->s = dtype == 0x03 ? S((int32_t)dval) : S((int32_t)u32(a + 8));
                at->has_bool = dtype == 0x12;
                at->has_int = dtype == 0x10 || dtype == 0x11;
                at->int_ = dval;
                at->bool_ = dval != 0;
            }
        }
        o += csize;
    }
    return 0;
}

static const attr *getattr(const elem *e, const char *name)
{
    for (int i = 0; i < e->na; i++) if (!strcmp(e->a[i].name, name)) return &e->a[i];
    return NULL;
}

/* first element with tag whose attribute `key` equals `val` (key NULL: any) */
static const elem *findel(const char *tag, const char *key, const char *val)
{
    for (int i = 0; i < nels; i++) {
        if (strcmp(els[i].tag, tag)) continue;
        if (!key) return &els[i];
        const attr *a = getattr(&els[i], key);
        if (a && a->s && !strcmp(a->s, val)) return &els[i];
    }
    return NULL;
}

/* the functions that each libmain.so must export: the classes' native methods */
static char natives[32][256];
static int nnatives;

/* string i of classes.dex, or NULL; they are short enough for a length of one byte */
static const char *dex_string(P b, size_t n, uint32_t i)
{
    uint32_t strs = u32(b + 60), nstr = u32(b + 56);
    if (i >= nstr || strs + 4 * (uint64_t)nstr > n) return NULL;
    uint64_t at = u32(b + strs + 4 * i);
    return at < n && b[at] < 0x80 && at + b[at] + 2 <= n && !b[at + b[at] + 1] ? (const char *)b + at + 1 : NULL;
}
static const char *dex_type(P b, size_t n, uint32_t i)
{
    uint32_t tys = u32(b + 68), nty = u32(b + 64);
    return i < nty && tys + 4 * (uint64_t)nty <= n ? dex_string(b, n, u32(b + tys + 4 * i)) : NULL;
}
static uint32_t dex_uleb(P b, size_t n, size_t *at)
{
    uint32_t v = 0;
    for (int shift = 0; *at < n && shift < 32; shift += 7) {
        uint8_t c = b[(*at)++];
        v |= (uint32_t)(c & 0x7f) << shift;
        if (!(c & 0x80)) break;
    }
    return v;
}

/* JNI's longer name for a method that has a namesake in its class: "__" and its parameters' types */
static void jni_long_name(P b, size_t n, uint32_t method, char *d, size_t size)
{
    uint32_t proto = u32(b + 76) + 12 * (u32(b + u32(b + 92) + 8 * method) >> 16);
    uint32_t list = proto + 12 <= n ? u32(b + proto + 8) : 0;
    size_t k = strlen(d);
    d[k++] = '_';
    d[k++] = '_';
    for (uint32_t i = 0; list && list + 4 <= n && i < u32(b + list) && list + 6 + 2 * i <= n; i++) {
        const uint8_t *t = b + list + 4 + 2 * i;
        for (const char *s = dex_type(b, n, t[0] | (uint32_t)t[1] << 8); s && *s && k + 3 < size; s++) {
            if (*s == '/') d[k++] = '_';
            else if (*s == ';') { d[k++] = '_'; d[k++] = '2'; }
            else if (*s == '[') { d[k++] = '_'; d[k++] = '3'; }
            else d[k++] = *s;
        }
    }
    d[k] = 0;
}

/* classes.dex holds only the classes of tools/mkdex.c, those that the manifest has to declare
   are there, and natives gets their methods */
static int check_dex(P b, size_t n)
{
    static const struct { const char *type, *tag, *name; } known[] = {
        { "Lcapk/Wake;", "receiver", "capk.Wake" }, { "Lcapk/Play;", "service", "capk.Play" },
        { "Lcapk/Widget;", "receiver", "capk.Widget" }, { "Lcapk/Job;", "service", "capk.Job" }, { "Lcapk/Follow;", "service", "capk.Follow" },
        { "Lcapk/Record;", "service", "capk.Record" }, { "Lcapk/Stay;", "service", "capk.Stay" }, { "Lcapk/Share;", "provider", "capk.Share" }, { "Lcapk/Keys;", NULL, NULL }, { "Lcapk/Noisy;", NULL, NULL },
        { "Lcapk/Access;", NULL, NULL }, { "Lcapk/Nodes;", NULL, NULL }, { "Lcapk/Place;", NULL, NULL }, { "Lcapk/Sky;", NULL, NULL },
        { "Lcapk/Near;", NULL, NULL }, { "Lcapk/Link;", NULL, NULL }, { "Lcapk/Radio;", NULL, NULL } };
    enum { KNOWN = sizeof known / sizeof *known };
    int has[KNOWN] = { 0 };
    nnatives = 0;
    if (b) {
        NEED(n >= 0x70 && !memcmp(b, "dex\n035", 8), "classes.dex: not dex 035");
        NEED(u32(b + 32) == n && u32(b + 36) == 0x70 && u32(b + 40) == 0x12345678, "classes.dex: bad header");
        uint32_t lo = 1, hi = 0;                              /* Adler-32 */
        for (size_t i = 12; i < n; i++) { lo = (lo + b[i]) % 65521; hi = (hi + lo) % 65521; }
        NEED(u32(b + 8) == (hi << 16 | lo), "classes.dex: checksum mismatch");
        uint32_t nm = u32(b + 88), ms = u32(b + 92), nc = u32(b + 96), cs = u32(b + 100);
        NEED(nc && cs + 32 * (uint64_t)nc <= n && ms + 8 * (uint64_t)nm <= n, "classes.dex: bad tables");
        for (uint32_t i = 0; i < nc; i++) {
            const char *type = dex_type(b, n, u32(b + cs + 32 * i));
            int k = 0;
            while (type && k < KNOWN && strcmp(type, known[k].type)) k++;
            NEED(type && k < KNOWN, "classes.dex: an unknown class %s", type ? type : "");
            has[k] = 1;
            size_t at = u32(b + cs + 32 * i + 24);
            uint32_t count[4];
            for (int f = 0; f < 4; f++) count[f] = dex_uleb(b, n, &at);
            NEED(!count[0] && !count[1], "classes.dex: %s has fields", type);
            int first = nnatives;
            uint32_t place[32];
            for (int list = 2; list < 4; list++) {
                for (uint32_t m = 0, c = 0; c < count[list]; c++) {
                    m += dex_uleb(b, n, &at);
                    uint32_t flags = dex_uleb(b, n, &at);
                    (void)dex_uleb(b, n, &at);                /* its code */
                    const char *name = m < nm ? dex_string(b, n, u32(b + ms + 8 * m + 4)) : NULL;
                    NEED(name && nnatives < 32, "classes.dex: bad methods in %s", type);
                    if (!(flags & 0x100)) continue;           /* ACC_NATIVE */
                    place[nnatives] = m;
                    snprintf(natives[nnatives++], sizeof *natives, "Java_capk_%.*s_%s", (int)strlen(type) - 7, type + 6, name);
                }
            }
            for (int k = first; k < nnatives; k++) {
                int same = 0;
                char name[sizeof *natives];
                strcpy(name, natives[k]);
                for (int o = k + 1; o < nnatives; o++)
                    if (!strcmp(natives[o], name)) { same = 1; jni_long_name(b, n, place[o], natives[o], sizeof *natives); }
                if (same) jni_long_name(b, n, place[k], natives[k], sizeof *natives);
            }
        }
    }
    for (int k = 0; k < KNOWN; k++)
        if (known[k].tag) NEED(!findel(known[k].tag, "name", known[k].name) == !has[k], "%s %s",
                               known[k].name, has[k] ? "is in classes.dex, but not in the manifest"
                                                     : "is in the manifest, but not in classes.dex");
    for (int k = 0; k < KNOWN; k++)
        if (!strcmp(known[k].type, "Lcapk/Access;") || !strcmp(known[k].type, "Lcapk/Nodes;"))
            NEED(has[k], "classes.dex has no %s: a screen reader finds nothing", known[k].type);
    static const struct { const char *name, *type; uint32_t value; } services[] = {
        { "capk.Play", "mediaPlayback", 2 }, { "capk.Follow", "location", 8 }, { "capk.Record", "microphone", 128 },
        { "capk.Stay", "specialUse", 0x40000000 } };
    for (size_t i = 0; i < sizeof services / sizeof *services; i++) {
        const elem *e = findel("service", "name", services[i].name);
        const attr *type = e ? getattr(e, "foregroundServiceType") : NULL;
        NEED(!e || (type && type->has_int && type->int_ == services[i].value), "%s: foregroundServiceType is not %s",
             services[i].name, services[i].type);
    }
    const elem *e = findel("service", "name", "capk.Job");
    const attr *may = e ? getattr(e, "permission") : NULL;
    NEED(!e || (may && may->s && !strcmp(may->s, "android.permission.BIND_JOB_SERVICE")), "capk.Job: without its permission Android does not run it");
    NEED(!e || (findel("uses-permission", "name", "android.permission.RECEIVE_BOOT_COMPLETED")
                && findel("uses-permission", "name", "android.permission.ACCESS_NETWORK_STATE")),
         "capk.Job: Android does not schedule it without RECEIVE_BOOT_COMPLETED and ACCESS_NETWORK_STATE");
    e = findel("provider", "name", "capk.Share");
    if (e) {
        const attr *open = getattr(e, "exported"), *grant = getattr(e, "grantUriPermissions"), *at = getattr(e, "authorities");
        const attr *pkg = getattr(findel("manifest", NULL, NULL), "package");
        size_t len = pkg && pkg->s ? strlen(pkg->s) : 0;
        NEED(open && open->has_bool && !open->bool_, "capk.Share: exported is not false");
        NEED(grant && grant->has_bool && grant->bool_, "capk.Share: grantUriPermissions is not true");
        NEED(at && at->s && len && !strncmp(at->s, pkg->s, len) && !strcmp(at->s + len, ".files"),
             "capk.Share: authorities is not the package and .files");
    }
    return 0;
}

static int check_manifest(P d)
{
    const zentry *z = zfind("AndroidManifest.xml");
    NEED(z, "no AndroidManifest.xml");
    if (decode_axml(d + z->off, z->size)) return -1;
    const elem *m = findel("manifest", NULL, NULL), *app = findel("application", NULL, NULL);
    NEED(m && app, "no <manifest>/<application>");
    const attr *pkg = getattr(m, "package"), *hc = getattr(app, "hasCode");
    NEED(pkg && pkg->s && strchr(pkg->s, '.'), "bad or missing package");
    const zentry *dex = zfind("classes.dex");
    NEED(hc && hc->has_bool && !hc->bool_ == !dex, "application hasCode is not %s", dex ? "true" : "false");
    if (check_dex(dex ? d + dex->off : NULL, dex ? dex->size : 0)) return -1;
    NEED(findel("activity", "name", "android.app.NativeActivity"), "no android.app.NativeActivity");
    const elem *md = findel("meta-data", "name", "android.app.lib_name");
    const attr *v = md ? getattr(md, "value") : NULL;
    NEED(v && v->s && !strcmp(v->s, "main"), "android.app.lib_name is not \"main\"");
    NEED(findel("action", "name", "android.intent.action.MAIN"), "no MAIN intent action");
    note("package %s, %d elements", pkg->s, nels);
    if (dex) note("classes.dex: %d native methods", nnatives);
    return 0;
}

/* ================================================================ resources */

static int check_res(P d)
{
    const elem *app = findel("application", NULL, NULL);
    int icon = app && getattr(app, "icon");
    free_strs();                                  /* the table's strings replace the manifest's */
    const zentry *z = zfind("resources.arsc");
    if (!z) {
        NEED(!icon, "android:icon but no resources.arsc");
        note("none");
        return 0;
    }
    P b = d + z->off;
    size_t n = z->size;
    NEED(n >= 12 && u16(b) == 0x0002 && u16(b + 2) == 12 && u32(b + 4) == n, "bad table header");
    int values = 0, files = 0, packages = 0, pool = 0;
    for (size_t o = 12; o < n;) {
        NEED(o + 8 <= n, "chunk header past the end");
        uint16_t type = u16(b + o), hs = u16(b + o + 2);
        uint32_t cs = u32(b + o + 4);
        NEED(hs >= 8 && cs >= hs && cs % 4 == 0 && o + cs <= n, "bad chunk at %zu", o);
        if (type == 0x0001) {
            NEED(!pool++, "two global string pools");
            if (read_pool(b, o + cs, o, hs)) return -1;
        } else if (type == 0x0200) {
            NEED(pool, "package before the string pool");
            NEED(hs >= 284 && u32(b + o + 8) == 0x7f, "package id is not 0x7f");
            packages++;
            for (size_t c = o + hs; c < o + cs;) {    /* type strings, key strings, specs, types */
                NEED(c + 8 <= o + cs, "chunk past its package");
                uint16_t t = u16(b + c), h = u16(b + c + 2);
                uint32_t sz = u32(b + c + 4);
                NEED(h >= 8 && sz >= h && sz % 4 == 0 && c + sz <= o + cs, "bad chunk at %zu", c);
                if (t == 0x0201) {                    /* ResTable_type: entries of one config */
                    NEED(h >= 20 && !(b[c + 9] & 1), "unsupported type chunk");
                    uint32_t ne = u32(b + c + 12), start = u32(b + c + 16);
                    NEED(h + 4 * (size_t)ne <= start && start <= sz, "bad entry offsets");
                    for (uint32_t e = 0; e < ne; e++) {
                        uint32_t off = u32(b + c + h + 4 * e);
                        if (off == 0xffffffffu) continue;
                        size_t en = c + start + off;
                        NEED(en + 8 <= c + sz, "entry %u out of range", e);
                        if (u16(b + en + 2) & 1) continue;        /* a style or array */
                        size_t v = en + u16(b + en);
                        NEED(v + 8 <= c + sz && u16(b + v) == 8, "bad value in entry %u", e);
                        values++;
                        const char *s = b[v + 3] == 0x03 ? S((int32_t)u32(b + v + 4)) : NULL;
                        NEED(b[v + 3] != 0x03 || s, "string %u out of range", u32(b + v + 4));
                        if (s && !strncmp(s, "res/", 4)) {
                            NEED(zfind(s), "%s: named in resources.arsc but not in the APK", s);
                            files++;
                        }
                    }
                }
                c += sz;
            }
        }
        o += cs;
    }
    NEED(packages == 1, "%d packages", packages);
    note("%d values, %d files in res/", values, files);
    return 0;
}

/* ================================================================ ELF */

static const char *ndk_libs[] = {"libandroid.so", "liblog.so", "libm.so", "libc.so", "libdl.so",
    "libEGL.so", "libGLESv2.so", "libGLESv3.so", "libvulkan.so", "libaaudio.so", "libOpenSLES.so",
    "libjnigraphics.so", "libz.so", "libmediandk.so", "libcamera2ndk.so", "libnativewindow.so",
    "libsync.so", NULL};

/* Android ABI directory -> ELF e_machine */
static const struct { const char *abi; uint16_t machine; } abis[] = {
    {"arm64-v8a", 183}, {"x86_64", 62}, {NULL, 0}};

/* the i-th lib/ABI/libmain.so entry, or NULL */
static const zentry *zlib(int i)
{
    for (int k = 0; k < nents; k++)
        if (!strncmp(ents[k].name, "lib/", 4) && i-- == 0) return &ents[k];
    return NULL;
}

/* one libmain.so; on success appends "ABI: N bytes, E export(s), needs L" to sum */
static int check_so(P so, size_t n, const char *abi, uint16_t machine, char *sum, size_t sumsz)
{
    NEED(n >= 64 && !memcmp(so, "\x7f" "ELF\x02\x01", 6), "not a 64-bit little-endian ELF");
    NEED(u16(so + 16) == 3, "not ET_DYN");
    NEED(u16(so + 18) == machine, "e_machine %u, want %u for %s", u16(so + 18), machine, abi);
    uint64_t phoff = u64(so + 32), shoff = u64(so + 40);
    uint16_t phes = u16(so + 54), phn = u16(so + 56), shes = u16(so + 58), shn = u16(so + 60);
    NEED(phoff + (uint64_t)phes * phn <= n && shoff + (uint64_t)shes * shn <= n, "headers out of range");

    struct { uint64_t off, va, sz; } ld[8]; int nld = 0;
    uint64_t dynoff = 0, dynsz = 0;
    for (int i = 0; i < phn; i++) {
        P ph = so + phoff + (size_t)i * phes;
        uint32_t type = u32(ph);
        if (type == 1) {
            NEED(nld < 8, "too many PT_LOAD");
            NEED(u64(ph + 48) >= 16384, "PT_LOAD align %llu < 16384", (unsigned long long)u64(ph + 48));
            ld[nld].off = u64(ph + 8); ld[nld].va = u64(ph + 16); ld[nld].sz = u64(ph + 32); nld++;
        } else if (type == 2) { dynoff = u64(ph + 8); dynsz = u64(ph + 32); }
    }
    NEED(nld && dynsz && dynoff + dynsz <= n, "no PT_LOAD / PT_DYNAMIC");

    uint64_t strva = 0, symva = 0, needed[16]; int nneed = 0;
    for (uint64_t o = dynoff; o + 16 <= dynoff + dynsz; o += 16) {
        int64_t tag = (int64_t)u64(so + o);
        uint64_t val = u64(so + o + 8);
        if (!tag) break;
        if (tag == 1 && nneed < 16) needed[nneed++] = val;
        if (tag == 5) strva = val;
        if (tag == 6) symva = val;
    }
    uint64_t stroff = 0, symoff = 0; int found = 0;
    for (int i = 0; i < nld; i++) {
        if (strva >= ld[i].va && strva < ld[i].va + ld[i].sz) { stroff = strva - ld[i].va + ld[i].off; found |= 1; }
        if (symva >= ld[i].va && symva < ld[i].va + ld[i].sz) { symoff = symva - ld[i].va + ld[i].off; found |= 2; }
    }
    NEED(found == 3 && stroff < n && symoff < n, "DT_STRTAB/DT_SYMTAB not in a PT_LOAD");
    #define CSTR(off) ((const char *)so + stroff + (off))
    #define CSTR_OK(off) (stroff + (off) < n && memchr(so + stroff + (off), 0, n - stroff - (off)))

    char libs[160] = "";
    for (int i = 0; i < nneed; i++) {
        NEED(CSTR_OK(needed[i]), "bad DT_NEEDED string");
        int ok = 0;
        for (const char **l = ndk_libs; *l; l++) ok |= !strcmp(*l, CSTR(needed[i]));
        NEED(ok, "DT_NEEDED is not an Android system library: %s", CSTR(needed[i]));
        snprintf(libs + strlen(libs), sizeof libs - strlen(libs), "%s%s", i ? "," : "", CSTR(needed[i]));
    }

    uint64_t nsym = 0;       /* .dynsym size from section headers (kept by -s) */
    for (int i = 0; i < shn; i++) {
        P sh = so + shoff + (size_t)i * shes;
        if (u32(sh + 4) == 11) {
            NEED(u64(sh + 24) == symoff, ".dynsym section != DT_SYMTAB");
            nsym = u64(sh + 32) / 24;
        }
    }
    NEED(nsym && symoff + nsym * 24 <= n, "no .dynsym");
    int exports = 0, oncreate = 0, methods = 0;
    for (uint64_t i = 1; i < nsym; i++) {
        P s = so + symoff + i * 24;
        int bind = s[4] >> 4;
        if (u16(s + 6) == 0 || (bind != 1 && bind != 2)) continue;   /* undefined or local */
        NEED(CSTR_OK(u32(s)), "bad symbol name");
        exports++;
        oncreate |= !strcmp(CSTR(u32(s)), "ANativeActivity_onCreate");
        for (int k = 0; k < nnatives; k++) methods += !strcmp(CSTR(u32(s)), natives[k]);
    }
    NEED(oncreate, "ANativeActivity_onCreate not exported");
    NEED(methods == nnatives, "classes.dex has %d native methods, %d of them exported", nnatives, methods);
    size_t at = strlen(sum);
    snprintf(sum + at, sumsz - at, "%s%s: %zu bytes, %d export(s), needs %s", at ? "; " : "", abi, n,
             exports, libs);
    return 0;
}

static int check_elf(P d)
{
    char sum[sizeof info] = "";
    const zentry *z;
    int i;
    for (i = 0; (z = zlib(i)); i++) {
        int a;
        for (a = 0; abis[a].abi; a++) {
            size_t k = strlen(abis[a].abi);
            if (!strncmp(z->name + 4, abis[a].abi, k) && !strcmp(z->name + 4 + k, "/libmain.so")) break;
        }
        NEED(abis[a].abi, "unexpected %s (want lib/{arm64-v8a,x86_64}/libmain.so)", z->name);
        if (check_so(d + z->off, z->size, abis[a].abi, abis[a].machine, sum, sizeof sum)) {
            char why[sizeof err];
            memcpy(why, err, sizeof why);
            return fail("%s: %s", abis[a].abi, why);
        }
    }
    NEED(i, "no lib/ABI/libmain.so");
    note("%s", sum);
    return 0;
}

/* ================================================================ driver */

static uint8_t *readfile(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    uint8_t *b = n > 0 ? malloc((size_t)n) : NULL;
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    fclose(f);
    *len = (size_t)n;
    return b;
}

/* run all checks; returns number failed; print per check unless quiet (failures always) */
static int check_buf(P d, size_t len, int quiet, const char **first_bad)
{
    static const char *names[] = {"zip", "v2-sig", "manifest", "res", "elf"};
    int bad = 0;
    *first_bad = NULL;
    for (int i = 0; i < 5; i++) {
        int r;
        err[0] = info[0] = 0;
        if (i == 0) r = check_zip(d, len);
        else if (i == 1) r = check_v2(d, len);
        else if (nents == 0) r = fail("skipped: zip unreadable");
        else if (i == 2) r = check_manifest(d);
        else if (i == 3) r = check_res(d);
        else r = check_elf(d);
        if (r && !*first_bad) { *first_bad = names[i]; snprintf(first_err, sizeof first_err, "%s", err); }
        bad += r != 0;
        if (!silent && (r || !quiet)) printf("  %s %-9s %s\n", r ? "BAD" : "ok ", names[i], r ? err : info);
    }
    free_strs();
    return bad;
}

/* tamper test: every corruption must be rejected by the expected check */
static int tamper(const char *path)
{
    size_t len;
    uint8_t *orig = readfile(path, &len), *d = malloc(len);
    if (!orig || !d) { printf("FAIL cannot read %s\n", path); return 1; }
    const char *bad;
    silent = 1;
    if (check_buf(orig, len, 1, &bad)) { printf("FAIL %s does not verify to begin with\n", path); return 1; }
    const zentry *so = zlib(0), *mf = zfind("AndroidManifest.xml");
    long e = find_eocd(orig, len);
    size_t cdoff = u32(orig + e + 16);
    struct { const char *what; size_t off; const char *want, *why; } t[] = {
        {"byte in libmain.so",          so->off + 200,          "zip",    "CRC mismatch"},
        {"byte in manifest",            mf->off + mf->size / 2, "zip",    "CRC mismatch"},
        {"byte in signed digest",       at_digest + 5,          "v2-sig", "signature does not verify"},
        {"byte in signature",           at_sig + 77,            "v2-sig", "signature does not verify"},
        {"byte in signer public key",   at_pubkey + 100,        "v2-sig", "certificate key != signer key"},
        {"byte in central directory",   cdoff + 20,             "zip",    NULL},
        {"byte in EOCD comment length", (size_t)e + 21,         "zip",    NULL},
    };
    int fails = 0;
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
        memcpy(d, orig, len);
        d[t[i].off] ^= 0x01;
        int r = check_buf(d, len, 1, &bad);
        const char *why = first_err;
        int ok = r && !strcmp(bad, t[i].want) && (!t[i].why || strstr(why, t[i].why));
        printf("%s tamper: %-28s -> %s: %s\n", ok ? "ok  " : "FAIL", t[i].what, r ? bad : "accepted",
               r ? why : "");
        fails += !ok;
    }
    /* digest-consistent but re-signed content: patch a .so byte and fix its CRC, so only
       the v2 digest can notice */
    memcpy(d, orig, len);
    d[so->off + 200] ^= 0x01;
    for (size_t o = cdoff; o < (size_t)e; o += 46 + u16(d + o + 28) + u16(d + o + 30) + u16(d + o + 32))
        if (u32(d + o + 42) + 30 + u16(d + o + 28) + u16(d + u32(d + o + 42) + 28) == so->off) {
            uint32_t c = crc32(d + so->off, so->size), lh = u32(d + o + 42);
            for (int k = 0; k < 4; k++) d[o + 16 + k] = d[lh + 14 + k] = (uint8_t)(c >> 8 * k);
        }
    int r = check_buf(d, len, 1, &bad);
    int ok = r && !strcmp(bad, "v2-sig") && strstr(first_err, "content digest mismatch");
    printf("%s tamper: %-28s -> %s: %s\n", ok ? "ok  " : "FAIL", "libmain.so byte, CRC fixed",
           r ? bad : "accepted", r ? first_err : "");
    fails += !ok;
    free(orig); free(d);
    return fails != 0;
}

/* known answers for the SHA-256 and RSA code borrowed from tools/ */
static int kat(void)
{
    static const struct { const char *msg; const char *hex; } v[] = {
        {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
         "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
    };
    int fails = 0;
    char hex[65];
    uint8_t h[32];
    for (size_t i = 0; i < sizeof v / sizeof *v; i++) {
        sha256(v[i].msg, strlen(v[i].msg), h);
        for (int k = 0; k < 32; k++) sprintf(hex + 2 * k, "%02x", h[k]);
        int ok = !strcmp(hex, v[i].hex);
        printf("%s sha256 \"%.10s%s\"\n", ok ? "ok  " : "FAIL", v[i].msg, strlen(v[i].msg) > 10 ? "..." : "");
        fails += !ok;
    }
    /* one million 'a', fed in uneven pieces to exercise buffering */
    sha256_ctx c; sha256_init(&c);
    static char a[1000]; memset(a, 'a', sizeof a);
    for (size_t left = 1000000, step = 1; left; step = step % 997 + 1) {
        size_t n = step < left ? step : left;
        sha256_update(&c, a, n); left -= n;
    }
    sha256_final(&c, h);
    for (int k = 0; k < 32; k++) sprintf(hex + 2 * k, "%02x", h[k]);
    int ok = !strcmp(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    printf("%s sha256 1M x 'a' (uneven updates)\n", ok ? "ok  " : "FAIL");
    fails += !ok;

    /* RSA: a 1024-bit key and PKCS#1 v1.5 SHA-256 signature of "capk", both made with
       `openssl genrsa 1024` / `openssl dgst -sha256 -sign` (e = 65537) */
    static const uint8_t kn[128] = {
        0xe9, 0x77, 0x08, 0x6b, 0xd4, 0x69, 0x5c, 0x5f, 0x43, 0xd5, 0x57, 0xd9, 0x92, 0x81, 0x84,
        0x0f, 0xef, 0x55, 0xcf, 0x94, 0xfa, 0xf4, 0x0c, 0xe0, 0xbb, 0x09, 0x59, 0xee, 0xc6, 0xf1,
        0x29, 0x3d, 0x17, 0x0a, 0xd9, 0xa4, 0x63, 0xc6, 0x15, 0xa1, 0x2e, 0xda, 0x1e, 0xdf, 0x5d,
        0x02, 0x04, 0xde, 0x49, 0x6b, 0xb4, 0xd7, 0x5f, 0xb7, 0x3a, 0x7b, 0x09, 0xd0, 0x1c, 0xcd,
        0x95, 0x57, 0x96, 0x7c, 0xc0, 0x11, 0x1f, 0xc1, 0x80, 0x63, 0x94, 0x8e, 0x4d, 0x69, 0x14,
        0xd0, 0x19, 0x2a, 0xb6, 0x62, 0xb9, 0x44, 0xeb, 0x30, 0x41, 0xf2, 0xd8, 0xfb, 0x42, 0xb3,
        0x15, 0x91, 0xe0, 0xdf, 0x32, 0x12, 0x3d, 0xa3, 0xf8, 0x32, 0xb4, 0x46, 0x19, 0xcc, 0xae,
        0x68, 0xca, 0xb9, 0x59, 0xa4, 0xbd, 0x5b, 0xf1, 0x3e, 0x5c, 0x9b, 0x81, 0xda, 0x14, 0xe7,
        0xa3, 0x4b, 0xf8, 0x4e, 0x63, 0x21, 0x5e, 0xb1};
    static const uint8_t ksig[128] = {
        0xcc, 0x12, 0xbd, 0x5c, 0xf1, 0x73, 0x03, 0xaa, 0x33, 0x55, 0x18, 0x89, 0x72, 0xc2, 0x32,
        0xf3, 0x3f, 0xa4, 0x09, 0x11, 0xe7, 0x25, 0xbc, 0x52, 0xed, 0xbc, 0x8d, 0x67, 0x07, 0x47,
        0xa2, 0xdf, 0x0b, 0xc6, 0xa6, 0x71, 0x07, 0x9b, 0x92, 0xcf, 0xfb, 0x49, 0xf8, 0x06, 0xc3,
        0xf4, 0x57, 0x82, 0x18, 0xfc, 0x77, 0x85, 0x68, 0x6b, 0xfa, 0x85, 0x14, 0xc3, 0xd6, 0x89,
        0xf5, 0xe9, 0x0b, 0xf0, 0xa5, 0xb0, 0x3d, 0x71, 0x9a, 0xf1, 0x69, 0xcd, 0xf1, 0x46, 0x5e,
        0x6a, 0xa2, 0x22, 0x09, 0x49, 0xf8, 0xf1, 0x52, 0x5b, 0xcf, 0xdc, 0x90, 0x7d, 0x20, 0x6d,
        0x56, 0xd7, 0x1f, 0x16, 0x1f, 0xc4, 0xfb, 0x66, 0x27, 0x17, 0xfd, 0x2c, 0x74, 0xb2, 0xfc,
        0x95, 0x60, 0x8c, 0x6e, 0xcf, 0x5c, 0x19, 0x19, 0x80, 0xb9, 0x0f, 0x15, 0xaa, 0x63, 0x89,
        0x8f, 0x50, 0x86, 0x75, 0xe3, 0x98, 0xb8, 0xef};
    rsa_key k;
    memset(&k, 0, sizeof k);
    memcpy(k.n, kn, k.nlen = sizeof kn);
    k.e[0] = 1; k.e[1] = 0; k.e[2] = 1; k.elen = 3;
    uint8_t bad[sizeof ksig];
    sha256("capk", 4, h);
    ok = !rsa_verify_sha256(&k, h, ksig);
    printf("%s rsa verify: openssl signature accepted\n", ok ? "ok  " : "FAIL");
    fails += !ok;
    memcpy(bad, ksig, sizeof bad); bad[77] ^= 0x10;
    ok = rsa_verify_sha256(&k, h, bad) != 0;
    printf("%s rsa verify: corrupted signature rejected\n", ok ? "ok  " : "FAIL");
    fails += !ok;
    sha256("capK", 4, h);
    ok = rsa_verify_sha256(&k, h, ksig) != 0;
    printf("%s rsa verify: other message rejected\n", ok ? "ok  " : "FAIL");
    fails += !ok;
    printf("%s\n", fails ? "known-answer tests FAILED" : "known-answer tests passed");
    return fails != 0;
}

/* -l: every symbol in a capk .syms list must be defined (exported) by a real library,
   e.g. one pulled from the phone. Reads .dynsym/.dynstr through the section headers. */
static int lib_has_syms(const char *libpath, const char *symspath)
{
    size_t n;
    uint8_t *so = readfile(libpath, &n);
    FILE *f = fopen(symspath, "r");
    if (!so || !f) { printf("FAIL cannot read %s or %s\n", libpath, symspath); return 1; }
    if (n < 64 || memcmp(so, "\x7f" "ELF\x02\x01", 6)) { printf("FAIL %s: not ELF64 LE\n", libpath); return 1; }
    uint64_t shoff = u64(so + 40);
    uint16_t shes = u16(so + 58), shn = u16(so + 60);
    P dynsym = NULL, dynstr = NULL; uint64_t nsym = 0, strsz = 0;
    for (int i = 0; i < shn && shoff + (uint64_t)(i + 1) * shes <= n; i++) {
        P sh = so + shoff + (size_t)i * shes;
        if (u32(sh + 4) != 11) continue;                      /* SHT_DYNSYM */
        uint64_t off = u64(sh + 24), size = u64(sh + 32), link = u32(sh + 40);
        if (off + size > n || link >= shn) break;
        P lsh = so + shoff + link * shes;
        if (u64(lsh + 24) + u64(lsh + 32) > n) break;
        dynsym = so + off; nsym = size / 24;
        dynstr = so + u64(lsh + 24); strsz = u64(lsh + 32);
    }
    if (!dynsym) { printf("FAIL %s: no .dynsym\n", libpath); return 1; }
    char line[512];
    int listed = 0, missing = 0;
    while (fgets(line, sizeof line, f)) {
        char name[256];
        if (line[0] == '#' || sscanf(line, "%255s", name) != 1) continue;
        listed++;
        int found = 0;
        for (uint64_t i = 1; i < nsym && !found; i++) {
            P sy = dynsym + 24 * i;
            uint32_t no = u32(sy);
            if (u16(sy + 6) == 0 || no >= strsz) continue;    /* undefined here */
            found = !strcmp((const char *)dynstr + no, name);
        }
        if (!found) { printf("  missing in %s: %s\n", libpath, name); missing++; }
    }
    fclose(f); free(so);
    printf("%s %s: %d listed symbols, %d missing\n", missing ? "FAIL" : "ok  ", symspath, listed, missing);
    return missing != 0;
}

int main(int argc, char **argv)
{
    int quiet = 0, i = 1;
    if (argc == 2 && !strcmp(argv[1], "-k")) return kat();
    if (argc == 4 && !strcmp(argv[1], "-l")) return lib_has_syms(argv[2], argv[3]);
    if (argc == 3 && !strcmp(argv[1], "-t")) return tamper(argv[2]);
    if (i < argc && !strcmp(argv[i], "-q")) { quiet = 1; i++; }
    if (i >= argc) {
        fprintf(stderr, "usage: checkapk [-q] app.apk ... | -t app.apk | -k | -l lib.so lib.syms\n");
        return 2;
    }
    int bad_files = 0;
    for (; i < argc; i++) {
        size_t len;
        uint8_t *d = readfile(argv[i], &len);
        if (!d) { printf("FAIL %s: cannot read\n", argv[i]); bad_files++; continue; }
        const char *bad;
        printf("checking %s\n", argv[i]);
        int r = check_buf(d, len, quiet, &bad);
        printf("%s %s\n", r ? "FAIL" : "PASS", argv[i]);
        bad_files += r != 0;
        free(d);
    }
    return bad_files != 0;
}
