// M3 - Fraud Monitor (audit_daemon)
//
//  /tmp/tx_audit_fifo (from M2) --> StreamAnalyzer thread (SCHED_RR)
//        velocity rule + suspect-account table (mutex) + profile cache (LRU or FIFO)
//        --> alert buffer + binary semaphore "alert buffer ready"
//  AlertDispatcher thread (SCHED_RR)
//        --> /tmp/fraud_alert_fifo (freeze order to M1)
//        --> unnamed pipe --> logger child (fork+exec) --> /tmp/fraud_audit.log
//  SIGUSR2 = escalate (tighten) the velocity limit, SIGINT = close logs and exit
//
//  Modes:  ./audit_daemon                       normal (started by master)
//          ./audit_daemon --bench lru|fifo N    cache experiment, prints CSV
//  Env:    FRAUD_CACHE=fifo   (default is lru)

#include "common.h"
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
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
#include <list>
#include <map>
#include <string>

#define WINDOW_MS    4000      // sliding window for the velocity rule
#define BASE_LIMIT   6         // more than this many tx in the window = suspicious
#define MIN_LIMIT    2
#define CACHE_CAP    4         // profiles that fit in the fraud-rule cache
#define MISS_COST_US 2000      // pretend a cache miss needs a slow lookup
#define AUDIT_LOG    "/tmp/fraud_audit.log"

// ------------------------------------------------------------------ cache (Algorithm A/B)
enum CachePolicy { CACHE_LRU = 0, CACHE_FIFO = 1 };

// Remembers each account's "risk profile" (how many extra tx it is allowed).
// LRU : a hit moves the entry to the front; the victim is the least recently USED.
// FIFO: a hit changes nothing; the victim is the entry that arrived FIRST.
struct ProfileCache {
    CachePolicy policy;
    size_t cap;
    int missCostUs;
    std::list<int> order;                                   // front = newest in order
    std::map<int, std::pair<int, std::list<int>::iterator>> items;
    std::atomic<long> hits{0}, misses{0};

    ProfileCache(CachePolicy p, size_t c, int cost) : policy(p), cap(c), missCostUs(cost) {}

    int lookup(int acc) {
        auto it = items.find(acc);
        if (it != items.end()) {                            // HIT
            hits++;
            if (policy == CACHE_LRU) order.splice(order.begin(), order, it->second.second);
            return it->second.first;
        }
        misses++;                                           // MISS
        if (items.size() >= cap) {                          // evict the victim
            int victim = order.back();
            order.pop_back();
            items.erase(victim);
        }
        if (missCostUs) usleep(missCostUs);                 // slow lookup
        int tolerance = acc % 3;                            // account profile: 0..2 extra tx
        order.push_front(acc);
        items[acc] = std::make_pair(tolerance, order.begin());
        return tolerance;
    }
    double hitRatio() const {
        long h = hits.load(), m = misses.load();
        return (h + m) ? 100.0 * h / (h + m) : 0.0;
    }
};

// ------------------------------------------------------------------ shared state
struct Suspect {                     // one row of the shared suspect-account table
    std::deque<int64_t> times;       // arrival times of recent tx (sliding window)
    std::deque<int>     terms;       // terminal used by each of those tx
    bool frozen = false;
    int  total = 0;
};
struct Alert { int32_t acc, term, risk, count, limit; };
struct AlertRec { int64_t ts; int32_t acc, term, risk, count, limit; };   // dispatcher -> logger

static Suspect         g_table[NUM_ACCOUNTS];
static pthread_mutex_t g_suspectLock = PTHREAD_MUTEX_INITIALIZER;   // mutex on the table
static std::deque<Alert> g_alerts;                                  // alert buffer
static pthread_mutex_t g_alertLock = PTHREAD_MUTEX_INITIALIZER;
static sem_t           g_alertReady;                                // binary semaphore
static pthread_mutex_t g_log = PTHREAD_MUTEX_INITIALIZER;

static ProfileCache*   g_cache = nullptr;
static int             g_logFd = -1;                                // pipe to the logger
static bool            g_dispStop = false;
static std::atomic<int>  g_analyzed(0), g_frozenCount(0), g_dropped(0);
static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_escal = 0;                           // SIGUSR2 count

