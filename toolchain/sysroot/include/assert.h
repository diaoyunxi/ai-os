#ifndef _AI_ASSERT_H
#define _AI_ASSERT_H
#ifdef __cplusplus
extern "C" {
#endif
#include <stdio.h>
#include <stdlib.h>
#define assert(e) ((e) ? (void)0 : (void)(printf("assert failed: %s:%d %s\n", __FILE__, __LINE__, #e), abort()))
#ifdef __cplusplus
}
#endif
#endif
