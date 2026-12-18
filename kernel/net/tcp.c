/* ==========================================================================
 * RFC 793 / 1122 TCP：连接状态机、三次握手、序号/确认、PSH/ACK 数据、
 * FIN 四次挥手、TIME_WAIT、超时重传、RST 处理、被动打开(listen)。
 *
 * 当前实现为"单段在飞 + 固定窗口 8192"，未实现拥塞控制、SACK、滑窗流控、
 * 乱序重组与保活；这些留给调度/内存管理完善后的后续阶段。
 * ========================================================================== */
#include <stdint.h>
#include <ai/net.h>
#include "checksum.h"
#include "../console.h"

#define TCP_FIN 0x01
#define TCP_SYN 0x02
#define TCP_RST 0x04
#define TCP_PSH 0x08
#define TCP_ACK 0x10
#define TCP_WINDOW 8192
#define TCP_MAX_CONN 8
#define TCP_SEG_MAX 1460
#define TCP_RETRY_TICKS 100          /* 1s @100Hz */
#define TCP_MAX_RETRY 5
#define TCP_TIMEWAIT_TICKS 200       /* 2s */

struct tcp_hdr {
    uint16_t sport, dport;
    uint32_t seq, ack;
    uint8_t  off_res;              /* 高 4 位 = 数据偏移(32位字) */
    uint8_t  flags;
    uint16_t window, csum, urg;
} __attribute__((packed));

enum tcp_state {
    TS_CLOSED = 0, TS_LISTEN, TS_SYN_SENT, TS_SYN_RCVD, TS_ESTABLISHED,
    TS_FIN_WAIT_1, TS_FIN_WAIT_2, TS_CLOSE_WAIT, TS_LAST_ACK, TS_TIME_WAIT
};

struct ai_tcp_conn {
    int used, state;
    ipaddr_t dst;
    uint16_t dport, sport;
    uint32_t iss, irs, snd_nxt, snd_una, rcv_nxt;
    tcp_data_cb_t cb;
    int is_listener;
    /* 单段在飞的重传缓冲 */
    uint8_t  txbuf[TCP_SEG_MAX];
    uint32_t txlen;
    uint8_t  txflags;
    uint32_t retries, age, tw_age;
};

static struct ai_tcp_conn conns[TCP_MAX_CONN];
static uint16_t ephemeral = 49152;

extern const struct ai_net_config *net_config(void);
extern uint64_t irq_ticks(void);

static struct ai_tcp_conn *alloc_conn(void)
{
    for (int i = 0; i < TCP_MAX_CONN; ++i)
        if (!conns[i].used) {
            struct ai_tcp_conn *c = &conns[i];
            for (uint32_t k = 0; k < sizeof(*c); ++k) ((uint8_t *)c)[k] = 0;
            c->used = 1;
            return c;
        }
    return (struct ai_tcp_conn *)0;
}

static void release(struct ai_tcp_conn *c) { c->used = 0; c->state = TS_CLOSED; }

static uint32_t make_iss(void)
{
    return (uint32_t)(irq_ticks() * 2654435761u + 0x41494f53u);
}

/* 组装并发送一个 TCP 段；payload 为空时是纯控制/确认段 */
static void tcp_tx(struct ai_tcp_conn *c, uint8_t flags,
                   const void *data, uint32_t len)
{
    static uint8_t buf[20 + TCP_SEG_MAX];
    struct tcp_hdr *h = (struct tcp_hdr *)buf;
    h->sport = htons(c->sport);
    h->dport = htons(c->dport);
    h->seq = htonl(c->snd_nxt);
    h->ack = htonl((flags & TCP_ACK) ? c->rcv_nxt : 0);
    h->off_res = 5 << 4;
    h->flags = flags;
    h->window = htons(TCP_WINDOW);
    h->csum = 0;
    h->urg = 0;
    if (len > TCP_SEG_MAX) len = TCP_SEG_MAX;
    const uint8_t *p = data;
    for (uint32_t i = 0; i < len; ++i) buf[20 + i] = p[i];
    uint32_t n = 20 + len;
    const struct ai_net_config *cfg = net_config();
    h->csum = cksum_pseudo(htonl(cfg->ip), htonl(c->dst),
                           AI_IP_PROTO_TCP, buf, n);
    ip_send(c->dst, AI_IP_PROTO_TCP, buf, n);
    /* SYN/FIN 各占一个序号 */
    uint32_t advance = len + ((flags & (TCP_SYN | TCP_FIN)) ? 1u : 0u);
    c->snd_nxt += advance;
    if (advance) {
        c->txlen = len;
        c->txflags = flags;
        for (uint32_t i = 0; i < len; ++i) c->txbuf[i] = buf[20 + i];
        c->retries = 0;
        c->age = 0;
    }
}

