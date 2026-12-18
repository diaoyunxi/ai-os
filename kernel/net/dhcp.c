/* RFC 2131 DHCP 客户端：DISCOVER -> OFFER -> REQUEST -> ACK，
   解析 option 1(掩码)/3(网关)/6(DNS)/53(消息类型)/54(服务器ID)。 */
#include <stdint.h>
#include <ai/net.h>
#include "checksum.h"
#include "../console.h"

#define DHCP_SERVER_PORT 67
#define DHCP_CLIENT_PORT 68
#define DHCP_MAGIC 0x63825363u
#define DHCP_TIMEOUT 300

enum { DHCP_DISCOVER = 1, DHCP_OFFER = 2, DHCP_REQUEST = 3, DHCP_ACK = 5 };

struct bootp {
    uint8_t  op, htype, hlen, hops;
    uint32_t xid;
    uint16_t secs, flags;
    uint32_t ciaddr, yiaddr, siaddr, giaddr;
    uint8_t  chaddr[16];
    uint8_t  sname[64], file[128];
    uint32_t magic;
    uint8_t  options[];
} __attribute__((packed));

volatile int dhcp_done;
static uint32_t xid = 0x41494f53u;
static ipaddr_t offered_ip, server_id;
static int state;               /* 0 idle, 1 selecting, 2 requesting */
static uint32_t age;

extern const char *ip_ntoa(ipaddr_t ip, char buf[16]);

/* 配置是可写的：DHCP 成功后覆盖静态值 */
struct ai_net_config *net_config_writable(void);

static void option_u8(uint8_t *o, uint32_t *n, uint8_t code, uint8_t v)
{ o[(*n)++] = code; o[(*n)++] = 1; o[(*n)++] = v; }

static void send_dhcp(uint8_t msgtype, ipaddr_t requested, ipaddr_t sid)
{
    static uint8_t buf[600];
    struct bootp *b = (struct bootp *)buf;
    for (uint32_t i = 0; i < sizeof(*b); ++i) buf[i] = 0;
    b->op = 1; b->htype = 1; b->hlen = 6;
    b->xid = htonl(xid);
    b->magic = htonl(DHCP_MAGIC);
    extern const struct ai_net_config *net_config(void);
    for (int i = 0; i < 6; ++i) b->chaddr[i] = net_config()->mac[i];
    uint32_t n = sizeof(*b);
    option_u8(buf, &n, 53, msgtype);
    if (requested) {
        buf[n++] = 50; buf[n++] = 4;
        uint32_t v = htonl(requested);
        for (int i = 0; i < 4; ++i) buf[n++] = (uint8_t)(v >> (8 * i));
    }
    if (sid) {
        buf[n++] = 54; buf[n++] = 4;
        uint32_t v = htonl(sid);
        for (int i = 0; i < 4; ++i) buf[n++] = (uint8_t)(v >> (8 * i));
    }
    buf[n++] = 55; buf[n++] = 3; buf[n++] = 1; buf[n++] = 3; buf[n++] = 6;
    buf[n++] = 12; buf[n++] = 4; buf[n++] = 'A'; buf[n++] = 'I'; buf[n++] = 'O'; buf[n++] = 'S';
    buf[n++] = 255;
    if (n < 300) { for (uint32_t i = n; i < 300; ++i) buf[i] = 0; n = 300; }
    udp_send(0xffffffffu, DHCP_SERVER_PORT, DHCP_CLIENT_PORT, buf, n);
}

static void dhcp_callback(ipaddr_t src, uint16_t sport,
                          const uint8_t *data, uint32_t len)
{
    (void)src; (void)sport;
    if (len < sizeof(struct bootp)) return;
    const struct bootp *b = (const struct bootp *)data;
    if (b->op != 2 || ntohl(b->xid) != xid || ntohl(b->magic) != DHCP_MAGIC) return;
    const struct ai_net_config *c = net_config();
    int mac_ok = 1;
    for (int i = 0; i < 6; ++i) if (b->chaddr[i] != c->mac[i]) mac_ok = 0;
    if (!mac_ok) return;

    const uint8_t *o = data + sizeof(*b);
    uint32_t n = len - sizeof(*b);
    uint8_t type = 0;
    ipaddr_t mask = 0, router = 0, dns = 0, sid = 0;
    for (uint32_t i = 0; i < n; ) {
        uint8_t code = o[i++];
        if (code == 255) break;
        if (code == 0) continue;
        if (i >= n) break;
        uint8_t l = o[i++];
        if (i + l > n) break;
        const uint8_t *v = o + i;
        switch (code) {
        case 53: if (l >= 1) type = v[0]; break;
        case 1:  if (l >= 4) mask = AI_IP(v[0],v[1],v[2],v[3]); break;
        case 3:  if (l >= 4) router = AI_IP(v[0],v[1],v[2],v[3]); break;
        case 6:  if (l >= 4) dns = AI_IP(v[0],v[1],v[2],v[3]); break;
        case 54: if (l >= 4) sid = AI_IP(v[0],v[1],v[2],v[3]); break;
        default: break;
        }
        i += l;
    }
    ipaddr_t yiaddr = ntohl(b->yiaddr);
    char buf[16];
    if (type == DHCP_OFFER && state == 1) {
        offered_ip = yiaddr;
        server_id = sid ? sid : src;
        state = 2;
        console_puts("dhcp: OFFER ");
        console_puts(ip_ntoa(offered_ip, buf));
        console_puts("\n");
        send_dhcp(DHCP_REQUEST, offered_ip, server_id);
        age = 0;
    } else if (type == DHCP_ACK && state == 2) {
        struct ai_net_config *w = net_config_writable();
        w->ip = yiaddr ? yiaddr : offered_ip;
        if (mask)   w->netmask = mask;
        if (router) w->gateway = router;
        if (dns)    w->dns = dns;
        state = 0;
        dhcp_done = 1;
        console_puts("dhcp: ACK ip=");
        console_puts(ip_ntoa(w->ip, buf));
        console_puts(" gw=");
        console_puts(ip_ntoa(w->gateway, buf));
        console_puts(" dns=");
        console_puts(ip_ntoa(w->dns, buf));
        console_puts("\n");
        udp_unbind(DHCP_CLIENT_PORT);
        extern void arp_announce(void);
        arp_announce();
    }
}

int dhcp_start(void)
{
    if (udp_bind(DHCP_CLIENT_PORT, dhcp_callback) != 0) return -1;
    state = 1;
    age = 0;
    dhcp_done = 0;
    send_dhcp(DHCP_DISCOVER, 0, 0);
    console_puts("dhcp: DISCOVER sent\n");
    return 0;
}

void dhcp_stop(void)
{
    state = 0;
    age = 0;
    udp_unbind(DHCP_CLIENT_PORT);
}

void dhcp_tick(void)
{
    if (!state) return;
    if (++age > DHCP_TIMEOUT) {
        if (age > DHCP_TIMEOUT * 4) { state = 0; console_puts("dhcp: timeout\n"); return; }
        send_dhcp(state == 1 ? DHCP_DISCOVER : DHCP_REQUEST, offered_ip, server_id);
        age = 0;
    }
}
