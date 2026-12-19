/* P0 里程碑：无 libstdc++ 下用 AI OS mini-std 编译的 C++17 程序 */
#include <vector>
#include <string>
#include <unordered_map>
#include <algorithm>
#include <memory>
#include <atomic>
#include <cstdio>
int main()
{
    std::vector<int> v{3, 1, 2};
    std::sort(v.begin(), v.end());
    std::string s = "AI OS C++17 mini-std OK";
    std::unordered_map<int, int> m; m[9] = 81;
    std::unique_ptr<int> p = std::make_unique<int>(7);
    std::atomic<int> a(1); ++a;
    printf("%s | sort=%d map=%d ptr=%d atomic=%d\n",
           s.c_str(), v[0], m[9], *p, (int)a);
    return 0;
}
