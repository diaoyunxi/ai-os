#ifndef _AI_ALLOCA_H
#define _AI_ALLOCA_H
#include <stddef.h>
/* freestanding 下 gcc 内置支持 __builtin_alloca */
#define alloca(n) __builtin_alloca(n)
#endif
