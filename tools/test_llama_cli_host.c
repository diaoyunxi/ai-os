/* P26 宿主回归：用真实上游 ggml 计算图跑一遍 llama-cli 全链路。 */
#include <stdio.h>
int ai_llama_cli_run(const char *path);
int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "build/tiny_tf.gguf";
    int rc = ai_llama_cli_run(path);
    printf("llama cli host: %s (%d)\n", rc == 0 ? "PASS" : "FAIL", rc);
    return rc == 0 ? 0 : 1;
}
