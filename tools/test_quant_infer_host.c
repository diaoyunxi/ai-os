/* P6 宿主回归：同一份 quant_infer.c 用宿主 libc + 上游 ggml 代码跑 tiny_q6.gguf */
#include <stdio.h>
#include "quant_ref.h"
int ai_quant_infer_run(const char *path, char *report, size_t cap);
int main(int argc, char **argv)
{
    static char report[4096];
    int t = ai_quant_infer_run(argc > 1 ? argv[1] : "build/tiny_q6.gguf",
                              report, sizeof(report));
    printf("%s", report);
    if (t != AI_QUANT_REF_TOKEN) {
        printf("quant infer host: FAIL (got %d, expected %d)\n", t, AI_QUANT_REF_TOKEN);
        return 1;
    }
    printf("quant infer host: PASS (token=%d)\n", t);
    return 0;
}
