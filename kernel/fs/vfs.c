/* ==========================================================================
 * AI OS 分区扫描（MBR + EBR / GPT）与 VFS 装配层
 * ========================================================================== */
#include <stdint.h>
#include <ai/fs.h>
#include "fs_internal.h"
#include "../console.h"

struct partition g_parts[AI_PART_MAX];
int g_part_count;
struct volume g_vols[AI_VOL_MAX];
int g_vol_count;

static uint8_t sector[512];

void fs_memcpy(void *d, const void *s, uint32_t n)
{ uint8_t *a = d; const uint8_t *b = s; for (uint32_t i = 0; i < n; ++i) a[i] = b[i]; }
void fs_memset(void *d, uint8_t c, uint32_t n)
{ uint8_t *a = d; for (uint32_t i = 0; i < n; ++i) a[i] = c; }
int fs_memcmp(const void *a, const void *b, uint32_t n)
{ const uint8_t *x = a, *y = b; for (uint32_t i = 0; i < n; ++i) if (x[i]!=y[i]) return 1; return 0; }
int fs_strcmp(const char *a, const char *b)
{ while (*a && *b) { if (*a != *b) return 1; ++a; ++b; } return *a == *b ? 0 : 1; }
uint32_t fs_strlen(const char *s) { uint32_t n=0; while (s[n]) ++n; return n; }
static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
int fs_stricmp(const char *a, const char *b)
{ while (*a && *b) { if (lower(*a) != lower(*b)) return 1; ++a; ++b; } return *a == *b ? 0 : 1; }
void fs_strupper(char *s) { for (; *s; ++s) if (*s >= 'a' && *s <= 'z') *s -= 32; }
int fs_name_eq(const char *a, const char *b, int ci)
{ return ci ? fs_stricmp(a, b) == 0 : fs_strcmp(a, b) == 0; }

const char *fs_path_next(const char *path, char *out, uint32_t cap)
{
    while (*path == '/') ++path;
    uint32_t n = 0;
    while (*path && *path != '/' && n + 1 < cap) out[n++] = *path++;
    out[n] = 0;
    while (*path == '/') ++path;
    return *path ? path : (const char *)0;
}

uint32_t fs_utf16_to_utf8(const uint8_t *src, uint32_t units, char *out, uint32_t cap)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < units; ++i) {
        uint32_t cp = (uint32_t)src[2*i] | ((uint32_t)src[2*i+1] << 8);
        if (!cp) break;
        if (cp < 0x80) { if (n+1 >= cap) break; out[n++] = (char)cp; }
        else if (cp < 0x800) {
            if (n+2 >= cap) break;
            out[n++] = (char)(0xc0 | (cp >> 6));
            out[n++] = (char)(0x80 | (cp & 0x3f));
        } else {
            if (n+3 >= cap) break;
            out[n++] = (char)(0xe0 | (cp >> 12));
            out[n++] = (char)(0x80 | ((cp >> 6) & 0x3f));
            out[n++] = (char)(0x80 | (cp & 0x3f));
        }
    }
    if (n < cap) out[n] = 0;
    return n;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{ return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24); }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p+4)<<32); }

