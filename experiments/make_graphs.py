#!/usr/bin/env python3
# Draws one graph per experiment from the CSV files in this folder.
# Output: experiments/graphs/m1_graph.png  m2_graph.png  m3_graph.png  extra_graph.png
import csv
import os

import matplotlib
matplotlib.use("Agg")                      # draw to files, no window needed
import matplotlib.pyplot as plt

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "graphs")
os.makedirs(OUT, exist_ok=True)


def load(name):
    path = os.path.join(HERE, name)
    if not os.path.exists(path):
        print("MISSING:", name, "(run experiments/run_all.sh first)")
        return None
    with open(path) as f:
        rows = list(csv.DictReader(f))
    if not rows:
        print("EMPTY:", name)
        return None
    return rows


def series(rows, group_key, x_key, y_key):
    """returns {group: (xs, ys)} sorted by x"""
    groups = {}
    for r in rows:
        groups.setdefault(r[group_key], []).append((float(r[x_key]), float(r[y_key])))
    result = {}
    for g, pts in groups.items():
        pts.sort()
        result[g] = ([p[0] for p in pts], [p[1] for p in pts])
    return result


def plot_lines(ax, data, labels, title, xlabel, ylabel):
    for key, (xs, ys) in sorted(data.items()):
        ax.plot(xs, ys, marker="o", linewidth=2, label=labels.get(key, key))
    ax.set_title(title)
    ax.set_xlabel(xlabel)
    ax.set_ylabel(ylabel)
    ax.grid(True, alpha=0.3)
    ax.legend()


def save(fig, name):
    fig.tight_layout()
    path = os.path.join(OUT, name)
    fig.savefig(path, dpi=150)
    plt.close(fig)
    print("saved", path)


# ---------------- M1: Priority vs Round Robin ----------------
rows = load("m1_results.csv")
if rows:
    names = {"priority": "Priority", "roundrobin": "Round Robin"}
    fig, (a1, a2) = plt.subplots(1, 2, figsize=(11, 4.2))
    plot_lines(a1, series(rows, "policy", "requests", "avg_all_ms"), names,
               "All customers", "Concurrent ATM requests", "Average response time (ms)")
    plot_lines(a2, series(rows, "policy", "requests", "avg_vip_ms"), names,
               "VIP customers only", "Concurrent ATM requests", "Average response time (ms)")
    fig.suptitle("M1 - ATM scheduling: Priority vs Round Robin")
    save(fig, "m1_graph.png")

# ---------------- M2: Wait-Die vs Banker's ----------------
rows = load("m2_results.csv")
if rows:
    names = {"waitdie": "Wait-Die", "banker": "Banker's"}
    fig, (a1, a2) = plt.subplots(1, 2, figsize=(11, 4.2))
    plot_lines(a1, series(rows, "algorithm", "transfers", "throughput_tps"), names,
               "Throughput", "Concurrent transfers", "Transfers per second")
    plot_lines(a2, series(rows, "algorithm", "transfers", "rollback_pct"), names,
               "Rolled-back attempts", "Concurrent transfers", "Rollback rate (% of attempts)")
    fig.suptitle("M2 - Deadlock handling: Wait-Die vs Banker's algorithm")
    save(fig, "m2_graph.png")

# ---------------- M3: LRU vs FIFO ----------------
rows = load("m3_results.csv")
if rows:
    names = {"lru": "LRU", "fifo": "FIFO"}
    fig, ax = plt.subplots(figsize=(6.5, 4.2))
    plot_lines(ax, series(rows, "policy", "stream_size", "hit_ratio_pct"), names,
               "M3 - Fraud-rule cache: LRU vs FIFO", "Account lookups in the stream",
               "Cache hit ratio (%)")
    save(fig, "m3_graph.png")

# ---------------- Extra feature: lockdown ----------------
rows = load("extra_results.csv")
if rows:
    names = {"masked": "With sigprocmask protection", "unmasked": "No protection"}
    fig, (a1, a2) = plt.subplots(1, 2, figsize=(11, 4.2))
    plot_lines(a1, series(rows, "mode", "workers", "avg_latency_ms"), names,
               "Lockdown latency", "Worker processes in the group", "Time until all are suspended (ms)")
    plot_lines(a2, series(rows, "mode", "workers", "torn_pct"), names,
               "Half-finished transfers at suspension", "Worker processes in the group",
               "Workers stopped mid-transfer (%)")
    fig.suptitle("Extra feature - Emergency lockdown (killpg + signal masking)")
    save(fig, "extra_graph.png")
