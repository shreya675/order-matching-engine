#pragma once

#include <cstddef>
#include <mutex>
#include <vector>

namespace ome {

// The straightforward way to share a queue between threads: one lock around
// everything. It has the same interface and the same ring-buffer storage as
// SpscQueue, so the only difference between them is how the two threads are
// kept from interfering with each other. That makes it the fair "before" in a
// before-and-after comparison.
//
// Unlike SpscQueue it is safe with any number of producers and consumers, and
// that generality is what it pays for: every push and every pop takes the
// lock, so the two threads keep stopping each other even when they are
// working on opposite ends of the queue.
template <typename T>
class MutexQueue {
public:
    explicit MutexQueue(std::size_t min_capacity)
        : buffer_(round_up_to_power_of_two(min_capacity)), mask_(buffer_.size() - 1) {}

    MutexQueue(const MutexQueue&) = delete;
    MutexQueue& operator=(const MutexQueue&) = delete;

    // Returns false, without waiting, if the queue is full.
    bool try_push(const T& item) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (tail_ - head_ == buffer_.size()) {
            return false;
        }
        buffer_[tail_ & mask_] = item;
        ++tail_;
        return true;
    }

    // Returns false, without waiting, if the queue is empty.
    bool try_pop(T& item) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (head_ == tail_) {
            return false;
        }
        item = buffer_[head_ & mask_];
        ++head_;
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

    std::mutex mutex_;
    std::size_t head_ = 0;  // items ever popped
    std::size_t tail_ = 0;  // items ever pushed
};

}  // namespace ome
