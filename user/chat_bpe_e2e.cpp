/* ==========================================================================
 * P21：上游 llama.cpp chat template -> P12 通用 BPE tokenizer 端到端链路
 *
 * 1. 调**未修改上游** llama-chat.cpp 的 llm_chat_apply_template 渲染
 *    LLM_CHAT_TEMPLATE_CHATML 对话（add_ass 两种开关）
 * 2. 把渲染出的文本喂给 ai_bpe_encode（词表/合并规则来自 BPE_TOK.GGUF）
 * 3. 把 token 序列喂给 ai_bpe_decode 还原
 * 三步都与 tools/make_chat_bpe_ref.py 的独立 Python 参考逐项比对。
 *
 * 宿主回归（AI_P21_HOST）只跑第 1 步：BPE 状态需 GGUF 文件与 mmap，
 * 由 AI OS ring3 实机在 ai_bpe_run 之后完成全链路；不伪造桩结果。
 * ========================================================================== */
#include "llama-chat.h"
#include "llama.h"
#include "chat_bpe_ref.h"
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

extern "C" int ai_bpe_encode(const char *text, int *out, int cap);
extern "C" int ai_bpe_decode(const int *ids, int n, char *out, size_t cap);

static char *g_rp; static size_t g_cp;
static int g_checks, g_fails;
#define REPORT(...) do { \
    char l_[256]; int n_ = snprintf(l_, sizeof(l_), __VA_ARGS__); \
    if (n_ > 0 && (size_t)n_ < g_cp) { memcpy(g_rp, l_, (size_t)n_); g_rp += n_; g_cp -= (size_t)n_; } \
} while (0)
#define CHECK(c, msg) do { ++g_checks; if (!(c)) { ++g_fails; \
    if (g_fails <= 8) REPORT("chat bpe FAIL: %s\n", msg); } } while (0)

static std::vector<const llama_chat_message *> make_chat()
{
    static const llama_chat_message m[4] = {
        { "system",    "You are helpful" },
        { "user",      "Hello AI OS" },
        { "assistant", "boot ok" },
        { "user",      "run GGUF" },
    };
    std::vector<const llama_chat_message *> v;
    for (int i = 0; i < 4; ++i) v.push_back(&m[i]);
    return v;
}

extern "C" int ai_chat_bpe_e2e_run(char *report, size_t cap)
{
    g_rp = report; g_cp = cap; g_checks = g_fails = 0;
    if (report && cap) report[0] = 0;
    std::vector<const llama_chat_message *> chat = make_chat();
    int ok_cases = 0;
    for (int c = 0; c < AI_P21_NCASE; ++c) {
        std::string dest;
        int32_t r = llm_chat_apply_template(LLM_CHAT_TEMPLATE_CHATML,
                                           chat, dest, c != 0);
        const char *want_chat = c == 0 ? ai_p21_chat_0 : ai_p21_chat_1;
        CHECK(r == (int32_t) strlen(want_chat), "template render length");
        CHECK(!strcmp(dest.c_str(), want_chat), "template render vs Python ref");
        REPORT("chat bpe case%d: upstream chatml rendered %d chars\n", c, (int)dest.size());
#ifndef AI_P21_HOST
        /* 实机全链路：ai_bpe_run 已在此之前加载 BPE_TOK.GGUF 词表 */
        int ids[512];
        int n = ai_bpe_encode(dest.c_str(), ids, 512);
        const int *want_ids = c == 0 ? ai_p21_ids_0 : ai_p21_ids_1;
        int want_n = c == 0 ? AI_P21_NIDS_0 : AI_P21_NIDS_1;
        CHECK(n == want_n, "encode token count vs Python ref");
        if (n == want_n)
            for (int i = 0; i < n; ++i)
                CHECK(ids[i] == want_ids[i], "encode token id vs Python ref");
        char back[1024];
        int bn = ai_bpe_decode(ids, n > 0 ? n : 0, back, sizeof(back));
        const char *want_back = c == 0 ? ai_p21_back_0 : ai_p21_back_1;
        CHECK(bn >= 0 && !strcmp(back, want_back), "decode vs Python ref");
        REPORT("chat bpe case%d: encode %d tokens, decode %d chars\n", c, n, bn);
#else
        (void) ai_bpe_encode; (void) ai_bpe_decode;
#endif
        if (!g_fails) ++ok_cases;
    }
    REPORT("llama.cpp chat -> BPE e2e: %s (%d checks, %d failures)\n",
           g_fails ? "FAIL" : "PASS", g_checks, g_fails);
    REPORT("AI OS chat->BPE: upstream llama-chat.cpp + tokenizer %s (2 cases)\n",
           g_fails ? "FAIL" : "PASS");
    (void) ok_cases;
    return g_fails ? -1 : 0;
}
