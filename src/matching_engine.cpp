#include "matching_engine.h"

#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace exchange {

MatchingEngine::MatchingEngine(uint16_t num_symbols, size_t queue_capacity, size_t max_orders_per_book)
    : m_input_queue(queue_capacity),
      m_output_queue(queue_capacity) {
    m_books.reserve(num_symbols);
    for (uint16_t i = 0; i < num_symbols; ++i) {
        m_books.emplace_back(i, max_orders_per_book);
    }
}

MatchingEngine::~MatchingEngine() {
    stop();
}

void MatchingEngine::start() {
    if (m_running.load(std::memory_order_relaxed)) return;
    
    m_running.store(true, std::memory_order_release);
    m_matching_thread = std::thread(&MatchingEngine::matching_loop, this);
}

void MatchingEngine::stop() {
    if (!m_running.load(std::memory_order_relaxed)) return;
    
    m_running.store(false, std::memory_order_release);
    if (m_matching_thread.joinable()) {
        m_matching_thread.join();
    }
}

size_t MatchingEngine::active_orders_count(uint16_t symbol_id) const {
    if (symbol_id < m_books.size()) {
        return m_books[symbol_id].active_orders_count();
    }
    return 0;
}

void MatchingEngine::matching_loop() {
    // Attempt to set thread priority to highest for lower latency
#if defined(_MSC_VER)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#endif

    OrderRequest req;
    std::vector<ExecutionReport> temp_reports;
    temp_reports.reserve(256); // Pre-allocate to prevent vector resizing

    while (m_running.load(std::memory_order_relaxed)) {
        if (m_input_queue.read(req)) {
            if (req.symbol_id < m_books.size()) {
                auto& book = m_books[req.symbol_id];
                
                switch (req.req_type) {
                    case RequestType::New: {
                        Order order{
                            req.order_id, 
                            req.price, 
                            req.qty, 
                            req.symbol_id, 
                            req.side, 
                            req.type
                        };
                        book.process_order(order, temp_reports);
                        break;
                    }
                    case RequestType::Cancel: {
                        book.cancel_order(req.order_id, temp_reports);
                        break;
                    }
                    case RequestType::Replace: {
                        book.replace_order(req.order_id, req.price, req.qty, temp_reports);
                        break;
                    }
                }
            } else {
                // Reject invalid symbol ID
                temp_reports.push_back(ExecutionReport{
                    req.order_id, 0, req.price, req.qty, 0, now_ns(),
                    req.symbol_id, req.side, ExecutionType::Reject, RejectReason::OrderNotFound, {0, 0, 0}
                });
            }

            // Write all generated execution reports to the output queue
            for (const auto& report : temp_reports) {
                while (!m_output_queue.write(report)) {
                    // Output queue is full: spin-wait or yield to let the publisher catch up
                    std::this_thread::yield();
                }
            }
            temp_reports.clear();
        } else {
            // Spin-wait optimization to keep latency extremely low, using CPU pause instruction
#if defined(_MSC_VER)
            _mm_pause();
#elif defined(__x86_64__) || defined(__i386__)
            asm volatile("pause" ::: "memory");
#else
            std::this_thread::yield();
#endif
        }
    }
}

} // namespace exchange
