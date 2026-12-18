/* ==========================================================================
 * AI OS WiFi 回环模拟设备（虚拟 AP）
 *
 * QEMU / OVMF 没有 802.11 射频设备可模拟，本文件实现一个协议级虚拟 AP，
 * 让扫描、认证、关联、WPA2-PSK 四次握手、AES-CCMP 数据面全部可在真实
 * 内核内跑通并验证。真实硬件驱动只需实现 wifi_dev.h 的同一组 ops。
 *
 * 三个 BSS：AIOS-OPEN(开放) / AIOS-WPA2(CCMP) / AIOS-NET(CCMP)
 * ========================================================================== */
#include <stdint.h>
#include <ai/wifi.h>
#include <ai/net.h>
#include "wifi_dev.h"
#include "ieee80211.h"
#include "crypto.h"
#include "checksum.h"
#include "pci.h"
#include "../console.h"

struct sim_bss {
    uint8_t bssid[6];
    char    ssid[WIFI_SSID_MAX];
    int     channel, rssi, security;
};

static const struct sim_bss bss_table[] = {
    {{0x00,0x16,0x01,0x41,0x49,0x01}, "AIOS-OPEN",  1, -45, WIFI_SEC_OPEN},
    {{0x00,0x16,0x01,0x41,0x49,0x02}, "AIOS-WPA2",  6, -62, WIFI_SEC_WPA2_PSK},
    {{0x00,0x16,0x01,0x41,0x49,0x03}, "AIOS-NET",  11, -71, WIFI_SEC_WPA2_PSK},
};
#define NBSS (sizeof(bss_table) / sizeof(bss_table[0]))

#define RX_SLOTS 8
#define RX_CAP   1600
struct sim_priv {
    uint8_t  rxbuf[RX_SLOTS][RX_CAP];
    uint32_t rxlen[RX_SLOTS];
    unsigned head, tail;
    uint8_t  sta[6];
    uint8_t  anonce[32], snonce[32], gtk[16], ptk[64], pmk[32];
    uint8_t  psk[64];
    int      cur_bss;
    int      auth_done, assoc_done, handshake;
    uint32_t replay;
    int      channel;
};

static struct wifi_dev sim_dev;
static struct sim_priv sim;
static char hw_name[64] = "not present";

extern void ip_receive(const uint8_t *pkt, uint32_t len);

static void cp(void *d, const void *s, uint32_t n)
{ uint8_t *a = d; const uint8_t *b = s; for (uint32_t i = 0; i < n; ++i) a[i] = b[i]; }
static void z(void *p, uint32_t n)
{ uint8_t *b = p; for (uint32_t i = 0; i < n; ++i) b[i] = 0; }
static int eq(const char *a, const char *b)
{ while (*a && *b) { if (*a != *b) return 0; ++a; ++b; } return *a == *b; }

static int rx_push(const uint8_t *frame, uint32_t len)
{
    if (len > RX_CAP) return -1;
    unsigned n = (sim.head + 1) % RX_SLOTS;
    if (n == sim.tail) return -1;
    cp(sim.rxbuf[sim.head], frame, len);
    sim.rxlen[sim.head] = len;
    sim.head = n;
    return 0;
}

static uint32_t mk_beacon(uint8_t *buf, const struct sim_bss *b, int probe)
{
    static const uint8_t bcast[6] = {0xff,0xff,0xff,0xff,0xff,0xff};
    struct ieee80211_hdr *h = (struct ieee80211_hdr *)buf;
    h->fc = (uint16_t)((probe ? ST_PROBE_RESP : ST_BEACON) << 4);
    h->dur = 0;
    cp(h->a1, sim.sta, 6); cp(h->a2, b->bssid, 6); cp(h->a3, b->bssid, 6);
    h->sc = 0;
    uint32_t n = sizeof(*h);
    /* timestamp(8) + beacon interval(2) + capability(2) */
    for (int i = 0; i < 8; ++i) buf[n++] = 0;
    buf[n++] = 0x64; buf[n++] = 0x00;
    buf[n++] = 0x01; buf[n++] = 0x00;      /* ESS */
    uint32_t sl = 0; while (b->ssid[sl]) ++sl;
    buf[n++] = IE_SSID; buf[n++] = (uint8_t)sl;
    cp(buf + n, b->ssid, sl); n += sl;
    buf[n++] = IE_RATES; buf[n++] = 4;
    static const uint8_t rates[4] = {0x82,0x84,0x8b,0x96};
    cp(buf + n, rates, 4); n += 4;
    buf[n++] = IE_CHANNEL; buf[n++] = 1; buf[n++] = (uint8_t)b->channel;
    if (b->security == WIFI_SEC_WPA2_PSK) {
        uint8_t rsn[] = {48,20,1,0, 0,0x0f,0xac,4, 1,0, 0,0x0f,0xac,4,
                         1,0, 0,0x0f,0xac,2, 0,0};
        cp(buf + n, rsn, sizeof(rsn)); n += sizeof(rsn);
    }
    (void)bcast;
    return n;
}

