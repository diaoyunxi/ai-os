/* ==========================================================================
 * P22 实机探针：真线程 + futex
 * 与宿主回归 tools/test_thread.c（内核状态机）互补，这里在 ring3 里用
 * sysroot 的 pthread / 原子内建 / AI_SYS_FUTEX 跑一遍完整并发闭环：
 *   3 个真线程各自原子累加 1000 次 -> 共享计数器 3000
 *   主线程 futex_wait 睡在 g_flag 上，由工作线程写回 + futex_wake 唤醒
 *   pthread_cond_wait 等 3 个线程完成 -> pthread_join 收返回值
 * 同一份源码由 ci-cross-check.sh 编进 gguf_infer.elf 目标 ABI。
 * ========================================================================== */
#include <stdio.h>
#include <stdint.h>
#include <pthread.h>
#include <ai/syscall.h>

#define P22_NTHREAD 3
#define P22_ITER    1000

static pthread_mutex_t g_mu;
static pthread_cond_t  g_cv;
static pthread_t       g_tids[P22_NTHREAD];
static volatile int    g_counter;
static volatile int    g_flag;
static int             g_done;
static int             g_waits;

static void *worker(void *arg)
{
    long id = (long)arg;
    printf("P22 thread: worker %ld running tid=%lu\n",
           id, (unsigned long)pthread_self());
    for (int i = 0; i < P22_ITER; ++i)
        __atomic_fetch_add(&g_counter, 1, __ATOMIC_SEQ_CST);
    if (id == 0) {
        __atomic_store_n(&g_flag, 1, __ATOMIC_RELEASE);
        ai_syscall4(AI_SYS_FUTEX, (uint64_t)(uintptr_t)&g_flag,
                    AI_FUTEX_WAKE, 0, AI_FUTEX_WAKE_ALL);
    }
    pthread_mutex_lock(&g_mu);
    ++g_done;
    pthread_cond_signal(&g_cv);
    pthread_mutex_unlock(&g_mu);
    return (void *)(uintptr_t)(id + 1);
}

int ai_thread_run(void)
{
    pthread_mutex_init(&g_mu, 0);
    pthread_cond_init(&g_cv, 0);
    printf("P22 threads: spawning 3 real threads\n");
    for (long i = 0; i < P22_NTHREAD; ++i) {
        int rc = pthread_create(&g_tids[i], 0, worker, (void *)i);
        if (rc) { printf("P22 threads: create failed rc=%d\n", rc); return 1; }
        printf("P22 threads: created tid=%lu\n", (unsigned long)g_tids[i]);
    }

    /* 裸 futex：主线程睡在 g_flag 上，工作线程写回后唤醒，不靠自旋 */
    while (!__atomic_load_n(&g_flag, __ATOMIC_ACQUIRE)) {
        uint64_t r = ai_syscall4(AI_SYS_FUTEX, (uint64_t)(uintptr_t)&g_flag,
                                 AI_FUTEX_WAIT, 0, 0);
        if (r == (uint64_t)-1) { printf("P22 futex: wait error\n"); return 1; }
        ++g_waits;
        if (g_waits > 1000) break;
    }
    printf("P22 futex: raw wait/wake PASS (waits=%d, flag=%d)\n",
           g_waits, (int)g_flag);

    pthread_mutex_lock(&g_mu);
    while (g_done < P22_NTHREAD) pthread_cond_wait(&g_cv, &g_mu);
    pthread_mutex_unlock(&g_mu);

    int joins = 0;
    for (int i = 0; i < P22_NTHREAD; ++i) {
        void *ret = 0;
        if (pthread_join(g_tids[i], &ret) == 0 && ret) ++joins;
    }
    int ok = (g_counter == P22_NTHREAD * P22_ITER) &&
             (g_done == P22_NTHREAD) && (joins == P22_NTHREAD) &&
             (g_waits > 0) && (g_flag == 1);
    printf("P22 threads: counter=%d done=%d joins=%d self=%lu\n",
           (int)g_counter, g_done, joins, (unsigned long)pthread_self());
    printf("AI OS threads+futex: %s (3 threads, 3000 increments, cond wait + join)\n",
           ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
