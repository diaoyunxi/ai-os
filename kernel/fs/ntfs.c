/* ==========================================================================
 * AI OS NTFS 读写驱动
 *  - $BOOT 解析、$MFT runlist、MFT 记录 fixup(USA)、属性遍历
 *  - $DATA 常驻/非常驻 mapping pairs、$INDEX_ROOT / $INDEX_ALLOCATION 目录枚举
 *  - 文件读、覆盖写（常驻改 MFT 记录 / 非常驻覆盖已分配簇）、stat
 *  - 边界：不写 $LogFile 事务、不做索引 B+ 树插入（新建/删除/扩容不支持）
 * ========================================================================== */
#include <stdint.h>
#include <ai/fs.h>
#include "fs_internal.h"


#define MFT_ROOT   5
#define ATTR_STD   0x10
#define ATTR_FNAME 0x30
#define ATTR_DATA  0x80
#define ATTR_IDXROOT 0x90
#define ATTR_IDXALLOC 0xa0
#define ATTR_BITMAP  0xb0
#define ATTR_END   0xffffffffu

struct ntfs_run { uint64_t vcn, lcn, len; };
struct ntfs_priv {
    uint32_t bps, spc, cluster, rec_size, idx_size;
    uint64_t mft_lcn, total_sec;
    struct ntfs_run runs[24];
    int      nruns;
};
static struct ntfs_priv slots[AI_VOL_MAX];
static uint8_t mftbuf[8192];
static uint8_t idxbuf[65536];
static uint8_t clbuf[65536];

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{ return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24); }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p+4)<<32); }
static void wr16(uint8_t *p, uint16_t v) { p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); }
static void wr32(uint8_t *p, uint32_t v)
{ for (int i=0;i<4;++i) p[i]=(uint8_t)(v>>(8*i)); }
static void wr64(uint8_t *p, uint64_t v)
{ wr32(p, (uint32_t)v); wr32(p+4, (uint32_t)(v>>32)); }

/* fixup 应用与还原 */
static int fixup_apply(struct volume *v, uint8_t *rec, uint32_t size)
{
    struct ntfs_priv *n = v->priv;
    uint32_t usa = rd16(rec + 4), cnt = rd16(rec + 6);
    if (!usa || !cnt || usa + 2*cnt > size) return -1;
    uint16_t usn = rd16(rec + usa);
    for (uint32_t i = 1; i < cnt; ++i) {
        uint32_t end = i * n->bps - 2;
        if (end + 2 > size) break;
        if (rd16(rec + end) != usn) return -1;
        wr16(rec + end, rd16(rec + usa + 2*i));
    }
    return 0;
}
static int fixup_restore(struct volume *v, uint8_t *rec, uint32_t size)
{
    struct ntfs_priv *n = v->priv;
    uint32_t usa = rd16(rec + 4), cnt = rd16(rec + 6);
    if (!usa || !cnt || usa + 2*cnt > size) return -1;
    uint16_t usn = rd16(rec + usa);
    for (uint32_t i = 1; i < cnt; ++i) {
        uint32_t end = i * n->bps - 2;
        if (end + 2 > size) break;
        wr16(rec + usa + 2*i, rd16(rec + end));
        wr16(rec + end, usn);
    }
    return 0;
}

static int64_t varint(const uint8_t *p, uint32_t n)
{
    if (!n) return 0;
    int64_t v = (int8_t)p[n-1];         /* 符号扩展最高字节 */
    for (uint32_t i = 0; i + 1 < n; ++i) {
        v = (v << 8) | p[n-2-i];
    }
    return v;
}

static uint32_t parse_runs(const uint8_t *attr, struct ntfs_run *runs, uint32_t max)
{
    uint32_t off = rd16(attr + 32);
    const uint8_t *p = attr + off;
    uint64_t vcn = 0, lcn = 0;
    uint32_t nr = 0;
    for (int guard = 0; *p && guard < 256 && nr < max; ++guard) {
        uint8_t h = *p++;
        uint32_t lo = h & 0xf, hi = h >> 4;
        uint64_t len = (uint64_t)(uint32_t)(p[0] | (lo > 1 ? (uint32_t)p[1]<<8 : 0));
        if (lo > 1) len |= (uint64_t)p[1] << 8;
        if (lo > 2) len |= (uint64_t)p[2] << 16;
        if (lo > 3) len |= (uint64_t)p[3] << 24;
        p += lo;
        int64_t delta = varint(p, hi);
        p += hi;
        lcn = hi ? (uint64_t)((int64_t)lcn + delta) : 0;   /* 0 = 稀疏 */
        if (!len) break;
        runs[nr].vcn = vcn; runs[nr].lcn = lcn; runs[nr].len = len;
        vcn += len; ++nr;
    }
    return nr;
}

