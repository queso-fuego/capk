/* Tiny RSA (PKCS#1 v1.5, SHA-256) with Montgomery modexp. No dependencies. */
#include "rsa.h"
#include <string.h>

#define MAXL (RSA_MAX_BYTES / 4 + 2)
typedef uint32_t limb;

/* ---------- DER ---------- */
const uint8_t *der_read(const uint8_t *p, const uint8_t *end,
                        int *tag, const uint8_t **val, size_t *vlen)
{
    if (end - p < 2) return NULL;
    *tag = *p++;
    size_t len = *p++;
    if (len & 0x80) {
        int nb = len & 0x7f;
        if (nb < 1 || nb > 4 || end - p < nb) return NULL;
        len = 0;
        while (nb--) len = (len << 8) | *p++;
    }
    if ((size_t)(end - p) < len) return NULL;
    *val = p;
    *vlen = len;
    return p + len;
}

static int der_int(const uint8_t **pp, const uint8_t *end, uint8_t *out, size_t *outlen)
{
    int tag; const uint8_t *v; size_t vl;
    const uint8_t *q = der_read(*pp, end, &tag, &v, &vl);
    if (!q || tag != 0x02) return -1;
    while (vl > 1 && *v == 0) { v++; vl--; }
    if (out) {
        if (vl > RSA_MAX_BYTES) return -1;
        memcpy(out, v, vl);
        *outlen = vl;
    }
    *pp = q;
    return 0;
}

static int load_pkcs1(const uint8_t *p, const uint8_t *end, rsa_key *k)
{
    int tag; const uint8_t *v; size_t vl;
    if (!der_read(p, end, &tag, &v, &vl) || tag != 0x30) return -1;
    const uint8_t *q = v, *qe = v + vl;
    if (der_int(&q, qe, NULL, NULL)) return -1;               /* version */
    if (der_int(&q, qe, k->n, &k->nlen)) return -1;
    if (der_int(&q, qe, k->e, &k->elen)) return -1;
    if (der_int(&q, qe, k->d, &k->dlen)) return -1;
    return 0;
}

int rsa_load_private(const uint8_t *der, size_t len, rsa_key *k)
{
    int tag; const uint8_t *v; size_t vl;
    const uint8_t *end = der + len;
    memset(k, 0, sizeof *k);
    if (!der_read(der, end, &tag, &v, &vl) || tag != 0x30) return -1;
    /* PKCS#8: SEQ { INT 0, SEQ algId, OCTET STRING { RSAPrivateKey } } */
    const uint8_t *q = v, *qe = v + vl;
    if (der_int(&q, qe, NULL, NULL)) return -1;
    const uint8_t *r = der_read(q, qe, &tag, &v, &vl);
    if (!r) return -1;
    if (tag == 0x02) return load_pkcs1(der, end, k);           /* PKCS#1 */
    if (tag != 0x30) return -1;
    r = der_read(r, qe, &tag, &v, &vl);
    if (!r || tag != 0x04) return -1;
    return load_pkcs1(v, v + vl, k);
}

int rsa_load_public(const uint8_t *der, size_t len, rsa_key *k)
{
    /* SubjectPublicKeyInfo: SEQ { SEQ algId, BIT STRING { 0, RSAPublicKey SEQ { n, e } } } */
    int tag; const uint8_t *v, *p, *e; size_t vl;
    memset(k, 0, sizeof *k);
    if (!der_read(der, der + len, &tag, &v, &vl) || tag != 0x30) return -1;
    p = v; e = v + vl;
    if (!(p = der_read(p, e, &tag, &v, &vl)) || tag != 0x30) return -1;    /* algId */
    if (!der_read(p, e, &tag, &v, &vl) || tag != 0x03 || vl < 1) return -1; /* BIT STRING */
    if (!der_read(v + 1, v + vl, &tag, &v, &vl) || tag != 0x30) return -1;
    p = v; e = v + vl;
    if (der_int(&p, e, k->n, &k->nlen) || der_int(&p, e, k->e, &k->elen)) return -1;
    return 0;
}

/* ---------- bignum ---------- */
static void bn_from(limb *r, int L, const uint8_t *b, size_t blen)
{
    memset(r, 0, L * sizeof(limb));
    for (size_t i = 0; i < blen; i++) {
        size_t bit = (blen - 1 - i) * 8;
        r[bit / 32] |= (limb)b[i] << (bit % 32);
    }
}

static void bn_to(uint8_t *b, size_t blen, const limb *r)
{
    for (size_t i = 0; i < blen; i++) {
        size_t bit = (blen - 1 - i) * 8;
        b[i] = (uint8_t)(r[bit / 32] >> (bit % 32));
    }
}

static int bn_geq(const limb *a, const limb *b, int L)
{
    for (int i = L - 1; i >= 0; i--)
        if (a[i] != b[i]) return a[i] > b[i];
    return 1;
}

