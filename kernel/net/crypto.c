/* ==========================================================================
 * AI OS 密码学原语：SHA-1 / HMAC-SHA1 / PBKDF2 / WPA PRF-512 /
 * AES-128(ECB 加解密) / RFC 3394 Key Unwrap / AES-CCMP(CTR + CBC-MAC)
 * 全部为内核 freestanding 实现，无 libc 与第三方库依赖。
 * ========================================================================== */
#include "crypto.h"

static void zero(void *p, uint32_t n)
{ uint8_t *b = p; for (uint32_t i = 0; i < n; ++i) b[i] = 0; }
static void copy(void *d, const void *s, uint32_t n)
{ uint8_t *a = d; const uint8_t *b = s; for (uint32_t i = 0; i < n; ++i) a[i] = b[i]; }
static void xorb(uint8_t *d, const uint8_t *s, uint32_t n)
{ for (uint32_t i = 0; i < n; ++i) d[i] ^= s[i]; }

/* ---------------- SHA-1 ---------------- */
static void sha1_block(uint32_t h[5], const uint8_t block[64])
{
    uint32_t w[80];
    for (int i = 0; i < 16; ++i)
        w[i] = ((uint32_t)block[4*i] << 24) | ((uint32_t)block[4*i+1] << 16) |
               ((uint32_t)block[4*i+2] << 8) | block[4*i+3];
    for (int i = 16; i < 80; ++i) {
        uint32_t v = w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16];
        w[i] = (v << 1) | (v >> 31);
    }
    uint32_t a=h[0], b=h[1], c=h[2], d=h[3], e=h[4];
    for (int i = 0; i < 80; ++i) {
        uint32_t f, k;
        if (i < 20)      { f = (b & c) | (~b & d); k = 0x5a827999u; }
        else if (i < 40) { f = b ^ c ^ d;          k = 0x6ed9eba1u; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdcu; }
        else             { f = b ^ c ^ d;          k = 0xca62c1d6u; }
        uint32_t t = ((a << 5) | (a >> 27)) + f + e + k + w[i];
        e=d; d=c; c=(b<<30)|(b>>2); b=a; a=t;
    }
    h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e;
}

void sha1(const uint8_t *msg, uint32_t len, uint8_t out[20])
{
    uint32_t h[5] = {0x67452301u,0xefcdab89u,0x98badcfeu,0x10325476u,0xc3d2e1f0u};
    uint8_t tail[128];
    uint32_t n = len;
    const uint8_t *p = msg;
    while (n >= 64) { sha1_block(h, p); p += 64; n -= 64; }
    copy(tail, p, n);
    tail[n++] = 0x80;
    while (n % 64 != 56) tail[n++] = 0;
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 7; i >= 0; --i) tail[n++] = (uint8_t)(bits >> (8*i));
    for (uint32_t i = 0; i < n; i += 64) sha1_block(h, tail + i);
    for (int i = 0; i < 5; ++i) {
        out[4*i]   = (uint8_t)(h[i] >> 24);
        out[4*i+1] = (uint8_t)(h[i] >> 16);
        out[4*i+2] = (uint8_t)(h[i] >> 8);
        out[4*i+3] = (uint8_t)h[i];
    }
}

void hmac_sha1(const uint8_t *key, uint32_t klen,
               const uint8_t *msg, uint32_t mlen, uint8_t out[20])
{
    uint8_t k[64], inner[64], outer[84], ih[20];
    zero(k, 64);
    if (klen > 64) sha1(key, klen, k);
    else copy(k, key, klen);
    for (int i = 0; i < 64; ++i) { inner[i] = k[i] ^ 0x36; outer[i] = k[i] ^ 0x5c; }
    static uint8_t tmp[1024];
    uint32_t tlen = 64 + mlen;
    if (tlen > sizeof(tmp)) tlen = sizeof(tmp);
    copy(tmp, inner, 64);
    copy(tmp + 64, msg, tlen - 64);
    sha1(tmp, tlen, ih);
    copy(outer + 64, ih, 20);
    sha1(outer, 84, out);
}