/* MFT 记录读写（按 $MFT runlist 映射 VCN -> LCN） */
static uint64_t mft_lcn_for(struct volume *v, uint64_t vcn)
{
    struct ntfs_priv *n = v->priv;
    for (int i = 0; i < n->nruns; ++i)
        if (vcn >= n->runs[i].vcn && vcn < n->runs[i].vcn + n->runs[i].len &&
            n->runs[i].lcn)
            return n->runs[i].lcn + (vcn - n->runs[i].vcn);
    return 0;
}
static int mft_record(struct volume *v, uint64_t num, uint8_t *buf)
{
    struct ntfs_priv *n = v->priv;
    uint64_t off = num * n->rec_size, done = 0;
    while (done < n->rec_size) {
        uint64_t vo = (off + done) / n->cluster;
        uint32_t skip = (uint32_t)((off + done) % n->cluster);
        uint64_t lc = mft_lcn_for(v, vo);
        if (!lc) return -1;
        uint32_t chunk = n->cluster - skip < n->rec_size - done
                            ? n->cluster - skip : n->rec_size - done;
        if (chunk > 8192) return -1;
        if (vol_read_bytes(v, lc * n->cluster + skip, buf + done, chunk)) return -1;
        done += chunk;
    }
    return fixup_apply(v, buf, n->rec_size);
}
static int mft_write(struct volume *v, uint64_t num, uint8_t *buf)
{
    struct ntfs_priv *n = v->priv;
    if (fixup_restore(v, buf, n->rec_size)) return -1;
    uint64_t off = num * n->rec_size, done = 0;
    int r = 0;
    while (done < n->rec_size) {
        uint64_t vo = (off + done) / n->cluster;
        uint32_t skip = (uint32_t)((off + done) % n->cluster);
        uint64_t lc = mft_lcn_for(v, vo);
        if (!lc) { r = -1; break; }
        uint32_t chunk = n->cluster - skip < n->rec_size - done
                            ? n->cluster - skip : n->rec_size - done;
        if (vol_write_bytes(v, lc * n->cluster + skip, buf + done, chunk)) { r = -1; break; }
        done += chunk;
    }
    fixup_apply(v, buf, n->rec_size);
    return r;
}

static const uint8_t *find_attr(const uint8_t *rec, uint32_t size, uint32_t type)
{
    uint32_t off = rd16(rec + 20);
    for (int guard = 0; off + 16 <= size && guard < 256; ++guard) {
        const uint8_t *a = rec + off;
        uint32_t t = rd32(a), len = rd32(a + 4);
        if (t == ATTR_END || !len || off + len > size) break;
        if (t == type) return a;
        off += len;
    }
    return (const uint8_t *)0;
}

static const struct fs_ops ntfs_ops;

