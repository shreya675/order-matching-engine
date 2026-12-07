#pragma once

#include <atomic>
#include <cstddef>
#include <vector>

namespace ome {

// The size of a cache line on x86-64 and most ARM processors. Two variables
// closer together than this share a line, and a write to either one forces
// every other core to reload both.
inline constexpr std::size_t kCacheLineSize = 64;

// A queue for passing items from exactly one thread to exactly one other
// thread, without locks. "SPSC" is single producer, single consumer.
//
// How it works. The items live in a fixed ring of slots. Two counters say
// where the ends are:
//
//   tail_  how many items have ever been pushed. Only the producer writes it.
//   head_  how many items have ever been popped. Only the consumer writes it.
//
// The queue holds tail_ - head_ items. Because each counter has a single
// writer, neither thread can ever overwrite the other's update, so no lock is
// needed. Each thread only reads the other's counter to learn "is there room?"
// or "is there anything to take?".
//
// Why std::atomic. The two threads still read each other's counter, and an
// ordinary variable gives no guarantee about when one thread's write becomes
// visible to another. The producer writes the item first and only then
// publishes the new tail_ with memory_order_release; the consumer reads tail_
// with memory_order_acquire. That pair guarantees that when the consumer sees
// the new count, it also sees the item that goes with it.
//
// Why the cache-line padding. tail_ is written constantly by one core and
// head_ by another. If they shared a cache line, every write by either thread
// would invalidate the other core's copy of the line, even though the two
// threads never touch the same variable. This is called false sharing, and it
// can cost more than the queue's real work. alignas puts each on its own line.
//
// Why the cached copies. Reading the other thread's counter still pulls its
// cache line across cores. The producer does not need the exact head_ on
// every push; it only needs to know there is room. So it keeps its last known
// value in cached_head_ and re-reads the real one only when the queue looks
// full. The consumer does the same with cached_tail_. In steady flow, most
// operations touch only the thread's own cache line.
//
// Rules for callers: one thread calls try_push, one thread calls try_pop, and
// they may be different threads. Nothing else is safe.
template <typename T>
class SpscQueue {
public:
    // Holds at least `min_capacity` items. The real capacity is rounded up to
    // a power of two, so that wrapping around the ring is a bit mask rather
    // than a division.
    explicit SpscQueue(std::size_t min_capacity)
        : buffer_(round_up_to_power_of_two(min_capacity)), mask_(buffer_.size() - 1) {}

    SpscQueue(const SpscQueue&) = delete;
    SpscQueue& operator=(const SpscQueue&) = delete;

    // Producer thread only. Returns false, without waiting, if the queue is full.
    bool try_push(const T& item) {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);  // our own counter
        if (tail - cached_head_ == buffer_.size()) {
            // Looks full. Check whether the consumer has made room since we
            // last looked.
            cached_head_ = head_.load(std::memory_order_acquire);
            if (tail - cached_head_ == buffer_.size()) {
                return false;
            }
        }
        buffer_[tail & mask_] = item;                      // 1. write the item
        tail_.store(tail + 1, std::memory_order_release);  // 2. then publish it
        return true;
    }

    // Consumer thread only. Returns false, without waiting, if the queue is empty.
    bool try_pop(T& item) {
        const std::size_t head = head_.load(std::memory_order_relaxed);  // our own counter
        if (head == cached_tail_) {
            // Looks empty. Check whether the producer has added anything
            // since we last looked.
            cached_tail_ = tail_.load(std::memory_order_acquire);
            if (head == cached_tail_) {
                return false;
            }
        }
        item = buffer_[head & mask_];                      // 1. read the item
        head_.store(head + 1, std::memory_order_release);  // 2. then free the slot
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

    // Set once in the constructor and only read afterwards.
    std::vector<T> buffer_;
    std::size_t mask_;

    // The producer's cache line.
    alignas(kCacheLineSize) std::atomic<std::size_t> tail_{0};
    std::size_t cached_head_ = 0;

    // The consumer's cache line. Because the class is aligned to a cache
    // line, the compiler pads it out to a whole number of lines, so whatever
    // is stored after the queue cannot land on this line either.
    alignas(kCacheLineSize) std::atomic<std::size_t> head_{0};
    std::size_t cached_tail_ = 0;
};

}  // namespace ome
