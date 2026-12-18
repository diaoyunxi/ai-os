/* AI OS 802.11 MAC 层：管理帧构造、Beacon/Probe IE 解析、EAPOL-Key MIC、PTK/Nonce/AAD */
#include "ieee80211.h"
#include "checksum.h"
#include "crypto.h"

static void z(void *p, uint32_t n)
{ uint8_t *b = p; for (uint32_t i = 0; i < n; ++i) b[i] = 0; }
static void cp(void *d, const void *s, uint32_t n)
{ uint8_t *a = d; const uint8_t *b = s; for (uint32_t i = 0; i < n; ++i) a[i] = b[i]; }

/* RSN IE：version 1 / group CCMP / pairwise CCMP / AKM PSK / caps 0 */
static const uint8_t rsn_ie_tmpl[] = {
    48, 20, 1,0, 0x00,0x0f,0xac,0x04, 1,0, 0x00,0x0f,0xac,0x04,
    1,0, 0x00,0x0f,0xac,0x02, 0,0
};

static uint32_t mgmt_header(uint8_t *buf, uint16_t subtype,
                            const uint8_t *da, const uint8_t *sa,
                            const uint8_t *bssid)
{
    struct ieee80211_hdr *h = (struct ieee80211_hdr *)buf;
    h->fc = (uint16_t)(subtype << 4);        /* type=MGMT(0) */
    h->dur = 0;
    cp(h->a1, da, 6); cp(h->a2, sa, 6); cp(h->a3, bssid, 6);
    h->sc = 0;
    return sizeof(*h);
}

uint32_t wifi_build_probe_req(uint8_t *buf, uint32_t cap, const uint8_t sa[6])
{
    static const uint8_t bcast[6] = {0xff,0xff,0xff,0xff,0xff,0xff};
    if (cap < 64) return 0;
    uint32_t n = mgmt_header(buf, ST_PROBE_REQ, bcast, sa, bcast);
    buf[n++] = IE_SSID; buf[n++] = 0;                    /* wildcard SSID */
    buf[n++] = IE_RATES; buf[n++] = 8;
    static const uint8_t rates[8] = {0x82,0x84,0x8b,0x96,0x0c,0x12,0x18,0x24};
    cp(buf + n, rates, 8); n += 8;
    buf[n++] = IE_EXT_RATES; buf[n++] = 4;
    static const uint8_t ext[4] = {0x30,0x48,0x60,0x6c};
    cp(buf + n, ext, 4); n += 4;
    return n;
}

uint32_t wifi_build_auth(uint8_t *buf, uint32_t cap, const uint8_t sa[6],
                         const uint8_t bssid[6], uint16_t seq)
{
    if (cap < 32) return 0;
    uint32_t n = mgmt_header(buf, ST_AUTH, bssid, sa, bssid);
    buf[n++] = 0; buf[n++] = 0;              /* algorithm = Open System */
    buf[n++] = (uint8_t)seq; buf[n++] = (uint8_t)(seq >> 8);
    buf[n++] = 0; buf[n++] = 0;              /* status = success */
    return n;
}

uint32_t wifi_build_assoc_req(uint8_t *buf, uint32_t cap, const uint8_t sa[6],
                              const uint8_t bssid[6], const char *ssid, int rsn)
{
    if (cap < 128) return 0;
    uint32_t n = mgmt_header(buf, ST_ASSOC_REQ, bssid, sa, bssid);
    buf[n++] = 0x11; buf[n++] = 0x00;        /* capability: ESS + short preamble */
    buf[n++] = 0x0a; buf[n++] = 0x00;        /* listen interval */
    uint32_t sl = 0; while (ssid[sl] && sl < 32) ++sl;
    buf[n++] = IE_SSID; buf[n++] = (uint8_t)sl;
    cp(buf + n, ssid, sl); n += sl;
    buf[n++] = IE_RATES; buf[n++] = 4;
    static const uint8_t rates[4] = {0x82,0x84,0x8b,0x96};
    cp(buf + n, rates, 4); n += 4;
    if (rsn) { cp(buf + n, rsn_ie_tmpl, sizeof(rsn_ie_tmpl)); n += sizeof(rsn_ie_tmpl); }
    return n;
}