void pbkdf2_sha1(const uint8_t *pass, uint32_t plen,
                 const uint8_t *salt, uint32_t slen,
                 uint32_t iter, uint8_t *dk, uint32_t dklen)
{
    uint8_t u[20], t[20], block[512];
    for (uint32_t i = 1, off = 0; off < dklen; ++i) {
        uint32_t blen = slen + 4;
        if (blen > sizeof(block)) blen = sizeof(block);
        copy(block, salt, slen);
        block[slen]   = (uint8_t)(i >> 24);
        block[slen+1] = (uint8_t)(i >> 16);
        block[slen+2] = (uint8_t)(i >> 8);
        block[slen+3] = (uint8_t)i;
        hmac_sha1(pass, plen, block, blen, u);
        copy(t, u, 20);
        for (uint32_t j = 1; j < iter; ++j) {
            hmac_sha1(pass, plen, u, 20, u);
            xorb(t, u, 20);
        }
        uint32_t n = dklen - off < 20 ? dklen - off : 20;
        copy(dk + off, t, n);
        off += n;
    }
}

void wpa_prf512(const uint8_t key[32], const char *label,
                const uint8_t *data, uint32_t dlen, uint8_t out[64])
{
    uint8_t msg[256], u[20];
    uint32_t l = 0;
    while (label[l]) ++l;
    uint32_t mlen = l + 1 + dlen + 1;
    if (mlen > sizeof(msg)) mlen = sizeof(msg);
    copy(msg, (const uint8_t *)label, l);
    msg[l] = 0;
    copy(msg + l + 1, data, mlen - l - 2);
    uint32_t off = 0;
    for (uint8_t i = 0; i < 4 && off < 64; ++i) {
        msg[mlen - 1] = i;
        hmac_sha1(key, 32, msg, mlen, u);
        uint32_t n = 64 - off < 20 ? 64 - off : 20;
        copy(out + off, u, n);
        off += n;
    }
}

/* ---------------- AES-128 ---------------- */
static uint8_t sbox[256], inv_sbox[256];
static int aes_ready;

static uint8_t gmul(uint8_t a, uint8_t b)
{
    uint8_t r = 0;
    for (int i = 0; i < 8; ++i) {
        if (b & 1) r ^= a;
        uint8_t hi = a & 0x80;
        a = (uint8_t)(a << 1);
        if (hi) a ^= 0x1b;
        b >>= 1;
    }
    return r;
}

static void aes_tables(void)
{
    if (aes_ready) return;
    uint8_t exp[256], log[256];
    uint8_t x = 1;
    for (int i = 0; i < 255; ++i) { exp[i] = x; log[x] = (uint8_t)i; x = gmul(x, 3); }
    exp[255] = exp[0];
    for (int i = 0; i < 256; ++i) {
        uint8_t inv = i ? exp[255 - log[i]] : 0;
        uint8_t s = inv;
        for (int r = 1; r <= 4; ++r) s ^= (uint8_t)((inv << r) | (inv >> (8 - r)));
        s ^= 0x63;
        sbox[i] = s;
        inv_sbox[s] = (uint8_t)i;
    }
    aes_ready = 1;
}

void aes128_expand(const uint8_t key[16], uint8_t rk[176])
{
    aes_tables();
    copy(rk, key, 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4] = {rk[i-4], rk[i-3], rk[i-2], rk[i-1]};
        if (i % 16 == 0) {
            uint8_t a = t[0]; t[0]=t[1]; t[1]=t[2]; t[2]=t[3]; t[3]=a;
            for (int j = 0; j < 4; ++j) t[j] = sbox[t[j]];
            t[0] ^= rcon;
            rcon = gmul(rcon, 2);
        }
        for (int j = 0; j < 4; ++j) rk[i+j] = rk[i-16+j] ^ t[j];
    }
}

static void add_rk(uint8_t s[16], const uint8_t rk[176], int r)
{ for (int i = 0; i < 16; ++i) s[i] ^= rk[r*16+i]; }

static void sub_bytes(uint8_t s[16], int inv)
{ for (int i = 0; i < 16; ++i) s[i] = inv ? inv_sbox[s[i]] : sbox[s[i]]; }

static void shift_rows(uint8_t s[16], int inv)
{
    uint8_t t[16];
    copy(t, s, 16);
    /* 列主序：s[4*c+r] */
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            s[4*c+r] = t[4*((inv ? (c - r + 4) : (c + r)) % 4) + r];
}

