/* P28：mini-std <regex> 子集在 freestanding 目标 ABI 的实机自检。
   期望值来自 tools/test_mini_regex_golden.cpp 用完整 libstdc++ 生成的
   golden（同一组 pattern/input 的匹配位置、长度与捕获组），写死在此，
   实机打印 PASS/FAIL 由 CI 硬断言校验。 */
#include <cstdio>
#include <string>
#include <regex>

extern "C" int mini_std_p28_selftest(void);

struct Expect {
    const char *pat;
    const char *input;
    int full;
    int match, pos, len, g1pos, g1len;
};

static const Expect CASES[] = {
    { "^abc$", "abc", 1, 1, 0, 3, -1, -1 },
    { "^abc$", "abcd", 1, 0, -1, -1, -1, -1 },
    { "[a-z]+", "Hello123", 0, 1, 1, 4, -1, -1 },
    { "(?:ab|cd)+", "zzabcdyy", 0, 1, 2, 4, -1, -1 },
    { "(\\d+)-(\\w+)", "id=42-alpha;", 0, 1, 3, 8, 3, 2 },
    { "^(\\s*)\"?[Aa]ssistant\"?\\s*:", "  Assistant: hi", 0, 1, 0, 12, 0, 2 },
    { "^(\\s*)\"?[Aa]ssistant\"?\\s*:", "User: hi", 0, 0, -1, -1, -1, -1 },
    { "^(.*)$", "whole line", 1, 1, 0, 10, 0, 10 },
};

extern "C" int mini_std_p28_selftest(void)
{
    int checks = 0, fails = 0;
    const int n = (int)(sizeof(CASES) / sizeof(CASES[0]));
    for (int i = 0; i < n; ++i) {
        const Expect &e = CASES[i];
        std::string s(e.input);
        std::smatch m;
        bool ok = e.full ? std::regex_match(s, m, std::regex(e.pat))
                         : std::regex_search(s, m, std::regex(e.pat));
        ++checks;
        int gp = (ok && m.size() > 1) ? (int)m.position(1) : -1;
        int gl = (ok && m.size() > 1) ? (int)m.length(1)  : -1;
        if ((int)ok != e.match ||
            (ok && ((int)m.position(0) != e.pos || (int)m.length(0) != e.len ||
                    gp != e.g1pos || gl != e.g1len))) {
            ++fails;
            printf("mini std p28 FAIL: pat=\"%s\" in=\"%s\"\n", e.pat, e.input);
        }
    }
    printf("mini std P28 regex target ABI: %s (%d checks, %d failures)\n",
           fails ? "FAIL" : "PASS", checks, fails);
    return fails ? -2 : 0;
}

#ifndef AI_MINI_STD_P28_NO_MAIN
int main(void) { return mini_std_p28_selftest() == 0 ? 0 : 1; }
#endif
