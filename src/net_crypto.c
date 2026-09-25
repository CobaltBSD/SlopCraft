/* net_crypto.c - the cryptography the 1.12.2 login needs (CryptManager / NettyEncryptingEncoder / Decoder).
 *
 * Written here: SHA-1 (FIPS 180-4), AES-128 block encryption (FIPS 197) in CFB8 mode (SP 800-38A) and Minecraft's
 * signed hex digest (new BigInteger(sha1).toString(16)). Taken from OpenSSL or LibreSSL, which is required: the
 * RSA public key half - modular exponentiation, PKCS#1 v1.5 type-2 padding and the X.509 SubjectPublicKeyInfo
 * parse, i.e. everything that runs on bytes the server chose. See the block at "RSA through OpenSSL / LibreSSL"
 * below for why that half and not the other. */
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif
#include "net.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

/* ================================================================== SHA-1 */
static uint32_t rol(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

static void sha1_block(Sha1 *s, const uint8_t *p) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol(b, 30); b = a; a = t;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}

void sha1_init(Sha1 *s) {
    s->h[0] = 0x67452301; s->h[1] = 0xEFCDAB89; s->h[2] = 0x98BADCFE; s->h[3] = 0x10325476; s->h[4] = 0xC3D2E1F0;
    s->total = 0;
    s->n = 0;
}

void sha1_update(Sha1 *s, const uint8_t *p, size_t n) {
    s->total += n;
    while (n > 0) {
        if (s->n == 0 && n >= 64) { sha1_block(s, p); p += 64; n -= 64; continue; }
        size_t k = 64 - s->n < n ? 64 - s->n : n;
        memcpy(s->buf + s->n, p, k);
        s->n += k; p += k; n -= k;
        if (s->n == 64) { sha1_block(s, s->buf); s->n = 0; }
    }
}

void sha1_final(Sha1 *s, uint8_t out[20]) {
    uint64_t bits = s->total * 8;
    uint8_t pad = 0x80, zero = 0, len[8];
    uint64_t saved = s->total;
    sha1_update(s, &pad, 1);
    while (s->n != 56) sha1_update(s, &zero, 1);
    for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha1_update(s, len, 8);
    s->total = saved;
    for (int i = 0; i < 20; i++) out[i] = (uint8_t)(s->h[i / 4] >> (24 - 8 * (i % 4)));
}

void sha1(const uint8_t *p, size_t n, uint8_t out[20]) {
    Sha1 s;
    sha1_init(&s);
    sha1_update(&s, p, n);
    sha1_final(&s, out);
}

void mc_hex_digest(const uint8_t digest[20], char out[42]) {
    uint8_t v[20];
    memcpy(v, digest, 20);
    int neg = (v[0] & 0x80) != 0;
    if (neg) {  /* two's complement magnitude */
        int carry = 1;
        for (int i = 19; i >= 0; i--) {
            int x = (uint8_t)~v[i] + carry;
            v[i] = (uint8_t)x;
            carry = x >> 8;
        }
    }
    static const char HEX[] = "0123456789abcdef";
    char tmp[41];
    for (int i = 0; i < 20; i++) { tmp[i * 2] = HEX[v[i] >> 4]; tmp[i * 2 + 1] = HEX[v[i] & 15]; }
    tmp[40] = 0;
    const char *p = tmp;
    while (*p == '0' && p[1]) p++;
    snprintf(out, 42, "%s%s", neg ? "-" : "", p);
}

void mc_server_hash(const char *server_id, const uint8_t *secret, size_t secret_len, const uint8_t *pubkey, size_t pubkey_len, char out[42]) {
    Sha1 s;
    sha1_init(&s);
    /* String.getBytes("ISO_8859_1"): server ids are ASCII in practice; map UTF-8 sequences down to Latin-1 */
    for (const unsigned char *p = (const unsigned char *)server_id; *p; p++) {
        uint8_t c = *p;
        if ((c & 0xE0) == 0xC0 && p[1]) { uint32_t cp = ((uint32_t)(c & 0x1F) << 6) | (p[1] & 0x3F); c = cp < 256 ? (uint8_t)cp : '?'; p++; }
        else if (c >= 0x80) c = '?';
        sha1_update(&s, &c, 1);
    }
    sha1_update(&s, secret, secret_len);
    sha1_update(&s, pubkey, pubkey_len);
    uint8_t d[20];
    sha1_final(&s, d);
    mc_hex_digest(d, out);
}

