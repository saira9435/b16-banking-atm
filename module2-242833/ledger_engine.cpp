// M2 - Transaction Processor (ledger_engine)
//
//  intake child (fork+exec) --(unnamed pipe)--> main thread
//  main thread --> bounded queue (counting semaphore = queued tx slots)
//  4 TxWorkerThreads (2 MB stacks) -> deposit / withdraw / transfer
//       per-account mutexes; deadlock handled by Wait-Die OR Banker's
//  AuditSyncThread (2 MB stack) --> /tmp/tx_audit_fifo (to M3)
//  SIGALRM = periodic checkpoint, SIGINT = flush and exit
//
//  Modes:  ./ledger_engine                     normal (started by master)
//          ./ledger_engine --bench wd|banker N   deadlock experiment, prints CSV
//  Env:    LEDGER_ALGO=banker  (default is wd = Wait-Die)

#include "common.h"
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <sys/wait.h>
#include <unistd.h>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <string>
#include <vector>

#define LIVE_WORKERS    4
#define MAX_SLOTS       8                    // max worker threads (Banker's tables)
#define QUEUE_SLOTS     16                   // counting semaphore: queued tx slots
#define STACK_BYTES     (2 * 1024 * 1024)    // custom 2 MB thread stack
#define CHECKPOINT_SECS 5
#define CHECKPOINT_FILE "/tmp/ledger_checkpoint.txt"

enum Algo { ALGO_WAITDIE = 0, ALGO_BANKER = 1 };

struct IntakeMsg { TxRequest r; int32_t valid; };   // intake child -> main

// ------------------------------------------------------------------ ledger state
static int                  g_balance[NUM_ACCOUNTS];
static pthread_mutex_t      g_acct[NUM_ACCOUNTS];          // one mutex per account
static std::atomic<int64_t> g_owner[NUM_ACCOUNTS];         // Wait-Die: timestamp of holder
static pthread_rwlock_t     g_ckpt;                        // checkpoint waits for idle ledger

static Algo                 g_algo = ALGO_WAITDIE;
static int                  g_workUs = 1000;               // simulated work inside a tx
static std::atomic<int64_t> g_ts(1);                       // transaction timestamps
static std::atomic<int>     g_rollbacks(0), g_delays(0);
static std::atomic<int>     g_committed(0), g_rejected(0), g_dropped(0);

// Banker's tables (protected by g_bk)
static pthread_mutex_t g_bk = PTHREAD_MUTEX_INITIALIZER;
static int  g_avail[NUM_ACCOUNTS];
static int  g_alloc[MAX_SLOTS][NUM_ACCOUNTS];
static int  g_need[MAX_SLOTS][NUM_ACCOUNTS];
static bool g_active[MAX_SLOTS];

// queues
static std::deque<TxRequest> g_queue;
static std::deque<TxResult>  g_auditQ;
static pthread_mutex_t g_qLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_qCond = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t g_aLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_aCond = PTHREAD_COND_INITIALIZER;
static bool            g_workersStop = false, g_auditStop = false;
static sem_t           g_slots;

static pthread_mutex_t g_log = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t g_stop = 0, g_ckptDue = 0;

static void logLine(const char* fmt, ...) {
    pthread_mutex_lock(&g_log);
    printf("[ledger] ");
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    printf("\n"); fflush(stdout);
    pthread_mutex_unlock(&g_log);
}

static void initLedger() {
    for (int i = 0; i < NUM_ACCOUNTS; i++) {
        g_balance[i] = INIT_BALANCE;
        pthread_mutex_init(&g_acct[i], nullptr);
        g_owner[i] = 0;
        g_avail[i] = 1;
    }
    memset(g_alloc, 0, sizeof g_alloc);
    memset(g_need, 0, sizeof g_need);
    memset(g_active, 0, sizeof g_active);
    pthread_rwlockattr_t ra; pthread_rwlockattr_init(&ra);
    pthread_rwlockattr_setkind_np(&ra, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP);
    pthread_rwlock_init(&g_ckpt, &ra);
}

// ------------------------------------------------------------------ Algorithm A: Wait-Die
// Older transaction (smaller timestamp) may WAIT for a younger holder.
// Younger transaction that meets an older holder DIES (rolls back, retries later
// with the same timestamp). Waiting only goes old -> young, so no cycle can form.
static bool wdLock(int64_t ts, int a) {
    while (true) {
        if (pthread_mutex_trylock(&g_acct[a]) == 0) { g_owner[a] = ts; return true; }
        int64_t o = g_owner[a];
        if (o != 0 && ts > o) return false;           // younger than holder -> die
        usleep(100);                                   // older -> wait a little
    }
}
static void wdUnlock(int a) { g_owner[a] = 0; pthread_mutex_unlock(&g_acct[a]); }

