/*
 * apksign: APK Signature Scheme v2 signer in plain C.
 *
 *   apksign -k key.der -c cert.der -o out.apk in.apk
 *
 * key.der: PKCS#8 or PKCS#1 RSA private key (DER). cert.der: X.509 cert (DER).
 * Spec: https://source.android.com/docs/security/features/apksigning/v2
 * tests/checkapk verifies signed APKs, with its own parsing.
 */
#define TOOL "apksign"
#include "util.h"
#include "sha256.h"
#include "rsa.h"

#define V2_BLOCK_ID 0x7109871aU
#define ALG_RSA_PKCS1_SHA256 0x0103U
#define CHUNK (1024 * 1024)

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static void put_len(buf *b, const void *d, size_t n) { put32(b, (uint32_t)n); put(b, d, n); }

/* ---- zip layout ---- */
typedef struct {
    size_t eocd, cd_off, cd_size; /* offsets in file */
} zipinfo;

static void find_eocd(const uint8_t *f, size_t len, zipinfo *z)
{
    if (len < 22) die("not a zip", NULL);
    for (size_t i = len - 22;; i--) {
        if (rd32(f + i) == 0x06054b50 && i + 22 + (f[i + 20] | f[i + 21] << 8) == len) {
            z->eocd = i;
            z->cd_size = rd32(f + i + 12);
            z->cd_off = rd32(f + i + 16);
            if (z->cd_off + z->cd_size != i) die("central directory not adjacent to EOCD", NULL);
            return;
        }
        if (i == 0 || len - i > 22 + 65535) break;
    }
    die("EOCD not found", NULL);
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

static int cmd_sign(const char *keyp, const char *certp, const char *outp, const char *inp)
{
    size_t klen, clen, alen;
    uint8_t *kder = read_file(keyp, &klen), *cert = read_file(certp, &clen), *apk = read_file(inp, &alen);
    rsa_key key, pub;
    const uint8_t *spki; size_t spkilen;
    zipinfo z;

    if (rsa_load_private(kder, klen, &key)) die("cannot parse private key (need DER PKCS#8/PKCS#1 RSA)", NULL);
    if (cert_spki(cert, clen, &spki, &spkilen) || rsa_load_public(spki, spkilen, &pub)) die("cannot parse certificate", NULL);
    if (pub.nlen != key.nlen || memcmp(pub.n, key.n, key.nlen)) die("certificate does not match key", NULL);
    find_eocd(apk, alen, &z);
    if (z.cd_off >= 16 && !memcmp(apk + z.cd_off - 16, "APK Sig Block 42", 16)) die("input is already signed", NULL);

    uint8_t digest[32];
    apk_digest(apk, z.cd_off, apk + z.cd_off, z.cd_size, apk + z.eocd, alen - z.eocd, digest);

    /* signed data */
    buf dg = {0}, dgs = {0}, certs = {0}, sd = {0};
    put32(&dg, ALG_RSA_PKCS1_SHA256);
    put_len(&dg, digest, 32);
    put_len(&dgs, dg.p, dg.n);
    put_len(&certs, cert, clen);
    put_len(&sd, dgs.p, dgs.n);
    put_len(&sd, certs.p, certs.n);
    put32(&sd, 0);                        /* additional attributes: empty */

    uint8_t h[32], sig[RSA_MAX_BYTES];
    sha256(sd.p, sd.n, h);
    if (rsa_sign_sha256(&key, h, sig)) die("signing failed", NULL);
    if (rsa_verify_sha256(&pub, h, sig)) die("self-check of signature failed", NULL);

    buf s1 = {0}, sigs = {0}, signer = {0}, signers = {0}, value = {0}, block = {0};
    put32(&s1, ALG_RSA_PKCS1_SHA256);
    put_len(&s1, sig, key.nlen);
    put_len(&sigs, s1.p, s1.n);
    put_len(&signer, sd.p, sd.n);
    put_len(&signer, sigs.p, sigs.n);
    put_len(&signer, spki, spkilen);
    put_len(&signers, signer.p, signer.n);
    put_len(&value, signers.p, signers.n);

    /* APK Signing Block */
    uint64_t pairs = 8 + 4 + value.n;
    uint64_t bsize = pairs + 8 + 16;
    put64(&block, bsize);
    put64(&block, 4 + value.n);
    put32(&block, V2_BLOCK_ID);
    put(&block, value.p, value.n);
    put64(&block, bsize);
    put(&block, "APK Sig Block 42", 16);

    buf f = {0};
    put(&f, apk, z.cd_off);
    put(&f, block.p, block.n);
    put(&f, apk + z.cd_off, alen - z.cd_off);          /* the central directory, and its end: */
    set32(&f, z.eocd + block.n + 16, (uint32_t)(z.cd_off + block.n));    /* where it is now */
    write_file(outp, f.p, f.n);
    printf("signed %s (v2, RSA-%zu, block %zu bytes)\n", outp, key.nlen * 8, block.n);
    return 0;
}

int main(int argc, char **argv)
{
    const char *key = NULL, *cert = NULL, *out = NULL;
    int i;
    for (i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "-k")) key = argv[i + 1];
        else if (!strcmp(argv[i], "-c")) cert = argv[i + 1];
        else if (!strcmp(argv[i], "-o")) out = argv[i + 1];
        else break;
    }
    if (!key || !cert || !out || i != argc - 1) {
        fprintf(stderr, "usage: apksign -k key.der -c cert.der -o out.apk in.apk\n");
        return 2;
    }
    return cmd_sign(key, cert, out, argv[i]);
}
