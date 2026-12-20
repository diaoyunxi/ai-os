/* P11 宿主回归：真实 gguf_loader.c + llama_generic.c 用宿主 mmap/open/malloc
   跑两份不同规格模型，与独立 Python 参考比对。 */
#include <stdio.h>
#include "llama_specs_ref.h"
int ai_llama_generic_run(const char *path, int spec, char *report, size_t cap);
int main(int argc, char **argv)
{
    static char report[4096];
    const char *a = argc > 1 ? argv[1] : "build/tiny_llama_a.gguf";
    const char *b = argc > 2 ? argv[2] : "build/tiny_llama_b.gguf";
    int ra = ai_llama_generic_run(a, 0, report, sizeof(report));
    printf("%s", report);
    int rb = ai_llama_generic_run(b, 1, report, sizeof(report));
    printf("%s", report);
    if (ra != ai_spec_refs[0].seq_len || rb != ai_spec_refs[1].seq_len) {
        printf("llama generic host: FAIL (a=%d b=%d)\n", ra, rb);
        return 1;
    }
    printf("llama generic host: PASS (2 specs, %d + %d tokens)\n", ra, rb);
    return 0;
}
