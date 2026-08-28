#pragma once

#include <atomic>
#include <vector>
#include <stdexcept>
#include <cstdint>

template <typename T>
class SPSCQueue {
private:
    static constexpr size_t CacheLineSize = 64;

    // Cache-aligned atomic indices to prevent false sharing
    alignas(CacheLineSize) std::atomic<uint64_t> write_head{0};
    alignas(CacheLineSize) std::atomic<uint64_t> read_tail{0};

    alignas(CacheLineSize) uint64_t mask;
    std::vector<T> storage;

public:
    SPSCQueue(size_t capacity) : mask(capacity - 1), storage(capacity) {
        if ((capacity & (capacity - 1)) != 0) {
            throw std::invalid_argument("Capacity must be a power of two");
        }
    }

    // Disable copy and move constructors to prevent accidental expensive copies in concurrent contexts
    SPSCQueue(const SPSCQueue&) = delete;
    SPSCQueue& operator=(const SPSCQueue&) = delete;
    SPSCQueue(SPSCQueue&&) = delete;
    SPSCQueue& operator=(SPSCQueue&&) = delete;

    // Push an item (Producer thread only)
    bool enqueue(const T& val) {
        uint64_t write = write_head.load(std::memory_order_relaxed);
        uint64_t read = read_tail.load(std::memory_order_acquire);
        if (write - read >= storage.size()) {
            return false; // Queue is full
        }
        storage[write & mask] = val;
        write_head.store(write + 1, std::memory_order_release);
        return true;
    }

    // Pop an item (Consumer thread only)
    bool dequeue(T& val) {
        uint64_t read = read_tail.load(std::memory_order_relaxed);
        uint64_t write = write_head.load(std::memory_order_acquire);
        if (read == write) {
            return false; // Queue is empty
        }
        val = storage[read & mask];
        read_tail.store(read + 1, std::memory_order_release);
        return true;
    }

    // Returns current approximate size (for dashboard diagnostics)
    size_t size() const {
        uint64_t write = write_head.load(std::memory_order_relaxed);
        uint64_t read = read_tail.load(std::memory_order_relaxed);
        return (write > read) ? (write - read) : 0;
    }
};
