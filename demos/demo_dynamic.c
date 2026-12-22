#define _POSIX_C_SOURCE 200809L

#include "threadpool.h"

#include <stdio.h>
#include <time.h>

#define MIN_THREADS    2
#define MAX_THREADS    8
#define QUEUE_CAPACITY 64
#define BURST_TASKS    50

static void sleep_ms(long ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static long elapsed_ms(const struct timespec *start)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (now.tv_sec - start->tv_sec) * 1000L +
           (now.tv_nsec - start->tv_nsec) / 1000000L;
}

static void simulated_work(void *arg)
{
    (void)arg;
    sleep_ms(120);
}

static void print_stats_row(long ms, const threadpool_stats_t *s, const char *phase)
{
    printf("%7ld | %7d | %4d | %4d | %5d | %9llu | %9llu | %5d | %s\n",
           ms,
           s->current_threads,
           s->busy_workers,
           s->idle_workers,
           s->queue_length,
           s->tasks_submitted,
           s->tasks_completed,
           s->peak_queue_length,
           phase);
    fflush(stdout);
}

int main(void)
{
    struct timespec start;
    threadpool_stats_t stats;
    int i;
    int idle_samples = 0;

    printf("=== Dynamic Thread Pool Live Dashboard Demo ===\n");
    printf("Config: min_threads=%d, max_threads=%d, queue_capacity=%d\n\n",
           MIN_THREADS, MAX_THREADS, QUEUE_CAPACITY);

    threadpool_t *pool = threadpool_create_dynamic(MIN_THREADS, MAX_THREADS, QUEUE_CAPACITY);
    if (pool == NULL) {
        fprintf(stderr, "Failed to create dynamic thread pool.\n");
        return 1;
    }

    clock_gettime(CLOCK_MONOTONIC, &start);

    printf("Time(ms)| Threads | Busy | Idle | Queue | Submitted | Completed | PeakQ | Phase\n");
    printf("--------+---------+------+------+-------+-----------+-----------+-------+----------------\n");

    /* Phase 1: Observe pool at baseline min_threads before burst. */
    for (i = 0; i < 2; i++) {
        threadpool_get_stats(pool, &stats);
        print_stats_row(elapsed_ms(&start), &stats, "Idle baseline");
        sleep_ms(200);
    }

    /* Phase 2: Submit a sudden burst of 50 tasks. */
    for (i = 0; i < BURST_TASKS; i++) {
        if (threadpool_submit(pool, simulated_work, NULL) != 0) {
            fprintf(stderr, "Submit failed at task %d\n", i);
            threadpool_destroy(pool, 0);
            return 1;
        }
    }

    /* Phase 3: Poll every 200 ms as pool grows to max_threads and drains. */
    while (1) {
        const char *phase = "Processing burst";
        threadpool_get_stats(pool, &stats);

        if (stats.tasks_completed == BURST_TASKS && stats.queue_length == 0 && stats.busy_workers == 0) {
            if (stats.current_threads > MIN_THREADS) {
                phase = "Shrinking idle";
            } else {
                phase = "Back to min";
                idle_samples++;
            }
        } else if (stats.current_threads > MIN_THREADS && stats.queue_length > 0) {
            phase = "Growing/Busy";
        }

        print_stats_row(elapsed_ms(&start), &stats, phase);

        if (idle_samples >= 2) {
            break;
        }
        sleep_ms(200);
    }

    threadpool_wait(pool);
    threadpool_destroy(pool, 1);
    printf("\nDynamic pool finished all %d tasks, scaled up and back down cleanly.\n",
           BURST_TASKS);
    return 0;
}
