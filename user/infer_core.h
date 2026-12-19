#ifndef AI_USER_INFER_CORE_H
#define AI_USER_INFER_CORE_H
#include <stddef.h>
/* 读 GGUF 并跑最小计算图；返回第一个 token（>=0）或负错误码 */
int ai_gguf_run(const char *path, char *report, size_t cap);
#endif
