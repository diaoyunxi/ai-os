/* ==========================================================================
 * AI OS FAT12 / FAT16 / FAT32 读写驱动
 *  - BPB 解析与类型判定、多份 FAT 同步、FSInfo 空闲计数
 *  - LFN 长名(UTF-16LE -> UTF-8)、8.3 短名、目录遍历/查找
 *  - 簇链分配/释放、文件读、覆盖写、新建(8.3)、删除
 * ========================================================================== */
#include <stdint.h>
#include <ai/fs.h>
#include "fs_internal.h"
#include "../console.h"

#define FAT_ATTR_RO      0x01
#define FAT_ATTR_HIDDEN  0x02
#define FAT_ATTR_SYSTEM  0x04
#define FAT_ATTR_VOLUME  0x08
#define FAT_ATTR_DIR     0x10
#define FAT_ATTR_ARCH    0x20
#define FAT_ATTR_LFN     0x0f

struct fat_priv {
    uint32_t bps, spc, rsvd, numfats, rootents, fatsz, totsec, rootclus;
    uint64_t fat_start, data_start, cluster_count;
    uint32_t cluster_size;
    int      type;                 /* 12 / 16 / 32 */
    char     label[12];
};

static uint8_t secbuf[8192];
static uint8_t clbuf[65536];       /* 单簇最大 64 KiB */
static uint8_t fatbuf[4096];       /* 单 FAT 扇区（bps <= 4096） */
/* FAT 扇区缓存：fat_pread 沿簇链跳偏移、contiguity 检查时会对同一 FAT
   扇区反复 fat_get（每扇区 128 个 FAT32 表项）。无缓存时 290 KiB GGUF
   的一次按偏移读就要几百次 PIO 读扇区，上游 gguf.cpp 按字段回调读取
   会把整个 QEMU 冒烟窗口耗光。写 FAT 后由 fat_set 失效。 */
static struct {
    const struct volume *v;
    uint64_t sec;
    uint8_t data[4096];
    int valid;
} g_fat_cache;

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{ return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24); }
static void wr16(uint8_t *p, uint16_t v) { p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); }
static void wr32(uint8_t *p, uint32_t v)
{ for (int i=0;i<4;++i) p[i]=(uint8_t)(v>>(8*i)); }

static int f_rs(struct volume *v, uint64_t sec, uint8_t *buf, uint32_t len)
{ struct fat_priv *f = v->priv; return vol_read_bytes(v, sec * f->bps, buf, len); }
static int f_ws(struct volume *v, uint64_t sec, const uint8_t *buf, uint32_t len)
{ struct fat_priv *f = v->priv; return vol_write_bytes(v, sec * f->bps, buf, len); }

uint32_t fat_get(struct volume *v, uint32_t c);
static const struct fs_ops fat_ops;

int fat_mount(struct volume *v)
{
    static struct fat_priv slots[AI_VOL_MAX];
    if (g_vol_count >= AI_VOL_MAX) return -1;
    struct fat_priv *f = &slots[g_vol_count];
    fs_memset(f, 0, sizeof(*f));
    uint8_t *b = secbuf;
    if (vol_read_bytes(v, 0, b, 512)) return -1;
    f->bps = rd16(b + 11);
    f->spc = b[13];
    f->rsvd = rd16(b + 14);
    f->numfats = b[16];
    f->rootents = rd16(b + 17);
    uint16_t fsz16 = rd16(b + 22);
    uint32_t fsz32 = fsz16 ? 0 : rd32(b + 36);
    f->fatsz = fsz16 ? fsz16 : fsz32;
    f->totsec = rd16(b + 19) ? rd16(b + 19) : rd32(b + 32);
    f->rootclus = fsz32 ? rd32(b + 44) : 0;
    if (!f->bps || f->bps > 4096 || !f->spc || f->spc > 128 ||
        !f->numfats || !f->fatsz || !f->totsec || !f->rsvd) return -1;
    f->fat_start = f->rsvd;
    uint32_t root_secs = (f->rootents * 32 + f->bps - 1) / f->bps;
    f->data_start = f->rsvd + (uint64_t)f->numfats * f->fatsz + root_secs;
    f->cluster_count = (f->totsec - f->data_start) / f->spc;
    f->cluster_size = f->bps * f->spc;
    if (!f->cluster_count) return -1;
    if (fsz32 && f->cluster_count >= 65525) f->type = 32;
    else if (f->cluster_count < 4085) f->type = 12;
    else if (f->cluster_count < 65525) f->type = 16;
    else return -1;
    const uint8_t *lab = fsz32 ? b + 71 : b + 43;
    uint32_t i = 0;
    for (; i < 11 && lab[i] && lab[i] != ' '; ++i) f->label[i] = (char)lab[i];
    f->label[i] = 0;
    if (!v->label[0] && f->label[0]) {
        for (i = 0; i < 11 && f->label[i]; ++i) v->label[i] = f->label[i];
        v->label[i] = 0;
    }
    v->block_size = f->cluster_size;
    v->total_bytes = f->cluster_count * f->cluster_size;
    v->priv = f;
    uint64_t free_c = 0;
    if (f->type == 12) {
        for (uint64_t c = 2; c < f->cluster_count + 2; ++c)
            if (!fat_get(v, (uint32_t)c)) ++free_c;
    } else {
        /* 批量扫描 FAT 扇区，避免真实 PIO 磁盘上逐簇读扇区 */
        uint32_t step = f->type == 16 ? 2 : 4;
        for (uint32_t sec = 0; sec < f->fatsz; ++sec) {
            if (f_rs(v, f->fat_start + sec, fatbuf, f->bps)) break;
            for (uint32_t o = 0; o + step <= f->bps; o += step) {
                uint32_t e = step == 2 ? rd16(fatbuf + o) :
                             (rd32(fatbuf + o) & 0x0fffffffu);
                if (!e) ++free_c;
            }
        }
    }
    if (free_c > f->cluster_count) free_c = f->cluster_count;
    v->free_bytes = free_c * f->cluster_size;
    v->ops = &fat_ops;
    return 0;
}

