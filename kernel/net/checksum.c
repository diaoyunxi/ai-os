/* RFC 1071 Internet Checksum（16 位反码和） */
#include "checksum.h"

uint16_t cksum(const void *buf, uint32_t len, uint32_t init)
{
    const uint8_t *p = buf;
    uint32_t sum = init;
    while (len >= 2) {
        sum += (uint32_t)p[0] | ((uint32_t)p[1] << 8);
        p += 2; len -= 2;
    }
    if (len) sum += (uint32_t)p[0];
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)(~sum & 0xffff);
}

struct pseudo_hdr {
    uint32_t src, dst;
    uint8_t  zero, proto;
    uint16_t len;
} __attribute__((packed));

uint16_t cksum_pseudo(uint32_t src_net, uint32_t dst_net, uint8_t proto,
                      const void *buf, uint32_t len)
{
    uint32_t sum = 0;
    const uint8_t *p = (const uint8_t *)&src_net;
    for (unsigned i = 0; i < 4; ++i) sum += (uint32_t)p[i] << (8 * (i & 1));
    p = (const uint8_t *)&dst_net;
    for (unsigned i = 0; i < 4; ++i) sum += (uint32_t)p[i] << (8 * (i & 1));
    sum += proto;
    sum += (len >> 8) | ((len & 0xff) << 8);

    const uint8_t *b = buf;
    uint32_t n = len;
    while (n >= 2) { sum += (uint32_t)b[0] | ((uint32_t)b[1] << 8); b += 2; n -= 2; }
    if (n) sum += (uint32_t)b[0];
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)(~sum & 0xffff);
}