struct ai_tcp_conn *tcp_connect(ipaddr_t dst, uint16_t dport,
                                uint16_t sport, tcp_data_cb_t cb)
{
    struct ai_tcp_conn *c = alloc_conn();
    if (!c) return (struct ai_tcp_conn *)0;
    c->dst = dst; c->dport = dport;
    c->sport = sport ? sport : ephemeral++;
    c->cb = cb;
    c->state = TS_SYN_SENT;
    c->iss = make_iss();
    c->snd_nxt = c->iss;
    c->snd_una = c->iss;
    tcp_tx(c, TCP_SYN, (const void *)0, 0);
    console_puts("tcp: SYN -> "); console_put_hex(dst);
    console_puts(":"); console_put_u64(dport); console_puts("\n");
    return c;
}

int tcp_listen(uint16_t port, tcp_data_cb_t cb)
{
    struct ai_tcp_conn *c = alloc_conn();
    if (!c) return -1;
    c->state = TS_LISTEN;
    c->sport = port;
    c->is_listener = 1;
    c->cb = cb;
    return 0;
}

static struct ai_tcp_conn *match(ipaddr_t src, uint16_t sport, uint16_t dport)
{
    for (int i = 0; i < TCP_MAX_CONN; ++i) {
        struct ai_tcp_conn *c = &conns[i];
        if (!c->used || c->sport != dport) continue;
        if (c->state == TS_LISTEN || (c->dst == src && c->dport == sport))
            return c;
    }
    return (struct ai_tcp_conn *)0;
}

int tcp_send(struct ai_tcp_conn *c, const void *data, uint32_t len)
{
    if (!c || !c->used) return -1;
    if (c->state != TS_ESTABLISHED && c->state != TS_CLOSE_WAIT) return -1;
    if (c->snd_una != c->snd_nxt) return -1;       /* 上一段还没确认 */
    tcp_tx(c, TCP_PSH | TCP_ACK, data, len);
    return (int)len;
}

int tcp_close(struct ai_tcp_conn *c)
{
    if (!c || !c->used) return -1;
    if (c->state == TS_ESTABLISHED) {
        tcp_tx(c, TCP_FIN | TCP_ACK, (const void *)0, 0);
        c->state = TS_FIN_WAIT_1;
        return 0;
    }
    if (c->state == TS_CLOSE_WAIT) {
        tcp_tx(c, TCP_FIN | TCP_ACK, (const void *)0, 0);
        c->state = TS_LAST_ACK;
        return 0;
    }
    release(c);
    return 0;
}

int tcp_established(const struct ai_tcp_conn *c)
{ return c && c->used && c->state == TS_ESTABLISHED; }

/* 被动打开的 SYN：克隆监听者，回复 SYN|ACK */
static void handle_listen(struct ai_tcp_conn *l, ipaddr_t src,
                          uint16_t sport, const struct tcp_hdr *h)
{
    struct ai_tcp_conn *c = alloc_conn();
    if (!c) return;
    c->dst = src; c->dport = sport; c->sport = l->sport;
    c->cb = l->cb;
    c->state = TS_SYN_RCVD;
    c->irs = ntohl(h->seq);
    c->rcv_nxt = c->irs + 1;
    c->iss = make_iss();
    c->snd_nxt = c->iss;
    c->snd_una = c->iss;
    tcp_tx(c, TCP_SYN | TCP_ACK, (const void *)0, 0);
    console_puts("tcp: passive open, SYN|ACK sent\n");
}