static void logLine(const char* fmt, ...) {
    pthread_mutex_lock(&g_log);
    printf("[fraud] ");
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    printf("\n"); fflush(stdout);
    pthread_mutex_unlock(&g_log);
}

static int currentBaseLimit() {
    int l = BASE_LIMIT - g_escal;
    return l < MIN_LIMIT ? MIN_LIMIT : l;
}

// ------------------------------------------------------------------ extra feature (M3 part)
// Coordinated multi-ATM attack: the SAME account used on 3 different terminals with at
// least 5 transactions inside one second. The response is a branch lockdown with ONE
// killpg() call, plus a saved incident history for the forensic replay.
#define ATTACK_WINDOW_MS   1000
#define ATTACK_MIN_TX      5
#define ATTACK_MIN_TERMS   3
#define ATTACK_COOLDOWN_MS 10000
#define RING_MAX           200
#define INCIDENT_FILE      "/tmp/incident_replay.log"
#define BRANCH_PGID_FILE   "/tmp/branch_pgid"

struct Event { int64_t t; int32_t txId, acc, term, type, amount, status; };
static std::deque<Event> g_ring;            // last RING_MAX transactions (guarded by g_suspectLock)
static int64_t           g_cooldownUntil = 0;

static void ringAdd(const TxResult& r, int64_t now) {
    g_ring.push_back(Event{now, r.txId, r.srcAcc, r.terminalId, r.type, r.amount, r.status});
    if (g_ring.size() > RING_MAX) g_ring.pop_front();
}

// caller holds g_suspectLock
static bool detectAttack(Suspect& s, int64_t now) {
    if (now < g_cooldownUntil) return false;
    int n = 0, distinct = 0;
    bool seen[8] = {false};
    for (size_t i = 0; i < s.times.size(); i++) {
        if (now - s.times[i] > ATTACK_WINDOW_MS) continue;
        n++;
        int t = s.terms[i];
        if (t >= 0 && t < 8 && !seen[t]) { seen[t] = true; distinct++; }
    }
    if (n >= ATTACK_MIN_TX && distinct >= ATTACK_MIN_TERMS) {
        g_cooldownUntil = now + ATTACK_COOLDOWN_MS;   // do not trigger again right away
        s.times.clear(); s.terms.clear();
        return true;
    }
    return false;
}

static pid_t branchGroup() {                 // the master tells us the branch group id
    const char* e = getenv("BRANCH_PGID");
    if (e && atoi(e) > 0) return (pid_t)atoi(e);
    FILE* f = fopen(BRANCH_PGID_FILE, "r");
    int v = 0;
    if (f) { if (fscanf(f, "%d", &v) != 1) v = 0; fclose(f); }
    return (pid_t)v;
}

static void triggerLockdown(int acc, int term) {
    std::deque<Event> copy;                  // 1. save the incident history (forensic log)
    pthread_mutex_lock(&g_suspectLock);
    copy = g_ring;
    pthread_mutex_unlock(&g_suspectLock);
    FILE* f = fopen(INCIDENT_FILE, "w");
    if (f) {
        fprintf(f, "# attack_account=%d terminal=%d\n", acc, term);
        for (const Event& e : copy)
            fprintf(f, "%lld %d %d %d %d %d %d\n", (long long)e.t, e.txId, e.acc, e.term,
                    e.type, e.amount, e.status);
        fclose(f);
    }
    pid_t pg = branchGroup();                // 2. suspend the whole branch with ONE call
    if (pg > 0 && killpg(pg, SIGTSTP) == 0)
        logLine("ATTACK on account %d from several terminals: LOCKDOWN ordered, killpg(%d, SIGTSTP)",
                acc, (int)pg);
    else
        logLine("ATTACK on account %d detected, but no branch group found (start with ./master)", acc);
    logLine("incident saved: %zu events in %s  (replay: ./audit_daemon --replay)",
            copy.size(), INCIDENT_FILE);
}