// ------------------------------------------------------------------ Algorithm B: Banker's
// Every transaction declares up-front which accounts it may need (its "max").
// A lock is granted only if the resulting state is SAFE (some order exists in which
// every active transaction can finish). Otherwise the request waits.
static bool bkSafe() {                                // caller holds g_bk
    int work[NUM_ACCOUNTS];
    memcpy(work, g_avail, sizeof work);
    bool fin[MAX_SLOTS];
    for (int i = 0; i < MAX_SLOTS; i++) fin[i] = !g_active[i];
    bool progress = true;
    while (progress) {
        progress = false;
        for (int i = 0; i < MAX_SLOTS; i++) {
            if (fin[i]) continue;
            bool ok = true;
            for (int a = 0; a < NUM_ACCOUNTS; a++)
                if (g_need[i][a] > work[a]) { ok = false; break; }
            if (ok) {
                for (int a = 0; a < NUM_ACCOUNTS; a++) work[a] += g_alloc[i][a];
                fin[i] = true; progress = true;
            }
        }
    }
    for (int i = 0; i < MAX_SLOTS; i++) if (!fin[i]) return false;
    return true;
}
static void bkBegin(int slot, const int* acc, int n) {
    pthread_mutex_lock(&g_bk);
    g_active[slot] = true;
    for (int i = 0; i < n; i++) g_need[slot][acc[i]] = 1;
    pthread_mutex_unlock(&g_bk);
}
static void bkRequest(int slot, int a) {
    while (true) {
        pthread_mutex_lock(&g_bk);
        if (g_avail[a] == 1) {
            g_avail[a] = 0; g_alloc[slot][a] = 1; g_need[slot][a] = 0;   // pretend
            if (bkSafe()) {                                              // safe -> grant
                pthread_mutex_unlock(&g_bk);
                pthread_mutex_lock(&g_acct[a]);
                return;
            }
            g_avail[a] = 1; g_alloc[slot][a] = 0; g_need[slot][a] = 1;   // unsafe -> undo
            g_delays++;
        }
        pthread_mutex_unlock(&g_bk);
        usleep(100);
    }
}
static void bkRelease(int slot, int a) {
    pthread_mutex_unlock(&g_acct[a]);                 // real unlock first, then tables
    pthread_mutex_lock(&g_bk);
    g_avail[a] = 1; g_alloc[slot][a] = 0;
    pthread_mutex_unlock(&g_bk);
}
static void bkEnd(int slot) {
    pthread_mutex_lock(&g_bk);
    g_active[slot] = false;
    for (int a = 0; a < NUM_ACCOUNTS; a++) g_need[slot][a] = 0;
    pthread_mutex_unlock(&g_bk);
}

// ------------------------------------------------------------------ one transaction
static void doTransaction(int slot, const TxRequest& r, TxResult& res) {
    memset(&res, 0, sizeof res);
    res.txId = r.txId; res.srcAcc = r.srcAcc; res.dstAcc = r.dstAcc;
    res.amount = r.amount; res.type = r.type; res.terminalId = r.terminalId;

    int acc[2]; int n = 0;
    acc[n++] = r.srcAcc;
    if (r.type == TX_TRANSFER) acc[n++] = r.dstAcc;   // transfers need TWO locks

    int64_t ts = g_ts++;
    pthread_rwlock_rdlock(&g_ckpt);                   // block checkpoint while in flight
    if (g_algo == ALGO_BANKER) bkBegin(slot, acc, n);

    while (true) {                                    // retry loop (Wait-Die rollbacks)
        int held = 0; bool ok = true;
        for (int i = 0; i < n && ok; i++) {
            if (g_algo == ALGO_BANKER) { bkRequest(slot, acc[i]); held++; }
            else if (wdLock(ts, acc[i])) held++;
            else ok = false;
        }
        if (ok) break;
        for (int i = 0; i < held; i++) wdUnlock(acc[i]);   // ROLLBACK
        g_rollbacks++;
        usleep(200);
    }

    // ---- critical section: all needed account mutexes are held ----
    int status = TX_COMMITTED;
    if (r.type == TX_DEPOSIT) {
        g_balance[r.srcAcc] += r.amount;
    } else if (r.type == TX_WITHDRAW) {
        if (g_balance[r.srcAcc] >= r.amount) g_balance[r.srcAcc] -= r.amount;
        else status = TX_REJECTED;
    } else {
        if (g_balance[r.srcAcc] >= r.amount) {
            g_balance[r.srcAcc] -= r.amount;
            usleep(g_workUs);                         // window where the money is "in flight"
            g_balance[r.dstAcc] += r.amount;
        } else status = TX_REJECTED;
    }
    usleep(g_workUs);
    res.status = status;
    res.newBalance = g_balance[r.srcAcc];
    res.timestampMs = nowMs();
    // ---- end critical section ----

    for (int i = 0; i < n; i++) {
        if (g_algo == ALGO_BANKER) bkRelease(slot, acc[i]);
        else wdUnlock(acc[i]);
    }
    if (g_algo == ALGO_BANKER) bkEnd(slot);
    pthread_rwlock_unlock(&g_ckpt);
}