static uint32_t fat_eoc(struct fat_priv *f)
{ return f->type == 12 ? 0x0fff : (f->type == 16 ? 0xffff : 0x0fffffff); }
static uint32_t fat_bad(struct fat_priv *f)
{ return f->type == 12 ? 0x0ff7 : (f->type == 16 ? 0xfff7 : 0x0ffffff7); }

uint32_t fat_get(struct volume *v, uint32_t c)
{
    struct fat_priv *f = v->priv;
    uint64_t off;
    uint32_t sec, idx;
    if (f->type == 12) { off = (uint64_t)c * 3 / 2; sec = (uint32_t)(off / f->bps); idx = (uint32_t)(off % f->bps); }
    else if (f->type == 16) { sec = (c * 2) / f->bps; idx = (c * 2) % f->bps; }
    else { sec = (c * 4) / f->bps; idx = (c * 4) % f->bps; }
    if (g_fat_cache.valid && g_fat_cache.v == v && g_fat_cache.sec == sec) {
        fs_memcpy(fatbuf, g_fat_cache.data, f->bps);
    } else {
        if (f_rs(v, f->fat_start + sec, fatbuf, f->bps)) return fat_eoc(f);
        g_fat_cache.v = v; g_fat_cache.sec = sec;
        fs_memcpy(g_fat_cache.data, fatbuf, f->bps);
        g_fat_cache.valid = 1;
    }
    uint32_t val;
    if (f->type == 12) {
        val = (uint32_t)fatbuf[idx] | ((uint32_t)(idx + 1 < f->bps ? fatbuf[idx+1] : 0) << 8);
        if (idx + 1 == f->bps) {    /* 跨扇区边界：读下一扇区首字节 */
            if (!f_rs(v, f->fat_start + sec + 1, fatbuf, f->bps)) val |= (uint32_t)fatbuf[0] << 8;
        }
        val = c & 1 ? (val >> 4) : (val & 0x0fff);
    } else if (f->type == 16) val = rd16(fatbuf + idx);
    else val = rd32(fatbuf + idx) & 0x0fffffffu;
    return val;
}

