CXX      = g++
CXXFLAGS = -std=c++17 -Wall -Wextra -pthread -g -I.

all: master atm_kiosk ledger_engine audit_daemon lockdown_bench

master: master.cpp common.h
	$(CXX) $(CXXFLAGS) master.cpp -o master

atm_kiosk: m1_atm/atm_kiosk.cpp common.h
	$(CXX) $(CXXFLAGS) m1_atm/atm_kiosk.cpp -o atm_kiosk

ledger_engine: m2_ledger/ledger_engine.cpp common.h
	$(CXX) $(CXXFLAGS) m2_ledger/ledger_engine.cpp -o ledger_engine

audit_daemon: m3_fraud/audit_daemon.cpp common.h
	$(CXX) $(CXXFLAGS) m3_fraud/audit_daemon.cpp -o audit_daemon

clean:
	rm -f master atm_kiosk ledger_engine audit_daemon /tmp/*_fifo

.PHONY: all clean
lockdown_bench: experiments/lockdown_bench.cpp
	$(CXX) $(CXXFLAGS) experiments/lockdown_bench.cpp -o lockdown_bench

lockdown_bench: experiments/lockdown_bench.cpp
	$(CXX) $(CXXFLAGS) experiments/lockdown_bench.cpp -o lockdown_bench