// ------------------------------------------------------------------ checkpoint (SIGALRM)
static void writeCheckpoint(const char* why) {
    pthread_rwlock_wrlock(&g_ckpt);                   // wait until no tx is in flight
    long total = 0;
    FILE* f = fopen(CHECKPOINT_FILE ".tmp", "w");
    for (int i = 0; i < NUM_ACCOUNTS; i++) {
        total += g_balance[i];
        if (f) fprintf(f, "acc %d balance %d\n", i, g_balance[i]);
    }
    if (f) { fprintf(f, "total %ld\n", total); fclose(f); rename(CHECKPOINT_FILE ".tmp", CHECKPOINT_FILE); }
    pthread_rwlock_unlock(&g_ckpt);
    logLine("CHECKPOINT (%s): total=%ld committed=%d rejected=%d rollbacks=%d delays=%d",
            why, total, g_committed.load(), g_rejected.load(),
            g_rollbacks.load(), g_delays.load());
}
static void maybeCheckpoint() {
    if (g_ckptDue) { g_ckptDue = 0; writeCheckpoint("SIGALRM"); }
}

// ------------------------------------------------------------------ threads
static void pushAudit(const TxResult& r) {
    pthread_mutex_lock(&g_aLock);
    g_auditQ.push_back(r);
    pthread_cond_signal(&g_aCond);
    pthread_mutex_unlock(&g_aLock);
}

static const char* TYPE_NAME[] = { "DEPOSIT ", "WITHDRAW", "TRANSFER" };

static void* txWorkerThread(void* arg) {              // 2 MB stack
    int slot = (int)(intptr_t)arg;
    if (slot == 0) {
        pthread_attr_t a; size_t sz = 0;
        pthread_getattr_np(pthread_self(), &a);
        pthread_attr_getstacksize(&a, &sz);
        pthread_attr_destroy(&a);
        logLine("worker threads use a %zu-byte stack", sz);
    }
    while (true) {
        pthread_mutex_lock(&g_qLock);
        while (g_queue.empty() && !g_workersStop) pthread_cond_wait(&g_qCond, &g_qLock);
        if (g_queue.empty()) { pthread_mutex_unlock(&g_qLock); break; }
        TxRequest r = g_queue.front(); g_queue.pop_front();
        pthread_mutex_unlock(&g_qLock);

        TxResult res;
        doTransaction(slot, r, res);
        if (res.status == TX_COMMITTED) g_committed++; else g_rejected++;
        char dst[16] = "";
        if (r.type == TX_TRANSFER) snprintf(dst, sizeof dst, "-> %d", r.dstAcc);
        logLine("tx %d %s acc %d %s $%d : %s (balance %d)", r.txId, TYPE_NAME[r.type],
                r.srcAcc, dst, r.amount,
                res.status == TX_COMMITTED ? "COMMITTED" : "REJECTED", res.newBalance);
        pushAudit(res);
        sem_post(&g_slots);                           // free one queue slot
    }
    return nullptr;
}

static void* auditSyncThread(void*) {                 // 2 MB stack
    int fd = open(FIFO_TX_AUDIT, O_RDWR | O_NONBLOCK);
    while (true) {
        pthread_mutex_lock(&g_aLock);
        while (g_auditQ.empty() && !g_auditStop) pthread_cond_wait(&g_aCond, &g_aLock);
        if (g_auditQ.empty()) { pthread_mutex_unlock(&g_aLock); break; }
        TxResult r = g_auditQ.front(); g_auditQ.pop_front();
        pthread_mutex_unlock(&g_aLock);
        if (fd < 0 || write(fd, &r, sizeof r) != (ssize_t)sizeof r) g_dropped++;  // M3 too slow
    }
    if (fd >= 0) close(fd);
    return nullptr;
}

