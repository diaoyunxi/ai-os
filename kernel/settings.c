/* AI OS 系统设置：CLI `set` / `settings` 的后端 */
#include <stdint.h>
#include "settings.h"
#include "fb.h"
#include "console.h"

static struct ai_settings g_settings;

static int streq(const char *a, const char *b)
{
    while (*a && *b) { if (*a != *b) return 0; ++a; ++b; }
    return *a == *b;
}

static void strcopy(char *d, const char *s, unsigned cap)
{
    unsigned i = 0;
    for (; i + 1 < cap && s[i]; ++i) d[i] = s[i];
    d[i] = 0;
}

static int parse_ip(const char *s, ipaddr_t *out)
{
    unsigned v[4] = {0,0,0,0};
    int idx = 0, digits = 0;
    for (const char *p = s; ; ++p) {
        if (*p >= '0' && *p <= '9') {
            v[idx] = v[idx] * 10 + (unsigned)(*p - '0');
            if (++digits > 3 || v[idx] > 255) return -1;
        } else if (*p == '.' || *p == 0) {
            if (!digits) return -1;
            digits = 0;
            if (*p == 0) { if (idx != 3) return -1; break; }
            if (++idx > 3) return -1;
        } else return -1;
    }
    *out = AI_IP(v[0], v[1], v[2], v[3]);
    return 0;
}

static int parse_int(const char *s)
{
    int v = 0, neg = 0;
    if (*s == '-') { neg = 1; ++s; }
    if (*s < '0' || *s > '9') return -1;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); ++s; }
    return neg ? -v : v;
}

extern const char *ip_ntoa(ipaddr_t ip, char buf[16]);
extern int net_reconfigure(const struct ai_net_config *cfg);
extern void cli_set_ime(int on);

void settings_init(void)
{
    g_settings.ip      = AI_IP(10,0,2,15);
    g_settings.netmask = AI_IP(255,255,255,0);
    g_settings.gateway = AI_IP(10,0,2,2);
    g_settings.dns     = AI_IP(10,0,2,3);
    g_settings.dhcp    = 0;
    g_settings.fontsize = 1;
    g_settings.ime     = 0;
    g_settings.wifi_autoconnect = 0;
    g_settings.wifi_ssid[0] = 0;
    g_settings.wifi_psk[0] = 0;
}

struct ai_settings *settings_get(void) { return &g_settings; }

int settings_apply(void)
{
    struct ai_net_config cfg;
    cfg.ip      = g_settings.ip;
    cfg.netmask = g_settings.netmask;
    cfg.gateway = g_settings.gateway;
    cfg.dns     = g_settings.dns;
    cfg.dhcp    = g_settings.dhcp;
    for (int i = 0; i < 6; ++i) cfg.mac[i] = 0;
    int r = net_reconfigure(&cfg);
    if (g_settings.fontsize != fb_scale()) fb_set_scale(g_settings.fontsize);
    cli_set_ime(g_settings.ime);
    return r;
}

void settings_print(void)
{
    char b[16];
    console_puts("settings:\n");
    console_puts("  ip="); console_puts(ip_ntoa(g_settings.ip, b));
    console_puts("  netmask="); console_puts(ip_ntoa(g_settings.netmask, b));
    console_puts("\n  gateway="); console_puts(ip_ntoa(g_settings.gateway, b));
    console_puts("  dns="); console_puts(ip_ntoa(g_settings.dns, b));
    console_puts("\n  dhcp="); console_puts(g_settings.dhcp ? "on" : "off");
    console_puts("  fontsize="); console_put_u64(g_settings.fontsize);
    console_puts("  ime="); console_puts(g_settings.ime ? "中文" : "English");
    console_puts("\n  wifi_ssid="); console_puts(g_settings.wifi_ssid[0] ? g_settings.wifi_ssid : "(none)");
    console_puts("  wifi_autoconnect="); console_put_u64((uint64_t)g_settings.wifi_autoconnect);
    console_puts("\n");
}

/* ---------------- 持久化文本格式 ---------------- */
static void append_kv(char *buf, uint32_t cap, uint32_t *n,
                      const char *key, const char *value)
{
    const char *p = key;
    while (*p && *n + 1 < cap) buf[(*n)++] = *p++;
    if (*n + 1 < cap) buf[(*n)++] = '=';
    p = value;
    while (*p && *n + 1 < cap) buf[(*n)++] = *p++;
    if (*n + 1 < cap) buf[(*n)++] = '\n';
    buf[*n] = 0;
}

