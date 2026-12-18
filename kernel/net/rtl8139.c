/* ==========================================================================
 * AI OS —— Realtek RTL8139 PCI 网卡驱动（QEMU -device rtl8139 默认可用）
 *
 *  - PCI 枚举（class 0x02, vendor 0x10ec, device 0x8139）
 *  - 软件复位、读取 IDR0..5 作为 MAC、配置 RCR(AB/AM/APM/AAP)、TCR
 *  - 接收：RBSTART 环形缓冲，CAPR/CBR 指针，包前导 [status:16][len:16]
 *  - 发送：4 个 TSAD/TSD 描述符轮询，OWN 位由硬件清 0 表示完成
 *  - 中断：ISR(ROK/TOK/RER/TER) + PCI IRQ line，配合 IMR
 * ========================================================================== */
#include <stdint.h>
#include <ai/net.h>
#include "netdev.h"
#include "pci.h"
#include "checksum.h"
#include "../pmm.h"
#include "../irq.h"
#include "../console.h"

/* RTL8139 寄存器（相对 I/O BAR0） */
#define R_IDR0      0x00
#define R_TSD0      0x10
#define R_TSAD0     0x20
#define R_RBSTART   0x30
#define R_CR        0x37
#define R_CAPR      0x38
#define R_CBR       0x3a
#define R_IMR       0x3c
#define R_ISR       0x3e
#define R_TCR       0x40
#define R_RCR       0x44
#define R_CONFIG1   0x52
#define R_9346CR    0x50

#define CR_RST  0x10
#define CR_RE   0x08
#define CR_TE   0x04
#define CR_BUFE 0x01

#define TSD_OWN 0x00002000u
#define TSD_TOK 0x00008000u
#define TSD_TER 0x02000000u
#define TSD_SIZE_MASK 0x1fffu

#define ISR_ROK 0x0001
#define ISR_TOK 0x0004
#define ISR_RER 0x0002
#define ISR_TER 0x0008
#define ISR_RXOVW 0x0010
#define ISR_LNKCHG 0x0020

#define RX_WRAP      (8192 + 16)      /* 硬件 WRAP 边界 */
#define RX_RING_SIZE (8192 + 16 + 1500 + 16)  /* 实际分配，>= 12 KiB */
#define TX_SLOT_SIZE 2048

struct rtl_priv {
    uint16_t iobase;
    uint8_t  irq;
    uint8_t  *rx_ring;
    uint8_t  *tx_buf;          /* 4 个连续 2048 字节槽 */
    uint32_t rx_cur;           /* 当前 CAPR 偏移 */
    uint32_t tx_cur;
    volatile int isr_pending;
};

struct netdev *g_netdev;
static struct netdev the_dev;
static struct rtl_priv priv;

static inline void outb(uint16_t p, uint8_t v)
{ __asm__ volatile("outb %b0, %w1" : : "a"(v), "d"(p)); }
static inline uint8_t inb(uint16_t p)
{ uint8_t v; __asm__ volatile("inb %w1, %b0" : "=a"(v) : "d"(p)); return v; }
static inline void outw(uint16_t p, uint16_t v)
{ __asm__ volatile("outw %w0, %w1" : : "a"(v), "d"(p)); }
static inline uint16_t inw(uint16_t p)
{ uint16_t v; __asm__ volatile("inw %w1, %w0" : "=a"(v) : "d"(p)); return v; }
static inline void outl(uint16_t p, uint32_t v)
{ __asm__ volatile("outl %k0, %w1" : : "a"(v), "d"(p)); }
static inline uint32_t inl(uint16_t p)
{ uint32_t v; __asm__ volatile("inl %w1, %k0" : "=a"(v) : "d"(p)); return v; }

