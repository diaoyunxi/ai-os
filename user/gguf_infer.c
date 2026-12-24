/* AI OS 用户态推理探针：从第二块盘的模型卷读 tiny.gguf 并出第一个 token */
#include <stdio.h>
#include <string.h>
#include "infer_core.h"
int ai_ggml_scalar_selftest(char *report, size_t cap);
int ai_ggml_upstream_selftest(char *report, size_t cap);
int ggml_vecdot_selftest(int verbose);
int ai_quant_infer_run(const char *path, char *report, size_t cap);
int ai_step_infer_run(const char *path, char *report, size_t cap);
int ai_transformer_run(const char *path, char *report, size_t cap);
int ai_llama_run(const char *path, char *report, size_t cap);
int ai_demand_probe(const char *path);
int ai_llama_generic_run(const char *path, int spec, char *report, size_t cap);
int ai_bpe_run(const char *path, char *report, size_t cap);
int ai_quant_llama_run(const char *path, char *report, size_t cap);
int ai_ggml_base_run(char *report, size_t cap);
int ai_ggml_cpu_graph_run(char *report, size_t cap);
int ai_ggml_cpu_threadpool_run(char *report, size_t cap);
int ai_gguf_upstream_run(const char *path, char *report, size_t cap);
int ai_upstream_graph_run(const char *path, char *report, size_t cap);
int ai_llama_hparams_run(char *report, size_t cap);
int ai_llama_arch_run(char *report, size_t cap);
int ai_llama_chat_run(char *report, size_t cap);
int ai_chat_bpe_e2e_run(char *report, size_t cap);
int ai_thread_run(void);
int ai_pagecache_run(const char *path);
int ai_simd_probe_run(char *report, size_t cap, int force_avx2);
int ai_cpu_repack_probe_run(void);
int ai_llama_cli_run(const char *path);
int mini_std_p27_selftest(void);
int mini_std_p28_selftest(void);
int ai_upstream_sampler_probe(void);
int main(void)
{
    static char report[8192];
    printf("AI OS P25 boot: main entered\n");
    /* P27：mini-std string_view / <random> 在目标 ABI 的实机自检 */
    { int p27 = mini_std_p27_selftest(); if (p27) printf("mini std P27: FAIL (%d)\n", p27); }
    /* P28：mini-std <regex> 子集在目标 ABI 的实机自检 */
    { int p28 = mini_std_p28_selftest(); if (p28) printf("mini std P28: FAIL (%d)\n", p28); }
    /* P29：未修改上游 llama-sampler.cpp 的真实 API 采样链 */
    { int p29 = ai_upstream_sampler_probe(); if (p29) printf("upstream sampler: FAIL (%d)\n", p29); }
    /* P22：真线程 + futex 实机探针（独立，失败不影响后续推理链路） */
    { int tr = ai_thread_run(); (void)tr; }
    /* P23：共享页缓存 + 写回实机探针 */
    {
        static const char *p23[] = { "1:/P23.BIN", "0:/P23.BIN", "2:/P23.BIN", 0 };
        for (int i = 0; p23[i]; ++i)
            if (ai_pagecache_run(p23[i]) == 0) break;
    }
    /* P14：未修改的上游 ggml-base 本体（ggml.c/alloc/backend）真实 cgraph 测试 */
    static char baserep[2048];
    int bt0 = ai_ggml_base_run(baserep, sizeof(baserep));
    printf("%s", baserep);
    if (bt0) printf("AI OS ggml-base: FAIL (%d)\n", bt0);
    /* P20：上游 llama.cpp llama-chat.cpp 的 chat template 渲染 */
    {
        static char crep[8192];
        int cp20 = ai_llama_chat_run(crep, sizeof(crep));
        printf("%s", crep);
        (void)cp20;
    }
    /* P19：上游 llama.cpp llama-arch.cpp 的 4 张表 + 8 个分类器 */
    {
        static char arep[8192];
        int ap = ai_llama_arch_run(arep, sizeof(arep));
        printf("%s", arep);
        (void)ap;
    }
    /* P18：上游 llama.cpp llama-hparams.cpp 的 30+ 个方法逐项回归 */
    {
        static char hprep[8192];
        int hp = ai_llama_hparams_run(hprep, sizeof(hprep));
        printf("%s", hprep);
        (void)hp;
    }
    /* P17：上游 gguf.cpp 加载器 -> 上游 ggml-cpu 计算图 端到端 */
    static char ugrep[8192];
    static const char *ugpaths[] = { "1:/UP_GRAPH.GGUF", "0:/UP_GRAPH.GGUF",
                                    "2:/UP_GRAPH.GGUF", 0 };
    for (int i = 0; ugpaths[i]; ++i) {
        int gp = ai_upstream_graph_run(ugpaths[i], ugrep, sizeof(ugrep));
        printf("%s", ugrep);
        if (gp == 0) break;
    }
    /* P16：未修改的上游 gguf.cpp 加载器解析真实 GGUF（buffer + file 双路径） */
    static char gurep[8192];
    static const char *gupaths[] = { "1:/TINY_LLA.GGUF", "0:/TINY_LLA.GGUF",
                                    "2:/TINY_LLA.GGUF", 0 };
    for (int i = 0; gupaths[i]; ++i) {
        int gp = ai_gguf_upstream_run(gupaths[i], gurep, sizeof(gurep));
        printf("%s", gurep);
        if (gp == 0) break;
    }
    /* P15：未修改的上游 ggml-cpu 后端真正执行 7 节点计算图 */
    static char cpurep[4096];
    int cprc = ai_ggml_cpu_graph_run(cpurep, sizeof(cpurep));
    printf("%s", cpurep);
    if (cprc) printf("AI OS ggml-cpu graph: FAIL (%d)\n", cprc);
    /* P24：上游 ggml-cpu 的真 threadpool（3 线程）执行同一张计算图 */
    static char mtrep[4096];
    int mtrc = ai_ggml_cpu_threadpool_run(mtrep, sizeof(mtrep));
    printf("%s", mtrep);
    if (mtrc) printf("AI OS ggml-cpu threadpool: FAIL (%d)\n", mtrc);
    /* P25：SIMD 变体 + 运行期分发；可选 CPU_REPACK 后端 */
    static char simdrep[4096];
    int simdrc = ai_simd_probe_run(simdrep, sizeof(simdrep), 0);
    printf("%s", simdrep);
    if (simdrc) printf("AI OS SIMD variants: FAIL (%d)\n", simdrc);
#ifdef AI_P25_REPACK
    /* P25 实机诊断：上游 repack 后端探针暂由宏控制，定位开机 #PF 后再放开 */
    { int rprc = ai_cpu_repack_probe_run(); (void)rprc; }
#endif
    /* P3：ggml 风格标量算子自测（同一份源码在宿主与 ring3 都跑） */
    static char oprep[2048];
    int nops = ai_ggml_scalar_selftest(oprep, sizeof(oprep));
    printf("%s", oprep);
    printf("GGML scalar ops: %s (%d/9)\n", nops == 9 ? "PASS" : "FAIL", nops);
    /* P4：未修改的 ggml 上游量化层在 ring3 实跑，与宿主逐项比对 */
    static char uprep[2048];
    int up = ai_ggml_upstream_selftest(uprep, sizeof(uprep));
    int upok = up / 1000, uptot = up % 1000;
    printf("%s", uprep);
    printf("ggml upstream quants: %s (%d/%d)\n",
           upok == uptot && uptot == 10 ? "PASS" : "FAIL", upok, uptot);
    /* P5：上游 ggml-cpu 的 27 个量化点积算子在 ring3 实跑 */
    ggml_vecdot_selftest(0);
    /* P6：上游 Q6_K x Q8_K 点积驱动完整 GGUF 推理，与独立 Python 参考比对 */
    static const char *qpaths[] = { "1:/TINY_Q6.GGUF", "0:/TINY_Q6.GGUF",
                                   "2:/TINY_Q6.GGUF", 0 };
    for (int i = 0; qpaths[i]; ++i) {
        int qt = ai_quant_infer_run(qpaths[i], report, sizeof(report));
        printf("%s", report);
        printf("quant probe: rc=%d path=%s\n", qt, qpaths[i]);
        if (qt >= 0) break;
    }
    /* P7：多步自回归 decode（greedy 采样器 + EOS 停止 + 逐步 logits 比对） */
    static const char *spaths[] = { "1:/TINY_ST.GGUF", "0:/TINY_ST.GGUF",
                                    "2:/TINY_ST.GGUF", 0 };
    for (int i = 0; spaths[i]; ++i) {
        int st = ai_step_infer_run(spaths[i], report, sizeof(report));
        printf("%s", report);
        if (st >= 0) break;
    }
    /* P8：attention + KV cache 单层 Transformer / tokenizer / 采样器 */
    static const char *tpaths[] = { "1:/TINY_TF.GGUF", "0:/TINY_TF.GGUF",
                                    "2:/TINY_TF.GGUF", 0 };
    for (int i = 0; tpaths[i]; ++i) {
        int tt = ai_transformer_run(tpaths[i], report, sizeof(report));
        printf("%s", report);
        if (tt >= 0) break;
    }
    /* P26：llama-cli 全链路（model/context/graph/sampler），复用 TINY_TF.GGUF */
    {
        static const char *cpaths[] = { "1:/TINY_TF.GGUF", "0:/TINY_TF.GGUF",
                                        "2:/TINY_TF.GGUF", 0 };
        for (int i = 0; cpaths[i]; ++i)
            if (ai_llama_cli_run(cpaths[i]) == 0) break;
    }
    /* P9：2 层 Llama 风格 Transformer（RoPE + 多层 KV cache + SwiGLU） */
    static const char *lpaths[] = { "1:/TINY_LL.GGUF", "0:/TINY_LL.GGUF",
                                    "2:/TINY_LL.GGUF", 0 };
    for (int i = 0; lpaths[i]; ++i) {
        int lt = ai_llama_run(lpaths[i], report, sizeof(report));
        printf("%s", report);
        if (lt >= 0) break;
    }
    /* P13：真实张量命名 + Q4_0 量化权重的元数据驱动 Llama 推理 */
    static const char *q4paths[] = { "1:/Q4_LLAMA.GGUF", "0:/Q4_LLAMA.GGUF", 0 };
    for (int i = 0; q4paths[i]; ++i) {
        int qt = ai_quant_llama_run(q4paths[i], report, sizeof(report));
        printf("%s", report);
        if (qt >= 0) break;
    }
    /* P12：通用 GGUF BPE tokenizer（byte-level BPE，独立 Python 参考） */
    static const char *bpaths[] = { "1:/BPE_TOK.GGUF", "0:/BPE_TOK.GGUF",
                                    "2:/BPE_TOK.GGUF", 0 };
    for (int i = 0; bpaths[i]; ++i) {
        int bt = ai_bpe_run(bpaths[i], report, sizeof(report));
        printf("%s", report);
        if (bt == 0) break;
    }
    /* P21：上游 chat template -> BPE tokenizer 端到端（须在 ai_bpe_run 之后） */
    {
        static char e2erep[8192];
        int er = ai_chat_bpe_e2e_run(e2erep, sizeof(e2erep));
        printf("%s", e2erep);
        (void)er;
    }
    /* P11：通用 GGUF 加载器 + 元数据驱动双规格 Llama 推理 */
    static const char *ga[] = { "1:/TINY_LLA.GGUF", "0:/TINY_LLA.GGUF", 0 };
    static const char *gb[] = { "1:/TINY_LLB.GGUF", "0:/TINY_LLB.GGUF", 0 };
    for (int i = 0; ga[i]; ++i) {
        int gt = ai_llama_generic_run(ga[i], 0, report, sizeof(report));
        printf("%s", report);
        if (gt >= 0) break;
    }
    for (int i = 0; gb[i]; ++i) {
        int gt = ai_llama_generic_run(gb[i], 1, report, sizeof(report));
        printf("%s", report);
        if (gt >= 0) break;
    }
    /* P10：ring3 侧 mmap 按需分页探针（跨 3 页 + 文件偏移 + fd 生命周期） */
    static const char *dpaths[] = { "1:/TINY_LL.GGUF", "0:/TINY_LL.GGUF",
                                    "2:/TINY_LL.GGUF", 0 };
    for (int i = 0; dpaths[i]; ++i)
        if (ai_demand_probe(dpaths[i]) == 0) break;
    static const char *paths[] = { "1:/TINY.GGUF", "0:/TINY.GGUF", "2:/TINY.GGUF", 0 };
    for (int i = 0; paths[i]; ++i) {
        int t = ai_gguf_run(paths[i], report, sizeof(report));
        if (t >= 0) { printf("AI OS first token: %d (from %s)\n", t, paths[i]); return 0; }
    }
    printf("AI OS inference: tiny.gguf not found\n");
    return 1;
}
