#define _POSIX_C_SOURCE 200809L

#include "threadpool.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* Shutdown modes stored in pool->shutdown. */
#define SHUTDOWN_NONE      0
#define SHUTDOWN_GRACEFUL  1
#define SHUTDOWN_IMMEDIATE 2

/* Lifecycle states for each worker slot in pool->slots. */
#define SLOT_EMPTY   0
#define SLOT_RUNNING 1
#define SLOT_EXITED  2
#define SLOT_JOINING 3

/* Manager tuning constants (plain and easy to explain). */
#define MANAGER_INTERVAL_MS   100 /* Check queue and idle status every 100 ms */
#define SCALE_UP_THRESHOLD    2   /* Grow if >= 2 tasks wait & all busy       */
#define IDLE_TICKS_TO_SHRINK  5   /* Shrink after ~500 ms of empty queue      */

/* One queued task: a function pointer and its argument. */
typedef struct task {
    void (*function)(void *);
    void *arg;
} task_t;

/* One slot that can hold a worker thread. */
typedef struct worker_slot {
    pthread_t thread;
    int state;               /* SLOT_EMPTY, SLOT_RUNNING, SLOT_EXITED, SLOT_JOINING */
    threadpool_t *pool;      /* Back-pointer so the worker knows its parent pool     */
} worker_slot_t;

struct threadpool {
    /*
     * ONE mutex protects ALL shared state below: the circular task queue,
     * worker counts, shutdown flags, and live statistics. Using a single
     * mutex guarantees there is never a lock-ordering deadlock.
     */
    pthread_mutex_t mutex;

    /*
     * Three core condition variables for the producer-consumer pattern:
     *  - not_empty: workers sleep here when queue_count == 0
     *  - not_full:  submitters sleep here when queue_count == queue_capacity
     *  - all_done:  threadpool_wait() sleeps here until queue & active == 0
     * Plus manager_cond so shutdown wakes the manager thread immediately.
     */
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
    pthread_cond_t all_done;
    pthread_cond_t manager_cond;

    /* Bounded circular buffer holding pending tasks. */
    task_t *queue;
    int queue_capacity;
    int queue_head;
    int queue_tail;
    int queue_count;

    /* Worker threads and dynamic resizing configuration. */
    worker_slot_t *slots;
    int min_threads;
    int max_threads;
    int current_threads;
    int active_workers;
    int shrink_count;        /* Number of idle workers asked to exit */
    int is_dynamic;
    pthread_t manager_thread;
    int manager_started;

    /* Shutdown state and blocked submitter tracking. */
    int shutdown;
    int waiting_submitters;

    /* Live statistics. */
    unsigned long long tasks_submitted;
    unsigned long long tasks_completed;
    int peak_queue_length;
};

static void *worker_loop(void *arg);
static void *manager_loop(void *arg);

/*
 * Initialize mutex and all four condition variables.
 * Cleans up partially initialized objects if any call fails.
 */
static int init_sync_primitives(threadpool_t *pool)
{
    if (pthread_mutex_init(&pool->mutex, NULL) != 0) {
        return -1;
    }
    if (pthread_cond_init(&pool->not_empty, NULL) != 0) {
        pthread_mutex_destroy(&pool->mutex);
        return -1;
    }
    if (pthread_cond_init(&pool->not_full, NULL) != 0) {
        pthread_cond_destroy(&pool->not_empty);
        pthread_mutex_destroy(&pool->mutex);
        return -1;
    }
    if (pthread_cond_init(&pool->all_done, NULL) != 0) {
        pthread_cond_destroy(&pool->not_full);
        pthread_cond_destroy(&pool->not_empty);
        pthread_mutex_destroy(&pool->mutex);
        return -1;
    }
    if (pthread_cond_init(&pool->manager_cond, NULL) != 0) {
        pthread_cond_destroy(&pool->all_done);
        pthread_cond_destroy(&pool->not_full);
        pthread_cond_destroy(&pool->not_empty);
        pthread_mutex_destroy(&pool->mutex);
        return -1;
    }
    return 0;
}

static void destroy_sync_primitives(threadpool_t *pool)
{
    pthread_cond_destroy(&pool->manager_cond);
    pthread_cond_destroy(&pool->all_done);
    pthread_cond_destroy(&pool->not_full);
    pthread_cond_destroy(&pool->not_empty);
    pthread_mutex_destroy(&pool->mutex);
}

/*
 * Push one task into the circular queue.
 * Caller MUST hold pool->mutex and ensure queue_count < queue_capacity.
 */
