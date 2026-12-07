#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "ome/order_pool.hpp"
#include "ome/types.hpp"

namespace ome {

// FIFO queue of the orders at one price, linked through the pool nodes.
struct Level {
    OrderPool::Slot head = OrderPool::kNone;
    OrderPool::Slot tail = OrderPool::kNone;

    bool empty() const { return head == OrderPool::kNone; }
};

enum class BestIs { Highest, Lowest };

namespace detail {

inline int lowest_set_bit(std::uint64_t word) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_ctzll(word);
#else
    int position = 0;
    while ((word & 1) == 0) {
        word >>= 1;
        ++position;
    }
    return position;
#endif
}

inline int highest_set_bit(std::uint64_t word) {
#if defined(__GNUC__) || defined(__clang__)
    return 63 - __builtin_clzll(word);
#else
    int position = 63;
    while ((word >> position) == 0) {
        --position;
    }
    return position;
#endif
}

}  // namespace detail

// One side of the book: a Level for every price in a fixed band, indexed
// directly by price. A bitmap of occupied levels plus a cached best index
// gives the best price without a tree.
template <BestIs kBest>
class PriceLadder {
public:
    PriceLadder(Price min_price, Price max_price)
        : min_price_(min_price),
          levels_(static_cast<std::size_t>(max_price - min_price) + 1),
          occupied_((levels_.size() + 63) / 64, 0) {}

    bool empty() const { return best_ == kNone; }

    // Only valid when !empty().
    Price best_price() const { return min_price_ + static_cast<Price>(best_); }

    Level& level(Price price) { return levels_[index_of(price)]; }
    const Level& level(Price price) const { return levels_[index_of(price)]; }

    // Next occupied price after `price`, moving away from the best. Returns false
    // if there is none.
    bool next_worse_price(Price price, Price& found) const {
        const std::size_t index = index_of(price);
        const bool at_the_end =
            (kBest == BestIs::Lowest) ? index + 1 == levels_.size() : index == 0;
        if (at_the_end) {
            return false;
        }
        const std::size_t next =
            next_occupied_from(kBest == BestIs::Lowest ? index + 1 : index - 1);
        if (next == kNone) {
            return false;
        }
        found = min_price_ + static_cast<Price>(next);
        return true;
    }

    // Call when the level at `price` receives its first order.
    void mark_occupied(Price price) {
        const std::size_t index = index_of(price);
        occupied_[index / 64] |= bit(index);
        if (best_ == kNone || is_better(index, best_)) {
            best_ = index;
        }
    }

    // Call when the level at `price` loses its last order.
    void mark_empty(Price price) {
        const std::size_t index = index_of(price);
        occupied_[index / 64] &= ~bit(index);
        if (index == best_) {
            best_ = next_occupied_from(index);
        }
    }

private:
    static constexpr std::size_t kNone = std::numeric_limits<std::size_t>::max();

    std::size_t index_of(Price price) const { return static_cast<std::size_t>(price - min_price_); }

    static std::uint64_t bit(std::size_t index) { return std::uint64_t{1} << (index % 64); }

    static bool is_better(std::size_t a, std::size_t b) {
        return (kBest == BestIs::Highest) ? a > b : a < b;
    }

    // Best occupied index at `start` or worse, or kNone.
    std::size_t next_occupied_from(std::size_t start) const {
        std::size_t word = start / 64;

        if (kBest == BestIs::Lowest) {
            // Mask off the bits below `start`, then scan upwards.
            std::uint64_t bits = occupied_[word] & (~std::uint64_t{0} << (start % 64));
            while (true) {
                if (bits != 0) {
                    return word * 64 + static_cast<std::size_t>(detail::lowest_set_bit(bits));
                }
                if (++word == occupied_.size()) {
                    return kNone;
                }
                bits = occupied_[word];
            }
        }

        // Mask off the bits above `start`, then scan downwards.
        std::uint64_t bits = occupied_[word] & (~std::uint64_t{0} >> (63 - start % 64));
        while (true) {
            if (bits != 0) {
                return word * 64 + static_cast<std::size_t>(detail::highest_set_bit(bits));
            }
            if (word == 0) {
                return kNone;
            }
            bits = occupied_[--word];
        }
    }

    Price min_price_;
    std::vector<Level> levels_;            // one per price
    std::vector<std::uint64_t> occupied_;  // one bit per level
    std::size_t best_ = kNone;             // kNone when empty
};

}  // namespace ome
