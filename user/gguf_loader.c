/* ==========================================================================
 * P11：通用 GGUF v2/v3 加载器
 *
 * 元数据驱动：维度、层数、量化类型、对齐值全部从文件里读，代码里没有
 * 任何 ai-tiny 专属常量。整个文件用只读 MAP_PRIVATE mmap（P10 的按需分页），
 * 解析 header 只触碰前几页，权重页直到真正被推理代码读取才补页。
 *
 * 支持全部 13 种 KV value type 与 ARRAY/STRING，张量 info 保留 dims/type/
 * offset，取数据时按类型算字节数并做越界校验。不认识的张量类型如实
 * 返回 0 字节数（不猜测块布局），而不是硬算一个错误长度。
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include "gguf_loader.h"

static uint32_t rd32(const uint8_t *p)
{ return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint64_t rd64(const uint8_t *p)
{ return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }
static float rdf32(const uint8_t *p)
{ uint32_t u = rd32(p); float f; memcpy(&f, &u, 4); return f; }

/* 返回字符串结束后的偏移；失败返回 0（文件偏移 0 不可能是合法字符串起点） */
static uint64_t read_str(const uint8_t *b, uint64_t size, uint64_t pos,
                         char *out, size_t cap)
{
    if (pos + 8 > size) return 0;
    uint64_t n = rd64(b + pos); pos += 8;
    if (pos + n > size) return 0;
    /* out == NULL 时只是「跳过」，不做 cap 检查（skip_value 用 cap=1） */
    if (out) {
        if (n >= cap) return 0;
        memcpy(out, b + pos, (size_t)n); out[n] = 0;
    }
    return pos + n;
}

/* 跳过一个值（含 ARRAY 的所有元素），返回结束偏移或 0 */
static uint64_t skip_value(const uint8_t *b, uint64_t size, uint64_t pos, uint32_t type)
{
    static const uint8_t scalar_sz[13] = {1,1,2,2,4,4,4,1,0,0,8,8,8};
    if (type < 13 && scalar_sz[type]) {
        if (pos + scalar_sz[type] > size) return 0;
        return pos + scalar_sz[type];
    }
    if (type == GGUF_TYPE_STRING) return read_str(b, size, pos, (char *)0, 1);
    if (type == GGUF_TYPE_ARRAY) {
        if (pos + 12 > size) return 0;
        uint32_t et = rd32(b + pos);
        uint64_t cnt = rd64(b + pos + 4);
        pos += 12;
        if (et >= 13 || cnt > (1u << 24)) return 0;
        for (uint64_t i = 0; i < cnt; ++i) {
            pos = skip_value(b, size, pos, et);
            if (!pos) return 0;
        }
        return pos;
    }
    return 0;
}

