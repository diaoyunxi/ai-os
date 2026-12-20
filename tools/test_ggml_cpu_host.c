/* P15 宿主回归：调用真实上游 ggml-cpu 计算图执行，打印完整报告。 */
#include <stdio.h>
#include <stddef.h>
int ai_ggml_cpu_graph_run(char *report, size_t cap);
int main(void)
{
    static char rep[16384];
    int rc = ai_ggml_cpu_graph_run(rep, sizeof(rep));
    printf("%s", rep);
    printf("ggml cpu host: %s\n", rc == 0 ? "PASS" : "FAIL");
    return rc == 0 ? 0 : 1;
}
