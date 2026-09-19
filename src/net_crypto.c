/* net_crypto.c - the cryptography the 1.12.2 login needs (CryptManager / NettyEncryptingEncoder / Decoder),
 * written from scratch: SHA-1 (FIPS 180-4), AES-128 block encryption (FIPS 197) in CFB8 mode (SP 800-38A),
 * RSA public key operations with PKCS#1 v1.5 type-2 padding (Montgomery modular exponentiation), DER parsing of
 * X.509 SubjectPublicKeyInfo, and Minecraft's signed hex digest (new BigInteger(sha1).toString(16)). */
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

/* ================================================================== bignum (little-endian 32-bit limbs) */
static void bn_from_be(uint32_t *out, int limbs, const uint8_t *p, size_t len) {
    memset(out, 0, sizeof(uint32_t) * (size_t)limbs);
    for (size_t i = 0; i < len; i++) {
        size_t bit = (len - 1 - i) * 8;
        if (bit / 32 < (size_t)limbs) out[bit / 32] |= (uint32_t)p[i] << (bit % 32);
    }
}

static void bn_to_be(const uint32_t *a, uint8_t *out, size_t len) {
    for (size_t i = 0; i < len; i++) {
        size_t bit = (len - 1 - i) * 8;
        out[i] = (uint8_t)(a[bit / 32] >> (bit % 32));
    }
}

