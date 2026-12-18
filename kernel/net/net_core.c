/* ==========================================================================
 * AI OS 网络栈装配层：初始化顺序、主循环收包、定时器驱动、启动自检
 * ========================================================================== */
#include <stdint.h>
#include <ai/net.h>
#include <ai/wifi.h>
#include "netdev.h"
#include "../pmm.h"
#include "../irq.h"
#include "../console.h"
#include "../fb.h"

static struct ai_net_config g_cfg;
static int g_ready;

/* 默认适配 QEMU -netdev user：10.0.2.15/24，网关 10.0.2.2，DNS 10.0.2.3 */
static const struct ai_net_config default_cfg = {
    .ip      = AI_IP(10,0,2,15),
    .netmask = AI_IP(255,255,255,0),
    .gateway = AI_IP(10,0,2,2),
    .dns     = AI_IP(10,0,2,3),
    .dhcp    = 0,
};

/* 各层 tick */
void arp_tick(void);
void ip_tick(void);
void tcp_tick(void);
void dns_tick(void);
void dhcp_tick(void);
/* 各层入口 */
void eth_receive(const uint8_t *frame, uint32_t len);
void arp_announce(void);
void arp_print_cache(void);
void dns_print_cache(void);
int  rtl8139_init(void);
extern volatile int dhcp_done;
extern volatile uint32_t net_ping_replies;

const struct ai_net_config *net_config(void) { return &g_cfg; }
struct ai_net_config *net_config_writable(void) { return &g_cfg; }

const char *ip_ntoa(ipaddr_t ip, char buf[16])
{
    static char fallback[16];
    if (!buf) buf = fallback;
    /* 手写十进制：避免依赖 libc */
    char *p = buf;
    for (int shift = 24; shift >= 0; shift -= 8) {
        unsigned v = (ip >> shift) & 0xff;
        unsigned d = 0;
        if (v >= 100) { *p++ = (char)('0' + v / 100); v %= 100; d = 1; }
        if (v >= 10 || d)  { *p++ = (char)('0' + v / 10); v %= 10; }
        *p++ = (char)('0' + v);
        if (shift) *p++ = '.';
    }
    *p = 0;
    return buf;
}

static void net_print_serial(void)
{
    char b[16];
    console_puts("net: ip=");
    console_puts(ip_ntoa(g_cfg.ip, b));
    console_puts(" mask=");
    console_puts(ip_ntoa(g_cfg.netmask, b));
    console_puts(" gw=");
    console_puts(ip_ntoa(g_cfg.gateway, b));
    console_puts(" dns=");
    console_puts(ip_ntoa(g_cfg.dns, b));
    console_puts("\nnet: stack = eth/arp/ipv4/icmp/udp/tcp/dns/dhcp\n");
}

void net_print_config(void)
{
    net_print_serial();
    if (fb_ready()) {
        char b[16];
        fb_set_fg(0x00a0e8ffu);
        fb_puts("网络协议栈 : 以太网 ARP IPv4 ICMP UDP TCP DNS DHCP\n");
        fb_set_fg(0x00f0f0f0u);
        fb_puts("本机地址 : "); fb_puts(ip_ntoa(g_cfg.ip, b));
        fb_puts("  网关 : "); fb_puts(ip_ntoa(g_cfg.gateway, b));
        fb_puts("\n域名服务 : "); fb_puts(ip_ntoa(g_cfg.dns, b));
        fb_puts("\n");
    }
}

static uint32_t selftest_tick;
static void net_selftest(void)
{
    ++selftest_tick;
    if (selftest_tick == 20) {          /* 0.2s：等网卡/中断稳定 */
        arp_announce();
        icmp_ping(g_cfg.gateway, 0x4149, 1);
        dns_resolve_async("example.com", g_cfg.dns);
        tcp_listen(8080, (tcp_data_cb_t)0);
        console_puts("net: selftest started (ARP/ICMP/DNS/TCP listen)\n");
    }
    if (selftest_tick == 300) {         /* 3s：打印一次运行统计 */
        arp_print_cache();
        dns_print_cache();
        console_puts("net: ping replies=");
        console_put_u64((uint64_t)net_ping_replies);
        console_puts(" rx=");
        console_put_u64((uint64_t)(g_netdev ? g_netdev->rx_packets : 0));
        console_puts(" tx=");
        console_put_u64((uint64_t)(g_netdev ? g_netdev->tx_packets : 0));
        console_puts("\n");
    }
    if (selftest_tick == 600) {         /* 6s：再 ping 一次 */
        icmp_ping(g_cfg.gateway, 0x4149, 2);
        selftest_tick = 300;
    }
}

void net_tick(void)
{
    extern void wifi_tick(void);
    wifi_tick();
    arp_tick();
    ip_tick();
    tcp_tick();
    dns_tick();
    dhcp_tick();
    net_selftest();
}

void net_poll(void)
{
    wifi_poll();
    if (!g_netdev) return;
    g_netdev->poll(g_netdev);
    static uint8_t frame[14 + AI_ETH_MTU];
    for (int budget = 0; budget < 32; ++budget) {
        uint32_t n = g_netdev->recv(g_netdev, frame, sizeof(frame));
        if (!n) break;
        eth_receive(frame, n);
    }
}

int net_ready(void) { return g_ready && g_cfg.ip != 0; }

extern void dhcp_stop(void);
int net_reconfigure(const struct ai_net_config *cfg)
{
    if (!cfg) return -1;
    g_cfg.ip      = cfg->ip;
    g_cfg.netmask = cfg->netmask;
    g_cfg.gateway = cfg->gateway;
    g_cfg.dns     = cfg->dns;
    g_cfg.dhcp    = cfg->dhcp;
    if (g_cfg.dhcp) {
        g_cfg.ip = 0;                 /* 等待 DHCP ACK 覆盖 */
        dhcp_start();
        console_puts("net: DHCP enabled, waiting for lease\n");
    } else {
        dhcp_stop();
        char b[16];
        console_puts("net: static ip=");
        console_puts(ip_ntoa(g_cfg.ip, b));
        console_puts("\n");
    }
    return 0;
}

int net_init(const struct ai_boot_info *bi, const struct ai_net_config *cfg)
{
    g_cfg = cfg ? *cfg : default_cfg;
    pmm_init(bi);
    irq_init();                 /* 先装 IDT 与 PIC，驱动注册 IRQ 才不会被覆盖 */
    if (rtl8139_init() != 0) {
        console_puts("net: NIC init failed, network disabled\n");
        return -1;
    }
    for (int i = 0; i < 6; ++i) g_cfg.mac[i] = g_netdev->mac[i];

    pit_init(100);
    irq_tick_hook(net_tick);

    if (g_cfg.dhcp) {
        g_cfg.ip = 0;                 /* 由 ACK 覆盖 */
        dhcp_start();
    }
    wifi_init();
    g_ready = 1;
    irq_enable();
    net_print_config();
    wifi_selftest();
    return 0;
}