// ------------------------------------------------------------------ analysis (velocity rule)
static void analyze(const TxResult& r) {
    if (r.srcAcc < 0 || r.srcAcc >= NUM_ACCOUNTS) return;
    int tolerance = g_cache->lookup(r.srcAcc);               // profile (cache hit or miss)
    int64_t now = nowMs();
    g_analyzed++;

    pthread_mutex_lock(&g_suspectLock);
    ringAdd(r, now);                                         // forensic history
    Suspect& s = g_table[r.srcAcc];
    s.times.push_back(now);
    s.terms.push_back(r.terminalId);
    while (!s.times.empty() && now - s.times.front() > WINDOW_MS) {
        s.times.pop_front(); s.terms.pop_front();
    }
    s.total++;
    bool attack = detectAttack(s, now);                      // coordinated multi-ATM attack?
    int limit = currentBaseLimit() + tolerance;
    int count = (int)s.times.size();
    bool trigger = !s.frozen && count > limit;
    Alert a{};
    if (trigger) {
        s.frozen = true;
        int lastSecond = 0;
        for (int64_t t : s.times) if (now - t <= 1000) lastSecond++;
        a.acc = r.srcAcc; a.term = r.terminalId; a.count = count; a.limit = limit;
        a.risk = 50 + 10 * lastSecond;                       // fast bursts score higher
        if (a.risk > 100) a.risk = 100;
    }
    pthread_mutex_unlock(&g_suspectLock);

    if (trigger) {
        g_frozenCount++;
        pthread_mutex_lock(&g_alertLock);
        g_alerts.push_back(a);
        pthread_mutex_unlock(&g_alertLock);
        int v = 0; sem_getvalue(&g_alertReady, &v);
        if (v == 0) sem_post(&g_alertReady);                 // keep the semaphore binary
    }
    if (attack) triggerLockdown(r.srcAcc, r.terminalId);     // killpg() lockdown of the branch
}

// ------------------------------------------------------------------ threads
static void* analyzerThread(void*) {
    int fd = open(FIFO_TX_AUDIT, O_RDWR);
    if (fd < 0) { perror("open tx_audit_fifo"); return nullptr; }
    int lastEsc = 0;
    while (!g_stop) {
        if (g_escal != lastEsc) {
            lastEsc = g_escal;
            logLine("SIGUSR2: threshold escalated, base limit is now %d tx per %d ms",
                    currentBaseLimit(), WINDOW_MS);
        }
        pollfd p{fd, POLLIN, 0};
        if (poll(&p, 1, 200) <= 0) continue;
        TxResult r;
        if (read(fd, &r, sizeof r) == (ssize_t)sizeof r) analyze(r);
    }
    close(fd);
    return nullptr;
}

static void* dispatcherThread(void*) {
    int fd = open(FIFO_FRAUD_ALERT, O_RDWR | O_NONBLOCK);
    while (true) {
        while (sem_wait(&g_alertReady) == -1 && errno == EINTR) {}   // wait: alerts ready
        while (true) {                                               // drain the buffer
            pthread_mutex_lock(&g_alertLock);
            if (g_alerts.empty()) { pthread_mutex_unlock(&g_alertLock); break; }
            Alert a = g_alerts.front(); g_alerts.pop_front();
            pthread_mutex_unlock(&g_alertLock);

            FreezeMsg fm{a.acc, a.term, a.risk};                     // to M1
            if (fd < 0 || write(fd, &fm, sizeof fm) != (ssize_t)sizeof fm) g_dropped++;
            AlertRec rec{nowMs(), a.acc, a.term, a.risk, a.count, a.limit};
            if (g_logFd >= 0) write(g_logFd, &rec, sizeof rec);      // to the logger child
            logLine("ALERT: freeze acc %d (term %d, risk %d): %d tx in %d ms, limit %d",
                    a.acc, a.term, a.risk, a.count, WINDOW_MS, a.limit);
        }
        if (g_dispStop) break;
    }
    if (fd >= 0) close(fd);
    return nullptr;
}

