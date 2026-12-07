#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "ome/order_pool.hpp"
#include "ome/types.hpp"

namespace ome {

// All orders at one price, as a first-in-first-out queue. The orders
// themselves live in the pool; a level only records which slot is at the
// front (the oldest order) and which is at the back (the newest). Each
// order's `prev` and `next` chain the rest together, so an order can be
// taken out of the middle in O(1) without searching.
struct Level {
    OrderPool::Slot head = OrderPool::kNone;
    OrderPool::Slot tail = OrderPool::kNone;

    bool empty() const { return head == OrderPool::kNone; }
};

// Which end of the price range is "best" for one side of the book:
// buyers want the highest bid first, sellers the lowest ask first.
enum class BestIs { Highest, Lowest };

namespace detail {

// Position of the lowest 1 bit in a non-zero word (0 = least significant).
inline int lowest_set_bit(std::uint64_t word) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_ctzll(word);  // a single processor instruction
#else
    int position = 0;
    while ((word & 1) == 0) {
        word >>= 1;
        ++position;
    }
    return position;
#endif
}

// Position of the highest 1 bit in a non-zero word.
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

// One side of the book: a Level for every price in a fixed band.
//
// The first version kept price levels in a std::map, a balanced tree. Finding
// a level meant walking about eight tree nodes scattered around memory, and
// creating or emptying a level meant allocating or freeing a node and
// rebalancing. Here every possible price has a fixed place in an array, so
// reaching a level is one subtraction and one array access.
//
// The price that an array cannot answer directly is "which is the best price
// that has orders?". Two things handle it:
//   - `best_` remembers the current best level, so the common question costs
//     nothing.
//   - A bitmap holds one bit per price, set when that level has orders. When
//     the best level empties, the next one is found by scanning the bitmap 64
//     prices at a time with a single instruction per word.
//
// The price band is fixed when the ladder is created, which mirrors real
// exchanges: each instrument has a daily price band and orders outside it are
// refused.
template <BestIs kBest>
class PriceLadder {
public:
    // Covers every price from `min_price` to `max_price` inclusive.
    PriceLadder(Price min_price, Price max_price)
        : min_price_(min_price),
          levels_(static_cast<std::size_t>(max_price - min_price) + 1),
          occupied_((levels_.size() + 63) / 64, 0) {}

    // True when no price on this side has any orders.
    bool empty() const { return best_ == kNone; }

    // The best price that has orders. Only meaningful when !empty().
    Price best_price() const { return min_price_ + static_cast<Price>(best_); }

    // The level for `price`, which must be inside the band.
    Level& level(Price price) { return levels_[index_of(price)]; }
    const Level& level(Price price) const { return levels_[index_of(price)]; }

    // Call when the level at `price` has just received its first order.
    void mark_occupied(Price price) {
        const std::size_t index = index_of(price);
        occupied_[index / 64] |= bit(index);
        if (best_ == kNone || is_better(index, best_)) {
            best_ = index;
        }
    }

    // Call when the level at `price` has just lost its last order.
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

    // The best occupied level at `start` or worse, or kNone if there is none.
    // "Worse" means lower prices for bids and higher prices for asks.
    std::size_t next_occupied_from(std::size_t start) const {
        std::size_t word = start / 64;

        if (kBest == BestIs::Lowest) {
            // Keep only the bits at `start` and above, then look upwards.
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

        // Keep only the bits at `start` and below, then look downwards.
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
    std::vector<Level> levels_;            // one per price in the band
    std::vector<std::uint64_t> occupied_;  // one bit per price: 1 = has orders
    std::size_t best_ = kNone;             // index of the best occupied level
};

}  // namespace ome