int vol_read_sectors(struct volume *v, uint64_t lba, uint32_t n, void *buf)
{
    struct partition *p = &g_parts[v->part];
    uint32_t ss = g_blkdevs[p->disk].sector_size;
    if (lba + n > p->sectors * ss / 512) return -1;
    /* 支持 512/4096 字节扇区设备：按设备扇区粒度换算 */
    if (ss == 512) return blkdev_read(p->disk, p->start + lba, n, buf);
    uint64_t dev_lba = (p->start * ss + lba * 512) / ss;
    uint32_t off = (uint32_t)((lba * 512) % ss);
    (void)dev_lba; (void)off;
    return -1;                       /* 非 512B 扇区设备暂不转换，如实返回错误 */
}
int vol_write_sectors(struct volume *v, uint64_t lba, uint32_t n, const void *buf)
{
    struct partition *p = &g_parts[v->part];
    if (g_blkdevs[p->disk].sector_size != 512) return -1;
    if (lba + n > p->sectors) return -1;
    return blkdev_write(p->disk, p->start + lba, n, buf);
}
int vol_read_bytes(struct volume *v, uint64_t off, void *buf, uint32_t len)
{
    uint8_t *out = buf;
    uint64_t lba = off / 512;
    uint32_t skip = (uint32_t)(off % 512);
    if (skip) {
        if (vol_read_sectors(v, lba, 1, sector)) return -1;
        uint32_t n = 512 - skip < len ? 512 - skip : len;
        fs_memcpy(out, sector + skip, n);
        out += n; len -= n; ++lba;
    }
    /* 连续扇区合并为一次多扇区命令（ATA 侧已支持 chunk 搬运） */
    uint32_t full = len / 512;
    if (full) {
        if (vol_read_sectors(v, lba, full, out)) return -1;
        out += full * 512; len -= full * 512; lba += full;
    }
    if (len) {
        if (vol_read_sectors(v, lba, 1, sector)) return -1;
        fs_memcpy(out, sector, len);
    }
    return 0;
}
int vol_write_bytes(struct volume *v, uint64_t off, const void *buf, uint32_t len)
{
    const uint8_t *in = buf;
    uint64_t lba = off / 512;
    uint32_t skip = (uint32_t)(off % 512);
    if (skip) {
        if (vol_read_sectors(v, lba, 1, sector)) return -1;
        uint32_t n = 512 - skip < len ? 512 - skip : len;
        fs_memcpy(sector + skip, in, n);
        if (vol_write_sectors(v, lba, 1, sector)) return -1;
        in += n; len -= n; ++lba;
    }
    while (len >= 512) {
        if (vol_write_sectors(v, lba, 1, in)) return -1;
        in += 512; len -= 512; ++lba;
    }
    if (len) {
        if (vol_read_sectors(v, lba, 1, sector)) return -1;
        fs_memcpy(sector, in, len);
        if (vol_write_sectors(v, lba, 1, sector)) return -1;
    }
    return 0;
}

/* ---------------- 分区表 ---------------- */
static void add_part(int disk, int scheme, uint8_t type, const uint8_t *guid,
                     uint64_t start, uint64_t sectors, const char *label)
{
    if (g_part_count >= AI_PART_MAX || !sectors) return;
    struct partition *p = &g_parts[g_part_count++];
    p->disk = (uint8_t)disk; p->scheme = (uint8_t)scheme;
    p->mbr_type = type; p->start = start; p->sectors = sectors;
    if (guid) fs_memcpy(p->gpt_type, guid, 16); else fs_memset(p->gpt_type, 0, 16);
    if (label) {
        uint32_t i = 0;
        for (; i + 1 < AI_FS_LABEL && label[i]; ++i) p->label[i] = label[i];
        p->label[i] = 0;
    } else p->label[0] = 0;
}

static const uint8_t guid_esp[16] = {0x28,0x73,0x2a,0xc1,0x1f,0xf8,0xd2,0x11,
                                     0xba,0x4b,0x00,0xa0,0xc9,0x3e,0xc9,0x3b};
static const uint8_t guid_linux[16] = {0xaf,0x3d,0xc6,0x0f,0x83,0x84,0x72,0x47,
                                       0x8e,0x79,0x3d,0x69,0xd8,0x47,0x7d,0xe4};
static const uint8_t guid_msdata[16] = {0xa2,0xa0,0xd0,0xeb,0xe5,0xb9,0x33,0x44,
                                        0x87,0xc0,0x68,0xb6,0xb7,0x26,0x99,0xc7};
static const uint8_t guid_swap[16] = {0x6f,0xcc,0x57,0x06,0xd4,0x1e,0xce,0x11,
                                      0xbf,0x44,0x00,0x0c,0x29,0x32,0x0a,0x2a};

static const char *mbr_type_name(uint8_t t)
{
    switch (t) {
    case 0x01: return "FAT12";
    case 0x04: case 0x06: case 0x0e: return "FAT16";
    case 0x0b: case 0x0c: return "FAT32";
    case 0x07: return "NTFS/HPFS";
    case 0x83: return "Linux native";
    case 0x82: return "Linux swap";
    case 0x05: case 0x0f: case 0x85: return "Extended";
    case 0xee: return "GPT protective";
    default: return "unknown";
    }
}

