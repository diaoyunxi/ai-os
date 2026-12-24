/* P27 双标准库交叉：用完整 libstdc++ 生成 <random> 的 golden，供 mini-std 侧比对。 */
#include <random>
#include <cstdint>
extern "C" void golden_mt(unsigned seed, unsigned *out, int n)
{
    std::mt19937 g(seed);
    for (int i = 0; i < n; ++i) out[i] = (unsigned)g();
}
extern "C" void golden_uniform_double(unsigned seed, double *out, int n)
{
    std::mt19937 g(seed);
    std::uniform_real_distribution<double> d(0.0, 1.0);
    for (int i = 0; i < n; ++i) out[i] = d(g);
}
extern "C" void golden_discrete(unsigned seed, const double *w, int n, int *out, int k)
{
    std::mt19937 g(seed);
    std::discrete_distribution<int> d(w, w + n);
    for (int i = 0; i < k; ++i) out[i] = d(g);
}
