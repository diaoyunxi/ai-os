#ifndef _AI_LOCALE_H
#define _AI_LOCALE_H
struct lconv { char *decimal_point; char *thousands_sep; };
char *setlocale(int category, const char *locale);
struct lconv *localeconv(void);
#define LC_ALL 0
#define LC_CTYPE 1
#define LC_NUMERIC 2
#define LC_TIME 3
#endif
