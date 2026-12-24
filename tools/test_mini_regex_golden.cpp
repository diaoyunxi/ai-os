/* P28 双标准库交叉：用完整 libstdc++ 的 std::regex 生成 golden。
   out 布局：[0]=matched, [1]=group0.pos, [2]=group0.len,
   之后每捕获组一组 (pos, len)；未匹配的位置写 -1。 */
#include <regex>
#include <string>
extern "C" void golden_regex(const char *pat, const char *input, int full, int *out, int cap)
{
    for (int i = 0; i < cap; ++i) out[i] = -1;
    std::smatch m;
    std::string s(input);
    std::regex re(pat);
    bool ok = full ? std::regex_match(s, m, re) : std::regex_search(s, m, re);
    out[0] = ok ? 1 : 0;
    if (!ok) return;
    out[1] = (int)m.position(0);
    out[2] = (int)m.length(0);
    for (size_t g = 1; g < m.size() && (int)(3 + (g - 1) * 2 + 1) < cap; ++g) {
        out[3 + (g - 1) * 2] = (int)m.position(g);
        out[3 + (g - 1) * 2 + 1] = (int)m.length(g);
    }
}
