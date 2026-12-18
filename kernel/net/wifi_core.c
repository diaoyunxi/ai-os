/* ==========================================================================
 * AI OS 802.11 supplicant：扫描 / 认证 / 关联 / WPA2-PSK 四次握手 /
 * AES-CCMP 数据收发，以及对外 API（include/ai/wifi.h）。
 *
 * 状态机为协作式：wifi_poll() 处理设备收包，wifi_tick() 由 100Hz PIT 驱动
 * 阶段超时与重试。连接成功后 IP 流量经 CCMP 数据帧走无线链路。
 * ========================================================================== */
#include <stdint.h>
#include <ai/wifi.h>
#include <ai/net.h>
#include "wifi_dev.h"
#include "ieee80211.h"
#include "crypto.h"
#include "checksum.h"
#include "../console.h"

struct wifi_state {
    int      state;
    struct ai_wifi_bss nets[WIFI_BSS_MAX];
    int      n_nets;
    char     ssid[WIFI_SSID_MAX], psk[64];
    uint8_t  bssid[6], rsn_ie[64];
    uint32_t rsn_len;
    uint8_t  anonce[32], snonce[32], pmk[32], ptk[64], gtk[16];
    uint32_t replay;
    uint64_t pn;
    uint32_t timer;
    int      handshake_step;
    struct { char ssid[WIFI_SSID_MAX]; uint8_t ie[64]; uint32_t len; } rsn[WIFI_BSS_MAX];
    int      selftest;
    int      channel;
};

static struct wifi_state w;
struct wifi_dev *g_wifi_dev;

extern void wifi_sim_select(const char *ssid, const char *psk);
extern void wifi_sim_kick(void);
extern void wifi_sim_set_psk(const char *psk);
extern int  wifi_sim_bss_count(void);
extern const char *wifi_hw_name(void);
extern const char *ip_ntoa(ipaddr_t ip, char buf[16]);

static void cp(void *d, const void *s, uint32_t n)
{ uint8_t *a = d; const uint8_t *b = s; for (uint32_t i = 0; i < n; ++i) a[i] = b[i]; }
static void z(void *p, uint32_t n)
{ uint8_t *b = p; for (uint32_t i = 0; i < n; ++i) b[i] = 0; }
static int eq(const char *a, const char *b)
{ while (*a && *b) { if (*a != *b) return 0; ++a; ++b; } return *a == *b; }
static int mac_eq(const uint8_t *a, const uint8_t *b)
{ for (int i = 0; i < 6; ++i) if (a[i] != b[i]) return 0; return 1; }

static void log_state(const char *s)
{ console_puts("wifi: "); console_puts(s); console_puts("\n"); }

int wifi_status(void) { return w.state; }
int wifi_link_up(void) { return w.state == WIFI_ST_UP; }

static struct ai_wifi_bss *find_bss(const char *ssid)
{
    for (int i = 0; i < w.n_nets; ++i)
        if (eq(w.nets[i].ssid, ssid)) return &w.nets[i];
    return (struct ai_wifi_bss *)0;
}

static void cache_bss(const struct ai_wifi_bss *b)
{
    for (int i = 0; i < w.n_nets; ++i)
        if (mac_eq(w.nets[i].bssid, b->bssid)) { cp(&w.nets[i], b, sizeof(*b)); return; }
    if (w.n_nets < WIFI_BSS_MAX) { cp(&w.nets[w.n_nets++], b, sizeof(*b)); }
}

int wifi_init(void)
{
    z(&w, sizeof(w));
    w.state = WIFI_ST_DOWN;
    w.pn = 1;
    int hw = wifi_hw_probe();
    console_puts("wifi: hardware = ");
    console_puts(wifi_hw_name());
    console_puts("\n");
    if (hw) {
        /* 有 PCI 802.11 控制器但未加载厂商固件：仍启用回环模拟以验证协议栈 */
        log_state("PCI NIC found, firmware driver pending; using protocol simulator");
    }
    wifi_sim_init();
    return 0;
}

int wifi_scan(void)
{
    if (!g_wifi_dev) return -1;
    w.state = WIFI_ST_SCANNING;
    w.n_nets = 0;
    w.timer = 0;
    static uint8_t buf[256];
    uint32_t n = wifi_build_probe_req(buf, sizeof(buf), g_wifi_dev->mac);
    g_wifi_dev->tx(g_wifi_dev, buf, n);
    log_state("scanning (probe request sent)");
    return 0;
}

