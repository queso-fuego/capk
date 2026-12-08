/*
 * mkkey: create an RSA-2048 signing key and a self-signed X.509 certificate (DER).
 *
 *   mkkey DIR          -> DIR/debug.key (PKCS#8, mode 0600) and DIR/debug.crt
 *
 * Replaces `openssl genpkey` + `openssl req -x509`. Never overwrites existing files.
 * Primes: random 1024-bit odd numbers from /dev/urandom with the top two bits set, sieved by
 * small primes, then 16 Miller-Rabin rounds. e = 65537. Private exponents use the
 * small-e identity d = (1 + k*m) / e, where k = -m^-1 mod e, so no big-number division
 * is needed; modular exponentiation is tools/rsa.c's Montgomery code.
 */
#define _POSIX_C_SOURCE 200809L   /* POSIX.1-2008 on top of C99: fdopen, gmtime_r */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "rsa.h"
#include "sha256.h"

#define PB 128                 /* prime size in bytes (1024 bits) */
#define NB (2 * PB)            /* modulus size in bytes */
#define E 65537u

static void die(const char *m, const char *a) { fprintf(stderr, "mkkey: %s%s\n", m, a ? a : ""); exit(1); }

static FILE *urandom;
static void rnd(uint8_t *p, size_t n)
{
    if (fread(p, 1, n, urandom) != n) die("cannot read /dev/urandom", NULL);
}

/* ---------- big-endian unsigned byte-string arithmetic (fixed length) ---------- */

static uint32_t mod_small(const uint8_t *a, size_t n, uint32_t m)
{
    uint64_t r = 0;
    for (size_t i = 0; i < n; i++) r = (r << 8 | a[i]) % m;
    return (uint32_t)r;
}

static void sub_small(uint8_t *a, size_t n, uint32_t s)   /* a -= s, a >= s */
{
    uint64_t br = s;
    for (size_t i = n; i-- && br;) {
        uint64_t v = a[i];
        a[i] = (uint8_t)(v - (br & 0xff));
        br = (br >> 8) + (v < (br & 0xff));
    }
}

static int cmp(const uint8_t *a, const uint8_t *b, size_t n) { return memcmp(a, b, n); }

static int is_small(const uint8_t *a, size_t n, uint8_t v)  /* a == v */
{
    for (size_t i = 0; i + 1 < n; i++) if (a[i]) return 0;
    return a[n - 1] == v;
}

static void shr1(uint8_t *a, size_t n)
{
    for (size_t i = n; i--;) a[i] = (uint8_t)(a[i] >> 1 | (i ? a[i - 1] << 7 : 0));
}

/* r (an+bn bytes) = a * b */
static void mul(uint8_t *r, const uint8_t *a, size_t an, const uint8_t *b, size_t bn)
{
    uint32_t acc[NB + 8] = {0};                       /* little-endian bytes as words */
    for (size_t i = 0; i < an; i++)
        for (size_t j = 0; j < bn; j++)
            acc[(an - 1 - i) + (bn - 1 - j)] += (uint32_t)a[i] * b[j];
    uint64_t c = 0;
    for (size_t k = 0; k < an + bn; k++) {
        c += acc[k];
        r[an + bn - 1 - k] = (uint8_t)c;
        c >>= 8;
    }
}

/* x^y mod m for small numbers */
static uint32_t powmod32(uint32_t x, uint32_t y, uint32_t m)
{
    uint64_t r = 1, b = x % m;
    for (; y; y >>= 1, b = b * b % m) if (y & 1) r = r * b % m;
    return (uint32_t)r;
}