void tcp_receive(ipaddr_t src, const uint8_t *p, uint32_t len)
{
    if (len < 20) return;
    const struct tcp_hdr *h = (const struct tcp_hdr *)p;
    uint32_t off = (h->off_res >> 4) * 4;
    if (off < 20 || off > len || len > 1500) return;
    const struct ai_net_config *cfg = net_config();
    if (cksum_pseudo(htonl(src), htonl(cfg->ip),
                     AI_IP_PROTO_TCP, p, len) != 0) return;

    uint16_t sport = ntohs(h->sport), dport = ntohs(h->dport);
    struct ai_tcp_conn *c = match(src, sport, dport);
    if (!c) {
        /* 对未知连接回复 RST，符合 RFC 793 */
        struct ai_tcp_conn tmp = {0};
        tmp.dst = src; tmp.dport = sport; tmp.sport = dport;
        tmp.rcv_nxt = ntohl(h->seq) + 1;
        tmp.snd_nxt = (h->flags & TCP_ACK) ? ntohl(h->ack) : 0;
        tcp_tx(&tmp, TCP_RST | TCP_ACK, (const void *)0, 0);
        return;
    }
    if (c->state == TS_LISTEN) {
        if (h->flags & TCP_SYN) handle_listen(c, src, sport, h);
        return;
    }

    uint32_t seq = ntohl(h->seq), ack = ntohl(h->ack);
    uint32_t seg_len = len - off;
    uint8_t flags = h->flags;

    if (flags & TCP_RST) { release(c); return; }

    /* 处理 ACK：释放单段在飞的重传缓冲 */
    if ((flags & TCP_ACK) && c->snd_una != c->snd_nxt && ack == c->snd_nxt) {
        c->snd_una = ack;
        c->txlen = 0;
        c->retries = 0;
    }

    switch (c->state) {
    case TS_SYN_SENT:
        if ((flags & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK)) {
            c->irs = seq;
            c->rcv_nxt = seq + 1;
            c->snd_una = ack;
            c->state = TS_ESTABLISHED;
            c->txlen = 0;
            tcp_tx(c, TCP_ACK, (const void *)0, 0);
            console_puts("tcp: ESTABLISHED\n");
            if (c->cb) c->cb(c, (const uint8_t *)0, 0);   /* 连接建立通知 */
        }
        return;
    case TS_SYN_RCVD:
        if (flags & TCP_ACK) { c->state = TS_ESTABLISHED; c->snd_una = ack; }
        else return;
        break;
    default:
        break;
    }

    if (c->state == TS_ESTABLISHED || c->state == TS_CLOSE_WAIT) {
        if (seg_len && seq == c->rcv_nxt) {
            c->rcv_nxt += seg_len;
            if (c->cb) c->cb(c, p + off, seg_len);
            tcp_tx(c, TCP_ACK, (const void *)0, 0);
        } else if (flags & (TCP_SYN | TCP_FIN)) {
            /* 无数据但带控制标志，仍需推进序号 */
        }
        if (flags & TCP_FIN) {
            c->rcv_nxt++;
            c->state = TS_CLOSE_WAIT;
            tcp_tx(c, TCP_ACK, (const void *)0, 0);
            console_puts("tcp: peer FIN, CLOSE_WAIT\n");
        }
        return;
    }
    if (c->state == TS_FIN_WAIT_1) {
        if ((flags & TCP_ACK) && ack == c->snd_nxt) c->state = TS_FIN_WAIT_2;
        if (flags & TCP_FIN) {
            c->rcv_nxt++;
            tcp_tx(c, TCP_ACK, (const void *)0, 0);
            c->state = TS_TIME_WAIT;
            c->tw_age = 0;
        }
        return;
    }
    if (c->state == TS_FIN_WAIT_2) {
        if (flags & TCP_FIN) {
            c->rcv_nxt++;
            tcp_tx(c, TCP_ACK, (const void *)0, 0);
            c->state = TS_TIME_WAIT;
            c->tw_age = 0;
        }
        return;
    }
    if (c->state == TS_LAST_ACK) {
        if (flags & TCP_ACK) release(c);
        return;
    }
}

void tcp_tick(void)
{
    for (int i = 0; i < TCP_MAX_CONN; ++i) {
        struct ai_tcp_conn *c = &conns[i];
        if (!c->used || c->state == TS_LISTEN) continue;
        if (c->state == TS_TIME_WAIT) {
            if (++c->tw_age > TCP_TIMEWAIT_TICKS) release(c);
            continue;
        }
        if (c->snd_una == c->snd_nxt) continue;      /* 无未确认段 */
        if (++c->age < TCP_RETRY_TICKS) continue;
        c->age = 0;
        if (++c->retries > TCP_MAX_RETRY) {
            console_puts("tcp: retransmit limit, closing\n");
            release(c);
            continue;
        }
        /* SYN 重传需从 iss 重发；其它段从 snd_una 重发 */
        uint32_t saved = c->snd_nxt, retries = c->retries;
        c->snd_nxt = c->snd_una;
        tcp_tx(c, c->txflags, c->txlen ? c->txbuf : (const void *)0, c->txlen);
        c->retries = retries;       /* tcp_tx 会重置，这里恢复重传计数 */
        c->snd_nxt = saved;
    }
}
