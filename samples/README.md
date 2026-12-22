# Sample Outputs & Benchmark Data

This folder contains captured reference outputs and sample benchmark data generated on Linux (Ubuntu on WSL2) so you can compare expected program behaviour with your own run of `make all`.

| File | Produced By | What It Shows |
|---|---|---|
| `sample_demo_basic_output.txt` | `./build/demo_basic` | 4 reusable workers computing squares 1–12, peak queue length 8, 12/12 completed |
| `sample_demo_dynamic_output.txt` | `./build/demo_dynamic` | Dynamic pool scaling `2 -> 8 -> 2` over a 50-task burst (200 ms polling) |
| `sample_tests_output.txt` | `make test` | All 10 unit & edge-case tests passing (including 100,000 exact-once tasks) |
| `sample_valgrind_memcheck.txt` | `valgrind --leak-check=full ./build/tests` | 71 allocs, 71 frees, 0 bytes in use at exit, 0 errors |
| `sample_valgrind_helgrind.txt` | `valgrind --tool=helgrind ./build/tests` | 0 errors from 0 contexts |
| `sample_tsan.txt`, `sample_asan.txt` | `make tsan`, `make asan` | Tests passing under ThreadSanitizer and AddressSanitizer + UBSan |
| `sample_benchmark_cpu.txt` | `./build/benchmark cpu_tiny` & `cpu_heavy` | Timing and throughput tables for CPU-bound workloads (5 repeats) |
| `sample_benchmark_io_mixed.txt` | `./build/benchmark io` & `mixed` | Timing and throughput tables for I/O and mixed workloads (5 repeats) |
| `sample_results.csv` | `make bench` | Complete 80-row benchmark dataset used by `scripts/plot_results.py` |

To regenerate charts from the sample CSV without re-running benchmarks:
```bash
python3 scripts/plot_results.py --csv samples/sample_results.csv --outdir docs
```