/* out (n bytes) = e^-1 mod m, for m (n bytes) with gcd(m, e) = 1; e prime */
static void inv_e(uint8_t *out, const uint8_t *m, size_t n)
{
    uint32_t mm = mod_small(m, n, E);
    if (!mm) die("modulus divisible by e", NULL);
    uint32_t k = (E - powmod32(mm, E - 2, E)) % E;      /* k*m == -1 (mod e) */
    /* t = k*m + 1 (n+4 bytes), then out = t / e exactly */
    uint8_t t[NB + 4], kb[4] = {k >> 24, k >> 16, k >> 8, (uint8_t)k};
    mul(t, kb, 4, m, n);
    for (size_t i = n + 4; i--;) { if (++t[i]) break; }  /* +1 */
    uint64_t r = 0;
    uint8_t q[NB + 4];
    for (size_t i = 0; i < n + 4; i++) { r = r << 8 | t[i]; q[i] = (uint8_t)(r / E); r %= E; }
    if (r) die("internal error: inverse not exact", NULL);
    for (size_t i = 0; i < 4; i++) if (q[i]) die("internal error: inverse too large", NULL);
    memcpy(out, q + 4, n);
}

/* ---------- primes ---------- */

static uint16_t small_primes[600];
static int nsmall;

static void init_small_primes(void)
{
    for (uint32_t c = 3; nsmall < 600; c += 2) {
        int p = 1;
        for (int i = 0; i < nsmall && small_primes[i] * small_primes[i] <= c; i++)
            if (c % small_primes[i] == 0) { p = 0; break; }
        if (p) small_primes[nsmall++] = (uint16_t)c;
    }
}

static int miller_rabin(const uint8_t *m, int rounds)
{
    uint8_t m1[PB], r[PB], a[PB], x[PB];
    memcpy(m1, m, PB); sub_small(m1, PB, 1);
    memcpy(r, m1, PB);
    int s = 0;
    while (!(r[PB - 1] & 1)) { shr1(r, PB); s++; }
    static const uint8_t two = 2;
    for (int k = 0; k < rounds; k++) {
        rnd(a, PB);
        a[0] = 0;                                      /* a < m (m's top bits are set) */
        if (a[PB - 1] < 2 && is_small(a, PB, a[PB - 1])) a[PB - 1] = 2;
        rsa_modexp(x, a, PB, r, PB, m, PB);
        if (is_small(x, PB, 1) || !cmp(x, m1, PB)) continue;
        int witness = 1;
        for (int i = 1; i < s && witness; i++) {
            rsa_modexp(x, x, PB, &two, 1, m, PB);
            if (!cmp(x, m1, PB)) witness = 0;
            else if (is_small(x, PB, 1)) break;
        }
        if (witness) return 0;
    }
    return 1;
}

static void gen_prime(uint8_t *p)
{
    for (;;) {
        rnd(p, PB);
        p[0] |= 0xc0;                                  /* p*q keeps the full 2048 bits */
        p[PB - 1] |= 1;
        int ok = 1;
        for (int i = 0; i < nsmall && ok; i++) ok = mod_small(p, PB, small_primes[i]) != 0;
        uint8_t p1[PB];
        memcpy(p1, p, PB); sub_small(p1, PB, 1);
        if (ok && mod_small(p1, PB, E) && miller_rabin(p, 16)) return;
    }
}

/* ---------- DER writer ---------- */

typedef struct { uint8_t p[4096]; size_t n; } buf;

static void put(buf *b, const void *d, size_t n)
{
    if (b->n + n > sizeof b->p) die("internal error: DER buffer full", NULL);
    memcpy(b->p + b->n, d, n);
    b->n += n;
}

static void tlv(buf *b, uint8_t tag, const void *v, size_t n)
{
    uint8_t h[4] = {tag};
    size_t hn;
    if (n < 0x80) { h[1] = (uint8_t)n; hn = 2; }
    else if (n < 0x100) { h[1] = 0x81; h[2] = (uint8_t)n; hn = 3; }
    else { h[1] = 0x82; h[2] = (uint8_t)(n >> 8); h[3] = (uint8_t)n; hn = 4; }
    put(b, h, hn);
    put(b, v, n);
}
static void wrap(buf *b, uint8_t tag, const buf *in) { tlv(b, tag, in->p, in->n); }

