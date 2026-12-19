#ifndef _AI_SETJMP_H
#define _AI_SETJMP_H
#ifdef __cplusplus
extern "C" {
#endif
typedef unsigned long long jmp_buf[8];
int setjmp(jmp_buf env);
void longjmp(jmp_buf env, int val) __attribute__((noreturn));
#ifdef __cplusplus
}
#endif
#endif
