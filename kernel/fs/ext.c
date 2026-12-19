/* ==========================================================================
 * AI OS ext2 / ext3 / ext4 读写驱动
 *  - 超级块/组描述符（32 位与 64 位描述符）、inode 位图/块位图
 *  - ext4 extent 树与 ext2/3 直接+一级/二级/三级间接块映射
 *  - 线性目录项、文件读、覆盖写（可扩容）、新建文件、删除、stat
 *  - 兼容 has_journal / flex_bg / metadata_csum（不回放日志、不重算校验和）
 * ========================================================================== */
#include <stdint.h>
#include <ai/fs.h>
#include "fs_internal.h"

#define EXT4_INCOMPAT_EXTENTS  0x0040u
#define EXT4_INCOMPAT_64BIT    0x0080u
#define EXT4_INODE_EXTENTS     0x00080000u
#define EXT4_EXT_MAGIC         0xf30au
#define EXT4_S_IFREG           0x8000u
#define EXT4_S_IFDIR           0x4000u

struct ext_priv {
    uint32_t block, bpg, ipg, inode_size, first_data_block, desc_size;
    uint32_t incompat, compat, ro_compat, groups;
    uint64_t blocks, inodes;
    int      extents, bit64;
};

static struct ext_priv slots[AI_VOL_MAX];
static uint8_t blk[65536];        /* 一个文件系统块（<= 64 KiB） */
static uint8_t ino[1024];
static uint8_t desc[64];
static uint8_t scratch[65536];

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{ return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24); }
static void wr16(uint8_t *p, uint16_t v) { p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); }
static void wr32(uint8_t *p, uint32_t v)
{ for (int i=0;i<4;++i) p[i]=(uint8_t)(v>>(8*i)); }

static const struct fs_ops ext_ops;

int ext_mount(struct volume *v)
{
    if (g_vol_count >= AI_VOL_MAX) return -1;
    struct ext_priv *e = &slots[g_vol_count];
    fs_memset(e, 0, sizeof(*e));
    static uint8_t sb[1024];
    if (vol_read_bytes(v, 1024, sb, 1024)) return -1;
    if (rd16(sb + 56) != 0xef53) return -1;
    e->inodes = rd32(sb + 0);
    e->blocks = rd32(sb + 4) | ((e->bit64 ? 0u : 0u)); /* 64bit 高位见下 */
    e->first_data_block = rd32(sb + 20);
    e->block = 1024u << rd32(sb + 24);
    e->bpg = rd32(sb + 32);
    e->ipg = rd32(sb + 40);
    e->compat = rd32(sb + 92);
    e->incompat = rd32(sb + 96);
    e->ro_compat = rd32(sb + 100);
    e->inode_size = rd16(sb + 88);
    e->desc_size = rd16(sb + 254);
    e->bit64 = (e->incompat & EXT4_INCOMPAT_64BIT) != 0;
    e->extents = (e->incompat & EXT4_INCOMPAT_EXTENTS) != 0;
    if (e->bit64) e->blocks |= (uint64_t)rd32(sb + 0x150) << 32;  /* s_blocks_count_hi */
    if (!e->desc_size) e->desc_size = e->bit64 ? 64 : 32;
    if (!e->block || e->block > 65536 || !e->bpg || !e->ipg ||
        !e->inode_size || e->inode_size > 1024) return -1;
    e->groups = (uint32_t)((e->inodes + e->ipg - 1) / e->ipg);
    if (!e->groups) return -1;
    const uint8_t *lab = sb + 120;
    uint32_t i;
    for (i = 0; i < AI_FS_LABEL - 1 && i < 16 && lab[i]; ++i) v->label[i] = (char)lab[i];
    v->label[i] = 0;
    v->block_size = e->block;
    v->total_bytes = e->blocks * e->block;
    v->free_bytes = (uint64_t)rd32(sb + 12) * e->block;
    v->priv = e;
    v->ops = &ext_ops;
    return 0;
}