int ntfs_mount(struct volume *v)
{
    if (g_vol_count >= AI_VOL_MAX) return -1;
    struct ntfs_priv *n = &slots[g_vol_count];
    fs_memset(n, 0, sizeof(*n));
    static uint8_t boot[512];
    if (vol_read_bytes(v, 0, boot, 512)) return -1;
    if (fs_memcmp(boot + 3, "NTFS    ", 8)) return -1;
    n->bps = rd16(boot + 11);
    n->spc = boot[13];
    n->total_sec = rd64(boot + 0x28);
    n->mft_lcn = rd64(boot + 0x30);
    int8_t cpm = (int8_t)boot[0x40];
    int8_t cpi = (int8_t)boot[0x44];
    if (!n->bps || n->bps > 4096 || !n->spc) return -1;
    n->cluster = n->bps * n->spc;
    n->rec_size = cpm > 0 ? cpm * n->cluster : (1u << (-(int)cpm));
    n->idx_size = cpi > 0 ? cpi * n->cluster : (1u << (-(int)cpi));
    if (!n->rec_size || n->rec_size > 8192 || !n->idx_size || n->idx_size > 65536)
        return -1;
    v->priv = n;
    /* $MFT 的 $DATA runlist（record 0 位于 mft_lcn） */
    if (vol_read_bytes(v, n->mft_lcn * n->cluster, mftbuf, n->rec_size)) return -1;
    if (fixup_apply(v, mftbuf, n->rec_size)) return -1;
    const uint8_t *data = find_attr(mftbuf, n->rec_size, ATTR_DATA);
    if (!data || data[8]) {         /* 非常驻 */
        n->nruns = (int)parse_runs(data, n->runs, 24);
    } else {
        n->runs[0].vcn = 0; n->runs[0].lcn = n->mft_lcn;
        n->runs[0].len = (n->rec_size + n->cluster - 1) / n->cluster;
        n->nruns = 1;
    }
    if (!n->nruns) return -1;
    for (int i = 0; i < n->nruns; ++i)
        v->block_size = n->cluster;
    v->total_bytes = n->total_sec * n->bps;
    v->free_bytes = 0;             /* $Bitmap 统计见 ntfs_free */
    /* $Bitmap 的常驻/非常驻 $DATA 里统计空闲簇 */
    v->ops = &ntfs_ops;
    if (!mft_record(v, 6, mftbuf)) {
        const uint8_t *bm = find_attr(mftbuf, n->rec_size, ATTR_DATA);
        if (bm && !bm[8]) {
            uint32_t vl = rd32(bm + 16), vo = rd16(bm + 20);
            uint64_t free_c = 0;
            for (uint32_t i = 0; i < vl && vo + i < rd32(bm + 4); ++i)
                for (int b = 0; b < 8; ++b)
                    if (!((bm + vo)[i] & (1u << b))) ++free_c;
            v->free_bytes = free_c * n->cluster;
        }
    }
    return 0;
}

/* 按属性 runlist 读写 VCN 区间 */
static int data_vcn(struct volume *v, const uint8_t *attr, uint64_t vcn,
                    uint32_t count, uint8_t *buf, int writing)
{
    struct ntfs_priv *n = v->priv;
    struct ntfs_run runs[64];
    uint32_t nr = parse_runs(attr, runs, 64);
    uint64_t end = vcn + count, cur = vcn;
    uint8_t *p = buf;
    while (cur < end) {
        uint64_t lc = 0;
        for (uint32_t i = 0; i < nr; ++i)
            if (cur >= runs[i].vcn && cur < runs[i].vcn + runs[i].len && runs[i].lcn) {
                lc = runs[i].lcn + (cur - runs[i].vcn); break;
            }
        if (!lc) return -1;
        uint64_t off = lc * n->cluster;
        uint32_t nclus = (uint32_t)(end - cur);
        for (uint32_t k = 0; k < nclus; ++k) {
            if (writing) {
                if (vol_write_bytes(v, off + (uint64_t)k * n->cluster,
                                    p + k * n->cluster, n->cluster)) return -1;
            } else {
                if (vol_read_bytes(v, off + (uint64_t)k * n->cluster,
                                   p + k * n->cluster, n->cluster)) return -1;
            }
        }
        cur += nclus;
        p += nclus * n->cluster;
    }
    return 0;
}

/* ---------------- 目录索引 ---------------- */
struct dir_item {
    uint64_t ref;
    char     name[AI_FS_PATH];
    uint64_t size;
    uint32_t flags;
};
struct dir_ctx_n {
    struct volume *v;
    int (*cb)(struct dir_item *, void *);
    void *ctx;
    uint32_t count;
};

static int emit_node(struct dir_ctx_n *d, const uint8_t *node, uint32_t avail)
{
    uint32_t first = rd32(node), total = rd32(node + 4);
    uint32_t off = first;
    if (off > avail || total > avail) return 0;
    uint32_t end = total;
    while (off + 16 <= end && off + 16 <= avail) {
        const uint8_t *e = node + off;
        uint32_t len = rd16(e + 8), keylen = rd16(e + 10);
        if (len < 16 || off + len > avail) break;
        uint64_t ref = rd64(e) & 0x0000ffffffffffffULL;
        if (ref && keylen >= 66) {
            const uint8_t *fn = e + 16;
            uint32_t nl = fn[64];
            struct dir_item it;
            it.ref = ref;
            it.flags = rd32(fn + 56);
            it.size = rd64(fn + 48);
            fs_utf16_to_utf8(fn + 66, nl, it.name, sizeof(it.name));
                    if (it.name[0] && d->cb) d->cb(&it, d->ctx);
            ++d->count;
        }
        off += len;
    }
    return 0;
}

