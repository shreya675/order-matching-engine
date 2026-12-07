#pragma once

#include <cstddef>
#include <optional>
#include <vector>

#include "ome/order_index.hpp"
#include "ome/order_pool.hpp"
#include "ome/price_ladder.hpp"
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
// The book accepts prices inside a fixed band, chosen when it is created, in
// the same way an exchange sets a daily price band for each instrument.
//
// Not thread-safe. It is meant to be owned by a single matching thread.
class OrderBook {
public:
    using Events = std::vector<Event>;

    // The band used when none is given: Rs 0.01 to Rs 2,000.00 in paise.
    static constexpr Price kDefaultMinPrice = 1;
    static constexpr Price kDefaultMaxPrice = 200'000;

    // Creates a book that accepts limit prices from `min_price` to `max_price`
    // inclusive. The lowest possible price is 1 tick; a smaller `min_price` is
    // raised to 1, and a `max_price` below the minimum is raised to match it.
    // Memory use grows with the width of the band (about 16 bytes per price).
    explicit OrderBook(Price min_price = kDefaultMinPrice, Price max_price = kDefaultMaxPrice);

    Price min_price() const { return min_price_; }
    Price max_price() const { return max_price_; }

    // Place an order. Emits Accepted, then one Trade per fill. A Limit order's
    // unfilled remainder waits in the book. An ImmediateOrCancel or Market
    // order's remainder is cancelled (one Cancelled event).
    // Rejected for: zero quantity, a limit price outside the price band, or
    // an ID that is already waiting in the book.
    bool submit(const NewOrder& order, Events& out);

    // Remove a waiting order. Rejected if no such order is in the book.
    bool cancel(OrderId id, Events& out);

    // Change a waiting order's price and/or unfilled quantity.
    //   - Same price and a smaller (or equal) quantity: the order keeps its
    //     place in the queue.
    //   - New price or a larger quantity: the order moves to the back of the
    //     queue at its new price, and trades at once if that price crosses.
    // Rejected for an unknown order, zero quantity, or a price outside the band.
    bool modify(OrderId id, Price new_price, Quantity new_quantity, Events& out);

    // Highest price any buyer is waiting at. Empty if there are no bids.
    std::optional<Price> best_bid() const;

    // Lowest price any seller is waiting at. Empty if there are no asks.
    std::optional<Price> best_ask() const;

    // Total unfilled quantity waiting at one price on one side.
    Quantity volume_at(Side side, Price price) const;

    // Number of orders waiting in the book.
    std::size_t order_count() const { return index_.size(); }

    bool contains(OrderId id) const { return index_.contains(id); }

private:
    using Slot = OrderPool::Slot;

    // Buyers want the highest bid first, sellers the lowest ask first.
    using BidLevels = PriceLadder<BestIs::Highest>;
    using AskLevels = PriceLadder<BestIs::Lowest>;

    bool in_band(Price price) const { return price >= min_price_ && price <= max_price_; }

    // Match `incoming`, then rest or cancel whatever is left, by order type.
    void execute(Order& incoming, OrderType type, Events& out);

    // Trade `incoming` against `opposite` while `crosses(best price)` holds.
    template <typename Levels, typename Crosses>
    void match(Order& incoming, Levels& opposite, Crosses crosses, Events& out);

    // Put the unfilled remainder of an order at the back of its price level.
    template <typename Levels>
    void rest(const Order& order, Levels& own_side);

    // Take a waiting order out of its price level, the index and the pool.
    void remove(Slot slot);

    template <typename Levels>
    void erase_from(Levels& side, Price price, Slot slot);

    template <typename Levels>
    Quantity total_at(const Levels& side, Price price) const;

    // Queue operations on one price level.
    void append(Level& level, Slot slot);  // join the back of the queue
    void unlink(Level& level, Slot slot);  // leave the queue from anywhere in it

    Price min_price_;
    Price max_price_;

    OrderPool pool_;  // every waiting order
    BidLevels bids_;  // a queue of orders for every price in the band
    AskLevels asks_;

    // Which pool slot each waiting order is in, so cancel() and modify() do
    // not have to search. The slot's Order already records its side and price.
    OrderIndex index_;
};

}  // namespace ome
