#define _POSIX_C_SOURCE 200809L

#include "threadpool.h"

#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static void sleep_ms(long ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

/* Shared counter protected by a mutex for verifying task execution counts. */
typedef struct counter_ctx {
    pthread_mutex_t lock;
    int count;
} counter_ctx_t;

static void counter_ctx_init(counter_ctx_t *ctx)
{
    assert(pthread_mutex_init(&ctx->lock, NULL) == 0);
    ctx->count = 0;
}

static void counter_ctx_destroy(counter_ctx_t *ctx)
{
    pthread_mutex_destroy(&ctx->lock);
}

static void increment_task(void *arg)
{
    counter_ctx_t *ctx = (counter_ctx_t *)arg;
    pthread_mutex_lock(&ctx->lock);
    ctx->count++;
    pthread_mutex_unlock(&ctx->lock);
}

/* Per-task slot used to prove every single task ran exactly once. */
typedef struct exact_once_arg {
    int *seen_array;
    int index;
    counter_ctx_t *total;
} exact_once_arg_t;

static void exact_once_task(void *arg)
{
    exact_once_arg_t *a = (exact_once_arg_t *)arg;
    a->seen_array[a->index] += 1;
    increment_task(a->total);
}

static void slow_increment_task(void *arg)
{
    sleep_ms(40);
    increment_task(arg);
}

static void dummy_task(void *arg)
{
    (void)arg;
}

/* --- Test 1: Invalid inputs and NULL handling --- */
static void test_invalid_inputs(void)
{
    threadpool_stats_t stats;

    assert(threadpool_create(0, 8) == NULL);
    assert(threadpool_create(-3, 8) == NULL);
    assert(threadpool_create(4, 0) == NULL);
    assert(threadpool_create(4, -5) == NULL);

    assert(threadpool_create_dynamic(0, 4, 8) == NULL);
    assert(threadpool_create_dynamic(4, 2, 8) == NULL);
    assert(threadpool_create_dynamic(2, 4, 0) == NULL);

    assert(threadpool_submit(NULL, dummy_task, NULL) == -1);
    assert(threadpool_try_submit(NULL, dummy_task, NULL) == -1);
    assert(threadpool_get_stats(NULL, &stats) == -1);

    threadpool_wait(NULL);
    threadpool_destroy(NULL, 1);

    threadpool_t *pool = threadpool_create(2, 4);
    assert(pool != NULL);
    assert(threadpool_submit(pool, NULL, NULL) == -1);
    assert(threadpool_try_submit(pool, NULL, NULL) == -1);
    assert(threadpool_get_stats(pool, NULL) == -1);
    threadpool_destroy(pool, 1);

    printf("[PASS] test_invalid_inputs\n");
}

/* --- Test 2: Immediate destroy with zero tasks --- */
static void test_immediate_destroy(void)
{
    threadpool_t *p1 = threadpool_create(4, 8);
    assert(p1 != NULL);
    threadpool_destroy(p1, 1);

    threadpool_t *p2 = threadpool_create(4, 8);
    assert(p2 != NULL);
    threadpool_destroy(p2, 0);

    threadpool_t *p3 = threadpool_create_dynamic(2, 6, 8);
    assert(p3 != NULL);
    threadpool_destroy(p3, 1);

    printf("[PASS] test_immediate_destroy\n");
}

/* --- Test 3: 100,000 tasks all execute exactly once --- */
static void test_all_tasks_exactly_once(void)
{
    enum { N = 100000 };
    int *seen = (int *)calloc(N, sizeof(int));
    exact_once_arg_t *args = (exact_once_arg_t *)malloc(N * sizeof(exact_once_arg_t));
    assert(seen != NULL && args != NULL);

    counter_ctx_t ctx;
    counter_ctx_init(&ctx);

    threadpool_t *pool = threadpool_create(8, 256);
    assert(pool != NULL);

    for (int i = 0; i < N; i++) {
        args[i].seen_array = seen;
        args[i].index = i;
        args[i].total = &ctx;
        assert(threadpool_submit(pool, exact_once_task, &args[i]) == 0);
    }

    threadpool_wait(pool);
    assert(ctx.count == N);

    for (int i = 0; i < N; i++) {
        assert(seen[i] == 1);
    }

    threadpool_stats_t stats;
    assert(threadpool_get_stats(pool, &stats) == 0);
    assert(stats.tasks_submitted == N);
    assert(stats.tasks_completed == N);

    threadpool_destroy(pool, 1);
    counter_ctx_destroy(&ctx);
    free(args);
    free(seen);

    printf("[PASS] test_all_tasks_exactly_once (100,000 tasks)\n");
}

