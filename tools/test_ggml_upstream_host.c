/* 用 AI OS 的 libm 子集（符号重命名）跑 ggml 上游量化层，提前暴露
 * 目标机 libm 精度与宿主 libm 的差异；真正的目标 ABI 由 CI 实机冒烟覆盖。
 */
#include <stdio.h>
int ai_ggml_upstream_selftest(char *report, size_t cap);

int main(void)
{
    static char r[4096];
    int v = ai_ggml_upstream_selftest(r, sizeof(r));
    int ok = v / 1000, tot = v % 1000;
    printf("%s", r);
    printf("ggml upstream quants (AI OS libm): %s (%d/%d)\n",
           ok == tot && tot == 10 ? "PASS" : "FAIL", ok, tot);
    return ok == tot && tot == 10 ? 0 : 1;
}
