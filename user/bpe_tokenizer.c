/* ==========================================================================
 * P12：通用 GGUF BPE tokenizer（byte-level BPE，GPT-2 / Llama BPE 族）
 *
 * 全部词表与合并规则来自 GGUF 元数据：
 *   tokenizer.ggml.model / tokens(ARRAY<STR>) / scores(ARRAY<F32>)
 *   tokenizer.ggml.merges(ARRAY<STR>, "A B") / token_type(ARRAY<I32>)
 *   tokenizer.ggml.{bos,eos,unk}_token_id / add_bos_token
 *
 * 流程：UTF-8 字节 -> GPT-2 byte-to-unicode 码点 -> 预分词（L+/N+/
 * [^LNW]+/W+ 类别段）-> 按 merge rank 反复合并相邻 pair -> 词表查 id；
 * decode 逆映射回原始 UTF-8 字节流。
 *
 * 与 tools/make_bpe_gguf.py 的独立 Python BPE 训练/编码实现同规则、不复用
 * 代码，参考值写入 bpe_ref.h。同一份源码宿主回归 + 交叉进 ring3 实跑。
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "gguf_loader.h"
#include "bpe_ref.h"

#define MAXV     512
#define MAXM     512
#define MAXSYM   96          /* 单个合并符号的 UTF-8 字节数 */
#define MAXWORD  256         /* 一个预分词块内的符号数上限 */
#define MAXIDS   512

static int  b2u[256], u2b[512], u2b_valid[512];
static char toks[MAXV][MAXSYM];
static char ma[MAXM][MAXSYM], mb[MAXM][MAXSYM];
static int  nv, nm, bos, eos, unk, add_bos;
static int  ttype[MAXV];        /* GGUF token_type：3 = CONTROL */
static char model[64];
static char work[MAXWORD][MAXSYM];
static int  wn;

static void init_tables(void)
{
    int bs[512], cs[512], k = 0, n = 0;
    for (int c = '!'; c <= '~'; ++c) { bs[k] = cs[k] = c; ++k; }
    for (int c = 0xa1; c <= 0xac; ++c) { bs[k] = cs[k] = c; ++k; }
    for (int c = 0xae; c <= 0xff; ++c) { bs[k] = cs[k] = c; ++k; }
    int base = k;
    for (int b = 0; b < 256; ++b) {
        int in = 0;
        for (int i = 0; i < base; ++i) if (bs[i] == b) { in = 1; break; }
        if (!in) { bs[k] = b; cs[k] = 256 + n; ++n; ++k; }
    }
    for (int i = 0; i < k; ++i) {
        b2u[bs[i]] = cs[i]; u2b[cs[i]] = bs[i]; u2b_valid[cs[i]] = 1;
    }
}