/* --- Test 4: 1 thread and many threads (16 threads) --- */
static void test_single_and_many_threads(void)
{
    counter_ctx_t ctx1;
    counter_ctx_init(&ctx1);
    threadpool_t *p1 = threadpool_create(1, 32);
    assert(p1 != NULL);
    for (int i = 0; i < 200; i++) {
        assert(threadpool_submit(p1, increment_task, &ctx1) == 0);
    }
    threadpool_wait(p1);
    assert(ctx1.count == 200);
    threadpool_destroy(p1, 1);
    counter_ctx_destroy(&ctx1);

    counter_ctx_t ctx2;
    counter_ctx_init(&ctx2);
    threadpool_t *p16 = threadpool_create(16, 64);
    assert(p16 != NULL);
    for (int i = 0; i < 2000; i++) {
        assert(threadpool_submit(p16, increment_task, &ctx2) == 0);
    }
    threadpool_wait(p16);
    assert(ctx2.count == 2000);
    threadpool_destroy(p16, 1);
    counter_ctx_destroy(&ctx2);

    printf("[PASS] test_single_and_many_threads\n");
}

/* --- Test 5: Queue capacity of 1 (heavy blocking + try_submit) --- */
static void test_queue_capacity_one(void)
{
    counter_ctx_t ctx;
    counter_ctx_init(&ctx);

    threadpool_t *pool = threadpool_create(4, 1);
    assert(pool != NULL);

    for (int i = 0; i < 500; i++) {
        assert(threadpool_submit(pool, increment_task, &ctx) == 0);
    }
    threadpool_wait(pool);
    assert(ctx.count == 500);

    /* Now block the single worker and verify try_submit returns -1 when full. */
    threadpool_destroy(pool, 1);
    counter_ctx_destroy(&ctx);

    counter_ctx_t ctx2;
    counter_ctx_init(&ctx2);
    threadpool_t *p1 = threadpool_create(1, 1);
    assert(p1 != NULL);
    assert(threadpool_submit(p1, slow_increment_task, &ctx2) == 0);
    sleep_ms(10); /* Worker picks up task 1; queue is now empty. */
    assert(threadpool_try_submit(p1, slow_increment_task, &ctx2) == 0); /* Fills queue (1/1). */
    assert(threadpool_try_submit(p1, slow_increment_task, &ctx2) == -1); /* Queue full! */
    threadpool_wait(p1);
    assert(ctx2.count == 2);

    threadpool_destroy(p1, 1);
    counter_ctx_destroy(&ctx2);

    printf("[PASS] test_queue_capacity_one\n");
}

/* --- Test 6: Submit after shutdown starts fails cleanly --- */
typedef struct shutdown_submit_ctx {
    threadpool_t *pool;
    int submit_result;
    int try_submit_result;
} shutdown_submit_ctx_t;

static void *blocked_submitter_fn(void *arg)
{
    shutdown_submit_ctx_t *s = (shutdown_submit_ctx_t *)arg;
    /* Blocks because queue capacity is 1 and already full. */
    s->submit_result = threadpool_submit(s->pool, dummy_task, NULL);
    s->try_submit_result = threadpool_try_submit(s->pool, dummy_task, NULL);
    return NULL;
}

static void slow_sleep_only(void *arg)
{
    (void)arg;
    sleep_ms(80);
}

static void test_submit_after_shutdown(void)
{
    threadpool_t *pool = threadpool_create(1, 1);
    assert(pool != NULL);

    /* Occupy the 1 worker and fill the 1-slot queue. */
    assert(threadpool_submit(pool, slow_sleep_only, NULL) == 0);
    sleep_ms(15);
    assert(threadpool_submit(pool, slow_sleep_only, NULL) == 0);

    shutdown_submit_ctx_t sctx = { pool, 99, 99 };
    pthread_t helper;
    assert(pthread_create(&helper, NULL, blocked_submitter_fn, &sctx) == 0);

    /* Let helper block inside threadpool_submit on not_full, then shut down. */
    sleep_ms(20);
    threadpool_destroy(pool, 0);

    pthread_join(helper, NULL);
    assert(sctx.submit_result == -1);
    assert(sctx.try_submit_result == -1);

    printf("[PASS] test_submit_after_shutdown\n");
}

/* --- Test 7: destroy with finish_pending=1 and finish_pending=0 --- */
static void test_destroy_modes(void)
{
    /* Mode 1: finish_pending = 1 runs all queued tasks. */
    counter_ctx_t c1;
    counter_ctx_init(&c1);
    threadpool_t *p1 = threadpool_create(1, 16);
    assert(p1 != NULL);
    for (int i = 0; i < 8; i++) {
        assert(threadpool_submit(p1, slow_increment_task, &c1) == 0);
    }
    threadpool_destroy(p1, 1);
    assert(c1.count == 8);
    counter_ctx_destroy(&c1);

    /* Mode 0: finish_pending = 0 drops queued tasks, finishes running one. */
    counter_ctx_t c0;
    counter_ctx_init(&c0);
    threadpool_t *p0 = threadpool_create(1, 16);
    assert(p0 != NULL);
    for (int i = 0; i < 8; i++) {
        assert(threadpool_submit(p0, slow_increment_task, &c0) == 0);
    }
    sleep_ms(10); /* Worker starts task 1 while tasks 2..8 sit in queue. */
    threadpool_destroy(p0, 0);
    assert(c0.count >= 1 && c0.count < 8);
    counter_ctx_destroy(&c0);

    printf("[PASS] test_destroy_modes (finish_pending=1 and 0)\n");
}

