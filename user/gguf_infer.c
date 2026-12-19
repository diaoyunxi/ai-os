/* AI OS 用户态推理探针：从第二块盘的模型卷读 tiny.gguf 并出第一个 token */
#include <stdio.h>
#include <string.h>
#include "infer_core.h"
int main(void)
{
    static char report[8192];
    static const char *paths[] = { "1:/TINY.GGUF", "0:/TINY.GGUF", "2:/TINY.GGUF", 0 };
    for (int i = 0; paths[i]; ++i) {
        int t = ai_gguf_run(paths[i], report, sizeof(report));
        if (t >= 0) { printf("AI OS first token: %d (from %s)\n", t, paths[i]); return 0; }
    }
    printf("AI OS inference: tiny.gguf not found\n");
    return 1;
}
