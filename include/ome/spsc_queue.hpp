#pragma once

#include <atomic>
#include <cstddef>
#include <vector>

namespace ome {

inline constexpr std::size_t kCacheLineSize = 64;

// Bounded lock-free single-producer / single-consumer ring buffer.
//
// tail_ is written only by the producer and head_ only by the consumer. An item
// is written before tail_ is published (release) and read after tail_ is
// observed (acquire). head_ and tail_ sit on separate cache lines to avoid false
// sharing, and each side caches the other's index so the hot path normally
// touches only its own line.
//
// Exactly one thread may call try_push and exactly one may call try_pop.
template <typename T>
class SpscQueue {
public:
    // Capacity is rounded up to a power of two.
    explicit SpscQueue(std::size_t min_capacity)
        : buffer_(round_up_to_power_of_two(min_capacity)), mask_(buffer_.size() - 1) {}

    SpscQueue(const SpscQueue&) = delete;
    SpscQueue& operator=(const SpscQueue&) = delete;

    // Producer only. Returns false if the queue is full.
    bool try_push(const T& item) {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail - cached_head_ == buffer_.size()) {
            // Looks full: refresh the cached head.
            cached_head_ = head_.load(std::memory_order_acquire);
            if (tail - cached_head_ == buffer_.size()) {
                return false;
            }
        }
        buffer_[tail & mask_] = item;
        tail_.store(tail + 1, std::memory_order_release);  // publish
        return true;
    }

    // Consumer only. Returns false if the queue is empty.
    bool try_pop(T& item) {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        if (head == cached_tail_) {
            // Looks empty: refresh the cached tail.
            cached_tail_ = tail_.load(std::memory_order_acquire);
            if (head == cached_tail_) {
                return false;
            }
        }
        item = buffer_[head & mask_];
        head_.store(head + 1, std::memory_order_release);  // release the slot
        return true;
    }

    std::size_t capacity() const { return buffer_.size(); }

private:
    static std::size_t round_up_to_power_of_two(std::size_t value) {
        std::size_t power = 2;
        while (power < value) {
            power *= 2;
        }
        return power;
    }

    std::vector<T> buffer_;
    std::size_t mask_;

    // Producer side.
    alignas(kCacheLineSize) std::atomic<std::size_t> tail_{0};
    std::size_t cached_head_ = 0;

    // Consumer side.
    alignas(kCacheLineSize) std::atomic<std::size_t> head_{0};
    std::size_t cached_tail_ = 0;
};

}  // namespace ome
