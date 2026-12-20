/* P10 宿主回归：同一份 demand_probe.c 用宿主 open/read/mmap 跑偏移比对逻辑 */
#include <stdio.h>
int ai_demand_probe(const char *path);
int main(int argc, char **argv)
{
    int r = ai_demand_probe(argc > 1 ? argv[1] : "build/tiny_llama.gguf");
    if (r) { printf("demand probe host: FAIL (%d)\n", r); return 1; }
    printf("demand probe host: PASS\n");
    return 0;
}