static int e_read_block(struct volume *v, uint64_t b, uint8_t *buf)
{ struct ext_priv *e = v->priv; return vol_read_bytes(v, b * e->block, buf, e->block); }
static int e_write_block(struct volume *v, uint64_t b, const uint8_t *buf)
{ struct ext_priv *e = v->priv; return vol_write_bytes(v, b * e->block, buf, e->block); }

static uint64_t desc_field(struct volume *v, uint32_t g, int which)
{
    struct ext_priv *e = v->priv;
    uint64_t off = (uint64_t)(e->first_data_block + 1) * e->block +
                   (uint64_t)g * e->desc_size;
    if (vol_read_bytes(v, off, desc, e->desc_size)) return 0;
    uint32_t lo = 0, hi = 0;
    switch (which) {
    case 0: lo = rd32(desc + 0);  hi = e->bit64 ? rd32(desc + 0x20) : 0; break; /* block bitmap */
    case 1: lo = rd32(desc + 4);  hi = e->bit64 ? rd32(desc + 0x24) : 0; break; /* inode bitmap */
    case 2: lo = rd32(desc + 8);  hi = e->bit64 ? rd32(desc + 0x28) : 0; break; /* inode table */
    default: return 0;
    }
    return (uint64_t)lo | ((uint64_t)hi << 32);
}

static void desc_update_free(struct volume *v, uint32_t g, int which, int delta)
{
    struct ext_priv *e = v->priv;
    uint64_t off = (uint64_t)(e->first_data_block + 1) * e->block +
                   (uint64_t)g * e->desc_size;
    if (vol_read_bytes(v, off, desc, e->desc_size)) return;
    uint32_t p = which == 0 ? 12 : 14;   /* free_blocks_count_lo / free_inodes_count_lo */
    uint32_t val = rd16(desc + p);
    if (delta < 0 && val == 0) return;
    val = (uint32_t)((int64_t)val + delta);
    wr16(desc + p, (uint16_t)val);
    if (e->bit64) {
        uint32_t hp = which == 0 ? 0x2c : 0x2e;
        uint32_t hv = rd16(desc + hp);
        hv = (uint32_t)((int64_t)hv + (val >> 16));
        wr16(desc + hp, (uint16_t)hv);
    }
    vol_write_bytes(v, off, desc, e->desc_size);
    /* 同步超级块空闲计数 */
    static uint8_t sb[1024];
    if (!vol_read_bytes(v, 1024, sb, 1024)) {
        uint32_t sp = which == 0 ? 12 : 16;
        uint32_t sv = rd32(sb + sp);
        sv = (uint32_t)((int64_t)sv + delta);
        wr32(sb + sp, sv);
        vol_write_bytes(v, 1024, sb, 1024);
    }
}

static int e_read_inode(struct volume *v, uint32_t num, uint8_t *buf)
{
    struct ext_priv *e = v->priv;
    if (!num || num > e->inodes) return -1;
    uint32_t g = (num - 1) / e->ipg, idx = (num - 1) % e->ipg;
    uint64_t table = desc_field(v, g, 2);
    if (!table) return -1;
    fs_memset(buf, 0, e->inode_size);
    return vol_read_bytes(v, table * e->block + (uint64_t)idx * e->inode_size,
                          buf, e->inode_size);
}
static int e_write_inode(struct volume *v, uint32_t num, const uint8_t *buf)
{
    struct ext_priv *e = v->priv;
    uint32_t g = (num - 1) / e->ipg, idx = (num - 1) % e->ipg;
    uint64_t table = desc_field(v, g, 2);
    if (!table) return -1;
    return vol_write_bytes(v, table * e->block + (uint64_t)idx * e->inode_size,
                           buf, e->inode_size);
}
static uint64_t e_inode_size(const uint8_t *buf)
{ return (uint64_t)rd32(buf + 4) | ((uint64_t)rd32(buf + 108) << 32); }
static void e_set_inode_size(uint8_t *buf, uint64_t s)
{ wr32(buf + 4, (uint32_t)s); wr32(buf + 108, (uint32_t)(s >> 32)); }

