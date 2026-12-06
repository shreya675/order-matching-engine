#pragma once

#include <cstdint>

namespace ome {

using OrderId = std::uint64_t;

// Prices are whole numbers of "ticks" (the smallest price step), never
// floating point. With a tick of one paisa, Rs 100.50 is stored as 10050.
// Integers compare exactly, so two orders at "the same price" always land
// on the same price level. Floating point cannot promise that.
using Price = std::int64_t;

using Quantity = std::uint64_t;

enum class Side : std::uint8_t { Buy, Sell };

// An order waiting in the book.
struct Order {
    OrderId id;
    Side side;
    Price price;
    Quantity quantity;  // what is still unfilled
};

// One fill between two orders.
struct Trade {
    OrderId resting_id;   // the order that was already waiting in the book
    OrderId incoming_id;  // the order that just arrived and matched it
    Price price;          // always the resting order's price
    Quantity quantity;
};

}  // namespace ome
