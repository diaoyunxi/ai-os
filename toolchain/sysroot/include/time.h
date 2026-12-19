#ifndef _AI_TIME_H
#define _AI_TIME_H
#ifdef __cplusplus
extern "C" {
#endif
#include <sys/types.h>
struct tm {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year,
        tm_wday, tm_yday, tm_isdst;
};
struct timespec { time_t tv_sec; long tv_nsec; };
clock_t clock(void);
time_t  time(time_t *t);
struct tm *gmtime(const time_t *t);
struct tm *localtime(const time_t *t);
char   *ctime(const time_t *t);
double  difftime(time_t a, time_t b);
int     clock_gettime(int clk, struct timespec *tp);
#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
#define CLOCKS_PER_SEC 1000000
#ifdef __cplusplus
}
#endif
#endif
