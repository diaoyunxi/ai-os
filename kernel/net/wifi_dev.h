#ifndef AI_KERNEL_WIFI_DEV_H
#define AI_KERNEL_WIFI_DEV_H
#include <stdint.h>

/* 无线网卡设备抽象：管理与数据帧收发、信道设置。
   真实射频驱动（PCI/USB 802.11 控制器）实现该接口即可接入 supplicant。 */
struct wifi_dev {
    char     name[16];
    uint8_t  mac[6];
    uint32_t rx_packets, tx_packets, rx_drops;
    int    (*tx)(struct wifi_dev *d, const uint8_t *frame, uint32_t len);
    uint32_t (*rx)(struct wifi_dev *d, uint8_t *buf, uint32_t cap);
    int    (*set_channel)(struct wifi_dev *d, int channel);
    void    *priv;
};

extern struct wifi_dev *g_wifi_dev;

/* 无射频硬件时使用的回环模拟 AP（QEMU 与 CI 中提供完整协议验证） */
int wifi_sim_init(void);
void wifi_sim_set_psk(const char *psk);
/* PCI 扫描 802.11 控制器（class 0x02 / subclass 0x80），返回找到数量 */
int wifi_hw_probe(void);
const char *wifi_hw_name(void);

#endif
