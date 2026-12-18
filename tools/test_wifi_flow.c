/* AI OS WiFi 状态机 host 集成测试（make test-wifi-flow）
 * 直接编译内核的 wifi_core.c / wifi_sim.c / ieee80211.c / crypto.c，
 * 用桩替代硬件与控制台，跑完整的：
 *   扫描 -> Open System 认证 -> 关联 -> WPA2-PSK 四次握手 -> CCMP 数据面
 * 这样即便没有 QEMU，也能验证真实内核协议代码。
 */
#include <stdio.h>
#include <stdint.h>
#include <ai/wifi.h>
#include <ai/net.h>
#include "../kernel/net/wifi_dev.h"
#include "../kernel/net/crypto.h"

/* ---- 桩 ---- */
static struct ai_net_config cfg = {
    .ip      = AI_IP(10,0,2,15),
    .netmask = AI_IP(255,255,255,0),
    .gateway = AI_IP(10,0,2,2),
    .dns     = AI_IP(10,0,2,3),
};
const struct ai_net_config *net_config(void) { return &cfg; }
static uint64_t ticks;
uint64_t irq_ticks(void) { return ++ticks; }
static int ip_injected, ping_sent;
void ip_receive(const uint8_t *pkt, uint32_t len) { (void)pkt; (void)len; ++ip_injected; }
int icmp_ping(ipaddr_t dst, uint16_t id, uint16_t seq)
{
    (void)dst; (void)id; (void)seq; ++ping_sent;
    /* 模拟内核链路：ip_send -> eth_send -> wifi_send_ip */
    static uint8_t ip[28] = {
        0x45,0x00, 0x00,0x1c, 0x00,0x02, 0x00,0x00, 0x40,0x01, 0,0,
        10,0,2,15, 10,0,2,2, 8,0, 0,0, 0x41,0x49, 0x00,0x02
    };
    return wifi_send_ip(ip, sizeof(ip));
}
void console_puts(const char *s) { fputs(s, stdout); }
void console_putc(char c) { fputc(c, stdout); }
void console_put_hex(uint64_t v) { printf("0x%llx", (unsigned long long)v); }
void console_put_u64(uint64_t v) { printf("%llu", (unsigned long long)v); }
struct pci_dev { int dummy; };
int pci_scan(int (*cb)(struct pci_dev *, void *), void *ctx)
{ (void)cb; (void)ctx; return 0; }

int main(void)
{
    int fail = 0;
    if (wifi_init() != 0) { puts("FAIL: wifi_init"); return 1; }
    if (wifi_scan() != 0) { puts("FAIL: wifi_scan"); return 1; }
    for (int i = 0; i < 6; ++i) wifi_poll();
    struct ai_wifi_bss nets[16];
    int n = wifi_scan_results(nets, 16);
    printf("\n== scan results: %d ==\n", n);
    if (n != 3) { puts("FAIL: expected 3 BSS"); ++fail; }
    int has_wpa2 = 0;
    for (int i = 0; i < n; ++i)
        if (nets[i].security == WIFI_SEC_WPA2_PSK &&
            nets[i].channel == 6) has_wpa2 = 1;
    printf("CHECK scan: 3 BSS with WPA2 ch6 ... %s\n", (n == 3 && has_wpa2) ? "ok" : "FAIL");
    if (!has_wpa2) ++fail;

    int r = wifi_connect("AIOS-WPA2", "aios123456");
    printf("CHECK connect returned 0 ... %s\n", r ? "FAIL" : "ok");
    if (r) ++fail;
    for (int i = 0; i < 12; ++i) wifi_poll();
    printf("CHECK state == UP ... %s (%d)\n",
           wifi_status() == WIFI_ST_UP ? "ok" : "FAIL", wifi_status());
    if (wifi_status() != WIFI_ST_UP) ++fail;
    printf("CHECK link_up ... %s\n", wifi_link_up() ? "ok" : "FAIL");
    if (!wifi_link_up()) ++fail;

    /* 数据面：构造一个最小 IPv4 包，经 CCMP 加密 -> AP 解密 -> ip_receive */
    static uint8_t ip[28] = {
        0x45,0x00, 0x00,0x1c, 0x00,0x01, 0x00,0x00, 0x40,0x01, 0,0,
        10,0,2,15, 10,0,2,2,
        8,0, 0,0, 0x41,0x49, 0x00,0x01
    };
    int before = ip_injected;
    int sr = wifi_send_ip(ip, sizeof(ip));
    for (int i = 0; i < 4; ++i) wifi_poll();
    printf("CHECK CCMP send ... %s\n", sr == 0 ? "ok" : "FAIL");
    printf("CHECK CCMP decrypt+inject ... %s (%d)\n",
           ip_injected > before ? "ok" : "FAIL", ip_injected - before);
    if (sr || ip_injected <= before) ++fail;

    wifi_print_status();
    wifi_print_networks();
    int sr2 = wifi_selftest();
    printf("CHECK wifi_selftest ... %s\n", sr2 == 0 ? "ok" : "FAIL");
    if (sr2) ++fail;

    wifi_disconnect();
    printf("CHECK disconnect ... %s\n", wifi_status() == WIFI_ST_DOWN ? "ok" : "FAIL");
    if (wifi_status() != WIFI_ST_DOWN) ++fail;

    printf("\n%s (%d failure(s))\n", fail ? "TESTS FAILED" : "ALL TESTS PASSED", fail);
    return fail ? 1 : 0;
}