/* 位图操作：分配一项，返回全局块号/索引；失败 0 */
static uint32_t bitmap_alloc(struct volume *v, int which)
{
    struct ext_priv *e = v->priv;
    uint32_t per_group = which == 0 ? e->bpg : e->ipg;
    for (uint32_t g = 0; g < e->groups; ++g) {
        uint64_t bb = desc_field(v, g, which);
        if (!bb) continue;
        if (e_read_block(v, bb, blk)) continue;
        for (uint32_t byte = 0; byte < e->block && byte < per_group / 8; ++byte) {
            if (blk[byte] == 0xff) continue;
            for (int bit = 0; bit < 8; ++bit) {
                if (blk[byte] & (1u << bit)) continue;
                uint32_t idx = byte * 8 + (uint32_t)bit;
                if (idx >= per_group) break;
                blk[byte] |= (uint8_t)(1u << bit);
                if (e_write_block(v, bb, blk)) return 0;
                desc_update_free(v, g, which, -1);
                return (which == 0 ? e->first_data_block + g * e->bpg + idx
                                  : g * e->ipg + idx + 1);
            }
        }
    }
    return 0;
}
static void bitmap_free(struct volume *v, int which, uint32_t global)
{
    struct ext_priv *e = v->priv;
    uint32_t per_group = which == 0 ? e->bpg : e->ipg;
    uint32_t g, idx;
    if (which == 0) {
        if (global < e->first_data_block) return;
        uint64_t t = global - e->first_data_block;
        g = (uint32_t)(t / e->bpg); idx = (uint32_t)(t % e->bpg);
    } else {
        if (!global) return;
        g = (global - 1) / e->ipg; idx = (global - 1) % e->ipg;
    }
    uint64_t bb = desc_field(v, g, which);
    if (!bb || idx >= per_group || e_read_block(v, bb, blk)) return;
    uint32_t byte = idx / 8; int bit = idx % 8;
    if (!(blk[byte] & (1u << bit))) return;
    blk[byte] &= (uint8_t)~(1u << bit);
    if (!e_write_block(v, bb, blk)) desc_update_free(v, g, which, +1);
}

/* ---------------- 逻辑块映射 ---------------- */
struct ext_node { uint8_t *buf; uint32_t block; };

/* 从 inode 的 i_block 出发，找到含 logical 的叶子 extent 节点，返回节点缓冲 */
static int extent_leaf(struct volume *v, uint32_t inum, uint8_t *in,
                       uint64_t logical, uint8_t *node, uint64_t *node_block,
                       int create)
{
    fs_memcpy(node, in + 40, 60);
    *node_block = 0;                    /* 0 = inode 内嵌根节点 */
    int depth = rd16(node + 6);
    for (int level = 0; level < 4 && depth > 0; ++level) {
        uint16_t cnt = rd16(node + 2);
        if (rd16(node) != EXT4_EXT_MAGIC) return -1;
        uint64_t child = 0;
        for (uint16_t i = 0; i < cnt; ++i) {
            const uint8_t *p = node + 12 + 12*i;
            uint32_t eb = rd32(p);
            if (eb <= logical) child = (uint64_t)rd32(p + 4) | ((uint64_t)rd16(p + 8) << 32);
            else break;
        }
        if (!child) return -1;
        if (e_read_block(v, child, scratch)) return -1;
        fs_memcpy(node, scratch, 60);
        *node_block = child;
        depth = rd16(node + 6);
    }
    (void)create;
    if (rd16(node) != EXT4_EXT_MAGIC) return -1;
    return 0;
}

static int extent_write_node(struct volume *v, uint32_t inum, uint8_t *in,
                             uint8_t *node, uint64_t node_block)
{
    if (!node_block) { fs_memcpy(in + 40, node, 60); return e_write_inode(v, inum, in); }
    if (e_read_block(v, node_block, scratch)) return -1;
    fs_memcpy(scratch, node, 60);
    return e_write_block(v, node_block, scratch);
}

