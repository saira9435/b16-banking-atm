// M1 - ATM Terminals (atm_kiosk)
//
//  worker process --(unnamed pipe: card/PIN stream)--> reader (main thread)
//  reader --> ready queue --> dispatcher (Priority or Round Robin)
//  dispatcher --> detached SessionThread (counting semaphore: max 4 sessions)
//  SessionThread --> checks lock/freeze/PIN --> TxRequest to /tmp/atm_tx_fifo
//  withdrawals --> detached DispenseThread (mutex on the cash tray)
//  FraudListener thread <-- /tmp/fraud_alert_fifo  (freeze orders from M3)
//  SIGUSR1 locks a terminal, SIGHUP unlocks all, SIGINT shuts down
//
//  Modes:  ./atm_kiosk                 normal (started by master)
//          ./atm_kiosk --bench prio|rr N   scheduling experiment, prints CSV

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
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <set>
#include <string>
#include <vector>

#define MAX_SESSIONS   4
#define NUM_TERMINALS  3
#define BENCH_SERVICE_US 20000   // 20 ms of work per request in the experiment

// ---------------------------------------------------------------- data types
struct CardEvent {            // worker -> kiosk (through the unnamed pipe)
    int32_t terminalId;       // 1..3
    int32_t account;
    int32_t pin;
    int32_t type;             // TxType
    int32_t dstAcc;
    int32_t amount;
    int32_t priority;         // 0 normal, 1 VIP/emergency
};

struct Queued {               // a request waiting for a free session
    CardEvent ev;
    int64_t   arrivalMs;
};

enum Policy { POLICY_PRIORITY = 0, POLICY_RR = 1 };

// ---------------------------------------------------------------- globals
static sem_t           g_sessions;                          // counting semaphore (4)
static pthread_mutex_t g_tray  = PTHREAD_MUTEX_INITIALIZER; // cash dispenser tray
static pthread_mutex_t g_log   = PTHREAD_MUTEX_INITIALIZER; // tidy printing
static pthread_mutex_t g_qLock = PTHREAD_MUTEX_INITIALIZER; // protects g_ready
static pthread_cond_t  g_qCond = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t g_frozenLock = PTHREAD_MUTEX_INITIALIZER;

static std::deque<Queued> g_ready;
static std::set<int>      g_frozen;          // frozen account ids (from M3)
static int                g_rrLast = 0;      // last terminal served by Round Robin
static Policy             g_policy = POLICY_PRIORITY;
static std::atomic<int>   g_nextTx(1);
static int                g_txFifo = -1;

static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_termLocked[NUM_TERMINALS + 1];  // index 1..3
static volatile sig_atomic_t g_sigTerminal = 1;                // which one SIGUSR1 locks

static int correctPin(int account) { return 1000 + account; }  // demo PINs

static void logLine(const char* fmt, ...) {
    pthread_mutex_lock(&g_log);
    printf("[atm] ");
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    printf("\n"); fflush(stdout);
    pthread_mutex_unlock(&g_log);
}

// ---------------------------------------------------------------- algorithms
// Both policies pick the next request out of q and remove it.
// PRIORITY    : highest priority first (VIP before normal); oldest wins a tie.
// ROUND ROBIN : take turns between terminals 1,2,3,1,2,3... (oldest of that terminal).
static Queued pickNext(std::deque<Queued>& q, Policy p, int& rrLast) {
    size_t idx = 0;
    if (p == POLICY_PRIORITY) {
        for (size_t i = 1; i < q.size(); i++)
            if (q[i].ev.priority > q[idx].ev.priority) idx = i;
    } else {
        bool found = false;
        for (int k = 0; k < NUM_TERMINALS && !found; k++) {
            int t = ((rrLast + k) % NUM_TERMINALS) + 1;
            for (size_t i = 0; i < q.size(); i++)
                if (q[i].ev.terminalId == t) { idx = i; rrLast = t; found = true; break; }
        }
    }
    Queued out = q[idx];
    q.erase(q.begin() + idx);
    return out;
}

