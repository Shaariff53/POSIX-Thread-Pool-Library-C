#!/usr/bin/env bash
set -euo pipefail

# Move to the threadpool project root regardless of where the script is invoked.
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
cd "${PROJECT_ROOT}"

echo "=== Building all targets ==="
make clean
make all

echo ""
echo "=== Running Basic Demo ==="
./build/demo_basic

echo ""
echo "=== Running Dynamic Resizing Dashboard Demo ==="
./build/demo_dynamic

echo ""
echo "=== Running Unit & Edge-Case Tests ==="
./build/tests

echo ""
echo "=== Running Quick Benchmark Sample (cpu_tiny, 2 repeats) ==="
./build/benchmark cpu_tiny --repeats 2 --csv build/demo_results.csv

echo ""
echo "Demo run completed successfully!"
