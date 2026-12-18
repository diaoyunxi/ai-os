/* AI OS WiFi 密码学 host 单元测试（make test-wifi）
   参考向量由 Python hashlib / pycryptodome 生成，覆盖：
   SHA-1、HMAC/PBKDF2(PMK)、WPA PRF-512(PTK)、AES-128(FIPS-197)、
   RFC 3394 Key Unwrap、AES-CCMP 封装/解封与 MIC 防篡改。 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "../kernel/net/crypto.c"

static int failures;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); ++failures; } \
                         else printf("ok  : %s\n", m); } while (0)

static int hex(const char *s, uint8_t *out, uint32_t cap)
{
    uint32_t n = 0;
    for (const char *p = s; p[0] && p[1] && n < cap; p += 2) {
        unsigned v;
        if (sscanf(p, "%2x", &v) != 1) return -1;
        out[n++] = (uint8_t)v;
    }
    return (int)n;
}

static void print_hex(const char *name, const uint8_t *b, int n)
{
    printf("      %s = ", name);
    for (int i = 0; i < n; ++i) printf("%02x", b[i]);
    printf("\n");
}

int main(void)
{
    uint8_t out[256], ref[256];

    /* SHA-1("abc") */
    sha1((const uint8_t *)"abc", 3, out);
    hex("a9993e364706816aba3e25717850c26c9cd0d89d", ref, sizeof(ref));
    CHECK(memcmp(out, ref, 20) == 0, "SHA-1(\"abc\") matches FIPS 180-4");

    /* PBKDF2-HMAC-SHA1 -> PMK (WPA2 标准参数) */
    uint8_t pmk[32];
    pbkdf2_sha1((const uint8_t *)"password", 8,
                (const uint8_t *)"IEEE", 4, 4096, pmk, 32);
    hex("f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e",
        ref, sizeof(ref));
    CHECK(memcmp(pmk, ref, 32) == 0, "PBKDF2-HMAC-SHA1 PMK(\"password\",\"IEEE\")");
    print_hex("PMK", pmk, 32);

    /* PRF-512 -> KCK/KEK/TK */
    static const uint8_t data[100] = {
        0x00,0x11,0x22,0x33,0x44,0x55, 0xaa,0xbb,0xcc,0xdd,0xee,0xff,
        0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f,
        0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,0x1a,0x1b,0x1c,0x1d,0x1e,0x1f,
        0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27,0x28,0x29,0x2a,0x2b,0x2c,0x2d,0x2e,0x2f,
        0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x3b,0x3c,0x3d,0x3e,0x3f
    };
    uint8_t ptk[64];
    wpa_prf512(pmk, "Pairwise key expansion", data, 76, ptk);
    hex("3b641730c52e0ac2e714dcacc1388f32", ref, sizeof(ref));
    CHECK(memcmp(ptk, ref, 16) == 0, "WPA PRF-512 KCK");
    hex("66dd8a0609a5f3edc30916cd459f3a4c", ref, sizeof(ref));
    CHECK(memcmp(ptk + 16, ref, 16) == 0, "WPA PRF-512 KEK");
    hex("aa12000ab891af976f42fed66c3e1847", ref, sizeof(ref));
    CHECK(memcmp(ptk + 32, ref, 16) == 0, "WPA PRF-512 TK");

    /* AES-128 FIPS-197 C.1 向量 */
    uint8_t key[16], in[16], rk[176];
    hex("000102030405060708090a0b0c0d0e0f", key, 16);
    hex("00112233445566778899aabbccddeeff", in, 16);
    hex("69c4e0d86a7b0430d8cdb78070b4c55a", ref, 16);
    aes128_expand(key, rk);
    aes128_encrypt(rk, in, out);
    CHECK(memcmp(out, ref, 16) == 0, "AES-128 ECB (FIPS-197 C.1)");

    /* RFC 3394 Key Unwrap（GTK 解密路径） */
    hex("000102030405060708090a0b0c0d0e0f", key, 16);
    uint8_t wrapped[24];
    hex("1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5", wrapped, 24);
    hex("00112233445566778899aabbccddeeff", ref, 16);
    CHECK(aes_key_unwrap(key, wrapped, 24, out) == 16 && memcmp(out, ref, 16) == 0,
          "RFC 3394 AES Key Unwrap (GTK KDE)");

    /* AES-CCMP：与 Python 参考密文逐字节相同，且可解密/防篡改 */
    uint8_t tk[16], nonce[13], aad[18], plain[32], mic[8], dec[64];
    hex("66dd8a0609a5f3edc30916cd459f3a4c", tk, 16);
    hex("00001122334455000000000005", nonce, 13);
    hex("084801000011223344550000000000000000", aad, 18);
    hex("4149204f532043434d502074657374207061796c6f6164203830322e31316921", plain, 32);
    hex("ee256efec3b03dd55f65d69dc5774ce34de978f979ad4e99ec2ddab8a2152961ff415227860f0f45",
        ref, 40);
    int n = ccmp_encrypt(tk, nonce, aad, 18, plain, 32, out, mic);
    CHECK(n == 40 && memcmp(out, ref, 40) == 0, "AES-CCMP ciphertext == reference");
    hex("4f18e258a9157ccc", ref, 8);
    CHECK(memcmp(mic, ref, 8) == 0, "AES-CCMP CBC-MAC MIC");
    CHECK(ccmp_decrypt(tk, nonce, aad, 18, out, 40, dec) == 32 &&
          memcmp(dec, plain, 32) == 0, "AES-CCMP decrypt round-trip");
    uint8_t bad[40];
    memcpy(bad, out, 40);
    bad[3] ^= 0x01;
    CHECK(ccmp_decrypt(tk, nonce, aad, 18, bad, 40, dec) == -1,
          "AES-CCMP rejects tampered ciphertext");

    printf("\n%s (%d failure(s))\n", failures ? "TESTS FAILED" : "ALL TESTS PASSED", failures);
    return failures ? 1 : 0;
}
