#ifndef COMMON_H
#define COMMON_H

#include <cstdint>
#include <chrono>

// ---- FIFO paths (from your Deliverable 1, section 5) ----
#define FIFO_ATM_TX      "/tmp/atm_tx_fifo"      // M1 -> M2
#define FIFO_TX_AUDIT    "/tmp/tx_audit_fifo"    // M2 -> M3
#define FIFO_FRAUD_ALERT "/tmp/fraud_alert_fifo" // M3 -> M1

// ---- Bank settings ----
#define NUM_ACCOUNTS  10
#define INIT_BALANCE  5000

enum TxType   { TX_DEPOSIT = 0, TX_WITHDRAW = 1, TX_TRANSFER = 2 };
enum TxStatus { TX_COMMITTED = 0, TX_REJECTED = 1 };

// M1 -> M2 : validated ATM request
struct TxRequest {
    int32_t txId;
    int32_t srcAcc;
    int32_t dstAcc;      // only used for transfers
    int32_t amount;
    int32_t type;        // TxType
    int32_t terminalId;
    int32_t priority;    // 0 = normal, 1 = VIP/emergency (used by M1 scheduling)
};

// M2 -> M3 : result of a transaction
struct TxResult {
    int32_t txId;
    int32_t srcAcc;
    int32_t dstAcc;
    int32_t amount;
    int32_t type;
    int32_t terminalId;
    int32_t status;      // TxStatus
    int32_t newBalance;
    int64_t timestampMs;
};

// M3 -> M1 : freeze order
struct FreezeMsg {
    int32_t accountId;
    int32_t terminalId;
    int32_t riskScore;
};

inline int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(
        steady_clock::now().time_since_epoch()).count();
}

#endif
