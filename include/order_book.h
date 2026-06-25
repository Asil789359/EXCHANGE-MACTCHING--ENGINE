#pragma once

#include "common.h"
#include "memory_pool.h"
#include "flat_hash_map.h"
#include <vector>

namespace exchange {

struct OrderNode {
    Order order;
    OrderNode* prev{nullptr};
    OrderNode* next{nullptr};
};

struct PriceLevel {
    uint64_t price;
    OrderNode* head{nullptr};
    OrderNode* tail{nullptr};
    uint32_t total_qty{0};
    uint32_t order_count{0};
};

class OrderBook {
private:
    uint16_t m_symbol_id;
    
    // Contiguous vector storage for active price levels
    // Bids are sorted ascending: Best bid (highest price) is at the back (m_bids.back())
    std::vector<PriceLevel> m_bids;
    // Asks are sorted descending: Best ask (lowest price) is at the back (m_asks.back())
    std::vector<PriceLevel> m_asks;

    // Fast order ID to node mapping
    FlatHashMap<OrderNode*> m_order_map;

    // Fast pre-allocated pool for order book nodes
    MemoryPool<OrderNode> m_node_pool;

public:
    explicit OrderBook(uint16_t symbol_id, size_t max_orders = 1048576);
    ~OrderBook() = default;

    // Disable copy
    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;

    // Enable move
    OrderBook(OrderBook&&) noexcept = default;
    OrderBook& operator=(OrderBook&&) noexcept = default;

    // Entry point for new orders
    void process_order(const Order& order, std::vector<ExecutionReport>& reports);

    // Cancel order by ID
    void cancel_order(uint64_t order_id, std::vector<ExecutionReport>& reports);

    // Replace price and/or quantity of an order by ID
    void replace_order(uint64_t order_id, uint64_t new_price, uint32_t new_qty, std::vector<ExecutionReport>& reports);

    // Get statistics for debugging / validation
    size_t active_orders_count() const { return m_order_map.size(); }
    size_t bids_levels_count() const { return m_bids.size(); }
    size_t asks_levels_count() const { return m_asks.size(); }
    
    uint64_t best_bid() const { return m_bids.empty() ? 0 : m_bids.back().price; }
    uint64_t best_ask() const { return m_asks.empty() ? 0 : m_asks.back().price; }

private:
    // Core matching helpers
    void match_and_add_buy(OrderNode* buy_node, std::vector<ExecutionReport>& reports);
    void match_and_add_sell(OrderNode* sell_node, std::vector<ExecutionReport>& reports);

    // Matching for IOC (no posting to book)
    void match_ioc_buy(OrderNode* buy_node, std::vector<ExecutionReport>& reports);
    void match_ioc_sell(OrderNode* sell_node, std::vector<ExecutionReport>& reports);

    // In-book management helpers
    void insert_buy_node(OrderNode* buy_node);
    void insert_sell_node(OrderNode* sell_node);
    void remove_node(OrderNode* node);

    // Fill-or-Kill validation helper
    bool is_fok_fillable(const Order& order) const;
};

} // namespace exchange