struct gguf *gguf_open(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return (struct gguf *)0;
    off_t end = lseek(fd, 0, SEEK_END);
    if (end <= 24) { close(fd); return (struct gguf *)0; }
    uint64_t size = (uint64_t)end;
    void *base = mmap(0, (size_t)size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (base == MAP_FAILED || !base) return (struct gguf *)0;
    const uint8_t *b = (const uint8_t *)base;
    if (rd32(b) != 0x46554747u) goto fail;      /* "GGUF" */
    uint32_t ver = rd32(b + 4);
    if (ver < 2 || ver > 3) goto fail;
    uint64_t nt = rd64(b + 8), nkv = rd64(b + 16);
    if (nt > GGUF_MAX_TENSORS || nkv > GGUF_MAX_KV) goto fail;
    struct gguf *g = (struct gguf *)calloc(1, sizeof(*g));
    if (!g) goto fail;
    g->base = b; g->size = size; g->version = ver;
    g->alignment = 32; g->n_tensors = nt; g->n_kv = nkv;

    uint64_t pos = 24;
    for (uint64_t i = 0; i < nkv; ++i) {
        struct gguf_kv *k = &g->kvs[i];
        uint64_t e = read_str(b, size, pos, k->key, sizeof(k->key));
        if (!e || e + 4 > size) goto fail2;
        pos = e;
        k->type = rd32(b + pos); pos += 4;
        k->val_off = pos;
        if (k->type == GGUF_TYPE_ARRAY) {
            if (pos + 12 > size) goto fail2;
            k->elem_type = rd32(b + pos);
            k->count = rd64(b + pos + 4);
            k->elem_off = pos + 12;
            if (k->elem_type >= GGUF_TYPE_COUNT || k->count > (1u << 24)) goto fail2;
        }
        uint64_t next = skip_value(b, size, pos, k->type);
        if (!next) goto fail2;
        if (k->type == GGUF_TYPE_UINT32 && !strcmp(k->key, "general.alignment")) {
            uint32_t a = rd32(b + k->val_off);
            if (a && (a & (a - 1)) == 0) g->alignment = a;
        } else if (k->type == GGUF_TYPE_UINT64 && !strcmp(k->key, "general.alignment")) {
            uint64_t a = rd64(b + k->val_off);
            if (a && a <= 4096 && (a & (a - 1)) == 0) g->alignment = (uint32_t)a;
        }
        pos = next;
    }
    for (uint64_t i = 0; i < nt; ++i) {
        struct gguf_tensor *t = &g->tensors[i];
        uint64_t e = read_str(b, size, pos, t->name, sizeof(t->name));
        if (!e || e + 4 > size) goto fail2;
        pos = e;
        t->ndim = rd32(b + pos); pos += 4;
        if (t->ndim > GGUF_MAX_DIMS) goto fail2;
        t->nelem = 1;
        for (uint32_t d = 0; d < t->ndim; ++d) {
            if (pos + 8 > size) goto fail2;
            t->dims[d] = rd64(b + pos); pos += 8;
            if (t->dims[d] && t->nelem > UINT64_MAX / t->dims[d]) goto fail2;
            t->nelem *= t->dims[d];
        }
        if (pos + 12 > size) goto fail2;
        t->type = rd32(b + pos); pos += 4;
        t->off = rd64(b + pos); pos += 8;
    }
    g->data_off = (pos + g->alignment - 1) & ~(uint64_t)(g->alignment - 1);
    if (g->data_off > size) goto fail2;
    /* 逐项张量越界校验：只校验能算出字节数的类型 */
    for (uint64_t i = 0; i < nt; ++i) {
        uint64_t n = gguf_tensor_nbytes(&g->tensors[i]);
        if (n && (g->data_off + g->tensors[i].off + n > size)) goto fail2;
    }
    return g;
fail2:
    free(g);
fail:
    munmap((void *)base, (size_t)size);
    return (struct gguf *)0;
}

void gguf_close(struct gguf *g)
{
    if (!g) return;
    if (g->base) munmap((void *)g->base, (size_t)g->size);
    free(g);
}

static const struct gguf_kv *kv_find(const struct gguf *g, const char *key)
{
    if (!g || !key) return (const struct gguf_kv *)0;
    for (uint64_t i = 0; i < g->n_kv; ++i)
        if (!strcmp(g->kvs[i].key, key)) return &g->kvs[i];
    return (const struct gguf_kv *)0;
}

int gguf_kv_type(const struct gguf *g, const char *key)
{ const struct gguf_kv *k = kv_find(g, key); return k ? (int)k->type : -1; }

int gguf_kv_u32(const struct gguf *g, const char *key, uint32_t *out)
{
    const struct gguf_kv *k = kv_find(g, key);
    if (!k || !out) return -1;
    if (k->type == GGUF_TYPE_UINT32) { *out = rd32(g->base + k->val_off); return 0; }
    if (k->type == GGUF_TYPE_UINT64) { *out = (uint32_t)rd64(g->base + k->val_off); return 0; }
    return -1;
}
int gguf_kv_f32(const struct gguf *g, const char *key, float *out)
{
    const struct gguf_kv *k = kv_find(g, key);
    if (!k || !out || k->type != GGUF_TYPE_FLOAT32) return -1;
    *out = rdf32(g->base + k->val_off);
    return 0;
}
int gguf_kv_bool(const struct gguf *g, const char *key, int *out)
{
    const struct gguf_kv *k = kv_find(g, key);
    if (!k || !out || k->type != GGUF_TYPE_BOOL) return -1;
    *out = g->base[k->val_off] ? 1 : 0;
    return 0;
}
int gguf_kv_str(const struct gguf *g, const char *key, char *out, size_t cap)
{
    const struct gguf_kv *k = kv_find(g, key);
    if (!k || !out || !cap || k->type != GGUF_TYPE_STRING) return -1;
    if (!read_str(g->base, g->size, k->val_off, out, cap)) return -1;
    return 0;
}
int gguf_array_info(const struct gguf *g, const char *key,
                    uint32_t *elem_type, uint64_t *count)
{
    const struct gguf_kv *k = kv_find(g, key);
    if (!k || k->type != GGUF_TYPE_ARRAY) return -1;
    if (elem_type) *elem_type = k->elem_type;
    if (count) *count = k->count;
    return 0;
}
int gguf_array_str(const struct gguf *g, const char *key, uint64_t idx,
                   char *out, size_t cap)
{
    const struct gguf_kv *k = kv_find(g, key);
    if (!k || k->type != GGUF_TYPE_ARRAY || k->elem_type != GGUF_TYPE_STRING ||
        idx >= k->count) return -1;
    uint64_t pos = k->elem_off;
    for (uint64_t i = 0; i < idx; ++i) {
        pos = read_str(g->base, g->size, pos, (char *)0, 1);
        if (!pos) return -1;
    }
    if (!read_str(g->base, g->size, pos, out, cap)) return -1;
    return 0;
}

/* ARRAY 定长标量元素偏移：只支持 elem_bytes 能确定的类型 */
static uint64_t array_elem_size(uint32_t type)
{
    switch (type) {
    case GGUF_TYPE_UINT8: case GGUF_TYPE_INT8: case GGUF_TYPE_BOOL: return 1;
    case GGUF_TYPE_UINT16: case GGUF_TYPE_INT16: return 2;
    case GGUF_TYPE_UINT32: case GGUF_TYPE_INT32: case GGUF_TYPE_FLOAT32: return 4;
    case GGUF_TYPE_UINT64: case GGUF_TYPE_INT64: case GGUF_TYPE_FLOAT64: return 8;
    default: return 0;
    }
}
uint64_t gguf_array_elem_off(const struct gguf *g, const char *key, uint64_t idx)
{
    const struct gguf_kv *k = kv_find(g, key);
    if (!k || k->type != GGUF_TYPE_ARRAY || idx >= k->count) return 0;
    uint64_t sz = array_elem_size(k->elem_type);
    if (!sz) return 0;
    uint64_t off = k->elem_off + idx * sz;
    if (off + sz > g->size) return 0;
    return off;   /* 0 不可能合法：文件头 magic 占 0..3 */
}
int gguf_array_f32(const struct gguf *g, const char *key, uint64_t idx, float *out)
{
    const struct gguf_kv *k = kv_find(g, key);
    if (!k || !out || k->elem_type != GGUF_TYPE_FLOAT32) return -1;
    uint64_t o = gguf_array_elem_off(g, key, idx);
    if (!o) return -1;
    *out = rdf32(g->base + o);
    return 0;
}
int gguf_array_i32(const struct gguf *g, const char *key, uint64_t idx, int32_t *out)
{
    const struct gguf_kv *k = kv_find(g, key);
    if (!k || !out || k->elem_type != GGUF_TYPE_INT32) return -1;
    uint64_t o = gguf_array_elem_off(g, key, idx);
    if (!o) return -1;
    *out = (int32_t)rd32(g->base + o);
    return 0;
}

const struct gguf_tensor *gguf_tensor(const struct gguf *g, const char *name)
{
    if (!g || !name) return (const struct gguf_tensor *)0;
    for (uint64_t i = 0; i < g->n_tensors; ++i)
        if (!strcmp(g->tensors[i].name, name)) return &g->tensors[i];
    return (const struct gguf_tensor *)0;
}

/* 张量字节数：只列出能精确算出的类型（F32/F16/BF16 与常见量化块）。
   其余一律返回 0 表示"不猜测块布局"—— 错误的字节数会让越界校验
   变成误判，比不校验更糟。调用方遇到 0 应如实拒绝。 */
uint64_t gguf_tensor_nbytes(const struct gguf_tensor *t)
{
    if (!t || !t->nelem) return 0;
    switch (t->type) {
    case 0:  return t->nelem * 4;                   /* F32  */
    case 1:  return t->nelem * 2;                   /* F16  */
    case 30: return t->nelem * 2;                   /* BF16 */
    case 2:  return t->nelem / 32 * 18;             /* Q4_0 */
    case 3:  return t->nelem / 32 * 20;             /* Q4_1 */
    case 6:  return t->nelem / 32 * 34;             /* Q8_0 */
    case 11: return t->nelem / 256 * 210;           /* Q6_K */
    default: return 0;
    }
}

const void *gguf_tensor_data(const struct gguf *g, const char *name,
                             uint64_t *nbytes)
{
    const struct gguf_tensor *t = gguf_tensor(g, name);
    if (!t) return (const void *)0;
    uint64_t n = gguf_tensor_nbytes(t);
    if (!n) return (const void *)0;   /* 类型未知：如实拒绝，不猜布局 */
    if (g->data_off + t->off + n > g->size) return (const void *)0;
    if (nbytes) *nbytes = n;
    return g->base + g->data_off + t->off;
}

uint32_t gguf_type_count(void) { return GGUF_TYPE_COUNT; }
