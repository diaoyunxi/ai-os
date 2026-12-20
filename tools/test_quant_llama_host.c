/* P13 宿主回归：真实 gguf_loader + quant_llama + 未修改上游 ggml 算子 */
#include <stdio.h>
int ai_quant_llama_run(const char *path, char *report, size_t cap);
int main(int argc, char **argv)
{
    static char report[4096];
    int r = ai_quant_llama_run(argc > 1 ? argv[1] : "build/tiny_llama_q4.gguf",
                               report, sizeof(report));
    printf("%s", report);
    if (r < 0) { printf("quant llama host: FAIL (%d)\n", r); return 1; }
    printf("quant llama host: PASS (%d tokens)\n", r);
    return 0;
}