/* 数据帧：ToDS=1，A1=BSSID，A2=STA，A3=STA（模拟 AP 不转发） */
static uint32_t data_header(uint8_t *buf, const uint8_t sa[6],
                            const uint8_t bssid[6], int protected)
{
    struct ieee80211_hdr *h = (struct ieee80211_hdr *)buf;
    h->fc = (uint16_t)(FC_TYPE_DATA | FC_TODS | (protected ? FC_PROTECTED : 0));
    h->dur = 0;
    cp(h->a1, bssid, 6); cp(h->a2, sa, 6); cp(h->a3, sa, 6);
    h->sc = 0;
    return sizeof(*h);
}

static uint32_t eapol_frame(uint8_t *buf, uint32_t cap,
                            const uint8_t sa[6], const uint8_t bssid[6],
                            uint16_t ki, const uint8_t nonce[32],
                            const uint8_t *kd, uint16_t kd_len,
                            const uint8_t kck[16], uint32_t replay,
                            int protected)
{
    uint32_t n = data_header(buf, sa, bssid, protected);
    cp(buf + n, LLC_SNAP_1X, 8); n += 8;
    if (n + EAPOL_HDR + kd_len > cap) return 0;
    struct eapol_key *k = (struct eapol_key *)(buf + n);
    z(k, EAPOL_HDR);
    k->version = 2; k->type = 3;
    k->length = htons(kd_len);
    k->descriptor = 2;                  /* RSN */
    k->key_info = htons(ki);
    k->key_length = htons(16);
    k->replay = htonl(replay);
    if (nonce) cp(k->nonce, nonce, 32);
    k->key_data_len = htons(kd_len);
    if (kd_len && kd) cp(k->key_data, kd, kd_len);
    uint32_t total = EAPOL_HDR + kd_len;
    uint8_t mic[20];
    hmac_sha1(kck, 16, buf + n, total, mic);
    cp(k->mic, mic, 16);
    return n + total;
}

uint32_t wifi_build_eapol_m2(uint8_t *buf, uint32_t cap,
                             const uint8_t sa[6], const uint8_t bssid[6],
                             const uint8_t snonce[32], const uint8_t kck[16],
                             const uint8_t *rsn_ie, uint32_t rsn_len,
                             uint32_t replay)
{
    return eapol_frame(buf, cap, sa, bssid,
                       KI_VER_RSN | KI_MIC | KI_PAIRWISE, snonce,
                       rsn_ie, (uint16_t)rsn_len, kck, replay, 0);
}

uint32_t wifi_build_eapol_m4(uint8_t *buf, uint32_t cap,
                             const uint8_t sa[6], const uint8_t bssid[6],
                             const uint8_t kck[16], uint32_t replay)
{
    return eapol_frame(buf, cap, sa, bssid,
                       KI_VER_RSN | KI_MIC | KI_PAIRWISE | KI_SECURE,
                       (const uint8_t *)0, (const uint8_t *)0, 0, kck, replay, 0);
}

int wifi_eapol_mic_ok(const uint8_t *eapol, uint32_t len, const uint8_t kck[16])
{
    if (len < EAPOL_HDR) return 0;
    static uint8_t tmp[1024];
    if (len > sizeof(tmp)) return 0;
    cp(tmp, eapol, len);
    struct eapol_key *k = (struct eapol_key *)tmp;
    const uint8_t want[16];
    uint8_t saved[16];
    cp(saved, k->mic, 16);
    z(k->mic, 16);
    uint8_t mic[20];
    hmac_sha1(kck, 16, tmp, len, mic);
    int ok = 1;
    for (int i = 0; i < 16; ++i) if (mic[i] != saved[i]) ok = 0;
    (void)want;
    return ok;
}

