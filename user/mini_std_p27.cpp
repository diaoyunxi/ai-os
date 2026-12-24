/* P27：验证 mini-std 的 string_view / <random> / iterator tag 在
   freestanding 目标 ABI（-nostdinc++ -fno-exceptions -fno-rtti）下可用。
   与上游 llama-graph.cpp / llama-sampler.cpp 的用法同构。 */
#include <cstdio>
#include <string>
#include <string_view>
#include <random>
#include <vector>
#include <unordered_map>
#include <functional>
#include <iterator>

extern "C" int mini_std_p27_selftest(void);

/* 上游 llama_sample_dist 的 probs_iterator 形态 */
struct probs_iterator {
    typedef std::input_iterator_tag iterator_category;
    typedef float value_type;
    const float *d;
    bool operator==(const probs_iterator &o) const { return d == o.d; }
    bool operator!=(const probs_iterator &o) const { return d != o.d; }
    const float &operator*() const { return *d; }
    probs_iterator &operator++() { ++d; return *this; }
};

extern "C" int mini_std_p27_selftest(void)
{
    int checks = 0, fails = 0;
#define CHECK(c, msg) do { ++checks; if (!(c)) { ++fails; \
    printf("mini std p27 FAIL: %s\n", msg); } } while (0)

    const char *raw = "llama.cpp tokenizer";
    std::string_view v(raw);
    CHECK(v.find('.') == 5, "string_view::find(char)");
    CHECK(v.substr(10, 9) == std::string_view("tokenizer"), "string_view::substr");
    std::unordered_map<std::string_view, int> m;
    m[std::string_view("tokenizer")] = 9;
    CHECK(m[std::string_view("tokenizer")] == 9, "hash<string_view> + unordered_map");

    std::mt19937 g(4242u);
    CHECK(g() == 1395647406u, "mt19937(4242) first output matches libstdc++ golden");
    std::uniform_real_distribution<double> u(0.0, 1.0);
    double r = u(g);
    CHECK(r >= 0.0 && r < 1.0, "uniform_real_distribution<double> in [0,1)");
    const float w[] = { 0.05f, 0.30f, 0.10f, 0.45f, 0.10f };
    std::discrete_distribution<int> dd(probs_iterator{w}, probs_iterator{w + 5});
    int pick = dd(g);
    CHECK(pick >= 0 && pick < 5, "discrete_distribution(iterator) range");
    std::random_device rd;
    CHECK(rd.entropy() == 0.0, "random_device honestly reports PRNG stub");

    printf("mini std P27 target ABI: %s (%d checks, %d failures, pick=%d)\n",
           fails ? "FAIL" : "PASS", checks, fails, pick);
#undef CHECK
    return fails ? -2 : 0;
}

#ifndef AI_MINI_STD_P27_NO_MAIN
int main(void)
{
    int rc = mini_std_p27_selftest();
    return rc == 0 ? 0 : 1;
}
#endif
