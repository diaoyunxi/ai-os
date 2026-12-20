/* P7 宿主回归：同一份 step_infer.c 用宿主 libc + 上游 ggml 代码跑多步 decode */
#include <stdio.h>
#include "step_ref.h"
int ai_step_infer_run(const char *path, char *report, size_t cap);
int main(int argc, char **argv)
{
    static char report[4096];
    int n = ai_step_infer_run(argc > 1 ? argv[1] : "build/tiny_q6_steps.gguf",
                              report, sizeof(report));
    printf("%s", report);
    if (n != AI_STEP_REF_SEQ_LEN) {
        printf("step infer host: FAIL (got %d steps, expected %d)\n",
               n, AI_STEP_REF_SEQ_LEN);
        return 1;
    }
    printf("step infer host: PASS (%d tokens)\n", n);
    return 0;
}