static int fat_set(struct volume *v, uint32_t c, uint32_t val)
{
    struct fat_priv *f = v->priv;
    uint64_t off;
    uint32_t sec, idx;
    if (f->type == 12) { off = (uint64_t)c*3/2; sec = (uint32_t)(off/f->bps); idx = (uint32_t)(off%f->bps); }
    else if (f->type == 16) { sec = (c*2)/f->bps; idx = (c*2)%f->bps; }
    else { sec = (c*4)/f->bps; idx = (c*4)%f->bps; }
    for (uint32_t n = 0; n < f->numfats; ++n) {
        uint64_t s = f->fat_start + (uint64_t)n * f->fatsz + sec;
        if (f_rs(v, s, fatbuf, f->bps)) return -1;
        if (f->type == 12) {
            uint16_t old = (uint16_t)fatbuf[idx];
            if (idx + 1 < f->bps) old |= (uint16_t)fatbuf[idx+1] << 8;
            else {
                uint8_t nb[2];
                if (!f_rs(v, s + 1, nb, 1)) old |= (uint16_t)nb[0] << 8;
            }
            uint16_t nw = c & 1 ? (uint16_t)((old & 0x000f) | (val << 4))
                                : (uint16_t)((old & 0xf000) | (val & 0x0fff));
            fatbuf[idx] = (uint8_t)nw;
            if (idx + 1 < f->bps) fatbuf[idx+1] = (uint8_t)(nw >> 8);
            else {
                uint8_t nb[4096];
                if (!f_rs(v, s + 1, nb, f->bps)) {
                    nb[0] = (uint8_t)(nw >> 8);
                    if (f_ws(v, s + 1, nb, f->bps)) return -1;
                }
            }
        } else if (f->type == 16) wr16(fatbuf + idx, (uint16_t)val);
        else {
            uint32_t old = rd32(fatbuf + idx) & 0xf0000000u;
            wr32(fatbuf + idx, old | (val & 0x0fffffffu));
        }
        if (f_ws(v, s, fatbuf, f->bps)) return -1;
        g_fat_cache.valid = 0;      /* 表项已改，缓存作废 */
    }
    return 0;
}

static uint64_t cluster_off(struct fat_priv *f, uint32_t c)
{ return f->data_start * f->bps + (uint64_t)(c - 2) * f->cluster_size; }

static int cluster_read(struct volume *v, uint32_t c, uint8_t *buf)
{ struct fat_priv *f = v->priv; return vol_read_bytes(v, cluster_off(f, c), buf, f->cluster_size); }
static int cluster_write(struct volume *v, uint32_t c, const uint8_t *buf)
{ struct fat_priv *f = v->priv; return vol_write_bytes(v, cluster_off(f, c), buf, f->cluster_size); }

static uint32_t fat_alloc_one(struct volume *v)
{
    struct fat_priv *f = v->priv;
    for (uint32_t c = 2; c < f->cluster_count + 2; ++c) {
        if (!fat_get(v, c)) { if (!fat_set(v, c, fat_eoc(f))) return c; }
    }
    return 0;
}

static void fat_free_chain(struct volume *v, uint32_t start)
{
    uint32_t c = start;
    for (int guard = 0; c && guard < 1000000; ++guard) {
        uint32_t next = fat_get(v, c);
        if (next >= fat_bad(v->priv)) break;
        fat_set(v, c, 0);
        c = next;
    }
}

/* 分配 n 个簇并串成链，返回首簇 */
static uint32_t fat_alloc_chain(struct volume *v, uint32_t n)
{
    if (!n) return 0;
    uint32_t first = 0, prev = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t c = fat_alloc_one(v);
        if (!c) { if (first) fat_free_chain(v, first); return 0; }
        if (!first) first = c;
        else fat_set(v, prev, c);
        prev = c;
    }
    return first;
}

static uint32_t chain_read(struct volume *v, uint32_t start, uint8_t *buf,
                           uint32_t cap, uint32_t size)
{
    struct fat_priv *f = v->priv;
    uint32_t got = 0, c = start;
    uint32_t want = cap < size ? cap : size;
    /* 快路径：镜像生成器按递增簇号分配，簇链连续时一次多扇区 PIO 读完整
       文件。186 KiB 的 gguf_infer.elf 原来要逐簇读 365 次，在 QEMU 里会
       占满整个 45s 冒烟窗口，开机探针连第一行提示都来不及打印。 */
    uint32_t clusters = (want + f->cluster_size - 1) / f->cluster_size;
    uint32_t prev = c;
    int contiguous = 1;
    for (uint32_t i = 1; i < clusters && contiguous; ++i) {
        uint32_t next = fat_get(v, prev);
        if (next >= fat_bad(f) || next != prev + 1) contiguous = 0;
        prev = next;
    }
    if (contiguous && clusters) {
        if (vol_read_bytes(v, cluster_off(f, c), buf, want)) return 0;
        return want;
    }
    /* 慢路径：碎片簇逐簇拷贝 */
    for (int guard = 0; c && got < want && guard < 1000000; ++guard) {
        if (c >= fat_bad(f)) break;
        uint32_t n = f->cluster_size < want - got ? f->cluster_size : want - got;
        if (cluster_read(v, c, clbuf)) break;
        fs_memcpy(buf + got, clbuf, n);
        got += n;
        c = fat_get(v, c);
    }
    return got;
}