/* 追加/扩展 extent：仅在深度 0 的根节点（或叶子节点有空间）时支持 */
static uint32_t extent_add(struct volume *v, uint32_t inum, uint8_t *in,
                           uint64_t logical)
{
    uint8_t node[60]; uint64_t nb;
    if (extent_leaf(v, inum, in, logical, node, &nb, 1)) return 0;
    if (rd16(node + 6) != 0) return 0;
    uint16_t cnt = rd16(node + 2), max = rd16(node + 4);
    /* 尝试扩展最后一个 extent（连续分配） */
    uint32_t phys = bitmap_alloc(v, 0);
    if (!phys) return 0;
    if (cnt && cnt <= 6 && logical == (uint64_t)rd32(node + 12 + 12*(cnt-1)) +
                                    (rd16(node + 12 + 12*(cnt-1) + 4) & 0x7fff)) {
        uint8_t *p = node + 12 + 12*(cnt-1);
        uint64_t start = (uint64_t)rd32(p + 8) | ((uint64_t)rd16(p + 10) << 32);
        uint32_t len = rd16(p + 4) & 0x7fff;
        if (phys == (uint32_t)(start + len)) {       /* 位图恰好给到连续块 */
            wr16(p + 4, (uint16_t)(len + 1));
            if (!extent_write_node(v, inum, in, node, nb)) return phys;
            bitmap_free(v, 0, phys);
            return 0;
        }
    }
    if (cnt >= max || cnt > 5 || (uint32_t)(12 + 12*(cnt + 1)) > 60) {
        bitmap_free(v, 0, phys);
        return 0;
    }
    uint8_t *p = node + 12 + 12*cnt;
    wr32(p, (uint32_t)logical);
    wr16(p + 4, 1);
    wr32(p + 8, (uint32_t)phys);
    wr16(p + 10, 0);
    wr16(node + 2, (uint16_t)(cnt + 1));
    if (extent_write_node(v, inum, in, node, nb)) { bitmap_free(v, 0, phys); return 0; }
    return phys;
}

/* 间接块映射（ext2/3 与非 extent inode） */
static uint32_t indirect_map(struct volume *v, uint32_t inum, uint8_t *in,
                             uint64_t logical, int create)
{
    struct ext_priv *e = v->priv;
    uint32_t ptrs = e->block / 4;
    uint64_t l = logical;
    uint32_t *slot;
    int level;
    if (l < 12) {
        uint32_t phys = rd32(in + 40 + 4*l);
        if (!phys && create) {
            phys = bitmap_alloc(v, 0);
            if (!phys) return 0;
            wr32(in + 40 + 4*(uint32_t)l, phys);
            if (e_write_inode(v, inum, in)) return 0;
        }
        return phys;
    }
    if (l < 12 + (uint64_t)ptrs) {
        slot = (uint32_t *)(in + 40 + 4*12); l -= 12; level = 1;
    } else if (l < 12 + (uint64_t)ptrs + (uint64_t)ptrs * ptrs) {
        slot = (uint32_t *)(in + 40 + 4*13); l -= 12 + ptrs; level = 2;
    } else {
        slot = (uint32_t *)(in + 40 + 4*14);
        l -= 12 + ptrs + (uint64_t)ptrs * ptrs; level = 3;
    }
    uint64_t cur = *slot;
    int dirty = 0;
    for (int lv = level; lv >= 1; --lv) {
        uint64_t div = 1;
        for (int k = 1; k < lv; ++k) div *= ptrs;
        uint32_t idx = (uint32_t)(l / div);
        l %= div;
        if (!cur) {
            if (!create) return 0;
            uint32_t nb = bitmap_alloc(v, 0);
            if (!nb) return 0;
            fs_memset(blk, 0, e->block);
            if (e_write_block(v, nb, blk)) return 0;
            if (lv == level) { *slot = nb; dirty = 1; }
            cur = nb;
        }
        if (e_read_block(v, cur, scratch)) return 0;
        uint32_t *tab = (uint32_t *)scratch;
        uint32_t nxt = tab[idx];
        if (lv == 1) {
            if (!nxt && create) {
                nxt = bitmap_alloc(v, 0);
                if (nxt) { tab[idx] = nxt; e_write_block(v, cur, scratch); }
            }
            if (dirty) e_write_inode(v, inum, in);
            return nxt;
        }
        if (!nxt) {
            if (!create) return 0;
            nxt = bitmap_alloc(v, 0);
            if (!nxt) return 0;
            fs_memset(blk, 0, e->block);
            if (e_write_block(v, nxt, blk)) return 0;
            tab[idx] = nxt;
            if (e_write_block(v, cur, scratch)) return 0;
        }
        cur = nxt;
    }
    if (dirty) e_write_inode(v, inum, in);
    return 0;
}

