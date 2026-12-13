// master - supervisor of the whole banking application
//  * creates the 3 FIFOs, starts the 3 modules (fork + exec), reaps them (waitpid)
//  * EXTRA FEATURE: puts the ATM and ledger programs in one BRANCH PROCESS GROUP
//      SIGUSR1 -> LOCKDOWN : killpg(group, SIGTSTP)  (suspend the whole branch)
//      SIGUSR2 -> RESUME   : killpg(group, SIGCONT)
//    The fraud monitor stays OUTSIDE the group (it keeps watching during a lockdown)
//  * SIGINT / SIGTERM -> clean shutdown of everything

#include "common.h"
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <csignal>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#define PGID_FILE "/tmp/branch_pgid"

static volatile sig_atomic_t g_stop = 0;        // SIGINT / SIGTERM
static volatile sig_atomic_t g_lockReq = 0;     // SIGUSR1
static volatile sig_atomic_t g_resumeReq = 0;   // SIGUSR2
static void onSigint(int)  { g_stop = 1; }      // handlers only set flags
static void onSigusr1(int) { g_lockReq = 1; }
static void onSigusr2(int) { g_resumeReq = 1; }

struct Child {
    std::string name;
    std::string path;
    pid_t pid;
    bool  inBranch;     // member of the branch process group?
};

int main() {
    // 1. Create FIFOs (remove stale ones first)
    const char* fifos[] = { FIFO_ATM_TX, FIFO_TX_AUDIT, FIFO_FRAUD_ALERT };
    for (const char* f : fifos) {
        unlink(f);
        if (mkfifo(f, 0666) < 0) { perror("mkfifo"); return 1; }
    }

    // 2. Signal handlers (no SA_RESTART, so sleeping calls wake up)
    struct sigaction sa{};
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sa.sa_handler = onSigint;  sigaction(SIGINT,  &sa, nullptr);
                               sigaction(SIGTERM, &sa, nullptr);
    sa.sa_handler = onSigusr1; sigaction(SIGUSR1, &sa, nullptr);
    sa.sa_handler = onSigusr2; sigaction(SIGUSR2, &sa, nullptr);

    // 3. Spawn children (fork + exec). The first branch member becomes group leader.
    std::vector<Child> kids = {
        { "ledger_engine", "./ledger_engine", -1, true  },
        { "audit_daemon",  "./audit_daemon",  -1, false },   // security monitor: outside
        { "atm_kiosk",     "./atm_kiosk",     -1, true  },
    };

    pid_t branchPgid = 0;
    int alive = 0;
    for (auto& c : kids) {
        pid_t pid = fork();
        if (pid < 0) { perror("fork"); g_stop = 1; break; }
        if (pid == 0) {
            if (c.inBranch) setpgid(0, branchPgid);          // 0 = new group (leader)
            execl(c.path.c_str(), c.name.c_str(), (char*)nullptr);
            perror("execl");
            _exit(127);
        }
        c.pid = pid;
        alive++;
        if (c.inBranch) {
            if (branchPgid == 0) {                           // first member = leader
                branchPgid = pid;
                setenv("BRANCH_PGID", std::to_string(pid).c_str(), 1);   // children inherit it
                FILE* f = fopen(PGID_FILE, "w");
                if (f) { fprintf(f, "%d\n", (int)pid); fclose(f); }
            }
            setpgid(pid, branchPgid);                        // parent does it too (no race)
        }
        std::cout << "[master] started " << c.name << " pid=" << pid
                  << (c.inBranch ? "  (branch group " : "  (outside the branch group")
                  << (c.inBranch ? std::to_string(branchPgid) + ")" : ")") << "\n";
    }

    // 4. Supervise: reap children, react to signals
    bool locked = false, broadcast = false;
    int64_t lockT0 = 0;
    while (alive > 0) {
        if (g_lockReq) {
            g_lockReq = 0;
            if (!locked && branchPgid > 0) {
                lockT0 = nowMs();
                if (killpg(branchPgid, SIGTSTP) == 0) {
                    locked = true;
                    std::cout << "[master] LOCKDOWN: SIGTSTP sent to branch process group "
                              << branchPgid << "\n" << std::flush;
                } else perror("killpg lockdown");
            }
        }
        if (g_resumeReq) {
            g_resumeReq = 0;
            if (branchPgid > 0 && killpg(branchPgid, SIGCONT) == 0) {   // also resumes a lockdown
                locked = false;                                        // ordered by the fraud monitor
                lockT0 = 0;
                std::cout << "[master] RESUME: SIGCONT sent to branch process group "
                          << branchPgid << "\n" << std::flush;
            }
        }
        if (g_stop && !broadcast) {
            std::cout << "\n[master] shutting down, sending SIGINT to children\n";
            if (branchPgid > 0) { killpg(branchPgid, SIGCONT); locked = false; }  // stopped processes
            for (auto& c : kids)                                           // cannot handle SIGINT
                if (c.pid > 0) kill(c.pid, SIGINT);
            broadcast = true;
        }

        int status = 0;
        pid_t done = waitpid(-1, &status, WNOHANG | WUNTRACED | WCONTINUED);
        if (done > 0) {
            for (auto& c : kids) {
                if (c.pid != done) continue;
                if (WIFSTOPPED(status)) {
                    if (!locked) { locked = true; lockT0 = 0; }        // lockdown started by someone else
                    if (lockT0 > 0)
                        std::cout << "[master] " << c.name << " SUSPENDED (+" << (nowMs() - lockT0)
                                  << " ms after the lockdown order)\n" << std::flush;
                    else
                        std::cout << "[master] " << c.name
                                  << " SUSPENDED (lockdown ordered by the fraud monitor)\n" << std::flush;
                } else if (WIFCONTINUED(status)) {
                    std::cout << "[master] " << c.name << " resumed\n" << std::flush;
                } else {
                    std::cout << "[master] " << c.name << " exited\n";
                    c.pid = -1;
                    alive--;
                }
            }
        } else if (done < 0 && errno != EINTR) {
            break;
        } else {
            usleep(10000);   // 10 ms
        }
    }

    // 5. Cleanup
    for (const char* f : fifos) unlink(f);
    unlink(PGID_FILE);
    std::cout << "[master] FIFOs removed, bye\n";
    return 0;
}
