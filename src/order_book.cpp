#include "ome/order_book.hpp"

#include <algorithm>
#include <iterator>

namespace ome {

// ---- Event builders ------------------------------------------------------

namespace {

Event accepted(const Order& order) {
    return Event{EventType::Accepted, RejectReason::None, order.side, order.id, 0,
                 order.price,         order.quantity};
}

Event trade(const Order& incoming, const Order& resting, Quantity fill) {
    return Event{EventType::Trade, RejectReason::None, incoming.side, incoming.id,
                 resting.id,       resting.price,      fill};
}

Event cancelled(const Order& order) {
    return Event{EventType::Cancelled, RejectReason::None, order.side, order.id, 0,
                 order.price,          order.quantity};
}

Event modified(const Order& order) {
    return Event{EventType::Modified, RejectReason::None, order.side, order.id, 0,
                 order.price,         order.quantity};
}

// Records a rejection and returns false, so callers can `return reject(...)`.
bool reject(OrderId id, RejectReason reason, OrderBook::Events& out) {
    out.push_back(Event{EventType::Rejected, reason, Side::Buy, id, 0, 0, 0});
    return false;
}

}  // namespace

// ---- Queues of orders at one price ---------------------------------------

void OrderBook::append(Level& level, Slot slot) {
    OrderPool::Node& node = pool_[slot];
    node.prev = level.tail;
    node.next = OrderPool::kNone;

    if (level.tail == OrderPool::kNone) {
        level.head = slot;  // the queue was empty
    } else {
        pool_[level.tail].next = slot;
    }
    level.tail = slot;
}

void OrderBook::unlink(Level& level, Slot slot) {
    const OrderPool::Node& node = pool_[slot];

    // Join the order ahead of this one to the order behind it. If there is no
    // order ahead, this was the front, so the level's head moves instead; and
    // likewise for the back.
    if (node.prev == OrderPool::kNone) {
        level.head = node.next;
    } else {
        pool_[node.prev].next = node.next;
    }
    if (node.next == OrderPool::kNone) {
        level.tail = node.prev;
    } else {
        pool_[node.next].prev = node.prev;
    }
}

// ---- Matching ------------------------------------------------------------

template <typename Levels, typename Crosses>
void OrderBook::match(Order& incoming, Levels& opposite, Crosses crosses, Events& out) {
    while (incoming.quantity > 0 && !opposite.empty()) {
        auto best = opposite.begin();  // best price on the other side
        if (!crosses(best->first)) {
            break;  // prices no longer overlap, so nothing more can trade
        }

        Level& level = best->second;
        while (incoming.quantity > 0 && !level.empty()) {
            const Slot slot = level.head;  // oldest order at this price
            Order& resting = pool_[slot].order;
            const Quantity fill = std::min(incoming.quantity, resting.quantity);

            // A trade always happens at the resting order's price.
            out.push_back(trade(incoming, resting, fill));
            incoming.quantity -= fill;
            resting.quantity -= fill;

            if (resting.quantity == 0) {
                index_.erase(resting.id);
                unlink(level, slot);
                pool_.release(slot);
            }
        }

        if (level.empty()) {
            opposite.erase(best);  // never leave an empty price level behind
        }
    }
}

template <typename Levels>
void OrderBook::rest(const Order& order, Levels& own_side) {
    const Slot slot = pool_.allocate(order);
    append(own_side[order.price], slot);  // creates the level if it is new
    index_[order.id] = slot;
}

void OrderBook::execute(Order& incoming, OrderType type, Events& out) {
    // A market order takes any price. The others stop at their limit.
    const bool any_price = (type == OrderType::Market);
    const Price limit = incoming.price;

    if (incoming.side == Side::Buy) {
        // A buyer trades with sellers asking the buyer's limit or less.
        match(incoming, asks_, [=](Price ask) { return any_price || ask <= limit; }, out);
    } else {
        // A seller trades with buyers bidding the seller's limit or more.
        match(incoming, bids_, [=](Price bid) { return any_price || bid >= limit; }, out);
    }

    if (incoming.quantity == 0) {
        return;  // completely filled
    }

    if (type == OrderType::Limit) {
        if (incoming.side == Side::Buy) {
            rest(incoming, bids_);
        } else {
            rest(incoming, asks_);
        }
    } else {
        // ImmediateOrCancel and Market orders never wait in the book.
        out.push_back(cancelled(incoming));
    }
}

// ---- Public operations ---------------------------------------------------

bool OrderBook::submit(const NewOrder& request, Events& out) {
    const bool is_market = (request.type == OrderType::Market);

    if (request.quantity == 0) {
        return reject(request.id, RejectReason::ZeroQuantity, out);
    }
    if (!is_market && request.price <= 0) {
        return reject(request.id, RejectReason::InvalidPrice, out);
    }
    if (contains(request.id)) {
        return reject(request.id, RejectReason::DuplicateId, out);
    }

    Order incoming{request.id, request.side, is_market ? 0 : request.price, request.quantity};
    out.push_back(accepted(incoming));
    execute(incoming, request.type, out);
    return true;
}

bool OrderBook::cancel(OrderId id, Events& out) {
    const auto entry = index_.find(id);
    if (entry == index_.end()) {
        return reject(id, RejectReason::UnknownOrder, out);
    }

    out.push_back(cancelled(pool_[entry->second].order));
    remove(entry);
    return true;
}

bool OrderBook::modify(OrderId id, Price new_price, Quantity new_quantity, Events& out) {
    const auto entry = index_.find(id);
    if (entry == index_.end()) {
        return reject(id, RejectReason::UnknownOrder, out);
    }
    if (new_quantity == 0) {
        return reject(id, RejectReason::ZeroQuantity, out);
    }
    if (new_price <= 0) {
        return reject(id, RejectReason::InvalidPrice, out);
    }

    Order& current = pool_[entry->second].order;

    if (new_price == current.price && new_quantity <= current.quantity) {
        // Shrinking an order does not disadvantage anyone behind it, so it
        // keeps its place in the queue.
        current.quantity = new_quantity;
        out.push_back(modified(current));
        return true;
    }

    // A new price or a larger size would jump the queue if it kept its place,
    // so it is treated as cancel-and-replace: back of the queue at the new
    // price, and it may trade immediately if that price crosses.
    Order replacement{id, current.side, new_price, new_quantity};
    remove(entry);  // `current` is gone after this line
    out.push_back(modified(replacement));
    execute(replacement, OrderType::Limit, out);
    return true;
}

// ---- Removal -------------------------------------------------------------

template <typename Levels>
void OrderBook::erase_from(Levels& side, Price price, Slot slot) {
    const auto level = side.find(price);
    unlink(level->second, slot);
    if (level->second.empty()) {
        side.erase(level);
    }
}

void OrderBook::remove(Index::iterator entry) {
    const Slot slot = entry->second;
    const Order& order = pool_[slot].order;
    if (order.side == Side::Buy) {
        erase_from(bids_, order.price, slot);
    } else {
        erase_from(asks_, order.price, slot);
    }
    pool_.release(slot);
    index_.erase(entry);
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

template <typename Levels>
Quantity OrderBook::total_at(const Levels& side, Price price) const {
    const auto level = side.find(price);
    if (level == side.end()) {
        return 0;
    }
    Quantity total = 0;
    for (Slot slot = level->second.head; slot != OrderPool::kNone; slot = pool_[slot].next) {
        total += pool_[slot].order.quantity;
    }
    return total;
}

Quantity OrderBook::volume_at(Side side, Price price) const {
    return side == Side::Buy ? total_at(bids_, price) : total_at(asks_, price);
}

}  // namespace ome