static uint32_t e_map_block(struct volume *v, uint32_t inum, uint8_t *in,
                            uint64_t logical, int create)
{
    struct ext_priv *e = v->priv;
    if (rd32(in + 32) & EXT4_INODE_EXTENTS) {
        uint8_t node[60]; uint64_t nb;
        if (e->block > 65536) return 0;
        if (extent_leaf(v, inum, in, logical, node, &nb, create)) return 0;
        uint16_t cnt = rd16(node + 2);
        for (uint16_t i = 0; i < cnt && i < 6; ++i) {
            const uint8_t *p = node + 12 + 12*i;
            uint32_t eb = rd32(p), len = rd16(p + 4);
            if (len > 32768) len -= 32768;         /* 未初始化 extent 视为已用 */
            if (logical >= eb && logical < (uint64_t)eb + len) {
                uint64_t st = (uint64_t)rd32(p + 8) | ((uint64_t)rd16(p + 10) << 32);
                return (uint32_t)(st + (logical - eb));
            }
        }
        return create ? extent_add(v, inum, in, logical) : 0;
    }
    return indirect_map(v, inum, in, logical, create);
}

/* ---------------- 目录 ---------------- */
struct dirent_cb { const char *want; int ci, found, is_dir; uint32_t ino; uint32_t size; };
static int dirent_scan(struct volume *v, uint8_t *dir_in, uint32_t dir_inum,
                       int (*cb)(const char*, uint32_t, uint32_t, uint32_t, uint32_t, void*),
                       void *ctx)
{
    struct ext_priv *e = v->priv;
    uint64_t size = e_inode_size(dir_in);
    uint64_t nblk = (size + e->block - 1) / e->block;
    for (uint64_t lb = 0; lb < nblk && lb < 4096; ++lb) {
        uint32_t pb = e_map_block(v, dir_inum, dir_in, lb, 0);
        if (!pb || e_read_block(v, pb, blk)) continue;
        uint32_t off = 0;
        while (off + 8 <= e->block) {
            uint32_t inum = rd32(blk + off);
            uint32_t rec = rd16(blk + off + 4);
            if (rec < 8 || off + rec > e->block) break;
            uint32_t nl = blk[off + 6];
            if (nl && inum && off + 8 + nl <= e->block) {
                char name[AI_FS_PATH];
                uint32_t n = nl < AI_FS_PATH - 1 ? nl : AI_FS_PATH - 1;
                fs_memcpy(name, blk + off + 8, n);
                name[n] = 0;
                uint32_t child_size = 0;
                if (cb(name, inum, pb, off, rec, ctx)) return 1;
                (void)child_size;
            }
            off += rec;
        }
    }
    return 0;
}

static int find_dirent(const char *name, uint32_t inum, uint32_t pb,
                       uint32_t off, uint32_t rec, void *ctx)
{
    struct dirent_cb *d = ctx;
    (void)pb; (void)off; (void)rec;
    if (!fs_name_eq(name, d->want, d->ci)) return 0;
    d->found = 1; d->ino = inum;
    return 1;
}

