/* RFC 791 IPv4：校验和、TTL、子网/网关选路、ARP 待发队列、协议分派 */
#include <stdint.h>
#include <ai/net.h>
#include "checksum.h"
#include "../console.h"

struct ip_hdr {
    uint8_t  ver_ihl, tos;
    uint16_t total_len, id, frag_off;
    uint8_t  ttl, proto;
    uint16_t csum;
    uint32_t src, dst;          /* 网络序 */
} __attribute__((packed));

#define PENDING 8
struct pending {
    uint8_t  buf[AI_ETH_MTU];
    uint32_t len;
    ipaddr_t dst;
    uint8_t  proto;
    uint32_t age;
    int      used;
};
static struct pending pending[PENDING];
static uint16_t ip_id = 1;

extern const struct ai_net_config *net_config(void);
extern int arp_resolve(ipaddr_t ip, uint8_t mac_out[6]);
extern void icmp_receive(ipaddr_t src, const uint8_t *p, uint32_t len);
extern void udp_receive(ipaddr_t src, const uint8_t *p, uint32_t len);
extern void tcp_receive(ipaddr_t src, const uint8_t *p, uint32_t len);

static ipaddr_t next_hop(ipaddr_t dst)
{
    const struct ai_net_config *c = net_config();
    if ((dst & c->netmask) == (c->ip & c->netmask)) return dst;
    return c->gateway;
}

static int eth_send_ip(const uint8_t mac[6], ipaddr_t dst, uint8_t proto,
                       const void *pkt, uint32_t len)
{
    if (len + sizeof(struct ip_hdr) > AI_ETH_MTU) return -1;
    static uint8_t buf[AI_ETH_MTU];
    struct ip_hdr *h = (struct ip_hdr *)buf;
    h->ver_ihl = 0x45;
    h->tos = 0;
    h->total_len = htons((uint16_t)(sizeof(*h) + len));
    h->id = htons(ip_id++);
    h->frag_off = 0;
    h->ttl = 64;
    h->proto = proto;
    h->csum = 0;
    const struct ai_net_config *c = net_config();
    h->src = htonl(c->ip);
    h->dst = htonl(dst);
    h->csum = cksum(h, sizeof(*h), 0);
    const uint8_t *p = pkt;
    for (uint32_t i = 0; i < len; ++i) buf[sizeof(*h) + i] = p[i];
    return eth_send(mac, ETH_TYPE_IPV4, buf, sizeof(*h) + len);
}

/* ARP 回复到达后调用：把等待该 MAC 的包全部发出 */
void ip_flush_pending(void)
{
    for (int i = 0; i < PENDING; ++i) {
        struct pending *q = &pending[i];
        if (!q->used) continue;
        uint8_t mac[6];
        if (arp_resolve(next_hop(q->dst), mac)) {
            eth_send_ip(mac, q->dst, q->proto, q->buf, q->len);
            q->used = 0;
        }
    }
}

int ip_send(ipaddr_t dst, uint8_t proto, const void *pkt, uint32_t len)
{
    if (!dst) return -1;
    extern int wifi_link_up(void);
    /* 无线链路用 BSS 完成二层寻址，AP 侧解密后直接注入 IPv4 栈，无需 ARP */
    if (wifi_link_up() && dst != 0xffffffffu) {
        static const uint8_t ap_mac[6] = {0xff,0xff,0xff,0xff,0xff,0xff};
        return eth_send_ip(ap_mac, dst, proto, pkt, len);
    }
    if (dst == 0xffffffffu) {   /* 受限广播（DHCP）：跳过 ARP，直接广播帧 */
        static const uint8_t bcast[6] = {0xff,0xff,0xff,0xff,0xff,0xff};
        return eth_send_ip(bcast, dst, proto, pkt, len);
    }
    uint8_t mac[6];
    if (arp_resolve(next_hop(dst), mac))
        return eth_send_ip(mac, dst, proto, pkt, len);
    for (int i = 0; i < PENDING; ++i) {
        if (pending[i].used) continue;
        if (len > AI_ETH_MTU) return -1;
        pending[i].dst = dst;
        pending[i].proto = proto;
        pending[i].len = len;
        pending[i].age = 0;
        pending[i].used = 1;
        const uint8_t *p = pkt;
        for (uint32_t k = 0; k < len; ++k) pending[i].buf[k] = p[k];
        return 0;                 /* 已排队，ARP 完成后自动发送 */
    }
    return -1;
}

void ip_receive(const uint8_t *pkt, uint32_t len)
{
    if (len < sizeof(struct ip_hdr)) return;
    const struct ip_hdr *h = (const struct ip_hdr *)pkt;
    if ((h->ver_ihl >> 4) != 4 || (h->ver_ihl & 0xf) < 5) return;
    uint32_t tot = ntohs(h->total_len);
    uint32_t ihl = (h->ver_ihl & 0xf) * 4;
    if (tot < ihl || tot > len || ihl < sizeof(struct ip_hdr)) return;
    if (cksum(h, ihl, 0) != 0) return;
    if (h->frag_off & htons(0x3fff)) return;      /* 暂不重组分片 */
    ipaddr_t dst = ntohl(h->dst), src = ntohl(h->src);
    const struct ai_net_config *c = net_config();
    if (dst != c->ip && dst != 0xffffffffu &&
        dst != (c->ip | ~c->netmask)) return;
    uint32_t plen = tot - ihl;
    const uint8_t *p = pkt + ihl;
    switch (h->proto) {
    case AI_IP_PROTO_ICMP: icmp_receive(src, p, plen); break;
    case AI_IP_PROTO_UDP:  udp_receive(src, p, plen);  break;
    case AI_IP_PROTO_TCP:  tcp_receive(src, p, plen);  break;
    default: break;
    }
}

void ip_tick(void)
{
    for (int i = 0; i < PENDING; ++i) {
        if (!pending[i].used) continue;
        if (++pending[i].age > 500) pending[i].used = 0;   /* 5 秒超时 */
    }
}
