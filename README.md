# B16 - Banking & ATM Network (CS-325L Operating Systems Lab)

Three cooperating programs, started and supervised by one master process.

| Module | Program | Folder | Owner |
|---|---|---|---|
| M1 ATM Terminals | `atm_kiosk` | `m1_atm/` | Member 1: <name> |
| M2 Transaction Processor | `ledger_engine` | `m2_ledger/` | Member 2: <name> |
| M3 Fraud Monitor | `audit_daemon` | `m3_fraud/` | Member 3: <name> |

Data flow (ring): ATM --/tmp/atm_tx_fifo--> Ledger --/tmp/tx_audit_fifo--> Fraud --/tmp/fraud_alert_fifo--> ATM

## Build
    make

## Run
    ./master          # starts all three modules, Ctrl+C stops everything cleanly

Options: `ATM_POLICY=rr ./master`, `LEDGER_ALGO=banker ./master`, `FRAUD_CACHE=fifo ./master`

## Signals
- `kill -USR1 <atm pid>`  lock a terminal      - `kill -HUP <atm pid>`  unlock all
- `kill -USR2 <fraud pid>`  tighten fraud limit  - SIGALRM: ledger checkpoint every 5 s

## Experiments (CSV files in `experiments/`)
    ./atm_kiosk --bench prio|rr N          # M1: Priority vs Round Robin
    ./ledger_engine --bench waitdie|banker N   # M2: Wait-Die vs Banker's
    ./audit_daemon --bench lru|fifo N      # M3: LRU vs FIFO cache

## Folders
`gui/` Qt GUI, `experiments/` data and graphs, `xv6_patches/` kernel patches, `report/` final report.
