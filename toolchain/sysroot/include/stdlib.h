#ifndef _AI_STDLIB_H
#define _AI_STDLIB_H
#ifdef __cplusplus
extern "C" {
#endif
#include <stddef.h>
void  *malloc(size_t n);
void  *calloc(size_t n, size_t sz);
void  *realloc(void *p, size_t n);
void   free(void *p);
/* ggml_aligned_malloc() 的 posix_memalign：sysroot malloc 天然 64 对齐，
   由 user/ggml_base_compat.c 复用 malloc 实现。 */
int    posix_memalign(void **out, size_t align, size_t size);
void   abort(void) __attribute__((noreturn));
void   exit(int status) __attribute__((noreturn));
void   _Exit(int status) __attribute__((noreturn));
int    atexit(void (*fn)(void));
int    atoi(const char *s);
long   atol(const char *s);
long   strtol(const char *s, char **end, int base);
unsigned long strtoul(const char *s, char **end, int base);
double strtod(const char *s, char **end);
void   qsort(void *base, size_t n, size_t sz,
             int (*cmp)(const void *, const void *));
void  *bsearch(const void *key, const void *base, size_t n, size_t sz,
               int (*cmp)(const void *, const void *));
char  *getenv(const char *name);
int    system(const char *cmd);
int    abs(int v);
long   labs(long v);
int    rand(void);
void   srand(unsigned seed);
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#ifdef __cplusplus
}
#endif
#endif