/* ================================================================== AES-128 */
static uint8_t SBOX[256];
static int sbox_ready;

static uint8_t gmul(uint8_t a, uint8_t b) {
    uint8_t p = 0;
    while (b) {
        if (b & 1) p ^= a;
        a = (uint8_t)((a << 1) ^ ((a & 0x80) ? 0x1B : 0));
        b >>= 1;
    }
    return p;
}

static void build_sbox(void) {
    if (sbox_ready) return;
    /* multiplicative inverse in GF(2^8) followed by the affine transform */
    for (int i = 0; i < 256; i++) {
        uint8_t inv = 0;
        if (i) for (int j = 1; j < 256; j++) if (gmul((uint8_t)i, (uint8_t)j) == 1) { inv = (uint8_t)j; break; }
        uint8_t x = inv, r = inv;
        for (int k = 0; k < 4; k++) { x = (uint8_t)((x << 1) | (x >> 7)); r ^= x; }
        SBOX[i] = (uint8_t)(r ^ 0x63);
    }
    sbox_ready = 1;
}

void aes128_expand_key(const uint8_t key[16], uint8_t rk[176]) {
    build_sbox();
    memcpy(rk, key, 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4] = {rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1]};
        if (i % 16 == 0) {
            uint8_t u = t[0];
            t[0] = (uint8_t)(SBOX[t[1]] ^ rcon); t[1] = SBOX[t[2]]; t[2] = SBOX[t[3]]; t[3] = SBOX[u];
            rcon = gmul(rcon, 2);
        }
        for (int k = 0; k < 4; k++) rk[i + k] = rk[i - 16 + k] ^ t[k];
    }
}

void aes128_encrypt_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16];
    for (int i = 0; i < 16; i++) s[i] = in[i] ^ rk[i];
    for (int round = 1; round <= 10; round++) {
        uint8_t t[16];
        /* SubBytes + ShiftRows (state is column-major: s[col*4 + row]) */
        for (int c = 0; c < 4; c++)
            for (int r = 0; r < 4; r++) t[c * 4 + r] = SBOX[s[((c + r) % 4) * 4 + r]];
        if (round != 10) {
            for (int c = 0; c < 4; c++) {
                uint8_t *a = t + c * 4;
                uint8_t a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3];
                uint8_t x0 = (uint8_t)((a0 << 1) ^ ((a0 & 0x80) ? 0x1B : 0));
                uint8_t x1 = (uint8_t)((a1 << 1) ^ ((a1 & 0x80) ? 0x1B : 0));
                uint8_t x2 = (uint8_t)((a2 << 1) ^ ((a2 & 0x80) ? 0x1B : 0));
                uint8_t x3 = (uint8_t)((a3 << 1) ^ ((a3 & 0x80) ? 0x1B : 0));
                a[0] = x0 ^ x1 ^ a1 ^ a2 ^ a3;
                a[1] = a0 ^ x1 ^ x2 ^ a2 ^ a3;
                a[2] = a0 ^ a1 ^ x2 ^ x3 ^ a3;
                a[3] = x0 ^ a0 ^ a1 ^ a2 ^ x3;
            }
        }
        for (int i = 0; i < 16; i++) s[i] = t[i] ^ rk[round * 16 + i];
    }
    memcpy(out, s, 16);
}

void cfb8_init(Cfb8 *c, const uint8_t key[16], const uint8_t iv[16]) {
    aes128_expand_key(key, c->rk);
    memcpy(c->iv, iv, 16);
}

void cfb8_encrypt(Cfb8 *c, uint8_t *data, size_t n) {
    uint8_t ks[16];
    for (size_t i = 0; i < n; i++) {
        aes128_encrypt_block(c->rk, c->iv, ks);
        uint8_t ct = data[i] ^ ks[0];
        memmove(c->iv, c->iv + 1, 15);
        c->iv[15] = ct;
        data[i] = ct;
    }
}