static void scan_ebr(int disk, uint64_t ebr_start, int depth)
{
    if (depth > 8 || g_part_count >= AI_PART_MAX) return;
    static uint8_t ebuf[512];
    if (blkdev_read(disk, ebr_start, 1, ebuf)) return;
    if (ebuf[510] != 0x55 || ebuf[511] != 0xaa) return;
    for (int i = 0; i < 2; ++i) {
        const uint8_t *e = ebuf + 446 + 16*i;
        uint8_t t = e[4];
        uint64_t st = rd32(e + 8), cnt = rd32(e + 12);
        if (!t || !cnt) continue;
        if (t == 0x05 || t == 0x0f || t == 0x85)
            scan_ebr(disk, ebr_start + st, depth + 1);
        else
            add_part(disk, AI_PART_MBR, (uint8_t)t, (const uint8_t *)0,
                     ebr_start + st, cnt, (const char *)0);
    }
}

static void scan_mbr(int disk)
{
    static uint8_t mbuf[512];
    if (blkdev_read(disk, 0, 1, mbuf)) return;
    if (mbuf[510] != 0x55 || mbuf[511] != 0xaa) return;
    for (int i = 0; i < 4; ++i) {
        const uint8_t *e = mbuf + 446 + 16*i;
        uint8_t t = e[4];
        uint64_t st = rd32(e + 8), cnt = rd32(e + 12);
        if (!t || !cnt) continue;
        if (t == 0xee) continue;              /* protective MBR */
        if (t == 0x05 || t == 0x0f || t == 0x85) scan_ebr(disk, st, 0);
        else add_part(disk, AI_PART_MBR, t, (const uint8_t *)0, st, cnt,
                      (const char *)0);
    }
}

static void scan_gpt(int disk)
{
    static uint8_t hdr[512];
    if (blkdev_read(disk, 1, 1, hdr)) return;
    if (!(hdr[0]=='E' && hdr[1]=='F' && hdr[2]=='I' && hdr[3]==' ' &&
          hdr[4]=='P' && hdr[5]=='A' && hdr[6]=='R' && hdr[7]=='T')) return;
    uint64_t entries_lba = rd64(hdr + 72);
    uint32_t count = rd32(hdr + 80), esize = rd32(hdr + 84);
    if (!count || esize < 128 || esize > 512 || count > 1024) return;
    static uint8_t ents[512];
    uint32_t per_sector = 512 / esize;
    for (uint32_t i = 0; i < count; i += per_sector) {
        if (blkdev_read(disk, entries_lba + i / per_sector, 1, ents)) return;
        for (uint32_t j = 0; j < per_sector && i + j < count; ++j) {
            const uint8_t *e = ents + j * esize;
            int used = 0;
            for (int k = 0; k < 16; ++k) if (e[k]) used = 1;
            if (!used) continue;
            uint64_t first = rd64(e + 32), last = rd64(e + 40);
            if (last < first) continue;
            char label[AI_FS_LABEL];
            fs_utf16_to_utf8(e + 56, 36, label, sizeof(label));
            add_part(disk, AI_PART_GPT, 0, e, first, last - first + 1, label);
        }
    }
}

static const char *guid_label(const uint8_t *g)
{
    if (!fs_memcmp(g, guid_esp, 16)) return "EFI System";
    if (!fs_memcmp(g, guid_linux, 16)) return "Linux filesystem";
    if (!fs_memcmp(g, guid_msdata, 16)) return "Microsoft basic data";
    if (!fs_memcmp(g, guid_swap, 16)) return "Linux swap";
    return "GPT partition";
}

/* ---------------- 文件系统探测与挂载 ---------------- */
static const char *fstype_names[] = {
    "unknown", "FAT12", "FAT16", "FAT32", "ext2", "ext3", "ext4", "NTFS", "swap"
};
const char *fs_type_name(int t)
{ return (t >= 0 && t < (int)(sizeof(fstype_names)/sizeof(fstype_names[0])))
            ? fstype_names[t] : "unknown"; }

