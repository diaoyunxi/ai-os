/* RFC 1035 DNS 客户端：A 记录查询、名字编码、压缩指针解析、应答缓存、超时重发 */
#include <stdint.h>
#include <ai/net.h>
#include "checksum.h"
#include "../console.h"

#define DNS_CACHE 16
#define DNS_NAME 64
#define DNS_PORT 53
#define DNS_TIMEOUT 300          /* 3s @100Hz */

struct dns_hdr {
    uint16_t id, flags, qdcount, ancount, nscount, arcount;
} __attribute__((packed));

struct dns_query {
    char     name[DNS_NAME];
    uint16_t id;
    uint16_t port;
    ipaddr_t server;
    uint32_t age;
    int      pending;
    ipaddr_t answer;
};

static struct dns_query cache[DNS_CACHE];
static uint16_t next_id = 0x4149;

extern const struct ai_net_config *net_config(void);
extern const char *ip_ntoa(ipaddr_t ip, char buf[16]);

/* 把 "www.example.com" 编码成 3www7example3com0 */
static uint32_t encode_name(uint8_t *out, const char *name, uint32_t cap)
{
    uint32_t n = 0;
    const char *p = name;
    while (*p && n + 1 < cap) {
        const char *dot = p;
        while (*dot && *dot != '.') ++dot;
        uint32_t len = (uint32_t)(dot - p);
        if (len > 63 || n + 1 + len + 1 > cap) return 0;
        out[n++] = (uint8_t)len;
        for (uint32_t i = 0; i < len; ++i) out[n++] = (uint8_t)p[i];
        p = *dot ? dot + 1 : dot;
    }
    if (n + 1 > cap) return 0;
    out[n++] = 0;
    return n;
}

static int name_eq(const char *a, const char *b)
{
    while (*a && *b) { if (*a != *b) return 0; ++a; ++b; }
    return *a == *b;
}

static struct dns_query *entry(const char *name, int create)
{
    for (int i = 0; i < DNS_CACHE; ++i)
        if (cache[i].name[0] && name_eq(cache[i].name, name)) return &cache[i];
    if (!create) return (struct dns_query *)0;
    for (int i = 0; i < DNS_CACHE; ++i) {
        if (cache[i].name[0]) continue;
        uint32_t k = 0;
        while (name[k] && k + 1 < DNS_NAME) { cache[i].name[k] = name[k]; ++k; }
        cache[i].name[k] = 0;
        return &cache[i];
    }
    return (struct dns_query *)0;
}

static void dns_callback(ipaddr_t src, uint16_t sport,
                         const uint8_t *data, uint32_t len)
{
    (void)sport;
    if (len < 12) return;
    const struct dns_hdr *h = (const struct dns_hdr *)data;
    uint16_t flags = ntohs(h->flags);
    if (!(flags & 0x8000) || (flags & 0x000f)) return;  /* 非应答或 rcode != 0 */
    uint16_t id = ntohs(h->id);
    struct dns_query *q = (struct dns_query *)0;
    for (int i = 0; i < DNS_CACHE; ++i)
        if (cache[i].pending && cache[i].id == id) { q = &cache[i]; break; }
    if (!q) return;

    uint32_t off = 12;
    /* 跳过问题段：名字(含压缩指针) + qtype/qclass */
    for (uint16_t i = 0; i < ntohs(h->qdcount); ++i) {
        while (off < len) {
            uint8_t c = data[off++];
            if (c == 0 || c >= 0xc0) { if (c >= 0xc0) ++off; break; }
            off += c;
        }
        off += 4;
        if (off > len) return;
    }
    for (uint16_t i = 0; i < ntohs(h->ancount); ++i) {
        while (off < len) {
            uint8_t c = data[off++];
            if (c == 0 || c >= 0xc0) { if (c >= 0xc0) ++off; break; }
            off += c;
        }
        if (off + 10 > len) return;
        uint16_t type = (uint16_t)(data[off] << 8 | data[off + 1]);
        uint16_t rdlen = (uint16_t)(data[off + 8] << 8 | data[off + 9]);
        off += 10;
        if (off + rdlen > len) return;
        if (type == 1 && rdlen == 4) {   /* A 记录 */
            q->answer = AI_IP(data[off], data[off + 1],
                              data[off + 2], data[off + 3]);
            q->pending = 0;
            char b[16];
            console_puts("dns: ");
            console_puts(q->name);
            console_puts(" -> ");
            console_puts(ip_ntoa(q->answer, b));
            console_puts(" (via ");
            console_puts(ip_ntoa(src, b));
            console_puts(")\n");
            return;
        }
        off += rdlen;
    }
    q->pending = 0;                    /* 无 A 记录也结束等待 */
}

static void send_query(struct dns_query *q)
{
    static uint8_t buf[512];
    struct dns_hdr *h = (struct dns_hdr *)buf;
    h->id = htons(q->id);
    h->flags = htons(0x0100);        /* RD */
    h->qdcount = htons(1);
    h->ancount = h->nscount = h->arcount = 0;
    uint32_t n = 12;
    uint32_t got = encode_name(buf + n, q->name, sizeof(buf) - n - 4);
    if (!got) return;
    n += got;
    buf[n++] = 0; buf[n++] = 1;      /* QTYPE = A */
    buf[n++] = 0; buf[n++] = 1;      /* QCLASS = IN */
    udp_bind(q->port, dns_callback);
    udp_send(q->server, DNS_PORT, q->port, buf, n);
}

int dns_resolve_async(const char *name, ipaddr_t server)
{
    struct dns_query *q = entry(name, 1);
    if (!q) return -1;
    if (q->answer) return 0;
    q->id = next_id++;
    q->port = (uint16_t)(50000 + (q->id & 0x3ff));
    q->server = server ? server : net_config()->dns;
    q->pending = 1;
    send_query(q);
    return 0;
}

ipaddr_t dns_result(const char *name)
{
    struct dns_query *q = entry(name, 0);
    return q ? q->answer : 0;
}

void dns_tick(void)
{
    for (int i = 0; i < DNS_CACHE; ++i) {
        if (!cache[i].pending) continue;
        if (++cache[i].age > DNS_TIMEOUT * 3) { cache[i].pending = 0; continue; }
        if ((cache[i].age % DNS_TIMEOUT) == 0) send_query(&cache[i]);
    }
}

void dns_print_cache(void)
{
    console_puts("dns cache:");
    for (int i = 0; i < DNS_CACHE; ++i) {
        if (!cache[i].name[0]) continue;
        char b[16];
        console_puts(" ");
        console_puts(cache[i].name);
        console_puts("=");
        console_puts(cache[i].answer ? ip_ntoa(cache[i].answer, b) : "...");
    }
    console_puts("\n");
}
