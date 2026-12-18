#ifndef _AI_SYS_TIME_H
#define _AI_SYS_TIME_H
#include <sys/types.h>
struct timeval { time_t tv_sec; int64_t tv_usec; };
struct timezone { int tz_minuteswest; int tz_dsttime; };
int gettimeofday(struct timeval *tv, void *tz);
#endif
