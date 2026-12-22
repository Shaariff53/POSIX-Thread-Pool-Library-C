#ifndef THREADPOOL_H
#define THREADPOOL_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Opaque thread pool handle.
 * Users interact with the pool only through the functions below so that
 * internal locks, queues, and worker state stay safely encapsulated.
 */
typedef struct threadpool threadpool_t;

/**
 * Snapshot of live thread pool metrics (used by demo_dynamic and monitoring).
 */
typedef struct threadpool_stats {
    int current_threads;                /* Current number of live worker threads */
    int busy_workers;                   /* Workers currently executing a task    */
    int idle_workers;                   /* Workers currently waiting for work    */
    int queue_length;                   /* Number of tasks waiting in the queue  */
    unsigned long long tasks_submitted; /* Total tasks accepted since creation   */
    unsigned long long tasks_completed; /* Total tasks finished since creation   */
    int peak_queue_length;              /* Highest queue length observed so far  */
} threadpool_stats_t;

/**
 * Create a fixed-size thread pool.
 *
 * @param num_threads    Number of worker threads to create (must be > 0).
 * @param queue_capacity Maximum number of queued tasks (must be > 0).
 * @return Pointer to the new thread pool, or NULL on invalid input / error.
 */
threadpool_t *threadpool_create(int num_threads, int queue_capacity);

/**
 * Create a dynamically resized thread pool.
 *
 * Starts with min_threads workers and spawns a lightweight manager thread that
 * adds workers (up to max_threads) when the queue builds up and removes idle
 * workers (down to min_threads) when the queue stays empty.
 *
 * @param min_threads    Minimum worker threads to keep alive (must be > 0).
 * @param max_threads    Maximum worker threads allowed (>= min_threads).
 * @param queue_capacity Maximum number of queued tasks (must be > 0).
 * @return Pointer to the new thread pool, or NULL on invalid input / error.
 */
threadpool_t *threadpool_create_dynamic(int min_threads,
                                        int max_threads,
                                        int queue_capacity);

/**
 * Submit a task to the thread pool (blocking if the queue is full).
 *
 * @param pool     Valid thread pool pointer.
 * @param function Function pointer to execute.
 * @param arg      Argument passed to function (may be NULL).
 * @return 0 on success, -1 if arguments are invalid or pool is shutting down.
 */
int threadpool_submit(threadpool_t *pool, void (*function)(void *), void *arg);

/**
 * Try to submit a task without blocking.
 *
 * @param pool     Valid thread pool pointer.
 * @param function Function pointer to execute.
 * @param arg      Argument passed to function (may be NULL).
 * @return 0 on success, -1 if the queue is full, pool is shutting down, or
 *         arguments are invalid.
 */
int threadpool_try_submit(threadpool_t *pool, void (*function)(void *), void *arg);

/**
 * Block until all currently queued and running tasks have finished.
 * Safe to call multiple times or when the pool is already idle.
 *
 * @param pool Valid thread pool pointer (no-op if NULL).
 */
void threadpool_wait(threadpool_t *pool);

/**
 * Read a thread-safe snapshot of current pool statistics.
 *
 * @param pool  Valid thread pool pointer.
 * @param stats Output struct filled with current metrics.
 * @return 0 on success, -1 if pool or stats is NULL.
 */
int threadpool_get_stats(threadpool_t *pool, threadpool_stats_t *stats);

/**
 * Shut down the thread pool, join all threads, and free all memory.
 *
 * @param pool           Thread pool to destroy (no-op if NULL).
 * @param finish_pending If 1 (non-zero), run all queued tasks before exiting.
 *                       If 0, drop queued tasks and finish only running ones.
 */
void threadpool_destroy(threadpool_t *pool, int finish_pending);

#ifdef __cplusplus
}
#endif

#endif /* THREADPOOL_H */