void cfb8_decrypt(Cfb8 *c, uint8_t *data, size_t n) {
    uint8_t ks[16];
    for (size_t i = 0; i < n; i++) {
        aes128_encrypt_block(c->rk, c->iv, ks);
        uint8_t ct = data[i];
        memmove(c->iv, c->iv + 1, 15);
        c->iv[15] = ct;
        data[i] = ct ^ ks[0];
    }
}

/* ================================================================== RSA through OpenSSL / LibreSSL
 * Everything above this point is a straight-line transform over fixed-size buffers, with no parsing and no
 * attacker-controlled length: SHA-1 and AES are checked here against the FIPS 180-4 / FIPS 197 known answers in
 * tests/test_net.c, and a library cannot make them safer - which is why they are still written out above rather
 * than routed through EVP, whose heap-allocated contexts would put a lifetime and a free() into net.h's NetClient
 * for nothing. What follows is the opposite, and is where the library earns its place: what used to stand here was
 * a hand-written Montgomery ladder and a hand-written DER reader, both of which run on the bytes a server sends in
 * Encryption Request before the player has trusted anything. The library's BIGNUM, its ASN.1 decoder and its
 * PKCS#1 v1.5 padding replace them, so the padding is generated by code that is audited and constant-time. The
 * public API in net.h is unchanged, so no caller and no test knows the difference.
 *
 * Portability: the RSA_* and BN_* calls used here exist in OpenSSL 1.1.0 and later, in OpenSSL 3.x (where some are
 * deprecated but present - hence the suppression below, which is the documented way to keep using them) and in
 * LibreSSL 2.9 and later, which is what OpenBSD has in base. The 3.x-only OSSL_PARAM route would not build against
 * either of the other two. */
#define OPENSSL_API_COMPAT 0x10100000L
#define OPENSSL_SUPPRESS_DEPRECATED 1
#include <openssl/bn.h>
#include <openssl/err.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

/* RsaKey's n[] is just storage for the modulus as big-endian bytes: nothing outside this file ever reads it, and
 * BN_bin2bn wants bytes. */
static const uint8_t *key_mod(const RsaKey *k) { return (const uint8_t *)k->n; }

int rsa_key_set(RsaKey *k, const uint8_t *mod_be, size_t mod_len, const uint8_t *exp_be, size_t exp_len) {
    memset(k, 0, sizeof *k);
    while (mod_len > 0 && mod_be[0] == 0) { mod_be++; mod_len--; }
    while (exp_len > 0 && exp_be[0] == 0) { exp_be++; exp_len--; }
    if (mod_len == 0 || mod_len > (size_t)(RSA_MAX_LIMBS - 1) * 4 || exp_len == 0 || exp_len > sizeof k->e) return -1;
    if (!(mod_be[mod_len - 1] & 1)) return -1;   /* an even modulus is not an RSA modulus; rejected either way */
    k->n_bytes = mod_len;
    k->limbs = (int)((mod_len + 3) / 4);
    memcpy(k->n, mod_be, mod_len);
    memcpy(k->e, exp_be, exp_len);
    k->e_len = exp_len;
    return 0;
}

int rsa_modexp(const RsaKey *k, const uint8_t *base_be, size_t base_len, const uint8_t *exp_be, size_t exp_len, uint8_t *out) {
    if (k->limbs <= 0 || k->n_bytes == 0) return -1;
    while (base_len > 0 && base_be[0] == 0) { base_be++; base_len--; }
    if (base_len > k->n_bytes) return -1;
    BIGNUM *b = BN_bin2bn(base_be, (int)base_len, NULL);
    BIGNUM *e = BN_bin2bn(exp_be, (int)exp_len, NULL);
    BIGNUM *n = BN_bin2bn(key_mod(k), (int)k->n_bytes, NULL);
    BIGNUM *r = BN_new();
    BN_CTX *ctx = BN_CTX_new();
    int rc = -1;
    /* The caller's contract is "base must be < n", and this is where it is enforced. */
    if (b && e && n && r && ctx && BN_ucmp(b, n) < 0) {
        BN_set_flags(e, BN_FLG_CONSTTIME);       /* the test drives this with a private exponent */
        if (BN_mod_exp(r, b, e, n, ctx) == 1 && BN_bn2binpad(r, out, (int)k->n_bytes) == (int)k->n_bytes) rc = 0;
    }
    BN_CTX_free(ctx);
    BN_clear_free(r);
    BN_free(n);
    BN_clear_free(e);
    BN_free(b);
    if (rc) ERR_clear_error();
    return rc;
}

