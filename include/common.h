#pragma once

#include <cstdint>
#include <chrono>

namespace exchange {

enum class Side : uint8_t {
    Buy = 0,
    Sell = 1
};

enum class OrderType : uint8_t {
    Limit = 0,
    Market = 1,
    IOC = 2,
    FOK = 3
};

enum class ExecutionType : uint8_t {
    New = 0,
    Trade = 1,
    Cancel = 2,
    Replace = 3,
    Reject = 4
};

enum class RejectReason : uint8_t {
    None = 0,
    DuplicateOrderId = 1,
    OrderNotFound = 2,
    InvalidPrice = 3,
    InvalidQty = 4,
    FOKCannotBeFilled = 5,
    InvalidReplacePriceOrQty = 6
};

// Compact Order structure (24 bytes)
struct alignas(8) Order {
    uint64_t order_id;
    uint64_t price;       // Price scaled by 10000 or cents (0 for Market)
    uint32_t qty;         // Quantity of the order
    uint16_t symbol_id;   // Instrument identifier
    Side side;
    OrderType type;
};

// Compact execution report for lock-free queue passing (48 bytes)
struct alignas(8) ExecutionReport {
    uint64_t order_id;
    uint64_t match_order_id; // ID of counterparty order if Trade
    uint64_t price;          // Price of fill or order price
    uint32_t qty;            // Quantity filled, remaining, or cancelled
    uint32_t cum_qty;        // Total quantity filled so far
    uint64_t timestamp_ns;   // Nanosecond timestamp of event
    uint16_t symbol_id;
    Side side;
    ExecutionType exec_type;
    RejectReason reject_reason;
    uint8_t padding[3];      // Padding to align to 8 bytes and keep size clean
};

inline uint64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::high_resolution_clock::now().time_since_epoch()
    ).count();
}

} // namespace exchange