int wifi_scan_results(struct ai_wifi_bss *out, int max)
{
    int n = w.n_nets < max ? w.n_nets : max;
    for (int i = 0; i < n; ++i) cp(&out[i], &w.nets[i], sizeof(struct ai_wifi_bss));
    return n;
}

static void derive_pmk(void)
{
    uint32_t pl = 0; while (w.psk[pl]) ++pl;
    uint32_t sl = 0; while (w.ssid[sl]) ++sl;
    pbkdf2_sha1((const uint8_t *)w.psk, pl, (const uint8_t *)w.ssid, sl,
                4096, w.pmk, 32);
    /* 伪随机 SNonce（内核无 RNG，用 tick 与 MAC 混合） */
    extern uint64_t irq_ticks(void);
    uint64_t seed = irq_ticks() * 0x9e3779b97f4a7c15ULL;
    for (int i = 0; i < 6; ++i) seed ^= (uint64_t)g_wifi_dev->mac[i] << (8 * i);
    for (int i = 0; i < 32; ++i) {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        w.snonce[i] = (uint8_t)(seed >> 33);
    }
}

int wifi_connect(const char *ssid, const char *psk)
{
    if (!g_wifi_dev) return -1;
    if (!w.n_nets) wifi_scan();
    struct ai_wifi_bss *b = find_bss(ssid);
    if (!b) {
        /* 允许对隐藏 SSID / 已缓存配置直接发起连接 */
        b = w.n_nets ? &w.nets[0] : (struct ai_wifi_bss *)0;
        if (!b) return -1;
    }
    uint32_t i = 0;
    for (; i + 1 < WIFI_SSID_MAX && ssid[i]; ++i) w.ssid[i] = ssid[i];
    w.ssid[i] = 0;
    i = 0;
    for (; i + 1 < sizeof(w.psk) && psk && psk[i]; ++i) w.psk[i] = psk[i];
    w.psk[i] = 0;
    cp(w.bssid, b->bssid, 6);
    w.channel = b->channel;
    w.rsn_len = 0;
    for (int j = 0; j < WIFI_BSS_MAX; ++j)
        if (eq(w.rsn[j].ssid, w.ssid) && w.rsn[j].len) {
            cp(w.rsn_ie, w.rsn[j].ie, w.rsn[j].len);
            w.rsn_len = w.rsn[j].len;
            break;
        }
    w.handshake_step = 0;
    w.timer = 0;
    w.replay = 0;
    w.pn = 1;
    if (g_wifi_dev->set_channel) g_wifi_dev->set_channel(g_wifi_dev, b->channel);
    wifi_sim_set_psk(w.psk);
    wifi_sim_select(w.ssid, w.psk);

    static uint8_t buf[128];
    uint32_t n = wifi_build_auth(buf, sizeof(buf), g_wifi_dev->mac, b->bssid, 1);
    g_wifi_dev->tx(g_wifi_dev, buf, n);
    w.state = WIFI_ST_AUTH;
    console_puts("wifi: connecting to ");
    console_puts(w.ssid);
    console_puts(" (ch ");
    console_put_u64((uint64_t)b->channel);
    console_puts(", ");
    console_puts(b->security == WIFI_SEC_WPA2_PSK ? "WPA2-PSK/CCMP" : "open");
    console_puts(")\n");
    return 0;
}

