/*
 * gui_engine.c - Back end of the browser GUI (gui/).
 *
 * Owns one live thread pool built with the ThreadPool Library and lets the
 * GUI control it through a line-based protocol on stdin/stdout. Each command
 * gets exactly one JSON line in reply:
 *
 *   create fixed THREADS CAPACITY        create a fixed-size pool
 *   create dynamic MIN MAX CAPACITY      create a dynamically resizing pool
 *   submit COUNT MS cpu|io               producer thread submits COUNT tasks
 *                                        with threadpool_submit() (blocking)
 *   trysubmit COUNT MS cpu|io            submit with threadpool_try_submit()
 *                                        (non-blocking, reports rejections)
 *   stats                                live statistics snapshot
 *   destroy 1|0                          graceful (1) or immediate (0) shutdown
 *   quit
 *
 * Operating Systems project, Bahria University Islamabad
 */
#define _POSIX_C_SOURCE 200809L

#include "threadpool.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_PRODUCERS 64

/* Pool configuration and GUI-side counters. */
static threadpool_t *pool = NULL;
static int is_dynamic = 0, cfg_min = 0, cfg_max = 0, cfg_cap = 0;
static unsigned long long rejected = 0;   /* try_submit calls refused (queue full) */
static struct timespec created_at;

/* Producer threads used for blocking submissions, so the command loop
 * never blocks while the queue is full (back-pressure stays visible). */
typedef struct {
    pthread_t thread;
    int count;
    int ms;
    int cpu;
    int used;
    int done;     /* finished submitting; can be joined and reused */
} producer_t;

static producer_t producers[MAX_PRODUCERS];
static pthread_mutex_t prod_lock = PTHREAD_MUTEX_INITIALIZER;
static int producers_running = 0;          /* protected by prod_lock */
static atomic_int stop_producers = 0;      /* set before shutdown (atomic) */
static unsigned long long blocked_submits = 0; /* submits that had to wait */

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

/* ---- the two kinds of demo tasks; arg encodes duration and kind ---- */
static void io_task(void *arg)
{
    long ms = (long)(intptr_t)arg;
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);               /* blocking wait, like disk/network I/O */
}

static void cpu_task(void *arg)
{
    double end = now_ms() + (double)(intptr_t)arg;
    volatile unsigned long x = 0;
    while (now_ms() < end)              /* busy computation on a CPU core */
        x += 1;
    (void)x;
}

static void *producer_main(void *arg)
{
    producer_t *p = arg;
    void (*fn)(void *) = p->cpu ? cpu_task : io_task;
    for (int i = 0; i < p->count && !atomic_load(&stop_producers); i++) {
        threadpool_stats_t s;
        if (threadpool_get_stats(pool, &s) == 0 && s.queue_length >= cfg_cap) {
            pthread_mutex_lock(&prod_lock);
            blocked_submits++;
            pthread_mutex_unlock(&prod_lock);
        }
        if (threadpool_submit(pool, fn, (void *)(intptr_t)p->ms) != 0)
            break;                      /* pool is shutting down */
    }
    pthread_mutex_lock(&prod_lock);
    producers_running--;
    p->done = 1;
    pthread_mutex_unlock(&prod_lock);
    return NULL;
}

/* Stop and join every producer, so none can touch a destroyed pool. */
static void join_producers(void)
{
    atomic_store(&stop_producers, 1);
    for (int i = 0; i < MAX_PRODUCERS; i++) {
        if (producers[i].used) {
            pthread_join(producers[i].thread, NULL);
            producers[i].used = 0;
        }
    }
    atomic_store(&stop_producers, 0);
}

static void destroy_pool(int finish_pending)
{
    if (!pool)
        return;
    join_producers();
    threadpool_destroy(pool, finish_pending);
    pool = NULL;
}

static void reply_error(const char *msg)
{
    printf("{\"ok\": false, \"error\": \"%s\"}\n", msg);
}

static void reply_stats(void)
{
    if (!pool) {
        printf("{\"ok\": true, \"active\": false}\n");
        return;
    }
    threadpool_stats_t s;
    threadpool_get_stats(pool, &s);
    pthread_mutex_lock(&prod_lock);
    int running = producers_running;
    unsigned long long blocked = blocked_submits;
    pthread_mutex_unlock(&prod_lock);
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    double elapsed = (t.tv_sec - created_at.tv_sec) * 1000.0 + (t.tv_nsec - created_at.tv_nsec) / 1e6;
    printf("{\"ok\": true, \"active\": true, \"mode\": \"%s\", \"min_threads\": %d, \"max_threads\": %d, "
           "\"queue_capacity\": %d, \"current_threads\": %d, \"busy_workers\": %d, \"idle_workers\": %d, "
           "\"queue_length\": %d, \"tasks_submitted\": %llu, \"tasks_completed\": %llu, "
           "\"peak_queue_length\": %d, \"rejected\": %llu, \"blocked_submits\": %llu, "
           "\"producers_running\": %d, \"elapsed_ms\": %.0f}\n",
           is_dynamic ? "dynamic" : "fixed", cfg_min, cfg_max, cfg_cap, s.current_threads,
           s.busy_workers, s.idle_workers, s.queue_length, s.tasks_submitted, s.tasks_completed,
           s.peak_queue_length, rejected, blocked, running, elapsed);
}

