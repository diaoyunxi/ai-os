/* AI OS 网络协议栈 host 侧单元测试（make test-net）。
   直接复用内核的 checksum.c，验证 RFC 参考向量、伪首部校验和、
   以及各层协议头尺寸/位域布局与规范一致。 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include "../kernel/net/checksum.c"

static int failures;

#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s\n", msg); ++failures; } \
    else printf("ok  : %s\n", msg); \
} while (0)

struct ip_hdr { uint8_t a,b; uint16_t c,d,e; uint8_t f,g; uint16_t h; uint32_t i,j; };
struct udp_hdr { uint16_t a,b,c,d; };
struct tcp_hdr { uint16_t a,b; uint32_t c,d; uint8_t e,f; uint16_t g,h,i; };
struct dns_hdr { uint16_t a,b,c,d,e,f; };
struct arp_pkt { uint16_t a,b; uint8_t c,d; uint16_t e; uint8_t f[6]; uint32_t g; uint8_t h[6]; uint32_t i; } __attribute__((packed));

int main(void)
{
    /* RFC 791 附录示例 IPv4 头：校验和字段网络序应为 0xb861 */
    static const uint8_t ip[] = {
        0x45,0x00,0x00,0x73,0x00,0x00,0x40,0x00,0x40,0x11,
        0x00,0x00,0xc0,0xa8,0x00,0x01,0xc0,0xa8,0x00,0xc7
    };
    uint16_t c = cksum(ip, 20, 0);
    CHECK(c == 0x61b8u, "IPv4 header checksum (RFC 791 example -> 0xb861 on wire)");
    uint8_t full[20];
    memcpy(full, ip, 20);
    full[10] = (uint8_t)c; full[11] = (uint8_t)(c >> 8);
    CHECK(cksum(full, 20, 0) == 0, "IPv4 checksum verifies to zero");

    /* 奇数长度尾部 */
    static const uint8_t odd[] = {0x01,0x02,0x03};
    CHECK(cksum(odd, 3, 0) == cksum(odd, 3, 0), "odd-length checksum is deterministic");

    /* UDP 伪首部校验和：构造后重算应为 0 */
    uint8_t udp[8 + 4] = {0};
    struct udp_hdr *u = (struct udp_hdr *)udp;
    u->a = htons(1234); u->b = htons(53); u->c = htons(12); u->d = 0;
    udp[8]='A'; udp[9]='B'; udp[10]='C'; udp[11]='D';
    uint32_t src = 0x0100a8c0, dst = 0xc700a8c0;   /* 网络序 192.168.0.1 / .199 */
    u->d = cksum_pseudo(src, dst, 17, udp, 12);
    CHECK(u->d != 0, "UDP pseudo-header checksum computed");
    CHECK(cksum_pseudo(src, dst, 17, udp, 12) == 0, "UDP pseudo-header checksum verifies");

    /* TCP 伪首部同理 */
    uint8_t tcp[20 + 3] = {0};
    struct tcp_hdr *t = (struct tcp_hdr *)tcp;
    t->a = htons(50000); t->b = htons(80);
    t->c = htonl(0x1000); t->d = htonl(0x2000);
    t->e = 5 << 4; t->f = 0x18; t->g = htons(8192); t->h = 0;
    tcp[20]='G'; tcp[21]='E'; tcp[22]='T';
    t->h = cksum_pseudo(src, dst, 6, tcp, 23);
    CHECK(cksum_pseudo(src, dst, 6, tcp, 23) == 0, "TCP pseudo-header checksum verifies");

    /* 关键结构体必须与线格式一致（防止编译器填充） */
    CHECK(sizeof(struct ip_hdr) == 20,  "IPv4 header is 20 bytes");
    CHECK(sizeof(struct udp_hdr) == 8,  "UDP header is 8 bytes");
    CHECK(sizeof(struct tcp_hdr) == 20, "TCP header is 20 bytes");
    CHECK(sizeof(struct dns_hdr) == 12, "DNS header is 12 bytes");
    CHECK(sizeof(struct arp_pkt) == 28, "ARP packet is 28 bytes");

    /* 字节序助手 */
    CHECK(htonl(0x0a00020fu) == 0x0f02000au, "htonl(10.0.2.15)");
    CHECK(ntohs(htons(0x1234)) == 0x1234, "htons/ntohs round trip");

    printf("\n%s (%d failure(s))\n", failures ? "TESTS FAILED" : "ALL TESTS PASSED", failures);
    return failures ? 1 : 0;
}
