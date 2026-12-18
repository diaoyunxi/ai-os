#ifndef AI_KERNEL_CRYPTO_H
#define AI_KERNEL_CRYPTO_H
#include <stdint.h>

/* WPA2-PSK / CCMP 所需的全部密码学原语（无外部库依赖） */
void sha1(const uint8_t *msg, uint32_t len, uint8_t out[20]);
void hmac_sha1(const uint8_t *key, uint32_t klen,
               const uint8_t *msg, uint32_t mlen, uint8_t out[20]);
void pbkdf2_sha1(const uint8_t *pass, uint32_t plen,
                 const uint8_t *salt, uint32_t slen,
                 uint32_t iter, uint8_t *dk, uint32_t dklen);
/* WPA PRF-512：KCK(16) | KEK(16) | TK(16) | 保留(16) */
void wpa_prf512(const uint8_t key[32], const char *label,
                const uint8_t *data, uint32_t dlen, uint8_t out[64]);
void aes128_expand(const uint8_t key[16], uint8_t rk[176]);
void aes128_encrypt(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16]);

/* AES-CCMP：out = cipher(len) || encrypted_mic(8)，mic_out 返回明文 MIC */
int  ccmp_encrypt(const uint8_t tk[16], const uint8_t nonce[13],
                  const uint8_t *aad, uint32_t aad_len,
                  const uint8_t *plain, uint32_t len,
                  uint8_t *out, uint8_t mic_out[8]);
int  ccmp_decrypt(const uint8_t tk[16], const uint8_t nonce[13],
                  const uint8_t *aad, uint32_t aad_len,
                  const uint8_t *cipher, uint32_t len, uint8_t *plain);
/* RFC 3394 AES Key Unwrap（解析 EAPOL Key Data 中的 GTK） */
int  aes_key_wrap(const uint8_t kek[16], const uint8_t *in,
                  uint32_t len, uint8_t *out);
int  aes_key_unwrap(const uint8_t kek[16], const uint8_t *in,
                    uint32_t len, uint8_t *out);

#endif