static int e_lookup(struct volume *v, const char *path, uint32_t *inum,
                    uint8_t *in, uint32_t *parent_inum)
{
    uint32_t cur = 2;
    if (e_read_inode(v, cur, in)) return -1;
    if (parent_inum) *parent_inum = 2;
    const char *p = path;
    char seg[AI_FS_PATH];
    while (*p) {
        const char *next = fs_path_next(p, seg, sizeof(seg));
        struct dirent_cb d; fs_memset(&d, 0, sizeof(d));
        d.want = seg; d.ci = 1;
        if (!dirent_scan(v, in, cur, find_dirent, &d)) return -1;
        if (!d.found) return -1;
        if (parent_inum) *parent_inum = cur;
        cur = d.ino;
        if (e_read_inode(v, cur, in)) return -1;
        p = next ? next : (const char *)0;
        if (!p) break;
    }
    *inum = cur;
    return 0;
}

struct list_ctx { fs_list_cb_t cb; void *ctx; struct volume *v; };
static int list_dirent(const char *name, uint32_t inum, uint32_t pb,
                       uint32_t off, uint32_t rec, void *ctx)
{
    struct list_ctx *l = ctx;
    (void)pb; (void)off; (void)rec;
    if (!fs_strcmp(name, ".") || !fs_strcmp(name, "..")) return 0;
    static uint8_t child[1024];
    uint32_t size = 0; int is_dir = 0;
    struct ext_priv *e = l->v->priv;
    if (!e_read_inode(l->v, inum, child)) {
        uint16_t mode = rd16(child);
        size = (uint32_t)e_inode_size(child);
        is_dir = (mode & 0xf000) == EXT4_S_IFDIR;
    }
    (void)e;
    return l->cb(name, size, is_dir, l->ctx) ? 1 : 0;
}
static int e_list(struct volume *v, const char *path, fs_list_cb_t cb, void *ctx)
{
    uint8_t in[1024]; uint32_t inum;
    if (e_lookup(v, path, &inum, in, (uint32_t *)0)) return -1;
    if ((rd16(in) & 0xf000) != EXT4_S_IFDIR) return -1;
    struct list_ctx l = {cb, ctx, v};
    dirent_scan(v, in, inum, list_dirent, &l);
    return 0;
}

static int e_read(struct volume *v, const char *path, void *buf,
                  uint32_t cap, uint32_t *got)
{
    struct ext_priv *e = v->priv;
    uint8_t in[1024]; uint32_t inum;
    if (e_lookup(v, path, &inum, in, (uint32_t *)0)) return -1;
    if ((rd16(in) & 0xf000) == EXT4_S_IFDIR) return -1;
    uint64_t size = e_inode_size(in);
    uint64_t want = size < cap ? size : cap;
    uint64_t off = 0;
    uint8_t *out = buf;
    while (off < want) {
        uint64_t lb = off / e->block;
        uint32_t pb = e_map_block(v, inum, in, lb, 0);
        if (!pb || e_read_block(v, pb, blk)) break;
        uint32_t skip = (uint32_t)(off % e->block);
        uint32_t n = e->block - skip < want - off ? e->block - skip : (uint32_t)(want - off);
        fs_memcpy(out + off, blk + skip, n);
        off += n;
    }
    if (got) *got = (uint32_t)off;
    return 0;
}


/* 从 inode 数据 off 起读 len 字节，复用 extent/间接块映射 */
static int e_pread(struct volume *v, const char *path, uint64_t off,
                   void *buf, uint32_t len, uint32_t *got)
{
    struct ext_priv *e = v->priv;
    uint8_t in[1024]; uint32_t inum;
    if (e_lookup(v, path, &inum, in, (uint32_t *)0)) return -1;
    if ((rd16(in) & 0xf000) == EXT4_S_IFDIR) return -1;
    uint64_t size = e_inode_size(in);
    if (off >= size) { if (got) *got = 0; return 0; }
    uint64_t want = size - off < len ? size - off : len;
    uint64_t pos = off, n = 0;
    uint8_t *out = buf;
    while (n < want) {
        uint64_t lb = pos / e->block;
        uint32_t pb = e_map_block(v, inum, in, lb, 0);
        if (!pb || e_read_block(v, pb, blk)) break;
        uint32_t skip = (uint32_t)(pos % e->block);
        uint32_t take = e->block - skip < want - n ? e->block - skip : (uint32_t)(want - n);
        fs_memcpy(out + n, blk + skip, take);
        n += take; pos += take;
    }
    if (got) *got = (uint32_t)n;
    return 0;
}

