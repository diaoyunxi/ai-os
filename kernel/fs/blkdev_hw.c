/* ==========================================================================
 * AI OS 磁盘控制器驱动
 *   - ATA/IDE (PIIX3/4, QEMU 默认)：PCI class 0x01/0x01，PIO LBA48，
 *     命令 0x24 READ SECTORS EXT / 0x34 WRITE SECTORS EXT
 *   - AHCI (ICH9/Q35, SATA)：PCI class 0x01/0x06，BAR5(ABAR) MMIO，
 *     每端口 command list / FIS / command table + PRDT，DMA FIS 0x25/0x35
 * 两者统一注册为 struct blkdev；无中断，PIO/DMA 完成均由状态轮询。
 * ========================================================================== */
#include <stdint.h>
#include "blkdev.h"
#include "../net/pci.h"
#include "../pmm.h"
#include "../console.h"

struct ata_priv {
    uint16_t base, ctrl;
    uint8_t  slave;
    int      lba48;
};

#define AHCI_MAX_PORTS 32
struct ahci_port {
    volatile uint32_t *reg;      /* 端口寄存器基址 */
    uint8_t  *clb, *fis, *ct;   /* command list / FIS / command table */
    uint8_t  *bounce;            /* 32 位 DMA 可达的 bounce 缓冲(64 KiB) */
    uint32_t sig;
    int      valid;
};
struct ahci_priv {
    volatile uint32_t *abar;
    struct ahci_port ports[AHCI_MAX_PORTS];
};

static struct ata_priv ata_slots[BLKDEV_MAX];
static struct ahci_priv ahci;

static inline void outb(uint16_t p, uint8_t v)
{ __asm__ volatile("outb %b0, %w1" : : "a"(v), "d"(p)); }
static inline uint8_t inb(uint16_t p)
{ uint8_t v; __asm__ volatile("inb %w1, %b0" : "=a"(v) : "d"(p)); return v; }
static inline void outl(uint16_t p, uint32_t v)
{ __asm__ volatile("outl %k0, %w1" : : "a"(v), "d"(p)); }
static inline uint32_t inl(uint16_t p)
{ uint32_t v; __asm__ volatile("inl %w1, %k0" : "=a"(v) : "d"(p)); return v; }

static inline void insw(uint16_t port, void *buf, uint32_t words)
{
    void *p = buf;
    uint32_t n = words;
    __asm__ volatile("cld; rep insw" : "+D"(p), "+c"(n) : "d"(port) : "memory");
}
static inline void outsw(uint16_t port, const void *buf, uint32_t words)
{
    const void *p = buf;
    uint32_t n = words;
    __asm__ volatile("cld; rep outsw" : "+S"(p), "+c"(n) : "d"(port) : "memory");
}

static void cp(void *d, const void *s, uint32_t n)
{ uint8_t *a = d; const uint8_t *b = s; for (uint32_t i = 0; i < n; ++i) a[i] = b[i]; }

/* ---------------- ATA PIO ---------------- */
#define ATA_DATA   0
#define ATA_ERR    1
#define ATA_COUNT  2
#define ATA_LBALO  3
#define ATA_LBAMID 4
#define ATA_LBAHI  5
#define ATA_DRIVE  6
#define ATA_STATUS 7
#define ATA_CMD    7
#define ATA_ALTST  0

#define SR_BSY 0x80
#define SR_DRQ 0x08
#define SR_ERR 0x01
#define SR_DF  0x20

static void ata_delay(struct ata_priv *a)
{
    for (int i = 0; i < 4; ++i) inb(a->ctrl + ATA_ALTST);
}

static int ata_wait(struct ata_priv *a)
{
    for (int i = 0; i < 1000000; ++i) {
        uint8_t s = inb(a->base + ATA_STATUS);
        if (!(s & SR_BSY)) return (s & (SR_ERR | SR_DF)) ? -1 : 0;
        __asm__ volatile("pause");
    }
    return -1;
}