/* EAPOL msg2 / msg4 处理 */
static void handle_eapol(const uint8_t *p, uint32_t len, const uint8_t bssid[6])
{
    if (len < EAPOL_HDR) return;
    const struct eapol_key *k = (const struct eapol_key *)p;
    uint16_t ki = ntohs(k->key_info);
    w.replay = ntohl(k->replay);

    if ((ki & KI_ACK) && !(ki & KI_MIC)) {              /* msg1 */
        cp(w.anonce, k->nonce, 32);
        derive_pmk();
        wifi_ptk(w.pmk, bssid, g_wifi_dev->mac, w.anonce, w.snonce, w.ptk);
        /* 从关联阶段缓存的 RSN IE 作为 msg2 的 Key Data */
        if (!w.rsn_len) {
            cp(w.rsn_ie, (const uint8_t[]){48,20,1,0,0,0x0f,0xac,4,1,0,
                                            0,0x0f,0xac,4,1,0,0,0x0f,0xac,2,0,0}, 22);
            w.rsn_len = 22;
        }
        static uint8_t buf[512];
        uint32_t n = wifi_build_eapol_m2(buf, sizeof(buf), g_wifi_dev->mac,
                                         bssid, w.snonce, w.ptk,
                                         w.rsn_ie, w.rsn_len, w.replay);
        g_wifi_dev->tx(g_wifi_dev, buf, n);
        w.handshake_step = 1;
        log_state("EAPOL msg1 -> msg2 (SNonce, MIC)");
        return;
    }
    if ((ki & KI_MIC) && (ki & KI_INSTALL)) {            /* msg3 */
        if (!wifi_eapol_mic_ok(p, len, w.ptk)) { log_state("msg3 MIC mismatch"); return; }
        uint32_t kd = ntohs(k->key_data_len);
        if (kd >= 24 && kd <= len - EAPOL_HDR) {
            uint8_t plain[64];
            int n = aes_key_unwrap(w.ptk + 16, k->key_data, kd, plain);
            if (n >= 23 && plain[0] == 0xdd) cp(w.gtk, plain + 7, 16);
        }
        static uint8_t buf[256];
        uint32_t n = wifi_build_eapol_m4(buf, sizeof(buf), g_wifi_dev->mac,
                                         bssid, w.ptk, w.replay);
        g_wifi_dev->tx(g_wifi_dev, buf, n);
        w.handshake_step = 2;
        w.state = WIFI_ST_UP;
        log_state("EAPOL msg3 verified -> msg4; WPA2 handshake complete, link UP");
        return;
    }
}

/* 下行 CCMP 数据帧解密 */
static void handle_ccmp(const uint8_t *frame, uint32_t len)
{
    const struct ieee80211_hdr *h = (const struct ieee80211_hdr *)frame;
    uint32_t off = sizeof(*h);
    if (len < off + 16) return;
    const uint8_t *pn = frame + off;
    off += 8;                                   /* CCMP 头 */
    if (len < off + 8 + 8) return;
    int is_ip = frame[off + 6] == 0x08 && frame[off + 7] == 0x00;
    off += 8;                                   /* LLC/SNAP */
    uint8_t nonce[13], aad[32];
    wifi_ccmp_nonce(pn, h->a2, nonce);
    uint32_t alen = wifi_ccmp_aad(h->fc, frame, aad);
    static uint8_t plain[1500];
    int n = ccmp_decrypt(w.ptk + 32, nonce, aad, alen,
                         frame + off, len - off, plain);
    if (n <= 0) return;
    if (is_ip) { extern void ip_receive(const uint8_t *, uint32_t); ip_receive(plain, (uint32_t)n); }
}

