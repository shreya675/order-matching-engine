#pragma once

#include <cstddef>
#include <mutex>
#include <vector>

namespace ome {

// Mutex-protected ring buffer with the same interface as SpscQueue. Used as the
// baseline in the pipeline benchmark.
template <typename T>
class MutexQueue {
public:
    explicit MutexQueue(std::size_t min_capacity)
        : buffer_(round_up_to_power_of_two(min_capacity)), mask_(buffer_.size() - 1) {}

    MutexQueue(const MutexQueue&) = delete;
    MutexQueue& operator=(const MutexQueue&) = delete;

    // Returns false if the queue is full.
    bool try_push(const T& item) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (tail_ - head_ == buffer_.size()) {
            return false;
        }
        buffer_[tail_ & mask_] = item;
        ++tail_;
        return true;
    }

    // Returns false if the queue is empty.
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
    std::size_t head_ = 0;
    std::size_t tail_ = 0;
};

}  // namespace ome