static int ata_identify(struct ata_priv *a, uint16_t *id)
{
    outb(a->base + ATA_DRIVE, (uint8_t)(0x40 | (a->slave << 4)));
    ata_delay(a);
    outb(a->base + ATA_COUNT, 0);
    outb(a->base + ATA_LBALO, 0);
    outb(a->base + ATA_LBAMID, 0);
    outb(a->base + ATA_LBAHI, 0);
    outb(a->base + ATA_CMD, 0xec);       /* IDENTIFY DEVICE */
    if (inb(a->base + ATA_STATUS) == 0) return -1;
    if (ata_wait(a)) return -1;
    for (int i = 0; i < 4; ++i) {
        uint8_t lo = inb(a->base + ATA_LBAMID), hi = inb(a->base + ATA_LBAHI);
        if (lo || hi) return -1;         /* 不是 ATA 硬盘 */
    }
    for (int spin = 0; spin < 100000; ++spin) {
        uint8_t s = inb(a->base + ATA_STATUS);
        if (s & SR_ERR) return -1;
        if (s & SR_DRQ) break;
        __asm__ volatile("pause");
    }
    insw(a->base + ATA_DATA, id, 256);
    return 0;
}

static void ata_set_lba48(struct ata_priv *a, uint64_t lba, uint16_t count)
{
    outb(a->base + ATA_DRIVE, (uint8_t)(0x40 | (a->slave << 4)));
    outb(a->base + ATA_COUNT, (uint8_t)(count >> 8));    /* count high */
    outb(a->base + ATA_COUNT, (uint8_t)count);            /* count low  */
    outb(a->base + ATA_LBALO,  (uint8_t)(lba >> 24));    /* high */
    outb(a->base + ATA_LBAMID, (uint8_t)(lba >> 32));
    outb(a->base + ATA_LBAHI,  (uint8_t)(lba >> 40));
    outb(a->base + ATA_LBALO,  (uint8_t)lba);            /* low */
    outb(a->base + ATA_LBAMID, (uint8_t)(lba >> 8));
    outb(a->base + ATA_LBAHI,  (uint8_t)(lba >> 16));
}

static int ata_io(struct blkdev *d, uint64_t lba, uint32_t n,
                  void *buf, int writing)
{
    struct ata_priv *a = d->priv;
    uint32_t done = 0;
    while (done < n) {
        uint64_t cur = lba + done;
        if (cur >> 48) return -1;
        /* 一条 LBA48 命令最多搬运 256 个扇区；此前硬编码 1，导致 186 KiB
           ELF 要发 365 次独立 PIO 命令，在 QEMU 里拖过冒烟超时窗口。 */
        uint32_t chunk = n - done;
        if (chunk > 256) chunk = 256;
        if (ata_wait(a)) return -1;
        ata_set_lba48(a, cur, (uint16_t)chunk);   /* 256 -> count low 0 */
        outb(a->base + ATA_CMD, writing ? 0x34 : 0x24);
        if (ata_wait(a)) return -1;
        for (uint32_t k = 0; k < chunk; ++k) {
            uint8_t st = 0;
            for (int spin = 0; spin < 100000; ++spin) {
                st = inb(a->base + ATA_STATUS);
                if (st & SR_ERR) return -1;
                if (st & SR_DRQ) break;
                __asm__ volatile("pause");
                if (spin == 99999) return -1;
            }
            uint8_t *p = (uint8_t *)buf + (done + k) * d->sector_size;
            if (writing) outsw(a->base + ATA_DATA, p, d->sector_size / 2);
            else insw(a->base + ATA_DATA, p, d->sector_size / 2);
            if (writing && ata_wait(a)) return -1;
        }
        done += chunk;
    }
    return 0;
}
static int ata_read(struct blkdev *d, uint64_t lba, uint32_t n, void *buf)
{ return ata_io(d, lba, n, buf, 0); }
static int ata_write(struct blkdev *d, uint64_t lba, uint32_t n, const void *buf)
{ return ata_io(d, lba, n, (void *)buf, 1); }