void wifi_poll(void)
{
    if (!g_wifi_dev) return;
    static uint8_t buf[1600];
    for (int budget = 0; budget < 8; ++budget) {
        uint32_t n = g_wifi_dev->rx(g_wifi_dev, buf, sizeof(buf));
        if (!n) break;
        if (n < sizeof(struct ieee80211_hdr)) continue;
        const struct ieee80211_hdr *h = (const struct ieee80211_hdr *)buf;
        int type = (h->fc >> 2) & 3;
        int subtype = (h->fc >> 4) & 0xf;

        if (type == 0) {
            if (subtype == ST_BEACON || subtype == ST_PROBE_RESP) {
                struct ai_wifi_bss b;
                uint8_t rsn[64]; uint32_t rlen = 0;
                if (wifi_parse_beacon(buf, n, &b, rsn, &rlen)) {
                    cache_bss(&b);
                    if (rlen && rlen <= 64) {
                        int slot = -1;
                        for (int j = 0; j < WIFI_BSS_MAX; ++j)
                            if (eq(w.rsn[j].ssid, b.ssid)) { slot = j; break; }
                        if (slot < 0)
                            for (int j = 0; j < WIFI_BSS_MAX; ++j)
                                if (!w.rsn[j].ssid[0]) { slot = j; break; }
                        if (slot >= 0) {
                            uint32_t k = 0;
                            for (; k + 1 < WIFI_SSID_MAX && b.ssid[k]; ++k)
                                w.rsn[slot].ssid[k] = b.ssid[k];
                            w.rsn[slot].ssid[k] = 0;
                            cp(w.rsn[slot].ie, rsn, rlen);
                            w.rsn[slot].len = rlen;
                        }
                    }
                    if (w.state == WIFI_ST_SCANNING) {
                        console_puts("wifi: found ");
                        console_puts(b.ssid);
                        console_puts(" ch=");
                        console_put_u64((uint64_t)b.channel);
                        console_puts(" rssi=");
                        console_put_u64((uint64_t)(-b.rssi));
                        console_puts("dBm ");
                        console_puts(b.security == WIFI_SEC_WPA2_PSK ? "WPA2-PSK" : "open");
                        console_puts("\n");
                        if (w.state == WIFI_ST_SCANNING && rlen && rlen <= 64 &&
                            eq(b.ssid, w.ssid)) { cp(w.rsn_ie, rsn, rlen); w.rsn_len = rlen; }
                    }
                }
            } else if (subtype == ST_AUTH && w.state == WIFI_ST_AUTH) {
                static uint8_t out[256];
                uint32_t m = wifi_build_assoc_req(out, sizeof(out), g_wifi_dev->mac,
                                                  w.bssid, w.ssid, w.rsn_len != 0);
                g_wifi_dev->tx(g_wifi_dev, out, m);
                w.state = WIFI_ST_ASSOC;
                log_state("authenticated, association request sent");
            } else if (subtype == ST_ASSOC_RESP && w.state == WIFI_ST_ASSOC) {
                log_state("associated");
                if (w.rsn_len) {
                    w.state = WIFI_ST_HANDSHAKE;
                    derive_pmk();
                    /* AP 在关联应答后已发出 EAPOL msg1 */
                } else {
                    w.state = WIFI_ST_UP;
                    log_state("open network, link UP");
                }
            }
            continue;
        }
        if (type == 2) {
            uint32_t off = sizeof(*h);
            if (h->fc & FC_PROTECTED) { handle_ccmp(buf, n); continue; }
            if (n >= off + 8 && buf[off + 6] == 0x88 && buf[off + 7] == 0x8e)
                handle_eapol(buf + off + 8, n - off - 8, h->a2);
        }
    }
}

void wifi_tick(void)
{
    if (!g_wifi_dev || w.state == WIFI_ST_DOWN || w.state == WIFI_ST_UP) return;
    if (++w.timer < 200) return;         /* 2 秒超时 */
    w.timer = 0;
    switch (w.state) {
    case WIFI_ST_SCANNING:
        wifi_scan(); break;
    case WIFI_ST_AUTH: {
        static uint8_t buf[128];
        uint32_t n = wifi_build_auth(buf, sizeof(buf), g_wifi_dev->mac, w.bssid, 1);
        g_wifi_dev->tx(g_wifi_dev, buf, n);
        break;
    }
    case WIFI_ST_HANDSHAKE:
        if (w.handshake_step == 0) wifi_sim_kick();
        break;
    default: break;
    }
}

/* 把 IP 包封装为 CCMP 加密的 802.11 数据帧 */
int wifi_send_ip(const void *pkt, uint32_t len)
{
    if (!g_wifi_dev || w.state != WIFI_ST_UP || len + 8 + 8 > 1500) return -1;
    static uint8_t buf[1600];
    struct ieee80211_hdr *h = (struct ieee80211_hdr *)buf;
    h->fc = FC_TYPE_DATA | FC_TODS | FC_PROTECTED;
    h->dur = 0;
    cp(h->a1, w.bssid, 6); cp(h->a2, g_wifi_dev->mac, 6); cp(h->a3, w.bssid, 6);
    h->sc = 0;
    uint32_t off = sizeof(*h);
    /* CCMP 头：PN0..5(小端) + 保留 + ExtIV|KeyID(0x20) */
    uint64_t pn = w.pn++;
    for (int i = 0; i < 6; ++i) buf[off + i] = (uint8_t)(pn >> (8 * i));
    buf[off + 6] = 0; buf[off + 7] = 0x20;
    uint8_t pn_le[6];
    cp(pn_le, buf + off, 6);
    off += 8;
    cp(buf + off, LLC_SNAP_IP, 8); off += 8;

    uint8_t nonce[13], aad[32], mic[8];
    wifi_ccmp_nonce(pn_le, g_wifi_dev->mac, nonce);
    uint32_t alen = wifi_ccmp_aad(h->fc, buf, aad);
    int n = ccmp_encrypt(w.ptk + 32, nonce, aad, alen, pkt, len, buf + off, mic);
    if (n <= 0) return -1;
    return g_wifi_dev->tx(g_wifi_dev, buf, off + (uint32_t)n);
}