static void enqueue_task(threadpool_t *pool, void (*function)(void *), void *arg)
{
    pool->queue[pool->queue_tail].function = function;
    pool->queue[pool->queue_tail].arg = arg;
    pool->queue_tail = (pool->queue_tail + 1) % pool->queue_capacity;
    pool->queue_count++;

    pool->tasks_submitted++;
    if (pool->queue_count > pool->peak_queue_length) {
        pool->peak_queue_length = pool->queue_count;
    }

    /* Wake one sleeping worker because a task is now available. */
    pthread_cond_signal(&pool->not_empty);
}

/*
 * Start a new worker thread in the given empty slot.
 * Caller MUST hold pool->mutex.
 */
static int spawn_worker_in_slot(threadpool_t *pool, int slot_index)
{
    worker_slot_t *slot = &pool->slots[slot_index];
    slot->pool = pool;
    slot->state = SLOT_RUNNING;

    if (pthread_create(&slot->thread, NULL, worker_loop, slot) != 0) {
        slot->state = SLOT_EMPTY;
        return -1;
    }
    pool->current_threads++;
    return 0;
}

/*
 * Join any worker threads that exited during dynamic scale-down.
 * Caller MUST hold pool->mutex. We unlock while calling pthread_join()
 * so we never hold the pool lock while waiting on another thread.
 */
static void reap_exited_workers(threadpool_t *pool)
{
    int i;
    for (i = 0; i < pool->max_threads; i++) {
        if (pool->slots[i].state == SLOT_EXITED) {
            pthread_t thread_to_join = pool->slots[i].thread;
            pool->slots[i].state = SLOT_JOINING;

            pthread_mutex_unlock(&pool->mutex);
            pthread_join(thread_to_join, NULL);
            pthread_mutex_lock(&pool->mutex);

            pool->slots[i].state = SLOT_EMPTY;
        }
    }
}

/*
 * Worker thread main function: wait for a task, run it without holding the
 * mutex, update counters, and repeat until shutdown or dynamic shrink.
 */
static void *worker_loop(void *arg)
{
    worker_slot_t *slot = (worker_slot_t *)arg;
    threadpool_t *pool = slot->pool;

    pthread_mutex_lock(&pool->mutex);

    while (1) {
        /*
         * Always use a while-loop around pthread_cond_wait() to guard against
         * spurious wakeups and another worker taking the task first.
         */
        while (pool->queue_count == 0 &&
               pool->shutdown == SHUTDOWN_NONE &&
               pool->shrink_count == 0) {
            pthread_cond_wait(&pool->not_empty, &pool->mutex);
        }

        /* Immediate shutdown drops queued tasks; exit right away. */
        if (pool->shutdown == SHUTDOWN_IMMEDIATE) {
            break;
        }

        /* Graceful shutdown exits once the queue has been completely drained. */
        if (pool->shutdown == SHUTDOWN_GRACEFUL && pool->queue_count == 0) {
            break;
        }

        /*
         * Dynamic shrink: exit only when the queue is empty so no queued task
         * is ever abandoned or delayed by shrinking too aggressively.
         */
        if (pool->shrink_count > 0 && pool->queue_count == 0) {
            pool->shrink_count--;
            break;
        }

        /* Pop the next task from the circular buffer. */
        task_t task = pool->queue[pool->queue_head];
        pool->queue_head = (pool->queue_head + 1) % pool->queue_capacity;
        pool->queue_count--;
        pool->active_workers++;

        /* Wake one producer that might be waiting for queue space. */
        pthread_cond_signal(&pool->not_full);

        /*
         * Unlock BEFORE running the task so multiple workers execute in
         * parallel and tasks can even submit new tasks to the same pool.
         */
        pthread_mutex_unlock(&pool->mutex);

        task.function(task.arg);

        pthread_mutex_lock(&pool->mutex);
        pool->active_workers--;
        pool->tasks_completed++;

        /* If nothing is queued and no worker is busy, wake threadpool_wait(). */
        if (pool->queue_count == 0 && pool->active_workers == 0) {
            pthread_cond_broadcast(&pool->all_done);
        }
    }

    /* Clean exit: update thread count and mark slot ready to be joined. */
    pool->current_threads--;
    slot->state = SLOT_EXITED;

    if (pool->queue_count == 0 && pool->active_workers == 0) {
        pthread_cond_broadcast(&pool->all_done);
    }

    pthread_mutex_unlock(&pool->mutex);
    return NULL;
}

/* Compute an absolute CLOCK_REALTIME deadline offset_ms in the future. */
static struct timespec deadline_after_ms(long offset_ms)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += offset_ms / 1000;
    ts.tv_nsec += (offset_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    return ts;
}

/*
 * Manager thread for dynamic pools: wakes every ~100 ms (or immediately on
 * shutdown), reaps exited workers, grows on backlog, and shrinks when idle.
 */
