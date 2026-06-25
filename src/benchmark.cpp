#include "matching_engine.h"
#include <iostream>
#include <vector>
#include <algorithm>
#include <chrono>
#include <iomanip>
#include <thread>
#include <random>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

// Fast xorshift64 random generator to prevent RNG from being the benchmark bottleneck
struct Xorshift64 {
    uint64_t state;
    explicit Xorshift64(uint64_t seed = 88172645463325252ULL) : state(seed) {}
    
    uint64_t next() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
    
    // Random number in [min, max]
    uint64_t range(uint64_t min, uint64_t max) {
        return min + (next() % (max - min + 1));
    }
};

int main() {
    std::cout << "====================================================\n";
    std::cout << "      Exchange Matching Engine Benchmark Tool       \n";
    std::cout << "====================================================\n\n";

    constexpr size_t WARMUP_ORDERS = 500'000;
    constexpr size_t BENCHMARK_ORDERS = 5'000'000;
    constexpr size_t TOTAL_ORDERS = WARMUP_ORDERS + BENCHMARK_ORDERS;
    constexpr uint16_t SYMBOL_ID = 0; // Benchmarking a single symbol book

    // SPSC Queues capacity (power of 2)
    constexpr size_t QUEUE_CAPACITY = 2'097'152; 

    // Allocate timestamps to avoid memory operations in the critical path
    std::cout << "Pre-allocating memory for latency tracking...\n";
    auto* submit_times = new uint64_t[TOTAL_ORDERS + 1]();
    auto* completion_times = new uint64_t[TOTAL_ORDERS + 1]();

    // Create the Matching Engine
    // 1 Symbol, queue size 2.1M, book capacity 1M orders
    exchange::MatchingEngine engine(1, QUEUE_CAPACITY, 1'048'576);
    engine.start();
    std::cout << "Matching Engine started with dedicated thread.\n";

    // Track active orders to perform Cancels/Replaces
    // We use a small array representing active orders. We overwrite slots
    // randomly to simulate resting order lists.
    constexpr size_t ACTIVE_TRACK_SIZE = 32'768;
    auto* active_orders = new uint64_t[ACTIVE_TRACK_SIZE]();
    
    Xorshift64 rng(1337);

    // Atomic count for consumer thread progress
    std::atomic<size_t> processed_responses{0};
    std::atomic<bool> consumer_running{true};

    // Spawn consumer thread to read execution reports
    std::thread consumer_thread([&]() {
        exchange::ExecutionReport report;
        size_t responses = 0;
        
        while (consumer_running.load(std::memory_order_relaxed)) {
            if (engine.poll_report(report)) {
                uint64_t id = report.order_id;
                if (id >= 1 && id <= TOTAL_ORDERS) {
                    if (completion_times[id] == 0) {
                        completion_times[id] = exchange::now_ns();
                        responses++;
                        processed_responses.store(responses, std::memory_order_release);
                    }
                }
            } else {
#if defined(_MSC_VER)
                _mm_pause();
#elif defined(__x86_64__) || defined(__i386__)
                asm volatile("pause" ::: "memory");
#else
                std::this_thread::yield();
#endif
            }
        }
    });

    // ----------------------------------------------------
    // WARMUP PHASE
    // ----------------------------------------------------
    std::cout << "Starting Warmup Phase (" << WARMUP_ORDERS << " orders) to heat cache...\n";
    
    for (size_t i = 1; i <= WARMUP_ORDERS; ++i) {
        exchange::OrderRequest req{};
        req.order_id = i;
        req.symbol_id = SYMBOL_ID;
        
        // 70% Limit, 10% Market, 10% Cancel, 10% Replace
        uint64_t roll = rng.range(1, 100);
        if (roll <= 70) {
            req.req_type = exchange::RequestType::New;
            req.type = exchange::OrderType::Limit;
            req.side = (rng.next() % 2 == 0) ? exchange::Side::Buy : exchange::Side::Sell;
            req.price = rng.range(9'900, 10'100);
            req.qty = static_cast<uint32_t>(rng.range(1, 100));
            active_orders[i % ACTIVE_TRACK_SIZE] = i;
        } else if (roll <= 80) {
            req.req_type = exchange::RequestType::New;
            req.type = exchange::OrderType::Market;
            req.side = (rng.next() % 2 == 0) ? exchange::Side::Buy : exchange::Side::Sell;
            req.qty = static_cast<uint32_t>(rng.range(1, 50));
        } else if (roll <= 90) {
            // Cancel random order
            uint64_t target_id = active_orders[rng.range(0, ACTIVE_TRACK_SIZE - 1)];
            if (target_id != 0) {
                req.req_type = exchange::RequestType::Cancel;
                req.order_id = target_id;
                active_orders[target_id % ACTIVE_TRACK_SIZE] = 0; // Clear slot
            } else {
                // Fallback to limit order if no active order selected
                req.req_type = exchange::RequestType::New;
                req.type = exchange::OrderType::Limit;
                req.side = exchange::Side::Buy;
                req.price = 10'000;
                req.qty = 10;
                active_orders[i % ACTIVE_TRACK_SIZE] = i;
            }
        } else {
            // Replace random order
            uint64_t target_id = active_orders[rng.range(0, ACTIVE_TRACK_SIZE - 1)];
            if (target_id != 0) {
                req.req_type = exchange::RequestType::Replace;
                req.order_id = target_id;
                req.price = rng.range(9'900, 10'100);
                req.qty = static_cast<uint32_t>(rng.range(1, 80));
            } else {
                req.req_type = exchange::RequestType::New;
                req.type = exchange::OrderType::Limit;
                req.side = exchange::Side::Sell;
                req.price = 10'010;
                req.qty = 10;
                active_orders[i % ACTIVE_TRACK_SIZE] = i;
            }
        }

        submit_times[i] = exchange::now_ns();
        while (!engine.submit_request(req)) {
            std::this_thread::yield();
        }
    }

    // Wait for warmup responses to complete
    while (processed_responses.load(std::memory_order_acquire) < WARMUP_ORDERS) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::cout << "Warmup complete. Core is hot.\n\n";

    // ----------------------------------------------------
    // BENCHMARK PHASE
    // ----------------------------------------------------
    std::cout << "Starting Benchmark Phase (" << BENCHMARK_ORDERS << " orders)...\n";
    
    // Seed new generator state to make benchmark distinct
    rng = Xorshift64(424242); 

    auto start_time = std::chrono::high_resolution_clock::now();

    for (size_t i = WARMUP_ORDERS + 1; i <= TOTAL_ORDERS; ++i) {
        exchange::OrderRequest req{};
        req.order_id = i;
        req.symbol_id = SYMBOL_ID;
        
        // Distribution: 60% Limit, 15% Market, 10% Cancel, 10% Replace, 3% IOC, 2% FOK
        uint64_t roll = rng.range(1, 100);
        if (roll <= 60) {
            req.req_type = exchange::RequestType::New;
            req.type = exchange::OrderType::Limit;
            req.side = (rng.next() % 2 == 0) ? exchange::Side::Buy : exchange::Side::Sell;
            req.price = rng.range(9'950, 10'050);
            req.qty = static_cast<uint32_t>(rng.range(10, 100));
            active_orders[i % ACTIVE_TRACK_SIZE] = i;
        } else if (roll <= 75) {
            req.req_type = exchange::RequestType::New;
            req.type = exchange::OrderType::Market;
            req.side = (rng.next() % 2 == 0) ? exchange::Side::Buy : exchange::Side::Sell;
            req.qty = static_cast<uint32_t>(rng.range(10, 50));
        } else if (roll <= 85) {
            // Cancel
            uint64_t target_id = active_orders[rng.range(0, ACTIVE_TRACK_SIZE - 1)];
            if (target_id != 0 && target_id > WARMUP_ORDERS) {
                req.req_type = exchange::RequestType::Cancel;
                req.order_id = target_id;
                active_orders[target_id % ACTIVE_TRACK_SIZE] = 0;
            } else {
                // Fallback to limit buy
                req.req_type = exchange::RequestType::New;
                req.type = exchange::OrderType::Limit;
                req.side = exchange::Side::Buy;
                req.price = 10'000;
                req.qty = 20;
                active_orders[i % ACTIVE_TRACK_SIZE] = i;
            }
        } else if (roll <= 95) {
            // Replace
            uint64_t target_id = active_orders[rng.range(0, ACTIVE_TRACK_SIZE - 1)];
            if (target_id != 0 && target_id > WARMUP_ORDERS) {
                req.req_type = exchange::RequestType::Replace;
                req.order_id = target_id;
                req.price = rng.range(9'950, 10'050);
                req.qty = static_cast<uint32_t>(rng.range(5, 80));
            } else {
                // Fallback to limit sell
                req.req_type = exchange::RequestType::New;
                req.type = exchange::OrderType::Limit;
                req.side = exchange::Side::Sell;
                req.price = 10'001;
                req.qty = 20;
                active_orders[i % ACTIVE_TRACK_SIZE] = i;
            }
        } else if (roll <= 98) {
            // IOC (Immediate-Or-Cancel)
            req.req_type = exchange::RequestType::New;
            req.type = exchange::OrderType::IOC;
            req.side = (rng.next() % 2 == 0) ? exchange::Side::Buy : exchange::Side::Sell;
            req.price = (req.side == exchange::Side::Buy) ? 10'005 : 9'995;
            req.qty = static_cast<uint32_t>(rng.range(5, 100));
        } else {
            // FOK (Fill-Or-Kill)
            req.req_type = exchange::RequestType::New;
            req.type = exchange::OrderType::FOK;
            req.side = (rng.next() % 2 == 0) ? exchange::Side::Buy : exchange::Side::Sell;
            req.price = (req.side == exchange::Side::Buy) ? 10'010 : 9'990;
            req.qty = static_cast<uint32_t>(rng.range(10, 50));
        }

        submit_times[i] = exchange::now_ns();
        while (!engine.submit_request(req)) {
            // Yield if input queue is temporarily full
            std::this_thread::yield();
        }
    }

    // Wait for the consumer to finish processing all responses
    std::cout << "Waiting for matching engine to process outstanding orders...\n";
    while (processed_responses.load(std::memory_order_acquire) < TOTAL_ORDERS) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    auto end_time = std::chrono::high_resolution_clock::now();
    std::chrono::duration<double> elapsed = end_time - start_time;

    consumer_running.store(false, std::memory_order_release);
    if (consumer_thread.joinable()) {
        consumer_thread.join();
    }
    engine.stop();

    // ----------------------------------------------------
    // METRICS PROCESSING
    // ----------------------------------------------------
    std::vector<double> latencies_us;
    latencies_us.reserve(BENCHMARK_ORDERS);

    for (size_t i = WARMUP_ORDERS + 1; i <= TOTAL_ORDERS; ++i) {
        uint64_t start = submit_times[i];
        uint64_t end = completion_times[i];
        if (end > start) {
            double latency_us = static_cast<double>(end - start) / 1000.0;
            latencies_us.push_back(latency_us);
        }
    }

    std::sort(latencies_us.begin(), latencies_us.end());

    double total_seconds = elapsed.count();
    double throughput_m = (static_cast<double>(BENCHMARK_ORDERS) / total_seconds) / 1'000'000.0;

    std::cout << "====================================================\n";
    std::cout << "                 Benchmark Results                  \n";
    std::cout << "====================================================\n";
    std::cout << "Elapsed Time:      " << std::fixed << std::setprecision(4) << total_seconds << " seconds\n";
    std::cout << "Throughput:        " << std::fixed << std::setprecision(2) << throughput_m << " million orders/sec\n";
    std::cout << "Orders processed:  " << BENCHMARK_ORDERS << "\n\n";

    if (!latencies_us.empty()) {
        std::cout << "Latency Percentiles (Round-Trip via Lock-Free Queue):\n";
        std::cout << "  50.0% (Median):  " << std::fixed << std::setprecision(3) << latencies_us[static_cast<size_t>(latencies_us.size() * 0.50)] << " us\n";
        std::cout << "  90.0%:           " << std::fixed << std::setprecision(3) << latencies_us[static_cast<size_t>(latencies_us.size() * 0.90)] << " us\n";
        std::cout << "  99.0%:           " << std::fixed << std::setprecision(3) << latencies_us[static_cast<size_t>(latencies_us.size() * 0.99)] << " us\n";
        std::cout << "  99.9%:           " << std::fixed << std::setprecision(3) << latencies_us[static_cast<size_t>(latencies_us.size() * 0.999)] << " us\n";
        std::cout << "  99.99%:          " << std::fixed << std::setprecision(3) << latencies_us[static_cast<size_t>(latencies_us.size() * 0.9999)] << " us\n";
    } else {
        std::cout << "No latencies recorded. Error in timer collection.\n";
    }
    std::cout << "====================================================\n";

    // Clean up
    delete[] submit_times;
    delete[] completion_times;
    delete[] active_orders;

    return 0;
}
