/* AI OS 块设备抽象层：注册、扇区读写封装、内存回环盘 */
#include "blkdev.h"

struct blkdev g_blkdevs[BLKDEV_MAX];
int g_blkdev_count;

struct ramdisk { uint8_t *mem; uint64_t bytes; };

static void cp(void *d, const void *s, uint32_t n)
{ uint8_t *a = d; const uint8_t *b = s; for (uint32_t i = 0; i < n; ++i) a[i] = b[i]; }

int blkdev_register(const char *name, uint64_t sectors, uint32_t sec_size,
                    int (*rd)(struct blkdev *, uint64_t, uint32_t, void *),
                    int (*wr)(struct blkdev *, uint64_t, uint32_t, const void *),
                    void *priv)
{
    if (g_blkdev_count >= BLKDEV_MAX || !sec_size || !rd) return -1;
    struct blkdev *d = &g_blkdevs[g_blkdev_count];
    uint32_t i = 0;
    for (; i + 1 < sizeof(d->name) && name[i]; ++i) d->name[i] = name[i];
    d->name[i] = 0;
    d->sectors = sectors;
    d->sector_size = sec_size;
    d->read = rd; d->write = wr; d->poll = (void *)0; d->priv = priv;
    return g_blkdev_count++;
}

static int ramdisk_read(struct blkdev *d, uint64_t lba, uint32_t n, void *buf)
{
    struct ramdisk *r = d->priv;
    uint64_t off = lba * d->sector_size, len = (uint64_t)n * d->sector_size;
    if (off + len > r->bytes || !r->mem) return -1;
    cp(buf, r->mem + off, (uint32_t)len);
    return 0;
}

static int ramdisk_write(struct blkdev *d, uint64_t lba, uint32_t n, const void *buf)
{
    struct ramdisk *r = d->priv;
    uint64_t off = lba * d->sector_size, len = (uint64_t)n * d->sector_size;
    if (off + len > r->bytes || !r->mem) return -1;
    cp(r->mem + off, buf, (uint32_t)len);
    return 0;
}

int blkdev_add_ramdisk(const char *name, void *mem, uint64_t bytes, uint32_t sec_size)
{
    if (bytes / sec_size > 0xffffffffULL) return -1;
    static struct ramdisk slots[BLKDEV_MAX];
    int i = g_blkdev_count;
    if (i >= BLKDEV_MAX) return -1;
    slots[i].mem = mem;
    slots[i].bytes = bytes;
    return blkdev_register(name, bytes / sec_size, sec_size,
                           ramdisk_read, ramdisk_write, &slots[i]);
}

int blkdev_read(int idx, uint64_t lba, uint32_t n, void *buf)
{
    if (idx < 0 || idx >= g_blkdev_count || !n) return -1;
    struct blkdev *d = &g_blkdevs[idx];
    if (lba + n > d->sectors) return -1;
    return d->read(d, lba, n, buf);
}

int blkdev_write(int idx, uint64_t lba, uint32_t n, const void *buf)
{
    if (idx < 0 || idx >= g_blkdev_count || !n || !g_blkdevs[idx].write) return -1;
    struct blkdev *d = &g_blkdevs[idx];
    if (lba + n > d->sectors) return -1;
    return d->write(d, lba, n, buf);
}

const char *blkdev_name(int idx)
{ return (idx >= 0 && idx < g_blkdev_count) ? g_blkdevs[idx].name : "?"; }