static int ntfs_dir_walk(struct volume *v, uint64_t ref, struct dir_ctx_n *d)
{
    struct ntfs_priv *n = v->priv;
    if (mft_record(v, ref, mftbuf)) return -1;
    static uint8_t rec[8192];
    fs_memcpy(rec, mftbuf, n->rec_size);
    const uint8_t *ir = find_attr(rec, n->rec_size, ATTR_IDXROOT);
    if (!ir) return -1;
    uint32_t vl = rd32(ir + 16), vo = rd16(ir + 20);
    if (vo + vl > rd32(ir + 4)) return -1;
    static uint8_t root[4096];
    fs_memcpy(root, ir + vo, vl > sizeof(root) ? sizeof(root) : vl);
    emit_node(d, root + 16, vl > 16 ? vl - 16 : 0);
    const uint8_t *ia = find_attr(rec, n->rec_size, ATTR_IDXALLOC);
    if (!ia || !ia[8]) return 0;
    uint64_t alloc = rd64(ia + 40);
    for (uint64_t vcn = 0; vcn * n->idx_size < alloc && vcn < 4096; ++vcn) {
        uint32_t blocks = (uint32_t)(n->idx_size / n->cluster);
        if (data_vcn(v, ia, vcn * blocks, blocks, idxbuf, 0)) {
                    break;
        }
        if (fs_memcmp(idxbuf, "INDX", 4)) continue;
        if (fixup_apply(v, idxbuf, n->idx_size)) continue;
        emit_node(d, idxbuf + 24, n->idx_size - 24);
    }
    return 0;
}


struct lookup_ctx {
    const char *want;
    int found, is_dir;
    uint64_t ref, size;
};
static int lookup_cb(struct dir_item *it, void *ctx)
{
    struct lookup_ctx *l = ctx;
    if (fs_name_eq(it->name, l->want, 1)) {
        l->found = 1; l->ref = it->ref; l->size = it->size;
        return 1;
    }
    return 0;
}

static int ntfs_lookup(struct volume *v, const char *path, uint64_t *ref,
                       uint8_t *rec, uint64_t *size, int *is_dir)
{
    uint64_t cur = MFT_ROOT;
    const char *p = path;
    char seg[AI_FS_PATH];
    while (*p) {
        const char *next = fs_path_next(p, seg, sizeof(seg));
        struct lookup_ctx l; fs_memset(&l, 0, sizeof(l)); l.want = seg;
        struct dir_ctx_n d; fs_memset(&d, 0, sizeof(d)); d.v = v;
        d.cb = lookup_cb; d.ctx = &l;
        ntfs_dir_walk(v, cur, &d);
        if (!l.found) return -1;
        cur = l.ref;
        if (size) *size = l.size;
        if (!next) break;
        p = next;
    }
    *ref = cur;
    if (mft_record(v, cur, rec)) return -1;
    if (is_dir) *is_dir = (rd16(rec + 22) & 0x0002) ? 1 : 0;
    return 0;
}

struct nlist { fs_list_cb_t cb; void *ctx; };
static int nlist_cb(struct dir_item *it, void *ctx)
{
    struct nlist *l = ctx;
    if (it->flags & 0x10000000u) return l->cb(it->name, (uint32_t)it->size, 1, l->ctx);
    return l->cb(it->name, (uint32_t)it->size, 0, l->ctx);
}
static int ntfs_list(struct volume *v, const char *path, fs_list_cb_t cb, void *ctx)
{
    static uint8_t rec[8192]; uint64_t ref, size; int isdir;
    if (ntfs_lookup(v, path, &ref, rec, &size, &isdir)) return -1;
    if (!isdir) return -1;
    struct nlist l = {cb, ctx};
    struct dir_ctx_n d; fs_memset(&d, 0, sizeof(d)); d.v = v; d.cb = nlist_cb; d.ctx = &l;
    return ntfs_dir_walk(v, ref, &d);
}

