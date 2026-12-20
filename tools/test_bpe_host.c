/* P12 宿主回归：真实 gguf_loader.c + bpe_tokenizer.c 用宿主 mmap 跑 */
#include <stdio.h>
int ai_bpe_run(const char *path, char *report, size_t cap);
int main(int argc, char **argv)
{
    static char report[4096];
    int r = ai_bpe_run(argc > 1 ? argv[1] : "build/bpe_tok.gguf",
                       report, sizeof(report));
    printf("%s", report);
    if (r) { printf("bpe host: FAIL (%d)\n", r); return 1; }
    printf("bpe host: PASS\n");
    return 0;
}
