/* 用 x86_64-ai-elf-gcc 交叉编译到 AI OS 的 C 示例 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
    const char *msg = "AI OS userland: hello from x86_64-ai-elf-gcc\n";
    char buf[64];
    snprintf(buf, sizeof(buf), "strlen=%d malloc-ok=%d\n",
             (int)strlen(msg), malloc(16) != 0);
    printf("%s%s", msg, buf);
    return 0;
}