static int ata_probe_one(uint16_t base, uint16_t ctrl, uint8_t slave)
{
    static uint16_t id[256];
    struct ata_priv *a = &ata_slots[g_blkdev_count < BLKDEV_MAX ? g_blkdev_count : 0];
    a->base = base; a->ctrl = ctrl; a->slave = slave; a->lba48 = 0;
    if (ata_identify(a, id)) return -1;
    a->lba48 = (id[83] & (1u << 10)) != 0;
    uint64_t sectors;
    if (a->lba48) {
        sectors = (uint64_t)id[100] | ((uint64_t)id[101] << 16) |
                  ((uint64_t)id[102] << 32) | ((uint64_t)id[103] << 48);
    } else {
        sectors = (uint64_t)id[60] | ((uint64_t)id[61] << 16);
    }
    if (!sectors) return -1;
    char name[16];
    name[0]='h'; name[1]='d'; name[2]=(char)('0' + g_blkdev_count); name[3]=0;
    int r = blkdev_register(name, sectors, 512, ata_read, ata_write, a);
    if (r >= 0) {
        console_puts("ata: "); console_puts(name);
        console_puts(" io="); console_put_hex(base);
        console_puts(slave ? " slave" : " master");
        console_puts(" lba48="); console_put_u64((uint64_t)a->lba48);
        console_puts(" sectors="); console_put_u64(sectors);
        console_puts("\n");
    }
    return r;
}

static int ata_pci_probe(struct pci_dev *d, void *ctx)
{
    int *found = ctx;
    if (d->class_code != 0x01 || d->subclass != 0x01) return 0;
    uint16_t b0 = (uint16_t)(d->bar[0] & ~3u), b1 = (uint16_t)(d->bar[1] & ~3u);
    uint16_t b2 = (uint16_t)(d->bar[2] & ~3u), b3 = (uint16_t)(d->bar[3] & ~3u);
    if (!b0) b0 = 0x1f0;
    if (!b1) b1 = 0x3f6;
    if (!b2) b2 = 0x170;
    if (!b3) b3 = 0x376;
    ata_probe_one(b0, b1, 0);
    ata_probe_one(b2, b3, 0);
    ata_probe_one(b0, b1, 1);
    ata_probe_one(b2, b3, 1);
    ++*found;
    return 0;
}

/* ---------------- AHCI ---------------- */
#define AHCI_CAP   0x00
#define AHCI_GHC   0x04
#define AHCI_PI    0x0c
#define PORT_CLB   0x00
#define PORT_FB    0x08
#define PORT_IS    0x10
#define PORT_IE    0x14
#define PORT_CMD   0x18
#define PORT_TFD   0x20
#define PORT_SIG   0x24
#define PORT_SSTS  0x28
#define PORT_SERR  0x30
#define PORT_CI    0x38
#define PORT_BASE  0x100
#define PORT_STRIDE 0x80

#define CMD_ST  0x00000001u
#define CMD_FRE 0x00000010u
#define CMD_FR  0x00000008u
#define CMD_CR  0x00008000u

static inline uint32_t mmio_r(volatile uint32_t *b, uint32_t off)
{ return b[off / 4]; }
static inline void mmio_w(volatile uint32_t *b, uint32_t off, uint32_t v)
{ b[off / 4] = v; }

static void ahci_stop_port(struct ahci_port *p)
{
    uint32_t cmd = mmio_r(p->reg, PORT_CMD);
    cmd &= ~(CMD_ST | CMD_FRE);
    mmio_w(p->reg, PORT_CMD, cmd);
    for (int i = 0; i < 100000 && (mmio_r(p->reg, PORT_CMD) & (CMD_CR | CMD_FR)); ++i)
        __asm__ volatile("pause");
}

static int ahci_port_init(struct ahci_priv *a, int i)
{
    struct ahci_port *p = &a->ports[i];
    p->reg = (volatile uint32_t *)((uint8_t *)a->abar + PORT_BASE + i * PORT_STRIDE);
    uint32_t ssts = mmio_r(p->reg, PORT_SSTS);
    if ((ssts & 0xf) != 3 || !((ssts >> 8) & 0xf)) return -1;  /* 无设备/未激活 */
    ahci_stop_port(p);
    /* command list 1 KiB(对齐)、FIS 256 B、command table 256 B + PRDT、bounce 64 KiB */
    uint8_t *mem = pmm_alloc(18);         /* 72 KiB */
    if (!mem || (uintptr_t)mem > 0xffffffffULL) return -1;
    p->clb = mem;                        /* 0..1023 */
    p->fis = mem + 1024;                 /* 1024..1279 */
    p->ct  = mem + 1280;                 /* 1280..1535 (128 对齐) */
    p->bounce = mem + 1536;              /* 64 KiB */
    mmio_w(p->reg, PORT_CLB, (uint32_t)(uintptr_t)p->clb);
    mmio_w(p->reg, PORT_CLB + 4, 0);
    mmio_w(p->reg, PORT_FB, (uint32_t)(uintptr_t)p->fis);
    mmio_w(p->reg, PORT_FB + 4, 0);
    mmio_w(p->reg, PORT_SERR, 0xffffffffu);
    mmio_w(p->reg, PORT_IS, 0xffffffffu);
    mmio_w(p->reg, PORT_IE, 0);
    mmio_w(p->reg, PORT_CMD, mmio_r(p->reg, PORT_CMD) | CMD_FRE);
    mmio_w(p->reg, PORT_CMD, mmio_r(p->reg, PORT_CMD) | CMD_ST);
    p->sig = mmio_r(p->reg, PORT_SIG);
    p->valid = 1;
    return 0;
}

