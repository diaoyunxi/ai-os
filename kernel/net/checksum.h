#ifndef AI_KERNEL_CHECKSUM_H
#define AI_KERNEL_CHECKSUM_H
#include <stdint.h>

static inline uint16_t htons_(uint16_t x) { return (uint16_t)__builtin_bswap16(x); }
static inline uint32_t htonl_(uint32_t x) { return __builtin_bswap32(x); }
#define htons htons_
#define htonl htonl_
#define ntohs htons_
#define ntohl htonl_

uint16_t cksum(const void *buf, uint32_t len, uint32_t init);
/* 带 IPv4 伪首部的传输层校验和 */
uint16_t cksum_pseudo(uint32_t src_net, uint32_t dst_net, uint8_t proto,
                      const void *buf, uint32_t len);

#endif
