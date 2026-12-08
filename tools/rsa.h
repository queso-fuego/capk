#ifndef CAPK_RSA_H
#define CAPK_RSA_H
#include <stddef.h>
#include <stdint.h>

#define RSA_MAX_BYTES 512 /* up to 4096-bit keys */

typedef struct {
    uint8_t n[RSA_MAX_BYTES]; size_t nlen;  /* big-endian, no leading zeros */
    uint8_t e[RSA_MAX_BYTES]; size_t elen;
    uint8_t d[RSA_MAX_BYTES]; size_t dlen;
} rsa_key;

/* Minimal DER reader. Returns pointer past the element, or NULL on error. */
const uint8_t *der_read(const uint8_t *p, const uint8_t *end,
                        int *tag, const uint8_t **val, size_t *vlen);

/* Accepts PKCS#8 PrivateKeyInfo or PKCS#1 RSAPrivateKey DER. 0 on success. */
int rsa_load_private(const uint8_t *der, size_t len, rsa_key *k);
/* Accepts an RSA SubjectPublicKeyInfo (as in an X.509 certificate); sets n and e. 0 on success. */
int rsa_load_public(const uint8_t *der, size_t len, rsa_key *k);

/* RSASSA-PKCS1-v1_5 with SHA-256. sig buffer must hold nlen bytes. */
int rsa_sign_sha256(const rsa_key *k, const uint8_t hash[32], uint8_t *sig);
int rsa_verify_sha256(const rsa_key *k, const uint8_t hash[32], const uint8_t *sig);

/* out = base^exp mod n for odd n and base < n (Montgomery); big-endian, out holds nlen bytes */
void rsa_modexp(uint8_t *out, const uint8_t *base, size_t blen,
                const uint8_t *exp, size_t elen, const uint8_t *n, size_t nlen);

#endif
