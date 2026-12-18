#ifndef AI_NET_H
#define AI_NET_H

/* ==========================================================================
 * AI OS 底层网络协议栈公共接口
 * 分层：RTL8139(netdev) -> Ethernet II -> ARP/IPv4 -> ICMP/UDP/TCP -> DNS/DHCP
 * 单线程协作式：中断只置标志，net_poll() 在主循环收包，net_tick() 由 PIT 驱动。
 * ========================================================================== */
#include <stdint.h>
#include <ai/boot_info.h>

typedef uint32_t ipaddr_t;      /* 主机序，如 0x0A00020F = 10.0.2.15 */
#define AI_IP(a,b,c,d) ((ipaddr_t)(((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | \
                                   ((uint32_t)(c) << 8)  | (uint32_t)(d)))
#define AI_MAC_LEN      6
#define AI_ETH_MTU      1500
#define AI_IP_PROTO_ICMP 1
#define AI_IP_PROTO_TCP  6
#define AI_IP_PROTO_UDP  17

struct ai_net_config {
    ipaddr_t ip, netmask, gateway, dns;
    uint8_t  mac[AI_MAC_LEN];
    int      dhcp;              /* 1 = 用 DHCP 覆盖静态配置 */
};

/* ---- 初始化与主循环 ---- */
int         net_init(const struct ai_boot_info *bi,
                     const struct ai_net_config *cfg);
void        net_poll(void);       /* 驱动收包 + 协议分派 */
void        net_tick(void);       /* 每 10ms：ARP/DNS/TCP/重传定时器 */
int         net_ready(void);
const struct ai_net_config *net_config(void);
void        net_print_config(void);
const char *ip_ntoa(ipaddr_t ip, char buf[16]);

/* ---- 以太网 / ARP ---- */
#define ETH_TYPE_IPV4 0x0800u
#define ETH_TYPE_ARP  0x0806u
int  eth_send(const uint8_t dst[6], uint16_t type, const void *pkt, uint32_t len);
int  arp_resolve(ipaddr_t ip, uint8_t mac_out[6]);   /* 1=命中 0=已发请求 */
void arp_announce(void);

/* ---- IPv4 / ICMP ---- */
int  ip_send(ipaddr_t dst, uint8_t proto, const void *pkt, uint32_t len);
int  icmp_ping(ipaddr_t dst, uint16_t id, uint16_t seq);
extern volatile uint32_t net_ping_replies;

/* ---- UDP ---- */
typedef void (*udp_cb_t)(ipaddr_t src, uint16_t sport,
                         const uint8_t *data, uint32_t len);
int  udp_bind(uint16_t port, udp_cb_t cb);
void udp_unbind(uint16_t port);
int  udp_send(ipaddr_t dst, uint16_t dport, uint16_t sport,
              const void *data, uint32_t len);

/* ---- TCP ---- */
struct ai_tcp_conn;
typedef void (*tcp_data_cb_t)(struct ai_tcp_conn *c,
                              const uint8_t *data, uint32_t len);
struct ai_tcp_conn *tcp_connect(ipaddr_t dst, uint16_t dport,
                                uint16_t sport, tcp_data_cb_t cb);
int  tcp_listen(uint16_t port, tcp_data_cb_t cb);
int  tcp_send(struct ai_tcp_conn *c, const void *data, uint32_t len);
int  tcp_close(struct ai_tcp_conn *c);
int  tcp_established(const struct ai_tcp_conn *c);

/* ---- DNS ---- */
int      dns_resolve_async(const char *name, ipaddr_t server);
ipaddr_t dns_result(const char *name);      /* 0 = 尚未解析出 */
void     dns_print_cache(void);

/* ---- DHCP（可选，覆盖静态 IP） ---- */
int  dhcp_start(void);
extern volatile int dhcp_done;

#endif /* AI_NET_H */
