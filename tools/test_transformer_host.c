/* P8 宿主回归：同一份 transformer_infer.c 用宿主 libc 跑 attention + KV cache */
#include <stdio.h>
#include "tf_ref.h"
int ai_transformer_run(const char *path, char *report, size_t cap);
int main(int argc, char **argv)
{
    static char report[4096];
    int n = ai_transformer_run(argc > 1 ? argv[1] : "build/tiny_tf.gguf",
                               report, sizeof(report));
    printf("%s", report);
    if (n != AI_TF_REF_SEQ_LEN) {
        printf("transformer host: FAIL (got %d steps, expected %d)\n",
               n, AI_TF_REF_SEQ_LEN);
        return 1;
    }
    printf("transformer host: PASS (%d tokens)\n", n);
    return 0;
}
