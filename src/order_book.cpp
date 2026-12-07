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
        level.head = slot;
    } else {
        pool_[level.tail].next = slot;
    }
    level.tail = slot;
}

void OrderBook::unlink(Level& level, Slot slot) {
    const OrderPool::Node& node = pool_[slot];

    // Unlink from the doubly linked list, fixing up head/tail at the ends.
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
        const Price best = opposite.best_price();
        if (!crosses(best)) {
            break;  // no longer crosses
        }

        Level& level = opposite.level(best);
        while (incoming.quantity > 0 && !level.empty()) {
            const Slot slot = level.head;  // oldest order at this level
            Order& resting = pool_[slot].order;
            const Quantity fill = std::min(incoming.quantity, resting.quantity);

            // Trades execute at the resting order's price.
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
            opposite.mark_empty(best);
        }
    }
}

template <typename Levels>
void OrderBook::rest(const Order& order, Levels& own_side) {
    const Slot slot = pool_.allocate(order);
    Level& level = own_side.level(order.price);
    if (level.empty()) {
        own_side.mark_occupied(order.price);
    }
    append(level, slot);
    index_.insert(order.id, slot);
}

void OrderBook::execute(Order& incoming, OrderType type, Events& out) {
    const bool any_price = (type == OrderType::Market);
    const Price limit = incoming.price;

    if (incoming.side == Side::Buy) {
        match(incoming, asks_, [=](Price ask) { return any_price || ask <= limit; }, out);
    } else {
        match(incoming, bids_, [=](Price bid) { return any_price || bid >= limit; }, out);
    }

    if (incoming.quantity == 0) {
        return;  // fully filled
    }

    if (type == OrderType::Limit) {
        if (incoming.side == Side::Buy) {
            rest(incoming, bids_);
        } else {
            rest(incoming, asks_);
        }
    } else {
        // IOC and market orders never rest.
        out.push_back(cancelled(incoming));
    }
}

// ---- Public operations ---------------------------------------------------

namespace {

// The band starts at 1 tick or above, and max >= min.
Price valid_min(Price min_price) { return std::max<Price>(min_price, 1); }
Price valid_max(Price min_price, Price max_price) {
    return std::max(max_price, valid_min(min_price));
}

}  // namespace

OrderBook::OrderBook(Price min_price, Price max_price)
    : min_price_(valid_min(min_price)),
      max_price_(valid_max(min_price, max_price)),
      bids_(min_price_, max_price_),
      asks_(min_price_, max_price_) {}

bool OrderBook::submit(const NewOrder& request, Events& out) {
    const bool is_market = (request.type == OrderType::Market);

    if (request.quantity == 0) {
        return reject(request.id, RejectReason::ZeroQuantity, out);
    }
    if (!is_market && !in_band(request.price)) {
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
    const Slot slot = index_.find(id);
    if (slot == OrderPool::kNone) {
        return reject(id, RejectReason::UnknownOrder, out);
    }

    out.push_back(cancelled(pool_[slot].order));
    remove(slot);
    return true;
}

bool OrderBook::modify(OrderId id, Price new_price, Quantity new_quantity, Events& out) {
    const Slot slot = index_.find(id);
    if (slot == OrderPool::kNone) {
        return reject(id, RejectReason::UnknownOrder, out);
    }
    if (new_quantity == 0) {
        return reject(id, RejectReason::ZeroQuantity, out);
    }
    if (!in_band(new_price)) {
        return reject(id, RejectReason::InvalidPrice, out);
    }

    Order& current = pool_[slot].order;

    if (new_price == current.price && new_quantity <= current.quantity) {
        // Reducing size in place keeps queue priority.
        current.quantity = new_quantity;
        out.push_back(modified(current));
        return true;
    }

    // Anything else is cancel-and-replace: back of the queue at the new price.
    Order replacement{id, current.side, new_price, new_quantity};
    remove(slot);  // invalidates `current`
    out.push_back(modified(replacement));
    execute(replacement, OrderType::Limit, out);
    return true;
}

// ---- Removal -------------------------------------------------------------

template <typename Levels>
void OrderBook::erase_from(Levels& side, Price price, Slot slot) {
    Level& level = side.level(price);
    unlink(level, slot);
    if (level.empty()) {
        side.mark_empty(price);
    }
}

void OrderBook::remove(Slot slot) {
    const Order& order = pool_[slot].order;
    if (order.side == Side::Buy) {
        erase_from(bids_, order.price, slot);
    } else {
        erase_from(asks_, order.price, slot);
    }
    index_.erase(order.id);
    pool_.release(slot);
}

// ---- Queries -------------------------------------------------------------

std::optional<Price> OrderBook::best_bid() const {
    if (bids_.empty()) {
        return std::nullopt;
    }
    return bids_.best_price();
}

std::optional<Price> OrderBook::best_ask() const {
    if (asks_.empty()) {
        return std::nullopt;
    }
    return asks_.best_price();
}

template <typename Levels>
Quantity OrderBook::total_at(const Levels& side, Price price) const {
    if (!in_band(price)) {
        return 0;
    }
    Quantity total = 0;
    for (Slot slot = side.level(price).head; slot != OrderPool::kNone; slot = pool_[slot].next) {
        total += pool_[slot].order.quantity;
    }
    return total;
}

Quantity OrderBook::volume_at(Side side, Price price) const {
    return side == Side::Buy ? total_at(bids_, price) : total_at(asks_, price);
}

template <typename Levels>
std::vector<DepthLevel> OrderBook::depth_of(const Levels& side, std::size_t max_levels) const {
    std::vector<DepthLevel> levels;
    if (side.empty() || max_levels == 0) {
        return levels;
    }

    Price price = side.best_price();
    while (true) {
        DepthLevel level{price, 0, 0};
        for (Slot slot = side.level(price).head; slot != OrderPool::kNone;
             slot = pool_[slot].next) {
            level.quantity += pool_[slot].order.quantity;
            ++level.orders;
        }
        levels.push_back(level);

        Price next = 0;
        if (levels.size() == max_levels || !side.next_worse_price(price, next)) {
            return levels;
        }
        price = next;
    }
}

std::vector<DepthLevel> OrderBook::depth(Side side, std::size_t max_levels) const {
    return side == Side::Buy ? depth_of(bids_, max_levels) : depth_of(asks_, max_levels);
}

Quantity OrderBook::open_quantity(OrderId id) const {
    const Slot slot = index_.find(id);
    return slot == OrderPool::kNone ? 0 : pool_[slot].order.quantity;
}

}  // namespace ome
