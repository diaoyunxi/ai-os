#include <stdio.h>
#include <stddef.h>
int ai_upstream_graph_run(const char *path, char *report, size_t cap);
int main(int argc, char **argv)
{
    static char rep[16384];
    if (argc < 2) { printf("usage: test_upstream_graph <gguf>\n"); return 2; }
    int rc = ai_upstream_graph_run(argv[1], rep, sizeof(rep));
    printf("%s", rep);
    printf("upstream graph host: %s\n", rc == 0 ? "PASS" : "FAIL");
    return rc == 0 ? 0 : 1;
}
