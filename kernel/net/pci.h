#ifndef AI_KERNEL_PCI_H
#define AI_KERNEL_PCI_H
#include <stdint.h>

#define PCI_CONFIG_ADDR 0xcf8
#define PCI_CONFIG_DATA 0xcfc
#define PCI_CLASS_NETWORK 0x02

struct pci_dev {
    uint8_t bus, slot, func;
    uint16_t vendor, device;
    uint8_t class_code, subclass, prog_if, irq_line;
    uint32_t bar[6];
};

/* 扫描总线 0，回调每个设备；返回找到数量 */
int pci_scan(int (*cb)(struct pci_dev *dev, void *ctx), void *ctx);
uint32_t pci_read(struct pci_dev *dev, uint8_t reg);
void pci_write(struct pci_dev *dev, uint8_t reg, uint32_t val);
void pci_enable_io_busmaster(struct pci_dev *dev);
const char *pci_class_name(uint8_t cls);

#endif