static void bn_sub(limb *a, const limb *b, int L)
{
    uint64_t br = 0;
    for (int i = 0; i < L; i++) {
        uint64_t t = (uint64_t)a[i] - b[i] - br;
        a[i] = (limb)t;
        br = (t >> 32) & 1;
    }
}

/* r = a*b*R^-1 mod n (CIOS). r may alias a or b. */
static void mont_mul(limb *r, const limb *a, const limb *b, const limb *n, limb n0, int L)
{
    limb t[MAXL + 2];
    memset(t, 0, (L + 2) * sizeof(limb));
    for (int i = 0; i < L; i++) {
        uint64_t c = 0;
        for (int j = 0; j < L; j++) {
            c += (uint64_t)t[j] + (uint64_t)a[j] * b[i];
            t[j] = (limb)c; c >>= 32;
        }
        c += t[L]; t[L] = (limb)c; t[L + 1] = (limb)(c >> 32);
        limb m = t[0] * n0;
        c = (uint64_t)t[0] + (uint64_t)m * n[0];
        c >>= 32;
        for (int j = 1; j < L; j++) {
            c += (uint64_t)t[j] + (uint64_t)m * n[j];
            t[j - 1] = (limb)c; c >>= 32;
        }
        c += t[L]; t[L - 1] = (limb)c; c >>= 32;
        t[L] = t[L + 1] + (limb)c;
    }
    if (t[L] || bn_geq(t, n, L)) bn_sub(t, n, L);
    memcpy(r, t, L * sizeof(limb));
}

/* out = base^exp mod n (n odd, base < n); big-endian byte strings, out has nlen bytes */
void rsa_modexp(uint8_t *out, const uint8_t *base, size_t blen,
                const uint8_t *exp, size_t elen, const uint8_t *nb, size_t nlen)
{
    int L = (int)((nlen + 3) / 4);
    limb n[MAXL], x[MAXL], acc[MAXL], r2[MAXL], one[MAXL];
    bn_from(n, L, nb, nlen);
    bn_from(x, L, base, blen);

    /* n0 = -n^-1 mod 2^32 (Newton iteration) */
    limb inv = 1;
    for (int i = 0; i < 5; i++) inv *= 2 - n[0] * inv;
    limb n0 = (limb)0 - inv;

    /* r2 = R^2 mod n, by doubling 1 (2*32*L) times */
    memset(r2, 0, sizeof r2);
    r2[0] = 1;
    for (int i = 0; i < 64 * L; i++) {
        limb carry = 0;
        for (int j = 0; j < L; j++) {
            limb nc = r2[j] >> 31;
            r2[j] = (r2[j] << 1) | carry;
            carry = nc;
        }
        if (carry || bn_geq(r2, n, L)) bn_sub(r2, n, L);
    }

    memset(one, 0, sizeof one);
    one[0] = 1;
    mont_mul(x, x, r2, n, n0, L);       /* x in Montgomery form */
    mont_mul(acc, one, r2, n, n0, L);   /* acc = R mod n (Montgomery 1) */
    for (size_t i = 0; i < elen; i++)
        for (int bit = 7; bit >= 0; bit--) {
            mont_mul(acc, acc, acc, n, n0, L);
            if ((exp[i] >> bit) & 1) mont_mul(acc, acc, x, n, n0, L);
        }
    mont_mul(acc, acc, one, n, n0, L);  /* leave Montgomery form */
    bn_to(out, nlen, acc);
}

/* EM = 00 01 FF.. 00 DigestInfo(SHA-256) H */
static void emsa_encode(uint8_t *em, size_t k, const uint8_t hash[32])
{
    static const uint8_t di[19] = {0x30,0x31,0x30,0x0d,0x06,0x09,0x60,0x86,0x48,0x01,
                                   0x65,0x03,0x04,0x02,0x01,0x05,0x00,0x04,0x20};
    size_t tlen = sizeof di + 32;
    em[0] = 0; em[1] = 1;
    memset(em + 2, 0xff, k - tlen - 3);
    em[k - tlen - 1] = 0;
    memcpy(em + k - tlen, di, sizeof di);
    memcpy(em + k - 32, hash, 32);
}

int rsa_sign_sha256(const rsa_key *k, const uint8_t hash[32], uint8_t *sig)
{
    uint8_t em[RSA_MAX_BYTES];
    if (k->nlen < 64 || !(k->n[k->nlen - 1] & 1)) return -1;
    emsa_encode(em, k->nlen, hash);
    rsa_modexp(sig, em, k->nlen, k->d, k->dlen, k->n, k->nlen);
    return 0;
}

int rsa_verify_sha256(const rsa_key *k, const uint8_t hash[32], const uint8_t *sig)
{
    uint8_t em[RSA_MAX_BYTES], got[RSA_MAX_BYTES];
    emsa_encode(em, k->nlen, hash);
    rsa_modexp(got, sig, k->nlen, k->e, k->elen, k->n, k->nlen);
    return memcmp(em, got, k->nlen) ? -1 : 0;
}
