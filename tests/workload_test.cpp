// Sanity checks on the benchmark workload generator.

#include "workload.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <set>
#include <vector>

#include "ome/order_book.hpp"
#include "ome/replay.hpp"

using ome::Command;
using ome::CommandType;
using ome::Event;
using ome::EventType;
using ome::OrderBook;
using ome::OrderType;
using ome::Price;
using ome::bench::Workload;
using ome::bench::WorkloadConfig;

namespace {

WorkloadConfig small_config(std::uint64_t seed = 7) {
    WorkloadConfig config;
    config.commands = 60'000;
    config.target_depth = 1'000;
    config.seed = seed;
    return config;
}

bool same_command(const Command& a, const Command& b) {
    return a.type == b.type && a.id == b.id && a.side == b.side && a.order_type == b.order_type &&
           a.price == b.price && a.quantity == b.quantity;
}

bool same_commands(const std::vector<Command>& a, const std::vector<Command>& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), same_command);
}

struct Outcome {
    std::size_t depth_after_prefill = 0;
    std::size_t min_depth = 0;
    std::size_t max_depth = 0;
    std::size_t trades = 0;
    std::size_t rejects = 0;
    std::size_t limit = 0;
    std::size_t ioc = 0;
    std::size_t market = 0;
    std::size_t cancel = 0;
    std::size_t modify = 0;
    std::set<Price> trade_prices;  // distinct trade prices
};

Outcome run(const Workload& workload) {
    Outcome outcome;
    OrderBook book;
    OrderBook::Events events;

    for (const Command& command : workload.prefill) {
        ome::apply(book, command, events);
    }
    outcome.depth_after_prefill = book.order_count();
    outcome.min_depth = outcome.max_depth = book.order_count();

    for (const Command& command : workload.commands) {
        events.clear();
        ome::apply(book, command, events);

        for (const Event& event : events) {
            if (event.type == EventType::Trade) {
                ++outcome.trades;
                outcome.trade_prices.insert(event.price);
            }
            outcome.rejects += (event.type == EventType::Rejected) ? 1u : 0u;
        }
        if (command.type == CommandType::Cancel) {
            ++outcome.cancel;
        } else if (command.type == CommandType::Modify) {
            ++outcome.modify;
        } else if (command.order_type == OrderType::Limit) {
            ++outcome.limit;
        } else if (command.order_type == OrderType::ImmediateOrCancel) {
            ++outcome.ioc;
        } else {
            ++outcome.market;
        }
        outcome.min_depth = std::min(outcome.min_depth, book.order_count());
        outcome.max_depth = std::max(outcome.max_depth, book.order_count());
    }
    return outcome;
}

}  // namespace

TEST(Workload, SameSeedGivesExactlyTheSameStream) {
    const Workload first = ome::bench::generate_workload(small_config(7));
    const Workload second = ome::bench::generate_workload(small_config(7));

    EXPECT_TRUE(same_commands(first.prefill, second.prefill));
    EXPECT_TRUE(same_commands(first.commands, second.commands));
}

TEST(Workload, DifferentSeedsGiveDifferentStreams) {
    const Workload first = ome::bench::generate_workload(small_config(7));
    const Workload second = ome::bench::generate_workload(small_config(8));

    EXPECT_FALSE(same_commands(first.commands, second.commands));
}

TEST(Workload, ProducesTheRequestedNumberOfCommands) {
    const Workload workload = ome::bench::generate_workload(small_config());
    EXPECT_EQ(workload.commands.size(), 60'000u);
}

TEST(Workload, PrefillBringsTheBookToTheTargetDepth) {
    const Workload workload = ome::bench::generate_workload(small_config());
    const Outcome outcome = run(workload);

    EXPECT_EQ(outcome.depth_after_prefill, 1'000u);
}

TEST(Workload, BookDepthStaysNearTheTarget) {
    const Outcome outcome = run(ome::bench::generate_workload(small_config()));

    // Depth stays near the target of 1,000.
    EXPECT_GT(outcome.min_depth, 500u);
    EXPECT_LT(outcome.max_depth, 1'500u);
}

TEST(Workload, ContainsEveryKindOfCommandInSensibleProportions) {
    const Outcome outcome = run(ome::bench::generate_workload(small_config()));
    const double total = 60'000.0;

    // Passive limits and cancels dominate.
    EXPECT_GT(static_cast<double>(outcome.limit) / total, 0.30);
    EXPECT_GT(static_cast<double>(outcome.cancel) / total, 0.25);

    EXPECT_GT(static_cast<double>(outcome.modify) / total, 0.02);
    EXPECT_GT(static_cast<double>(outcome.ioc) / total, 0.02);
    EXPECT_GT(static_cast<double>(outcome.market) / total, 0.01);
}

TEST(Workload, OrdersActuallyTradeAndFewAreRejected) {
    const Outcome outcome = run(ome::bench::generate_workload(small_config()));

    // Trades must be common enough to exercise matching.
    EXPECT_GT(outcome.trades, 3'000u);

    // Only the stale cancels should be rejected (about 1 in 250 commands).
    EXPECT_LT(outcome.rejects, 1'200u);
}

TEST(Workload, MarketPriceMovesSoTradesHappenAtManyPrices) {
    const Outcome outcome = run(ome::bench::generate_workload(small_config()));

    // The price has to move, so that best levels are created and removed.
    EXPECT_GT(outcome.trade_prices.size(), 10u);
}

TEST(Workload, EveryPriceStaysInsideTheDocumentedBand) {
    const Workload workload = ome::bench::generate_workload(small_config());

    for (const std::vector<Command>* stream : {&workload.prefill, &workload.commands}) {
        for (const Command& command : *stream) {
            const bool has_price =
                command.type == CommandType::Modify ||
                (command.type == CommandType::New && command.order_type != OrderType::Market);
            if (has_price) {
                ASSERT_GE(command.price, 9'000);
                ASSERT_LE(command.price, 11'000);
            }
        }
    }
}