static void mix_columns(uint8_t s[16], int inv)
{
    for (int c = 0; c < 4; ++c) {
        uint8_t *p = s + 4*c;
        uint8_t a0=p[0], a1=p[1], a2=p[2], a3=p[3];
        if (!inv) {
            p[0] = gmul(a0,2) ^ gmul(a1,3) ^ a2 ^ a3;
            p[1] = a0 ^ gmul(a1,2) ^ gmul(a2,3) ^ a3;
            p[2] = a0 ^ a1 ^ gmul(a2,2) ^ gmul(a3,3);
            p[3] = gmul(a0,3) ^ a1 ^ a2 ^ gmul(a3,2);
        } else {
            p[0] = gmul(a0,14) ^ gmul(a1,11) ^ gmul(a2,13) ^ gmul(a3,9);
            p[1] = gmul(a0,9)  ^ gmul(a1,14) ^ gmul(a2,11) ^ gmul(a3,13);
            p[2] = gmul(a0,13) ^ gmul(a1,9)  ^ gmul(a2,14) ^ gmul(a3,11);
            p[3] = gmul(a0,11) ^ gmul(a1,13) ^ gmul(a2,9)  ^ gmul(a3,14);
        }
    }
}

void aes128_encrypt(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    copy(s, in, 16);
    add_rk(s, rk, 0);
    for (int r = 1; r <= 10; ++r) {
        sub_bytes(s, 0); shift_rows(s, 0);
        if (r != 10) mix_columns(s, 0);
        add_rk(s, rk, r);
    }
    copy(out, s, 16);
}

static void aes128_decrypt(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    copy(s, in, 16);
    add_rk(s, rk, 10);
    for (int r = 9; r >= 0; --r) {
        shift_rows(s, 1); sub_bytes(s, 1);
        add_rk(s, rk, r);
        if (r != 0) mix_columns(s, 1);
    }
    copy(out, s, 16);
}

static void aes_ecb(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16], int dec)
{ if (dec) aes128_decrypt(rk, in, out); else aes128_encrypt(rk, in, out); }

int aes_key_wrap(const uint8_t kek[16], const uint8_t *in, uint32_t len, uint8_t *out)
{
    if (len < 16 || (len % 8)) return -1;
    uint8_t rk[176], a[8], r[64], b[16];
    uint32_t n = len / 8;
    if (n > 64) return -1;
    aes128_expand(kek, rk);
    for (int i = 0; i < 8; ++i) a[i] = 0xa6;
    for (uint32_t i = 0; i < n; ++i) copy(r + 8*i, in + 8*i, 8);
    for (int j = 0; j <= 5; ++j) {
        for (uint32_t i = 1; i <= n; ++i) {
            copy(b, a, 8);
            copy(b + 8, r + 8*(i-1), 8);
            uint8_t e[16];
            aes_ecb(rk, b, e, 0);
            copy(a, e, 8);
            uint64_t t = (uint64_t)(n * j + i);
            for (int k = 0; k < 8; ++k) a[k] ^= (uint8_t)(t >> (8 * (7 - k))) & 0xff;
            copy(r + 8*(i-1), e + 8, 8);
        }
    }
    copy(out, a, 8);
    copy(out + 8, r, n * 8);
    return (int)(len + 8);
}

int aes_key_unwrap(const uint8_t kek[16], const uint8_t *in, uint32_t len, uint8_t *out)
{
    if (len < 24 || (len % 8)) return -1;
    uint8_t rk[176];
    aes128_expand(kek, rk);
    uint32_t n = len / 8 - 1;
    uint8_t a[8], r[64], b[16];
    if (n > 64) return -1;
    copy(a, in, 8);
    for (uint32_t i = 0; i < n; ++i) copy(r + 8*i, in + 8*(i+1), 8);
    for (int j = 5; j >= 0; --j) {
        for (uint32_t i = n; i >= 1; --i) {
            uint64_t t = (uint64_t)(n * j + i);
            copy(b, a, 8);
            b[7] ^= (uint8_t)t; b[6] ^= (uint8_t)(t>>8); b[5] ^= (uint8_t)(t>>16);
            b[4] ^= (uint8_t)(t>>24); b[3] ^= (uint8_t)(t>>32); b[2] ^= (uint8_t)(t>>40);
            b[1] ^= (uint8_t)(t>>48); b[0] ^= (uint8_t)(t>>56);
            copy(b + 8, r + 8*(i-1), 8);
            uint8_t d[16];
            aes_ecb(rk, b, d, 1);
            copy(a, d, 8);
            copy(r + 8*(i-1), d + 8, 8);
        }
    }
    static const uint8_t iv[8] = {0xa6,0xa6,0xa6,0xa6,0xa6,0xa6,0xa6,0xa6};
    for (int i = 0; i < 8; ++i) if (a[i] != iv[i]) return -1;
    copy(out, r, n * 8);
    return (int)(n * 8);
}

