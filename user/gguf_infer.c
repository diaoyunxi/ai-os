/* AI OS 用户态推理探针：从第二块盘的模型卷读 tiny.gguf 并出第一个 token */
#include <stdio.h>
#include <string.h>
#include "infer_core.h"
int ai_ggml_scalar_selftest(char *report, size_t cap);
int main(void)
{
    static char report[8192];
    /* P3：ggml 风格标量算子自测（同一份源码在宿主与 ring3 都跑） */
    static char oprep[2048];
    int nops = ai_ggml_scalar_selftest(oprep, sizeof(oprep));
    printf("%s", oprep);
    printf("GGML scalar ops: %s (%d/9)\n", nops == 9 ? "PASS" : "FAIL", nops);
    static const char *paths[] = { "1:/TINY.GGUF", "0:/TINY.GGUF", "2:/TINY.GGUF", 0 };
    for (int i = 0; paths[i]; ++i) {
        int t = ai_gguf_run(paths[i], report, sizeof(report));
        if (t >= 0) { printf("AI OS first token: %d (from %s)\n", t, paths[i]); return 0; }
    }
    printf("AI OS inference: tiny.gguf not found\n");
    return 1;
}
