/* P29 host 回归：把未修改上游 llama-sampler.cpp 编成 host 可执行，
   跑与目标 ABI 完全相同的探针，产出/校验 golden 期望值。 */
#include <stdio.h>
int ai_upstream_sampler_probe(void);
int main(void)
{
    int rc = ai_upstream_sampler_probe();
    printf("upstream sampler host: %s (%d)\n", rc == 0 ? "PASS" : "FAIL", rc);
    return rc == 0 ? 0 : 1;
}
