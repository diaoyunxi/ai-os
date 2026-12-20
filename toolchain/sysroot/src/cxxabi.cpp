/* AI OS 最小 C++ ABI：配合 -fno-exceptions -fno-rtti 与 mini-std 头 */
#include <stdlib.h>
#include <stddef.h>
#include <iostream>   /* mini-std；目标 ABI 与宿主回归都用 -nostdinc++ */
namespace std { ostream_stub cout; ostream_stub cerr; }
extern "C" {
void __cxa_pure_virtual(void) { abort(); }
void __cxa_bad_cast(void) { abort(); }
void __cxa_bad_typeid(void) { abort(); }
int __gxx_personality_v0(int, int, long long, void *, void *) { return 0; }
void _ZSt9terminatev(void) { abort(); }
}

/* ---------------- P16：上游 gguf.cpp 的异常 ABI 降级桩 ----------------
 * gguf.cpp 是唯一用 -fexceptions 编译的上游单元（其余仍 -fno-exceptions）。
 * 它的写盘路径 throw std::runtime_error，读盘/缓冲路径用 try/catch 接
 * length_error / bad_alloc。AI OS 无 unwinder、无文件写 syscall，正常读取
 * 路径不会抛异常；这里只提供链接必需的符号，一旦真走到就如实中止，
 * 不伪造成功、不静默吞掉错误。__cxa_atexit / __dso_handle 由 libc.c 提供。
 */
extern "C" {
void *__cxa_allocate_exception(size_t n) { return malloc(n); }
void __cxa_free_exception(void *p) { free(p); }
void __cxa_throw(void *, void *, void (*)(void *)) { abort(); }
void *__cxa_begin_catch(void *p) { return p; }
void __cxa_end_catch(void) {}
void _Unwind_Resume(void *) { abort(); }
/* gguf.cpp 的 gguf_reader / gguf_writer 有虚函数；-fno-rtti 下 vtable
   仍引用这两个 typeinfo 占位符，提供空 vtable 即可（不做 dynamic_cast）。 */
}

/* gguf.cpp 的 gguf_reader / gguf_writer 有虚函数，-fexceptions 下 vtable
   会引用这两个 ABI typeinfo 占位符。freestanding 目标无 libstdc++，
   提供 weak 空 vtable（不做 dynamic_cast / typeid，宿主链接时由
   libstdc++ 的强定义覆盖）。 */
extern "C" {
void *_ZTVN10__cxxabiv117__class_type_infoE[8] __attribute__((weak)) = {0};
void *_ZTVN10__cxxabiv120__si_class_type_infoE[8] __attribute__((weak)) = {0};
}
