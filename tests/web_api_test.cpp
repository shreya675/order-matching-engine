#include <gtest/gtest.h>

#include <cstdint>

#include "ome_web.h"

// Sides: 0 buy, 1 sell. Types: 0 limit, 1 immediate-or-cancel, 2 market.

namespace {

constexpr int kBuy = 0;
constexpr int kSell = 1;
constexpr int kLimit = 0;
constexpr int kIoc = 1;
constexpr int kMarket = 2;

constexpr int kAccepted = 0;
constexpr int kRejected = 1;
constexpr int kTrade = 2;
constexpr int kCancelled = 3;
constexpr int kModified = 4;

}  // namespace

TEST(WebApi, ResetGivesAnEmptyBook) {
    ome_reset(1);
    EXPECT_EQ(ome_order_count(), 0);
    EXPECT_EQ(ome_best_bid(), 0);
    EXPECT_EQ(ome_best_ask(), 0);
    EXPECT_EQ(ome_event_count(), 0);
    EXPECT_EQ(ome_depth_refresh(10), 0);
    EXPECT_EQ(ome_min_price(), 9000);
    EXPECT_EQ(ome_max_price(), 11000);
}

TEST(WebApi, OrdersAreNumberedFromOneAndReportTheirEvents) {
    ome_reset(1);

    EXPECT_EQ(ome_submit(kSell, kLimit, 10050, 40), 1);
    ASSERT_EQ(ome_event_count(), 1);
    EXPECT_EQ(ome_event_type(0), kAccepted);
    EXPECT_EQ(ome_event_order_id(0), 1);
    EXPECT_EQ(ome_event_side(0), kSell);
    EXPECT_EQ(ome_event_price(0), 10050);
    EXPECT_EQ(ome_event_quantity(0), 40);

    // Two IOC buys against the 40 on offer: 30, then 15 of which 5 is cancelled.
    EXPECT_EQ(ome_submit(kBuy, kIoc, 10050, 30), 2);
    EXPECT_EQ(ome_submit(kBuy, kIoc, 10050, 15), 3);
    ASSERT_EQ(ome_event_count(), 3);
    EXPECT_EQ(ome_event_type(0), kAccepted);
    EXPECT_EQ(ome_event_type(1), kTrade);
    EXPECT_EQ(ome_event_order_id(1), 3);
    EXPECT_EQ(ome_event_resting_id(1), 1);
    EXPECT_EQ(ome_event_price(1), 10050);
    EXPECT_EQ(ome_event_quantity(1), 10);
    EXPECT_EQ(ome_event_type(2), kCancelled);
    EXPECT_EQ(ome_event_quantity(2), 5);

    EXPECT_EQ(ome_open_quantity(1), 0);  // completely filled
    EXPECT_EQ(ome_order_count(), 0);
}

TEST(WebApi, EachCallReplacesThePreviousEvents) {
    ome_reset(1);
    ome_submit(kBuy, kLimit, 10000, 10);
    ome_submit(kSell, kLimit, 10000, 10);  // accepted + trade
    ASSERT_EQ(ome_event_count(), 2);

    ome_cancel(1);  // already traded
    ASSERT_EQ(ome_event_count(), 1);
    EXPECT_EQ(ome_event_type(0), kRejected);
    EXPECT_EQ(ome_event_reason(0), 4);  // unknown order
}

TEST(WebApi, CancelAndModifyReportWhetherTheyWereAccepted) {
    ome_reset(1);
    const int id = ome_submit(kBuy, kLimit, 9990, 50);

    EXPECT_EQ(ome_modify(id, 9995, 20), 1);
    ASSERT_EQ(ome_event_count(), 1);
    EXPECT_EQ(ome_event_type(0), kModified);
    EXPECT_EQ(ome_event_price(0), 9995);
    EXPECT_EQ(ome_open_quantity(id), 20);
    EXPECT_EQ(ome_best_bid(), 9995);

    EXPECT_EQ(ome_cancel(id), 1);
    EXPECT_EQ(ome_event_type(0), kCancelled);
    EXPECT_EQ(ome_open_quantity(id), 0);

    EXPECT_EQ(ome_cancel(id), 0);
    EXPECT_EQ(ome_modify(id, 9995, 20), 0);
    EXPECT_EQ(ome_cancel(-5), 0);
}