static int detect_fstype(struct partition *p)
{
    static uint8_t b[4096];
    if (blkdev_read(p->disk, p->start, 1, b)) return AI_FS_UNKNOWN;
    if (!fs_memcmp(b + 3, "NTFS    ", 8)) return AI_FS_NTFS;
    if (blkdev_read(p->disk, p->start + 2, 1, b + 512) == 0 &&
        rd16(b + 512 + 56) == 0xef53) {
        uint32_t compat = rd32(b + 512 + 92), incompat = rd32(b + 512 + 96);
        uint32_t ro = rd32(b + 512 + 100);
        (void)compat; (void)ro;
        if (incompat & 0x0040) return AI_FS_EXT4;      /* EXTENTS */
        if (compat & 0x0004) return AI_FS_EXT3;        /* has_journal */
        return AI_FS_EXT2;
    }
    uint16_t bps = rd16(b + 11);
    uint8_t spc = b[13];
    uint16_t rsvd = rd16(b + 14);
    uint8_t nf = b[16];
    uint16_t rootent = rd16(b + 17);
    uint32_t tot16 = rd16(b + 19), tot32 = rd32(b + 32);
    uint16_t fat16 = rd16(b + 22);
    uint32_t fat32 = fat16 ? 0 : rd32(b + 36);
    uint32_t fsz = fat16 ? fat16 : fat32;
    uint64_t tot = tot16 ? tot16 : tot32;
    if ((bps == 512 || bps == 1024 || bps == 2048 || bps == 4096) &&
        spc && nf && rsvd && fsz && tot && (b[510]==0x55 && b[511]==0xaa)) {
        uint64_t data = tot - (rsvd + nf * fsz +
                        (rootent * 32 + bps - 1) / bps);
        uint64_t clusters = data / spc;
        if (!fat32 && clusters < 4085) return AI_FS_FAT12;
        if (!fat32 && clusters < 65525) return AI_FS_FAT16;
        if (fat32) return AI_FS_FAT32;
    }
    return AI_FS_UNKNOWN;
}

static int mount_part(int pi)
{
    struct partition *p = &g_parts[pi];
    int t = detect_fstype(p);
    if (t == AI_FS_UNKNOWN || g_vol_count >= AI_VOL_MAX) return -1;
    if (t == AI_FS_SWAP) return -1;
    struct volume *v = &g_vols[g_vol_count];
    fs_memset(v, 0, sizeof(*v));
    v->part = pi; v->fstype = t;
    int ok = 0;
    if (t >= AI_FS_FAT12 && t <= AI_FS_FAT32) ok = fat_mount(v);
    else if (t >= AI_FS_EXT2 && t <= AI_FS_EXT4) ok = ext_mount(v);
    else if (t == AI_FS_NTFS) ok = ntfs_mount(v);
    if (ok) return -1;
    ++g_vol_count;
    if (p->scheme == AI_PART_GPT) {
        fs_memcpy(v->label, p->label, AI_FS_LABEL);
        v->label[AI_FS_LABEL-1] = 0;
    }
    return 0;
}

/* ---------------- 对外 API ---------------- */
int fs_init(void)
{
    g_part_count = 0; g_vol_count = 0;
    blkdev_hw_init();
    for (int d = 0; d < g_blkdev_count; ++d) {
        int before = g_part_count;
        int sig = blkdev_read(d, 0, 1, sector) == 0 &&
                  sector[510] == 0x55 && sector[511] == 0xaa;
        if (sig) {
            int gpt = 0;
            for (int i = 0; i < 4; ++i)
                if (sector[446 + 16*i + 4] == 0xee) gpt = 1;
            if (gpt) scan_gpt(d);
            scan_mbr(d);                   /* EBR 逻辑分区 / MBR 兼容项 */
        }
        if (g_part_count == before) {
            /* 无分区表（超级软盘/U 盘）：直接探测整盘文件系统 */
            struct partition whole;
            fs_memset(&whole, 0, sizeof(whole));
            whole.disk = (uint8_t)d;
            whole.sectors = g_blkdevs[d].sectors;
            if (detect_fstype(&whole) != AI_FS_UNKNOWN)
                add_part(d, 0, 0, (const uint8_t *)0, 0,
                         g_blkdevs[d].sectors, "whole disk");
        }
    }
    for (int i = 0; i < g_part_count; ++i) mount_part(i);
    return g_vol_count;
}

