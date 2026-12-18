#ifndef AI_WIFI_H
#define AI_WIFI_H

/* ==========================================================================
 * AI OS 802.11 无线网络接口
 *   wifi_scan() -> wifi_scan_results() -> wifi_connect(ssid, psk)
 *   状态机覆盖：Probe/Beacon 扫描、Open System 认证、关联、
 *              WPA2-PSK 四次握手(EAPOL-Key)、AES-CCMP 数据收发
 * ========================================================================== */
#include <stdint.h>

#define WIFI_SSID_MAX 33
#define WIFI_BSS_MAX  16
#define WIFI_SEC_OPEN 0
#define WIFI_SEC_WPA2_PSK 1
#define WIFI_SEC_WPA3_SAE 2

#define WIFI_ST_DOWN        0
#define WIFI_ST_SCANNING    1
#define WIFI_ST_AUTH        2
#define WIFI_ST_ASSOC       3
#define WIFI_ST_HANDSHAKE   4
#define WIFI_ST_UP          5

struct ai_wifi_bss {
    uint8_t bssid[6];
    char    ssid[WIFI_SSID_MAX];
    int     channel;
    int     rssi;               /* dBm */
    int     security;           /* WIFI_SEC_* */
    int     cipher;             /* 0 = TKIP/CCMP 混合, 1 = CCMP */
    int     age;
};

int  wifi_init(void);
int  wifi_scan(void);
int  wifi_scan_results(struct ai_wifi_bss *out, int max);
int  wifi_connect(const char *ssid, const char *psk);
int  wifi_disconnect(void);
int  wifi_status(void);
void wifi_poll(void);
void wifi_print_status(void);
void wifi_print_networks(void);
int  wifi_selftest(void);       /* 回环模拟设备跑完整握手+CCMP 自检 */
int  wifi_link_up(void);       /* 1 = 已关联并可用 */
int  wifi_send_ip(const void *ip_pkt, uint32_t len);  /* CCMP 封装后发无线数据帧 */

#endif
