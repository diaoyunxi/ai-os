/* PCI 配置机制 #1（I/O 端口 0xCF8/0xCFC），仅扫总线 0，足够 QEMU 网卡 */
#include "pci.h"

static inline void outl(uint16_t p, uint32_t v)
{ __asm__ volatile("outl %k0, %w1" : : "a"(v), "d"(p)); }
static inline uint32_t inl(uint16_t p)
{ uint32_t v; __asm__ volatile("inl %w1, %k0" : "=a"(v) : "d"(p)); return v; }
static inline void outb(uint16_t p, uint8_t v)
{ __asm__ volatile("outb %b0, %w1" : : "a"(v), "d"(p)); }
static inline uint8_t inb(uint16_t p)
{ uint8_t v; __asm__ volatile("inb %w1, %b0" : "=a"(v) : "d"(p)); return v; }

static inline uint32_t pci_addr(uint8_t bus, uint8_t slot, uint8_t func, uint8_t reg)
{
    return 0x80000000u | ((uint32_t)bus << 16) | ((uint32_t)slot << 11) |
           ((uint32_t)func << 8) | (reg & 0xfc);
}

uint32_t pci_read(struct pci_dev *dev, uint8_t reg)
{
    outl(PCI_CONFIG_ADDR, pci_addr(dev->bus, dev->slot, dev->func, reg));
    return inl(PCI_CONFIG_DATA);
}

void pci_write(struct pci_dev *dev, uint8_t reg, uint32_t val)
{
    outl(PCI_CONFIG_ADDR, pci_addr(dev->bus, dev->slot, dev->func, reg));
    outl(PCI_CONFIG_DATA, val);
}

void pci_enable_io_busmaster(struct pci_dev *dev)
{
    uint32_t cmd = pci_read(dev, 0x04) & 0xffff;
    pci_write(dev, 0x04, cmd | 0x0005u);      /* I/O Space | Bus Master */
}

int pci_scan(int (*cb)(struct pci_dev *dev, void *ctx), void *ctx)
{
    int found = 0;
    for (uint16_t slot = 0; slot < 32; ++slot) {
        for (uint8_t func = 0; func < 8; ++func) {
            struct pci_dev d = {0};
            d.bus = 0; d.slot = (uint8_t)slot; d.func = func;
            uint32_t id = pci_read(&d, 0x00);
            if (id == 0xffffffffu || !(id & 0xffff)) {
                /* func 0 不存在说明整个 slot 空；其余 func 逐一试即可 */
                if (func == 0) break;
                continue;
            }
            d.vendor = (uint16_t)id;
            d.device = (uint16_t)(id >> 16);
            uint32_t cls = pci_read(&d, 0x08);
            d.class_code = (uint8_t)(cls >> 24);
            d.subclass   = (uint8_t)(cls >> 16);
            d.prog_if    = (uint8_t)(cls >> 8);
            uint32_t bir = pci_read(&d, 0x0c);
            uint8_t header_type = (uint8_t)((bir >> 16) & 0x7f);
            uint8_t multifunction = (uint8_t)((bir >> 23) & 1);
            bir = pci_read(&d, 0x3c);
            d.irq_line = (uint8_t)bir;
            for (int i = 0; i < 6; ++i)
                d.bar[i] = pci_read(&d, (uint8_t)(0x10 + 4 * i));
            ++found;
            if (cb && cb(&d, ctx)) return found;
            /* PIIX3/4 的 IDE 控制器在 00:01.1（func 1），只扫 func 0 会
               完全看不到磁盘控制器，导致 fs: devices=0。多功能位决定是否继续。 */
            (void)header_type;
            if (func == 0 && !multifunction) break;
        }
    }
    return found;
}

const char *pci_class_name(uint8_t cls)
{
    switch (cls) {
    case 0x00: return "unclassified";
    case 0x01: return "mass storage";
    case 0x02: return "network";
    case 0x03: return "display";
    case 0x04: return "multimedia";
    case 0x06: return "bridge";
    case 0x0c: return "serial bus";
    default:   return "other";
    }
}