// ------------------------------------------------------------------ intake child
static bool validReq(const TxRequest& r) {
    if (r.srcAcc < 0 || r.srcAcc >= NUM_ACCOUNTS) return false;
    if (r.amount <= 0) return false;
    if (r.type < TX_DEPOSIT || r.type > TX_TRANSFER) return false;
    if (r.type == TX_TRANSFER &&
        (r.dstAcc < 0 || r.dstAcc >= NUM_ACCOUNTS || r.dstAcc == r.srcAcc)) return false;
    return true;
}
static int intakeMain(int wfd) {                      // runs in the child after fork+exec
    int fd = open(FIFO_ATM_TX, O_RDWR);
    if (fd < 0) { perror("intake open"); return 1; }
    TxRequest r;
    while (read(fd, &r, sizeof r) == (ssize_t)sizeof r) {
        IntakeMsg m; m.r = r; m.valid = validReq(r) ? 1 : 0;
        if (write(wfd, &m, sizeof m) != (ssize_t)sizeof m) break;
    }
    return 0;
}

// ------------------------------------------------------------------ signals
// LockdownThread (extra feature): waits for SIGTSTP with sigwait(). The signal is blocked
// in every thread, so only this thread receives it. Taking the write lock waits until
// every in-flight transaction has finished (no transfer is ever left half-done) and
// stops new ones from starting. Then the whole process suspends itself with SIGSTOP.
static void* lockdownThread(void*) {
    sigset_t set; sigemptyset(&set); sigaddset(&set, SIGTSTP);
    int sig;
    while (sigwait(&set, &sig) == 0) {
        logLine("LOCKDOWN order received: waiting for in-flight transactions");
        pthread_rwlock_wrlock(&g_ckpt);
        logLine("LOCKDOWN: ledger is consistent (no transfer half-done), suspending");
        raise(SIGSTOP);                                  // the whole process stops here
        pthread_rwlock_unlock(&g_ckpt);
        logLine("LOCKDOWN lifted: resumed");
    }
    return nullptr;
}

static void onSigint(int)  { g_stop = 1; }
static void onSigalrm(int) { g_ckptDue = 1; alarm(CHECKPOINT_SECS); }

// ------------------------------------------------------------------ experiment
static std::vector<TxRequest> g_benchTx;
static std::atomic<int>       g_benchNext(0);

static void* benchWorker(void* a) {
    int slot = (int)(intptr_t)a;
    while (true) {
        int i = g_benchNext++;
        if (i >= (int)g_benchTx.size()) break;
        TxResult res;
        doTransaction(slot, g_benchTx[i], res);
    }
    return nullptr;
}
static double nowSec() {
    timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}
static int benchMain(Algo algo, int n) {
    initLedger();
    g_algo = algo; g_workUs = 1000;
    srand(7);
    for (int i = 0; i < n; i++) {
        TxRequest r{};
        r.txId = i + 1; r.type = TX_TRANSFER; r.amount = 10;
        r.srcAcc = rand() % NUM_ACCOUNTS;
        do { r.dstAcc = rand() % NUM_ACCOUNTS; } while (r.dstAcc == r.srcAcc);
        g_benchTx.push_back(r);
    }
    pthread_t th[MAX_SLOTS];
    double t0 = nowSec();
    for (int i = 0; i < MAX_SLOTS; i++) pthread_create(&th[i], nullptr, benchWorker, (void*)(intptr_t)i);
    for (int i = 0; i < MAX_SLOTS; i++) pthread_join(th[i], nullptr);
    double secs = nowSec() - t0;
    long total = 0; for (int i = 0; i < NUM_ACCOUNTS; i++) total += g_balance[i];
    if (total != (long)NUM_ACCOUNTS * INIT_BALANCE) fprintf(stderr, "INTEGRITY ERROR total=%ld\n", total);
    int rb = g_rollbacks.load();
    printf("%s,%d,%.1f,%d,%.1f,%d\n", algo == ALGO_BANKER ? "banker" : "waitdie", n,
           n / secs, rb, 100.0 * rb / (n + rb), g_delays.load());
    return 0;
}