void fs_print_devices(void)
{
    console_puts("== block devices ==\n");
    for (int i = 0; i < g_blkdev_count; ++i) {
        console_puts("  "); console_puts(g_blkdevs[i].name);
        console_puts("  "); console_put_u64(g_blkdevs[i].sectors);
        console_puts(" x "); console_put_u64(g_blkdevs[i].sector_size);
        console_puts(" B = ");
        console_put_u64(g_blkdevs[i].sectors * g_blkdevs[i].sector_size >> 20);
        console_puts(" MiB\n");
    }
    console_puts("== partitions ==\n");
    for (int i = 0; i < g_part_count; ++i) {
        struct partition *p = &g_parts[i];
        console_puts("  "); console_puts(blkdev_name(p->disk));
        console_puts("p"); console_put_u64((uint64_t)(i + 1));
        console_puts("  "); console_puts(p->scheme == AI_PART_GPT ? "GPT" : (p->scheme == AI_PART_MBR ? "MBR" : "whole disk"));
        console_puts("  ");
        if (p->scheme == AI_PART_GPT) console_puts(guid_label(p->gpt_type));
        else console_puts(mbr_type_name(p->mbr_type));
        console_puts("  lba="); console_put_u64(p->start);
        console_puts(" size="); console_put_u64(p->sectors * 512 >> 20);
        console_puts(" MiB");
        if (p->label[0]) { console_puts("  ["); console_puts(p->label); console_puts("]"); }
        console_puts("\n");
    }
    console_puts("== volumes ==\n");
    for (int i = 0; i < g_vol_count; ++i) {
        struct volume *v = &g_vols[i];
        console_puts("  vol "); console_put_u64((uint64_t)i);
        console_puts(": "); console_puts(fs_type_name(v->fstype));
        console_puts("  "); console_put_u64(v->total_bytes >> 20); console_puts(" MiB");
        console_puts("  block="); console_put_u64(v->block_size);
        if (v->label[0]) { console_puts("  label="); console_puts(v->label); }
        console_puts("\n");
    }
}

int fs_disk_count(void) { return g_blkdev_count; }
int fs_part_count(void) { return g_part_count; }
int fs_vol_count(void) { return g_vol_count; }
int fs_disk_info(int i, struct ai_disk_info *o)
{
    if (i < 0 || i >= g_blkdev_count) return -1;
    fs_memcpy(o->name, g_blkdevs[i].name, 16);
    o->sectors = g_blkdevs[i].sectors; o->sector_size = g_blkdevs[i].sector_size;
    return 0;
}
int fs_part_info(int i, struct ai_part_info *o)
{
    if (i < 0 || i >= g_part_count) return -1;
    struct partition *p = &g_parts[i];
    o->disk = p->disk; o->scheme = p->scheme; o->mbr_type = p->mbr_type;
    fs_memcpy(o->gpt_type, p->gpt_type, 16);
    o->start = p->start; o->sectors = p->sectors;
    fs_memcpy(o->label, p->label, AI_FS_LABEL);
    return 0;
}
int fs_vol_info(int i, struct ai_vol_info *o)
{
    if (i < 0 || i >= g_vol_count) return -1;
    struct volume *v = &g_vols[i];
    o->part = (uint8_t)v->part; o->fstype = (uint8_t)v->fstype;
    fs_memcpy(o->label, v->label, AI_FS_LABEL);
    o->total_bytes = v->total_bytes; o->free_bytes = v->free_bytes;
    o->block_size = v->block_size;
    o->writable = v->fstype == AI_FS_NTFS ? 0 : 1;
    o->reserved[0] = o->reserved[1] = o->reserved[2] = 0;
    return 0;
}

/* 解析 "<卷号>:/路径" */
static int parse_path(const char *path, struct volume **v, const char **rest)
{
    if (!path) return -1;
    char num[8];
    uint32_t i = 0;
    while (*path >= '0' && *path <= '9' && i + 1 < sizeof(num)) num[i++] = *path++;
    num[i] = 0;
    if (!i || *path++ != ':') return -1;
    int idx = 0;
    for (uint32_t k = 0; k < i; ++k) idx = idx * 10 + (num[k] - '0');
    if (idx >= g_vol_count) return -1;
    *v = &g_vols[idx];
    *rest = path;
    while (**rest == '/') ++*rest;
    return 0;
}

int fs_list(const char *path, fs_list_cb_t cb, void *ctx)
{
    struct volume *v; const char *rest;
    if (parse_path(path, &v, &rest) || !v->ops->list) return -1;
    return v->ops->list(v, rest, cb, ctx);
}
int fs_read_file(const char *path, void *buf, uint32_t cap, uint32_t *got)
{
    struct volume *v; const char *rest;
    if (parse_path(path, &v, &rest) || !v->ops->read) return -1;
    return v->ops->read(v, rest, buf, cap, got);
}
int fs_write_file(const char *path, const void *buf, uint32_t len, int create)
{
    struct volume *v; const char *rest;
    if (parse_path(path, &v, &rest) || !v->ops->write) return -1;
    return v->ops->write(v, rest, buf, len, create);
}
int fs_delete_file(const char *path)
{
    struct volume *v; const char *rest;
    if (parse_path(path, &v, &rest) || !v->ops->del) return -1;
    return v->ops->del(v, rest);
}
int fs_stat(const char *path, uint32_t *size, int *is_dir)
{
    struct volume *v; const char *rest;
    if (parse_path(path, &v, &rest) || !v->ops->stat) return -1;
    return v->ops->stat(v, rest, size, is_dir);
}


