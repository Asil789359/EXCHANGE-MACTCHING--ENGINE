#pragma once

#include "common.h"
#include "order_book.h"
#include "spsc_queue.h"
#include <vector>
#include <thread>
#include <atomic>

namespace exchange {

enum class RequestType : uint8_t {
    New = 0,
    Cancel = 1,
    Replace = 2
};

// Compact Request structure to pass to matching engine queue (32 bytes)
struct alignas(8) OrderRequest {
    uint64_t order_id;
    uint64_t price;
    uint32_t qty;
    uint16_t symbol_id;
    Side side;
    OrderType type;
    RequestType req_type;
    uint8_t padding[3]; // Padding to align size to 8-byte boundary
};

class MatchingEngine {
private:
    std::vector<OrderBook> m_books;
    
    // Lock-free queues for input requests and output execution reports
    SPSCQueue<OrderRequest> m_input_queue;
    SPSCQueue<ExecutionReport> m_output_queue;
    
    std::atomic<bool> m_running{false};
    std::thread m_matching_thread;

public:
    explicit MatchingEngine(uint16_t num_symbols, size_t queue_capacity = 1048576, size_t max_orders_per_book = 1048576);
    ~MatchingEngine();

    // Disable copy
    MatchingEngine(const MatchingEngine&) = delete;
    MatchingEngine& operator=(const MatchingEngine&) = delete;

    // Start background matching thread
    void start();

    // Stop background matching thread
    void stop();

    // Submit a request (called by Client/Gateway threads)
    inline bool submit_request(const OrderRequest& req) {
        return m_input_queue.write(req);
    }

    // Poll for execution reports (called by Publisher/Client threads)
    inline bool poll_report(ExecutionReport& report) {
        return m_output_queue.read(report);
    }

    // Utility metrics
    size_t input_queue_size() const { return m_input_queue.size(); }
    size_t output_queue_size() const { return m_output_queue.size(); }
    size_t active_orders_count(uint16_t symbol_id) const;

private:
    // Core thread loop running the matching work
    void matching_loop();
};

} // namespace exchange