static void der_uint(buf *b, const uint8_t *v, size_t n)   /* unsigned big-endian -> INTEGER */
{
    while (n > 1 && !*v) v++, n--;
    uint8_t t[NB + 1];
    size_t k = 0;
    if (*v & 0x80) t[k++] = 0;
    memcpy(t + k, v, n);
    tlv(b, 0x02, t, n + k);
}

static void der_oid(buf *b, const uint8_t *oid, size_t n) { tlv(b, 0x06, oid, n); }

static const uint8_t OID_RSA[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01};
static const uint8_t OID_SHA256_RSA[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0b};
static const uint8_t OID_CN[] = {0x55, 0x04, 0x03};

static void alg_id(buf *b, const uint8_t *oid, size_t n)    /* SEQ { OID, NULL } */
{
    buf t = {0};
    der_oid(&t, oid, n);
    tlv(&t, 0x05, NULL, 0);
    wrap(b, 0x30, &t);
}

static void name_cn(buf *b, const char *cn)                  /* Name with one CN */
{
    buf atv = {0}, set = {0}, seq = {0};
    der_oid(&atv, OID_CN, sizeof OID_CN);
    tlv(&atv, 0x0c, cn, strlen(cn));                         /* UTF8String */
    wrap(&set, 0x30, &atv);
    wrap(&seq, 0x31, &set);
    wrap(b, 0x30, &seq);
}

static void der_time(buf *b, time_t t)       /* RFC 5280: UTCTime through 2049, then Generalized */
{
    struct tm tm;
    char s[32];
    gmtime_r(&t, &tm);
    if (tm.tm_year + 1900 < 2050) {
        strftime(s, sizeof s, "%y%m%d%H%M%SZ", &tm);
        tlv(b, 0x17, s, strlen(s));
    } else {
        strftime(s, sizeof s, "%Y%m%d%H%M%SZ", &tm);
        tlv(b, 0x18, s, strlen(s));
    }
}

static void write_file(const char *path, const buf *b, int mode)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, mode);
    if (fd < 0) die("cannot create (exists?) ", path);
    FILE *f = fdopen(fd, "wb");
    if (!f || fwrite(b->p, 1, b->n, f) != b->n || fclose(f)) die("cannot write ", path);
}

