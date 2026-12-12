#!/bin/bash
# Re-creates every experiment CSV file and every graph.
# Run from anywhere:   bash experiments/run_all.sh
cd "$(dirname "$0")/.." || exit 1
make || exit 1
mkdir -p experiments/graphs

echo "[1/4] M1: Priority vs Round Robin ..."
echo "policy,requests,avg_all_ms,avg_vip_ms" > experiments/m1_results.csv
for n in 10 25 50 100 150 200; do
    ./atm_kiosk --bench prio $n
    ./atm_kiosk --bench rr $n
done >> experiments/m1_results.csv

echo "[2/4] M2: Wait-Die vs Banker's ..."
echo "algorithm,transfers,throughput_tps,rollbacks,rollback_pct,delays" > experiments/m2_results.csv
for n in 10 25 50 100 150; do
    ./ledger_engine --bench waitdie $n
    ./ledger_engine --bench banker $n
done >> experiments/m2_results.csv

echo "[3/4] M3: LRU vs FIFO ..."
echo "policy,stream_size,hit_ratio_pct" > experiments/m3_results.csv
for n in 100 250 500 1000 2000; do
    ./audit_daemon --bench lru $n
    ./audit_daemon --bench fifo $n
done >> experiments/m3_results.csv

echo "[4/4] Extra feature: lockdown ..."
echo "mode,workers,avg_latency_ms,torn_pct,torn_total" > experiments/extra_results.csv
for n in 5 10 20 30 40 50; do
    ./lockdown_bench unmasked $n 10
    ./lockdown_bench masked $n 10
done >> experiments/extra_results.csv

echo "Drawing graphs ..."
python3 experiments/make_graphs.py
echo "Done. Graphs are in experiments/graphs/"
