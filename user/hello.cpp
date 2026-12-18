/* 用 x86_64-ai-elf-g++ 交叉编译到 AI OS 的 C++ 示例
   freestanding 风格：不依赖尚未移植的 libstdc++，仅使用 C ABI 的 printf。 */
extern "C" int printf(const char *fmt, ...);

template <typename T>
struct Accumulator {
    T value;
    explicit Accumulator(T v) : value(v) {}
    T add(T x) { value += x; return value; }
};

int main()
{
    Accumulator<long> a(40);
    printf("AI OS userland: hello from x86_64-ai-elf-g++ (40+2=%ld)\n", a.add(2));
    return 0;
}
