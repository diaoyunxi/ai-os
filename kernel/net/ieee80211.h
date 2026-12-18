#ifndef AI_KERNEL_IEEE80211_H
#define AI_KERNEL_IEEE80211_H
#include <stdint.h>
#include <ai/wifi.h>

/* 802.11 MAC 帧头（3 地址，管理/非 QoS 数据帧） */
struct ieee80211_hdr {
    uint16_t fc;
    uint16_t dur;
    uint8_t  a1[6], a2[6], a3[6];
    uint16_t sc;
} __attribute__((packed));   /* 24 字节 */

#define FC_TYPE_MGMT   0x0000u
#define FC_TYPE_CTL    0x0004u
#define FC_TYPE_DATA   0x0008u
#define FC_PROTECTED   0x4000u
#define FC_TODS        0x0100u
#define FC_FROMDS      0x0200u

#define ST_ASSOC_REQ   0
#define ST_ASSOC_RESP  1
#define ST_PROBE_REQ   4
#define ST_PROBE_RESP  5
#define ST_BEACON      8
#define ST_AUTH        11
#define ST_DEAUTH      12

#define IE_SSID        0
#define IE_RATES       1
#define IE_CHANNEL     3
#define IE_RSN         48
#define IE_EXT_RATES   50

/* EAPOL-Key(802.1X-2004) 固定部分 95 字节 */
struct eapol_key {
    uint8_t  version, type;
    uint16_t length;
    uint8_t  descriptor;
    uint16_t key_info, key_length;
    uint32_t replay;             /* 网络序 */
    uint8_t  nonce[32], iv[16], rsc[8], reserved[8], mic[16];
    uint16_t key_data_len;       /* 网络序 */
    uint8_t  key_data[];
} __attribute__((packed));

#define KI_VER_RSN      0x0002u
#define KI_MIC          0x0008u
#define KI_SECURE       0x0100u
#define KI_ACK          0x0200u
#define KI_INSTALL      0x0400u
#define KI_PAIRWISE     0x0800u
#define KI_ENC_DATA     0x2000u

#define EAPOL_HDR   95
#define ETH_ALEN    6
#define LLC_SNAP_IP  "\xaa\xaa\x03\x00\x00\x00\x08\x00"
#define LLC_SNAP_1X  "\xaa\xaa\x03\x00\x00\x00\x88\x8e"

/* 帧构造 */
uint32_t wifi_build_probe_req(uint8_t *buf, uint32_t cap, const uint8_t sa[6]);
uint32_t wifi_build_auth(uint8_t *buf, uint32_t cap, const uint8_t sa[6],
                         const uint8_t bssid[6], uint16_t seq);
uint32_t wifi_build_assoc_req(uint8_t *buf, uint32_t cap, const uint8_t sa[6],
                              const uint8_t bssid[6], const char *ssid, int rsn);
uint32_t wifi_build_eapol_m2(uint8_t *buf, uint32_t cap,
                             const uint8_t sa[6], const uint8_t bssid[6],
                             const uint8_t snonce[32], const uint8_t kck[16],
                             const uint8_t *rsn_ie, uint32_t rsn_len,
                             uint32_t replay);
uint32_t wifi_build_eapol_m4(uint8_t *buf, uint32_t cap,
                             const uint8_t sa[6], const uint8_t bssid[6],
                             const uint8_t kck[16], uint32_t replay);

/* IE 解析：返回 1 找到 */
int wifi_parse_beacon(const uint8_t *frame, uint32_t len, struct ai_wifi_bss *out,
                      uint8_t rsn_ie_out[64], uint32_t *rsn_len);
int wifi_eapol_mic_ok(const uint8_t *eapol, uint32_t len, const uint8_t kck[16]);
void wifi_ptk(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6],
              const uint8_t anonce[32], const uint8_t snonce[32], uint8_t ptk[64]);
void wifi_ccmp_nonce(const uint8_t *pn_le, const uint8_t a2[6], uint8_t nonce[13]);
uint32_t wifi_ccmp_aad(uint16_t fc, const uint8_t *hdr, uint8_t aad[32]);

#endif