/* --- Test 8: Tasks that submit more tasks --- */
typedef struct nested_ctx {
    threadpool_t *pool;
    counter_ctx_t *counter;
    int children;
} nested_ctx_t;

static void parent_task(void *arg)
{
    nested_ctx_t *n = (nested_ctx_t *)arg;
    increment_task(n->counter);
    for (int i = 0; i < n->children; i++) {
        assert(threadpool_submit(n->pool, increment_task, n->counter) == 0);
    }
}

static void test_nested_submissions(void)
{
    counter_ctx_t ctx;
    counter_ctx_init(&ctx);

    threadpool_t *pool = threadpool_create(4, 128);
    assert(pool != NULL);

    nested_ctx_t nctx = { pool, &ctx, 5 };
    for (int i = 0; i < 10; i++) {
        assert(threadpool_submit(pool, parent_task, &nctx) == 0);
    }

    threadpool_wait(pool);
    /* 10 parent tasks + 10 * 5 child tasks = 60 total executions. */
    assert(ctx.count == 60);

    threadpool_destroy(pool, 1);
    counter_ctx_destroy(&ctx);

    printf("[PASS] test_nested_submissions\n");
}

/* --- Test 9: threadpool_wait called multiple times --- */
static void test_multiple_waits(void)
{
    counter_ctx_t ctx;
    counter_ctx_init(&ctx);

    threadpool_t *pool = threadpool_create(4, 32);
    assert(pool != NULL);

    /* Wait when empty should return immediately. */
    threadpool_wait(pool);
    assert(ctx.count == 0);

    for (int i = 0; i < 15; i++) {
        assert(threadpool_submit(pool, increment_task, &ctx) == 0);
    }
    threadpool_wait(pool);
    assert(ctx.count == 15);

    for (int i = 0; i < 25; i++) {
        assert(threadpool_submit(pool, increment_task, &ctx) == 0);
    }
    threadpool_wait(pool);
    threadpool_wait(pool);
    assert(ctx.count == 40);

    threadpool_destroy(pool, 1);
    counter_ctx_destroy(&ctx);

    printf("[PASS] test_multiple_waits\n");
}

/* --- Test 10: Dynamic resizing grows and shrinks --- */
static void work_80ms(void *arg)
{
    sleep_ms(80);
    increment_task(arg);
}

static void test_dynamic_resizing(void)
{
    counter_ctx_t ctx;
    counter_ctx_init(&ctx);

    threadpool_t *pool = threadpool_create_dynamic(2, 6, 64);
    assert(pool != NULL);

    threadpool_stats_t stats;
    assert(threadpool_get_stats(pool, &stats) == 0);
    assert(stats.current_threads == 2);

    /* Submit 30 tasks taking 80 ms each so the queue builds up. */
    for (int i = 0; i < 30; i++) {
        assert(threadpool_submit(pool, work_80ms, &ctx) == 0);
    }

    int saw_growth = 0;
    for (int t = 0; t < 20; t++) {
        sleep_ms(50);
        assert(threadpool_get_stats(pool, &stats) == 0);
        if (stats.current_threads > 2) {
            saw_growth = 1;
            break;
        }
    }
    assert(saw_growth == 1);

    threadpool_wait(pool);
    assert(ctx.count == 30);

    /* Wait for idle shrink back down to min_threads (2). */
    int shrunk_to_min = 0;
    for (int t = 0; t < 30; t++) {
        sleep_ms(100);
        assert(threadpool_get_stats(pool, &stats) == 0);
        if (stats.current_threads == 2) {
            shrunk_to_min = 1;
            break;
        }
    }
    assert(shrunk_to_min == 1);
    assert(stats.tasks_submitted == 30);
    assert(stats.tasks_completed == 30);
    assert(stats.peak_queue_length > 0);

    threadpool_destroy(pool, 1);
    counter_ctx_destroy(&ctx);

    printf("[PASS] test_dynamic_resizing (grew >2 and shrank back to 2)\n");
}

int main(void)
{
    printf("=== Running Thread Pool Unit & Edge-Case Tests ===\n");
    test_invalid_inputs();
    test_immediate_destroy();
    test_all_tasks_exactly_once();
    test_single_and_many_threads();
    test_queue_capacity_one();
    test_submit_after_shutdown();
    test_destroy_modes();
    test_nested_submissions();
    test_multiple_waits();
    test_dynamic_resizing();
    printf("\nAll 10 test suites PASSED!\n");
    return 0;
}
