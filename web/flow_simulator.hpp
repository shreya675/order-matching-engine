#pragma once

#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

#include "ome/order_book.hpp"
#include "ome/types.hpp"

// Background order flow for the browser demo, so that the book has depth and
// user orders have something to trade against.
//
// Same model as the benchmark workload (drifting fair value, passive quotes
// around it, frequent cancels, some aggressive orders), but each command is
// chosen from the live state of the book, since user orders change it.

namespace ome::web {

class FlowSimulator {
public:
    // Simulated orders use IDs from here up; smaller IDs belong to the user.
    static constexpr OrderId kFirstOrderId = 1'000'000;

    // Fair value starts at Rs 100.00 and stays in this range.
    static constexpr Price kStartingFairValue = 10'000;
    static constexpr Price kMinFairValue = 9'500;
    static constexpr Price kMaxFairValue = 10'500;

    // `target_orders` is the number of simulated orders to hover around.
    explicit FlowSimulator(std::uint64_t seed = 1, std::size_t target_orders = 150);

    // Applies one simulated command to `book`.
    void step(OrderBook& book, OrderBook::Events& out);

    Price fair_value() const { return fair_value_; }

    // May include orders that have since traded; they are dropped lazily.
    std::size_t tracked_orders() const { return live_.size(); }

private:
    struct LiveOrder {
        OrderId id;
        Side side;
        Price price;
    };

    void drift();
    void place_passive(OrderBook& book, OrderBook::Events& out);
    void place_aggressive(OrderBook& book, OrderBook::Events& out, bool at_any_price);
    void cancel_one(OrderBook& book, OrderBook::Events& out);
    void modify_one(OrderBook& book, OrderBook::Events& out);

    Price passive_price(const OrderBook& book, Side side);
    Side aggressive_side(const OrderBook& book);

    // Picks a random live order, discarding entries that have left the book.
    bool pick_live(const OrderBook& book, std::size_t& position);
    void forget(std::size_t position);

    std::uint64_t pick(std::uint64_t bound) { return rng_() % bound; }
    Quantity lots(std::uint64_t max_lots) { return 5 * (1 + pick(max_lots)); }

    std::mt19937_64 rng_;
    std::size_t target_orders_;
    OrderId next_id_ = kFirstOrderId;
    Price fair_value_ = kStartingFairValue;
    std::vector<LiveOrder> live_;
};

}  // namespace ome::web