static void *manager_loop(void *arg)
{
    threadpool_t *pool = (threadpool_t *)arg;
    int idle_ticks = 0;

    pthread_mutex_lock(&pool->mutex);

    while (pool->shutdown == SHUTDOWN_NONE) {
        struct timespec ts = deadline_after_ms(MANAGER_INTERVAL_MS);
        int rc = 0;

        /* Wait until ~100 ms pass OR shutdown wakes manager_cond early. */
        while (pool->shutdown == SHUTDOWN_NONE && rc != ETIMEDOUT) {
            rc = pthread_cond_timedwait(&pool->manager_cond, &pool->mutex, &ts);
        }

        reap_exited_workers(pool);

        if (pool->shutdown != SHUTDOWN_NONE) {
            break;
        }

        /* Scale UP: queue has pending work and all current workers are busy. */
        if (pool->queue_count >= SCALE_UP_THRESHOLD &&
            pool->active_workers == pool->current_threads &&
            pool->current_threads < pool->max_threads) {
            int i;
            idle_ticks = 0;
            for (i = 0; i < pool->max_threads; i++) {
                if (pool->slots[i].state == SLOT_EMPTY) {
                    spawn_worker_in_slot(pool, i);
                    break;
                }
            }
        } else if (pool->queue_count == 0 &&
                   pool->current_threads - pool->shrink_count > pool->min_threads &&
                   pool->active_workers < pool->current_threads) {
            /* Scale DOWN: queue is empty and at least one worker is idle. */
            idle_ticks++;
            if (idle_ticks >= IDLE_TICKS_TO_SHRINK) {
                pool->shrink_count++;
                pthread_cond_signal(&pool->not_empty);
                /* Shrink one worker per ~200 ms once the idle window is met. */
                idle_ticks = IDLE_TICKS_TO_SHRINK - 2;
            }
        } else {
            idle_ticks = 0;
        }
    }

    pthread_mutex_unlock(&pool->mutex);
    return NULL;
}

/* Shared helper used by both threadpool_create and threadpool_create_dynamic. */
static threadpool_t *create_pool_internal(int min_threads,
                                          int max_threads,
                                          int queue_capacity,
                                          int is_dynamic)
{
    threadpool_t *pool;
    int i;

    if (min_threads <= 0 || max_threads < min_threads || queue_capacity <= 0) {
        return NULL;
    }

    pool = (threadpool_t *)calloc(1, sizeof(threadpool_t));
    if (pool == NULL) {
        return NULL;
    }

    pool->queue = (task_t *)calloc((size_t)queue_capacity, sizeof(task_t));
    pool->slots = (worker_slot_t *)calloc((size_t)max_threads, sizeof(worker_slot_t));
    if (pool->queue == NULL || pool->slots == NULL) {
        free(pool->slots);
        free(pool->queue);
        free(pool);
        return NULL;
    }

    pool->queue_capacity = queue_capacity;
    pool->min_threads = min_threads;
    pool->max_threads = max_threads;
    pool->is_dynamic = is_dynamic;

    if (init_sync_primitives(pool) != 0) {
        free(pool->slots);
        free(pool->queue);
        free(pool);
        return NULL;
    }

    pthread_mutex_lock(&pool->mutex);
    for (i = 0; i < min_threads; i++) {
        if (spawn_worker_in_slot(pool, i) != 0) {
            pthread_mutex_unlock(&pool->mutex);
            threadpool_destroy(pool, 0);
            return NULL;
        }
    }
    if (is_dynamic) {
        if (pthread_create(&pool->manager_thread, NULL, manager_loop, pool) != 0) {
            pthread_mutex_unlock(&pool->mutex);
            threadpool_destroy(pool, 0);
            return NULL;
        }
        pool->manager_started = 1;
    }
    pthread_mutex_unlock(&pool->mutex);

    return pool;
}

threadpool_t *threadpool_create(int num_threads, int queue_capacity)
{
    return create_pool_internal(num_threads, num_threads, queue_capacity, 0);
}

threadpool_t *threadpool_create_dynamic(int min_threads,
                                        int max_threads,
                                        int queue_capacity)
{
    return create_pool_internal(min_threads, max_threads, queue_capacity, 1);
}

int threadpool_submit(threadpool_t *pool, void (*function)(void *), void *arg)
{
    if (pool == NULL || function == NULL) {
        return -1;
    }

    pthread_mutex_lock(&pool->mutex);

    /* Wait while the bounded queue is full and the pool is still running. */
    if (pool->shutdown == SHUTDOWN_NONE &&
        pool->queue_count == pool->queue_capacity) {
        pool->waiting_submitters++;
        while (pool->queue_count == pool->queue_capacity &&
               pool->shutdown == SHUTDOWN_NONE) {
            pthread_cond_wait(&pool->not_full, &pool->mutex);
        }
        pool->waiting_submitters--;
        if (pool->shutdown != SHUTDOWN_NONE && pool->waiting_submitters == 0) {
            pthread_cond_broadcast(&pool->all_done);
        }
    }

    if (pool->shutdown != SHUTDOWN_NONE) {
        pthread_mutex_unlock(&pool->mutex);
        return -1;
    }

    enqueue_task(pool, function, arg);
    pthread_mutex_unlock(&pool->mutex);
    return 0;
}

