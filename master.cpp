#include "common.h"
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <csignal>
#include <cerrno>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

static volatile sig_atomic_t g_stop = 0;
static void onSigint(int) { g_stop = 1; }   // handlers should only set a flag

struct Child {
    std::string name;
    std::string path;
    pid_t pid;
};

int main() {
    // 1. Create FIFOs (remove stale ones first)
    const char* fifos[] = { FIFO_ATM_TX, FIFO_TX_AUDIT, FIFO_FRAUD_ALERT };
    for (const char* f : fifos) {
        unlink(f);
        if (mkfifo(f, 0666) < 0) { perror("mkfifo"); return 1; }
    }

    // 2. SIGINT / SIGTERM handler
    struct sigaction sa{};
    sa.sa_handler = onSigint;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT,  &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    // 3. Spawn children (fork + exec)
    std::vector<Child> kids = {
        { "ledger_engine", "./ledger_engine", -1 },
        { "audit_daemon",  "./audit_daemon",  -1 },
        { "atm_kiosk",     "./atm_kiosk",     -1 },
    };

    int alive = 0;
    for (auto& c : kids) {
        pid_t pid = fork();
        if (pid < 0) { perror("fork"); g_stop = 1; break; }
        if (pid == 0) {
            execl(c.path.c_str(), c.name.c_str(), (char*)nullptr);
            perror("execl");          // only reached if exec failed
            _exit(127);
        }
        c.pid = pid;
        alive++;
        std::cout << "[master] started " << c.name << " pid=" << pid << "\n";
    }

    // 4. Supervise: reap children, react to Ctrl+C
    bool broadcast = false;
    while (alive > 0) {
        if (g_stop && !broadcast) {
            std::cout << "\n[master] shutting down, sending SIGINT to children\n";
            for (auto& c : kids)
                if (c.pid > 0) kill(c.pid, SIGINT);
            broadcast = true;
        }

        int status = 0;
        pid_t done = waitpid(-1, &status, WNOHANG);
        if (done > 0) {
            for (auto& c : kids)
                if (c.pid == done) {
                    std::cout << "[master] " << c.name << " exited\n";
                    c.pid = -1;
                }
            alive--;
        } else if (done < 0 && errno != EINTR) {
            break;
        } else {
            usleep(100000);   // 100 ms
        }
    }

    // 5. Cleanup
    for (const char* f : fifos) unlink(f);
    std::cout << "[master] FIFOs removed, bye\n";
    return 0;
}