static void mgmt_reply(uint8_t *buf, uint16_t subtype, const uint8_t *sa,
                       const uint8_t *bssid)
{
    struct ieee80211_hdr *h = (struct ieee80211_hdr *)buf;
    h->fc = (uint16_t)(subtype << 4); h->dur = 0;
    cp(h->a1, sa, 6); cp(h->a2, bssid, 6); cp(h->a3, bssid, 6); h->sc = 0;
}

static void send_msg1(const struct sim_bss *b)
{
    static uint8_t buf[512];
    uint32_t n = 0;
    struct ieee80211_hdr *h = (struct ieee80211_hdr *)buf;
    h->fc = FC_TYPE_DATA | FC_FROMDS; h->dur = 0;
    cp(h->a1, sim.sta, 6); cp(h->a2, b->bssid, 6); cp(h->a3, b->bssid, 6); h->sc = 0;
    n = sizeof(*h);
    cp(buf + n, LLC_SNAP_1X, 8); n += 8;
    struct eapol_key *k = (struct eapol_key *)(buf + n);
    z(k, EAPOL_HDR);
    k->version = 2; k->type = 3; k->length = 0; k->descriptor = 2;
    k->key_info = htons(KI_VER_RSN | KI_ACK | KI_PAIRWISE);
    k->key_length = htons(16);
    k->replay = htonl(sim.replay);
    cp(k->nonce, sim.anonce, 32);
    k->key_data_len = 0;
    rx_push(buf, n + EAPOL_HDR);
    console_puts("wifi/ap: EAPOL msg1 sent (ANonce)\n");
}

static void send_msg3(const struct sim_bss *b, const struct eapol_key *m2,
                      uint32_t m2len)
{
    /* 用 AP 侧 PMK + AA/SPA/ANonce/SNonce 推导 PTK 并验证 msg2 MIC */
    cp(sim.snonce, m2->nonce, 32);
    wifi_ptk(sim.pmk, b->bssid, sim.sta, sim.anonce, sim.snonce, sim.ptk);
    if (!wifi_eapol_mic_ok((const uint8_t *)m2, m2len, sim.ptk)) {
        console_puts("wifi/ap: msg2 MIC mismatch\n");
        return;
    }
    /* GTK KDE 用 KEK 做 RFC3394 wrap */
    uint8_t kde[24] = {0xdd,0x16,0x00,0x0f,0xac,0x01,0x00};
    cp(kde + 7, sim.gtk, 16);
    uint8_t wrapped[32];
    int wl = aes_key_wrap(sim.ptk + 16, kde, 24, wrapped);
    if (wl <= 0) return;

    static uint8_t buf[512];
    struct ieee80211_hdr *h = (struct ieee80211_hdr *)buf;
    h->fc = FC_TYPE_DATA | FC_FROMDS; h->dur = 0;
    cp(h->a1, sim.sta, 6); cp(h->a2, b->bssid, 6); cp(h->a3, b->bssid, 6); h->sc = 0;
    uint32_t n = sizeof(*h);
    cp(buf + n, LLC_SNAP_1X, 8); n += 8;
    struct eapol_key *k = (struct eapol_key *)(buf + n);
    z(k, EAPOL_HDR + wl);
    k->version = 2; k->type = 3; k->length = htons((uint16_t)wl); k->descriptor = 2;
    k->key_info = htons(KI_VER_RSN | KI_MIC | KI_ACK | KI_INSTALL |
                        KI_PAIRWISE | KI_SECURE | KI_ENC_DATA);
    k->key_length = htons(16);
    k->replay = htonl(sim.replay + 1);
    cp(k->nonce, sim.anonce, 32);
    k->key_data_len = htons((uint16_t)wl);
    cp(k->key_data, wrapped, wl);
    uint8_t mic[20];
    hmac_sha1(sim.ptk, 16, buf + n, EAPOL_HDR + wl, mic);
    cp(k->mic, mic, 16);
    rx_push(buf, n + EAPOL_HDR + wl);
    console_puts("wifi/ap: msg2 MIC ok, EAPOL msg3 (GTK) sent\n");
}

