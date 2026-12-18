#ifndef AI_KERNEL_NETDEV_H
#define AI_KERNEL_NETDEV_H
#include <stdint.h>

#define NETDEV_NAME 16

struct netdev {
    char name[NETDEV_NAME];
    uint8_t mac[6];
    uint32_t mtu;
    uint32_t rx_packets, tx_packets, rx_drops;
    /* 发送一帧完整以太网包；返回 0 成功 */
    int  (*send)(struct netdev *dev, const void *frame, uint32_t len);
    /* 收包：把帧拷到 buf，返回长度（0 = 无包） */
    uint32_t (*recv)(struct netdev *dev, void *buf, uint32_t cap);
    void (*poll)(struct netdev *dev);
    void *priv;
};

extern struct netdev *g_netdev;
int rtl8139_init(void);        /* PCI 扫描 + 初始化，失败返回 -1 */

#endif
