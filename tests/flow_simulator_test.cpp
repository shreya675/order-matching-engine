#include "flow_simulator.hpp"

#include <gtest/gtest.h>

#include <vector>

#include "ome/order_book.hpp"

using ome::Event;
using ome::EventType;
using ome::NewOrder;
using ome::OrderBook;
using ome::OrderId;
using ome::OrderType;
using ome::Side;
using ome::web::FlowSimulator;

namespace {

using Events = OrderBook::Events;

constexpr ome::Price kLow = 9'000;
constexpr ome::Price kHigh = 11'000;

bool same(const Event& a, const Event& b) {
    return a.type == b.type && a.reason == b.reason && a.side == b.side &&
           a.order_id == b.order_id && a.resting_id == b.resting_id && a.price == b.price &&
           a.quantity == b.quantity;
}

std::size_t count(const Events& events, EventType type) {
    std::size_t total = 0;
    for (const Event& event : events) {
        total += (event.type == type) ? 1u : 0u;
    }
    return total;
}

}  // namespace

TEST(FlowSimulator, TheSameSeedGivesTheSameMarket) {
    OrderBook first_book(kLow, kHigh);
    OrderBook second_book(kLow, kHigh);
    FlowSimulator first(7);
    FlowSimulator second(7);
    Events first_events;
    Events second_events;

    for (int i = 0; i < 5'000; ++i) {
        first.step(first_book, first_events);
        second.step(second_book, second_events);
    }

    ASSERT_EQ(first_events.size(), second_events.size());
    for (std::size_t i = 0; i < first_events.size(); ++i) {
        ASSERT_TRUE(same(first_events[i], second_events[i])) << "event " << i;
    }
}

TEST(FlowSimulator, DifferentSeedsGiveDifferentMarkets) {
    OrderBook first_book(kLow, kHigh);
    OrderBook second_book(kLow, kHigh);
    FlowSimulator first(1);
    FlowSimulator second(2);
    Events first_events;
    Events second_events;

    for (int i = 0; i < 200; ++i) {
        first.step(first_book, first_events);
        second.step(second_book, second_events);
    }

    bool differ = first_events.size() != second_events.size();
    for (std::size_t i = 0; !differ && i < first_events.size(); ++i) {
        differ = !same(first_events[i], second_events[i]);
    }
    EXPECT_TRUE(differ);
}

TEST(FlowSimulator, BuildsABookWithBothSidesAndKeepsItNearTheTargetDepth) {
    OrderBook book(kLow, kHigh);
    FlowSimulator simulator(3, 150);
    Events events;

    for (int i = 0; i < 2'000; ++i) {
        simulator.step(book, events);
    }

    // After warm-up the depth stays near the target.
    for (int i = 0; i < 20'000; ++i) {
        events.clear();
        simulator.step(book, events);
        ASSERT_GE(book.order_count(), 50u) << "step " << i;
        ASSERT_LE(book.order_count(), 400u) << "step " << i;
        ASSERT_TRUE(book.best_bid().has_value()) << "step " << i;
        ASSERT_TRUE(book.best_ask().has_value()) << "step " << i;
        ASSERT_LT(*book.best_bid(), *book.best_ask()) << "step " << i;
    }
}