static int chain_write(struct volume *v, uint32_t *start, const uint8_t *buf,
                       uint32_t len)
{
    struct fat_priv *f = v->priv;
    uint32_t n = (len + f->cluster_size - 1) / f->cluster_size;
    uint32_t c = *start;
    /* 复用已有链，不够再追加 */
    uint32_t have = 0, last = 0;
    for (int guard = 0; c && c < fat_bad(f) && guard < 1000000; ++guard) {
        ++have; last = c; c = fat_get(v, c);
    }
    if (!have) { *start = fat_alloc_chain(v, n); if (!*start && n) return -1; c = *start; }
    else if (n > have) {
        uint32_t more = fat_alloc_chain(v, n - have);
        if (!more || fat_set(v, last, more)) return -1;
        c = *start;
    } else c = *start;
    uint32_t off = 0;
    for (uint32_t i = 0; i < n && c && c < fat_bad(f); ++i) {
        fs_memset(clbuf, 0, f->cluster_size);
        uint32_t k = f->cluster_size < len - off ? f->cluster_size : len - off;
        fs_memcpy(clbuf, buf + off, k);
        if (cluster_write(v, c, clbuf)) return -1;
        off += k;
        c = fat_get(v, c);
    }
    /* 多余的旧簇释放 */
    if (have > n && n) {
        uint32_t cut = *start;
        for (uint32_t i = 1; i < n; ++i) cut = fat_get(v, cut);
        uint32_t extra = fat_get(v, cut);
        fat_set(v, cut, fat_eoc(f));
        fat_free_chain(v, extra);
    }
    return 0;
}

/* ---------------- 目录遍历 ---------------- */
struct dir_ctx {
    struct volume *v;
    uint32_t clus;             /* 0 = FAT12/16 根目录区 */
    uint8_t  lfn[512];         /* UTF-16LE 收集 */
    uint32_t lfn_units;
    int      lfn_valid;
};

static void short_name(const uint8_t *raw, char out[16])
{
    uint32_t n = 0;
    for (int i = 0; i < 8 && raw[i] && raw[i] != ' '; ++i) {
        char c = (char)(raw[i] == 0x05 ? 0xe5 : raw[i]);
        out[n++] = (raw[12] & 0x08) ? ((c>='A'&&c<='Z') ? (char)(c+32) : c) : c;
    }
    if (raw[8] && raw[8] != ' ') {
        out[n++] = '.';
        for (int i = 8; i < 11 && raw[i] && raw[i] != ' '; ++i) {
            char c = (char)raw[i];
            out[n++] = (raw[12] & 0x10) ? ((c>='A'&&c<='Z') ? (char)(c+32) : c) : c;
        }
    }
    out[n] = 0;
}

static void dir_name(struct dir_ctx *d, const uint8_t *raw, char out[AI_FS_PATH])
{
    if (d->lfn_valid && d->lfn_units)
        fs_utf16_to_utf8(d->lfn, d->lfn_units, out, AI_FS_PATH);
    else short_name(raw, out);
    d->lfn_units = 0; d->lfn_valid = 0;
}

/* 返回 1 停止遍历 */
typedef int (*dir_item_cb_t)(struct dir_ctx *d, const uint8_t *raw,
                             uint64_t sec, uint32_t off, char *name, void *ctx);
