# POSIX Thread Pool

A reusable, thread-safe thread pool library in C11 with a bounded task queue, dynamic resizing and live statistics. It includes a test suite, a benchmark against thread-per-request and a browser dashboard that shows a real pool at work.

![Architecture](docs/diagrams/architecture_diagram.png)

## The problem

Creating a new thread for every short task is simple, but the cost of creating and destroying threads can exceed the work itself, and an unlimited number of threads can exhaust memory under load. A thread pool starts its workers once, reuses them, and applies back-pressure when tasks arrive faster than they can be processed.

## Features

- Fixed or dynamically sized pools behind a seven-function C API
- Bounded circular queue with blocking and non-blocking submission
- Manager thread that adds workers under load and retires idle ones, without dropping tasks
- Graceful shutdown (finish queued tasks) or immediate shutdown (drop them)
- Consistent snapshots of workers, queue length and task totals
- Browser dashboard, command-line demos and benchmark charts

## Quick start

Requires Linux or WSL2, GCC and Make. Python 3 is needed for the dashboard, and Matplotlib only for charts.

```bash
git clone https://github.com/Shaariff53/POSIX-Thread-Pool-Library-C.git
cd POSIX-Thread-Pool-Library-C
make all
make test
./build/demo_basic       # fixed pool
./build/demo_dynamic     # pool grows from 2 to 8 workers and back
make gui                 # dashboard at http://127.0.0.1:8090
```

## Usage

```c
#include "threadpool.h"
#include <stdio.h>

static void print_num(void *arg) {
    printf("Processed %d\n", *(int *)arg);
}

int main(void) {
    int values[5] = {1, 2, 3, 4, 5};
    threadpool_t *pool = threadpool_create(4, 16);   /* 4 workers, queue of 16 */
    if (pool == NULL) return 1;

    for (int i = 0; i < 5; i++)
        threadpool_submit(pool, print_num, &values[i]);

    threadpool_wait(pool);         /* wait for all tasks */
    threadpool_destroy(pool, 1);   /* graceful shutdown */
    return 0;
}
```

```bash
gcc -std=c11 -pthread -Iinclude my_app.c src/threadpool.c -o my_app
```

### API

| Function | Purpose |
|---|---|
| `threadpool_create(threads, capacity)` | Create a fixed pool. Returns `NULL` on invalid input |
| `threadpool_create_dynamic(min, max, capacity)` | Create a pool that resizes between two limits |
| `threadpool_submit(pool, fn, arg)` | Queue a task, blocking while the queue is full |
| `threadpool_try_submit(pool, fn, arg)` | Queue a task, or return `-1` immediately if full |
| `threadpool_wait(pool)` | Block until queued and running tasks finish |
| `threadpool_get_stats(pool, &stats)` | Copy a consistent snapshot of pool metrics |
| `threadpool_destroy(pool, finish_pending)` | Shut down, join all threads and free memory |

Full parameter documentation is in [`include/threadpool.h`](include/threadpool.h).

## Design

- **One mutex** guards all pool state, which rules out lock-ordering deadlocks between internal locks.
- **Condition variables** `not_empty`, `not_full` and `all_done` let workers, submitters and waiters sleep instead of polling.
- **Tasks run with the mutex released**, so they execute in parallel and can submit further tasks.
- **Scaling:** every 100 ms the manager adds one worker if at least two tasks are waiting and all workers are busy. It starts retiring idle workers after about 500 ms without queued work.

The limits are set per pool through the API. The scaling interval and thresholds are constants at the top of `src/threadpool.c`.

More diagrams: [submit and worker flow](docs/diagrams/flowchart_submit_worker.png), [worker states](docs/diagrams/worker_slot_state_diagram.png).

## Testing

```bash
make test   # 10 suites, including a 100,000-task exactly-once check
make tsan   # same tests under ThreadSanitizer
make asan   # same tests under AddressSanitizer and UBSan
```

All three pass. Earlier Valgrind Memcheck and Helgrind runs reported no errors, and their output is in [`samples/`](samples).

## Benchmark

Average time to complete 10,000 tasks, in milliseconds:

| Workload | Thread per request | Best pool | Speed-up |
|---|---:|---:|---:|
| Tiny CPU tasks | 718.7 | 3.7 (4 workers) | 193× |
| Heavier CPU tasks | 587.7 | 75.9 (16 workers) | 7.7× |
| Mixed | 1,273.7 | 685.3 (16 workers) | 1.9× |
| I/O (sleep) | 2,233.9 | 1,984.1 (16 workers) | 1.1× |

The gain is largest when thread creation dominates the work, and small when tasks mostly wait. Results were recorded on Ubuntu under WSL2 and will vary by machine.

![Time by task count for heavier CPU tasks](docs/chart_time_vs_tasks_cpu_heavy.png)

```bash
make bench    # run every workload and write results.csv
make charts   # regenerate the charts in docs/
```

## Project structure

```text
├── include/threadpool.h   # Public API
├── src/
│   ├── threadpool.c       # Library
│   ├── benchmark.c        # Pool vs thread-per-request
│   └── gui_engine.c       # Back end for the dashboard
├── demos/                 # Fixed and dynamic pool demos
├── tests/                 # Test suites and expected output
├── gui/                   # Browser dashboard (Python standard library)
├── scripts/               # Demo runner and chart generator
├── samples/               # Reference output and benchmark data
└── docs/                  # Diagrams, charts and screenshots
```

## Possible next steps

- Per-worker queues with work stealing to reduce contention on the single mutex
- Futures for returning task results
- Task priorities and cancellation

## Team

Built as an Operating Systems project at Bahria University, Islamabad.

| Member | Main responsibility |
|---|---|
| Aliza Ibrar | Core library, synchronisation, basic demo, unit tests |
| Laiba Tahir | Dynamic resizing, live statistics, dashboard demo, documentation |
| Shaariff Mujtaba Bhatti | Benchmark suite, results and charts, browser dashboard |

The project was developed in [Laiba-Tahir29/Os_lab_Project](https://github.com/Laiba-Tahir29/Os_lab_Project), which holds the original commit history. This repository is my documented copy.