int main(int argc, char **argv)
{
    if (argc != 2) die("usage: mkkey DIR   (writes DIR/debug.key and DIR/debug.crt)", NULL);
    char keypath[4096], crtpath[4096];
    snprintf(keypath, sizeof keypath, "%s/debug.key", argv[1]);
    snprintf(crtpath, sizeof crtpath, "%s/debug.crt", argv[1]);
    if (!access(keypath, F_OK) || !access(crtpath, F_OK)) die("refusing to overwrite keys in ", argv[1]);
    if (!(urandom = fopen("/dev/urandom", "rb"))) die("cannot open /dev/urandom", NULL);
    init_small_primes();

    /* key */
    uint8_t p[PB], q[PB], n[NB], p1[PB], q1[PB], phi[NB], d[NB], dp[PB], dq[PB], qinv[PB], p2[PB];
    static const uint8_t e[3] = {0x01, 0x00, 0x01};
    do { gen_prime(p); gen_prime(q); } while (!cmp(p, q, PB));
    if (cmp(p, q, PB) < 0) { uint8_t t[PB]; memcpy(t, p, PB); memcpy(p, q, PB); memcpy(q, t, PB); }
    mul(n, p, PB, q, PB);
    if (!(n[0] & 0x80)) die("internal error: modulus not 2048 bits", NULL);
    memcpy(p1, p, PB); sub_small(p1, PB, 1);
    memcpy(q1, q, PB); sub_small(q1, PB, 1);
    mul(phi, p1, PB, q1, PB);
    inv_e(d, phi, NB);
    inv_e(dp, p1, PB);
    inv_e(dq, q1, PB);
    memcpy(p2, p, PB); sub_small(p2, PB, 2);
    rsa_modexp(qinv, q, PB, p2, PB, p, PB);            /* q^(p-2) = q^-1 mod p (Fermat) */

    rsa_key k;
    memset(&k, 0, sizeof k);
    memcpy(k.n, n, k.nlen = NB);
    memcpy(k.e, e, k.elen = 3);
    memcpy(k.d, d, k.dlen = NB);

    /* self-check before writing anything: sign + verify a random hash */
    uint8_t h[32], sig[NB];
    rnd(h, 32);
    if (rsa_sign_sha256(&k, h, sig) || rsa_verify_sha256(&k, h, sig)) die("internal error: key self-check failed", NULL);

    /* PKCS#8 { 0, rsaEncryption, OCTET STRING { RSAPrivateKey } } */
    buf rk = {0}, rks = {0}, p8 = {0}, p8s = {0};
    static const uint8_t zero = 0;
    der_uint(&rk, &zero, 1); der_uint(&rk, n, NB); der_uint(&rk, e, 3); der_uint(&rk, d, NB);
    der_uint(&rk, p, PB); der_uint(&rk, q, PB); der_uint(&rk, dp, PB); der_uint(&rk, dq, PB);
    der_uint(&rk, qinv, PB);
    wrap(&rks, 0x30, &rk);
    der_uint(&p8, &zero, 1);
    alg_id(&p8, OID_RSA, sizeof OID_RSA);
    wrap(&p8, 0x04, &rks);
    wrap(&p8s, 0x30, &p8);

    /* certificate */
    buf rsapub = {0}, rsapubs = {0}, bits = {0}, spki = {0}, spkis = {0};
    der_uint(&rsapub, n, NB); der_uint(&rsapub, e, 3);
    wrap(&rsapubs, 0x30, &rsapub);
    put(&bits, &zero, 1); put(&bits, rsapubs.p, rsapubs.n);
    alg_id(&spki, OID_RSA, sizeof OID_RSA);
    wrap(&spki, 0x03, &bits);
    wrap(&spkis, 0x30, &spki);

    buf tbs = {0}, tbss = {0}, ver = {0}, val = {0}, vals = {0};
    static const uint8_t v3 = 2;
    der_uint(&ver, &v3, 1);
    wrap(&tbs, 0xa0, &ver);                              /* [0] version v3 */
    uint8_t serial[8];
    rnd(serial, 8);
    serial[0] = (serial[0] & 0x7f) | 0x01;               /* positive, nonzero, 8 bytes */
    der_uint(&tbs, serial, 8);
    alg_id(&tbs, OID_SHA256_RSA, sizeof OID_SHA256_RSA);
    name_cn(&tbs, "capk debug");                         /* issuer */
    time_t now = time(NULL);
    der_time(&val, now);
    der_time(&val, now + (time_t)10000 * 86400);         /* ~27 years */
    wrap(&vals, 0x30, &val);
    put(&tbs, vals.p, vals.n);
    name_cn(&tbs, "capk debug");                         /* subject */
    put(&tbs, spkis.p, spkis.n);
    wrap(&tbss, 0x30, &tbs);

    sha256(tbss.p, tbss.n, h);
    if (rsa_sign_sha256(&k, h, sig)) die("signing the certificate failed", NULL);
    buf cert = {0}, certs = {0}, sigbits = {0};
    put(&cert, tbss.p, tbss.n);
    alg_id(&cert, OID_SHA256_RSA, sizeof OID_SHA256_RSA);
    put(&sigbits, &zero, 1); put(&sigbits, sig, NB);
    wrap(&cert, 0x03, &sigbits);
    wrap(&certs, 0x30, &cert);

    write_file(keypath, &p8s, 0600);
    write_file(crtpath, &certs, 0644);
    fclose(urandom);
    printf("created %s and %s (RSA-2048, CN=capk debug)\n", keypath, crtpath);
    return 0;
}