static int dir_iter(struct volume *v, uint32_t clus, dir_item_cb_t cb, void *ctx)
{
    struct fat_priv *f = v->priv;
    struct dir_ctx d; fs_memset(&d, 0, sizeof(d)); d.v = v; d.clus = clus;
    if (clus == 0 && f->type != 32) {
        uint64_t s0 = f->rsvd + (uint64_t)f->numfats * f->fatsz;
        uint32_t nsec = (f->rootents * 32 + f->bps - 1) / f->bps;
        for (uint64_t s = s0; s < s0 + nsec; ++s) {
            if (f_rs(v, s, secbuf, f->bps)) return -1;
            for (uint32_t o = 0; o + 32 <= f->bps; o += 32) {
                const uint8_t *raw = secbuf + o;
                if (!raw[0]) return 0;
                if ((raw[11] & FAT_ATTR_LFN) == FAT_ATTR_LFN) {
                    int ord = raw[0] & 0x3f;
                    if (raw[0] & 0x40) { d.lfn_units = 0; d.lfn_valid = 1; }
                    if (ord >= 1 && ord <= 20) {
                        uint32_t base = (uint32_t)(ord - 1) * 13;
                        const uint8_t *src[3] = {raw+1, raw+14, raw+28};
                        uint32_t cnt[3] = {5,6,2}, base3[3] = {0,5,11};
                        for (int k = 0; k < 3; ++k)
                            for (uint32_t j = 0; j < cnt[k]; ++j) {
                                uint32_t pos = base + base3[k] + j;
                                if (pos >= 256) continue;
                                d.lfn[2*pos] = src[k][2*j];
                                d.lfn[2*pos+1] = src[k][2*j+1];
                            }
                        uint32_t u = (uint32_t)(ord - 1) * 13 + 13;
                        if (u > d.lfn_units) d.lfn_units = u;
                    }
                    continue;
                }
                if (raw[0] == 0xe5) { d.lfn_valid = 0; d.lfn_units = 0; continue; }
                char name[AI_FS_PATH];
                dir_name(&d, raw, name);
                if (cb(&d, raw, s, o, name, ctx)) return 0;
            }
        }
        return 0;
    }
    uint32_t c = clus ? clus : f->rootclus;
    for (int guard = 0; c && c < fat_bad(f) && guard < 1000000; ++guard) {
        for (uint32_t s = 0; s < f->spc; ++s) {
            uint64_t abs_sec = cluster_off(f, c) / f->bps + s;
            if (f_rs(v, abs_sec, secbuf, f->bps)) return -1;
            for (uint32_t o = 0; o + 32 <= f->bps; o += 32) {
                const uint8_t *raw = secbuf + o;
                if (!raw[0]) return 0;
                if ((raw[11] & FAT_ATTR_LFN) == FAT_ATTR_LFN) {
                    int ord = raw[0] & 0x3f;
                    if (raw[0] & 0x40) { d.lfn_units = 0; d.lfn_valid = 1; }
                    if (ord >= 1 && ord <= 20) {
                        uint32_t base = (uint32_t)(ord - 1) * 13;
                        const uint8_t *src[3] = {raw+1, raw+14, raw+28};
                        uint32_t cnt[3] = {5,6,2}, base3[3] = {0,5,11};
                        for (int k = 0; k < 3; ++k)
                            for (uint32_t j = 0; j < cnt[k]; ++j) {
                                uint32_t pos = base + base3[k] + j;
                                if (pos >= 256) continue;
                                d.lfn[2*pos] = src[k][2*j];
                                d.lfn[2*pos+1] = src[k][2*j+1];
                            }
                        uint32_t u = (uint32_t)(ord - 1) * 13 + 13;
                        if (u > d.lfn_units) d.lfn_units = u;
                    }
                    continue;
                }
                if (raw[0] == 0xe5) { d.lfn_valid = 0; d.lfn_units = 0; continue; }
                char name[AI_FS_PATH];
                dir_name(&d, raw, name);
                if (cb(&d, raw, abs_sec, o, name, ctx)) return 0;
            }
        }
        c = fat_get(v, c);
    }
    return 0;
}

static uint32_t entry_clus(const uint8_t *raw)
{
    uint32_t c = rd16(raw + 26);
    return (uint32_t)rd16(raw + 20) << 16 | c;
}
static void set_entry_clus(uint8_t *raw, uint32_t c)
{ wr16(raw+20, (uint16_t)(c>>16)); wr16(raw+26, (uint16_t)c); }

struct find_ctx {
    const char *want;
    int  ci;
    int  found;
    uint8_t raw[32];
    uint64_t sec;
    uint32_t off;
    uint32_t size, clus;
    char name[AI_FS_PATH];
};

static int find_cb(struct dir_ctx *d, const uint8_t *raw,
                   uint64_t sec, uint32_t off, char *name, void *ctx)
{
    struct find_ctx *f = ctx;
    if (raw[11] & FAT_ATTR_VOLUME) return 0;
    if (!fs_name_eq(name, f->want, f->ci)) return 0;
    f->found = 1;
    fs_memcpy(f->raw, raw, 32);
    f->sec = sec; f->off = off;
    f->size = rd32(raw + 28);
    f->clus = entry_clus(raw);
    fs_memcpy(f->name, name, AI_FS_PATH);
    (void)d;
    return 1;
}