// SCHED_RR attributes (needs root or CAP_SYS_NICE; otherwise we fall back)
static void makeRrAttr(pthread_attr_t* at) {
    pthread_attr_init(at);
    pthread_attr_setinheritsched(at, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(at, SCHED_RR);
    sched_param sp{}; sp.sched_priority = 10;
    pthread_attr_setschedparam(at, &sp);
}
static void startThread(pthread_t* t, void* (*fn)(void*), const char* name) {
    pthread_attr_t at; makeRrAttr(&at);
    int rc = pthread_create(t, &at, fn, nullptr);
    pthread_attr_destroy(&at);
    if (rc == 0) {
        int pol; sched_param sp;
        pthread_getschedparam(*t, &pol, &sp);
        logLine("%s started with %s (priority %d)", name,
                pol == SCHED_RR ? "SCHED_RR" : "other policy", sp.sched_priority);
        return;
    }
    logLine("%s: SCHED_RR not permitted (%s) -> using the default policy", name, strerror(rc));
    pthread_attr_t fb; pthread_attr_init(&fb);
    pthread_attr_setstacksize(&fb, 1024 * 1024);          // still a non-default attribute
    pthread_create(t, &fb, fn, nullptr);
    pthread_attr_destroy(&fb);
}

// ------------------------------------------------------------------ logger child
static int loggerMain(int rfd) {                      // runs after fork + exec
    signal(SIGINT, SIG_IGN);                          // exit only when the pipe closes
    FILE* f = fopen(AUDIT_LOG, "a");
    if (!f) { perror("fopen audit log"); return 1; }
    AlertRec r; int n = 0;
    while (read(rfd, &r, sizeof r) == (ssize_t)sizeof r) {
        fprintf(f, "t=%lld FREEZE acc=%d terminal=%d risk=%d (%d tx, limit %d)\n",
                (long long)r.ts, r.acc, r.term, r.risk, r.count, r.limit);
        fflush(f); n++;
    }
    fprintf(f, "--- log closed (%d alerts this run) ---\n", n);
    fclose(f);
    printf("[fraud-log] audit log closed (%d alerts written)\n", n);
    return 0;
}

// ------------------------------------------------------------------ forensic replay
//   ./audit_daemon --replay [speed]     speed 1 = real time, 10 = ten times faster
static int replayMain(double speed) {
    FILE* f = fopen(INCIDENT_FILE, "r");
    if (!f) { printf("[replay] no incident file (%s). Trigger an attack first.\n", INCIDENT_FILE); return 1; }
    if (speed <= 0) speed = 1;
    char line[256];
    int attackAcc = -1, attackTerm = 0;
    std::deque<Event> evs;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#') { sscanf(line, "# attack_account=%d terminal=%d", &attackAcc, &attackTerm); continue; }
        long long t; Event e;
        if (sscanf(line, "%lld %d %d %d %d %d %d", &t, &e.txId, &e.acc, &e.term, &e.type,
                   &e.amount, &e.status) == 7) { e.t = t; evs.push_back(e); }
    }
    fclose(f);
    printf("[replay] incident: attack on account %d (terminal %d), %zu events, speed x%.1f\n",
           attackAcc, attackTerm, evs.size(), speed);
    static const char* TN[] = { "DEPOSIT", "WITHDRAW", "TRANSFER" };
    int64_t t0 = evs.empty() ? 0 : evs.front().t, prev = t0;
    for (const Event& e : evs) {
        double gap = (double)(e.t - prev) / speed;            // milliseconds to wait
        if (gap > 1500) gap = 1500;                           // never wait more than 1.5 s
        if (gap > 0) usleep((useconds_t)(gap * 1000));
        prev = e.t;
        printf("[replay] +%6.2fs  tx %-5d term %d  acc %d  %-8s $%-4d %s%s\n",
               (e.t - t0) / 1000.0, e.txId, e.term, e.acc, TN[e.type >= 0 && e.type < 3 ? e.type : 0],
               e.amount, e.status == TX_COMMITTED ? "COMMITTED" : "REJECTED",
               e.acc == attackAcc ? "   <== ATTACK ACCOUNT" : "");
        fflush(stdout);
    }
    printf("[replay] end of incident\n");
    return 0;
}

