/* Ethernet II 帧的收发与协议分派 */
#include <stdint.h>
#include <ai/net.h>
#include <ai/wifi.h>
#include "netdev.h"
#include "checksum.h"

struct eth_hdr {
    uint8_t  dst[6], src[6];
    uint16_t type;
} __attribute__((packed));

void eth_receive(const uint8_t *frame, uint32_t len);
void arp_receive(const uint8_t *pkt, uint32_t len);
void ip_receive(const uint8_t *pkt, uint32_t len);
extern const struct ai_net_config *net_config(void);

int eth_send(const uint8_t dst[6], uint16_t type, const void *pkt, uint32_t len)
{
    if (!g_netdev || len > AI_ETH_MTU) return -1;
    /* WiFi 链路就绪时，IPv4 包改由 802.11 CCMP 数据帧承载 */
    if (type == ETH_TYPE_IPV4 && wifi_link_up())
        return wifi_send_ip(pkt, len);
    static uint8_t buf[14 + AI_ETH_MTU];
    struct eth_hdr *h = (struct eth_hdr *)buf;
    for (int i = 0; i < 6; ++i) { h->dst[i] = dst[i]; h->src[i] = net_config()->mac[i]; }
    h->type = htons(type);
    const uint8_t *p = pkt;
    for (uint32_t i = 0; i < len; ++i) buf[14 + i] = p[i];
    uint32_t n = len + 14;
    if (n < 60) { for (uint32_t i = n; i < 60; ++i) buf[i] = 0; n = 60; }
    return g_netdev->send(g_netdev, buf, n);
}

void eth_receive(const uint8_t *frame, uint32_t len)
{
    if (len < 14) return;
    const struct eth_hdr *h = (const struct eth_hdr *)frame;
    uint16_t type = ntohs(h->type);
    uint32_t plen = len - 14;
    switch (type) {
    case ETH_TYPE_ARP:  arp_receive(frame + 14, plen); break;
    case ETH_TYPE_IPV4: ip_receive(frame + 14, plen);  break;
    default: break;
    }
}