/* 一次 DMA 读写（n <= 128 扇区 / 64 KiB），buf 为调用者内存 */
static int ahci_xfer(struct ahci_port *p, uint64_t lba, uint32_t n,
                     uint8_t *buf, int writing, uint32_t sec_size)
{
    if (!n || (uint64_t)n * sec_size > 65536) return -1;
    uint32_t bytes = n * sec_size;
    if (writing) cp(p->bounce, buf, bytes);

    uint8_t zero[256];
    for (int i = 0; i < 256; ++i) zero[i] = 0;
    /* command table: 0..63 CFIS, 64..127 reserved, 128.. PRDT */
    for (int i = 0; i < 256; ++i) p->ct[i] = 0;
    uint8_t *f = p->ct;
    f[0] = 0x27;                        /* FIS_TYPE_REG_H2D */
    f[1] = 0x80;                        /* C = command */
    f[2] = writing ? 0x35 : 0x25;       /* WRITE/READ DMA EXT */
    f[3] = 0;                           /* features */
    f[4] = (uint8_t)lba; f[5] = (uint8_t)(lba >> 8); f[6] = (uint8_t)(lba >> 16);
    f[7] = 0x40;                        /* device: LBA mode */
    f[8] = (uint8_t)(lba >> 24); f[9] = (uint8_t)(lba >> 32); f[10] = (uint8_t)(lba >> 40);
    f[11] = 0;                          /* features exp */
    f[12] = (uint8_t)n; f[13] = (uint8_t)(n >> 8);
    f[14] = 0; f[15] = 0;
    /* PRDT 一项 */
    uint8_t *prdt = p->ct + 0x80;
    uint64_t phys = (uint64_t)(uintptr_t)p->bounce;
    for (int i = 0; i < 8; ++i) prdt[i] = (uint8_t)(phys >> (8*i));
    uint32_t dbc = (bytes - 1) | 0x80000000u;   /* IOC */
    for (int i = 0; i < 4; ++i) prdt[12+i] = (uint8_t)(dbc >> (8*i));

    /* command header 0 */
    uint32_t *ch = (uint32_t *)p->clb;
    for (int i = 0; i < 8; ++i) ch[i] = 0;
    ch[0] = 5 | (writing ? (1u << 6) : 0) | (1u << 16);  /* CFL=5, W, PRDTL=1 */
    ch[2] = (uint32_t)(uintptr_t)p->ct;
    ch[3] = 0;

    mmio_w(p->reg, PORT_SERR, 0xffffffffu);
    mmio_w(p->reg, PORT_CI, 1u << 0);
    for (int spin = 0; spin < 2000000; ++spin) {
        if (!(mmio_r(p->reg, PORT_CI) & 1u)) break;
        __asm__ volatile("pause");
        if (spin == 1999999) return -1;
    }
    uint32_t tfd = mmio_r(p->reg, PORT_TFD);
    if (tfd & 0x00000100u /* STS ERR */) return -1;
    if (mmio_r(p->reg, PORT_SERR) & 0x00000400u) return -1;
    if (!writing) cp(buf, p->bounce, bytes);
    (void)zero;
    return 0;
}

