#define _POSIX_C_SOURCE 200809L

#include "threadpool.h"

#include <pthread.h>
#include <stdio.h>
#include <time.h>

#define NUM_WORKERS    4
#define QUEUE_CAPACITY 8
#define NUM_TASKS      12

/* Simple task argument holding an input number and its result slot. */
typedef struct square_task {
    int number;
    int result;
} square_task_t;

/* Small mutex so lines printed by different workers never overlap. */
static pthread_mutex_t print_mutex = PTHREAD_MUTEX_INITIALIZER;

static void sleep_ms(long ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static void compute_square(void *arg)
{
    square_task_t *task = (square_task_t *)arg;

    /* Simulate a small amount of work so different workers pick up tasks. */
    sleep_ms(30);
    task->result = task->number * task->number;

    pthread_mutex_lock(&print_mutex);
    printf("Hello from worker (tid=%lu): square(%2d) = %3d\n",
           (unsigned long)pthread_self(), task->number, task->result);
    pthread_mutex_unlock(&print_mutex);
}

int main(void)
{
    square_task_t tasks[NUM_TASKS];
    threadpool_stats_t stats;
    int i;

    printf("=== Basic Thread Pool Demo ===\n");
    printf("Creating pool with %d workers and queue capacity %d...\n\n",
           NUM_WORKERS, QUEUE_CAPACITY);

    threadpool_t *pool = threadpool_create(NUM_WORKERS, QUEUE_CAPACITY);
    if (pool == NULL) {
        fprintf(stderr, "Failed to create thread pool.\n");
        return 1;
    }

    for (i = 0; i < NUM_TASKS; i++) {
        tasks[i].number = i + 1;
        tasks[i].result = 0;
        if (threadpool_submit(pool, compute_square, &tasks[i]) != 0) {
            fprintf(stderr, "Failed to submit task %d.\n", i + 1);
            threadpool_destroy(pool, 0);
            return 1;
        }
    }

    /* Wait until all 12 tasks finish before reading results and stats. */
    threadpool_wait(pool);

    if (threadpool_get_stats(pool, &stats) == 0) {
        printf("\nPool Stats After Completion:\n");
        printf("  Threads alive     : %d\n", stats.current_threads);
        printf("  Tasks submitted   : %llu\n", stats.tasks_submitted);
        printf("  Tasks completed   : %llu\n", stats.tasks_completed);
        printf("  Peak queue length : %d\n", stats.peak_queue_length);
    }

    printf("\nVerified results:\n  ");
    for (i = 0; i < NUM_TASKS; i++) {
        printf("%d^2=%d%s", tasks[i].number, tasks[i].result,
               (i + 1 < NUM_TASKS) ? ", " : "\n");
    }

    threadpool_destroy(pool, 1);
    printf("\nPool destroyed cleanly.\n");
    return 0;
}