// ---------------------------------------------------------------- worker process
// Child created by fork+exec. Simulates customers arriving at the ATMs.
static int workerMain(int wfd) {
    srand(time(nullptr) ^ getpid());
    while (true) {
        CardEvent e;
        e.terminalId = 1 + rand() % NUM_TERMINALS;
        e.account    = rand() % NUM_ACCOUNTS;
        e.pin        = (rand() % 10 == 0) ? 9999 : correctPin(e.account);  // 10% wrong
        e.type       = rand() % 3;
        e.dstAcc     = (e.account + 1 + rand() % (NUM_ACCOUNTS - 1)) % NUM_ACCOUNTS;
        e.amount     = 50 * (1 + rand() % 10);
        e.priority   = (rand() % 10 == 0) ? 1 : 0;
        if (write(wfd, &e, sizeof e) != (ssize_t)sizeof e) return 0;   // parent gone
        usleep(50000 + rand() % 100000);
    }
}

// ---------------------------------------------------------------- threads
static void* dispenseThread(void* arg) {            // DETACHED
    int amount = *(int*)arg; delete (int*)arg;
    pthread_mutex_lock(&g_tray);                    // one customer at the tray
    logLine("dispensing $%d ...", amount);
    usleep(150000);
    pthread_mutex_unlock(&g_tray);
    sem_post(&g_sessions);                          // customer leaves -> free slot
    return nullptr;
}

static void* sessionThread(void* arg) {             // DETACHED; slot already taken
    Queued s = *(Queued*)arg; delete (Queued*)arg;
    CardEvent& e = s.ev;
    int active; sem_getvalue(&g_sessions, &active);
    logLine("session: term %d acc %d %s waited %ld ms (active %d)",
            e.terminalId, e.account, e.priority ? "VIP" : "   ",
            (long)(nowMs() - s.arrivalMs), MAX_SESSIONS - active);

    if (g_termLocked[e.terminalId]) {
        logLine("term %d is LOCKED -> request refused", e.terminalId);
        sem_post(&g_sessions); return nullptr;
    }
    pthread_mutex_lock(&g_frozenLock);
    bool frozen = g_frozen.count(e.account) > 0;
    pthread_mutex_unlock(&g_frozenLock);
    if (frozen) {
        logLine("acc %d is FROZEN -> request refused", e.account);
        sem_post(&g_sessions); return nullptr;
    }

    usleep(600000);                                 // customer uses the keypad

    if (e.pin != correctPin(e.account)) {
        logLine("acc %d: WRONG PIN", e.account);
        sem_post(&g_sessions); return nullptr;
    }

    TxRequest r;
    r.txId = g_nextTx++;  r.srcAcc = e.account;  r.dstAcc = e.dstAcc;
    r.amount = e.amount;  r.type = e.type;
    r.terminalId = e.terminalId;  r.priority = e.priority;
    write(g_txFifo, &r, sizeof r);                  // M1 -> M2
    logLine("tx %d sent to ledger", r.txId);

    if (e.type == TX_WITHDRAW) {
        pthread_attr_t at; pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_t t;
        pthread_create(&t, &at, dispenseThread, new int(e.amount));
        pthread_attr_destroy(&at);
    } else {
        sem_post(&g_sessions);
    }
    return nullptr;
}

static void spawnSession(const Queued& q) {
    pthread_attr_t at; pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    pthread_create(&t, &at, sessionThread, new Queued(q));
    pthread_attr_destroy(&at);
}

// Dispatcher: whenever a session slot is free, pick the next request by policy.
static void* dispatcherThread(void*) {
    while (true) {
        sem_wait(&g_sessions);                      // wait for a free slot FIRST
        pthread_mutex_lock(&g_qLock);
        while (g_ready.empty()) pthread_cond_wait(&g_qCond, &g_qLock);
        Queued q = pickNext(g_ready, g_policy, g_rrLast);
        pthread_mutex_unlock(&g_qLock);
        spawnSession(q);
    }
    return nullptr;
}

