#pragma once

#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

#include "ome/types.hpp"

namespace ome {

// What happened when an order was submitted.
struct AddResult {
    bool accepted = false;      // false: zero quantity, or the ID is already in the book
    std::vector<Trade> trades;  // fills, in the order they happened
};

// A limit order book for one instrument, matched by price-time priority:
//   1. the best price trades first (highest bid, lowest ask);
//   2. at the same price, the order that arrived first trades first.
//
// Not thread-safe. It is meant to be owned by a single matching thread.
class OrderBook {
public:
    // Submit a limit order: "buy/sell up to `quantity` at `price` or better".
    // It first trades against the opposite side for as long as prices cross.
    // Whatever is left over then waits in the book.
    AddResult add_limit_order(OrderId id, Side side, Price price, Quantity quantity);

    // Remove a waiting order. Returns false if no such order is in the book
    // (never existed, already fully filled, or already cancelled).
    bool cancel(OrderId id);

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
    // All orders at one price, oldest at the front. std::list is used because
    // its iterators stay valid when other elements are added or removed, so
    // each order's position can be remembered for O(1) cancellation.
    using Level = std::list<Order>;

    // Bids iterate from the highest price down, asks from the lowest price up,
    // so begin() is always the best price on either side.
    using BidLevels = std::map<Price, Level, std::greater<Price>>;
    using AskLevels = std::map<Price, Level>;

    // Where a waiting order lives, so cancel() does not have to search.
    struct Locator {
        Side side;
        Price price;
        Level::iterator position;
    };

    // Trade `incoming` against `opposite` while `crosses(best price)` holds.
    template <typename Levels, typename Crosses>
    void match(Order& incoming, Levels& opposite, Crosses crosses, std::vector<Trade>& trades);

    // Put the unfilled remainder of an order at the back of its price level.
    template <typename Levels>
    void rest(const Order& order, Levels& own_side);

    template <typename Levels>
    void erase_from(Levels& side, const Locator& where);

    BidLevels bids_;
    AskLevels asks_;
    std::unordered_map<OrderId, Locator> index_;
};

}  // namespace ome