static inline void wr8(uint8_t reg, uint8_t v)  { outb(priv.iobase + reg, v); }
static inline uint8_t rd8(uint8_t reg)          { return inb(priv.iobase + reg); }
static inline void wr16(uint8_t reg, uint16_t v){ outw(priv.iobase + reg, v); }
static inline uint16_t rd16(uint8_t reg)        { return inw(priv.iobase + reg); }
static inline void wr32(uint8_t reg, uint32_t v){ outl(priv.iobase + reg, v); }
static inline uint32_t rd32(uint8_t reg)        { return inl(priv.iobase + reg); }

static void rtl_isr(void) { priv.isr_pending = 1; }

static int rtl_send(struct netdev *dev, const void *frame, uint32_t len)
{
    (void)dev;
    if (len < 14 || len > AI_ETH_MTU + 14) return -1;
    uint32_t slot = priv.tx_cur % 4;
    uint8_t tsd_reg = (uint8_t)(R_TSD0 + 4 * slot);
    uint8_t tsad_reg = (uint8_t)(R_TSAD0 + 4 * slot);
    /* OWN=0 表示主机可写该描述符；硬件发送期间置 1，完成后清 0 */
    for (int spin = 0; spin < 100000; ++spin) {
        if (!(rd32(tsd_reg) & TSD_OWN)) break;
        __asm__ volatile("pause");
    }
    if (rd32(tsd_reg) & TSD_OWN) { dev->rx_drops++; return -1; }

    uint8_t *buf = priv.tx_buf + slot * TX_SLOT_SIZE;
    const uint8_t *src = frame;
    for (uint32_t i = 0; i < len; ++i) buf[i] = src[i];
    if (len < 60) for (uint32_t i = len; i < 60; ++i) buf[i] = 0;  /* 最小帧长 */

    wr32(tsad_reg, (uint32_t)(uintptr_t)buf);
    wr32(tsd_reg, len > 60 ? len : 60);   /* OWN=0 立即启动发送 */
    priv.tx_cur++;
    dev->tx_packets++;
    return 0;
}

static uint32_t rtl_recv(struct netdev *dev, void *out, uint32_t cap)
{
    if (rd8(R_CR) & CR_BUFE) {
        /* 缓冲被追上：丢掉积压包，重新对齐 CAPR 后继续 */
        uint32_t cbr2 = rd16(R_CBR);
        priv.rx_cur = cbr2;
        wr16(R_CAPR, (uint16_t)(cbr2 - 0x10));
        wr8(R_CR, CR_RE | CR_TE);
        return 0;
    }
    uint32_t cbr = rd16(R_CBR);
    if (priv.rx_cur == cbr) return 0;
    uint32_t off = priv.rx_cur % RX_WRAP;
    uint8_t *p = priv.rx_ring + off;
    uint16_t status = (uint16_t)(p[0] | (p[1] << 8));
    uint16_t plen   = (uint16_t)(p[2] | (p[3] << 8));

    if (!(status & 0x0001) /* ROK */ || plen < 14 || plen > AI_ETH_MTU + 18) {
        dev->rx_drops++;
        priv.rx_cur = cbr;
        wr16(R_CAPR, (uint16_t)(priv.rx_cur - 0x10));
        return 0;
    }
    uint32_t n = plen - 4;      /* 去掉 CRC，交给以太网层 */
    if (n > cap) n = cap;
    uint8_t *dst = out;
    /* 环形缓冲可能回绕，逐字节拷贝避免引入 libc */
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t j = (off + 4 + i) % RX_WRAP;
        dst[i] = priv.rx_ring[j];
    }
    priv.rx_cur = ((priv.rx_cur + plen + 3) & ~3u) % RX_WRAP;
    wr16(R_CAPR, (uint16_t)(priv.rx_cur - 0x10));
    dev->rx_packets++;
    return n;
}

static void rtl_poll(struct netdev *dev)
{
    (void)dev;
    if (!priv.isr_pending) return;
    priv.isr_pending = 0;
    uint16_t isr = rd16(R_ISR);
    wr16(R_ISR, isr);          /* 写 1 清 */
    if (isr & ISR_RXOVW) {
        wr8(R_CR, CR_RE | CR_TE);   /* 复位接收指针 */
        wr16(R_CAPR, (uint16_t)(priv.rx_cur - 0x10));
    }
}

