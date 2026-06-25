#include "order_book.h"
#include <algorithm>

namespace exchange {

OrderBook::OrderBook(uint16_t symbol_id, size_t max_orders)
    : m_symbol_id(symbol_id),
      m_order_map(max_orders * 2), // Keep load factor low (<= 50%)
      m_node_pool(max_orders) {
    // Reserve initial capacity for active price levels to avoid resizing overhead
    m_bids.reserve(1024);
    m_asks.reserve(1024);
}

bool OrderBook::is_fok_fillable(const Order& order) const {
    uint32_t remaining_qty = order.qty;

    if (order.side == Side::Buy) {
        // Walk Asks from back (best price) to front (worst price)
        for (int i = static_cast<int>(m_asks.size()) - 1; i >= 0; --i) {
            const auto& lvl = m_asks[i];
            if (order.type == OrderType::Limit && lvl.price > order.price) {
                break; // Price is too high
            }
            uint32_t fill = std::min(remaining_qty, lvl.total_qty);
            remaining_qty -= fill;
            if (remaining_qty == 0) {
                return true;
            }
        }
    } else {
        // Walk Bids from back (best price) to front (worst price)
        for (int i = static_cast<int>(m_bids.size()) - 1; i >= 0; --i) {
            const auto& lvl = m_bids[i];
            if (order.type == OrderType::Limit && lvl.price < order.price) {
                break; // Price is too low
            }
            uint32_t fill = std::min(remaining_qty, lvl.total_qty);
            remaining_qty -= fill;
            if (remaining_qty == 0) {
                return true;
            }
        }
    }

    return remaining_qty == 0;
}

void OrderBook::process_order(const Order& order, std::vector<ExecutionReport>& reports) {
    // Basic validation
    if (order.qty == 0) {
        reports.push_back(ExecutionReport{
            order.order_id, 0, order.price, order.qty, 0, now_ns(),
            m_symbol_id, order.side, ExecutionType::Reject, RejectReason::InvalidQty, {0, 0, 0}
        });
        return;
    }

    if (order.type == OrderType::Limit && order.price == 0) {
        reports.push_back(ExecutionReport{
            order.order_id, 0, order.price, order.qty, 0, now_ns(),
            m_symbol_id, order.side, ExecutionType::Reject, RejectReason::InvalidPrice, {0, 0, 0}
        });
        return;
    }

    // Check for duplicate order ID
    if (m_order_map.find(order.order_id) != nullptr) {
        reports.push_back(ExecutionReport{
            order.order_id, 0, order.price, order.qty, 0, now_ns(),
            m_symbol_id, order.side, ExecutionType::Reject, RejectReason::DuplicateOrderId, {0, 0, 0}
        });
        return;
    }

    // Check FOK fillability
    if (order.type == OrderType::FOK && !is_fok_fillable(order)) {
        reports.push_back(ExecutionReport{
            order.order_id, 0, order.price, order.qty, 0, now_ns(),
            m_symbol_id, order.side, ExecutionType::Reject, RejectReason::FOKCannotBeFilled, {0, 0, 0}
        });
        return;
    }

    // Allocate order node
    OrderNode* node = m_node_pool.allocate(order);
    if (!node) {
        reports.push_back(ExecutionReport{
            order.order_id, 0, order.price, order.qty, 0, now_ns(),
            m_symbol_id, order.side, ExecutionType::Reject, RejectReason::None, {0, 0, 0}
        });
        return;
    }

    // Run matching
    if (order.side == Side::Buy) {
        match_and_add_buy(node, reports);
    } else {
        match_and_add_sell(node, reports);
    }
}

void OrderBook::match_and_add_buy(OrderNode* buy_node, std::vector<ExecutionReport>& reports) {
    uint32_t original_qty = buy_node->order.qty;
    uint64_t timestamp = now_ns();

    // Match against Asks (sorted descending, best ask is at the back)
    while (buy_node->order.qty > 0 && !m_asks.empty()) {
        auto& best_ask_lvl = m_asks.back();

        // Limit price check
        if (buy_node->order.type == OrderType::Limit && buy_node->order.price < best_ask_lvl.price) {
            break; // No more matching asks
        }

        OrderNode* ask_node = best_ask_lvl.head;
        while (ask_node != nullptr && buy_node->order.qty > 0) {
            uint32_t fill_qty = std::min(buy_node->order.qty, ask_node->order.qty);

            buy_node->order.qty -= fill_qty;
            buy_node->order.cum_qty += fill_qty;
            ask_node->order.qty -= fill_qty;
            ask_node->order.cum_qty += fill_qty;
            best_ask_lvl.total_qty -= fill_qty;

            timestamp = now_ns();

            // Match Trade for incoming Buy
            reports.push_back(ExecutionReport{
                buy_node->order.order_id, ask_node->order.order_id, ask_node->order.price,
                fill_qty, buy_node->order.cum_qty, timestamp,
                m_symbol_id, Side::Buy, ExecutionType::Trade, RejectReason::None, {0, 0, 0}
            });

            // Match Trade for resting Ask
            reports.push_back(ExecutionReport{
                ask_node->order.order_id, buy_node->order.order_id, ask_node->order.price,
                fill_qty, ask_node->order.cum_qty, timestamp,
                m_symbol_id, Side::Sell, ExecutionType::Trade, RejectReason::None, {0, 0, 0}
            });

            OrderNode* next_ask = ask_node->next;

            // Resting order is fully filled
            if (ask_node->order.qty == 0) {
                // Remove from doubly linked list
                if (ask_node->prev) {
                    ask_node->prev->next = next_ask;
                } else {
                    best_ask_lvl.head = next_ask;
                }
                if (next_ask) {
                    next_ask->prev = ask_node->prev;
                } else {
                    best_ask_lvl.tail = ask_node->prev;
                }

                m_order_map.erase(ask_node->order.order_id);
                m_node_pool.deallocate(ask_node);
                best_ask_lvl.order_count--;
            }

            ask_node = next_ask;
        }

        // Price level is cleared
        if (best_ask_lvl.head == nullptr) {
            m_asks.pop_back(); // O(1) pop
        }
    }

    // Handle remaining quantity
    if (buy_node->order.qty > 0) {
        if (buy_node->order.type == OrderType::IOC || buy_node->order.type == OrderType::FOK || buy_node->order.type == OrderType::Market) {
            // Cancel remaining quantity (do not post)
            reports.push_back(ExecutionReport{
                buy_node->order.order_id, 0, buy_node->order.price, buy_node->order.qty, buy_node->order.cum_qty, now_ns(),
                m_symbol_id, Side::Buy, ExecutionType::Cancel, RejectReason::None, {0, 0, 0}
            });
            m_node_pool.deallocate(buy_node);
        } else {
            // Standard Limit: Insert remaining portion to bids book
            insert_buy_node(buy_node);
            m_order_map.insert(buy_node->order.order_id, buy_node);
            reports.push_back(ExecutionReport{
                buy_node->order.order_id, 0, buy_node->order.price, buy_node->order.qty, buy_node->order.cum_qty, now_ns(),
                m_symbol_id, Side::Buy, ExecutionType::New, RejectReason::None, {0, 0, 0}
            });
        }
    } else {
        // Fully filled incoming order
        m_node_pool.deallocate(buy_node);
    }
}

void OrderBook::match_and_add_sell(OrderNode* sell_node, std::vector<ExecutionReport>& reports) {
    uint32_t original_qty = sell_node->order.qty;
    uint64_t timestamp = now_ns();

    // Match against Bids (sorted ascending, best bid is at the back)
    while (sell_node->order.qty > 0 && !m_bids.empty()) {
        auto& best_bid_lvl = m_bids.back();

        // Limit price check
        if (sell_node->order.type == OrderType::Limit && sell_node->order.price > best_bid_lvl.price) {
            break; // No more matching bids
        }

        OrderNode* bid_node = best_bid_lvl.head;
        while (bid_node != nullptr && sell_node->order.qty > 0) {
            uint32_t fill_qty = std::min(sell_node->order.qty, bid_node->order.qty);

            sell_node->order.qty -= fill_qty;
            sell_node->order.cum_qty += fill_qty;
            bid_node->order.qty -= fill_qty;
            bid_node->order.cum_qty += fill_qty;
            best_bid_lvl.total_qty -= fill_qty;

            timestamp = now_ns();

            // Match Trade for incoming Sell
            reports.push_back(ExecutionReport{
                sell_node->order.order_id, bid_node->order.order_id, bid_node->order.price,
                fill_qty, sell_node->order.cum_qty, timestamp,
                m_symbol_id, Side::Sell, ExecutionType::Trade, RejectReason::None, {0, 0, 0}
            });

            // Match Trade for resting Bid
            reports.push_back(ExecutionReport{
                bid_node->order.order_id, sell_node->order.order_id, bid_node->order.price,
                fill_qty, bid_node->order.cum_qty, timestamp,
                m_symbol_id, Side::Buy, ExecutionType::Trade, RejectReason::None, {0, 0, 0}
            });

            OrderNode* next_bid = bid_node->next;

            // Resting order is fully filled
            if (bid_node->order.qty == 0) {
                // Remove from doubly linked list
                if (bid_node->prev) {
                    bid_node->prev->next = next_bid;
                } else {
                    best_bid_lvl.head = next_bid;
                }
                if (next_bid) {
                    next_bid->prev = bid_node->prev;
                } else {
                    best_bid_lvl.tail = bid_node->prev;
                }

                m_order_map.erase(bid_node->order.order_id);
                m_node_pool.deallocate(bid_node);
                best_bid_lvl.order_count--;
            }

            bid_node = next_bid;
        }

        // Price level is cleared
        if (best_bid_lvl.head == nullptr) {
            m_bids.pop_back(); // O(1) pop
        }
    }

    // Handle remaining quantity
    if (sell_node->order.qty > 0) {
        if (sell_node->order.type == OrderType::IOC || sell_node->order.type == OrderType::FOK || sell_node->order.type == OrderType::Market) {
            // Cancel remaining quantity
            reports.push_back(ExecutionReport{
                sell_node->order.order_id, 0, sell_node->order.price, sell_node->order.qty, sell_node->order.cum_qty, now_ns(),
                m_symbol_id, Side::Sell, ExecutionType::Cancel, RejectReason::None, {0, 0, 0}
            });
            m_node_pool.deallocate(sell_node);
        } else {
            // Standard Limit: Insert remaining portion to asks book
            insert_sell_node(sell_node);
            m_order_map.insert(sell_node->order.order_id, sell_node);
            reports.push_back(ExecutionReport{
                sell_node->order.order_id, 0, sell_node->order.price, sell_node->order.qty, sell_node->order.cum_qty, now_ns(),
                m_symbol_id, Side::Sell, ExecutionType::New, RejectReason::None, {0, 0, 0}
            });
        }
    } else {
        // Fully filled incoming order
        m_node_pool.deallocate(sell_node);
    }
}

void OrderBook::insert_buy_node(OrderNode* buy_node) {
    uint64_t price = buy_node->order.price;

    // Bids are sorted ascending: lower prices first, highest price at the back
    auto it = std::lower_bound(m_bids.begin(), m_bids.end(), price,
        [](const PriceLevel& lvl, uint64_t p) { return lvl.price < p; });

    if (it != m_bids.end() && it->price == price) {
        // Append to existing level
        buy_node->prev = it->tail;
        buy_node->next = nullptr;
        if (it->tail) {
            it->tail->next = buy_node;
        }
        it->tail = buy_node;
        if (it->head == nullptr) {
            it->head = buy_node;
        }
        it->total_qty += buy_node->order.qty;
        it->order_count++;
    } else {
        // Create new price level
        PriceLevel new_lvl{price, buy_node, buy_node, buy_node->order.qty, 1};
        buy_node->prev = nullptr;
        buy_node->next = nullptr;
        m_bids.insert(it, new_lvl);
    }
}

void OrderBook::insert_sell_node(OrderNode* sell_node) {
    uint64_t price = sell_node->order.price;

    // Asks are sorted descending: higher prices first, lowest price at the back
    auto it = std::lower_bound(m_asks.begin(), m_asks.end(), price,
        [](const PriceLevel& lvl, uint64_t p) { return lvl.price > p; });

    if (it != m_asks.end() && it->price == price) {
        // Append to existing level
        sell_node->prev = it->tail;
        sell_node->next = nullptr;
        if (it->tail) {
            it->tail->next = sell_node;
        }
        it->tail = sell_node;
        if (it->head == nullptr) {
            it->head = sell_node;
        }
        it->total_qty += sell_node->order.qty;
        it->order_count++;
    } else {
        // Create new price level
        PriceLevel new_lvl{price, sell_node, sell_node, sell_node->order.qty, 1};
        sell_node->prev = nullptr;
        sell_node->next = nullptr;
        m_asks.insert(it, new_lvl);
    }
}

void OrderBook::remove_node(OrderNode* node) {
    uint64_t price = node->order.price;

    if (node->order.side == Side::Buy) {
        auto it = std::lower_bound(m_bids.begin(), m_bids.end(), price,
            [](const PriceLevel& lvl, uint64_t p) { return lvl.price < p; });

        if (it != m_bids.end() && it->price == price) {
            // Unlink from doubly linked list
            if (node->prev) {
                node->prev->next = node->next;
            } else {
                it->head = node->next;
            }
            if (node->next) {
                node->next->prev = node->prev;
            } else {
                it->tail = node->prev;
            }

            it->total_qty -= node->order.qty;
            it->order_count--;

            // If price level is now empty, erase it
            if (it->head == nullptr) {
                m_bids.erase(it);
            }
        }
    } else {
        auto it = std::lower_bound(m_asks.begin(), m_asks.end(), price,
            [](const PriceLevel& lvl, uint64_t p) { return lvl.price > p; });

        if (it != m_asks.end() && it->price == price) {
            // Unlink from doubly linked list
            if (node->prev) {
                node->prev->next = node->next;
            } else {
                it->head = node->next;
            }
            if (node->next) {
                node->next->prev = node->prev;
            } else {
                it->tail = node->prev;
            }

            it->total_qty -= node->order.qty;
            it->order_count--;

            // If price level is now empty, erase it
            if (it->head == nullptr) {
                m_asks.erase(it);
            }
        }
    }
}

void OrderBook::cancel_order(uint64_t order_id, std::vector<ExecutionReport>& reports) {
    OrderNode* node = m_order_map.find(order_id);
    if (!node) {
        reports.push_back(ExecutionReport{
            order_id, 0, 0, 0, 0, now_ns(),
            m_symbol_id, Side::Buy, ExecutionType::Reject, RejectReason::OrderNotFound, {0, 0, 0}
        });
        return;
    }

    // Remove from in-memory book structures
    remove_node(node);
    m_order_map.erase(order_id);

    reports.push_back(ExecutionReport{
        order_id, 0, node->order.price, node->order.qty, node->order.cum_qty, now_ns(),
        m_symbol_id, node->order.side, ExecutionType::Cancel, RejectReason::None, {0, 0, 0}
    });

    m_node_pool.deallocate(node);
}

void OrderBook::replace_order(uint64_t order_id, uint64_t new_price, uint32_t new_qty, std::vector<ExecutionReport>& reports) {
    OrderNode* node = m_order_map.find(order_id);
    if (!node) {
        reports.push_back(ExecutionReport{
            order_id, 0, new_price, new_qty, 0, now_ns(),
            m_symbol_id, Side::Buy, ExecutionType::Reject, RejectReason::OrderNotFound, {0, 0, 0}
        });
        return;
    }

    if (new_qty == 0) {
        reports.push_back(ExecutionReport{
            order_id, 0, new_price, new_qty, node->order.cum_qty, now_ns(),
            m_symbol_id, node->order.side, ExecutionType::Reject, RejectReason::InvalidReplacePriceOrQty, {0, 0, 0}
        });
        return;
    }

    // Price change, or size increase requires losing time priority
    if (new_price != node->order.price || new_qty > node->order.qty) {
        // Extract rest of data
        Side side = node->order.side;
        OrderType type = node->order.type;
        uint32_t cum_qty = node->order.cum_qty;

        // Cancel the old order
        remove_node(node);
        m_order_map.erase(order_id);
        m_node_pool.deallocate(node);

        // Process as a new order at the end of priority queue
        Order new_order{order_id, new_price, new_qty, m_symbol_id, side, type};
        OrderNode* new_node = m_node_pool.allocate(new_order);
        new_node->order.cum_qty = cum_qty; // preserve cumulative fill amount

        reports.push_back(ExecutionReport{
            order_id, 0, new_price, new_qty, cum_qty, now_ns(),
            m_symbol_id, side, ExecutionType::Replace, RejectReason::None, {0, 0, 0}
        });

        if (side == Side::Buy) {
            match_and_add_buy(new_node, reports);
        } else {
            match_and_add_sell(new_node, reports);
        }
    } else {
        // Quantity decrease, same price: preserves time priority
        uint64_t price = node->order.price;
        uint32_t qty_diff = node->order.qty - new_qty;

        // Update the quantity at price level
        if (node->order.side == Side::Buy) {
            auto it = std::lower_bound(m_bids.begin(), m_bids.end(), price,
                [](const PriceLevel& lvl, uint64_t p) { return lvl.price < p; });
            if (it != m_bids.end() && it->price == price) {
                it->total_qty -= qty_diff;
            }
        } else {
            auto it = std::lower_bound(m_asks.begin(), m_asks.end(), price,
                [](const PriceLevel& lvl, uint64_t p) { return lvl.price > p; });
            if (it != m_asks.end() && it->price == price) {
                it->total_qty -= qty_diff;
            }
        }

        node->order.qty = new_qty;

        reports.push_back(ExecutionReport{
            order_id, 0, price, new_qty, node->order.cum_qty, now_ns(),
            m_symbol_id, node->order.side, ExecutionType::Replace, RejectReason::None, {0, 0, 0}
        });
    }
}

} // namespace exchange
