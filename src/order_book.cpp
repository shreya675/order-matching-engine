#include "ome/order_book.hpp"

#include <algorithm>
#include <iterator>

namespace ome {

// ---- Matching ------------------------------------------------------------

template <typename Levels, typename Crosses>
void OrderBook::match(Order& incoming, Levels& opposite, Crosses crosses,
                      std::vector<Trade>& trades) {
    while (incoming.quantity > 0 && !opposite.empty()) {
        auto best = opposite.begin();  // best price on the other side
        if (!crosses(best->first)) {
            break;  // prices no longer overlap, so nothing more can trade
        }

        Level& level = best->second;
        while (incoming.quantity > 0 && !level.empty()) {
            Order& resting = level.front();  // oldest order at this price
            const Quantity fill = std::min(incoming.quantity, resting.quantity);

            trades.push_back(Trade{resting.id, incoming.id, resting.price, fill});
            incoming.quantity -= fill;
            resting.quantity -= fill;

            if (resting.quantity == 0) {
                index_.erase(resting.id);
                level.pop_front();
            }
        }

        if (level.empty()) {
            opposite.erase(best);  // never leave an empty price level behind
        }
    }
}

template <typename Levels>
void OrderBook::rest(const Order& order, Levels& own_side) {
    Level& level = own_side[order.price];  // creates the level if it is new
    level.push_back(order);                // back of the queue: newest order
    index_[order.id] = Locator{order.side, order.price, std::prev(level.end())};
}

AddResult OrderBook::add_limit_order(OrderId id, Side side, Price price, Quantity quantity) {
    AddResult result;
    if (quantity == 0 || contains(id)) {
        return result;  // rejected: accepted stays false
    }
    result.accepted = true;

    Order incoming{id, side, price, quantity};

    if (side == Side::Buy) {
        // A buyer trades with any seller asking the buyer's price or less.
        match(incoming, asks_, [price](Price ask) { return ask <= price; }, result.trades);
        if (incoming.quantity > 0) {
            rest(incoming, bids_);
        }
    } else {
        // A seller trades with any buyer bidding the seller's price or more.
        match(incoming, bids_, [price](Price bid) { return bid >= price; }, result.trades);
        if (incoming.quantity > 0) {
            rest(incoming, asks_);
        }
    }
    return result;
}

// ---- Cancel --------------------------------------------------------------

template <typename Levels>
void OrderBook::erase_from(Levels& side, const Locator& where) {
    const auto level = side.find(where.price);
    level->second.erase(where.position);
    if (level->second.empty()) {
        side.erase(level);
    }
}

bool OrderBook::cancel(OrderId id) {
    const auto found = index_.find(id);
    if (found == index_.end()) {
        return false;
    }

    const Locator where = found->second;
    if (where.side == Side::Buy) {
        erase_from(bids_, where);
    } else {
        erase_from(asks_, where);
    }
    index_.erase(found);
    return true;
}

// ---- Queries -------------------------------------------------------------

std::optional<Price> OrderBook::best_bid() const {
    if (bids_.empty()) {
        return std::nullopt;
    }
    return bids_.begin()->first;
}

std::optional<Price> OrderBook::best_ask() const {
    if (asks_.empty()) {
        return std::nullopt;
    }
    return asks_.begin()->first;
}

namespace {

template <typename Levels>
Quantity total_at(const Levels& side, Price price) {
    const auto level = side.find(price);
    if (level == side.end()) {
        return 0;
    }
    Quantity total = 0;
    for (const Order& order : level->second) {
        total += order.quantity;
    }
    return total;
}

}  // namespace

Quantity OrderBook::volume_at(Side side, Price price) const {
    return side == Side::Buy ? total_at(bids_, price) : total_at(asks_, price);
}

}  // namespace ome
