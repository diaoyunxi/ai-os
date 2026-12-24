/* P28 host 回归：mini-std <regex> 子集与完整 libstdc++ std::regex 交叉。
   覆盖上游 llama-grammar.cpp 的 regex_match / regex_search / smatch 用法。 */
#include <cstdio>
#include <cstring>
#include <string>
#include <regex>
#include <vector>

extern "C" void golden_regex(const char *pat, const char *input, int full, int *out, int cap);

struct Case { const char *pat; const char *input; int full; };

static const Case CASES[] = {
    { "^abc$", "abc", 1 },
    { "^abc$", "abcd", 1 },
    { "a.c", "abc", 1 },
    { "a.c", "a\nc", 1 },
    { "ab*c", "abbbc", 1 },
    { "ab+c", "ac", 1 },
    { "ab?c", "ac", 1 },
    { "a{2,3}b", "aaab", 1 },
    { "a{2,3}b", "aaaab", 1 },
    { "[a-z]+", "Hello123", 0 },
    { "[^0-9]+", "12abc34", 0 },
    { "\\d+", "abc123def", 0 },
    { "\\w+", "  hello_1 ", 0 },
    { "\\s+", "ab   cd", 0 },
    { "(foo|bar)baz", "xxbarbaz", 0 },
    { "(?:ab|cd)+", "zzabcdyy", 0 },
    { "(\\d+)-(\\w+)", "id=42-alpha;", 0 },
    { "^(\\s*)\"?[Aa]ssistant\"?\\s*:", "  Assistant: hi", 0 },
    { "^(\\s*)\"?[Aa]ssistant\"?\\s*:", "User: hi", 0 },
    { "(a+)(b+)", "xxaaabbyy", 0 },
    { "^(.*)$", "whole line", 1 },
    { "foo.*bar", "foo 123 bar", 0 },
    { "^$", "", 1 },
    { "x?", "", 1 },
    { "(\\S+)@(\\S+)", "mail a@b", 0 },
};

static int checks, failures;

static void run_case(const Case &c)
{
    ++checks;
    int want[32], got[32];
    golden_regex(c.pat, c.input, c.full, want, 32);
    for (int i = 0; i < 32; ++i) got[i] = -1;
    std::smatch m;
    std::string s(c.input);
    bool ok = c.full ? std::regex_match(s, m, std::regex(c.pat))
                     : std::regex_search(s, m, std::regex(c.pat));
    got[0] = ok ? 1 : 0;
    if (ok) {
        got[1] = (int)m.position(0);
        got[2] = (int)m.length(0);
        for (size_t g = 1; g < m.size() && (int)(3 + (g - 1) * 2 + 1) < 32; ++g) {
            got[3 + (g - 1) * 2] = (int)m.position(g);
            got[3 + (g - 1) * 2 + 1] = (int)m.length(g);
        }
    }
    if (memcmp(want, got, sizeof(want))) {
        ++failures;
        printf("FAIL: pat=\"%s\" in=\"%s\" full=%d\n  want:", c.pat, c.input, c.full);
        for (int i = 0; i < 16; ++i) printf(" %d", want[i]);
        printf("\n  got :");
        for (int i = 0; i < 16; ++i) printf(" %d", got[i]);
        printf("\n");
    } else {
        printf("ok  : pat=\"%s\" in=\"%s\" full=%d match=%d pos=%d len=%d g1=(%d,%d)\n",
               c.pat, c.input, c.full, got[0], got[1], got[2], got[3], got[4]);
    }
}

int main(void)
{
    const int n = (int)(sizeof(CASES) / sizeof(CASES[0]));
    for (int i = 0; i < n; ++i) run_case(CASES[i]);
    printf("mini std P28 regex: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