/* 找到路径最后一项；返回 0 成功，同时返回父目录首簇 */
static int fat_lookup(struct volume *v, const char *path, struct find_ctx *out,
                      uint32_t *parent_clus)
{
    struct fat_priv *f = v->priv;
    const char *p = path;
    uint32_t clus = f->type == 32 ? f->rootclus : 0;
    char seg[AI_FS_PATH];
    while (*p) {
        const char *next = fs_path_next(p, seg, sizeof(seg));
        fs_memset(out, 0, sizeof(*out));
        out->want = seg; out->ci = 1;
        if (dir_iter(v, clus, find_cb, out)) return -1;
        if (!out->found) return -1;
        if (!next) { if (parent_clus) *parent_clus = clus; return 0; }
        if (!(out->raw[11] & FAT_ATTR_DIR)) return -1;
        clus = out->clus;
        p = next;
    }
    /* 路径为空 = 根目录 */
    if (parent_clus) *parent_clus = clus;
    out->found = 1; out->clus = clus;
    fs_memset(out->raw, 0, 32);
    out->raw[11] = FAT_ATTR_DIR;
    out->name[0] = 0;
    return 0;
}

static int list_cb(struct dir_ctx *d, const uint8_t *raw,
                   uint64_t sec, uint32_t off, char *name, void *ctx);

static int fat_list(struct volume *v, const char *path, fs_list_cb_t cb, void *ctx)
{
    struct find_ctx e; uint32_t parent;
    if (fat_lookup(v, path, &e, &parent)) return -1;
    uint32_t clus = path[0] ? e.clus : e.clus;   /* 空路径 -> fat_lookup 返回根目录簇 */
    if (!(e.raw[11] & FAT_ATTR_DIR)) return -1;
    struct { fs_list_cb_t cb; void *ctx; } lc = {cb, ctx};
    return dir_iter(v, clus, list_cb, &lc);
}

static int list_cb(struct dir_ctx *d, const uint8_t *raw,
                   uint64_t sec, uint32_t off, char *name, void *ctx)
{
    (void)d; (void)sec; (void)off;
    struct { fs_list_cb_t cb; void *ctx; } *lc = ctx;
    if (raw[0] == '.' && !raw[1]) return 0;
    if (raw[0] == '.' && raw[1] == '.' && !raw[2]) return 0;
    if (raw[11] & FAT_ATTR_VOLUME) return 0;
    return lc->cb(name, rd32(raw + 28), (raw[11] & FAT_ATTR_DIR) != 0, lc->ctx);
}


/* ---------------- 目录空槽与 8.3 短名 ---------------- */
static int dir_free_slot(struct volume *v, uint32_t clus, uint64_t *sec_out,
                         uint32_t *off_out)
{
    struct fat_priv *f = v->priv;
    if (clus == 0 && f->type != 32) {
        uint64_t s0 = f->rsvd + (uint64_t)f->numfats * f->fatsz;
        uint32_t nsec = (f->rootents * 32 + f->bps - 1) / f->bps;
        for (uint64_t s = s0; s < s0 + nsec; ++s) {
            if (f_rs(v, s, secbuf, f->bps)) return -1;
            for (uint32_t o = 0; o + 32 <= f->bps; o += 32) {
                if (secbuf[o] == 0xe5 || secbuf[o] == 0) {
                    *sec_out = s; *off_out = o; return 0;
                }
            }
        }
        return -1;                    /* FAT12/16 根目录固定大小，不可扩展 */
    }
    uint32_t c = clus ? clus : f->rootclus, last = 0;
    int grow = 0;
    for (int guard = 0; c && c < fat_bad(f) && guard < 1000000; ++guard) {
        for (uint32_t s = 0; s < f->spc; ++s) {
            uint64_t asec = cluster_off(f, c) / f->bps + s;
            if (f_rs(v, asec, secbuf, f->bps)) return -1;
            for (uint32_t o = 0; o + 32 <= f->bps; o += 32) {
                if (secbuf[o] == 0xe5 || secbuf[o] == 0) {
                    *sec_out = asec; *off_out = o; return 0;
                }
            }
        }
        last = c;
        uint32_t nxt = fat_get(v, c);
        if (nxt >= fat_bad(f)) { grow = 1; break; }
        c = nxt;
    }
    if (grow && last) {
        uint32_t nc = fat_alloc_chain(v, 1);
        if (!nc || fat_set(v, last, nc)) return -1;
        fs_memset(clbuf, 0, f->cluster_size);
        if (cluster_write(v, nc, clbuf)) return -1;
        *sec_out = cluster_off(f, nc) / f->bps;
        *off_out = 0;
        return 0;
    }
    return -1;
}

