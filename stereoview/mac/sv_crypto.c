// See sv_crypto.h. The X25519 code follows TweetNaCl (Bernstein, van Gastel, Janssen, Lange, Schwabe, Smetsers;
// public domain): 16 limbs of 16 bits, constant time.
#include "sv_crypto.h"
#include <CommonCrypto/CommonCrypto.h>
#include <string.h>

typedef int64_t gf[16];

static void car(gf o)
{
    for (int i = 0; i < 16; ++i)
    {
        o[i] += (int64_t)1 << 16;
        const int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c * 65536;
    }
}
static void sel(gf p, gf q, int b)
{
    const int64_t c = ~(int64_t)(b - 1);
    for (int i = 0; i < 16; ++i)
    {
        const int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t, q[i] ^= t;
    }
}
static void pack(uint8_t *o, const gf n)
{
    gf m, t;
    memcpy(t, n, sizeof t);
    car(t), car(t), car(t);
    for (int j = 0; j < 2; ++j)
    {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; ++i)
        {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        const int b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        sel(t, m, 1 - b);
    }
    for (int i = 0; i < 16; ++i)
        o[2 * i] = (uint8_t)(t[i] & 0xff), o[2 * i + 1] = (uint8_t)(t[i] >> 8);
}
static void unpack(gf o, const uint8_t *n)
{
    for (int i = 0; i < 16; ++i)
        o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}
static void fadd(gf o, const gf a, const gf b)
{
    for (int i = 0; i < 16; ++i)
        o[i] = a[i] + b[i];
}
static void fsub(gf o, const gf a, const gf b)
{
    for (int i = 0; i < 16; ++i)
        o[i] = a[i] - b[i];
}
static void fmul(gf o, const gf a, const gf b)
{
    int64_t t[31] = {0};
    for (int i = 0; i < 16; ++i)
        for (int j = 0; j < 16; ++j)
            t[i + j] += a[i] * b[j];
    for (int i = 0; i < 15; ++i)
        t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; ++i)
        o[i] = t[i];
    car(o), car(o);
}
static void finv(gf o, const gf in)
{
    gf c;
    memcpy(c, in, sizeof c);
    for (int a = 253; a >= 0; --a)
    {
        fmul(c, c, c);
        if (a != 2 && a != 4)
            fmul(c, c, in);
    }
    memcpy(o, c, sizeof c);
}

void svc_x25519(uint8_t out[32], const uint8_t n[32], const uint8_t p[32])
{
    static const gf k121665 = {0xDB41, 1};
    uint8_t z[32];
    gf x, a, b, c, d, e, f;
    memcpy(z, n, 32);
    z[31] = (uint8_t)((n[31] & 127) | 64);
    z[0] &= 248;
    unpack(x, p);
    for (int i = 0; i < 16; ++i)
        b[i] = x[i], a[i] = c[i] = d[i] = 0;
    a[0] = d[0] = 1;
    for (int i = 254; i >= 0; --i)
    {
        const int r = (z[i >> 3] >> (i & 7)) & 1;
        sel(a, b, r), sel(c, d, r);
        fadd(e, a, c), fsub(a, a, c), fadd(c, b, d), fsub(b, b, d);
        fmul(d, e, e), fmul(f, a, a), fmul(a, c, a), fmul(c, b, e);
        fadd(e, a, c), fsub(a, a, c), fmul(b, a, a), fsub(c, d, f);
        fmul(a, c, k121665), fadd(a, a, d), fmul(c, c, a), fmul(a, d, f);
        fmul(d, b, x), fmul(b, e, e);
        sel(a, b, r), sel(c, d, r);
    }
    finv(c, c);
    fmul(a, a, c);
    pack(out, a);
}

void svc_x25519_base(uint8_t pub[32], const uint8_t priv[32])
{
    static const uint8_t nine[32] = {9};
    svc_x25519(pub, priv, nine);
}

void svc_sha256(const void *p, size_t n, uint8_t out[32]) { CC_SHA256(p, (CC_LONG)n, out); }

void svc_hmac(const void *key, size_t kn, const void *p, size_t n, uint8_t out[32]) { CCHmac(kCCHmacAlgSHA256, key, kn, p, n, out); }

void svc_hkdf(const void *salt, size_t sn, const void *ikm, size_t in, const char *info, uint8_t *out, size_t outn)
{
    uint8_t prk[32], t[32];
    svc_hmac(salt, sn, ikm, in, prk);
    const size_t il = strlen(info);
    size_t done = 0, tl = 0;
    for (uint8_t i = 1; done < outn; ++i)
    {
        CCHmacContext h;
        CCHmacInit(&h, kCCHmacAlgSHA256, prk, sizeof prk);
        CCHmacUpdate(&h, t, tl);
        CCHmacUpdate(&h, info, il);
        CCHmacUpdate(&h, &i, 1);
        CCHmacFinal(&h, t);
        tl = 32;
        const size_t k = outn - done < 32 ? outn - done : 32;
        memcpy(out + done, t, k);
        done += k;
    }
}

static void ctr(const uint8_t key[16], uint64_t n, const uint8_t *in, uint8_t *out, size_t len)
{
    uint8_t iv[16] = {0};
    for (int i = 0; i < 8; ++i)
        iv[i] = (uint8_t)(n >> (8 * i));
    CCCryptorRef c = NULL;
    if (CCCryptorCreateWithMode(kCCEncrypt, kCCModeCTR, kCCAlgorithmAES, ccNoPadding, iv, key, 16, NULL, 0, 0, kCCModeOptionCTR_BE, &c) != kCCSuccess)
    {
        memset(out, 0, len); // (cannot happen with valid parameters; never send plaintext)
        return;
    }
    size_t moved = 0;
    CCCryptorUpdate(c, in, len, out, len, &moved);
    CCCryptorRelease(c);
}

static void tag(const svc_dir *d, const uint8_t *ct, size_t n, uint8_t out[32])
{
    uint8_t nb[8];
    for (int i = 0; i < 8; ++i)
        nb[i] = (uint8_t)(d->n >> (8 * i));
    CCHmacContext h;
    CCHmacInit(&h, kCCHmacAlgSHA256, d->mac, sizeof d->mac);
    CCHmacUpdate(&h, nb, 8);
    CCHmacUpdate(&h, ct, n);
    CCHmacFinal(&h, out);
}

void svc_seal(svc_dir *d, const void *in, size_t n, uint8_t *out)
{
    uint8_t t[32];
    ctr(d->enc, d->n, in, out, n);
    tag(d, out, n, t);
    memcpy(out + n, t, SVC_TAG);
    d->n++;
}

long svc_open(svc_dir *d, uint8_t *buf, size_t n)
{
    if (n < SVC_TAG)
        return -1;
    n -= SVC_TAG;
    uint8_t t[32];
    tag(d, buf, n, t);
    if (timingsafe_bcmp(t, buf + n, SVC_TAG) != 0)
        return -1;
    ctr(d->enc, d->n, buf, buf, n);
    d->n++;
    return (long)n;
}
