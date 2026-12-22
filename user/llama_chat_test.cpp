/* ==========================================================================
 * P20：上游 llama.cpp 的 llama-chat.cpp（未修改）在 AI OS ring3 跑通
 *
 * llama-chat.cpp 是 llama_apply_chat_template 的内置模板实现：59 个
 * llm_chat_template 枚举、LLM_CHAT_TEMPLATES 名字表、启发式模板检测，
 * 以及 700 行的 llm_chat_apply_template（58 个模板分支用 stringstream
 * 渲染多轮对话）。本测试让**同一份上游源码**在两套标准库下产出同一批
 * 字符串：
 *   - 宿主 libstdc++ 编译 -> tools/make_llama_chat_ref.py 生成 golden
 *   - AI OS mini-std 编译 -> 与 golden 逐项比对（user/llama_chat_ref.h）
 *
 * 覆盖：58 个模板名、58 个 from_str 映射、builtin_templates 列表与顺序、
 * 58 个模板 × 2 种 add_ass 的渲染结果（共约 176 项）。
 * 上游源码不做任何修改；AI OS 侧补 mini-std 的 stringstream / advance /
 * transform / map::at 语义。
 * ========================================================================== */
#include "llama-chat.h"
#include "llama.h"
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#define AI_CHAT_MAX 256
static std::string g_tagstr[AI_CHAT_MAX];
static std::string g_texts[AI_CHAT_MAX];
static int g_n;

static void put(const char *tag, const std::string &s)
{
    /* tag 常来自循环内的栈缓冲，必须复制成持久字符串 */
    if (g_n < AI_CHAT_MAX) { g_tagstr[g_n] = tag; g_texts[g_n] = s; ++g_n; }
}

static std::string hex_of(const std::string &s)
{
    static const char *d = "0123456789abcdef";
    std::string r;
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = (unsigned char) s[i];
        r += d[c >> 4]; r += d[c & 15];
    }
    return r;
}

/* 3 轮对话：system / user / assistant，覆盖角色分支与 trim() */
static std::vector<const llama_chat_message *> make_chat()
{
    static const llama_chat_message m[3] = {
        { "system",    "You are helpful" },
        { "user",      " Hello  " },
        { "assistant", "Hi there" },
    };
    std::vector<const llama_chat_message *> v;
    v.push_back(&m[0]); v.push_back(&m[1]); v.push_back(&m[2]);
    return v;
}

int ai_chat_collect(void)
{
    g_n = 0;
    const char *names[128];
    size_t nn = sizeof(names) / sizeof(names[0]);
    int nt = llama_chat_builtin_templates(names, nn);
    std::string all_names;
    for (int i = 0; i < nt && i < (int)nn; ++i) {
        all_names += names[i]; all_names += "\n";
    }
    put("builtin_templates", all_names);

    /* 精确名 -> 枚举（全部内置模板名） */
    std::string fromstr;
    for (int i = 0; i < nt && i < (int)nn; ++i) {
        char b[32];
        snprintf(b, sizeof(b), "%d,", (int) llm_chat_template_from_str(names[i]));
        fromstr += b;
    }
    put("template_from_str", fromstr);

    /* 58 个模板 × add_ass false/true 的真实渲染 */
    std::vector<const llama_chat_message *> chat = make_chat();
    for (int t = 0; t < (int) LLM_CHAT_TEMPLATE_UNKNOWN; ++t) {
        for (int a = 0; a < 2; ++a) {
            std::string dest;
            int32_t r = llm_chat_apply_template((llm_chat_template) t, chat, dest, a != 0);
            char tag[64];
            snprintf(tag, sizeof(tag), "tmpl%d_add%d_r%d", t, a, (int) r);
            put(tag, dest);
        }
    }
    return g_n;
}

int ai_chat_entry_count(void) { return g_n; }
const char *ai_chat_tag(int i) { return i >= 0 && i < g_n ? g_tagstr[i].c_str() : ""; }
const char *ai_chat_text(int i) { return i >= 0 && i < g_n ? g_texts[i].c_str() : ""; }

/* 宿主 golden 生成：tag <hex-of-bytes>，一行一项，供 Python 转成 C 头 */
extern "C" int ai_llama_chat_emit(char *report, size_t cap)
{
    int n = ai_chat_collect();
    size_t used = 0;
    report[0] = 0;
    for (int i = 0; i < n; ++i) {
        std::string h = hex_of(g_texts[i]);
        int k = snprintf(report + used, cap - used, "%s %s\n", g_tagstr[i].c_str(), h.c_str());
        if (k < 0 || (size_t)k >= cap - used) break;
        used += (size_t)k;
    }
    return n;
}

#ifdef AI_CHAT_TARGET
#include "llama_chat_ref.h"
static char *g_rp; static size_t g_cp;
static int g_checks, g_fails;
#define REPORT(...) do { \
    char l_[256]; int n_ = snprintf(l_, sizeof(l_), __VA_ARGS__); \
    if (n_ > 0 && (size_t)n_ < g_cp) { memcpy(g_rp, l_, (size_t)n_); g_rp += n_; g_cp -= (size_t)n_; } \
} while (0)
#define CHECK(c, msg) do { ++g_checks; if (!(c)) { ++g_fails; \
    if (g_fails <= 8) REPORT("llama chat FAIL: %s\n", msg); } } while (0)

extern "C" int ai_llama_chat_run(char *report, size_t cap)
{
    g_rp = report; g_cp = cap; g_checks = g_fails = 0;
    if (report && cap) report[0] = 0;
    int n = ai_chat_collect();
    CHECK(n == AI_P20_N_ENTRY, "entry count");
    if (n > AI_P20_N_ENTRY) n = AI_P20_N_ENTRY;
    int matched = 0;
    for (int i = 0; i < n; ++i) {
        if (!strcmp(g_tagstr[i].c_str(), ai_p20_tags[i])) { ++matched; }
        else { REPORT("llama chat FAIL: tag[%d] got=%s want=%s\n", i, g_tagstr[i].c_str(), ai_p20_tags[i]); ++g_fails; }
        ++g_checks;
        if (!strcmp(g_texts[i].c_str(), ai_p20_texts[i])) { ++matched; }
        else { REPORT("llama chat FAIL: text[%d] %s\n", i, g_tagstr[i].c_str()); ++g_fails; }
        ++g_checks;
    }
    CHECK(matched == 2 * AI_P20_N_ENTRY, "all tags and rendered strings vs libstdc++ golden");
    REPORT("llama.cpp upstream chat: %s (%d checks, %d failures)\n",
           g_fails ? "FAIL" : "PASS", g_checks, g_fails);
    REPORT("AI OS llama.cpp chat: upstream llama-chat.cpp %s (%d templates, %d strings)\n",
           g_fails ? "FAIL" : "PASS", (int) LLM_CHAT_TEMPLATE_UNKNOWN, n);
    return g_fails ? -1 : 0;
}
#endif