/* 码点 -> UTF-8 字节串（byte-level 码点 < 0x800，1 或 2 字节） */
static int cp_utf8(int cp, char *out)
{
    if (cp < 0x80) { out[0] = (char)cp; out[1] = 0; return 1; }
    out[0] = (char)(0xc0 | (cp >> 6));
    out[1] = (char)(0x80 | (cp & 0x3f));
    out[2] = 0;
    return 2;
}
/* UTF-8 字节串首序列 -> 码点、消耗字节数 */
static int utf8_cp(const char *p, int *used)
{
    unsigned char c = (unsigned char)p[0];
    if (c < 0x80) { *used = 1; return c; }
    if ((c & 0xe0) == 0xc0) {
        *used = 2;
        return ((c & 0x1f) << 6) | ((unsigned char)p[1] & 0x3f);
    }
    *used = 1;
    return c;
}
static int sym_class(const char *s)
{
    int u; int cp = utf8_cp(s, &u);
    if ((cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z')) return 'L';
    if (cp >= '0' && cp <= '9') return 'N';
    if (cp == ' ' || cp == '\n' || cp == '\t' || cp == '\r') return 'W';
    return 'O';
}

/* 一个 byte-level UTF-8 串的符号切分（每个码点序列 = 一个符号） */
static int split_syms(const char *bl, char dest[][MAXSYM], int cap)
{
    int n = 0, i = 0, len = (int)strlen(bl);
    while (i < len) {
        int u = 1;
        (void)utf8_cp(bl + i, &u);
        if (n >= cap || u > MAXSYM - 1) return -1;
        memcpy(dest[n], bl + i, (size_t)u);
        dest[n][u] = 0;
        ++n; i += u;
    }
    return n;
}

static int token_id(const char *sym)
{
    for (int i = 0; i < nv; ++i) if (!strcmp(toks[i], sym)) return i;
    return unk;
}
static int merge_rank(const char *a, const char *b)
{
    for (int k = 0; k < nm; ++k)
        if (!strcmp(ma[k], a) && !strcmp(mb[k], b)) return k;
    return 0x7fffffff;
}

/* 对 work[0..wn) 反复按最小 rank 合并相邻 pair */
static void bpe_merge(void)
{
    while (wn >= 2) {
        int best = -1, br = 0x7fffffff;
        for (int i = 0; i + 1 < wn; ++i) {
            int r = merge_rank(work[i], work[i + 1]);
            if (r < br) { br = r; best = i; }
        }
        if (best < 0 || br == 0x7fffffff) break;
        int l = (int)strlen(work[best]) + (int)strlen(work[best + 1]);
        if (l >= MAXSYM) break;
        strcat(work[best], work[best + 1]);
        for (int i = best + 1; i + 1 < wn; ++i)
            memcpy(work[i], work[i + 1], MAXSYM);
        --wn;
    }
}

int ai_bpe_encode(const char *text, int *out, int cap)
{
    /* text(UTF-8) -> byte-level UTF-8 串 */
    char bl[4096];
    size_t blen = 0;
    for (size_t i = 0; text[i]; ++i) {
        int cp = b2u[(unsigned char)text[i]];
        char tmp[4];
        int n = cp_utf8(cp, tmp);
        if (blen + (size_t)n + 1 > sizeof(bl)) return -1;
        memcpy(bl + blen, tmp, (size_t)n);
        blen += (size_t)n;
    }
    bl[blen] = 0;
    static char syms[2048][MAXSYM];
    int n = split_syms(bl, syms, 2048);
    if (n < 0) return -1;

    int nout = 0;
    if (add_bos && nout < cap) out[nout++] = bos;
    int i = 0;
    while (i < n) {
        int c = sym_class(syms[i]);
        int j = i + 1;
        if (c == 'L' || c == 'N' || c == 'W') {
            while (j < n && sym_class(syms[j]) == c) ++j;
        } else {
            while (j < n && sym_class(syms[j]) == 'O') ++j;
        }
        wn = j - i;
        if (wn > MAXWORD) return -1;
        for (int k = 0; k < wn; ++k) memcpy(work[k], syms[i + k], MAXSYM);
        bpe_merge();
        for (int k = 0; k < wn; ++k) {
            if (nout >= cap) return -1;
            out[nout++] = token_id(work[k]);
        }
        i = j;
    }
    return nout;
}

int ai_bpe_decode(const int *ids, int n, char *out, size_t cap)
{
    size_t used = 0;
    if (cap) out[0] = 0;
    for (int k = 0; k < n; ++k) {
        if (ids[k] < 0 || ids[k] >= nv) return -1;
        if (ttype[ids[k]] == 3) continue;   /* CONTROL，不参与文本还原 */
        const char *s = toks[ids[k]];
        int i = 0;
        while (s[i]) {
            int u, cp = utf8_cp(s + i, &u);
            if (cp >= 512 || !u2b_valid[cp]) return -1;
            if (used + 1 >= cap) return -1;
            out[used++] = (char)u2b[cp];
            i += u;
        }
    }
    out[used] = 0;
    return (int)used;
}

/* 返回 0 = 全部通过；负数 = 失败码。report 收集诊断文本 */
int ai_bpe_run(const char *path, char *report, size_t cap)
{
    char line[256];
#define REPORT(...) do { int k = snprintf(line, sizeof(line), __VA_ARGS__); \
        if (report && cap > 1) { size_t used = strlen(report); \
            if (used + (size_t)k + 1 < cap) strcat(report, line); } } while (0)
    if (report && cap) report[0] = 0;
    init_tables();

    struct gguf *g = gguf_open(path);
    if (!g) { REPORT("bpe: gguf_open failed: %s\n", path); return -1; }
    if (gguf_kv_str(g, "tokenizer.ggml.model", model, sizeof(model)) ||
        strcmp(model, "gpt2")) {
        REPORT("bpe: tokenizer model is not gpt2\n"); gguf_close(g); return -2;
    }
    uint32_t et = 0; uint64_t cnt = 0;
    if (gguf_array_info(g, "tokenizer.ggml.tokens", &et, &cnt) ||
        et != GGUF_TYPE_STRING || cnt > MAXV) {
        REPORT("bpe: tokens ARRAY<STR> missing\n"); gguf_close(g); return -3;
    }
    nv = (int)cnt;
    for (int i = 0; i < nv; ++i)
        if (gguf_array_str(g, "tokenizer.ggml.tokens", (uint64_t)i,
                           toks[i], MAXSYM)) {
            REPORT("bpe: token read failed\n"); gguf_close(g); return -4;
        }
    uint32_t et2 = 0; uint64_t cm = 0;
    if (gguf_array_info(g, "tokenizer.ggml.merges", &et2, &cm) ||
        et2 != GGUF_TYPE_STRING || cm > MAXM) {
        REPORT("bpe: merges ARRAY<STR> missing\n"); gguf_close(g); return -5;
    }
    nm = (int)cm;
    for (int i = 0; i < nm; ++i) {
        char buf[MAXSYM * 2];
        if (gguf_array_str(g, "tokenizer.ggml.merges", (uint64_t)i,
                           buf, sizeof(buf))) {
            REPORT("bpe: merge read failed\n"); gguf_close(g); return -6;
        }
        char *sp = strchr(buf, ' ');
        if (!sp) { REPORT("bpe: bad merge format\n"); gguf_close(g); return -7; }
        *sp = 0;
        if (strlen(buf) >= MAXSYM || strlen(sp + 1) >= MAXSYM) {
            REPORT("bpe: merge symbol too long\n"); gguf_close(g); return -7;
        }
        memcpy(ma[i], buf, strlen(buf) + 1);
        memcpy(mb[i], sp + 1, strlen(sp + 1) + 1);
    }
    uint32_t u;
    if (gguf_kv_u32(g, "tokenizer.ggml.bos_token_id", (uint32_t *)&u)) {
        REPORT("bpe: bos id missing\n"); gguf_close(g); return -8;
    }
    bos = (int)u;
    gguf_kv_u32(g, "tokenizer.ggml.eos_token_id", &u); eos = (int)u;
    gguf_kv_u32(g, "tokenizer.ggml.unk_token_id", &u); unk = (int)u;
    int ab = 0;
    gguf_kv_bool(g, "tokenizer.ggml.add_bos_token", &ab);
    add_bos = ab;

    /* 抽查扩展 ARRAY 标量 API：scores(F32) 与 token_type(I32) */
    float sc = 0.0f; int32_t tt = 0;
    uint32_t et3 = 0, et4 = 0; uint64_t c3 = 0, c4 = 0;
    if (gguf_array_info(g, "tokenizer.ggml.scores", &et3, &c3) ||
        et3 != GGUF_TYPE_FLOAT32 || c3 != (uint64_t)nv ||
        gguf_array_f32(g, "tokenizer.ggml.scores", 0, &sc) ||
        gguf_array_info(g, "tokenizer.ggml.token_type", &et4, &c4) ||
        et4 != GGUF_TYPE_INT32 || c4 != (uint64_t)nv ||
        gguf_array_i32(g, "tokenizer.ggml.token_type", 0, &tt) || tt != 1) {
        REPORT("bpe: scores/token_type ARRAY scalar mismatch\n");
        gguf_close(g); return -9;
    }
    for (int i = 0; i < nv; ++i)
        if (gguf_array_i32(g, "tokenizer.ggml.token_type", (uint64_t)i,
                           (int32_t *)&ttype[i])) {
            REPORT("bpe: token_type read failed\n"); gguf_close(g); return -9;
        }
    REPORT("bpe GGUF: ver=%u vocab=%d merges=%d model=%s bos=%d eos=%d unk=%d\n",
           g->version, nv, nm, model, bos, eos, unk);
    if (nv != AI_BPE_NVOCAB || nm != AI_BPE_NMERGES ||
        bos != AI_BPE_BOS || eos != AI_BPE_EOS || unk != AI_BPE_UNK) {
        REPORT("bpe: metadata mismatch with reference\n");
        gguf_close(g); return -10;
    }

    int total_ids = 0, checked = 0;
    for (int t = 0; t < AI_BPE_NTESTS; ++t) {
        int ids[MAXIDS];
        int n = ai_bpe_encode(ai_bpe_tests[t], ids, MAXIDS);
        const int want = ai_bpe_expected[t].n;
        if (n != want) {
            REPORT("bpe: encode[%d] got %d ids want %d\n", t, n, want);
            printf("AI OS BPE tokenizer: FAIL at test %d\n", t);
            gguf_close(g); return -11;
        }
        for (int k = 0; k < n; ++k)
            if (ids[k] != ai_bpe_expected[t].ids[k]) {
                REPORT("bpe: id[%d][%d] got %d want %d\n", t, k, ids[k],
                       ai_bpe_expected[t].ids[k]);
                printf("AI OS BPE tokenizer: FAIL at test %d id %d\n", t, k);
                gguf_close(g); return -12;
            }
        char back[1024];
        int dn = ai_bpe_decode(ids, n, back, sizeof(back));
        if (dn < 0 || strcmp(back, ai_bpe_tests[t])) {
            REPORT("bpe: decode[%d] roundtrip mismatch\n", t);
            printf("AI OS BPE tokenizer: FAIL decode %d\n", t);
            gguf_close(g); return -13;
        }
        ++checked; total_ids += n;
        printf("bpe test %d: %d tokens, roundtrip OK\n", t, n);
    }
    printf("AI OS BPE tokenizer: PASS (%d/%d tests, %d ids, vocab %d, merges %d)\n",
           checked, AI_BPE_NTESTS, total_ids, nv, nm);
    gguf_close(g);
    return 0;
#undef REPORT
}