static int ahci_io(struct blkdev *d, uint64_t lba, uint32_t n,
                   void *buf, int writing)
{
    struct ahci_port *p = d->priv;
    uint32_t done = 0;
    uint8_t *b = buf;
    while (done < n) {
        uint32_t chunk = n - done > 128 ? 128 : n - done;
        if (ahci_xfer(p, lba + done, chunk, b + done * d->sector_size,
                      writing, d->sector_size)) return -1;
        done += chunk;
    }
    return 0;
}
static int ahci_read(struct blkdev *d, uint64_t lba, uint32_t n, void *buf)
{ return ahci_io(d, lba, n, buf, 0); }
static int ahci_write(struct blkdev *d, uint64_t lba, uint32_t n, const void *buf)
{ return ahci_io(d, lba, n, (void *)buf, 1); }

static uint64_t ahci_identify_capacity(struct ahci_port *p)
{
    /* IDENTIFY DEVICE (0xEC) 经 command FIS：读取 word 100..103 得 LBA48 容量 */
    static uint8_t buf[512];
    uint8_t *ct = p->ct;
    for (int i = 0; i < 256; ++i) ct[i] = 0;
    ct[0] = 0x27; ct[1] = 0x80; ct[2] = 0xec; ct[7] = 0x40;
    uint8_t *prdt = ct + 0x80;
    uint64_t phys = (uint64_t)(uintptr_t)p->bounce;
    for (int i = 0; i < 8; ++i) prdt[i] = (uint8_t)(phys >> (8*i));
    uint32_t dbc = 511 | 0x80000000u;
    for (int i = 0; i < 4; ++i) prdt[12+i] = (uint8_t)(dbc >> (8*i));
    uint32_t *ch = (uint32_t *)p->clb;
    for (int i = 0; i < 8; ++i) ch[i] = 0;
    ch[0] = 5 | (1u << 5) | (1u << 16);   /* CFL=5, ATAPI=0, PIO(a=0), PRDTL=1 */
    ch[2] = (uint32_t)(uintptr_t)ct; ch[3] = 0;
    mmio_w(p->reg, PORT_CI, 1u);
    for (int spin = 0; spin < 2000000; ++spin) {
        if (!(mmio_r(p->reg, PORT_CI) & 1u)) break;
        __asm__ volatile("pause");
    }
    if (mmio_r(p->reg, PORT_TFD) & 0x100u) return 0;
    cp(buf, p->bounce, 512);
    uint16_t *w = (uint16_t *)buf;
    uint64_t s = (uint64_t)w[100] | ((uint64_t)w[101] << 16) |
                 ((uint64_t)w[102] << 32) | ((uint64_t)w[103] << 48);
    return s ? s : ((uint64_t)w[60] | ((uint64_t)w[61] << 16));
}

static int ahci_pci_probe(struct pci_dev *d, void *ctx)
{
    int *found = ctx;
    if (d->class_code != 0x01 || d->subclass != 0x06 || d->prog_if != 0x01) return 0;
    if (!(d->bar[5] & ~0xfu)) return 0;
    ahci.abar = (volatile uint32_t *)(uintptr_t)(d->bar[5] & ~0xfu);
    pci_enable_io_busmaster(d);
    mmio_w(ahci.abar, AHCI_GHC, mmio_r(ahci.abar, AHCI_GHC) | (1u << 31)); /* AE */
    uint32_t pi = mmio_r(ahci.abar, AHCI_PI);
    for (int i = 0; i < AHCI_MAX_PORTS; ++i) {
        if (!(pi & (1u << i))) continue;
        if (ahci_port_init(&ahci, i)) continue;
        uint64_t sectors = ahci_identify_capacity(&ahci.ports[i]);
        if (!sectors) { ahci.ports[i].valid = 0; continue; }
        char name[16];
        name[0]='s'; name[1]='d'; name[2]=(char)('0' + g_blkdev_count); name[3]=0;
        int r = blkdev_register(name, sectors, 512, ahci_read, ahci_write,
                                &ahci.ports[i]);
        if (r >= 0) {
            console_puts("ahci: "); console_puts(name);
            console_puts(" port="); console_put_u64((uint64_t)i);
            console_puts(" sig="); console_put_hex(ahci.ports[i].sig);
            console_puts(" sectors="); console_put_u64(sectors);
            console_puts("\n");
        }
    }
    ++*found;
    return 0;
}

int blkdev_hw_init(void)
{
    int found = 0;
    pci_scan(ata_pci_probe, &found);
    pci_scan(ahci_pci_probe, &found);
    return found;
}
