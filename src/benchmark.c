#define _POSIX_C_SOURCE 200809L

#include "threadpool.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define DEFAULT_REPEATS 5
#define TPR_BATCH_SIZE  64   /* Max concurrent pthreads created at once in TPR */
#define POOL_QUEUE_CAP  1024 /* Bounded queue capacity used in pool benchmarks */

typedef enum workload_type {
    WORKLOAD_CPU_TINY = 0,
    WORKLOAD_CPU_HEAVY = 1,
    WORKLOAD_IO = 2,
    WORKLOAD_MIXED = 3
} workload_type_t;

typedef struct bench_task_arg {
    int id;
    workload_type_t workload;
} bench_task_arg_t;

/* Prevent compiler optimization from removing CPU benchmark loops. */
static volatile long sink_value = 0;

static void sleep_us(long us)
{
    struct timespec ts;
    ts.tv_sec = us / 1000000L;
    ts.tv_nsec = (us % 1000000L) * 1000L;
    nanosleep(&ts, NULL);
}

static double elapsed_seconds(const struct timespec *start, const struct timespec *end)
{
    return (double)(end->tv_sec - start->tv_sec) +
           (double)(end->tv_nsec - start->tv_nsec) / 1e9;
}

static const char *workload_name(workload_type_t w)
{
    switch (w) {
    case WORKLOAD_CPU_TINY:  return "cpu_tiny";
    case WORKLOAD_CPU_HEAVY: return "cpu_heavy";
    case WORKLOAD_IO:        return "io";
    case WORKLOAD_MIXED:     return "mixed";
    default:                 return "unknown";
    }
}

static long count_primes_up_to(int limit)
{
    long count = 0;
    for (int n = 2; n <= limit; n++) {
        int is_prime = 1;
        for (int d = 2; d * d <= n; d++) {
            if (n % d == 0) {
                is_prime = 0;
                break;
            }
        }
        if (is_prime) {
            count++;
        }
    }
    return count;
}

static void run_workload_task(void *arg)
{
    bench_task_arg_t *t = (bench_task_arg_t *)arg;

    switch (t->workload) {
    case WORKLOAD_CPU_TINY: {
        long acc = t->id;
        for (int i = 0; i < 500; i++) {
            acc = acc * 3 + i;
        }
        sink_value = acc;
        break;
    }
    case WORKLOAD_CPU_HEAVY:
        sink_value = count_primes_up_to(3000);
        break;
    case WORKLOAD_IO: {
        /* Simulated I/O delay of 1 to 5 ms. */
        long delay_us = (1 + (t->id % 5)) * 1000L;
        sleep_us(delay_us);
        break;
    }
    case WORKLOAD_MIXED:
        if (t->id % 2 == 0) {
            sink_value = count_primes_up_to(2000);
        } else {
            long delay_us = (1 + ((t->id / 2) % 3)) * 1000L;
            sleep_us(delay_us);
        }
        break;
    }
}

static void *tpr_worker(void *arg)
{
    run_workload_task(arg);
    return NULL;
}

/*
 * (A) Thread-per-request: create a fresh pthread for each task in controlled
 * batches of TPR_BATCH_SIZE so we do not exhaust OS thread limits.
 */
static double run_thread_per_request_once(workload_type_t w,
                                          int num_tasks,
                                          bench_task_arg_t *args)
{
    pthread_t threads[TPR_BATCH_SIZE];
    struct timespec start, end;

    clock_gettime(CLOCK_MONOTONIC, &start);

    for (int base = 0; base < num_tasks; base += TPR_BATCH_SIZE) {
        int count = num_tasks - base;
        if (count > TPR_BATCH_SIZE) {
            count = TPR_BATCH_SIZE;
        }

        int created = 0;
        for (int i = 0; i < count; i++) {
            args[base + i].id = base + i;
            args[base + i].workload = w;
            if (pthread_create(&threads[i], NULL, tpr_worker, &args[base + i]) != 0) {
                fprintf(stderr, "pthread_create failed at task %d\n", base + i);
                break;
            }
            created++;
        }

        for (int i = 0; i < created; i++) {
            pthread_join(threads[i], NULL);
        }
    }

    clock_gettime(CLOCK_MONOTONIC, &end);
    return elapsed_seconds(&start, &end);
}

/*
 * (B) Our thread pool with pool_size fixed workers.
 * Measures pool creation, submitting all tasks, waiting, and destruction.
 */
static double run_threadpool_once(workload_type_t w,
                                  int pool_size,
                                  int num_tasks,
                                  bench_task_arg_t *args)
{
    struct timespec start, end;

    clock_gettime(CLOCK_MONOTONIC, &start);

    threadpool_t *pool = threadpool_create(pool_size, POOL_QUEUE_CAP);
    if (pool == NULL) {
        fprintf(stderr, "threadpool_create failed\n");
        return -1.0;
    }

    for (int i = 0; i < num_tasks; i++) {
        args[i].id = i;
        args[i].workload = w;
        if (threadpool_submit(pool, run_workload_task, &args[i]) != 0) {
            fprintf(stderr, "threadpool_submit failed at %d\n", i);
            threadpool_destroy(pool, 0);
            return -1.0;
        }
    }

    threadpool_wait(pool);
    threadpool_destroy(pool, 1);

    clock_gettime(CLOCK_MONOTONIC, &end);
    return elapsed_seconds(&start, &end);
}

