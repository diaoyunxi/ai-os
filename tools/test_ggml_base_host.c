/* P14 宿主回归：未修改的上游 ggml-base 四件套 + 测试，用宿主 libc/libm/libstdc++ */
#include <stdio.h>
int ai_ggml_base_run(char *report, size_t cap);
int main(void)
{
    static char r[4096];
    int v = ai_ggml_base_run(r, sizeof(r));
    printf("%s", r);
    if (v) { printf("ggml base host: FAIL (%d)\n", v); return 1; }
    printf("ggml base host: PASS\n");
    return 0;
}