static int e_write(struct volume *v, const char *path, const void *buf,
                   uint32_t len, int create)
{
    struct ext_priv *e = v->priv;
    uint8_t in[1024]; uint32_t inum;
    if (e_lookup(v, path, &inum, in, (uint32_t *)0)) { return -1; }
    if ((rd16(in) & 0xf000) == EXT4_S_IFDIR) return -1;
    const uint8_t *src = buf;
    uint32_t off = 0;
    while (off < len) {
        uint64_t lb = off / e->block;
        uint32_t pb = e_map_block(v, inum, in, lb, 1);
        if (!pb) return -1;
        uint32_t skip = (uint32_t)(off % e->block);
        uint32_t n = e->block - skip < len - off ? e->block - skip : len - off;
        if (skip || n < e->block) { if (e_read_block(v, pb, blk)) return -1; }
        else fs_memset(blk, 0, e->block);
        fs_memcpy(blk + skip, src + off, n);
        if (e_write_block(v, pb, blk)) return -1;
        off += n;
    }
    e_set_inode_size(in, len);
    return e_write_inode(v, inum, in);
}

/* 在目录块内插入一项（拆分最后一项的 rec_len） */
static int dir_insert(struct volume *v, uint32_t dir_inum, uint8_t *dir_in,
                      const char *name, uint32_t child)
{
    struct ext_priv *e = v->priv;
    uint64_t size = e_inode_size(dir_in);
    uint64_t nblk = (size + e->block - 1) / e->block;
    for (uint64_t lb = 0; lb < nblk && lb < 4096; ++lb) {
        uint32_t pb = e_map_block(v, dir_inum, dir_in, lb, 0);
        if (!pb || e_read_block(v, pb, blk)) continue;
        uint32_t off = 0, last = 0;
        while (off + 8 <= e->block) {
            uint32_t rec = rd16(blk + off + 4);
            if (rec < 8 || off + rec > e->block) break;
            last = off;
            off += rec;
        }
        if (!last) continue;
        uint32_t last_rec = rd16(blk + last + 4);
        uint32_t nl = blk[last + 6];
        uint32_t used = 8 + ((nl + 3) & ~3u);
        uint32_t need = 8 + ((fs_strlen(name) + 3) & ~3u);
        if (last_rec >= used + need) {
            wr16(blk + last + 4, (uint16_t)used);
            uint32_t np = last + used;
            wr32(blk + np, child);
            wr16(blk + np + 4, (uint16_t)(last_rec - used));
            blk[np + 6] = (uint8_t)fs_strlen(name);
            blk[np + 7] = 1;                    /* EXT2_FT_REG_FILE */
            fs_memcpy(blk + np + 8, name, fs_strlen(name));
            return e_write_block(v, pb, blk);
        }
    }
    return -1;                                  /* 目录需扩块：当前不支持 */
}

static int e_create(struct volume *v, const char *path, const void *buf,
                    uint32_t len)
{
    uint32_t plen = fs_strlen(path), last_slash = 0;
    for (uint32_t i = 0; i < plen; ++i) if (path[i] == '/') last_slash = i + 1;
    char parent[AI_FS_PATH];
    if (last_slash >= sizeof(parent)) return -1;
    fs_memcpy(parent, path, last_slash); parent[last_slash] = 0;
    const char *fname = path + last_slash;
    if (!fname[0]) return -1;
    uint8_t pin[1024]; uint32_t pinum;
    if (e_lookup(v, parent, &pinum, pin, (uint32_t *)0)) return -1;
    uint32_t inum = bitmap_alloc(v, 1);
    if (!inum) return -1;
    fs_memset(ino, 0, 1024);
    wr16(ino, 0x81a4);                          /* S_IFREG | 0644 */
    wr16(ino + 26, 1);                          /* i_links_count */
    wr32(ino + 32, (v->priv && ((struct ext_priv *)v->priv)->extents)
                        ? EXT4_INODE_EXTENTS : 0);
    if (rd32(ino + 32)) {
        wr16(ino + 40, EXT4_EXT_MAGIC);
        wr16(ino + 42, 0);
        wr16(ino + 44, 5);                      /* 根节点最多 4+? 60/12-1=4 */
        wr16(ino + 46, 0);
    }
    if (e_write_inode(v, inum, ino)) return -1;
    if (dir_insert(v, pinum, pin, fname, inum)) { bitmap_free(v, 1, inum); return -1; }
    /* 复用 e_write 的覆盖写路径（此时 lookup 能找到新项） */
    return e_write(v, path, buf, len, 0);
}