static void record_result(FILE *csv,
                          workload_type_t w,
                          const char *method,
                          int pool_size,
                          int num_tasks,
                          double avg_sec)
{
    double avg_ms = avg_sec * 1000.0;
    double throughput = (avg_sec > 0.0) ? ((double)num_tasks / avg_sec) : 0.0;
    double avg_task_us = (avg_sec * 1e6) / (double)num_tasks;

    printf("%-10s | %-18s | %4d | %6d | %10.3f ms | %12.1f | %9.3f us\n",
           workload_name(w), method, pool_size, num_tasks,
           avg_ms, throughput, avg_task_us);
    fflush(stdout);

    if (csv != NULL) {
        fprintf(csv, "%s,%s,%d,%d,%.6f,%.2f,%.4f\n",
                workload_name(w), method, pool_size, num_tasks,
                avg_ms, throughput, avg_task_us);
        fflush(csv);
    }
}

static void benchmark_workload(workload_type_t w, int repeats, FILE *csv)
{
    static const int task_counts[] = { 100, 1000, 10000, 50000 };
    static const int pool_sizes[] = { 2, 4, 8, 16 };
    int num_counts = (int)(sizeof(task_counts) / sizeof(task_counts[0]));
    int num_pools = (int)(sizeof(pool_sizes) / sizeof(pool_sizes[0]));

    for (int c = 0; c < num_counts; c++) {
        int n = task_counts[c];
        bench_task_arg_t *args = (bench_task_arg_t *)malloc((size_t)n * sizeof(bench_task_arg_t));
        if (args == NULL) {
            fprintf(stderr, "Failed to allocate task args for N=%d\n", n);
            exit(1);
        }

        /* (A) Thread-per-request */
        double total_sec = 0.0;
        for (int r = 0; r < repeats; r++) {
            total_sec += run_thread_per_request_once(w, n, args);
        }
        record_result(csv, w, "thread_per_request", 0, n, total_sec / repeats);

        /* (B) Thread pool with 2, 4, 8, 16 workers */
        for (int p = 0; p < num_pools; p++) {
            int psize = pool_sizes[p];
            total_sec = 0.0;
            for (int r = 0; r < repeats; r++) {
                double dt = run_threadpool_once(w, psize, n, args);
                if (dt < 0.0) {
                    free(args);
                    exit(1);
                }
                total_sec += dt;
            }
            record_result(csv, w, "threadpool", psize, n, total_sec / repeats);
        }

        free(args);
    }
}

static void print_usage(const char *prog)
{
    printf("Usage: %s [workload] [--repeats N] [--csv path] [--append]\n", prog);
    printf("Workloads: all (default), cpu_tiny, cpu_heavy, io, mixed\n");
}

int main(int argc, char *argv[])
{
    int run_all = 1;
    workload_type_t selected = WORKLOAD_CPU_TINY;
    int repeats = DEFAULT_REPEATS;
    const char *csv_path = "results.csv";
    int append_mode = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "all") == 0) {
            run_all = 1;
        } else if (strcmp(argv[i], "cpu_tiny") == 0) {
            run_all = 0;
            selected = WORKLOAD_CPU_TINY;
        } else if (strcmp(argv[i], "cpu_heavy") == 0) {
            run_all = 0;
            selected = WORKLOAD_CPU_HEAVY;
        } else if (strcmp(argv[i], "io") == 0) {
            run_all = 0;
            selected = WORKLOAD_IO;
        } else if (strcmp(argv[i], "mixed") == 0) {
            run_all = 0;
            selected = WORKLOAD_MIXED;
        } else if (strcmp(argv[i], "--repeats") == 0 && i + 1 < argc) {
            repeats = atoi(argv[++i]);
            if (repeats <= 0) {
                repeats = DEFAULT_REPEATS;
            }
        } else if (strcmp(argv[i], "--csv") == 0 && i + 1 < argc) {
            csv_path = argv[++i];
        } else if (strcmp(argv[i], "--append") == 0) {
            append_mode = 1;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        }
    }

    FILE *csv = fopen(csv_path, append_mode ? "a" : "w");
    if (csv == NULL) {
        fprintf(stderr, "Failed to open %s for writing.\n", csv_path);
        return 1;
    }

    if (!append_mode) {
        fprintf(csv, "workload,method,pool_size,num_tasks,avg_time_ms,throughput_tasks_per_sec,avg_task_us\n");
    }

    printf("=== Thread Pool vs Thread-Per-Request Benchmark (repeats=%d) ===\n", repeats);
    printf("%-10s | %-18s | %4s | %6s | %13s | %12s | %12s\n",
           "Workload", "Method", "Pool", "Tasks", "Avg Time", "Tasks / sec", "Avg / Task");
    printf("-----------+--------------------+------+--------+---------------+--------------+-------------\n");

    if (run_all) {
        benchmark_workload(WORKLOAD_CPU_TINY, repeats, csv);
        benchmark_workload(WORKLOAD_CPU_HEAVY, repeats, csv);
        benchmark_workload(WORKLOAD_IO, repeats, csv);
        benchmark_workload(WORKLOAD_MIXED, repeats, csv);
    } else {
        benchmark_workload(selected, repeats, csv);
    }

    fclose(csv);
    printf("\nResults saved to %s\n", csv_path);
    return 0;
}