TEST(WebApi, TheEngineRejectsWhatThePageShouldNotHaveSent) {
    ome_reset(1);

    ome_submit(kBuy, kLimit, 10000, 0);
    EXPECT_EQ(ome_event_type(0), kRejected);
    EXPECT_EQ(ome_event_reason(0), 1);  // zero quantity

    ome_submit(kBuy, kLimit, 10000, -7);  // negative counts as zero
    EXPECT_EQ(ome_event_reason(0), 1);

    ome_submit(kBuy, kLimit, 8999, 10);  // just below the band
    EXPECT_EQ(ome_event_reason(0), 2);   // invalid price
    ome_submit(kSell, kLimit, 11001, 10);
    EXPECT_EQ(ome_event_reason(0), 2);
    ome_submit(kSell, kLimit, -1, 10);
    EXPECT_EQ(ome_event_reason(0), 2);

    EXPECT_EQ(ome_order_count(), 0);
}

TEST(WebApi, AnImpossibleSideOrTypeIsRefusedOutright) {
    ome_reset(1);
    ome_submit(kBuy, kLimit, 10000, 10);

    EXPECT_EQ(ome_submit(2, kLimit, 10000, 10), -1);
    EXPECT_EQ(ome_submit(-1, kLimit, 10000, 10), -1);
    EXPECT_EQ(ome_submit(kBuy, 3, 10000, 10), -1);
    EXPECT_EQ(ome_submit(kBuy, -1, 10000, 10), -1);

    EXPECT_EQ(ome_order_count(), 1);
    EXPECT_EQ(ome_submit(kBuy, kLimit, 10000, 10), 2);  // no ID consumed
}

TEST(WebApi, MarketOrdersIgnoreThePriceTheyAreGiven) {
    ome_reset(1);
    ome_submit(kSell, kLimit, 10020, 10);
    ome_submit(kBuy, kMarket, 0, 4);
    ASSERT_EQ(ome_event_count(), 2);
    EXPECT_EQ(ome_event_type(1), kTrade);
    EXPECT_EQ(ome_event_price(1), 10020);
    EXPECT_EQ(ome_open_quantity(1), 6);
}

TEST(WebApi, DepthIsASnapshotOfBothSidesBestFirst) {
    ome_reset(1);
    ome_submit(kBuy, kLimit, 9990, 10);
    ome_submit(kBuy, kLimit, 9995, 20);
    ome_submit(kBuy, kLimit, 9995, 5);
    ome_submit(kSell, kLimit, 10005, 7);
    ome_submit(kSell, kLimit, 10010, 9);
    ome_submit(kSell, kLimit, 10030, 1);

    EXPECT_EQ(ome_depth_refresh(2), 4);  // two levels a side
    EXPECT_EQ(ome_depth_levels(kBuy), 2);
    EXPECT_EQ(ome_depth_levels(kSell), 2);

    EXPECT_EQ(ome_depth_price(kBuy, 0), 9995);
    EXPECT_EQ(ome_depth_quantity(kBuy, 0), 25);
    EXPECT_EQ(ome_depth_orders(kBuy, 0), 2);
    EXPECT_EQ(ome_depth_price(kBuy, 1), 9990);
    EXPECT_EQ(ome_depth_price(kSell, 0), 10005);
    EXPECT_EQ(ome_depth_price(kSell, 1), 10010);

    // The snapshot only changes when it is refreshed.
    ome_submit(kBuy, kLimit, 10000, 3);
    EXPECT_EQ(ome_depth_price(kBuy, 0), 9995);
    EXPECT_EQ(ome_depth_refresh(10), 6);
    EXPECT_EQ(ome_depth_price(kBuy, 0), 10000);
    EXPECT_EQ(ome_depth_levels(kSell), 3);
}

TEST(WebApi, GettersGivenAnIndexThatDoesNotExistReturnMinusOne) {
    ome_reset(1);
    ome_submit(kBuy, kLimit, 10000, 10);
    ome_depth_refresh(5);

    EXPECT_EQ(ome_event_type(1), -1);
    EXPECT_EQ(ome_event_type(-1), -1);
    EXPECT_EQ(ome_event_price(99), -1);
    EXPECT_EQ(ome_event_quantity(99), -1);
    EXPECT_EQ(ome_depth_price(kBuy, 1), -1);
    EXPECT_EQ(ome_depth_price(kSell, 0), -1);
    EXPECT_EQ(ome_depth_quantity(kBuy, -1), -1);
    EXPECT_EQ(ome_depth_orders(2, 0), -1);
    EXPECT_EQ(ome_depth_levels(7), -1);
}