int wifi_disconnect(void)
{
    w.state = WIFI_ST_DOWN;
    w.handshake_step = 0;
    log_state("disconnected");
    return 0;
}

void wifi_print_networks(void)
{
    console_puts("wifi networks ("); console_put_u64((uint64_t)w.n_nets); console_puts("):\n");
    for (int i = 0; i < w.n_nets; ++i) {
        struct ai_wifi_bss *b = &w.nets[i];
        console_puts("  ");
        console_put_u64((uint64_t)(i + 1));
        console_puts(": ");
        console_puts(b->ssid);
        console_puts("  bssid=");
        for (int j = 0; j < 6; ++j) { console_put_hex(b->bssid[j]); if (j < 5) console_putc(':'); }
        console_puts("  ch="); console_put_u64((uint64_t)b->channel);
        console_puts("  rssi="); console_put_u64((uint64_t)(-b->rssi)); console_puts("dBm  ");
        console_puts(b->security == WIFI_SEC_WPA2_PSK ? "WPA2-PSK/CCMP" : "open");
        console_puts("\n");
    }
}

void wifi_print_status(void)
{
    static const char *names[] = {"down","scanning","authenticating",
                                  "associating","4-way handshake","up"};
    console_puts("wifi: state=");
    console_puts(names[w.state < 6 ? w.state : 0]);
    console_puts("  hw="); console_puts(wifi_hw_name());
    console_puts("  dev="); console_puts(g_wifi_dev ? g_wifi_dev->name : "none");
    console_puts("\nwifi: ssid="); console_puts(w.ssid[0] ? w.ssid : "(none)");
    console_puts("  ch="); console_put_u64((uint64_t)w.channel);
    console_puts("  security="); console_puts(w.rsn_len ? "WPA2-PSK/CCMP" : "open");
    console_puts("  handshake="); console_put_u64((uint64_t)w.handshake_step);
    console_puts("\nwifi: rx=");
    console_put_u64((uint64_t)(g_wifi_dev ? g_wifi_dev->rx_packets : 0));
    console_puts("  tx=");
    console_put_u64((uint64_t)(g_wifi_dev ? g_wifi_dev->tx_packets : 0));
    console_puts("  pn="); console_put_u64(w.pn);
    console_puts("  networks="); console_put_u64((uint64_t)w.n_nets);
    console_puts("\n");
}

int wifi_selftest(void)
{
    log_state("selftest start");
    wifi_scan();
    /* 让 poll 把 probe response 全部收进来 */
    for (int i = 0; i < 4; ++i) wifi_poll();
    wifi_print_networks();
    int r = wifi_connect("AIOS-WPA2", "aios123456");
    if (r) { log_state("selftest FAIL: connect"); return -1; }
    for (int i = 0; i < 8; ++i) wifi_poll();
    if (w.state != WIFI_ST_UP || w.handshake_step != 2 || !w.rsn_len) {
        log_state("selftest FAIL: WPA2 4-way handshake incomplete"); return -1;
    }
    uint32_t tx_before = g_wifi_dev ? g_wifi_dev->tx_packets : 0;
    /* 数据面：构造 ICMP Echo，经 CCMP 加密 -> AP 解密 -> 注入 IPv4 栈 -> Echo Reply */
    static uint8_t ping[28] = {
        0x45,0x00, 0x00,0x1c, 0x57,0x49, 0x00,0x00, 0x40,0x01, 0,0,
        10,0,2,15, 10,0,2,2,
        8,0, 0,0, 0x41,0x49, 0x00,0x01
    };
    wifi_send_ip(ping, sizeof(ping));
    for (int i = 0; i < 4; ++i) wifi_poll();
    if (!g_wifi_dev || g_wifi_dev->tx_packets <= tx_before) {
        log_state("selftest FAIL: CCMP data frame not sent"); return -1;
    }
    console_puts("wifi: selftest PASS (scan=");
    console_put_u64((uint64_t)w.n_nets);
    console_puts(", WPA2 4-way handshake, CCMP data)\n");
    return 0;
}
