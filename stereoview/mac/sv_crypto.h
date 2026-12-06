// StereoView crypto for network links (see the handshake in ../common/sv_protocol.h): X25519, SHA-256, HMAC, HKDF,
// AES-128-CTR + HMAC-SHA256 message sealing. Only libSystem (CommonCrypto), no frameworks.
#ifndef SV_CRYPTO_H
#define SV_CRYPTO_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

void svc_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
void svc_x25519_base(uint8_t pub[32], const uint8_t priv[32]);
void svc_sha256(const void *p, size_t n, uint8_t out[32]);
void svc_hmac(const void *key, size_t kn, const void *p, size_t n, uint8_t out[32]);
// HKDF-SHA256: extract (salt, ikm) then expand (info) to outn bytes (<= 255 * 32)
void svc_hkdf(const void *salt, size_t sn, const void *ikm, size_t in, const char *info, uint8_t *out, size_t outn);

typedef struct
{
    uint8_t enc[16], mac[32];
    uint64_t n; // message counter
} svc_dir;
#define SVC_TAG 16
// out = AES-CTR(in) || tag (n + SVC_TAG bytes); out may equal in
void svc_seal(svc_dir *d, const void *in, size_t n, uint8_t *out);
// buf = ciphertext || tag, decrypted in place; returns the plaintext length, or -1 for a bad tag
long svc_open(svc_dir *d, uint8_t *buf, size_t n);

#ifdef __cplusplus
}
#endif
#endif
