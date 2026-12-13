// lockdown_bench - experiment for the extra feature (emergency branch lockdown)
//
//  N worker processes form ONE process group. Every worker repeats a two-step "transfer":
//        step 1: debit   ...short pause (money is "in flight")...   step 2: credit
//  The bench orders a lockdown with ONE killpg(group, SIGTSTP) and measures
//    * latency : time until all N workers are suspended (ms)
//    * torn    : workers suspended BETWEEN debit and credit (money lost in flight)
//
//  mode masked   : the worker blocks SIGTSTP with sigprocmask() during the two steps,
//                  so the lockdown waits until the transfer is complete
//  mode unmasked : no protection, SIGTSTP stops the worker wherever it is
//
//  usage:  ./lockdown_bench masked|unmasked N [trials]     prints one CSV line
//          mode,workers,avg_latency_ms,torn_pct,torn_total

#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

struct Slot { volatile long debit; volatile long credit; };   // shared between processes

static double nowMs() {
    timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

static void worker(Slot* s, bool masked) {
    sigset_t set; sigemptyset(&set); sigaddset(&set, SIGTSTP);
    while (true) {
        if (masked) sigprocmask(SIG_BLOCK, &set, nullptr);     // protect the transfer
        s->debit = s->debit + 1;                               // step 1: money leaves
        usleep(500);                                           // transfer in flight
        s->credit = s->credit + 1;                             // step 2: money arrives
        if (masked) sigprocmask(SIG_UNBLOCK, &set, nullptr);   // a pending lockdown acts HERE
        usleep(300);                                           // other work
    }
}

int main(int argc, char** argv) {
    if (argc < 3) { fprintf(stderr, "usage: %s masked|unmasked N [trials]\n", argv[0]); return 1; }
    bool masked = std::string(argv[1]) == "masked";
    int n = atoi(argv[2]);
    int trials = argc > 3 ? atoi(argv[3]) : 10;
    if (n < 1 || trials < 1) return 1;

    Slot* slots = (Slot*)mmap(nullptr, sizeof(Slot) * n, PROT_READ | PROT_WRITE,
                              MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    double sumLatency = 0; long torn = 0;

    for (int t = 0; t < trials; t++) {
        memset((void*)slots, 0, sizeof(Slot) * n);
        std::vector<pid_t> kids;
        pid_t pgid = 0;
        for (int i = 0; i < n; i++) {                          // fork N workers, one group
            pid_t p = fork();
            if (p == 0) { setpgid(0, pgid); worker(&slots[i], masked); _exit(0); }
            if (pgid == 0) pgid = p;
            setpgid(p, pgid);
            kids.push_back(p);
        }
        usleep(60000);                                         // let them run for a while

        double t0 = nowMs();
        killpg(pgid, SIGTSTP);                                 // THE LOCKDOWN: one call
        for (pid_t p : kids) { int st; waitpid(p, &st, WUNTRACED); }   // until all stopped
        sumLatency += nowMs() - t0;

        for (int i = 0; i < n; i++)                            // integrity check
            if (slots[i].debit != slots[i].credit) torn++;

        killpg(pgid, SIGKILL);                                 // clean up
        for (pid_t p : kids) waitpid(p, nullptr, 0);
    }
    printf("%s,%d,%.2f,%.1f,%ld\n", masked ? "masked" : "unmasked", n,
           sumLatency / trials, 100.0 * torn / ((double)n * trials), torn);
    munmap(slots, sizeof(Slot) * n);
    return 0;
}