// FraudListener: reads freeze orders sent by M3 through /tmp/fraud_alert_fifo.
static void* fraudListener(void*) {
    int fd = open(FIFO_FRAUD_ALERT, O_RDWR);
    if (fd < 0) { perror("open fraud_alert_fifo"); return nullptr; }
    FreezeMsg m;
    while (read(fd, &m, sizeof m) == (ssize_t)sizeof m) {
        pthread_mutex_lock(&g_frozenLock);
        g_frozen.insert(m.accountId);
        pthread_mutex_unlock(&g_frozenLock);
        logLine("FRAUD ORDER: freeze acc %d (term %d, risk %d)",
                m.accountId, m.terminalId, m.riskScore);
        if (m.riskScore >= 90 && m.terminalId >= 1 && m.terminalId <= NUM_TERMINALS) {
            g_sigTerminal = m.terminalId;
            kill(getpid(), SIGUSR1);                // compromised terminal -> lock it
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------- signals
// LockdownThread (extra feature): waits for SIGTSTP with sigwait(). The signal is blocked
// in every thread, so only this thread receives it. A cash dispense that is already
// running is allowed to finish (we wait for the tray mutex), then the terminals are
// locked and the whole process suspends itself with SIGSTOP.
static void* lockdownThread(void*) {
    sigset_t set; sigemptyset(&set); sigaddset(&set, SIGTSTP);
    int sig;
    while (sigwait(&set, &sig) == 0) {
        logLine("LOCKDOWN order received: waiting for the cash tray to finish");
        pthread_mutex_lock(&g_tray);
        sig_atomic_t saved[NUM_TERMINALS + 1];
        for (int i = 1; i <= NUM_TERMINALS; i++) { saved[i] = g_termLocked[i]; g_termLocked[i] = 1; }
        logLine("LOCKDOWN: tray secured, all terminals locked, suspending");
        raise(SIGSTOP);                                  // the whole process stops here
        for (int i = 1; i <= NUM_TERMINALS; i++) g_termLocked[i] = saved[i];
        pthread_mutex_unlock(&g_tray);
        logLine("LOCKDOWN lifted: resumed");
    }
    return nullptr;
}

static void onSigint(int) { g_stop = 1; }
static void onUsr1(int)   { g_termLocked[g_sigTerminal] = 1; }   // lock terminal
static void onHup(int)    { for (int i = 1; i <= NUM_TERMINALS; i++) g_termLocked[i] = 0; }

// ---------------------------------------------------------------- experiment
struct BenchCtx {
    std::deque<Queued> q;
    pthread_mutex_t lock;
    Policy policy;
    int rrLast;
    std::vector<double> allMs, vipMs;
};

static void* benchServer(void* a) {                 // one of the 4 "session slots"
    BenchCtx* c = (BenchCtx*)a;
    while (true) {
        pthread_mutex_lock(&c->lock);
        if (c->q.empty()) { pthread_mutex_unlock(&c->lock); break; }
        Queued x = pickNext(c->q, c->policy, c->rrLast);
        pthread_mutex_unlock(&c->lock);
        usleep(BENCH_SERVICE_US);
        double r = (double)(nowMs() - x.arrivalMs);
        pthread_mutex_lock(&c->lock);
        c->allMs.push_back(r);
        if (x.ev.priority) c->vipMs.push_back(r);
        pthread_mutex_unlock(&c->lock);
    }
    return nullptr;
}

static double average(const std::vector<double>& v) {
    if (v.empty()) return 0;
    double s = 0; for (double x : v) s += x;
    return s / v.size();
}

static int benchMain(Policy p, int n) {
    BenchCtx c; pthread_mutex_init(&c.lock, nullptr);
    c.policy = p; c.rrLast = 0;
    srand(42);                                       // same workload for both policies
    int64_t t0 = nowMs();
    for (int i = 0; i < n; i++) {
        Queued x{};
        x.ev.terminalId = 1 + rand() % NUM_TERMINALS;
        x.ev.priority   = (rand() % 10 == 0) ? 1 : 0;
        x.arrivalMs     = t0;                        // everyone arrives together (burst)
        c.q.push_back(x);
    }
    pthread_t th[MAX_SESSIONS];
    for (int i = 0; i < MAX_SESSIONS; i++) pthread_create(&th[i], nullptr, benchServer, &c);
    for (int i = 0; i < MAX_SESSIONS; i++) pthread_join(th[i], nullptr);
    printf("%s,%d,%.1f,%.1f\n", p == POLICY_PRIORITY ? "priority" : "roundrobin",
           n, average(c.allMs), average(c.vipMs));
    return 0;
}

// ---------------------------------------------------------------- main
int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--worker")
        return workerMain(atoi(argv[2]));
    if (argc == 4 && std::string(argv[1]) == "--bench")
        return benchMain(std::string(argv[2]) == "rr" ? POLICY_RR : POLICY_PRIORITY,
                         atoi(argv[3]));

    const char* env = getenv("ATM_POLICY");          // ATM_POLICY=rr ./master
    if (env && std::string(env) == "rr") g_policy = POLICY_RR;

    struct sigaction sa{};
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = onSigint; sigaction(SIGINT,  &sa, nullptr);   // no SA_RESTART
    sa.sa_flags = SA_RESTART;
    sa.sa_handler = onUsr1;   sigaction(SIGUSR1, &sa, nullptr);
    sa.sa_handler = onHup;    sigaction(SIGHUP,  &sa, nullptr);

    sem_init(&g_sessions, 0, MAX_SESSIONS);
    g_txFifo = open(FIFO_ATM_TX, O_RDWR);
    if (g_txFifo < 0) { perror("open atm_tx_fifo"); return 1; }

    int pfd[2];
    if (pipe(pfd) < 0) { perror("pipe"); return 1; }
    pid_t worker = fork();
    if (worker == 0) {                               // child: fork + exec
        close(pfd[0]);
        char fdstr[16]; snprintf(fdstr, sizeof fdstr, "%d", pfd[1]);
        execl("/proc/self/exe", "atm_kiosk", "--worker", fdstr, (char*)nullptr);
        perror("execl worker"); _exit(127);
    }
    close(pfd[1]);

    // Extra feature: block SIGTSTP in this thread (and so in every thread created after
    // this point). The worker child was forked BEFORE this, so it still stops normally.
    sigset_t tstp; sigemptyset(&tstp); sigaddset(&tstp, SIGTSTP);
    pthread_sigmask(SIG_BLOCK, &tstp, nullptr);

    pthread_attr_t at; pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_t t1, t2, t3;
    pthread_create(&t1, &at, dispatcherThread, nullptr);
    pthread_create(&t2, &at, fraudListener, nullptr);
    pthread_create(&t3, &at, lockdownThread, nullptr);
    pthread_attr_destroy(&at);

    logLine("kiosk running, worker pid %d, policy %s, my pid %d", worker,
            g_policy == POLICY_PRIORITY ? "PRIORITY" : "ROUND-ROBIN", getpid());

    CardEvent e;                                     // reader loop
    while (!g_stop) {
        ssize_t n = read(pfd[0], &e, sizeof e);
        if (n == (ssize_t)sizeof e) {
            pthread_mutex_lock(&g_qLock);
            g_ready.push_back(Queued{e, nowMs()});
            pthread_cond_signal(&g_qCond);
            pthread_mutex_unlock(&g_qLock);
        } else if (n < 0 && errno == EINTR) continue;
        else break;
    }

    logLine("shutting down");
    close(pfd[0]);
    kill(worker, SIGTERM);
    waitpid(worker, nullptr, 0);                     // reap the worker
    close(g_txFifo);
    return 0;
}
