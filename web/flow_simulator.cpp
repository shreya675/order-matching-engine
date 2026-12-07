#include "flow_simulator.hpp"

#include <algorithm>

namespace ome::web {

FlowSimulator::FlowSimulator(std::uint64_t seed, std::size_t target_orders)
    : rng_(seed), target_orders_(std::max<std::size_t>(target_orders, 1)) {}

void FlowSimulator::step(OrderBook& book, OrderBook::Events& out) {
    drift();

    // The cancel rate scales with depth, which keeps the book near its target size.
    const std::uint64_t cancels_per_thousand =
        std::min<std::uint64_t>(400 * live_.size() / target_orders_, 800);
    if (pick(1000) < cancels_per_thousand) {
        cancel_one(book, out);
        return;
    }

    const std::uint64_t roll = pick(100);
    if (roll < 8) {
        modify_one(book, out);
    } else if (roll < 20) {
        place_aggressive(book, out, /*at_any_price=*/false);
    } else if (roll < 26) {
        place_aggressive(book, out, /*at_any_price=*/true);
    } else {
        place_passive(book, out);
    }
}

// One-tick random walk, on about 1 step in 6.
void FlowSimulator::drift() {
    if (pick(6) != 0) {
        return;
    }
    fair_value_ += (pick(2) == 0) ? 1 : -1;
    fair_value_ = std::clamp(fair_value_, kMinFairValue, kMaxFairValue);
}

// Priced so that it rests.
void FlowSimulator::place_passive(OrderBook& book, OrderBook::Events& out) {
    const Side side = (pick(2) == 0) ? Side::Buy : Side::Sell;
    const OrderId id = next_id_++;
    const Price price = passive_price(book, side);
    book.submit(NewOrder{id, side, OrderType::Limit, price, lots(40)}, out);
    if (book.contains(id)) {
        live_.push_back(LiveOrder{id, side, price});
    }
}

// IOC reaching up to two ticks into the book, or a market order. Falls back to
// a passive order if the opposite side is empty.
void FlowSimulator::place_aggressive(OrderBook& book, OrderBook::Events& out, bool at_any_price) {
    const Side side = aggressive_side(book);
    const auto opposite_best = (side == Side::Buy) ? book.best_ask() : book.best_bid();
    if (!opposite_best) {
        place_passive(book, out);
        return;
    }

    const OrderId id = next_id_++;
    if (at_any_price) {
        book.submit(NewOrder{id, side, OrderType::Market, 0, lots(12)}, out);
        return;
    }
    const Price reach = static_cast<Price>(pick(3));
    const Price price = (side == Side::Buy) ? *opposite_best + reach : *opposite_best - reach;
    book.submit(NewOrder{id, side, OrderType::ImmediateOrCancel,
                         std::clamp(price, book.min_price(), book.max_price()), lots(20)},
                out);
}

void FlowSimulator::cancel_one(OrderBook& book, OrderBook::Events& out) {
    std::size_t position = 0;
    if (!pick_live(book, position)) {
        place_passive(book, out);
        return;
    }
    book.cancel(live_[position].id, out);
    forget(position);
}

// Half change only the quantity; the rest also move to a new passive price.
void FlowSimulator::modify_one(OrderBook& book, OrderBook::Events& out) {
    std::size_t position = 0;
    if (!pick_live(book, position)) {
        place_passive(book, out);
        return;
    }
    const LiveOrder order = live_[position];
    const Price price = (pick(2) == 0) ? order.price : passive_price(book, order.side);

    book.modify(order.id, price, lots(30), out);
    if (book.contains(order.id)) {
        live_[position].price = price;
    } else {
        forget(position);  // traded away at the new price
    }
}

Price FlowSimulator::passive_price(const OrderBook& book, Side side) {
    // 60% near the market, the rest further out.
    const bool near_market = pick(100) < 60;
    const Price distance = 1 + static_cast<Price>(near_market ? pick(8) : pick(30));

    Price price = 0;
    if (side == Side::Buy) {
        price = fair_value_ - distance;
        if (const auto best_ask = book.best_ask()) {
            price = std::min(price, *best_ask - 1);
        }
    } else {
        price = fair_value_ + distance;
        if (const auto best_bid = book.best_bid()) {
            price = std::max(price, *best_bid + 1);
        }
    }
    return std::clamp(price, book.min_price(), book.max_price());
}

// Biased towards pushing the book to the fair value.
Side FlowSimulator::aggressive_side(const OrderBook& book) {
    const auto best_bid = book.best_bid();
    const auto best_ask = book.best_ask();
    std::uint64_t buy_percent = 50;
    if (best_bid && best_ask) {
        const Price twice_mid = *best_bid + *best_ask;
        if (2 * fair_value_ > twice_mid) {
            buy_percent = 75;
        } else if (2 * fair_value_ < twice_mid) {
            buy_percent = 25;
        }
    }
    return pick(100) < buy_percent ? Side::Buy : Side::Sell;
}

bool FlowSimulator::pick_live(const OrderBook& book, std::size_t& position) {
    while (!live_.empty()) {
        position = static_cast<std::size_t>(pick(live_.size()));
        if (book.contains(live_[position].id)) {
            return true;
        }
        forget(position);  // no longer in the book
    }
    return false;
}

// Swap-and-pop removal.
void FlowSimulator::forget(std::size_t position) {
    live_[position] = live_.back();
    live_.pop_back();
}

}  // namespace ome::web
