#pragma once

#include <cstdint>
#include <cstring>

namespace ITCH {

#pragma pack(push, 1)

// Raw wire formats matching standard binary exchange formats.
// The fields must be packed without compiler-introduced padding.
struct RawAddOrder {
    char type;          // 'A'
    char symbol[8];     // 8 bytes, space-padded (e.g. "AAPL    ")
    uint64_t order_id;  // 8 bytes
    char side;          // 'B' (Buy) or 'S' (Sell)
    uint64_t price;     // 8 bytes
    uint32_t shares;    // 4 bytes
};

struct RawDeleteOrder {
    char type;          // 'D'
    char symbol[8];     // 8 bytes
    uint64_t order_id;  // 8 bytes
    uint32_t shares;    // 4 bytes
};

struct RawOrderExecuted {
    char type;          // 'E'
    char symbol[8];     // 8 bytes
    uint64_t order_id;  // 8 bytes
    uint64_t price;     // 8 bytes
    uint32_t shares;    // 4 bytes
};

#pragma pack(pop)

// Normalized message layout optimized for internal cache locality.
// This is pushed into Queue #1.
struct Message {
    uint64_t order_id;
    uint64_t price;
    uint64_t t0;        // Packet arrival timestamp (nanoseconds)
    uint32_t shares;
    char type;          // 'A', 'D', 'E'
    char side;          // 'B', 'S'
    char symbol[8];
};

// Zero-allocation binary parser. Interprets the raw buffer directly via pointer arithmetic.
inline bool parse_message(const char* data, size_t len, uint64_t t0, Message& msg) {
    if (len < 1) return false;
    msg.type = data[0];
    msg.t0 = t0;

    switch (msg.type) {
        case 'A': {
            if (len < sizeof(RawAddOrder)) return false;
            auto* raw = reinterpret_cast<const RawAddOrder*>(data);
            std::memcpy(msg.symbol, raw->symbol, 8);
            msg.order_id = raw->order_id;
            msg.side = raw->side;
            msg.price = raw->price;
            msg.shares = raw->shares;
            return true;
        }
        case 'D': {
            if (len < sizeof(RawDeleteOrder)) return false;
            auto* raw = reinterpret_cast<const RawDeleteOrder*>(data);
            std::memcpy(msg.symbol, raw->symbol, 8);
            msg.order_id = raw->order_id;
            msg.side = ' ';
            msg.price = 0;
            msg.shares = raw->shares;
            return true;
        }
        case 'E': {
            if (len < sizeof(RawOrderExecuted)) return false;
            auto* raw = reinterpret_cast<const RawOrderExecuted*>(data);
            std::memcpy(msg.symbol, raw->symbol, 8);
            msg.order_id = raw->order_id;
            msg.side = ' ';
            msg.price = raw->price;
            msg.shares = raw->shares;
            return true;
        }
        default:
            return false;
    }
}

} // namespace ITCH