static int bn_cmp(const uint32_t *a, const uint32_t *b, int n) {
    for (int i = n - 1; i >= 0; i--) if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

static uint32_t bn_sub(uint32_t *a, const uint32_t *b, int n) {  /* a -= b, returns borrow */
    uint64_t borrow = 0;
    for (int i = 0; i < n; i++) {
        uint64_t d = (uint64_t)a[i] - b[i] - borrow;
        a[i] = (uint32_t)d;
        borrow = (d >> 63) & 1;
    }
    return (uint32_t)borrow;
}

/* r = a * b * R^-1 mod n (CIOS). r may not alias a or b. */
static void mont_mul(uint32_t *r, const uint32_t *a, const uint32_t *b, const uint32_t *n, int s, uint32_t n0inv) {
    uint32_t t[RSA_MAX_LIMBS + 2];
    memset(t, 0, sizeof(uint32_t) * (size_t)(s + 2));
    for (int i = 0; i < s; i++) {
        uint64_t c = 0;
        for (int j = 0; j < s; j++) {
            uint64_t x = (uint64_t)t[j] + (uint64_t)a[j] * b[i] + c;
            t[j] = (uint32_t)x;
            c = x >> 32;
        }
        uint64_t x = (uint64_t)t[s] + c;
        t[s] = (uint32_t)x;
        t[s + 1] = (uint32_t)(x >> 32);
        uint32_t m = t[0] * n0inv;
        x = (uint64_t)t[0] + (uint64_t)m * n[0];
        c = x >> 32;
        for (int j = 1; j < s; j++) {
            x = (uint64_t)t[j] + (uint64_t)m * n[j] + c;
            t[j - 1] = (uint32_t)x;
            c = x >> 32;
        }
        x = (uint64_t)t[s] + c;
        t[s - 1] = (uint32_t)x;
        t[s] = t[s + 1] + (uint32_t)(x >> 32);
    }
    if (t[s] || bn_cmp(t, n, s) >= 0) bn_sub(t, n, s + 1);
    memcpy(r, t, sizeof(uint32_t) * (size_t)s);
}

int rsa_key_set(RsaKey *k, const uint8_t *mod_be, size_t mod_len, const uint8_t *exp_be, size_t exp_len) {
    memset(k, 0, sizeof *k);
    while (mod_len > 0 && mod_be[0] == 0) { mod_be++; mod_len--; }
    while (exp_len > 0 && exp_be[0] == 0) { exp_be++; exp_len--; }
    if (mod_len == 0 || mod_len > (size_t)(RSA_MAX_LIMBS - 1) * 4 || exp_len == 0 || exp_len > sizeof k->e) return -1;
    if (!(mod_be[mod_len - 1] & 1)) return -1;   /* Montgomery needs an odd modulus */
    k->n_bytes = mod_len;
    k->limbs = (int)((mod_len + 3) / 4);
    bn_from_be(k->n, k->limbs, mod_be, mod_len);
    memcpy(k->e, exp_be, exp_len);
    k->e_len = exp_len;
    return 0;
}

int rsa_modexp(const RsaKey *k, const uint8_t *base_be, size_t base_len, const uint8_t *exp_be, size_t exp_len, uint8_t *out) {
    int s = k->limbs;
    if (s <= 0) return -1;
    uint32_t base[RSA_MAX_LIMBS], r2[RSA_MAX_LIMBS], x[RSA_MAX_LIMBS], acc[RSA_MAX_LIMBS], tmp[RSA_MAX_LIMBS], one[RSA_MAX_LIMBS];
    while (base_len > 0 && base_be[0] == 0) { base_be++; base_len--; }
    if (base_len > (size_t)s * 4) return -1;
    bn_from_be(base, s, base_be, base_len);
    if (bn_cmp(base, k->n, s) >= 0) return -1;
    /* n0inv = -n^-1 mod 2^32 */
    uint32_t inv = 1;
    for (int i = 0; i < 5; i++) inv *= 2 - k->n[0] * inv;
    uint32_t n0inv = (uint32_t)(0u - inv);
    /* R^2 mod n by doubling 1 (2 * 32 * s) times */
    memset(r2, 0, sizeof(uint32_t) * (size_t)s);
    r2[0] = 1;
    for (int i = 0; i < 64 * s; i++) {
        uint32_t carry = r2[s - 1] >> 31;
        for (int j = s - 1; j > 0; j--) r2[j] = (r2[j] << 1) | (r2[j - 1] >> 31);
        r2[0] <<= 1;
        if (carry || bn_cmp(r2, k->n, s) >= 0) bn_sub(r2, k->n, s);
    }
    memset(one, 0, sizeof(uint32_t) * (size_t)s);
    one[0] = 1;
    mont_mul(x, base, r2, k->n, s, n0inv);      /* base in Montgomery form */
    mont_mul(acc, one, r2, k->n, s, n0inv);     /* 1 in Montgomery form */
    for (size_t i = 0; i < exp_len; i++) {
        for (int bit = 7; bit >= 0; bit--) {
            mont_mul(tmp, acc, acc, k->n, s, n0inv);
            if ((exp_be[i] >> bit) & 1) mont_mul(acc, tmp, x, k->n, s, n0inv);
            else memcpy(acc, tmp, sizeof(uint32_t) * (size_t)s);
        }
    }
    mont_mul(tmp, acc, one, k->n, s, n0inv);
    bn_to_be(tmp, out, k->n_bytes);
    return 0;
}

int rsa_encrypt_pkcs1(const RsaKey *k, const uint8_t *msg, size_t len, uint8_t *out, size_t out_cap) {
    size_t n = k->n_bytes;
    if (n < 11 || len > n - 11 || out_cap < n) return -1;
    uint8_t *em = xmalloc(n);
    em[0] = 0x00;
    em[1] = 0x02;
    size_t ps = n - 3 - len;
    if (!net_random_bytes(em + 2, ps)) { free(em); return -1; }
    for (size_t i = 0; i < ps; i++) {
        while (em[2 + i] == 0) {
            if (!net_random_bytes(em + 2 + i, 1)) { free(em); return -1; }
        }
    }
    em[2 + ps] = 0x00;
    memcpy(em + 3 + ps, msg, len);
    int r = rsa_modexp(k, em, n, k->e, k->e_len, out);
    free(em);
    return r == 0 ? (int)n : -1;
}

/* ================================================================== DER */
typedef struct { const uint8_t *p; size_t len, pos; } Der;

static int der_read(Der *d, int *tag, const uint8_t **content, size_t *clen) {
    if (d->pos + 2 > d->len) return 0;
    *tag = d->p[d->pos++];
    size_t l = d->p[d->pos++];
    if (l & 0x80) {
        int nb = (int)(l & 0x7F);
        if (nb == 0 || nb > 4 || d->pos + (size_t)nb > d->len) return 0;
        l = 0;
        for (int i = 0; i < nb; i++) l = (l << 8) | d->p[d->pos++];
    }
    if (l > d->len - d->pos) return 0;
    *content = d->p + d->pos;
    *clen = l;
    d->pos += l;
    return 1;
}

static int rsa_from_pkcs1(RsaKey *k, const uint8_t *p, size_t len) {
    Der d = {p, len, 0};
    int tag;
    const uint8_t *c;
    size_t cl;
    if (!der_read(&d, &tag, &c, &cl) || tag != 0x30) return -1;
    Der seq = {c, cl, 0};
    const uint8_t *mod, *exp;
    size_t ml, el;
    if (!der_read(&seq, &tag, &mod, &ml) || tag != 0x02) return -1;
    if (!der_read(&seq, &tag, &exp, &el) || tag != 0x02) return -1;
    return rsa_key_set(k, mod, ml, exp, el);
}

int rsa_key_from_der(RsaKey *k, const uint8_t *der, size_t len) {
    Der d = {der, len, 0};
    int tag;
    const uint8_t *c;
    size_t cl;
    if (!der_read(&d, &tag, &c, &cl) || tag != 0x30) return -1;
    Der spki = {c, cl, 0};
    const uint8_t *first;
    size_t fl;
    if (!der_read(&spki, &tag, &first, &fl)) return -1;
    if (tag == 0x02) return rsa_from_pkcs1(k, der, len);   /* bare RSAPublicKey */
    if (tag != 0x30) return -1;                              /* AlgorithmIdentifier */
    const uint8_t *bits;
    size_t bl;
    if (!der_read(&spki, &tag, &bits, &bl) || tag != 0x03 || bl < 1 || bits[0] != 0) return -1;
    return rsa_from_pkcs1(k, bits + 1, bl - 1);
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