static int legal83(char c)
{
    if (c >= 'A' && c <= 'Z') return 1;
    if (c >= '0' && c <= '9') return 1;
    const char *extra = "$%'-_@~`!(){}^#&";
    for (const char *p = extra; *p; ++p) if (*p == c) return 1;
    return 0;
}

static void make_short_name(const char *name, uint8_t out[11], int seq)
{
    fs_memset(out, ' ', 11);
    const char *dot = (const char *)0;
    for (const char *p = name; *p; ++p) if (*p == '.') dot = p;
    const char *end = dot ? dot : name + fs_strlen(name);
    uint32_t i = 0;
    for (const char *p = name; p < end && i < 8; ++p) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c -= 32;
        if (legal83(c)) out[i++] = (uint8_t)c;
    }
    if (seq) {
        char tail[6]; int n = 0;
        int t = seq;
        tail[n++] = '~';
        if (t >= 10) { tail[n++] = (char)('0' + t/10); t %= 10; }
        tail[n++] = (char)('0' + t);
        uint32_t lim = i + (uint32_t)n < 8 ? i + (uint32_t)n : 8;
        for (uint32_t k = 0; i <= lim && k < (uint32_t)n; ++k) out[i++] = (uint8_t)tail[k];
        if (i > 8) i = 8;
    }
    if (dot && dot[1]) {
        uint32_t j = 0;
        for (const char *p = dot + 1; *p && *p != '.' && j < 3; ++p) {
            char c = *p;
            if (c >= 'a' && c <= 'z') c -= 32;
            if (legal83(c)) out[8 + j++] = (uint8_t)c;
        }
    }
}

static int entry_update(struct volume *v, uint64_t sec, uint32_t off,
                        const uint8_t *raw)
{
    struct fat_priv *f = v->priv;
    if (f_rs(v, sec, secbuf, f->bps)) return -1;
    fs_memcpy(secbuf + off, raw, 32);
    return f_ws(v, sec, secbuf, f->bps);
}

/* ---------------- ops ---------------- */
static int fat_read(struct volume *v, const char *path, void *buf,
                    uint32_t cap, uint32_t *got)
{
    struct find_ctx e;
    if (fat_lookup(v, path, &e, (uint32_t *)0)) return -1;
    if (e.raw[11] & FAT_ATTR_DIR) return -1;
    uint32_t n = chain_read(v, e.clus, buf, cap, e.size);
    if (got) *got = n;
    return 0;
}


/* 从文件内 off 起读 len 字节：沿簇链跳到起点后逐簇拷贝 */
static int fat_pread(struct volume *v, const char *path, uint64_t off,
                     void *buf, uint32_t len, uint32_t *got)
{
    struct find_ctx e;
    struct fat_priv *f = v->priv;
    if (fat_lookup(v, path, &e, (uint32_t *)0)) return -1;
    if (e.raw[11] & FAT_ATTR_DIR) return -1;
    if (off >= e.size) { if (got) *got = 0; return 0; }
    uint64_t want64 = e.size - off < len ? e.size - off : len;
    uint32_t want = (uint32_t)want64;
    uint32_t c = e.clus;
    uint64_t skip = (uint64_t)(off % f->cluster_size);
    uint32_t skip_clusters = (uint32_t)(off / f->cluster_size);
    uint32_t need_clusters = (uint32_t)((skip + want + f->cluster_size - 1) / f->cluster_size);
    uint32_t total = skip_clusters + need_clusters;
    /* 快路径：镜像生成器按递增簇号分配。先核实所需簇链连续，再一次多扇区
       读，避免逐簇 cluster_read + fat_get（与 chain_read 的快路径同理）。 */
    uint32_t cc = e.clus;
    int contiguous = 1;
    for (uint32_t i = 0; i < total; ++i) {
        if (cc < 2 || cc >= fat_bad(f)) { contiguous = 0; break; }
        if (i + 1 < total) {
            uint32_t nx = fat_get(v, cc);
            if (nx >= fat_bad(f) || nx != cc + 1) { contiguous = 0; break; }
            cc = nx;
        }
    }
    if (contiguous && total) {
        if (!vol_read_bytes(v, cluster_off(f, e.clus) + off, buf, want)) {
            if (got) *got = want;
            return 0;
        }
    }
    /* 慢路径：碎片簇，沿链跳到起点后逐簇拷贝 */
    c = e.clus;
    for (int guard = 0; c && c < fat_bad(f) && skip_clusters && guard < 1000000; ++guard) {
        c = fat_get(v, c);
        --skip_clusters;
    }
    uint32_t n = 0;
    uint8_t *out = buf;
    for (int guard = 0; c && c < fat_bad(f) && n < want && guard < 1000000; ++guard) {
        if (cluster_read(v, c, clbuf)) break;
        uint32_t start = (guard == 0) ? (uint32_t)skip : 0;
        uint32_t take = f->cluster_size - start < want - n ? f->cluster_size - start : want - n;
        fs_memcpy(out + n, clbuf + start, take);
        n += take;
        c = fat_get(v, c);
    }
    if (got) *got = n;
    return 0;
}

