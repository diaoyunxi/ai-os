/* AI OS 最小 C++ ABI：配合 -fno-exceptions -fno-rtti 与 mini-std 头 */
#include <stdlib.h>
#include "cxx/iostream"
namespace std { ostream_stub cout; ostream_stub cerr; }
extern "C" {
void __cxa_pure_virtual(void) { abort(); }
void __cxa_bad_cast(void) { abort(); }
void __cxa_bad_typeid(void) { abort(); }
int __gxx_personality_v0(int, int, long long, void *, void *) { return 0; }
void _ZSt9terminatev(void) { abort(); }
}
