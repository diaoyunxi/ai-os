#ifndef AI_BOOT_INFO_H
#define AI_BOOT_INFO_H

#include <stdint.h>

/* "AIOSBOOT" */
#define AI_BOOT_MAGIC   0x41494f53424f4f54ULL
#define AI_BOOT_VERSION 2u

/* 持久化扩展字段的校验标记 "AIOSPNDR" */
#define AI_BOOT_PERSIST_MAGIC 0x41494f53504e4452ULL

/* 启动介质类型（UEFI 引导程序从 DevicePath / BlockIO Media 判定） */
#define AI_BOOT_MEDIA_UNKNOWN   0u
#define AI_BOOT_MEDIA_FIXED     1u   /* 硬盘 / img 镜像表现为硬盘 */
#define AI_BOOT_MEDIA_REMOVABLE 2u   /* U 盘 / 可移动盘 */
#define AI_BOOT_MEDIA_ISO       3u   /* ISO9660 / El Torito CD-ROM */
#define AI_BOOT_MEDIA_RAM       4u   /* 内存盘 / 网络引导 */

/* Device Path HardDrive 节点 signature_type */
#define AI_BOOT_SIG_NONE 0u
#define AI_BOOT_SIG_MBR  1u
#define AI_BOOT_SIG_GPT  2u

/* 与 EFI_MEMORY_DESCRIPTOR 布局一致（40 字节，UEFI 2.x x86_64） */
struct ai_mem_desc {
    uint32_t type;          /* 7 = EfiConventionalMemory */
    uint32_t pad;
    uint64_t phys_start;
    uint64_t virt_start;
    uint64_t pages;
    uint64_t attribute;
};

/* UEFI 引导程序 -> 内核 的唯一交接结构，位于 EfiLoaderData 内存中，
   ExitBootServices 之后依然有效。
   v2 追加启动介质/分区字段（全部追加在尾部，旧内核读取 v1 布局不受影响）。 */
struct ai_boot_info {
    uint64_t magic;
    uint64_t version;
    uint64_t kernel_phys_start;
    uint64_t kernel_phys_end;

    uint64_t fb_base;       /* GOP 线性帧缓冲（恒等映射） */
    uint64_t fb_size;
    uint32_t fb_width;
    uint32_t fb_height;
    uint32_t fb_pitch;      /* pixels per scan line */
    uint32_t fb_bpp;

    uint64_t mmap;          /* struct ai_mem_desc 数组物理地址 */
    uint64_t mmap_size;
    uint64_t mmap_desc_size;
    uint32_t mmap_desc_version;
    uint32_t reserved;

    /* ---- v2：启动设备与分区（持久化层据此定位状态存放位置） ---- */
    uint64_t persist_magic;      /* == AI_BOOT_PERSIST_MAGIC 时下列字段有效 */
    uint64_t boot_part_start;    /* HardDrive DP: PartitionStart（以介质块为单位） */
    uint64_t boot_part_size;     /* HardDrive DP: PartitionSize（块数） */
    uint64_t boot_media_blocks;  /* BlockIO Media: LastBlock + 1 */
    uint8_t  boot_media_kind;    /* AI_BOOT_MEDIA_* */
    uint8_t  boot_readonly;      /* BlockIO Media: ReadOnly */
    uint8_t  boot_removable;     /* BlockIO Media: RemovableMedia */
    uint8_t  boot_logical_part;  /* BlockIO Media: LogicalPartition */
    uint8_t  boot_block_shift;   /* 9 = 512B, 11 = 2048B 等 */
    uint8_t  boot_sig_type;      /* AI_BOOT_SIG_* */
    uint8_t  boot_mbr_type;      /* HardDrive DP: MBRType（1=MBR, 2=GPT） */
    uint8_t  boot_part_number;
    uint8_t  boot_signature[16]; /* MBR 磁盘签名(4B) 或 GPT 分区 UniqueGUID */
    uint8_t  boot_has_dp;        /* 找到 HardDrive/CDROM 介质设备路径节点 */
    uint8_t  boot_cdrom_dp;      /* 设备路径含 CDROM 节点 */
    uint8_t  pad2[6];
    uint64_t boot_dev_path;      /* 设备路径字节拷贝（EfiLoaderData，可选打印用） */
    uint32_t boot_dev_path_size;
    uint32_t pad3;
};

#endif /* AI_BOOT_INFO_H */
