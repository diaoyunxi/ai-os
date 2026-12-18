/* RFC 768 UDP：端口分用、伪首部校验和、发送 */
#include <stdint.h>
#include <ai/net.h>
#include "checksum.h"

struct udp_hdr {
    uint16_t sport, dport, len, csum;
} __attribute__((packed));

#define UDP_BINDINGS 16
static struct { uint16_t port; udp_cb_t cb; } binds[UDP_BINDINGS];

extern const struct ai_net_config *net_config(void);

int udp_bind(uint16_t port, udp_cb_t cb)
{
    for (int i = 0; i < UDP_BINDINGS; ++i) {
        if (!binds[i].port) { binds[i].port = port; binds[i].cb = cb; return 0; }
        if (binds[i].port == port) { binds[i].cb = cb; return 0; }
    }
    return -1;
}

void udp_unbind(uint16_t port)
{
    for (int i = 0; i < UDP_BINDINGS; ++i)
        if (binds[i].port == port) { binds[i].port = 0; binds[i].cb = (udp_cb_t)0; }
}

static udp_cb_t lookup(uint16_t port)
{
    for (int i = 0; i < UDP_BINDINGS; ++i)
        if (binds[i].port == port) return binds[i].cb;
    return (udp_cb_t)0;
}

int udp_send(ipaddr_t dst, uint16_t dport, uint16_t sport,
             const void *data, uint32_t len)
{
    if (len + sizeof(struct udp_hdr) > AI_ETH_MTU - 20) return -1;
    static uint8_t buf[AI_ETH_MTU];
    struct udp_hdr *h = (struct udp_hdr *)buf;
    h->sport = htons(sport);
    h->dport = htons(dport);
    h->len   = htons((uint16_t)(sizeof(*h) + len));
    h->csum  = 0;
    const uint8_t *p = data;
    for (uint32_t i = 0; i < len; ++i) buf[sizeof(*h) + i] = p[i];
    uint32_t n = sizeof(*h) + len;
    const struct ai_net_config *c = net_config();
    h->csum = cksum_pseudo(htonl(c->ip), htonl(dst), AI_IP_PROTO_UDP, buf, n);
    if (!h->csum) h->csum = 0xffff;
    return ip_send(dst, AI_IP_PROTO_UDP, buf, n);
}

void udp_receive(ipaddr_t src, const uint8_t *p, uint32_t len)
{
    if (len < sizeof(struct udp_hdr)) return;
    const struct udp_hdr *h = (const struct udp_hdr *)p;
    uint32_t n = ntohs(h->len);
    if (n < sizeof(*h) || n > len) return;
    const struct ai_net_config *c = net_config();
    if (h->csum && cksum_pseudo(htonl(src), htonl(c->ip),
                                AI_IP_PROTO_UDP, p, n) != 0) return;
    udp_cb_t cb = lookup(ntohs(h->dport));
    if (cb) cb(src, ntohs(h->sport), p + sizeof(*h), n - sizeof(*h));
}
