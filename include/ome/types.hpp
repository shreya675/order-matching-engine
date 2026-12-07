#pragma once

#include <cstdint>

namespace ome {

using OrderId = std::uint64_t;

// Prices are integer ticks (1 tick = 1 paisa), so Rs 100.50 is 10050.
using Price = std::int64_t;

using Quantity = std::uint64_t;

enum class Side : std::uint8_t { Buy, Sell };

enum class OrderType : std::uint8_t {
    Limit,              // rests in the book if not fully filled
    ImmediateOrCancel,  // fills what it can at its limit, cancels the rest
    Market,             // fills at any price, cancels the rest
};

struct NewOrder {
    OrderId id;
    Side side;
    OrderType type;
    Price price;  // ignored for Market orders
    Quantity quantity;
};

// A resting order.
struct Order {
    OrderId id;
    Side side;
    Price price;
    Quantity quantity;  // remaining
};

// Event fields by type:
//   Accepted   order_id, side, price (0 for market), quantity
//   Rejected   order_id, reason
//   Trade      order_id (incoming), resting_id, side (incoming), price, quantity
//   Cancelled  order_id, side, price, quantity (unfilled amount removed)
//   Modified   order_id, side, price, quantity (new values)

enum class EventType : std::uint8_t { Accepted, Rejected, Trade, Cancelled, Modified };

enum class RejectReason : std::uint8_t {
    None,
    ZeroQuantity,
    InvalidPrice,  // outside the price band
    DuplicateId,   // ID already in the book
    UnknownOrder,  // cancel/modify of an ID not in the book
};

struct Event {
    EventType type;
    RejectReason reason;
    Side side;
    OrderId order_id;
    OrderId resting_id;
    Price price;
    Quantity quantity;
};

}  // namespace ome
