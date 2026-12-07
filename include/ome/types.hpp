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

enum class OrderType : std::uint8_t {
    Limit,              // trade what it can at its price or better, then wait in the book
    ImmediateOrCancel,  // trade what it can at its price or better, cancel the rest
    Market,             // trade what it can at any price, cancel the rest
};

// A request to place an order.
struct NewOrder {
    OrderId id;
    Side side;
    OrderType type;
    Price price;  // ignored for Market orders
    Quantity quantity;
};

// An order waiting in the book.
struct Order {
    OrderId id;
    Side side;
    Price price;
    Quantity quantity;  // what is still unfilled
};

// ---- Events ----------------------------------------------------------------
//
// Everything the book does is reported as an Event, in the order it happened.
// Which fields carry meaning depends on the type:
//
//   Accepted   order_id, side, price (0 for market), quantity as submitted
//   Rejected   order_id, reason
//   Trade      order_id = incoming order, resting_id = order it matched,
//              side = incoming order's side, price = trade price, quantity = fill size
//   Cancelled  order_id, side, price, quantity = unfilled amount removed
//   Modified   order_id, side, price = new price, quantity = new unfilled amount

enum class EventType : std::uint8_t { Accepted, Rejected, Trade, Cancelled, Modified };

enum class RejectReason : std::uint8_t {
    None,
    ZeroQuantity,
    InvalidPrice,  // limit price outside the book's price band (zero and below always are)
    DuplicateId,   // an order with this ID is already waiting in the book
    UnknownOrder,  // cancel or modify of an order that is not in the book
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