// ------------------------------------------------------------------ main
static void waitSlot() {                              // sem_wait that survives signals
    while (sem_wait(&g_slots) != 0) {
        if (errno != EINTR) break;
        maybeCheckpoint();
        if (g_stop) break;
    }
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--intake") return intakeMain(atoi(argv[2]));
    if (argc == 4 && std::string(argv[1]) == "--bench")
        return benchMain(std::string(argv[2]) == "banker" ? ALGO_BANKER : ALGO_WAITDIE, atoi(argv[3]));

    const char* env = getenv("LEDGER_ALGO");
    if (env && std::string(env) == "banker") g_algo = ALGO_BANKER;
    initLedger();
    sem_init(&g_slots, 0, QUEUE_SLOTS);

    struct sigaction sa{};
    sigemptyset(&sa.sa_mask); sa.sa_flags = 0;       // no SA_RESTART: read() sees EINTR
    sa.sa_handler = onSigint;  sigaction(SIGINT,  &sa, nullptr);
    sa.sa_handler = onSigalrm; sigaction(SIGALRM, &sa, nullptr);

    int pfd[2];
    if (pipe(pfd) < 0) { perror("pipe"); return 1; }
    pid_t intake = fork();
    if (intake == 0) {                                // fork + exec
        close(pfd[0]);
        char fdstr[16]; snprintf(fdstr, sizeof fdstr, "%d", pfd[1]);
        execl("/proc/self/exe", "ledger_engine", "--intake", fdstr, (char*)nullptr);
        perror("execl intake"); _exit(127);
    }
    close(pfd[1]);

    // Extra feature: block SIGTSTP in this thread (and in every thread created after
    // this point). The intake child was forked BEFORE this, so it still stops normally.
    sigset_t tstp; sigemptyset(&tstp); sigaddset(&tstp, SIGTSTP);
    pthread_sigmask(SIG_BLOCK, &tstp, nullptr);

    pthread_attr_t at; pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, STACK_BYTES);      // non-default attribute
    pthread_t workers[LIVE_WORKERS], audit;
    for (int i = 0; i < LIVE_WORKERS; i++)
        pthread_create(&workers[i], &at, txWorkerThread, (void*)(intptr_t)i);
    pthread_create(&audit, &at, auditSyncThread, nullptr);
    pthread_attr_destroy(&at);
    pthread_attr_t lat; pthread_attr_init(&lat);
    pthread_attr_setdetachstate(&lat, PTHREAD_CREATE_DETACHED);
    pthread_t ld; pthread_create(&ld, &lat, lockdownThread, nullptr);
    pthread_attr_destroy(&lat);

    alarm(CHECKPOINT_SECS);
    logLine("ledger running, intake pid %d, deadlock algorithm: %s", intake,
            g_algo == ALGO_BANKER ? "BANKER'S" : "WAIT-DIE");

    IntakeMsg m;
    while (!g_stop) {
        maybeCheckpoint();
        ssize_t n = read(pfd[0], &m, sizeof m);
        if (n == (ssize_t)sizeof m) {
            if (!m.valid) {                           // rejected before touching the ledger
                TxResult res{};
                res.txId = m.r.txId; res.srcAcc = m.r.srcAcc; res.dstAcc = m.r.dstAcc;
                res.amount = m.r.amount; res.type = m.r.type; res.terminalId = m.r.terminalId;
                res.status = TX_REJECTED; res.newBalance = -1; res.timestampMs = nowMs();
                g_rejected++; pushAudit(res);
                logLine("tx %d INVALID request rejected", m.r.txId);
                continue;
            }
            waitSlot();
            if (g_stop) break;
            pthread_mutex_lock(&g_qLock);
            g_queue.push_back(m.r);
            pthread_cond_signal(&g_qCond);
            pthread_mutex_unlock(&g_qLock);
        } else if (n < 0 && errno == EINTR) continue;
        else break;
    }

    logLine("shutting down: draining queue");
    pthread_mutex_lock(&g_qLock); g_workersStop = true; pthread_cond_broadcast(&g_qCond);
    pthread_mutex_unlock(&g_qLock);
    for (int i = 0; i < LIVE_WORKERS; i++) pthread_join(workers[i], nullptr);
    pthread_mutex_lock(&g_aLock); g_auditStop = true; pthread_cond_broadcast(&g_aCond);
    pthread_mutex_unlock(&g_aLock);
    pthread_join(audit, nullptr);
    writeCheckpoint("final flush");

    close(pfd[0]);
    kill(intake, SIGTERM);
    waitpid(intake, nullptr, 0);                      // reap the intake child
    if (g_dropped) logLine("note: %d audit records dropped (M3 not reading)", g_dropped.load());
    return 0;
}
