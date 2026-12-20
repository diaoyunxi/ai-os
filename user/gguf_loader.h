#ifndef AI_GGUF_LOADER_H
#define AI_GGUF_LOADER_H
/* 通用 GGUF 加载器：元数据驱动，不含任何特定模型架构的硬编码常量。
   支持 v2/v3、全部 13 种 KV 类型、任意张量维度与类型记录、ARRAY/STRING。
   整个文件用只读 MAP_PRIVATE mmap，配合内核按需分页：解析 header 只碰前几页，
   权重页在真正被读取时才补页。 */
#include <stdint.h>
#include <stddef.h>

#define GGUF_MAX_TENSORS 128
#define GGUF_MAX_KV      256
#define GGUF_NAME_CAP    128
#define GGUF_STR_CAP     256
#define GGUF_MAX_DIMS    4

/* GGUF value types */
enum {
    GGUF_TYPE_UINT8 = 0, GGUF_TYPE_INT8 = 1, GGUF_TYPE_UINT16 = 2,
    GGUF_TYPE_INT16 = 3, GGUF_TYPE_UINT32 = 4, GGUF_TYPE_INT32 = 5,
    GGUF_TYPE_FLOAT32 = 6, GGUF_TYPE_BOOL = 7, GGUF_TYPE_STRING = 8,
    GGUF_TYPE_ARRAY = 9, GGUF_TYPE_UINT64 = 10, GGUF_TYPE_INT64 = 11,
    GGUF_TYPE_FLOAT64 = 12, GGUF_TYPE_COUNT = 13
};

struct gguf_tensor {
    char     name[GGUF_NAME_CAP];
    uint32_t ndim, type;
    uint64_t dims[GGUF_MAX_DIMS];
    uint64_t off;                 /* 相对 data 段起点 */
    uint64_t nelem;              /* dims 乘积 */
};

struct gguf_kv {
    char     key[GGUF_NAME_CAP];
    uint32_t type;
    uint64_t val_off;             /* 标量/字符串值在文件内的偏移 */
    uint32_t elem_type;           /* ARRAY: 元素类型 */
    uint64_t count;               /* ARRAY: 元素个数 */
    uint64_t elem_off;            /* ARRAY: 元素区起点 */
};

struct gguf {
    const uint8_t *base;
    uint64_t size, data_off;
    uint32_t version, alignment;
    uint64_t n_tensors, n_kv;
    struct gguf_tensor tensors[GGUF_MAX_TENSORS];
    struct gguf_kv     kvs[GGUF_MAX_KV];
};

/* 返回 NULL 表示打开/解析失败；失败不泄漏映射 */
struct gguf *gguf_open(const char *path);
void         gguf_close(struct gguf *g);

/* KV 查询：类型严格匹配，返回 0 成功 */
int gguf_kv_type(const struct gguf *g, const char *key);
int gguf_kv_u32(const struct gguf *g, const char *key, uint32_t *out);
int gguf_kv_f32(const struct gguf *g, const char *key, float *out);
int gguf_kv_str(const struct gguf *g, const char *key, char *out, size_t cap);
int gguf_kv_bool(const struct gguf *g, const char *key, int *out);
/* ARRAY 元信息与字符串元素（tokenizer.ggml.tokens 等） */
int gguf_array_info(const struct gguf *g, const char *key,
                    uint32_t *elem_type, uint64_t *count);
int gguf_array_str(const struct gguf *g, const char *key, uint64_t idx,
                   char *out, size_t cap);
/* ARRAY 的第 idx 个元素在文件内的偏移（定长标量用），长度由 elem_bytes 决定 */
uint64_t gguf_array_elem_off(const struct gguf *g, const char *key, uint64_t idx);
int gguf_array_f32(const struct gguf *g, const char *key, uint64_t idx, float *out);
int gguf_array_i32(const struct gguf *g, const char *key, uint64_t idx, int32_t *out);

const struct gguf_tensor *gguf_tensor(const struct gguf *g, const char *name);
/* 返回张量数据指针；只接受能算出字节数的类型，且做逐项越界校验 */
const void *gguf_tensor_data(const struct gguf *g, const char *name,
                             uint64_t *nbytes);
uint64_t gguf_tensor_nbytes(const struct gguf_tensor *t);
uint32_t gguf_type_count(void);

#endif
