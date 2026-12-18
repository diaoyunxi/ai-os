/* RFC 792 ICMP：Echo Request -> Echo Reply，其余类型暂忽略 */
#include <stdint.h>
#include <ai/net.h>
#include "checksum.h"
#include "../console.h"

struct icmp_echo {
    uint8_t  type, code;
    uint16_t csum;
    uint16_t id, seq;
    uint8_t  payload[];
} __attribute__((packed));

volatile uint32_t net_ping_replies;
extern const char *ip_ntoa(ipaddr_t ip, char buf[16]);

int icmp_ping(ipaddr_t dst, uint16_t id, uint16_t seq)
{
    static uint8_t buf[64];
    struct icmp_echo *e = (struct icmp_echo *)buf;
    e->type = 8; e->code = 0; e->csum = 0;
    e->id = htons(id); e->seq = htons(seq);
    static const char msg[] = "AI OS ping";
    for (unsigned i = 0; i < sizeof(msg); ++i) e->payload[i] = (uint8_t)msg[i];
    uint32_t len = (uint32_t)(sizeof(*e) + sizeof(msg));
    e->csum = cksum(e, len, 0);
    return ip_send(dst, AI_IP_PROTO_ICMP, e, len);
}

void icmp_receive(ipaddr_t src, const uint8_t *p, uint32_t len)
{
    if (len < 8) return;
    const struct icmp_echo *e = (const struct icmp_echo *)p;
    if (cksum(p, len, 0) != 0) return;
    if (e->type == 0) {
        ++net_ping_replies;
        char b[16];
        console_puts("icmp: echo reply from ");
        console_puts(ip_ntoa(src, b));
        console_puts(" seq=");
        console_put_u64((uint64_t)ntohs(e->seq));
        console_puts("\n");
        return;
    }
    if (e->type != 8) return;
    static uint8_t out[1500];
    if (len > sizeof(out)) return;
    for (uint32_t i = 0; i < len; ++i) out[i] = p[i];
    struct icmp_echo *r = (struct icmp_echo *)out;
    r->type = 0;
    r->csum = 0;
    r->csum = cksum(r, len, 0);
    ip_send(src, AI_IP_PROTO_ICMP, r, len);
}