TEST(FlowSimulator, ProducesEveryKindOfActivityAndNoNonsense) {
    OrderBook book(kLow, kHigh);
    FlowSimulator simulator(5);
    Events events;

    for (int i = 0; i < 20'000; ++i) {
        simulator.step(book, events);
    }

    EXPECT_GT(count(events, EventType::Accepted), 5'000u);
    EXPECT_GT(count(events, EventType::Trade), 1'000u);
    EXPECT_GT(count(events, EventType::Cancelled), 3'000u);
    EXPECT_GT(count(events, EventType::Modified), 500u);
    // The simulator only touches orders it knows are resting.
    EXPECT_EQ(count(events, EventType::Rejected), 0u);

    for (const Event& event : events) {
        ASSERT_GE(event.order_id, FlowSimulator::kFirstOrderId);
        if (event.type == EventType::Trade) {
            ASSERT_GE(event.price, kLow);
            ASSERT_LE(event.price, kHigh);
        }
    }
}

TEST(FlowSimulator, PricesStayNearTheFairValue) {
    OrderBook book(kLow, kHigh);
    FlowSimulator simulator(11);
    Events events;

    for (int i = 0; i < 30'000; ++i) {
        events.clear();
        simulator.step(book, events);
        ASSERT_GE(simulator.fair_value(), FlowSimulator::kMinFairValue);
        ASSERT_LE(simulator.fair_value(), FlowSimulator::kMaxFairValue);
        if (i > 2'000) {
            const ome::Price twice_mid = *book.best_bid() + *book.best_ask();
            const ome::Price gap = twice_mid - 2 * simulator.fair_value();
            ASSERT_LT(gap < 0 ? -gap : gap, 80) << "step " << i;  // within 40 ticks
        }
    }
}

// Passive orders and modifies must rest; only aggressive orders trade on arrival.
TEST(FlowSimulator, OnlyAggressiveOrdersTradeOnArrival) {
    for (std::uint64_t seed = 1; seed <= 5; ++seed) {
        OrderBook book(kLow, kHigh);
        FlowSimulator simulator(seed);
        Events events;

        for (int i = 0; i < 20'000; ++i) {
            events.clear();
            simulator.step(book, events);
            if (count(events, EventType::Trade) == 0) {
                continue;
            }
            ASSERT_EQ(count(events, EventType::Modified), 0u) << "seed " << seed << ", step " << i;
            ASSERT_FALSE(book.contains(events[0].order_id)) << "seed " << seed << ", step " << i;
        }
    }
}

// User orders can arrive between simulated ones and do anything, such as
// emptying one side of the book.
TEST(FlowSimulator, CopesWithAVisitorEmptyingOneSideOfTheBook) {
    OrderBook book(kLow, kHigh);
    FlowSimulator simulator(9);
    Events events;
    for (int i = 0; i < 3'000; ++i) {
        simulator.step(book, events);
    }

    // A market order larger than the whole ask side.
    events.clear();
    book.submit(NewOrder{1, Side::Buy, OrderType::Market, 0, 10'000'000}, events);
    ASSERT_FALSE(book.best_ask().has_value());

    for (int i = 0; i < 3'000; ++i) {
        simulator.step(book, events);
    }
    ASSERT_TRUE(book.best_ask().has_value());
    ASSERT_TRUE(book.best_bid().has_value());
    EXPECT_LT(*book.best_bid(), *book.best_ask());
    EXPECT_EQ(count(events, EventType::Rejected), 0u);
}

TEST(FlowSimulator, StartsFromACompletelyEmptyBook) {
    OrderBook book(kLow, kHigh);
    FlowSimulator simulator(1);
    Events events;

    simulator.step(book, events);
    ASSERT_FALSE(events.empty());
    EXPECT_EQ(count(events, EventType::Rejected), 0u);
}

TEST(FlowSimulator, TradesWithAVisitorOrderLeftInItsWay) {
    OrderBook book(kLow, kHigh);
    FlowSimulator simulator(4);
    Events events;
    for (int i = 0; i < 2'000; ++i) {
        simulator.step(book, events);
    }

    // A user sell just above the best bid is the cheapest offer; simulated buyers
    // should take it.
    const OrderId visitor = 1;
    const ome::Price price = *book.best_bid() + 1;
    events.clear();
    book.submit(NewOrder{visitor, Side::Sell, OrderType::Limit, price, 20}, events);
    ASSERT_TRUE(book.contains(visitor));

    for (int i = 0; i < 2'000 && book.contains(visitor); ++i) {
        simulator.step(book, events);
    }
    EXPECT_FALSE(book.contains(visitor));

    std::uint64_t filled = 0;
    for (const Event& event : events) {
        if (event.type == EventType::Trade && event.resting_id == visitor) {
            EXPECT_EQ(event.price, price);  // at the resting order's price
            filled += event.quantity;
        }
    }
    EXPECT_EQ(filled, 20u);
}
