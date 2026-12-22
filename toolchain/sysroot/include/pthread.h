#ifndef _AI_PTHREAD_H
#define _AI_PTHREAD_H
#ifdef __cplusplus
extern "C" {
#endif
#include <sys/types.h>
#include <stddef.h>
typedef unsigned long pthread_t;
/* P22：futex 字在用户态，内核按 (uaddr, cr3) 维护等待队列 */
typedef struct { volatile int word; } pthread_mutex_t;
typedef struct { volatile int seq; volatile int waiters; } pthread_cond_t;
typedef struct { volatile int done; } pthread_once_t;
typedef struct { int unused; } pthread_mutexattr_t;
typedef struct { int unused; } pthread_condattr_t;
typedef struct { int unused; } pthread_attr_t;
int pthread_create(pthread_t *t, const void *attr, void *(*fn)(void *), void *arg);
int pthread_join(pthread_t t, void **ret);
pthread_t pthread_self(void);
int pthread_mutex_init(pthread_mutex_t *m, const void *a);
int pthread_mutex_lock(pthread_mutex_t *m);
int pthread_mutex_unlock(pthread_mutex_t *m);
int pthread_mutex_destroy(pthread_mutex_t *m);
int pthread_cond_init(pthread_cond_t *c, const void *a);
int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m);
int pthread_cond_signal(pthread_cond_t *c);
int pthread_cond_broadcast(pthread_cond_t *c);
int pthread_cond_destroy(pthread_cond_t *c);
int pthread_once(pthread_once_t *o, void (*fn)(void));
struct sched_param;
int pthread_setschedparam(pthread_t t, int policy, const struct sched_param *p);
int pthread_getaffinity_np(pthread_t t, size_t sz, void *mask);
int pthread_setaffinity_np(pthread_t t, size_t sz, const void *mask);
int sched_setaffinity(int pid, size_t sz, const void *mask);
int sched_getaffinity(int pid, size_t sz, void *mask);
#ifdef __cplusplus
}
#endif
#endif
