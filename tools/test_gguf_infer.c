/* host 交叉验证：同一份 infer_core.c 用宿主 libc 编译，
   读取 Python 生成的真实 GGUF 并对比期望 token 与算子输出 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "infer_core.h"
int main(int argc, char **argv)
{
    const char *gguf = argc > 1 ? argv[1] : "build/tiny.gguf";
    const char *expf = argc > 2 ? argv[2] : "build/tiny.gguf.expected";
    char report[8192];
    int tok = ai_gguf_run(gguf, report, sizeof(report));
    FILE *f = fopen(expf, "r");
    int expected = -1;
    if (f) { if (fscanf(f, "%d", &expected) != 1) expected = -1; fclose(f); }
    printf("expected=%d got=%d\n--- report ---\n%s\n-------------\n", expected, tok, report);
    if (tok != expected || tok < 0) { printf("TEST FAILED\n"); return 1; }
    if (!strstr(report, "align=ok-32") || !strstr(report, "recycle=ok") ||
        !strstr(report, "tensor output.weight type=8")) { printf("report checks failed\n"); return 1; }
    printf("GGUF PARSE + Q8_0/RMSNorm/GEMV + malloc recycle: PASS\n");
    return 0;
}