static void handle_data(const uint8_t *frame, uint32_t len, const struct sim_bss *b)
{
    const struct ieee80211_hdr *h = (const struct ieee80211_hdr *)frame;
    uint32_t off = sizeof(*h);

    if (h->fc & FC_PROTECTED) {
        /* 帧布局：802.11头 | CCMP头(8) | LLC/SNAP(8) | 密文+加密MIC(8) */
        if (len < off + 8 + 8 + 8) return;
        const uint8_t *pn = frame + off;
        off += 8;
        int is_ip = frame[off + 6] == 0x08 && frame[off + 7] == 0x00;
        off += 8;
        uint8_t nonce[13], aad[32];
        wifi_ccmp_nonce(pn, h->a2, nonce);
        uint32_t alen = wifi_ccmp_aad(h->fc, frame, aad);
        static uint8_t plain[1500];
        int n = ccmp_decrypt(sim.ptk + 32, nonce, aad, alen,
                             frame + off, len - off, plain);
        if (n <= 0) { console_puts("wifi/ap: CCMP MIC failed\n"); return; }
        if (is_ip) {
            console_puts("wifi/ap: CCMP frame decrypted, injecting ");
            console_put_u64((uint64_t)n);
            console_puts(" bytes into IPv4 stack\n");
            ip_receive(plain, (uint32_t)n);
        }
        return;
    }

    /* 四次握手阶段的 EAPOL 帧不加密 */
    if (len < off + 8 + EAPOL_HDR) return;
    int is_1x = frame[off + 6] == 0x88 && frame[off + 7] == 0x8e;
    off += 8;
    if (!is_1x) return;
    const struct eapol_key *k = (const struct eapol_key *)(frame + off);
    uint16_t ki = ntohs(k->key_info);
    uint32_t klen = len - off;
    if (ki & KI_ACK) return;              /* msg1/3 是 AP 发出的 */
    if ((ki & KI_SECURE) && !(ki & KI_INSTALL)) {
        console_puts("wifi/ap: EAPOL msg4 received, handshake complete\n");
        sim.handshake = 2;
    } else if (sim.handshake == 0) {
        sim.handshake = 1;
        send_msg3(b, k, klen);
    }
}

static int sim_tx(struct wifi_dev *d, const uint8_t *frame, uint32_t len)
{
    if (len < sizeof(struct ieee80211_hdr)) return -1;
    const struct ieee80211_hdr *h = (const struct ieee80211_hdr *)frame;
    uint16_t fc = h->fc;
    int type = (fc >> 2) & 3;
    int subtype = (fc >> 4) & 0xf;
    cp(sim.sta, h->a2, 6);
    d->tx_packets++;

    if (type == 0) {                   /* 管理帧 */
        if (subtype == ST_PROBE_REQ) {
            for (unsigned i = 0; i < NBSS; ++i) {
                static uint8_t buf[512];
                uint32_t n = mk_beacon(buf, &bss_table[i], 1);
                rx_push(buf, n);
            }
            console_puts("wifi/ap: probe response x3\n");
            return 0;
        }
        if (subtype == ST_AUTH) {
            static uint8_t buf[64];
            int bi = sim.cur_bss >= 0 ? sim.cur_bss : 0;
            mgmt_reply(buf, ST_AUTH, sim.sta, bss_table[bi].bssid);
            buf[24]=0; buf[25]=0; buf[26]=2; buf[27]=0; buf[28]=0; buf[29]=0;
            rx_push(buf, 30);
            console_puts("wifi/ap: authentication ok\n");
            return 0;
        }
        if (subtype == ST_ASSOC_REQ) {
            static uint8_t buf[64];
            int bi = sim.cur_bss >= 0 ? sim.cur_bss : 0;
            mgmt_reply(buf, ST_ASSOC_RESP, sim.sta, bss_table[bi].bssid);
            buf[24]=0x11; buf[25]=0; buf[26]=0; buf[27]=0; buf[28]=1; buf[29]=0;
            rx_push(buf, 30);
            console_puts("wifi/ap: association ok (AID 1)\n");
            if (bss_table[bi].security == WIFI_SEC_WPA2_PSK)
                send_msg1(&bss_table[bi]);
            return 0;
        }
        return 0;
    }
    if (type == 2) {                   /* 数据帧 */
        int b = sim.cur_bss >= 0 ? sim.cur_bss : 1;
        handle_data(frame, len, &bss_table[b]);
        return 0;
    }
    return 0;
}