// ------------------------------------------------------------------ signals
static void onSigint(int)  { g_stop = 1; }
static void onSigusr2(int) { g_escal = g_escal + 1; }

// ------------------------------------------------------------------ experiment
static int benchMain(CachePolicy p, int n) {
    ProfileCache c(p, CACHE_CAP, 0);                  // no sleeping in the experiment
    srand(11);                                        // same stream for both policies
    int hot[3] = {0, 1, 2};
    for (int i = 0; i < n; i++) {
        if (i % 50 == 0)                              // the "popular" accounts drift
            for (int k = 0; k < 3; k++) hot[k] = rand() % NUM_ACCOUNTS;
        int acc = (rand() % 10 < 8) ? hot[rand() % 3] : rand() % NUM_ACCOUNTS;
        c.lookup(acc);
    }
    printf("%s,%d,%.1f\n", p == CACHE_LRU ? "lru" : "fifo", n, c.hitRatio());
    return 0;
}

// ------------------------------------------------------------------ main
int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--logger") return loggerMain(atoi(argv[2]));
    if (argc == 4 && std::string(argv[1]) == "--bench")
        return benchMain(std::string(argv[2]) == "fifo" ? CACHE_FIFO : CACHE_LRU, atoi(argv[3]));

    if (argc >= 2 && std::string(argv[1]) == "--replay")
        return replayMain(argc >= 3 ? atof(argv[2]) : 1.0);

    const char* env = getenv("FRAUD_CACHE");
    CachePolicy pol = (env && std::string(env) == "fifo") ? CACHE_FIFO : CACHE_LRU;
    g_cache = new ProfileCache(pol, CACHE_CAP, MISS_COST_US);

    struct sigaction sa{};
    sigemptyset(&sa.sa_mask); sa.sa_flags = 0;
    sa.sa_handler = onSigint;  sigaction(SIGINT,  &sa, nullptr);
    sa.sa_flags = SA_RESTART;
    sa.sa_handler = onSigusr2; sigaction(SIGUSR2, &sa, nullptr);
    signal(SIGPIPE, SIG_IGN);

    sem_init(&g_alertReady, 0, 0);

    int pfd[2];
    if (pipe(pfd) < 0) { perror("pipe"); return 1; }
    pid_t logger = fork();
    if (logger == 0) {                                // fork + exec
        close(pfd[1]);
        char fdstr[16]; snprintf(fdstr, sizeof fdstr, "%d", pfd[0]);
        execl("/proc/self/exe", "audit_daemon", "--logger", fdstr, (char*)nullptr);
        perror("execl logger"); _exit(127);
    }
    close(pfd[0]);
    g_logFd = pfd[1];

    logLine("fraud monitor running, logger pid %d, cache %s, pid %d", logger,
            pol == CACHE_LRU ? "LRU" : "FIFO", getpid());
    pthread_t an, dp;
    startThread(&an, analyzerThread, "StreamAnalyzer");
    startThread(&dp, dispatcherThread, "AlertDispatcher");

    int tick = 0;
    while (!g_stop) {
        sleep(1);
        if (++tick % 10 == 0)
            logLine("stats: analyzed=%d frozen=%d cache(%s) hit ratio=%.1f%% limit=%d",
                    g_analyzed.load(), g_frozenCount.load(),
                    pol == CACHE_LRU ? "LRU" : "FIFO", g_cache->hitRatio(), currentBaseLimit());
    }

    logLine("shutting down");
    pthread_join(an, nullptr);
    pthread_mutex_lock(&g_alertLock); g_dispStop = true; pthread_mutex_unlock(&g_alertLock);
    sem_post(&g_alertReady);
    pthread_join(dp, nullptr);
    close(g_logFd);                                   // logger sees EOF and closes the log
    waitpid(logger, nullptr, 0);                      // reap the logger
    logLine("final: analyzed=%d frozen=%d cache(%s) hit ratio=%.1f%%", g_analyzed.load(),
            g_frozenCount.load(), pol == CACHE_LRU ? "LRU" : "FIFO", g_cache->hitRatio());
    return 0;
}