int wifi_parse_beacon(const uint8_t *frame, uint32_t len, struct ai_wifi_bss *out,
                      uint8_t rsn_ie_out[64], uint32_t *rsn_len)
{
    if (len < sizeof(struct ieee80211_hdr) + 12) return 0;
    const struct ieee80211_hdr *h = (const struct ieee80211_hdr *)frame;
    uint16_t fc = h->fc;
    int subtype = (fc >> 4) & 0xf;
    if ((fc & 0x000c) != FC_TYPE_MGMT) return 0;
    if (subtype != ST_BEACON && subtype != ST_PROBE_RESP) return 0;

    /* Beacon/Probe Response 固定字段：timestamp(8) + interval(2) + cap(2) */
    uint32_t off = sizeof(*h) + (subtype == ST_BEACON ? 12 : 12);
    z(out, sizeof(*out));
    cp(out->bssid, h->a3, 6);
    *rsn_len = 0;
    int found_ssid = 0;
    while (off + 2 <= len) {
        uint8_t id = frame[off], l = frame[off + 1];
        off += 2;
        if (off + l > len) break;
        if (id == IE_SSID && l <= 32) {
            cp(out->ssid, frame + off, l);
            out->ssid[l] = 0;
            found_ssid = 1;
        } else if (id == IE_CHANNEL && l >= 1) {
            out->channel = frame[off];
        } else if (id == IE_RSN && l <= 64 && rsn_ie_out) {
            cp(rsn_ie_out, frame + off - 2, l + 2);
            *rsn_len = l + 2;
        }
        off += l;
    }
    if (!found_ssid) return 0;
    out->security = *rsn_len ? WIFI_SEC_WPA2_PSK : WIFI_SEC_OPEN;
    out->cipher = *rsn_len ? 1 : 0;
    /* RSSI 由设备层填入；这里按 subtype 给一个可重复的默认值 */
    out->rssi = subtype == ST_BEACON ? -60 : -55;
    return 1;
}

void wifi_ptk(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6],
              const uint8_t anonce[32], const uint8_t snonce[32], uint8_t ptk[64])
{
    uint8_t data[76];
    int cmp = 0;
    for (int i = 0; i < 6; ++i) { if (aa[i] != spa[i]) { cmp = aa[i] < spa[i] ? -1 : 1; break; } }
    cp(data,    cmp <= 0 ? aa : spa, 6);
    cp(data+6,  cmp <= 0 ? spa : aa, 6);
    cmp = 0;
    for (int i = 0; i < 32; ++i) { if (anonce[i] != snonce[i]) { cmp = anonce[i] < snonce[i] ? -1 : 1; break; } }
    cp(data+12, cmp <= 0 ? anonce : snonce, 32);
    cp(data+44, cmp <= 0 ? snonce : anonce, 32);
    wpa_prf512(pmk, "Pairwise key expansion", data, 76, ptk);
}

void wifi_ccmp_nonce(const uint8_t *pn_le, const uint8_t a2[6], uint8_t nonce[13])
{
    nonce[0] = 0;                        /* priority / QoS TID */
    cp(nonce + 1, a2, 6);
    cp(nonce + 7, pn_le, 6);
}

uint32_t wifi_ccmp_aad(uint16_t fc, const uint8_t *hdr, uint8_t aad[32])
{
    const struct ieee80211_hdr *h = (const struct ieee80211_hdr *)hdr;
    /* 屏蔽 Retry/PwrMgmt/MoreData/Protected/Order 与序号字段 */
    aad[0] = (uint8_t)(fc & 0x8f);
    aad[1] = (uint8_t)((fc >> 8) & 0xc7);
    cp(aad + 2, h->a1, 6);
    cp(aad + 8, h->a2, 6);
    cp(aad + 14, h->a3, 6);
    aad[20] = (uint8_t)(h->sc & 0xfff0);
    aad[21] = (uint8_t)(h->sc >> 8);
    return 22;
}
