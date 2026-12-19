#ifndef _AI_WCHAR_H
#define _AI_WCHAR_H
#ifdef __cplusplus
extern "C" {
#endif
#include <stddef.h>
#include <stdarg.h>
int    wcslen(const wchar_t *s);
int    wprintf(const wchar_t *fmt, ...);
wchar_t *wcscpy(wchar_t *d, const wchar_t *s);
#define WEOF ((wchar_t)-1)
#ifdef __cplusplus
}
#endif
#endif