static int ntfs_read(struct volume *v, const char *path, void *buf,
                     uint32_t cap, uint32_t *got)
{
    struct ntfs_priv *n = v->priv;
    static uint8_t rec[8192]; uint64_t ref, size; int isdir;
    if (ntfs_lookup(v, path, &ref, rec, &size, &isdir)) return -1;
    if (isdir) return -1;
    const uint8_t *a = find_attr(rec, n->rec_size, ATTR_DATA);
    if (!a) return -1;
    uint32_t want = cap < size ? cap : (uint32_t)size;
    if (!a[8]) {                                  /* 常驻 */
        uint32_t vl = rd32(a + 16), vo = rd16(a + 20);
        uint32_t k = vl < want ? vl : (uint32_t)want;
        if (vo + k > rd32(a + 4)) return -1;
        fs_memcpy(buf, a + vo, k);
        if (got) *got = k;
        return 0;
    }
    uint64_t real = rd64(a + 48);
    uint64_t want64 = want < real ? want : real;
    uint32_t nclus = (uint32_t)((want64 + n->cluster - 1) / n->cluster);
    uint8_t *out = buf;
    uint32_t gotn = 0;
    for (uint32_t c = 0; c < nclus; ++c) {
        if (data_vcn(v, a, c, 1, clbuf, 0)) break;
        uint32_t k = n->cluster < want64 - gotn ? n->cluster : (uint32_t)(want64 - gotn);
        fs_memcpy(out + gotn, clbuf, k);
        gotn += k;
    }
    if (got) *got = gotn;
    return 0;
}

static int ntfs_write(struct volume *v, const char *path, const void *buf,
                      uint32_t len, int create)
{
    struct ntfs_priv *n = v->priv;
    (void)create;                                /* 新建需索引 B+ 树插入，不支持 */
    static uint8_t rec[8192]; uint64_t ref, size; int isdir;
    if (ntfs_lookup(v, path, &ref, rec, &size, &isdir)) return -1;
    if (isdir) return -1;
    uint8_t *a = (uint8_t *)find_attr(rec, n->rec_size, ATTR_DATA);
    if (!a) return -1;
    if (!a[8]) {                                 /* 常驻：直接改 MFT 记录 */
        uint32_t vl = rd32(a + 16), vo = rd16(a + 20);
        if (len > vl || vo + len > rd32(a + 4)) return -1;
        fs_memset(a + vo, 0, vl);
        fs_memcpy(a + vo, buf, len);
        wr32(a + 16, len);
        /* 同步 $FILE_NAME 的 real/alloc size（可选） */
        uint8_t *fn = (uint8_t *)find_attr(rec, n->rec_size, ATTR_FNAME);
        if (fn && rd16(fn + 4) > fn - rec) wr64(fn + 48, len);
        return mft_write(v, ref, rec);
    }
    uint64_t alloc = rd64(a + 40);
    if (len > alloc) return -1;                  /* 不分配新簇 */
    uint32_t nclus = (len + n->cluster - 1) / n->cluster;
    const uint8_t *src = buf;
    fs_memset(clbuf, 0, n->cluster);
    for (uint32_t c = 0; c < nclus; ++c) {
        fs_memset(clbuf, 0, n->cluster);
        uint32_t k = n->cluster < len - c * n->cluster
                        ? n->cluster : len - c * n->cluster;
        fs_memcpy(clbuf, src + c * n->cluster, k);
        if (data_vcn(v, a, c, 1, clbuf, 1)) return -1;
    }
    wr64(a + 48, len);                           /* real_size */
    wr64(a + 56, len);                           /* initialized_size */
    uint8_t *fn = (uint8_t *)find_attr(rec, n->rec_size, ATTR_FNAME);
    if (fn) { wr64(fn + 40, len); wr64(fn + 48, len); }
    return mft_write(v, ref, rec);
}

static int ntfs_del(struct volume *v, const char *path)
{ (void)v; (void)path; return -1; }

static int ntfs_stat(struct volume *v, const char *path, uint32_t *size, int *is_dir)
{
    struct ntfs_priv *n = v->priv;
    static uint8_t rec[8192]; uint64_t ref, sz; int isdir;
    if (ntfs_lookup(v, path, &ref, rec, &sz, &isdir)) return -1;
    const uint8_t *a = find_attr(rec, n->rec_size, ATTR_DATA);
    uint64_t s = a ? (a[8] ? rd64(a + 48) : rd32(a + 16)) : sz;
    if (size) *size = (uint32_t)s;
    if (is_dir) *is_dir = isdir;
    return 0;
}

static const struct fs_ops ntfs_ops = {
    .list = ntfs_list, .read = ntfs_read, .write = ntfs_write,
    .del = ntfs_del, .stat = ntfs_stat,
};
