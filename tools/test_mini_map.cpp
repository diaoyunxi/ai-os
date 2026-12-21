/* mini-std::map 的 find 必须与 end() 语义一致（P19 实机 #PF 回归）。
   上游 llama-arch.cpp 用 `it == M.end()` 判定未命中，find 若返回 nullptr
   会被当成命中并解引用 -> fault_addr=0x8。 */
#include <map>
#include <string>
#include <stdio.h>
static int pass, fail;
#define CHECK(c, m) do { ++pass; if (!(c)) { ++fail; printf("FAIL: %s\n", m); } } while (0)
int main(void)
{
    std::map<int, const char *> m = { {1, "one"}, {3, "three"} };
    CHECK(m.size() == 2, "initializer_list size");
    CHECK(m.find(1) != m.end() && !strcmp(m.find(1)->second, "one"), "find hit");
    CHECK(m.find(3) != m.end(), "find second hit");
    CHECK(m.find(2) == m.end(), "find miss == end()");
    CHECK(m.find(99) == m.end(), "find far miss == end()");
    const std::map<int, const char *> &cm = m;
    CHECK(cm.find(2) == cm.end(), "const find miss == end()");
    CHECK(!strcmp(m.at(3), "three"), "at hit");
    CHECK(m.begin() + 2 == m.end(), "iterator arithmetic");
    printf("mini-std map: %s (%d checks, %d failures)\n",
           fail ? "FAIL" : "PASS", pass, fail);
    return fail ? 1 : 0;
}
