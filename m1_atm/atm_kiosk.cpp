#include "common.h"
#include <csignal>
#include <unistd.h>
#include <iostream>

// STUB: placeholder so the project builds. Replace with the real module.
static volatile sig_atomic_t run = 1;
static void h(int) { run = 0; }

int main(int, char** argv) {
    signal(SIGINT, h);
    std::cout << argv[0] << " running, pid " << getpid() << "\n";
    while (run) sleep(1);
    std::cout << argv[0] << " exiting\n";
    return 0;
}
