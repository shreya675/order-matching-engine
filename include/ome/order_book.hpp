#pragma once

#include <cstddef>
#include <optional>
#include <vector>

#include "ome/order_index.hpp"
#include "ome/order_pool.hpp"
#include "ome/price_ladder.hpp"
#include "ome/types.hpp"

namespace ome {

// Aggregated view of one price level.
struct DepthLevel {
    Price price;
    Quantity quantity;   // total resting quantity
    std::size_t orders;  // number of orders
};

// Single-instrument limit order book with price-time priority.
//
// Every call appends its events to a caller-owned vector and returns true if the
// request was accepted. Limit prices must lie inside the band given at
// construction. Not thread-safe.
class OrderBook {
public:
    using Events = std::vector<Event>;

    static constexpr Price kDefaultMinPrice = 1;
    static constexpr Price kDefaultMaxPrice = 200'000;

    // Accepts limit prices in [min_price, max_price]. Memory grows with the band width.
    explicit OrderBook(Price min_price = kDefaultMinPrice, Price max_price = kDefaultMaxPrice);

    Price min_price() const { return min_price_; }
    Price max_price() const { return max_price_; }

    // Emits Accepted, then one Trade per fill. The remainder of a Limit order rests;
    // the remainder of an IOC or Market order is cancelled.
    // Rejects: zero quantity, price outside the band, duplicate ID.
    bool submit(const NewOrder& order, Events& out);

    bool cancel(OrderId id, Events& out);

    // Same price and quantity <= current keeps queue position. Any other change
    // re-queues the order at the back of the new price and may trade immediately.
    // Rejects: unknown ID, zero quantity, price outside the band.
    bool modify(OrderId id, Price new_price, Quantity new_quantity, Events& out);

    std::optional<Price> best_bid() const;

    std::optional<Price> best_ask() const;

    // Total resting quantity at one price.
    Quantity volume_at(Side side, Price price) const;

    // Top `max_levels` levels on one side, best first. O(orders at those levels).
    std::vector<DepthLevel> depth(Side side, std::size_t max_levels) const;

    // Remaining quantity of a resting order, or 0 if it is not in the book.
    Quantity open_quantity(OrderId id) const;

    std::size_t order_count() const { return index_.size(); }

    bool contains(OrderId id) const { return index_.contains(id); }

private:
    using Slot = OrderPool::Slot;

    using BidLevels = PriceLadder<BestIs::Highest>;
    using AskLevels = PriceLadder<BestIs::Lowest>;

    bool in_band(Price price) const { return price >= min_price_ && price <= max_price_; }

    // Matches `incoming`, then rests or cancels the remainder depending on type.
    void execute(Order& incoming, OrderType type, Events& out);

    template <typename Levels, typename Crosses>
    void match(Order& incoming, Levels& opposite, Crosses crosses, Events& out);

    template <typename Levels>
    void rest(const Order& order, Levels& own_side);

    // Removes a resting order from its level, the index and the pool.
    void remove(Slot slot);

    template <typename Levels>
    void erase_from(Levels& side, Price price, Slot slot);

    template <typename Levels>
    Quantity total_at(const Levels& side, Price price) const;

    template <typename Levels>
    std::vector<DepthLevel> depth_of(const Levels& side, std::size_t max_levels) const;

    void append(Level& level, Slot slot);  // push back
    void unlink(Level& level, Slot slot);  // remove from anywhere

    Price min_price_;
    Price max_price_;

    OrderPool pool_;
    BidLevels bids_;
    AskLevels asks_;

    // Order ID -> pool slot.
    OrderIndex index_;
};

}  // namespace ome