static int clamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

int main(void)
{
    char line[256];
    setvbuf(stdout, NULL, _IOLBF, 0);

    while (fgets(line, sizeof line, stdin)) {
        char cmd[32] = "", a[32] = "";
        int x = 0, y = 0, z = 0;
        int n = sscanf(line, "%31s %31s %d %d %d", cmd, a, &x, &y, &z);
        if (n < 1)
            continue;

        if (strcmp(cmd, "quit") == 0) {
            break;
        } else if (strcmp(cmd, "stats") == 0) {
            reply_stats();
        } else if (strcmp(cmd, "create") == 0) {
            destroy_pool(0);
            rejected = 0;
            blocked_submits = 0;
            if (strcmp(a, "fixed") == 0 && n >= 4) {
                x = clamp(x, 1, 64);
                y = clamp(y, 1, 100000);
                pool = threadpool_create(x, y);
                is_dynamic = 0; cfg_min = cfg_max = x; cfg_cap = y;
            } else if (strcmp(a, "dynamic") == 0 && n >= 5) {
                x = clamp(x, 1, 64);
                y = clamp(y, x, 64);
                z = clamp(z, 1, 100000);
                pool = threadpool_create_dynamic(x, y, z);
                is_dynamic = 1; cfg_min = x; cfg_max = y; cfg_cap = z;
            }
            if (!pool) {
                reply_error("could not create pool");
                continue;
            }
            clock_gettime(CLOCK_MONOTONIC, &created_at);
            reply_stats();
        } else if (strcmp(cmd, "submit") == 0 || strcmp(cmd, "trysubmit") == 0) {
            if (!pool) {
                reply_error("create a pool first");
                continue;
            }
            /* "submit COUNT MS KIND": parse again with the right layout */
            char kind[16] = "io";
            int count = 0, ms = 0;
            sscanf(line, "%*s %d %d %15s", &count, &ms, kind);
            count = clamp(count, 1, 100000);
            ms = clamp(ms, 0, 5000);
            int cpu = strcmp(kind, "cpu") == 0;

            if (strcmp(cmd, "trysubmit") == 0) {
                int accepted = 0;
                for (int i = 0; i < count; i++) {
                    if (threadpool_try_submit(pool, cpu ? cpu_task : io_task, (void *)(intptr_t)ms) == 0)
                        accepted++;
                    else
                        rejected++;
                }
                printf("{\"ok\": true, \"accepted\": %d, \"rejected_now\": %d}\n", accepted, count - accepted);
                continue;
            }

            /* Find a free slot, joining (and reusing) a finished producer. */
            int slot = -1;
            for (int i = 0; i < MAX_PRODUCERS && slot < 0; i++) {
                pthread_mutex_lock(&prod_lock);
                int used = producers[i].used, done = producers[i].done;
                pthread_mutex_unlock(&prod_lock);
                if (!used) {
                    slot = i;
                } else if (done) {
                    pthread_join(producers[i].thread, NULL);
                    producers[i].used = 0;
                    slot = i;
                }
            }
            pthread_mutex_lock(&prod_lock);
            if (slot >= 0) {
                producer_t *p = &producers[slot];
                p->count = count; p->ms = ms; p->cpu = cpu; p->used = 1; p->done = 0;
                producers_running++;
                if (pthread_create(&p->thread, NULL, producer_main, p) != 0) {
                    p->used = 0;
                    producers_running--;
                    slot = -1;
                }
            }
            pthread_mutex_unlock(&prod_lock);
            if (slot < 0)
                reply_error("too many producers running");
            else
                printf("{\"ok\": true, \"queued_by_producer\": %d}\n", count);
        } else if (strcmp(cmd, "destroy") == 0) {
            int finish = (n >= 2 && strcmp(a, "0") == 0) ? 0 : 1;
            destroy_pool(finish);
            printf("{\"ok\": true, \"active\": false, \"destroyed\": \"%s\"}\n", finish ? "graceful" : "immediate");
        } else {
            reply_error("unknown command");
        }
    }
    destroy_pool(0);
    return 0;
}
