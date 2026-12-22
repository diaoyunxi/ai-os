#ifndef AI_FS_H
#define AI_FS_H

/* ==========================================================================
 * AI OS 磁盘 / 分区 / 文件系统公共接口
 *  blkdev(ATA/AHCI) -> 分区扫描(MBR/GPT) -> VFS -> FAT12/16/32 ext2/3/4 NTFS
 * ========================================================================== */
#include <stdint.h>

#define AI_DISK_MAX   16
#define AI_PART_MAX   32
#define AI_VOL_MAX    AI_PART_MAX
#define AI_FS_NAME    16
#define AI_FS_LABEL   32
#define AI_FS_PATH    256

enum ai_fstype {
    AI_FS_UNKNOWN = 0,
    AI_FS_FAT12, AI_FS_FAT16, AI_FS_FAT32,
    AI_FS_EXT2, AI_FS_EXT3, AI_FS_EXT4,
    AI_FS_NTFS,
    AI_FS_SWAP,
};

enum ai_part_scheme { AI_PART_MBR = 1, AI_PART_GPT = 2 };

struct ai_disk_info {
    char     name[16];
    uint64_t sectors;
    uint32_t sector_size;
};

struct ai_part_info {
    uint8_t  disk;
    uint8_t  scheme;        /* AI_PART_MBR / AI_PART_GPT */
    uint8_t  mbr_type;      /* MBR 分区类型，GPT 为 0 */
    uint8_t  gpt_type[16];  /* GPT 类型 GUID */
    uint64_t start, sectors;
    char     label[AI_FS_LABEL];   /* GPT 分区名（UTF-16LE -> ASCII） */
};

struct ai_vol_info {
    uint8_t  part;
    uint8_t  fstype;
    char     label[AI_FS_LABEL];
    uint64_t total_bytes, free_bytes;
    uint32_t block_size;
    uint8_t  writable;      /* 1 = 支持新建/删除（NTFS 仅覆盖写，为 0） */
    uint8_t  reserved[3];
};

/* 初始化：扫描所有块设备 -> 分区表 -> 识别并挂载文件系统 */
int  fs_init(void);
void fs_print_devices(void);
int  fs_disk_count(void);
int  fs_part_count(void);
int  fs_vol_count(void);
int  fs_disk_info(int idx, struct ai_disk_info *out);
int  fs_part_info(int idx, struct ai_part_info *out);
int  fs_vol_info(int idx, struct ai_vol_info *out);
const char *fs_type_name(int type);

/* 路径格式 "<卷号>:/路径"，如 0:/EFI/BOOT/BOOTX64.EFI
   卷号也可用 "auto:/..." 选择第一个可写卷。 */
typedef int (*fs_list_cb_t)(const char *name, uint32_t size, int is_dir, void *ctx);
int  fs_list(const char *path, fs_list_cb_t cb, void *ctx);
int  fs_read_file(const char *path, void *buf, uint32_t cap, uint32_t *got);
int  fs_write_file(const char *path, const void *buf, uint32_t len, int create);
int  fs_delete_file(const char *path);
int  fs_stat(const char *path, uint32_t *size, int *is_dir);
/* 按文件内偏移读（用户态 READ/MMAP 的底层，避免 O(n^2) 重读前缀） */
int  fs_pread(const char *path, uint64_t off, void *buf,
              uint32_t len, uint32_t *got);
/* 按文件内偏移覆盖写（页缓存脏页写回的底层；不扩容，越界部分截断） */
int  fs_pwrite(const char *path, uint64_t off, const void *buf,
               uint32_t len, uint32_t *put);
int  fs_selftest(void);       /* 回环镜像自检（host 测试共用同一套驱动代码） */

#endif
