#pragma once

#include <cstdint>
#include <cstring>

namespace OUCH {

#pragma pack(push, 1)

// Raw binary format representing an execution order sent to the exchange.
struct EnterOrder {
    char type = 'O';            // 'O' for Order Entry
    uint64_t token;             // Client-assigned order token
    char side;                  // 'B' (Buy) or 'S' (Sell)
    uint32_t shares;            // Shares quantity
    char symbol[8];             // Symbol space-padded
    uint64_t price;             // Order limit price
    char time_in_force = 'I';   // 'I' for Immediate or Cancel (IOC)
};

#pragma pack(pop)

// Normalized trade signal.
// This is pushed into Queue #2.
struct Signal {
    uint64_t t0;                // Original ITCH packet arrival timestamp (T0)
    uint64_t t1;                // Strategy engine evaluation timestamp (T1)
    uint64_t price;             // Order price
    uint32_t shares;            // Order quantity
    char side;                  // 'B' or 'S'
    char symbol[8];             // Symbol
};

// Zero-allocation serializer. Writes directly into the raw socket output buffer.
inline size_t format_order(uint64_t token, const Signal& signal, char* buffer, size_t max_len) {
    if (max_len < sizeof(EnterOrder)) return 0;

    auto* order = reinterpret_cast<EnterOrder*>(buffer);
    order->type = 'O';
    order->token = token;
    order->side = signal.side;
    order->shares = signal.shares;
    std::memcpy(order->symbol, signal.symbol, 8);
    order->price = signal.price;
    order->time_in_force = 'I';

    return sizeof(EnterOrder);
}

} // namespace OUCH
