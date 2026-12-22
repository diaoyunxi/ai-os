#include <stdio.h>
#include <stddef.h>
extern "C" int ai_llama_chat_emit(char *report, size_t cap);
int main(void)
{
    static char rep[1 << 20];
    int n = ai_llama_chat_emit(rep, sizeof(rep));
    fputs(rep, stdout);
    fprintf(stderr, "llama chat emit: %d entries\n", n);
    return n > 0 ? 0 : 1;
}