static uint32_t sim_rx(struct wifi_dev *d, uint8_t *buf, uint32_t cap)
{
    if (sim.tail == sim.head) return 0;
    uint32_t n = sim.rxlen[sim.tail];
    if (n > cap) n = cap;
    cp(buf, sim.rxbuf[sim.tail], n);
    sim.tail = (sim.tail + 1) % RX_SLOTS;
    d->rx_packets++;
    return n;
}

static int sim_set_channel(struct wifi_dev *d, int ch)
{ (void)d; sim.channel = ch; return 0; }

static int pci_wifi_probe(struct pci_dev *d, void *ctx)
{
    int *n = ctx;
    if (d->class_code == 0x02 && d->subclass == 0x80) {
        ++*n;
        /* 记录厂商与设备号，供 wifi_print_status 显示 */
        console_puts("wifi: PCI 802.11 controller ");
        console_put_hex(d->vendor);
        console_puts(":");
        console_put_hex(d->device);
        console_puts("\n");
    }
    return 0;
}

int wifi_hw_probe(void)
{
    int n = 0;
    pci_scan(pci_wifi_probe, &n);
    const char *msg = n ? "PCI 802.11 (firmware driver pending)"
                        : "not present (loopback sim)";
    uint32_t i = 0;
    for (; msg[i] && i + 1 < sizeof(hw_name); ++i) hw_name[i] = msg[i];
    hw_name[i] = 0;
    return n;
}

const char *wifi_hw_name(void) { return hw_name; }

void wifi_sim_set_psk(const char *psk)
{
    /* 保存当前连接使用的 PSK，供状态显示 */
    uint32_t i = 0;
    for (; i + 1 < 64 && psk[i]; ++i) sim.psk[i] = (uint8_t)psk[i];
    sim.psk[i] = 0;
}

void wifi_sim_select(const char *ssid, const char *psk)
{
    sim.cur_bss = -1;
    for (unsigned i = 0; i < NBSS; ++i)
        if (eq(bss_table[i].ssid, ssid)) { sim.cur_bss = (int)i; break; }
    if (sim.cur_bss < 0) return;
    const struct sim_bss *b = &bss_table[sim.cur_bss];
    uint32_t pl = 0; while (psk[pl]) ++pl;
    uint32_t sl = 0; while (b->ssid[sl]) ++sl;
    pbkdf2_sha1((const uint8_t *)psk, pl, (const uint8_t *)b->ssid, sl,
                4096, sim.pmk, 32);
    for (int i = 0; i < 32; ++i) sim.anonce[i] = (uint8_t)(0xa0 + i * 7);
    for (int i = 0; i < 16; ++i) sim.gtk[i] = (uint8_t)(0x50 + i * 3);
    sim.replay = 1;
    sim.handshake = 0;
    sim.auth_done = sim.assoc_done = 0;
    (void)b;
}

int wifi_sim_bss_count(void) { return (int)NBSS; }

void wifi_sim_kick(void)
{
    if (sim.cur_bss >= 0 && bss_table[sim.cur_bss].security == WIFI_SEC_WPA2_PSK)
        send_msg1(&bss_table[sim.cur_bss]);
}

int wifi_sim_init(void)
{
    z(&sim, sizeof(sim));
    static const uint8_t sta[6] = {0x52,0x54,0x00,0x41,0x49,0x4f};
    cp(sim.sta, sta, 6);
    cp(sim_dev.mac, sta, 6);
    cp(sim_dev.name, "wifi-sim0", 10);
    sim_dev.tx = sim_tx;
    sim_dev.rx = sim_rx;
    sim_dev.set_channel = sim_set_channel;
    sim_dev.priv = &sim;
    g_wifi_dev = &sim_dev;
    return 0;
}
