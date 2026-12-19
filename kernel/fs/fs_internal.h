#ifndef AI_KERNEL_FS_INTERNAL_H
#define AI_KERNEL_FS_INTERNAL_H
#include <stdint.h>
#include <ai/fs.h>
#include "blkdev.h"

struct partition {
    uint8_t  disk, scheme, mbr_type;
    uint8_t  gpt_type[16];
    uint64_t start, sectors;
    char     label[AI_FS_LABEL];
};

struct volume;

struct fs_ops {
    int (*list)(struct volume *v, const char *path, fs_list_cb_t cb, void *ctx);
    int (*read)(struct volume *v, const char *path, void *buf,
                uint32_t cap, uint32_t *got);
    int (*write)(struct volume *v, const char *path, const void *buf,
                 uint32_t len, int create);
    int (*del)(struct volume *v, const char *path);
    int (*stat)(struct volume *v, const char *path, uint32_t *size, int *is_dir);
    int (*pread)(struct volume *v, const char *path, uint64_t off,
                 void *buf, uint32_t len, uint32_t *got);
};

struct volume {
    int      part;
    int      fstype;
    char     label[AI_FS_LABEL];
    uint64_t total_bytes, free_bytes;
    uint32_t block_size;
    const struct fs_ops *ops;
    void    *priv;
};

extern struct partition g_parts[AI_PART_MAX];
extern int g_part_count;
extern struct volume g_vols[AI_VOL_MAX];
extern int g_vol_count;

/* 卷内扇区/字节读写（相对分区起始） */
int vol_read_sectors(struct volume *v, uint64_t lba, uint32_t n, void *buf);
int vol_write_sectors(struct volume *v, uint64_t lba, uint32_t n, const void *buf);
int vol_read_bytes(struct volume *v, uint64_t off, void *buf, uint32_t len);
int vol_write_bytes(struct volume *v, uint64_t off, const void *buf, uint32_t len);

/* 工具 */
void fs_memcpy(void *d, const void *s, uint32_t n);
void fs_memset(void *d, uint8_t c, uint32_t n);
int  fs_memcmp(const void *a, const void *b, uint32_t n);
int  fs_strcmp(const char *a, const char *b);
int  fs_stricmp(const char *a, const char *b);
uint32_t fs_strlen(const char *s);
void fs_strupper(char *s);
/* 路径："/A/B" -> 分段比较，不修改输入 */
int  fs_name_eq(const char *a, const char *b, int ci);
const char *fs_path_next(const char *path, char *out, uint32_t cap);
/* UTF-16LE -> UTF-8（CJK 3 字节） */
uint32_t fs_utf16_to_utf8(const uint8_t *src, uint32_t units, char *out, uint32_t cap);

/* 各文件系统挂载探测 */
int fat_mount(struct volume *v);
int ext_mount(struct volume *v);
int ntfs_mount(struct volume *v);

#endif
