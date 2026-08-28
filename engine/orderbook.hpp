#pragma once

#include "../protocol/itch.hpp"
#include <cstdint>
#include <cstring>
#include <array>
#include <stdexcept>

namespace Engine {

struct Order {
    uint64_t order_id = 0;  // 0 means slot has never been occupied
    uint64_t price = 0;
    uint32_t shares = 0;
    char side = ' ';
    char symbol[8];
    bool active = false;    // false if never occupied or deleted (tombstone if order_id != 0)
};

// Flat pre-allocated hash table for active orders.
// Uses open addressing with linear probing and tombstoning.
class ActiveOrdersMap {
private:
    std::vector<Order> table;
    size_t capacity_mask;

public:
    ActiveOrdersMap(size_t capacity) {
        // Capacity must be power of two
        if ((capacity & (capacity - 1)) != 0) {
            throw std::invalid_argument("Capacity must be a power of two");
        }
        table.resize(capacity);
        capacity_mask = capacity - 1;
    }

    bool insert(const Order& order) {
        size_t h = order.order_id & capacity_mask;
        for (size_t i = 0; i < table.size(); ++i) {
            size_t idx = (h + i) & capacity_mask;
            // Empty slot or tombstone can be recycled
            if (!table[idx].active) {
                table[idx] = order;
                table[idx].active = true;
                return true;
            }
        }
        return false; // Table full
    }

    bool find_and_remove(uint64_t order_id, Order& out_order) {
        size_t h = order_id & capacity_mask;
        for (size_t i = 0; i < table.size(); ++i) {
            size_t idx = (h + i) & capacity_mask;
            if (table[idx].order_id == 0) {
                return false; // Reached an empty slot that was never used; not found
            }
            if (table[idx].order_id == order_id && table[idx].active) {
                out_order = table[idx];
                table[idx].active = false; // Tombstone the slot
                return true;
            }
        }
        return false;
    }

    bool find_and_reduce(uint64_t order_id, uint32_t shares_to_reduce, Order& out_order) {
        size_t h = order_id & capacity_mask;
        for (size_t i = 0; i < table.size(); ++i) {
            size_t idx = (h + i) & capacity_mask;
            if (table[idx].order_id == 0) {
                return false; // Not found
            }
            if (table[idx].order_id == order_id && table[idx].active) {
                out_order = table[idx];
                if (table[idx].shares <= shares_to_reduce) {
                    table[idx].active = false; // Completely filled, tombstone
                } else {
                    table[idx].shares -= shares_to_reduce;
                }
                return true;
            }
        }
        return false;
    }
};

struct PriceLevel {
    uint64_t price = 0;
    uint32_t qty = 0;
};

// Represents an L2 order book depth of 10.
struct SymbolBook {
    char symbol[8];
    PriceLevel bids[10]; // Sorted descending
    PriceLevel asks[10]; // Sorted ascending

    void add_limit(char side, uint64_t price, uint32_t qty) {
        PriceLevel* levels = (side == 'B') ? bids : asks;
        bool is_bid = (side == 'B');

        // 1. Find if price level already exists
        for (int i = 0; i < 10; ++i) {
            if (levels[i].price == price) {
                levels[i].qty += qty;
                return;
            }
        }

        // 2. Find insertion index
        int insert_idx = -1;
        for (int i = 0; i < 10; ++i) {
            if (levels[i].price == 0) {
                insert_idx = i;
                break;
            }
            if (is_bid) {
                if (price > levels[i].price) {
                    insert_idx = i;
                    break;
                }
            } else {
                if (price < levels[i].price) {
                    insert_idx = i;
                    break;
                }
            }
        }

        // 3. Shift and insert
        if (insert_idx != -1) {
            for (int j = 9; j > insert_idx; --j) {
                levels[j] = levels[j - 1];
            }
            levels[insert_idx].price = price;
            levels[insert_idx].qty = qty;
        }
    }

    void reduce_limit(char side, uint64_t price, uint32_t qty) {
        PriceLevel* levels = (side == 'B') ? bids : asks;

        // Find price level
        for (int i = 0; i < 10; ++i) {
            if (levels[i].price == price) {
                if (levels[i].qty <= qty) {
                    // Remove level, shift up
                    for (int j = i; j < 9; ++j) {
                        levels[j] = levels[j + 1];
                    }
                    levels[9].price = 0;
                    levels[9].qty = 0;
                } else {
                    levels[i].qty -= qty;
                }
                return;
            }
        }
    }
};

// Calculate Order Book Imbalance (OBI)
inline double calculate_imbalance(const SymbolBook& book) {
    uint32_t bid_qty = book.bids[0].qty;
    uint32_t ask_qty = book.asks[0].qty;
    if (bid_qty == 0 && ask_qty == 0) return 0.0;

    double total = static_cast<double>(bid_qty + ask_qty);
    return static_cast<double>(static_cast<int>(bid_qty) - static_cast<int>(ask_qty)) / total;
}

// Strategy logic evaluates if trade signals are generated
inline bool evaluate_strategy(const SymbolBook& book, char& out_side, uint64_t& out_price, uint32_t& out_shares) {
    if (book.bids[0].qty == 0 || book.asks[0].qty == 0) return false;

    double obi = calculate_imbalance(book);
    if (obi > 0.8) {
        out_side = 'B';
        out_price = book.asks[0].price; // Aggress on the ask
        out_shares = 100;
        return true;
    } else if (obi < -0.8) {
        out_side = 'S';
        out_price = book.bids[0].price; // Aggress on the bid
        out_shares = 100;
        return true;
    }
    return false;
}

} // namespace Engine
