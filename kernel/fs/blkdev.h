#ifndef AI_KERNEL_BLKDEV_H
#define AI_KERNEL_BLKDEV_H
#include <stdint.h>

#define BLKDEV_MAX 16

struct blkdev {
    char     name[16];
    uint64_t sectors;
    uint32_t sector_size;
    int    (*read)(struct blkdev *d, uint64_t lba, uint32_t n, void *buf);
    int    (*write)(struct blkdev *d, uint64_t lba, uint32_t n, const void *buf);
    void   (*poll)(struct blkdev *d);
    void    *priv;
};

extern struct blkdev g_blkdevs[BLKDEV_MAX];
extern int g_blkdev_count;

int blkdev_register(const char *name, uint64_t sectors, uint32_t sec_size,
                    int (*rd)(struct blkdev *, uint64_t, uint32_t, void *),
                    int (*wr)(struct blkdev *, uint64_t, uint32_t, const void *),
                    void *priv);
/* 内存回环盘：host 单元测试与内核自检共用 */
int blkdev_add_ramdisk(const char *name, void *mem, uint64_t bytes, uint32_t sec_size);
int blkdev_read(int idx, uint64_t lba, uint32_t n, void *buf);
int blkdev_write(int idx, uint64_t lba, uint32_t n, const void *buf);
const char *blkdev_name(int idx);

/* 硬件探测：ATA/AHCI PCI 控制器（仅内核编译） */
int blkdev_hw_init(void);

#endif