int fs_pread(const char *path, uint64_t off, void *buf, uint32_t len, uint32_t *got)
{
    struct volume *v; const char *rest;
    if (parse_path(path, &v, &rest)) return -1;
    if (v->ops->pread) return v->ops->pread(v, rest, off, buf, len, got);
    /* NTFS 等未实现按偏移读的卷：整文件读进临时页缓冲后截取（小文件可用） */
    uint64_t cap = off + len;
    uint64_t pages = (cap + 0xfff) / 0x1000;
    extern void *pmm_alloc(uint64_t pages);
    extern void pmm_free(void *p, uint64_t pages);
    uint8_t *tmp = (uint8_t *)pmm_alloc(pages);
    if (!tmp) return -1;
    uint32_t n = 0;
    int rc = v->ops->read(v, rest, tmp, (uint32_t)cap, &n);
    if (!rc) {
        uint32_t take = (off < n && n - off < len) ? (uint32_t)(n - off) :
                        (off < n ? len : 0);
        fs_memcpy(buf, tmp + off, take);
        if (got) *got = take;
    }
    pmm_free(tmp, pages);
    return rc;
}

/* P23：按偏移覆盖写。各 FS 的 write 都是「覆盖整文件」语义，这里读回整份
   到临时页缓冲、只改 [off, off+len) 区间再覆盖写；不扩容（写回不该改变
   文件大小），超出原大小的部分如实截断并回报实际写入数。 */
int fs_pwrite(const char *path, uint64_t off, const void *buf,
              uint32_t len, uint32_t *put)
{
    if (put) *put = 0;
    if (!path || !buf || !len) return -1;
    uint32_t size = 0; int isdir = 0;
    if (fs_stat(path, &size, &isdir) || isdir || off >= size) return -1;
    uint32_t n = (uint32_t)((uint64_t)size - off < len ? (uint64_t)size - off : len);
    if (!n) return 0;
    uint32_t pages = (size + 0xfffu) / 0x1000u;
    extern void *pmm_alloc(uint64_t pages);
    extern void pmm_free(void *p, uint64_t pages);
    uint8_t *tmp = (uint8_t *)pmm_alloc(pages);
    if (!tmp) return -1;
    uint32_t got = 0;
    int rc = fs_pread(path, 0, tmp, size, &got);
    if (!rc && got == size) {
        fs_memcpy(tmp + off, buf, n);
        rc = fs_write_file(path, tmp, size, 0);
        if (!rc && put) *put = n;
    } else rc = -1;
    pmm_free(tmp, pages);
    return rc;
}

static int fs_selftest_cb(const char *name, uint32_t size, int is_dir, void *ctx)
{ (void)name; (void)size; (void)is_dir; ++*(int *)ctx; return 0; }

/* 内核自检：确认每个挂载卷都能枚举根目录（不需要测试镜像） */
int fs_selftest(void)
{
    int ok = 0;
    struct nop_ctx { int n; } ctx = {0};
    for (int i = 0; i < g_vol_count; ++i) {
        char path[16];
        path[0] = (char)('0' + i); path[1] = ':'; path[2] = '/'; path[3] = 0;
        struct nop_ctx c = {0};
        if (fs_list(path, fs_selftest_cb, &c) == 0) ++ok;
        console_puts("fs: vol "); console_put_u64((uint64_t)i);
        console_puts(" "); console_puts(fs_type_name(g_vols[i].fstype));
        console_puts(" root entries="); console_put_u64((uint64_t)c.n);
        console_puts("\n");
    }
    (void)ctx;
    console_puts("fs: devices="); console_put_u64((uint64_t)g_blkdev_count);
    console_puts(" partitions="); console_put_u64((uint64_t)g_part_count);
    console_puts(" volumes="); console_put_u64((uint64_t)g_vol_count);
    console_puts("\n");
    return ok;
}