static void append_dec(char *buf, uint32_t cap, uint32_t *n, uint64_t v)
{
    char tmp[21];
    uint32_t k = 0;
    if (!v) tmp[k++] = '0';
    while (v) { tmp[k++] = (char)('0' + v % 10); v /= 10; }
    while (k && *n + 1 < cap) buf[(*n)++] = tmp[--k];
    buf[*n] = 0;
}

int settings_serialize(char *buf, uint32_t cap)
{
    extern const char *ip_ntoa(ipaddr_t ip, char out[16]);
    uint32_t n = 0;
    char b[16];
    if (cap) buf[0] = 0;
    append_kv(buf, cap, &n, "# AIOS.CFG", "");
    append_kv(buf, cap, &n, "ip", ip_ntoa(g_settings.ip, b));
    append_kv(buf, cap, &n, "netmask", ip_ntoa(g_settings.netmask, b));
    append_kv(buf, cap, &n, "gateway", ip_ntoa(g_settings.gateway, b));
    append_kv(buf, cap, &n, "dns", ip_ntoa(g_settings.dns, b));
    append_kv(buf, cap, &n, "dhcp", g_settings.dhcp ? "on" : "off");
    for (const char *fk = "fontsize="; *fk && n + 1 < cap; ++fk) buf[n++] = *fk;
    append_dec(buf, cap, &n, g_settings.fontsize);
    if (n + 1 < cap) buf[n++] = '\n';
    buf[n] = 0;
    append_kv(buf, cap, &n, "ime", g_settings.ime ? "on" : "off");
    append_kv(buf, cap, &n, "wifi_ssid", g_settings.wifi_ssid);
    append_kv(buf, cap, &n, "wifi_psk", g_settings.wifi_psk);
    append_kv(buf, cap, &n, "wifi_autoconnect",
              g_settings.wifi_autoconnect ? "on" : "off");
    return (int)n;
}

/* 逐行解析 "key=value"；未知键与注释行跳过，返回成功应用的项数 */
int settings_load_text(const char *text)
{
    char key[32], val[128];
    int applied = 0;
    while (*text) {
        while (*text == '\r' || *text == '\n' || *text == ' ' || *text == '\t') ++text;
        if (!*text) break;
        const char *e = text;
        while (*e && *e != '\n' && *e != '\r') ++e;
        uint32_t len = (uint32_t)(e - text);
        if (len && text[0] != '#') {
            uint32_t i = 0, j = 0;
            for (; i < len && text[i] != '=' && i + 1 < sizeof(key); ++i)
                key[i] = text[i];
            key[i] = 0;
            if (i < len && text[i] == '=') {
                ++i;
                for (; i < len && j + 1 < sizeof(val); ++i, ++j)
                    val[j] = text[i];
            }
            val[j] = 0;
            if (key[0] && !settings_set(key, val)) ++applied;
        }
        text = e;
    }
    if (applied) settings_apply();
    return applied;
}

int settings_set(const char *key, const char *value)
{
    if (streq(key, "ip"))      return parse_ip(value, &g_settings.ip) ? -1 : settings_apply();
    if (streq(key, "netmask")) return parse_ip(value, &g_settings.netmask) ? -1 : settings_apply();
    if (streq(key, "gateway")) return parse_ip(value, &g_settings.gateway) ? -1 : settings_apply();
    if (streq(key, "dns"))     return parse_ip(value, &g_settings.dns) ? -1 : settings_apply();
    if (streq(key, "dhcp") || streq(key, "wifi_autoconnect")) {
        int on = streq(value, "on") || streq(value, "1") || streq(value, "true");
        if (!on && !(streq(value, "off") || streq(value, "0") || streq(value, "false")))
            return -1;
        if (key[0] == 'd') g_settings.dhcp = on;
        else g_settings.wifi_autoconnect = on;
        return settings_apply();
    }
    if (streq(key, "fontsize")) {
        int v = parse_int(value);
        if (v < 1 || v > 4) return -1;
        g_settings.fontsize = (uint32_t)v;
        return settings_apply();
    }
    if (streq(key, "ime")) {
        int on = streq(value, "on") || streq(value, "1") || streq(value, "zh") || streq(value, "中文");
        g_settings.ime = on;
        return settings_apply();
    }
    if (streq(key, "wifi_ssid")) { strcopy(g_settings.wifi_ssid, value, sizeof(g_settings.wifi_ssid)); return 0; }
    if (streq(key, "wifi_psk"))  { strcopy(g_settings.wifi_psk, value, sizeof(g_settings.wifi_psk)); return 0; }
    return -1;
}