/* ---------------- AES-CCMP ---------------- */
static void ctr_block(const uint8_t rk[176], const uint8_t nonce[13],
                      uint16_t counter, uint8_t out[16])
{
    uint8_t a[16];
    a[0] = 0x01;
    copy(a + 1, nonce, 13);
    a[14] = (uint8_t)(counter >> 8);
    a[15] = (uint8_t)counter;
    aes128_encrypt(rk, a, out);
}

int ccmp_encrypt(const uint8_t tk[16], const uint8_t nonce[13],
                 const uint8_t *aad, uint32_t aad_len,
                 const uint8_t *plain, uint32_t len,
                 uint8_t *out, uint8_t mic_out[8])
{
    uint8_t rk[176], b0[16], x[16], s[16];
    aes128_expand(tk, rk);
    b0[0] = 0x59;                       /* Adata=1, M=3(8字节MIC), L=2 */
    copy(b0 + 1, nonce, 13);
    b0[14] = (uint8_t)(len >> 8);
    b0[15] = (uint8_t)len;
    aes128_encrypt(rk, b0, x);

    /* AAD：长度 2 字节 + 内容 + 补零到 16 边界 */
    uint8_t l[2] = {(uint8_t)(aad_len >> 8), (uint8_t)aad_len};
    /* CBC-MAC over B0 || AAD || plaintext */
    aes128_encrypt(rk, b0, x);
    {
        static uint8_t buf[512];
        uint32_t n = 2 + aad_len + len;
        if (n > sizeof(buf)) return -1;
        buf[0] = l[0]; buf[1] = l[1];
        copy(buf + 2, aad, aad_len);
        copy(buf + 2 + aad_len, plain, len);
        uint8_t blk[16];
        uint32_t o = 0;
        while (o < n) {
            zero(blk, 16);
            uint32_t k = n - o < 16 ? n - o : 16;
            copy(blk, buf + o, k);
            xorb(blk, x, 16);
            aes128_encrypt(rk, blk, x);
            o += k;
        }
    }
    if (mic_out) copy(mic_out, x, 8);

    /* CTR：counter=1.. 加密明文；counter=0 加密 MIC */
    for (uint32_t o = 0; o < len; ++o) {
        uint32_t blk = o / 16, idx = o % 16;
        if (idx == 0) ctr_block(rk, nonce, (uint16_t)(blk + 1), s);
        out[o] = plain[o] ^ s[idx];
    }
    ctr_block(rk, nonce, 0, s);
    for (int i = 0; i < 8; ++i) out[len + i] = x[i] ^ s[i];
    return (int)(len + 8);
}

int ccmp_decrypt(const uint8_t tk[16], const uint8_t nonce[13],
                 const uint8_t *aad, uint32_t aad_len,
                 const uint8_t *cipher, uint32_t len, uint8_t *plain)
{
    if (len < 8) return -1;
    uint32_t n = len - 8;
    uint8_t rk[176], b0[16], x[16], s[16], mic[8];
    aes128_expand(tk, rk);
    b0[0] = 0x59; copy(b0 + 1, nonce, 13);
    b0[14] = (uint8_t)(n >> 8); b0[15] = (uint8_t)n;
    aes128_encrypt(rk, b0, x);
    for (uint32_t o = 0; o < n; ++o) {
        uint32_t blk = o / 16, idx = o % 16;
        if (idx == 0) ctr_block(rk, nonce, (uint16_t)(blk + 1), s);
        plain[o] = cipher[o] ^ s[idx];
    }
    ctr_block(rk, nonce, 0, s);
    for (int i = 0; i < 8; ++i) mic[i] = cipher[n + i] ^ s[i];

    static uint8_t buf[2048];
    uint32_t total = 2 + aad_len + n;
    if (total > sizeof(buf)) return -1;
    buf[0] = (uint8_t)(aad_len >> 8); buf[1] = (uint8_t)aad_len;
    copy(buf + 2, aad, aad_len);
    copy(buf + 2 + aad_len, plain, n);
    uint8_t blk[16];
    for (uint32_t o = 0; o < total; ) {
        zero(blk, 16);
        uint32_t k = total - o < 16 ? total - o : 16;
        copy(blk, buf + o, k);
        xorb(blk, x, 16);
        aes128_encrypt(rk, blk, x);
        o += k;
    }
    for (int i = 0; i < 8; ++i) if (x[i] != mic[i]) return -1;
    return (int)n;
}