static int e_del(struct volume *v, const char *path)
{
    struct ext_priv *e = v->priv;
    uint32_t plen = fs_strlen(path), last_slash = 0;
    for (uint32_t i = 0; i < plen; ++i) if (path[i] == '/') last_slash = i + 1;
    char parent[AI_FS_PATH];
    if (last_slash >= sizeof(parent)) return -1;
    fs_memcpy(parent, path, last_slash); parent[last_slash] = 0;
    const char *fname = path + last_slash;
    uint8_t pin[1024]; uint32_t pinum;
    if (e_lookup(v, parent, &pinum, pin, (uint32_t *)0)) return -1;
    uint8_t in[1024]; uint32_t inum;
    if (e_lookup(v, path, &inum, in, (uint32_t *)0)) return -1;
    /* 释放数据块 */
    uint64_t size = e_inode_size(in), nblk = (size + e->block - 1) / e->block;
    for (uint64_t lb = 0; lb < nblk && lb < 4096; ++lb) {
        uint32_t pb = e_map_block(v, inum, in, lb, 0);
        if (pb) bitmap_free(v, 0, pb);
    }
    /* 从目录中摘除：把前一项 rec_len 合并 */
    uint64_t ds = e_inode_size(pin), dn = (ds + e->block - 1) / e->block;
    for (uint64_t lb = 0; lb < dn && lb < 4096; ++lb) {
        uint32_t pb = e_map_block(v, pinum, pin, lb, 0);
        if (!pb || e_read_block(v, pb, blk)) continue;
        uint32_t off = 0, prev = 0xffffffffu;
        while (off + 8 <= e->block) {
            uint32_t rec = rd16(blk + off + 4);
            if (rec < 8 || off + rec > e->block) break;
            uint32_t nl = blk[off + 6];
            char nm[AI_FS_PATH];
            uint32_t cn = nl < AI_FS_PATH - 1 ? nl : AI_FS_PATH - 1;
            fs_memcpy(nm, blk + off + 8, cn); nm[cn] = 0;
            if (nl && rd32(blk + off) == inum && fs_name_eq(nm, fname, 1)) {
                if (prev != 0xffffffffu)
                    wr16(blk + prev + 4, (uint16_t)(rd16(blk + prev + 4) + rec));
                else wr32(blk + off, 0);
                e_write_block(v, pb, blk);
                bitmap_free(v, 1, inum);
                return 0;
            }
            prev = off; off += rec;
        }
    }
    return -1;
}

static int e_stat(struct volume *v, const char *path, uint32_t *size, int *is_dir)
{
    uint8_t in[1024]; uint32_t inum;
    if (e_lookup(v, path, &inum, in, (uint32_t *)0)) return -1;
    if (size) *size = (uint32_t)e_inode_size(in);
    if (is_dir) *is_dir = (rd16(in) & 0xf000) == EXT4_S_IFDIR;
    return 0;
}

static int ext_write_dispatch(struct volume *v, const char *path,
                             const void *buf, uint32_t len, int create)
{
    uint8_t in[1024]; uint32_t inum;
    if (!e_lookup(v, path, &inum, in, (uint32_t *)0))
        return e_write(v, path, buf, len, 0);
    return create ? e_create(v, path, buf, len) : -1;
}
static const struct fs_ops ext_ops = {
    .list = e_list, .read = e_read, .pread = e_pread, .write = ext_write_dispatch,
    .del = e_del, .stat = e_stat,
};
