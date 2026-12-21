#include <stdio.h>
#include <stddef.h>
extern "C" int ai_llama_hparams_run(char *report, size_t cap);
int main(void)
{
    static char rep[16384];
    int rc = ai_llama_hparams_run(rep, sizeof(rep));
    printf("%s", rep);
    printf("llama hparams host: %s\n", rc == 0 ? "PASS" : "FAIL");
    return rc == 0 ? 0 : 1;
}
