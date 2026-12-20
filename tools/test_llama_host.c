/* P9 宿主回归：同一份 llama_infer.c 用宿主 libc 跑 2 层 RoPE + SwiGLU 解码 */
#include <stdio.h>
#include "llama_ref.h"
int ai_llama_run(const char *path, char *report, size_t cap);
int main(int argc, char **argv)
{
    static char report[4096];
    int n = ai_llama_run(argc > 1 ? argv[1] : "build/tiny_llama.gguf",
                         report, sizeof(report));
    printf("%s", report);
    if (n != AI_LLAMA_REF_SEQ_LEN) {
        printf("llama host: FAIL (got %d steps, expected %d)\n",
               n, AI_LLAMA_REF_SEQ_LEN);
        return 1;
    }
    printf("llama host: PASS (%d tokens)\n", n);
    return 0;
}
