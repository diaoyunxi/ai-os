/* RFC 826 ARP：请求/应答、缓存、免费 ARP 通告、老化 */
#include <stdint.h>
#include <ai/net.h>
#include "checksum.h"
#include "../console.h"

#define ARP_CACHE 32
#define ARP_TTL   600u          /* 60 秒 @100Hz */

struct arp_pkt {
    uint16_t htype, ptype;
    uint8_t  hlen, plen;
    uint16_t oper;
    uint8_t  sha[6];
    uint32_t spa;               /* 网络序 */
    uint8_t  tha[6];
    uint32_t tpa;               /* 网络序 */
} __attribute__((packed));

struct arp_entry {
    ipaddr_t ip;                /* 主机序 */
    uint8_t  mac[6];
    uint32_t age;
    int      valid;
};
static struct arp_entry cache[ARP_CACHE];

extern const struct ai_net_config *net_config(void);
extern int eth_send(const uint8_t dst[6], uint16_t type, const void *pkt, uint32_t len);
extern uint64_t irq_ticks(void);
extern void ip_flush_pending(void);

static struct arp_entry *find(ipaddr_t ip)
{
    for (int i = 0; i < ARP_CACHE; ++i)
        if (cache[i].valid && cache[i].ip == ip) return &cache[i];
    return (struct arp_entry *)0;
}

static struct arp_entry *slot(void)
{
    for (int i = 0; i < ARP_CACHE; ++i) if (!cache[i].valid) return &cache[i];
    struct arp_entry *old = &cache[0];
    for (int i = 1; i < ARP_CACHE; ++i) if (cache[i].age < old->age) old = &cache[i];
    return old;
}

static void cache_put(ipaddr_t ip, const uint8_t mac[6])
{
    struct arp_entry *e = find(ip);
    if (!e) e = slot();
    e->ip = ip; e->valid = 1; e->age = 0;
    for (int i = 0; i < 6; ++i) e->mac[i] = mac[i];
}

static void arp_send(uint16_t oper, const uint8_t target_mac[6],
                     ipaddr_t target, ipaddr_t spa)
{
    struct arp_pkt p;
    p.htype = htons(1); p.ptype = htons(ETH_TYPE_IPV4);
    p.hlen = 6; p.plen = 4; p.oper = htons(oper);
    const struct ai_net_config *c = net_config();
    for (int i = 0; i < 6; ++i) { p.sha[i] = c->mac[i]; p.tha[i] = target_mac[i]; }
    p.spa = htonl(spa);
    p.tpa = htonl(target);
    static const uint8_t bcast[6] = {0xff,0xff,0xff,0xff,0xff,0xff};
    eth_send(oper == 1 ? bcast : target_mac, ETH_TYPE_ARP, &p, sizeof(p));
}

/* 命中缓存返回 1；否则发出请求并返回 0，调用方稍后重试 */
int arp_resolve(ipaddr_t ip, uint8_t mac_out[6])
{
    struct arp_entry *e = find(ip);
    if (e) { for (int i = 0; i < 6; ++i) mac_out[i] = e->mac[i]; return 1; }
    if (mac_out) for (int i = 0; i < 6; ++i) mac_out[i] = 0;
    static const uint8_t zero[6] = {0,0,0,0,0,0};
    arp_send(1, zero, ip, net_config()->ip);
    return 0;
}

void arp_announce(void)
{
    static const uint8_t zero[6] = {0,0,0,0,0,0};
    arp_send(1, zero, net_config()->ip, net_config()->ip); /* 免费 ARP */
}

void arp_receive(const uint8_t *pkt, uint32_t len)
{
    if (len < sizeof(struct arp_pkt)) return;
    const struct arp_pkt *p = (const struct arp_pkt *)pkt;
    if (ntohs(p->htype) != 1 || ntohs(p->ptype) != ETH_TYPE_IPV4 ||
        p->hlen != 6 || p->plen != 4) return;
    ipaddr_t spa = ntohl(p->spa), tpa = ntohl(p->tpa);
    const struct ai_net_config *c = net_config();
    if (spa && spa != c->ip) cache_put(spa, p->sha);   /* 顺带学习 */
    uint16_t oper = ntohs(p->oper);
    if (oper == 1 && tpa == c->ip) {
        arp_send(2, p->sha, spa, c->ip);               /* 应答我们的 IP */
    }
    ip_flush_pending();
}

void arp_tick(void)
{
    for (int i = 0; i < ARP_CACHE; ++i)
        if (cache[i].valid && ++cache[i].age > ARP_TTL) cache[i].valid = 0;
}

void arp_print_cache(void)
{
    console_puts("arp cache:");
    for (int i = 0; i < ARP_CACHE; ++i) {
        if (!cache[i].valid) continue;
        char b[16];
        console_puts(" ");
        console_puts(ip_ntoa(cache[i].ip, b));
    }
    console_puts("\n");
}
