#pragma once

#include "../protocol/ouch.hpp"
#include <atomic>
#include <cstring>

namespace Engine {

class RiskEngine {
private:
    static constexpr int32_t MaxPositionLimit = 1000;    // Max net shares position (+/-)
    static constexpr uint64_t MaxPriceBound = 200000000; // e.g. $20,000 (represented * 10000)
    static constexpr uint64_t MinPriceBound = 100;       // e.g. $0.01

    struct PositionTracker {
        char symbol[8];
        int32_t position = 0;
    };

    // Pre-allocated flat storage for tracked symbol positions to avoid heap lookups
    PositionTracker positions[4];
    int num_tracked_symbols = 4;

    std::atomic<bool> kill_switch{false};

public:
    RiskEngine() {
        std::memcpy(positions[0].symbol, "AAPL    ", 8);
        std::memcpy(positions[1].symbol, "MSFT    ", 8);
        std::memcpy(positions[2].symbol, "TSLA    ", 8);
        std::memcpy(positions[3].symbol, "GOOG    ", 8);
    }

    void trigger_kill_switch() {
        kill_switch.store(true, std::memory_order_release);
    }

    void reset_kill_switch() {
        kill_switch.store(false, std::memory_order_release);
    }

    bool is_killed() const {
        return kill_switch.load(std::memory_order_acquire);
    }

    // Evaluates risk rules. Single-threaded inside Phase 3 execution loop (no locks needed for positions).
    // rejection_reason codes:
    // 0 = Success
    // 1 = Kill Switch Engaged
    // 2 = Price Out of Bounds
    // 3 = Max Position Limit Exceeded
    // 4 = Unknown Symbol
    bool check_and_update_risk(const OUCH::Signal& signal, int& rejection_reason) {
        if (is_killed()) {
            rejection_reason = 1;
            return false;
        }

        if (signal.price < MinPriceBound || signal.price > MaxPriceBound) {
            rejection_reason = 2;
            return false;
        }

        for (int i = 0; i < num_tracked_symbols; ++i) {
            if (std::memcmp(positions[i].symbol, signal.symbol, 8) == 0) {
                int32_t qty = static_cast<int32_t>(signal.shares);
                int32_t direction = (signal.side == 'B') ? 1 : -1;
                int32_t projected_position = positions[i].position + (direction * qty);

                if (projected_position > MaxPositionLimit || projected_position < -MaxPositionLimit) {
                    rejection_reason = 3;
                    return false;
                }

                // Checks passed! Commit position change.
                positions[i].position = projected_position;
                rejection_reason = 0;
                return true;
            }
        }

        rejection_reason = 4;
        return false;
    }

    int32_t get_position(int idx) const {
        if (idx >= 0 && idx < num_tracked_symbols) {
            return positions[idx].position;
        }
        return 0;
    }

    const char* get_symbol(int idx) const {
        if (idx >= 0 && idx < num_tracked_symbols) {
            return positions[idx].symbol;
        }
        return "";
    }
};

} // namespace Engine