int threadpool_try_submit(threadpool_t *pool, void (*function)(void *), void *arg)
{
    if (pool == NULL || function == NULL) {
        return -1;
    }

    pthread_mutex_lock(&pool->mutex);

    if (pool->shutdown != SHUTDOWN_NONE ||
        pool->queue_count == pool->queue_capacity) {
        pthread_mutex_unlock(&pool->mutex);
        return -1;
    }

    enqueue_task(pool, function, arg);
    pthread_mutex_unlock(&pool->mutex);
    return 0;
}

void threadpool_wait(threadpool_t *pool)
{
    if (pool == NULL) {
        return;
    }

    pthread_mutex_lock(&pool->mutex);
    while ((pool->queue_count > 0 || pool->active_workers > 0) &&
           pool->shutdown != SHUTDOWN_IMMEDIATE) {
        pthread_cond_wait(&pool->all_done, &pool->mutex);
    }
    pthread_mutex_unlock(&pool->mutex);
}

int threadpool_get_stats(threadpool_t *pool, threadpool_stats_t *stats)
{
    if (pool == NULL || stats == NULL) {
        return -1;
    }

    pthread_mutex_lock(&pool->mutex);
    stats->current_threads = pool->current_threads;
    stats->busy_workers = pool->active_workers;
    stats->idle_workers = pool->current_threads - pool->active_workers;
    if (stats->idle_workers < 0) {
        stats->idle_workers = 0;
    }
    stats->queue_length = pool->queue_count;
    stats->tasks_submitted = pool->tasks_submitted;
    stats->tasks_completed = pool->tasks_completed;
    stats->peak_queue_length = pool->peak_queue_length;
    pthread_mutex_unlock(&pool->mutex);

    return 0;
}

void threadpool_destroy(threadpool_t *pool, int finish_pending)
{
    int i;

    if (pool == NULL) {
        return;
    }

    pthread_mutex_lock(&pool->mutex);

    if (pool->shutdown != SHUTDOWN_NONE) {
        pthread_mutex_unlock(&pool->mutex);
        return;
    }

    if (finish_pending) {
        pool->shutdown = SHUTDOWN_GRACEFUL;
    } else {
        pool->shutdown = SHUTDOWN_IMMEDIATE;
        /* Drop any tasks still sitting in the queue. */
        pool->queue_head = 0;
        pool->queue_tail = 0;
        pool->queue_count = 0;
    }

    /* Wake every sleeping worker, blocked submitter, waiter, and manager. */
    pthread_cond_broadcast(&pool->not_empty);
    pthread_cond_broadcast(&pool->not_full);
    pthread_cond_broadcast(&pool->all_done);
    pthread_cond_broadcast(&pool->manager_cond);

    /* Ensure any submitters blocked on not_full finish before we free pool. */
    while (pool->waiting_submitters > 0) {
        pthread_cond_wait(&pool->all_done, &pool->mutex);
    }

    pthread_mutex_unlock(&pool->mutex);

    /* Join the manager thread first so no new workers can be spawned or reaped. */
    if (pool->manager_started) {
        pthread_join(pool->manager_thread, NULL);
    }

    /*
     * Join every worker slot that is still running or recently exited.
     * Read slot->state under pool->mutex so ThreadSanitizer sees proper
     * synchronization with workers setting slot->state = SLOT_EXITED.
     */
    for (i = 0; i < pool->max_threads; i++) {
        pthread_t thread_to_join;
        int need_join = 0;

        pthread_mutex_lock(&pool->mutex);
        if (pool->slots[i].state == SLOT_RUNNING ||
            pool->slots[i].state == SLOT_EXITED) {
            thread_to_join = pool->slots[i].thread;
            pool->slots[i].state = SLOT_JOINING;
            need_join = 1;
        }
        pthread_mutex_unlock(&pool->mutex);

        if (need_join) {
            pthread_join(thread_to_join, NULL);
            pthread_mutex_lock(&pool->mutex);
            pool->slots[i].state = SLOT_EMPTY;
            pthread_mutex_unlock(&pool->mutex);
        }
    }

    destroy_sync_primitives(pool);
    free(pool->slots);
    free(pool->queue);
    free(pool);
}
