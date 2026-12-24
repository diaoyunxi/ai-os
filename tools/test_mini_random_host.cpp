/* P27 host 回归：mini-std 的 string_view / random 与完整 libstdc++ golden 交叉。
   本文件用 -nostdinc++ + mini-std 头编译，golden 由 test_mini_random_golden.cpp
   用完整 libstdc++ 单独编译后链接进来。 */
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <random>
#include <vector>
#include <unordered_map>
#include <functional>
#include <iterator>

extern "C" {
void golden_mt(unsigned seed, unsigned *out, int n);
void golden_uniform_double(unsigned seed, double *out, int n);
void golden_discrete(unsigned seed, const double *w, int n, int *out, int k);
}

static int checks, failures;
#define CHECK(c, msg) do { ++checks; if (!(c)) { printf("FAIL: %s\n", msg); ++failures; } \
                           else printf("ok  : %s\n", msg); } while (0)

int main(void)
{
    /* ---- string_view：构造 / substr / find / compare / hash / unordered_map ---- */
    const char *raw = "llama.cpp tokenizer";
    std::string_view v(raw, strlen(raw));
    CHECK(v.size() == strlen(raw) && v.data() == raw, "string_view(ptr,len) is a non-owning view");
    std::string_view pre = v.substr(0, 10);
    CHECK(pre == std::string_view("llama.cpp "), "substr + operator==");
    CHECK(v.find('.') == 5 && v.find("tokenizer") == 10, "find(char) / find(string_view)");
    CHECK(v.find(' ') == 9 && v.find("nope") == std::string_view::npos, "find miss returns npos");
    CHECK(std::string_view("abc") < std::string_view("abd"), "lexicographic compare");
    CHECK(std::hash<std::string_view>{}(pre) == std::hash<std::string_view>{}(std::string_view("llama.cpp ")),
          "hash<string_view> is stable for equal views");
    std::unordered_map<std::string_view, int> m;
    m[pre] = 7; m[std::string_view("tokenizer")] = 9;
    CHECK(m.size() == 2 && m[pre] == 7 && m[std::string_view("tokenizer")] == 9,
          "unordered_map<string_view,int> lookup");
    CHECK(sizeof(std::input_iterator_tag) > 0 &&
          sizeof(std::random_access_iterator_tag) > 0, "iterator tag types exist");
    CHECK(std::string_view(v).substr(10, 9) == std::string_view("tokenizer"),
          "substr(pos,len)");

    /* ---- mt19937：同 seed 裸输出与 libstdc++ 逐位一致 ---- */
    const unsigned seeds[] = { 5489u, 12345u, 999u, 4242u, 0xdeadbeefu };
    int mt_ok = 0;
    for (unsigned s : seeds) {
        unsigned got[64], want[64];
        golden_mt(s, want, 64);
        std::mt19937 g(s);
        for (int i = 0; i < 64; ++i) got[i] = (unsigned)g();
        if (!memcmp(got, want, sizeof(got))) ++mt_ok;
    }
    CHECK(mt_ok == 5, "mt19937 raw output matches libstdc++ golden (5 seeds x 64)");

    /* ---- uniform_real_distribution<double> 与 libstdc++ 比对 ---- */
    double u_got[32], u_want[32];
    golden_uniform_double(4242u, u_want, 32);
    {
        std::mt19937 g(4242u);
        std::uniform_real_distribution<double> d(0.0, 1.0);
        for (int i = 0; i < 32; ++i) u_got[i] = d(g);
    }
    double maxerr = 0.0;
    for (int i = 0; i < 32; ++i) {
        double e = u_got[i] - u_want[i]; if (e < 0) e = -e; if (e > maxerr) maxerr = e;
        if (!(u_got[i] >= 0.0 && u_got[i] < 1.0)) maxerr = 1e9;
    }
    printf("  uniform_real_distribution<double> max_err=%.17g\n", maxerr);
    CHECK(maxerr <= 1e-15, "uniform_real_distribution<double> matches libstdc++ golden (32 values)");

    /* ---- discrete_distribution 迭代器构造（上游 llama_sample_dist 用法） ---- */
    const double w[] = { 0.05, 0.30, 0.10, 0.45, 0.10 };
    int d_got[24], d_want[24];
    golden_discrete(999u, w, 5, d_want, 24);
    {
        std::mt19937 g(999u);
        struct It {
            const double *p;
            bool operator==(const It &o) const { return p == o.p; }
            bool operator!=(const It &o) const { return p != o.p; }
            const double &operator*() const { return *p; }
            It &operator++() { ++p; return *this; }
        };
        std::discrete_distribution<int> d(It{w}, It{w + 5});
        for (int i = 0; i < 24; ++i) d_got[i] = d(g);
    }
    int d_ok = 0;
    for (int i = 0; i < 24; ++i) if (d_got[i] == d_want[i]) ++d_ok;
    printf("  discrete_distribution<int> matched=%d/24\n", d_ok);
    CHECK(d_ok == 24, "discrete_distribution(iterator) matches libstdc++ golden");

    /* ---- random_device 如实降级桩 ---- */
    std::random_device rd;
    CHECK(rd.entropy() == 0.0, "random_device honestly reports entropy()==0 (PRNG stub)");
    unsigned a = rd(), b = rd();
    CHECK(a != 0 && b == a + 1, "random_device returns deterministic counter (no fake TRNG)");

    printf("mini std P27: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