static int pci_probe(struct pci_dev *d, void *ctx)
{
    struct pci_dev *found = ctx;
    if (d->class_code == PCI_CLASS_NETWORK &&
        d->vendor == 0x10ec && d->device == 0x8139) {
        *found = *d;
        return 1;
    }
    return 0;
}

int rtl8139_init(void)
{
    struct pci_dev d = {0};
    int n = pci_scan(pci_probe, &d);
    if (!d.vendor) {
        console_puts("rtl8139: no RTL8139 NIC found (pci devs: ");
        console_put_u64((uint64_t)n);
        console_puts(")\n");
        return -1;
    }
    uint32_t bar0 = d.bar[0];
    if (!(bar0 & 1u)) { console_puts("rtl8139: BAR0 is MMIO, unsupported\n"); return -1; }
    priv.iobase = (uint16_t)(bar0 & ~3u);
    priv.irq = d.irq_line ? d.irq_line : 11;
    pci_enable_io_busmaster(&d);

    /* 供电/解锁配置寄存器后软复位 */
    wr8(R_CONFIG1, 0x00);
    wr8(R_9346CR, 0xc0);       /* EEM=config, EECS */
    wr8(R_9346CR, 0x00);
    wr8(R_CR, CR_RST);
    for (int i = 0; (rd8(R_CR) & CR_RST) && i < 100000; ++i) __asm__ volatile("pause");

    for (int i = 0; i < 6; ++i) the_dev.mac[i] = rd8((uint8_t)(R_IDR0 + i));

    /* DMA 缓冲必须在 32 位物理地址空间内（RTL8139 为 32-bit PCI 主设备） */
    uint8_t *rx = pmm_alloc(3);                 /* 12 KiB > RX_RING_SIZE */
    uint8_t *tx = pmm_alloc(2);                 /* 8 KiB = 4 x 2048 */
    if (!rx || !tx || (uintptr_t)rx > 0xffffffffULL || (uintptr_t)tx > 0xffffffffULL) {
        console_puts("rtl8139: DMA buffer alloc failed\n");
        return -1;
    }
    priv.rx_ring = rx;
    priv.tx_buf = tx;
    priv.rx_cur = 0;
    priv.tx_cur = 0;
    wr32(R_RBSTART, (uint32_t)(uintptr_t)rx);
    wr16(R_CAPR, (uint16_t)-0x10);             /* CAPR = CBR - 16 初始态 */
    priv.rx_cur = 0;

    wr32(R_RCR, 0x0000000f | (1u << 7));       /* AAP|APM|AM|AB + WRAP */
    wr32(R_TCR, 0x03000600u);                  /* IFG 标准, MXDMA 1024 */
    wr16(R_IMR, ISR_ROK | ISR_TOK | ISR_RER | ISR_TER | ISR_RXOVW | ISR_LNKCHG);
    wr16(R_ISR, 0xffff);
    wr8(R_CR, CR_RE | CR_TE);

    the_dev.name[0] = 'r'; the_dev.name[1] = 't'; the_dev.name[2] = 'l';
    the_dev.name[3] = '8'; the_dev.name[4] = '1'; the_dev.name[5] = '3';
    the_dev.name[6] = '9'; the_dev.name[7] = 0;
    the_dev.mtu = AI_ETH_MTU;
    the_dev.send = rtl_send;
    the_dev.recv = rtl_recv;
    the_dev.poll = rtl_poll;
    the_dev.priv = &priv;
    g_netdev = &the_dev;

    irq_register(priv.irq, rtl_isr);
    console_puts("rtl8139: io=0x");
    console_put_hex(priv.iobase);
    console_puts(" irq=");
    console_put_u64(priv.irq);
    console_puts(" mac=");
    for (int i = 0; i < 6; ++i) {
        console_put_hex(the_dev.mac[i]);
        if (i < 5) console_putc(':');
    }
    console_puts("\n");
    return 0;
}
