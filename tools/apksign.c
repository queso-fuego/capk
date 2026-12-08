/*
 * apksign: APK Signature Scheme v2 signer/verifier in plain C.
 *
 *   apksign -k key.der -c cert.der -o out.apk in.apk   sign
 *   apksign -v app.apk                                 verify v2 block
 *   apksign -t key.der msg sig                         raw RSA-SHA256 test signature
 *
 * key.der: PKCS#8 or PKCS#1 RSA private key (DER). cert.der: X.509 cert (DER).
 * Spec: https://source.android.com/docs/security/features/apksigning/v2
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sha256.h"
#include "rsa.h"

#define V2_BLOCK_ID 0x7109871aU
#define ALG_RSA_PKCS1_SHA256 0x0103U
#define CHUNK (1024 * 1024)

static void die(const char *m) { fprintf(stderr, "apksign: %s\n", m); exit(1); }

static uint8_t *readfile(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(n ? n : 1);
    if (!b || fread(b, 1, n, f) != (size_t)n) die("read failed");
    fclose(f);
    *len = n;
    return b;
}

static void writefile(const char *path, const void *a, size_t alen,
                      const void *b, size_t blen, const void *c, size_t clen,
                      const void *d, size_t dlen)
{
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    if (fwrite(a, 1, alen, f) != alen || fwrite(b, 1, blen, f) != blen ||
        fwrite(c, 1, clen, f) != clen || fwrite(d, 1, dlen, f) != dlen) die("write failed");
    fclose(f);
}

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void wr64(uint8_t *p, uint64_t v) { wr32(p, (uint32_t)v); wr32(p + 4, (uint32_t)(v >> 32)); }

/* ---- growable byte buffer ---- */
typedef struct { uint8_t *p; size_t n, cap; } buf;
static void bput(buf *b, const void *d, size_t n)
{
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2 + 64;
        b->p = realloc(b->p, b->cap);
        if (!b->p) die("oom");
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void bput32(buf *b, uint32_t v) { uint8_t t[4]; wr32(t, v); bput(b, t, 4); }
static void bput64(buf *b, uint64_t v) { uint8_t t[8]; wr64(t, v); bput(b, t, 8); }
static void bputlp(buf *b, const void *d, size_t n) { bput32(b, (uint32_t)n); bput(b, d, n); }

/* ---- zip layout ---- */
typedef struct {
    size_t eocd, cd_off, cd_size; /* offsets in file */
} zipinfo;

static void find_eocd(const uint8_t *f, size_t len, zipinfo *z)
{
    if (len < 22) die("not a zip");
    for (size_t i = len - 22;; i--) {
        if (rd32(f + i) == 0x06054b50 && i + 22 + (f[i + 20] | f[i + 21] << 8) == len) {
            z->eocd = i;
            z->cd_size = rd32(f + i + 12);
            z->cd_off = rd32(f + i + 16);
            if (z->cd_off + z->cd_size != i) die("central directory not adjacent to EOCD");
            return;
        }
        if (i == 0 || len - i > 22 + 65535) break;
    }
    die("EOCD not found");
}

/* v2 chunked digest over the three sections */
static void chunk_feed(sha256_ctx *top, uint32_t *count, const uint8_t *d, size_t n, int count_only)
{
    while (n) {
        size_t k = n > CHUNK ? CHUNK : n;
        if (!count_only) {
            uint8_t hdr[5] = {0xa5}, h[32];
            sha256_ctx c;
            wr32(hdr + 1, (uint32_t)k);
            sha256_init(&c);
            sha256_update(&c, hdr, 5);
            sha256_update(&c, d, k);
            sha256_final(&c, h);
            sha256_update(top, h, 32);
        }
        (*count)++;
        d += k; n -= k;
    }
}

static void apk_digest(const uint8_t *s1, size_t n1, const uint8_t *cd, size_t ncd,
                       const uint8_t *eocd, size_t neocd, uint8_t out[32])
{
    uint32_t count = 0;
    sha256_ctx top;
    chunk_feed(NULL, &count, s1, n1, 1);
    chunk_feed(NULL, &count, cd, ncd, 1);
    chunk_feed(NULL, &count, eocd, neocd, 1);
    uint8_t hdr[5] = {0x5a};
    wr32(hdr + 1, count);
    sha256_init(&top);
    sha256_update(&top, hdr, 5);
    count = 0;
    chunk_feed(&top, &count, s1, n1, 0);
    chunk_feed(&top, &count, cd, ncd, 0);
    chunk_feed(&top, &count, eocd, neocd, 0);
    sha256_final(&top, out);
}

/* Returns the full DER of SubjectPublicKeyInfo inside an X.509 certificate */
static int cert_spki(const uint8_t *c, size_t clen, const uint8_t **spki, size_t *slen)
{
    int tag; const uint8_t *v; size_t vl;
    if (!der_read(c, c + clen, &tag, &v, &vl) || tag != 0x30) return -1;
    if (!der_read(v, v + vl, &tag, &v, &vl) || tag != 0x30) return -1;   /* tbsCertificate */
    const uint8_t *p = v, *e = v + vl, *start;
    if (*p == 0xa0) { if (!(p = der_read(p, e, &tag, &v, &vl))) return -1; } /* version */
    for (int i = 0; i < 5; i++)  /* serial, sigAlg, issuer, validity, subject */
        if (!(p = der_read(p, e, &tag, &v, &vl))) return -1;
    start = p;
    if (!(p = der_read(p, e, &tag, &v, &vl)) || tag != 0x30) return -1;
    *spki = start;
    *slen = p - start;
    return 0;
}

/* Parse n,e out of an RSA SubjectPublicKeyInfo */
static int spki_rsa(const uint8_t *s, size_t slen, rsa_key *k)
{
    int tag; const uint8_t *v, *p, *e; size_t vl;
    memset(k, 0, sizeof *k);
    if (!der_read(s, s + slen, &tag, &v, &vl) || tag != 0x30) return -1;
    p = v; e = v + vl;
    if (!(p = der_read(p, e, &tag, &v, &vl)) || tag != 0x30) return -1;   /* algId */
    if (!der_read(p, e, &tag, &v, &vl) || tag != 0x03 || vl < 1) return -1; /* BIT STRING */
    p = v + 1; e = v + vl;
    if (!der_read(p, e, &tag, &v, &vl) || tag != 0x30) return -1;
    p = v; e = v + vl;
    for (int i = 0; i < 2; i++) {
        p = der_read(p, e, &tag, &v, &vl);
        if (!p || tag != 0x02) return -1;
        while (vl > 1 && *v == 0) { v++; vl--; }
        if (vl > RSA_MAX_BYTES) return -1;
        memcpy(i ? k->e : k->n, v, vl);
        *(i ? &k->elen : &k->nlen) = vl;
    }
    return 0;
}

static int cmd_sign(const char *keyp, const char *certp, const char *outp, const char *inp)
{
    size_t klen, clen, alen;
    uint8_t *kder = readfile(keyp, &klen), *cert = readfile(certp, &clen), *apk = readfile(inp, &alen);
    rsa_key key, pub;
    const uint8_t *spki; size_t spkilen;
    zipinfo z;

    if (rsa_load_private(kder, klen, &key)) die("cannot parse private key (need DER PKCS#8/PKCS#1 RSA)");
    if (cert_spki(cert, clen, &spki, &spkilen) || spki_rsa(spki, spkilen, &pub)) die("cannot parse certificate");
    if (pub.nlen != key.nlen || memcmp(pub.n, key.n, key.nlen)) die("certificate does not match key");
    find_eocd(apk, alen, &z);
    if (z.cd_off >= 16 && !memcmp(apk + z.cd_off - 16, "APK Sig Block 42", 16)) die("input is already signed");

    uint8_t digest[32];
    apk_digest(apk, z.cd_off, apk + z.cd_off, z.cd_size, apk + z.eocd, alen - z.eocd, digest);

    /* signed data */
    buf dg = {0}, dgs = {0}, certs = {0}, sd = {0};
    bput32(&dg, ALG_RSA_PKCS1_SHA256);
    bputlp(&dg, digest, 32);
    bputlp(&dgs, dg.p, dg.n);
    bputlp(&certs, cert, clen);
    bputlp(&sd, dgs.p, dgs.n);
    bputlp(&sd, certs.p, certs.n);
    bput32(&sd, 0);                        /* additional attributes: empty */

    uint8_t h[32], sig[RSA_MAX_BYTES];
    sha256(sd.p, sd.n, h);
    if (rsa_sign_sha256(&key, h, sig)) die("signing failed");
    if (rsa_verify_sha256(&pub, h, sig)) die("self-check of signature failed");

    buf s1 = {0}, sigs = {0}, signer = {0}, signers = {0}, value = {0}, block = {0};
    bput32(&s1, ALG_RSA_PKCS1_SHA256);
    bputlp(&s1, sig, key.nlen);
    bputlp(&sigs, s1.p, s1.n);
    bputlp(&signer, sd.p, sd.n);
    bputlp(&signer, sigs.p, sigs.n);
    bputlp(&signer, spki, spkilen);
    bputlp(&signers, signer.p, signer.n);
    bputlp(&value, signers.p, signers.n);

    /* APK Signing Block */
    uint64_t pairs = 8 + 4 + value.n;
    uint64_t bsize = pairs + 8 + 16;
    bput64(&block, bsize);
    bput64(&block, 4 + value.n);
    bput32(&block, V2_BLOCK_ID);
    bput(&block, value.p, value.n);
    bput64(&block, bsize);
    bput(&block, "APK Sig Block 42", 16);

    uint8_t *eocd = malloc(alen - z.eocd);
    memcpy(eocd, apk + z.eocd, alen - z.eocd);
    wr32(eocd + 16, (uint32_t)(z.cd_off + block.n));
    writefile(outp, apk, z.cd_off, block.p, block.n, apk + z.cd_off, z.cd_size, eocd, alen - z.eocd);
    printf("signed %s (v2, RSA-%zu, block %zu bytes)\n", outp, key.nlen * 8, block.n);
    return 0;
}

/* length-prefixed reader */
static const uint8_t *lp(const uint8_t *p, const uint8_t *end, const uint8_t **v, uint32_t *n)
{
    if (end - p < 4) return NULL;
    *n = rd32(p);
    if ((size_t)(end - p - 4) < *n) return NULL;
    *v = p + 4;
    return p + 4 + *n;
}

static int cmd_verify(const char *path)
{
    size_t alen;
    uint8_t *apk = readfile(path, &alen);
    zipinfo z;
    find_eocd(apk, alen, &z);
    if (z.cd_off < 32 || memcmp(apk + z.cd_off - 16, "APK Sig Block 42", 16)) die("no APK Signing Block");
    uint64_t bsize = rd64(apk + z.cd_off - 24);
    if (bsize + 8 > z.cd_off) die("bad signing block size");
    size_t bstart = z.cd_off - bsize - 8;
    if (rd64(apk + bstart) != bsize) die("signing block sizes disagree");

    const uint8_t *p = apk + bstart + 8, *end = apk + z.cd_off - 24, *v2 = NULL;
    uint32_t v2len = 0;
    while (p < end) {
        uint64_t l = rd64(p);
        if (l < 4 || l > (uint64_t)(end - p - 8)) die("bad pair");
        uint32_t id = rd32(p + 8);
        printf("  block pair id 0x%08x, %llu bytes\n", id, (unsigned long long)l - 4);
        if (id == V2_BLOCK_ID) { v2 = p + 12; v2len = (uint32_t)(l - 4); }
        p += 8 + l;
    }
    if (!v2) die("no v2 signature");

    const uint8_t *signers, *signer, *sd, *sigs, *pk, *q;
    uint32_t nsigners, nsigner, nsd, nsigs, npk;
    if (!lp(v2, v2 + v2len, &signers, &nsigners)) die("bad signers");
    if (!lp(signers, signers + nsigners, &signer, &nsigner)) die("bad signer");
    q = signer;
    if (!(q = lp(q, signer + nsigner, &sd, &nsd))) die("bad signed data");
    if (!(q = lp(q, signer + nsigner, &sigs, &nsigs))) die("bad signatures");
    if (!(q = lp(q, signer + nsigner, &pk, &npk))) die("bad public key");

    rsa_key pub;
    if (spki_rsa(pk, npk, &pub)) die("public key is not RSA");

    /* signature */
    const uint8_t *s1, *sig; uint32_t ns1, nsig;
    if (!lp(sigs, sigs + nsigs, &s1, &ns1) || ns1 < 8) die("bad signature entry");
    if (rd32(s1) != ALG_RSA_PKCS1_SHA256) die("unsupported signature algorithm");
    if (!lp(s1 + 4, s1 + ns1, &sig, &nsig) || nsig != pub.nlen) die("bad signature length");
    uint8_t h[32];
    sha256(sd, nsd, h);
    if (rsa_verify_sha256(&pub, h, sig)) die("SIGNATURE INVALID");
    printf("  signature over signed-data: OK (RSA-%zu)\n", pub.nlen * 8);

    /* digest */
    const uint8_t *dgs, *dg = NULL, *d; uint32_t ndgs, ndg = 0, nd;
    if (!lp(sd, sd + nsd, &dgs, &ndgs) || !lp(dgs, dgs + ndgs, &dg, &ndg) || ndg < 8) die("bad digests");
    if (!lp(dg + 4, dg + ndg, &d, &nd) || nd != 32) die("bad digest");
    uint8_t *eocd = malloc(alen - z.eocd), mine[32];
    memcpy(eocd, apk + z.eocd, alen - z.eocd);
    wr32(eocd + 16, (uint32_t)bstart);
    apk_digest(apk, bstart, apk + z.cd_off, z.cd_size, eocd, alen - z.eocd, mine);
    if (memcmp(mine, d, 32)) die("CONTENT DIGEST MISMATCH");
    printf("  content digest: OK\nverified %s\n", path);
    return 0;
}

static int cmd_test(const char *keyp, const char *msgp, const char *sigp)
{
    size_t klen, mlen;
    uint8_t *kder = readfile(keyp, &klen), *msg = readfile(msgp, &mlen), h[32], sig[RSA_MAX_BYTES];
    rsa_key key;
    if (rsa_load_private(kder, klen, &key)) die("cannot parse key");
    sha256(msg, mlen, h);
    if (rsa_sign_sha256(&key, h, sig)) die("sign failed");
    writefile(sigp, sig, key.nlen, "", 0, "", 0, "", 0);
    return 0;
}

int main(int argc, char **argv)
{
    const char *key = NULL, *cert = NULL, *out = NULL;
    if (argc == 3 && !strcmp(argv[1], "-v")) return cmd_verify(argv[2]);
    if (argc == 5 && !strcmp(argv[1], "-t")) return cmd_test(argv[2], argv[3], argv[4]);
    int i;
    for (i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "-k")) key = argv[i + 1];
        else if (!strcmp(argv[i], "-c")) cert = argv[i + 1];
        else if (!strcmp(argv[i], "-o")) out = argv[i + 1];
        else break;
    }
    if (!key || !cert || !out || i != argc - 1) {
        fprintf(stderr, "usage: apksign -k key.der -c cert.der -o out.apk in.apk\n"
                        "       apksign -v app.apk\n"
                        "       apksign -t key.der msg sigout\n");
        return 2;
    }
    return cmd_sign(key, cert, out, argv[i]);
}