/* Builds the RSA object the two entry points below need from the stored modulus and exponent. */
static RSA *key_to_rsa(const RsaKey *k) {
    BIGNUM *n = BN_bin2bn(key_mod(k), (int)k->n_bytes, NULL);
    BIGNUM *e = BN_bin2bn(k->e, (int)k->e_len, NULL);
    RSA *rsa = RSA_new();
    if (!n || !e || !rsa || !RSA_set0_key(rsa, n, e, NULL)) {   /* RSA_set0_key takes ownership on success */
        BN_free(n);
        BN_free(e);
        RSA_free(rsa);
        return NULL;
    }
    return rsa;
}

int rsa_encrypt_pkcs1(const RsaKey *k, const uint8_t *msg, size_t len, uint8_t *out, size_t out_cap) {
    size_t n = k->n_bytes;
    if (n < 11 || len > n - 11 || out_cap < n) return -1;
    RSA *rsa = key_to_rsa(k);
    if (!rsa) { ERR_clear_error(); return -1; }
    int r = RSA_public_encrypt((int)len, msg, out, rsa, RSA_PKCS1_PADDING);
    RSA_free(rsa);
    if (r != (int)n) { ERR_clear_error(); return -1; }
    return r;
}

int rsa_key_from_der(RsaKey *k, const uint8_t *der, size_t len) {
    const uint8_t *p = der;
    RSA *rsa = d2i_RSA_PUBKEY(NULL, &p, (long)len);        /* X.509 SubjectPublicKeyInfo: what the server sends */
    if (!rsa) {
        ERR_clear_error();
        p = der;
        rsa = d2i_RSAPublicKey(NULL, &p, (long)len);       /* a bare PKCS#1 RSAPublicKey */
    }
    if (!rsa) { ERR_clear_error(); return -1; }
    const BIGNUM *n = NULL, *e = NULL;
    RSA_get0_key(rsa, &n, &e, NULL);
    int rc = -1;
    if (n && e && BN_num_bytes(n) > 0 && BN_num_bytes(e) > 0
        && (size_t)BN_num_bytes(n) <= (size_t)(RSA_MAX_LIMBS - 1) * 4 && (size_t)BN_num_bytes(e) <= sizeof k->e) {
        uint8_t nb[(RSA_MAX_LIMBS - 1) * 4], eb[RSA_MAX_LIMBS * 4];
        int nl = BN_bn2bin(n, nb), el = BN_bn2bin(e, eb);
        if (nl > 0 && el > 0) rc = rsa_key_set(k, nb, (size_t)nl, eb, (size_t)el);
    }
    RSA_free(rsa);
    if (rc) ERR_clear_error();
    return rc;
}

/* ================================================================== randomness */
#ifdef _WIN32
#include <ntsecapi.h>
#elif defined(__OpenBSD__) || defined(__FreeBSD__) || defined(__NetBSD__)
#include <stdlib.h>
#endif

int net_random_bytes(uint8_t *out, size_t n) {
#ifdef _WIN32
    while (n > 0) {
        ULONG chunk = n > 0x10000 ? 0x10000 : (ULONG)n;
        if (!RtlGenRandom(out, chunk)) return 0;
        out += chunk;
        n -= chunk;
    }
    return 1;
#elif defined(__OpenBSD__) || defined(__FreeBSD__) || defined(__NetBSD__)
    arc4random_buf(out, n);        /* always succeeds on the BSDs */
    return 1;
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) {
        size_t r = fread(out, 1, n, f);
        fclose(f);
        if (r == n) return 1;
    }
    static uint64_t state;
    if (!state) state = (uint64_t)time(NULL) ^ 0x9E3779B97F4A7C15ull;
    for (size_t i = 0; i < n; i++) {
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        out[i] = (uint8_t)(state >> 24);
    }
    return 1;
#endif
}