static int fat_write(struct volume *v, const char *path, const void *buf,
                     uint32_t len, int create)
{
    struct find_ctx e;
    uint8_t raw[32];
    uint64_t sec; uint32_t off;
    if (!fat_lookup(v, path, &e, (uint32_t *)0)) {
        if (e.raw[11] & FAT_ATTR_DIR) return -1;
        fs_memcpy(raw, e.raw, 32);
        sec = e.sec; off = e.off;
        uint32_t clus = e.clus;
        if (chain_write(v, &clus, buf, len)) return -1;
        set_entry_clus(raw, clus);
        wr32(raw + 28, len);
        return entry_update(v, sec, off, raw);
    }
    if (!create) return -1;
    /* 拆出父路径与文件名 */
    uint32_t plen = fs_strlen(path);
    char parent[AI_FS_PATH];
    uint32_t last_slash = 0;
    for (uint32_t i = 0; i < plen; ++i) if (path[i] == '/') last_slash = i + 1;
    if (last_slash >= sizeof(parent)) return -1;
    fs_memcpy(parent, path, last_slash);
    parent[last_slash] = 0;
    const char *fname = path + last_slash;
    struct find_ctx pe;
    uint32_t parent_clus;
    if (fat_lookup(v, parent, &pe, &parent_clus)) return -1;
    uint32_t clus = parent[0] ? pe.clus : pe.clus;

    uint8_t sn[11];
    make_short_name(fname, sn, 0);
    /* 若同名已存在则加 ~n 尾缀 */
    for (int seq = 0; seq < 100; ++seq) {
        char cand[16];
        uint32_t n = 0;
        for (int i = 0; i < 8 && sn[i] != ' '; ++i) cand[n++] = (char)sn[i];
        if (sn[8] != ' ') {
            cand[n++] = '.';
            for (int i = 8; i < 11 && sn[i] != ' '; ++i) cand[n++] = (char)sn[i];
        }
        cand[n] = 0;
        struct find_ctx chk;
        chk.want = cand; chk.ci = 1; chk.found = 0;
        if (dir_iter(v, clus, find_cb, &chk), chk.found) { make_short_name(fname, sn, seq + 1); continue; }
        break;
    }
    if (dir_free_slot(v, clus, &sec, &off)) return -1;
    fs_memset(raw, 0, 32);
    fs_memcpy(raw, sn, 11);
    raw[11] = FAT_ATTR_ARCH;
    uint32_t nc = 0;
    if (len && chain_write(v, &nc, buf, len)) return -1;
    set_entry_clus(raw, nc);
    wr32(raw + 28, len);
    return entry_update(v, sec, off, raw);
}

static int fat_del(struct volume *v, const char *path)
{
    struct find_ctx e;
    if (fat_lookup(v, path, &e, (uint32_t *)0)) return -1;
    if (e.raw[11] & FAT_ATTR_DIR) return -1;   /* 非空目录删除不支持 */
    if (e.clus) fat_free_chain(v, e.clus);
    uint8_t raw[32];
    fs_memcpy(raw, e.raw, 32);
    raw[0] = 0xe5;
    return entry_update(v, e.sec, e.off, raw);
}

static int fat_stat(struct volume *v, const char *path, uint32_t *size, int *is_dir)
{
    struct find_ctx e;
    if (fat_lookup(v, path, &e, (uint32_t *)0)) return -1;
    if (size) *size = e.size;
    if (is_dir) *is_dir = (e.raw[11] & FAT_ATTR_DIR) ? 1 : 0;
    return 0;
}

static const struct fs_ops fat_ops = {
    .list  = fat_list,
    .read  = fat_read,
    .write = fat_write,
    .del   = fat_del,
    .stat  = fat_stat,
    .pread = fat_pread,
};
