#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

#include "ome/order_pool.hpp"
#include "ome/types.hpp"

namespace ome {

// A limit order book for one instrument, matched by price-time priority:
//   1. the best price trades first (highest bid, lowest ask);
//   2. at the same price, the order that arrived first trades first.
//
// Every operation appends what happened to an Events list supplied by the
// caller, and also returns true if the request was accepted. The caller owns
// the list so it can be reused between calls without allocating each time.
//
// Not thread-safe. It is meant to be owned by a single matching thread.
class OrderBook {
public:
    using Events = std::vector<Event>;

    // Place an order. Emits Accepted, then one Trade per fill. A Limit order's
    // unfilled remainder waits in the book. An ImmediateOrCancel or Market
    // order's remainder is cancelled (one Cancelled event).
    // Rejected for: zero quantity, a limit price of zero or less, or an ID
    // that is already waiting in the book.
    bool submit(const NewOrder& order, Events& out);

    // Remove a waiting order. Rejected if no such order is in the book.
    bool cancel(OrderId id, Events& out);

    // Change a waiting order's price and/or unfilled quantity.
    //   - Same price and a smaller (or equal) quantity: the order keeps its
    //     place in the queue.
    //   - New price or a larger quantity: the order moves to the back of the
    //     queue at its new price, and trades at once if that price crosses.
    // Rejected for an unknown order, zero quantity, or a price of zero or less.
    bool modify(OrderId id, Price new_price, Quantity new_quantity, Events& out);

    // Highest price any buyer is waiting at. Empty if there are no bids.
    std::optional<Price> best_bid() const;

    // Lowest price any seller is waiting at. Empty if there are no asks.
    std::optional<Price> best_ask() const;

    // Total unfilled quantity waiting at one price on one side.
    Quantity volume_at(Side side, Price price) const;

    // Number of orders waiting in the book.
    std::size_t order_count() const { return index_.size(); }

    bool contains(OrderId id) const { return index_.count(id) != 0; }

private:
    using Slot = OrderPool::Slot;

    // All orders at one price, as a first-in-first-out queue. The orders
    // themselves live in the pool; a level only records which slot is at the
    // front (the oldest order) and which is at the back (the newest). Each
    // order's `prev` and `next` chain the rest together, so an order can be
    // taken out of the middle in O(1) without searching.
    struct Level {
        Slot head = OrderPool::kNone;
        Slot tail = OrderPool::kNone;

        bool empty() const { return head == OrderPool::kNone; }
    };

    // Bids iterate from the highest price down, asks from the lowest price up,
    // so begin() is always the best price on either side.
    using BidLevels = std::map<Price, Level, std::greater<Price>>;
    using AskLevels = std::map<Price, Level>;

    // Which pool slot each waiting order is in, so cancel() does not have to
    // search. The slot's Order already records its side and price.
    using Index = std::unordered_map<OrderId, Slot>;

    // Match `incoming`, then rest or cancel whatever is left, by order type.
    void execute(Order& incoming, OrderType type, Events& out);

    // Trade `incoming` against `opposite` while `crosses(best price)` holds.
    template <typename Levels, typename Crosses>
    void match(Order& incoming, Levels& opposite, Crosses crosses, Events& out);

    // Put the unfilled remainder of an order at the back of its price level.
    template <typename Levels>
    void rest(const Order& order, Levels& own_side);

    // Take a waiting order out of its price level, the index and the pool.
    void remove(Index::iterator entry);

    template <typename Levels>
    void erase_from(Levels& side, Price price, Slot slot);

    template <typename Levels>
    Quantity total_at(const Levels& side, Price price) const;

    // Queue operations on one price level.
    void append(Level& level, Slot slot);  // join the back of the queue
    void unlink(Level& level, Slot slot);  // leave the queue from anywhere in it

    OrderPool pool_;
    BidLevels bids_;
    AskLevels asks_;
    Index index_;
};

}  // namespace ome