TEST(WebApi, TheSimulatedMarketFillsTheBookAndReportsItsEvents) {
    ome_reset(1);
    const int events = ome_simulate(2000);
    EXPECT_GT(events, 2000);  // at least one event per command
    EXPECT_EQ(ome_event_count(), events);

    EXPECT_GT(ome_order_count(), 50);
    EXPECT_GT(ome_best_bid(), 0);
    EXPECT_GT(ome_best_ask(), ome_best_bid());
    EXPECT_GT(ome_fair_value(), 9000);

    EXPECT_GT(ome_depth_refresh(12), 12);
    for (int level = 1; level < ome_depth_levels(kBuy); ++level) {
        EXPECT_LT(ome_depth_price(kBuy, level), ome_depth_price(kBuy, level - 1));
    }
    for (int level = 1; level < ome_depth_levels(kSell); ++level) {
        EXPECT_GT(ome_depth_price(kSell, level), ome_depth_price(kSell, level - 1));
    }

    EXPECT_EQ(ome_simulate(0), 0);
    EXPECT_EQ(ome_simulate(-3), 0);
}

TEST(WebApi, ResetWithTheSameSeedReplaysTheSameMarket) {
    ome_reset(42);
    ome_simulate(3000);
    const int bid = ome_best_bid();
    const int ask = ome_best_ask();
    const int orders = ome_order_count();

    ome_reset(42);
    EXPECT_EQ(ome_order_count(), 0);
    ome_simulate(3000);
    EXPECT_EQ(ome_best_bid(), bid);
    EXPECT_EQ(ome_best_ask(), ask);
    EXPECT_EQ(ome_order_count(), orders);
}

TEST(WebApi, AVisitorOrderTradesAgainstTheSimulatedMarket) {
    ome_reset(3);
    ome_simulate(2000);
    const int ask = ome_best_ask();
    ASSERT_GT(ask, 0);

    const int id = ome_submit(kBuy, kMarket, 0, 5);
    EXPECT_EQ(id, 1);  // user IDs are separate from simulated ones
    ASSERT_GE(ome_event_count(), 2);
    EXPECT_EQ(ome_event_type(1), kTrade);
    EXPECT_EQ(ome_event_price(1), ask);
    EXPECT_EQ(ome_event_order_id(1), id);
    EXPECT_GE(ome_event_resting_id(1), 1000000);  // a simulated order
}

TEST(WebApi, SpeedTestMatchesTheNativeBenchmarkChecksum) {
    EXPECT_EQ(ome_bench_run(), -1);  // nothing prepared yet

    // 2,000,000 commands is the ome_bench default; the checksum must match its output.
    EXPECT_EQ(ome_bench_prepare(2'000'000), 2'000'000);
    EXPECT_GT(ome_bench_run(), 0);

    const auto high = static_cast<std::uint32_t>(ome_bench_checksum_high());
    const auto low = static_cast<std::uint32_t>(ome_bench_checksum_low());
    EXPECT_EQ(high, 0xd0dcbb11u);
    EXPECT_EQ(low, 0x11e1afb8u);

    // A second run starts from a new book and gives the same result.
    const int trades = ome_bench_run();
    EXPECT_EQ(ome_bench_run(), trades);
    EXPECT_EQ(static_cast<std::uint32_t>(ome_bench_checksum_low()), 0x11e1afb8u);

    ome_bench_release();
    EXPECT_EQ(ome_bench_run(), -1);
}

// Checksum for the shorter run offered on the page.
TEST(WebApi, ShorterSpeedTestHasItsOwnKnownChecksum) {
    EXPECT_EQ(ome_bench_prepare(500'000), 500'000);
    EXPECT_GT(ome_bench_run(), 0);
    EXPECT_EQ(static_cast<std::uint32_t>(ome_bench_checksum_high()), 0xdcc79e8fu);
    EXPECT_EQ(static_cast<std::uint32_t>(ome_bench_checksum_low()), 0x6de55ad5u);
    ome_bench_release();
}

TEST(WebApi, SpeedTestSizeIsKeptWithinLimits) {
    EXPECT_EQ(ome_bench_prepare(0), 1);
    EXPECT_EQ(ome_bench_prepare(-10), 1);
    EXPECT_EQ(ome_bench_prepare(1000), 1000);
    EXPECT_GE(ome_bench_run(), 0);
    ome_bench_release();
}

TEST(WebApi, TheSpeedTestDoesNotDisturbTheLiveBook) {
    ome_reset(1);
    ome_submit(kBuy, kLimit, 10000, 10);
    ome_bench_prepare(5000);
    ome_bench_run();
    ome_bench_release();
    EXPECT_EQ(ome_order_count(), 1);
    EXPECT_EQ(ome_open_quantity(1), 10);
}
