# Extra Feature Design Document - B16 Banking & ATM Network
**Feature:** Automated Emergency Branch Lockdown & Forensic Replay
**Group:** Azlan Sameer Ullah (242800 - M1), Affan Bin Mashab (242833 - M2), Saira Munir (242722 - M3)

## 1. Goal
When the Fraud Monitor detects a coordinated multi-ATM attack, the entire branch (ATM terminals and Ledger) is atomically suspended without leaving any transaction half-finished. Operators can replay the incident timeline and resume the branch.

## 2. New Mechanisms (Not Used in Individual Modules)
- **Process Groups (`setpgid`, `killpg`):** Groups ATM and Ledger processes so one signal suspends/resumes all branch workers simultaneously.
- **Signal Sets (`sigemptyset`, `sigaddset`, `pthread_sigmask`, `sigwait`):** Delays suspension until in-flight cash dispenses and ledger writes finish safely.

## 3. Division of Work
- **Member 1 (Azlan - 242800):** Joins ATM kiosk and worker processes to the branch group; masks `SIGTSTP` during cash dispensing, then locks all terminals.
- **Member 2 (Affan - 242833):** Masks `SIGTSTP` during in-flight atomic ledger writes (`pthread_rwlock_wrlock`) so no transfer is torn mid-flight.
- **Member 3 (Saira - 242722):** Keeps Fraud Monitor outside the branch group; detects coordinated multi-ATM attack (5+ transactions on 3 terminals within 1 second), triggers `killpg(pgid, SIGTSTP)`, and drives forensic log replay.

## 4. GUI Controls & Experiment
- **GUI:** Master "Emergency Lockdown / Resume" toggle button and Incident Timeline Replay slider in the top toolbar.
- **Experiment:** Active worker processes (5–50) vs. Lockdown Propagation Latency (ms) & Zero-Data-Loss Integrity (`extra_graph.png`).
