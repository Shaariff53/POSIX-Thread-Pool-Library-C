#!/usr/bin/env python3
"""
Generate comparison charts from results.csv:
  1. Execution Time vs Task Count (per workload)
  2. Throughput vs Pool Size (per workload, with Thread-Per-Request baseline)
Saves PNG charts into docs/ (or the directory given via --outdir).
"""

import argparse
import csv
import os
from collections import defaultdict

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt


def load_results(csv_path):
    rows = []
    with open(csv_path, "r", newline="", encoding="utf-8") as f:
        reader = csv.DictReader(f)
        for r in reader:
            rows.append({
                "workload": r["workload"],
                "method": r["method"],
                "pool_size": int(r["pool_size"]),
                "num_tasks": int(r["num_tasks"]),
                "avg_time_ms": float(r["avg_time_ms"]),
                "throughput": float(r["throughput_tasks_per_sec"]),
                "avg_task_us": float(r["avg_task_us"]),
            })
    return rows


def plot_time_vs_tasks(workload, rows, outdir):
    by_series = defaultdict(list)
    for r in rows:
        if r["workload"] != workload:
            continue
        label = "Thread-Per-Request" if r["method"] == "thread_per_request" else f"Pool ({r['pool_size']} threads)"
        by_series[label].append((r["num_tasks"], r["avg_time_ms"]))

    if not by_series:
        return None

    plt.figure(figsize=(8, 5))
    order = ["Thread-Per-Request", "Pool (2 threads)", "Pool (4 threads)", "Pool (8 threads)", "Pool (16 threads)"]
    for label in order:
        if label not in by_series:
            continue
        pts = sorted(by_series[label], key=lambda x: x[0])
        xs = [p[0] for p in pts]
        ys = [p[1] for p in pts]
        style = "--o" if label == "Thread-Per-Request" else "-s"
        plt.plot(xs, ys, style, linewidth=2, markersize=6, label=label)

    plt.xscale("log")
    plt.yscale("log")
    plt.title(f"Execution Time vs Task Count ({workload})")
    plt.xlabel("Number of Tasks (log scale)")
    plt.ylabel("Average Time (ms, log scale)")
    plt.grid(True, which="both", linestyle=":", alpha=0.6)
    plt.legend()
    plt.tight_layout()

    out_path = os.path.join(outdir, f"chart_time_vs_tasks_{workload}.png")
    plt.savefig(out_path, dpi=150)
    plt.close()
    return out_path


def plot_throughput_vs_pool(workload, rows, outdir):
    task_counts = sorted({r["num_tasks"] for r in rows if r["workload"] == workload})
    if not task_counts:
        return None

    plt.figure(figsize=(8, 5))
    colors = ["#1f77b4", "#ff7f0e", "#2ca02c", "#d62728"]

    for idx, n in enumerate(task_counts):
        color = colors[idx % len(colors)]
        pool_pts = sorted(
            [(r["pool_size"], r["throughput"])
             for r in rows
             if r["workload"] == workload and r["method"] == "threadpool" and r["num_tasks"] == n],
            key=lambda x: x[0]
        )
        if pool_pts:
            xs = [p[0] for p in pool_pts]
            ys = [p[1] for p in pool_pts]
            plt.plot(xs, ys, "-o", color=color, linewidth=2, markersize=6,
                     label=f"Pool (N={n})")

        tpr = [r["throughput"] for r in rows
               if r["workload"] == workload and r["method"] == "thread_per_request" and r["num_tasks"] == n]
        if tpr:
            plt.axhline(tpr[0], linestyle="--", color=color, alpha=0.65,
                        label=f"TPR baseline (N={n})")

    plt.xticks([2, 4, 8, 16])
    plt.title(f"Throughput vs Pool Size ({workload})")
    plt.xlabel("Pool Size (Worker Threads)")
    plt.ylabel("Throughput (tasks / second)")
    plt.grid(True, linestyle=":", alpha=0.6)
    plt.legend(fontsize=8, ncol=2)
    plt.tight_layout()

    out_path = os.path.join(outdir, f"chart_throughput_vs_pool_{workload}.png")
    plt.savefig(out_path, dpi=150)
    plt.close()
    return out_path


def main():
    parser = argparse.ArgumentParser(description="Plot thread pool benchmark charts.")
    parser.add_argument("--csv", default="results.csv", help="Path to results.csv")
    parser.add_argument("--outdir", default="docs", help="Output directory for PNG charts")
    args = parser.parse_args()

    os.makedirs(args.outdir, exist_ok=True)
    rows = load_results(args.csv)
    workloads = sorted({r["workload"] for r in rows})

    generated = []
    for w in workloads:
        p1 = plot_time_vs_tasks(w, rows, args.outdir)
        p2 = plot_throughput_vs_pool(w, rows, args.outdir)
        if p1:
            generated.append(p1)
        if p2:
            generated.append(p2)

    print(f"Generated {len(generated)} charts in {args.outdir}/:")
    for path in generated:
        print(f"  {path}")


if __name__ == "__main__":
    main()
