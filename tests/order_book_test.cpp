#include "ome/order_book.hpp"

#include <gtest/gtest.h>

using ome::DepthLevel;
using ome::Event;
using ome::EventType;
using ome::NewOrder;
using ome::OrderBook;
using ome::OrderId;
using ome::OrderType;
using ome::Price;
using ome::Quantity;
using ome::RejectReason;
using ome::Side;

// Prices are in ticks: 10000 = Rs 100.00.

namespace {

using Events = OrderBook::Events;

NewOrder limit(OrderId id, Side side, Price price, Quantity quantity) {
    return NewOrder{id, side, OrderType::Limit, price, quantity};
}

NewOrder ioc(OrderId id, Side side, Price price, Quantity quantity) {
    return NewOrder{id, side, OrderType::ImmediateOrCancel, price, quantity};
}

NewOrder market(OrderId id, Side side, Quantity quantity) {
    return NewOrder{id, side, OrderType::Market, 0, quantity};
}

// Submits an order and returns the events it produced.
Events place(OrderBook& book, const NewOrder& order) {
    Events events;
    book.submit(order, events);
    return events;
}

Events only(const Events& events, EventType type) {
    Events matching;
    for (const Event& event : events) {
        if (event.type == type) {
            matching.push_back(event);
        }
    }
    return matching;
}

Events trades(const Events& events) { return only(events, EventType::Trade); }

}  // namespace

// ---- Resting orders ------------------------------------------------------

TEST(OrderBook, EmptyBookHasNoBestPrices) {
    OrderBook book;
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_FALSE(book.best_ask().has_value());
    EXPECT_EQ(book.order_count(), 0u);
}

TEST(OrderBook, OrdersThatDoNotCrossWaitInTheBook) {
    OrderBook book;
    const Events buy = place(book, limit(1, Side::Buy, 10000, 50));
    const Events sell = place(book, limit(2, Side::Sell, 10100, 30));

    EXPECT_TRUE(trades(buy).empty());
    EXPECT_TRUE(trades(sell).empty());

    ASSERT_TRUE(book.best_bid().has_value());
    ASSERT_TRUE(book.best_ask().has_value());
    EXPECT_EQ(*book.best_bid(), 10000);
    EXPECT_EQ(*book.best_ask(), 10100);
    EXPECT_EQ(book.volume_at(Side::Buy, 10000), 50u);
    EXPECT_EQ(book.volume_at(Side::Sell, 10100), 30u);
    EXPECT_EQ(book.order_count(), 2u);
}

TEST(OrderBook, BestBidIsHighestAndBestAskIsLowest) {
    OrderBook book;
    place(book, limit(1, Side::Buy, 9900, 10));
    place(book, limit(2, Side::Buy, 10000, 10));
    place(book, limit(3, Side::Buy, 9950, 10));
    place(book, limit(4, Side::Sell, 10200, 10));
    place(book, limit(5, Side::Sell, 10100, 10));
    place(book, limit(6, Side::Sell, 10150, 10));

    EXPECT_EQ(*book.best_bid(), 10000);
    EXPECT_EQ(*book.best_ask(), 10100);
}

// ---- Fills ---------------------------------------------------------------

TEST(OrderBook, EqualQuantitiesFillCompletely) {
    OrderBook book;
    place(book, limit(1, Side::Sell, 10000, 50));
    const Events fills = trades(place(book, limit(2, Side::Buy, 10000, 50)));

    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].resting_id, 1u);
    EXPECT_EQ(fills[0].order_id, 2u);
    EXPECT_EQ(fills[0].price, 10000);
    EXPECT_EQ(fills[0].quantity, 50u);

    EXPECT_EQ(book.order_count(), 0u);
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_FALSE(book.best_ask().has_value());
}

TEST(OrderBook, LargerIncomingOrderRestsItsRemainder) {
    OrderBook book;
    place(book, limit(1, Side::Sell, 10000, 30));
    const Events fills = trades(place(book, limit(2, Side::Buy, 10000, 50)));

    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].quantity, 30u);

    // The seller is gone; the buyer's last 20 now wait as a bid.
    EXPECT_FALSE(book.best_ask().has_value());
    EXPECT_FALSE(book.contains(1));
    EXPECT_TRUE(book.contains(2));
    EXPECT_EQ(book.volume_at(Side::Buy, 10000), 20u);
}

TEST(OrderBook, SmallerIncomingOrderLeavesRestingRemainder) {
    OrderBook book;
    place(book, limit(1, Side::Sell, 10000, 50));
    const Events fills = trades(place(book, limit(2, Side::Buy, 10000, 20)));

    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].quantity, 20u);

    EXPECT_TRUE(book.contains(1));
    EXPECT_FALSE(book.contains(2));
    EXPECT_EQ(book.volume_at(Side::Sell, 10000), 30u);
}

TEST(OrderBook, TradeHappensAtTheRestingOrdersPrice) {
    OrderBook book;
    place(book, limit(1, Side::Sell, 10000, 10));
    // The buyer was willing to pay 105 but the seller only asked 100.
    const Events fills = trades(place(book, limit(2, Side::Buy, 10500, 10)));

    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].price, 10000);
}

// ---- Price priority ------------------------------------------------------

TEST(OrderBook, BuySweepsAskLevelsCheapestFirst) {
    OrderBook book;
    place(book, limit(1, Side::Sell, 10200, 10));
    place(book, limit(2, Side::Sell, 10000, 10));
    place(book, limit(3, Side::Sell, 10100, 10));

    const Events fills = trades(place(book, limit(4, Side::Buy, 10100, 25)));

    ASSERT_EQ(fills.size(), 2u);
    EXPECT_EQ(fills[0].resting_id, 2u);
    EXPECT_EQ(fills[0].price, 10000);
    EXPECT_EQ(fills[0].quantity, 10u);
    EXPECT_EQ(fills[1].resting_id, 3u);
    EXPECT_EQ(fills[1].price, 10100);
    EXPECT_EQ(fills[1].quantity, 10u);

    // 10200 is above the limit, so it is untouched and the remainder rests.
    EXPECT_EQ(*book.best_ask(), 10200);
    EXPECT_EQ(*book.best_bid(), 10100);
    EXPECT_EQ(book.volume_at(Side::Buy, 10100), 5u);
}

TEST(OrderBook, SellSweepsBidLevelsHighestFirst) {
    OrderBook book;
    place(book, limit(1, Side::Buy, 9900, 10));
    place(book, limit(2, Side::Buy, 10000, 10));

    const Events fills = trades(place(book, limit(3, Side::Sell, 9900, 15)));

    ASSERT_EQ(fills.size(), 2u);
    EXPECT_EQ(fills[0].resting_id, 2u);
    EXPECT_EQ(fills[0].price, 10000);
    EXPECT_EQ(fills[0].quantity, 10u);
    EXPECT_EQ(fills[1].resting_id, 1u);
    EXPECT_EQ(fills[1].price, 9900);
    EXPECT_EQ(fills[1].quantity, 5u);

    EXPECT_EQ(book.volume_at(Side::Buy, 9900), 5u);
    EXPECT_FALSE(book.best_ask().has_value());
}

// ---- Time priority -------------------------------------------------------

TEST(OrderBook, SamePriceFillsEarliestOrderFirst) {
    OrderBook book;
    place(book, limit(1, Side::Sell, 10000, 10));  // arrived first
    place(book, limit(2, Side::Sell, 10000, 10));  // arrived second

    const Events fills = trades(place(book, limit(3, Side::Buy, 10000, 15)));

    ASSERT_EQ(fills.size(), 2u);
    EXPECT_EQ(fills[0].resting_id, 1u);
    EXPECT_EQ(fills[0].quantity, 10u);
    EXPECT_EQ(fills[1].resting_id, 2u);
    EXPECT_EQ(fills[1].quantity, 5u);

    EXPECT_FALSE(book.contains(1));
    EXPECT_TRUE(book.contains(2));
    EXPECT_EQ(book.volume_at(Side::Sell, 10000), 5u);
}

TEST(OrderBook, WorkedExampleFromTheReadme) {
    OrderBook book;
    place(book, limit(1, Side::Buy, 10000, 50));
    place(book, limit(2, Side::Buy, 10000, 30));
    place(book, limit(3, Side::Buy, 9950, 40));
    place(book, limit(4, Side::Sell, 10050, 40));
    place(book, limit(5, Side::Sell, 10050, 25));
    place(book, limit(6, Side::Sell, 10100, 60));

    const Events fills = trades(place(book, limit(7, Side::Buy, 10050, 60)));

    ASSERT_EQ(fills.size(), 2u);
    EXPECT_EQ(fills[0].resting_id, 4u);
    EXPECT_EQ(fills[0].quantity, 40u);
    EXPECT_EQ(fills[1].resting_id, 5u);
    EXPECT_EQ(fills[1].quantity, 20u);

    EXPECT_FALSE(book.contains(7));  // fully filled, nothing left to rest
    EXPECT_EQ(book.volume_at(Side::Sell, 10050), 5u);
    EXPECT_EQ(*book.best_bid(), 10000);
    EXPECT_EQ(*book.best_ask(), 10050);
}

// ---- Market orders -------------------------------------------------------

TEST(MarketOrder, TakesEveryPriceLevelUntilFilled) {
    OrderBook book;
    place(book, limit(1, Side::Sell, 10000, 10));
    place(book, limit(2, Side::Sell, 10500, 10));
    place(book, limit(3, Side::Sell, 12000, 10));

    const Events events = place(book, market(4, Side::Buy, 25));
    const Events fills = trades(events);

    ASSERT_EQ(fills.size(), 3u);
    EXPECT_EQ(fills[0].price, 10000);
    EXPECT_EQ(fills[1].price, 10500);
    EXPECT_EQ(fills[2].price, 12000);
    EXPECT_EQ(fills[2].quantity, 5u);

    EXPECT_TRUE(only(events, EventType::Cancelled).empty());  // fully filled
    EXPECT_EQ(book.volume_at(Side::Sell, 12000), 5u);
}

TEST(MarketOrder, UnfilledRemainderIsCancelledNotRested) {
    OrderBook book;
    place(book, limit(1, Side::Buy, 10000, 10));

    const Events events = place(book, market(2, Side::Sell, 30));

    ASSERT_EQ(trades(events).size(), 1u);
    const Events cancels = only(events, EventType::Cancelled);
    ASSERT_EQ(cancels.size(), 1u);
    EXPECT_EQ(cancels[0].order_id, 2u);
    EXPECT_EQ(cancels[0].quantity, 20u);

    EXPECT_FALSE(book.contains(2));
    EXPECT_EQ(book.order_count(), 0u);
}

TEST(MarketOrder, OnEmptyBookIsAcceptedThenCancelled) {
    OrderBook book;
    const Events events = place(book, market(1, Side::Buy, 10));

    ASSERT_EQ(events.size(), 2u);
    EXPECT_TRUE(events[0].type == EventType::Accepted);
    EXPECT_TRUE(events[1].type == EventType::Cancelled);
    EXPECT_EQ(events[1].quantity, 10u);
    EXPECT_EQ(book.order_count(), 0u);
}

TEST(MarketOrder, IgnoresItsPriceField) {
    OrderBook book;
    place(book, limit(1, Side::Sell, 10000, 10));

    // The price on a market order is ignored.
    Events events;
    EXPECT_TRUE(book.submit(NewOrder{2, Side::Buy, OrderType::Market, -5, 10}, events));
    ASSERT_EQ(trades(events).size(), 1u);
    EXPECT_EQ(trades(events)[0].price, 10000);
}

// ---- Immediate-or-cancel -------------------------------------------------

TEST(ImmediateOrCancel, FillsWhatItCanAndCancelsTheRest) {
    OrderBook book;
    place(book, limit(1, Side::Sell, 10000, 10));

    const Events events = place(book, ioc(2, Side::Buy, 10000, 25));

    ASSERT_EQ(trades(events).size(), 1u);
    EXPECT_EQ(trades(events)[0].quantity, 10u);
    const Events cancels = only(events, EventType::Cancelled);
    ASSERT_EQ(cancels.size(), 1u);
    EXPECT_EQ(cancels[0].quantity, 15u);

    EXPECT_FALSE(book.contains(2));
    EXPECT_FALSE(book.best_bid().has_value());
}

TEST(ImmediateOrCancel, RespectsItsLimitPrice) {
    OrderBook book;
    place(book, limit(1, Side::Sell, 10000, 10));
    place(book, limit(2, Side::Sell, 10100, 10));

    // Willing to pay at most 100.00, so the 101.00 seller is left alone.
    const Events events = place(book, ioc(3, Side::Buy, 10000, 20));

    ASSERT_EQ(trades(events).size(), 1u);
    EXPECT_EQ(trades(events)[0].resting_id, 1u);
    EXPECT_EQ(book.volume_at(Side::Sell, 10100), 10u);
}

TEST(ImmediateOrCancel, WithNothingToTradeIsCancelledInFull) {
    OrderBook book;
    place(book, limit(1, Side::Sell, 10100, 10));

    const Events events = place(book, ioc(2, Side::Buy, 10000, 10));

    EXPECT_TRUE(trades(events).empty());
    ASSERT_EQ(only(events, EventType::Cancelled).size(), 1u);
    EXPECT_EQ(only(events, EventType::Cancelled)[0].quantity, 10u);
    EXPECT_EQ(book.order_count(), 1u);  // only the original seller
}

TEST(ImmediateOrCancel, FullyFilledProducesNoCancel) {
    OrderBook book;
    place(book, limit(1, Side::Sell, 10000, 10));

    const Events events = place(book, ioc(2, Side::Buy, 10000, 10));

    EXPECT_EQ(trades(events).size(), 1u);
    EXPECT_TRUE(only(events, EventType::Cancelled).empty());
}

// ---- Cancel --------------------------------------------------------------

TEST(Cancel, RemovesAWaitingOrderAndReportsItsUnfilledQuantity) {
    OrderBook book;
    place(book, limit(1, Side::Buy, 10000, 50));
    place(book, limit(2, Side::Sell, 10000, 20));  // order 1 now has 30 left

    Events events;
    EXPECT_TRUE(book.cancel(1, events));

    ASSERT_EQ(events.size(), 1u);
    EXPECT_TRUE(events[0].type == EventType::Cancelled);
    EXPECT_EQ(events[0].order_id, 1u);
    EXPECT_EQ(events[0].quantity, 30u);

    EXPECT_FALSE(book.contains(1));
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_EQ(book.volume_at(Side::Buy, 10000), 0u);
}

TEST(Cancel, OfUnknownOrFilledOrderIsRejected) {
    OrderBook book;
    Events events;
    EXPECT_FALSE(book.cancel(42, events));
    ASSERT_EQ(events.size(), 1u);
    EXPECT_TRUE(events[0].type == EventType::Rejected);
    EXPECT_TRUE(events[0].reason == RejectReason::UnknownOrder);

    place(book, limit(1, Side::Sell, 10000, 10));
    place(book, limit(2, Side::Buy, 10000, 10));  // fills order 1 completely
    EXPECT_FALSE(book.cancel(1, events));

    place(book, limit(3, Side::Buy, 9900, 10));
    EXPECT_TRUE(book.cancel(3, events));
    EXPECT_FALSE(book.cancel(3, events));  // cannot cancel twice
}

TEST(Cancel, CancelledOrderDoesNotTrade) {
    OrderBook book;
    Events events;
    place(book, limit(1, Side::Sell, 10000, 10));
    book.cancel(1, events);

    EXPECT_TRUE(trades(place(book, limit(2, Side::Buy, 10000, 10))).empty());
    EXPECT_EQ(book.volume_at(Side::Buy, 10000), 10u);
}

TEST(Cancel, InMiddleOfQueueKeepsOthersInOrder) {
    OrderBook book;
    Events events;
    place(book, limit(1, Side::Sell, 10000, 10));
    place(book, limit(2, Side::Sell, 10000, 10));
    place(book, limit(3, Side::Sell, 10000, 10));
    EXPECT_TRUE(book.cancel(2, events));

    const Events fills = trades(place(book, limit(4, Side::Buy, 10000, 20)));

    ASSERT_EQ(fills.size(), 2u);
    EXPECT_EQ(fills[0].resting_id, 1u);
    EXPECT_EQ(fills[1].resting_id, 3u);
    EXPECT_EQ(book.order_count(), 0u);
}

// ---- Modify --------------------------------------------------------------

TEST(Modify, ReducingQuantityKeepsQueuePosition) {
    OrderBook book;
    Events events;
    place(book, limit(1, Side::Sell, 10000, 30));  // first in the queue
    place(book, limit(2, Side::Sell, 10000, 30));

    EXPECT_TRUE(book.modify(1, 10000, 10, events));
    ASSERT_EQ(events.size(), 1u);
    EXPECT_TRUE(events[0].type == EventType::Modified);
    EXPECT_EQ(events[0].quantity, 10u);
    EXPECT_EQ(book.volume_at(Side::Sell, 10000), 40u);

    // Order 1 is still first, so it fills before order 2.
    const Events fills = trades(place(book, limit(3, Side::Buy, 10000, 15)));
    ASSERT_EQ(fills.size(), 2u);
    EXPECT_EQ(fills[0].resting_id, 1u);
    EXPECT_EQ(fills[0].quantity, 10u);
    EXPECT_EQ(fills[1].resting_id, 2u);
    EXPECT_EQ(fills[1].quantity, 5u);
}

TEST(Modify, IncreasingQuantityMovesToBackOfQueue) {
    OrderBook book;
    Events events;
    place(book, limit(1, Side::Sell, 10000, 10));  // first in the queue
    place(book, limit(2, Side::Sell, 10000, 10));

    EXPECT_TRUE(book.modify(1, 10000, 20, events));
    EXPECT_EQ(book.volume_at(Side::Sell, 10000), 30u);

    // Order 1 asked for more, so order 2 is now ahead of it.
    const Events fills = trades(place(book, limit(3, Side::Buy, 10000, 15)));
    ASSERT_EQ(fills.size(), 2u);
    EXPECT_EQ(fills[0].resting_id, 2u);
    EXPECT_EQ(fills[0].quantity, 10u);
    EXPECT_EQ(fills[1].resting_id, 1u);
    EXPECT_EQ(fills[1].quantity, 5u);
}

TEST(Modify, SamePriceAndQuantityKeepsQueuePosition) {
    OrderBook book;
    Events events;
    place(book, limit(1, Side::Sell, 10000, 10));
    place(book, limit(2, Side::Sell, 10000, 10));

    EXPECT_TRUE(book.modify(1, 10000, 10, events));

    const Events fills = trades(place(book, limit(3, Side::Buy, 10000, 10)));
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].resting_id, 1u);
}

TEST(Modify, ChangingPriceMovesTheOrderToTheNewLevel) {
    OrderBook book;
    Events events;
    place(book, limit(1, Side::Buy, 10000, 10));
    place(book, limit(2, Side::Buy, 9900, 10));  // already waiting at 99.00

    EXPECT_TRUE(book.modify(1, 9900, 10, events));

    EXPECT_EQ(book.volume_at(Side::Buy, 10000), 0u);
    EXPECT_EQ(book.volume_at(Side::Buy, 9900), 20u);
    EXPECT_EQ(*book.best_bid(), 9900);
    EXPECT_EQ(book.order_count(), 2u);

    // Order 1 joined the 99.00 level after order 2, so order 2 fills first.
    const Events fills = trades(place(book, limit(3, Side::Sell, 9900, 10)));
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].resting_id, 2u);
}

TEST(Modify, ToACrossingPriceTradesImmediately) {
    OrderBook book;
    place(book, limit(1, Side::Buy, 9900, 10));
    place(book, limit(2, Side::Sell, 10000, 6));

    Events events;
    EXPECT_TRUE(book.modify(1, 10000, 10, events));

    ASSERT_EQ(events.size(), 2u);
    EXPECT_TRUE(events[0].type == EventType::Modified);
    EXPECT_TRUE(events[1].type == EventType::Trade);
    EXPECT_EQ(events[1].order_id, 1u);
    EXPECT_EQ(events[1].resting_id, 2u);
    EXPECT_EQ(events[1].quantity, 6u);

    // The 4 that did not trade wait at the new price.
    EXPECT_TRUE(book.contains(1));
    EXPECT_EQ(book.volume_at(Side::Buy, 10000), 4u);
    EXPECT_FALSE(book.best_ask().has_value());
}

TEST(Modify, IsRejectedForBadRequests) {
    OrderBook book;
    place(book, limit(1, Side::Buy, 10000, 10));
    Events events;

    EXPECT_FALSE(book.modify(99, 10000, 10, events));
    EXPECT_FALSE(book.modify(1, 10000, 0, events));
    EXPECT_FALSE(book.modify(1, 0, 10, events));

    ASSERT_EQ(events.size(), 3u);
    EXPECT_TRUE(events[0].reason == RejectReason::UnknownOrder);
    EXPECT_TRUE(events[1].reason == RejectReason::ZeroQuantity);
    EXPECT_TRUE(events[2].reason == RejectReason::InvalidPrice);

    // The order is untouched by the failed attempts.
    EXPECT_EQ(book.volume_at(Side::Buy, 10000), 10u);
}

// ---- Price band ----------------------------------------------------------

TEST(PriceBand, DefaultBandIsOneTickToTwoThousandRupees) {
    OrderBook book;
    EXPECT_EQ(book.min_price(), 1);
    EXPECT_EQ(book.max_price(), 200'000);
}

TEST(PriceBand, AcceptsPricesAtBothEdgesOfTheBand) {
    OrderBook book(9'000, 11'000);
    Events events;

    EXPECT_TRUE(book.submit(limit(1, Side::Buy, 9'000, 10), events));
    EXPECT_TRUE(book.submit(limit(2, Side::Sell, 11'000, 10), events));

    EXPECT_EQ(*book.best_bid(), 9'000);
    EXPECT_EQ(*book.best_ask(), 11'000);
}

TEST(PriceBand, RejectsLimitAndIocPricesOutsideTheBand) {
    OrderBook book(9'000, 11'000);
    Events events;

    EXPECT_FALSE(book.submit(limit(1, Side::Buy, 8'999, 10), events));
    EXPECT_FALSE(book.submit(limit(2, Side::Sell, 11'001, 10), events));
    EXPECT_FALSE(book.submit(ioc(3, Side::Buy, 11'001, 10), events));

    ASSERT_EQ(events.size(), 3u);
    for (const Event& event : events) {
        EXPECT_TRUE(event.type == EventType::Rejected);
        EXPECT_TRUE(event.reason == RejectReason::InvalidPrice);
    }
    EXPECT_EQ(book.order_count(), 0u);
}

TEST(PriceBand, MarketOrdersAreNotSubjectToTheBand) {
    OrderBook book(9'000, 11'000);
    place(book, limit(1, Side::Sell, 10'000, 10));

    // Market orders are not subject to the band.
    const Events fills = trades(place(book, market(2, Side::Buy, 10)));
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].price, 10'000);
}

TEST(PriceBand, ModifyToAPriceOutsideTheBandIsRejectedAndChangesNothing) {
    OrderBook book(9'000, 11'000);
    place(book, limit(1, Side::Buy, 10'000, 10));
    Events events;

    EXPECT_FALSE(book.modify(1, 11'001, 10, events));
    EXPECT_FALSE(book.modify(1, 8'999, 10, events));

    ASSERT_EQ(events.size(), 2u);
    EXPECT_TRUE(events[0].reason == RejectReason::InvalidPrice);
    EXPECT_TRUE(events[1].reason == RejectReason::InvalidPrice);
    EXPECT_EQ(book.volume_at(Side::Buy, 10'000), 10u);
}

TEST(PriceBand, VolumeOutsideTheBandIsZero) {
    OrderBook book(9'000, 11'000);
    EXPECT_EQ(book.volume_at(Side::Buy, 5), 0u);
    EXPECT_EQ(book.volume_at(Side::Sell, 1'000'000), 0u);
    EXPECT_EQ(book.volume_at(Side::Buy, -3), 0u);
}

TEST(PriceBand, NonsensicalBandsAreCorrected) {
    // The lowest price is always at least one tick.
    OrderBook from_zero(0, 100);
    EXPECT_EQ(from_zero.min_price(), 1);
    EXPECT_EQ(from_zero.max_price(), 100);

    // An upside-down band collapses to a single price.
    OrderBook upside_down(500, 100);
    EXPECT_EQ(upside_down.min_price(), 500);
    EXPECT_EQ(upside_down.max_price(), 500);

    Events events;
    EXPECT_TRUE(upside_down.submit(limit(1, Side::Buy, 500, 10), events));
    EXPECT_FALSE(upside_down.submit(limit(2, Side::Buy, 501, 10), events));
}

TEST(PriceBand, BestPricesAreFoundAcrossVeryWideGaps) {
    OrderBook book;  // default band: 1 to 200,000
    place(book, limit(1, Side::Sell, 200'000, 10));
    place(book, limit(2, Side::Sell, 100'000, 10));
    place(book, limit(3, Side::Sell, 50, 10));
    place(book, limit(4, Side::Buy, 40, 10));
    place(book, limit(5, Side::Buy, 2, 10));
    place(book, limit(6, Side::Buy, 1, 10));
    Events events;

    EXPECT_EQ(*book.best_ask(), 50);
    book.cancel(3, events);
    EXPECT_EQ(*book.best_ask(), 100'000);
    book.cancel(2, events);
    EXPECT_EQ(*book.best_ask(), 200'000);
    book.cancel(1, events);
    EXPECT_FALSE(book.best_ask().has_value());

    EXPECT_EQ(*book.best_bid(), 40);
    book.cancel(4, events);
    EXPECT_EQ(*book.best_bid(), 2);
    book.cancel(5, events);
    EXPECT_EQ(*book.best_bid(), 1);
    book.cancel(6, events);
    EXPECT_FALSE(book.best_bid().has_value());
}

TEST(PriceBand, MarketOrderSweepsLevelsThatAreFarApart) {
    OrderBook book;
    place(book, limit(1, Side::Sell, 100, 10));
    place(book, limit(2, Side::Sell, 70'000, 10));
    place(book, limit(3, Side::Sell, 199'999, 10));

    const Events fills = trades(place(book, market(4, Side::Buy, 30)));

    ASSERT_EQ(fills.size(), 3u);
    EXPECT_EQ(fills[0].price, 100);
    EXPECT_EQ(fills[1].price, 70'000);
    EXPECT_EQ(fills[2].price, 199'999);
    EXPECT_FALSE(book.best_ask().has_value());
}

// ---- Rejected orders and the event record --------------------------------

TEST(Events, AcceptedEventCarriesTheOrderDetails) {
    OrderBook book;
    Events events;
    EXPECT_TRUE(book.submit(limit(7, Side::Sell, 10100, 25), events));

    ASSERT_EQ(events.size(), 1u);
    EXPECT_TRUE(events[0].type == EventType::Accepted);
    EXPECT_TRUE(events[0].side == Side::Sell);
    EXPECT_EQ(events[0].order_id, 7u);
    EXPECT_EQ(events[0].price, 10100);
    EXPECT_EQ(events[0].quantity, 25u);
}

TEST(Events, RejectsZeroQuantity) {
    OrderBook book;
    Events events;
    EXPECT_FALSE(book.submit(limit(1, Side::Buy, 10000, 0), events));

    ASSERT_EQ(events.size(), 1u);
    EXPECT_TRUE(events[0].type == EventType::Rejected);
    EXPECT_TRUE(events[0].reason == RejectReason::ZeroQuantity);
    EXPECT_EQ(book.order_count(), 0u);
}

TEST(Events, RejectsLimitPriceOfZeroOrLess) {
    OrderBook book;
    Events events;
    EXPECT_FALSE(book.submit(limit(1, Side::Buy, 0, 10), events));
    EXPECT_FALSE(book.submit(ioc(2, Side::Sell, -100, 10), events));

    ASSERT_EQ(events.size(), 2u);
    EXPECT_TRUE(events[0].reason == RejectReason::InvalidPrice);
    EXPECT_TRUE(events[1].reason == RejectReason::InvalidPrice);
    EXPECT_EQ(book.order_count(), 0u);
}

TEST(Events, RejectsDuplicateIdWithoutTouchingTheBook) {
    OrderBook book;
    place(book, limit(1, Side::Buy, 10000, 50));
    place(book, limit(2, Side::Sell, 10100, 50));

    // Same ID as the waiting bid, at a price that would otherwise trade.
    Events events;
    EXPECT_FALSE(book.submit(limit(1, Side::Buy, 10100, 10), events));

    ASSERT_EQ(events.size(), 1u);
    EXPECT_TRUE(events[0].reason == RejectReason::DuplicateId);
    EXPECT_EQ(book.volume_at(Side::Buy, 10000), 50u);
    EXPECT_EQ(book.volume_at(Side::Sell, 10100), 50u);
}

TEST(Events, AreAppendedInTheOrderTheyHappen) {
    OrderBook book;
    Events events;  // shared across calls; the book only appends

    book.submit(limit(1, Side::Sell, 10000, 10), events);
    book.submit(ioc(2, Side::Buy, 10000, 15), events);
    book.cancel(99, events);

    ASSERT_EQ(events.size(), 5u);
    EXPECT_TRUE(events[0].type == EventType::Accepted);   // order 1
    EXPECT_TRUE(events[1].type == EventType::Accepted);   // order 2
    EXPECT_TRUE(events[2].type == EventType::Trade);      // 2 fills against 1
    EXPECT_TRUE(events[3].type == EventType::Cancelled);  // rest of 2
    EXPECT_TRUE(events[4].type == EventType::Rejected);   // unknown cancel
}

// ---- Market depth --------------------------------------------------------

TEST(Depth, IsEmptyForAnEmptyBook) {
    OrderBook book;
    EXPECT_TRUE(book.depth(Side::Buy, 10).empty());
    EXPECT_TRUE(book.depth(Side::Sell, 10).empty());
}

TEST(Depth, ListsBidsFromTheHighestPriceDown) {
    OrderBook book;
    place(book, limit(1, Side::Buy, 9990, 10));
    place(book, limit(2, Side::Buy, 10000, 20));
    place(book, limit(3, Side::Buy, 9950, 30));
    place(book, limit(4, Side::Buy, 10000, 5));  // second order at the best price

    const std::vector<DepthLevel> bids = book.depth(Side::Buy, 10);
    ASSERT_EQ(bids.size(), 3u);
    EXPECT_EQ(bids[0].price, 10000);
    EXPECT_EQ(bids[0].quantity, 25u);
    EXPECT_EQ(bids[0].orders, 2u);
    EXPECT_EQ(bids[1].price, 9990);
    EXPECT_EQ(bids[1].quantity, 10u);
    EXPECT_EQ(bids[1].orders, 1u);
    EXPECT_EQ(bids[2].price, 9950);
    EXPECT_EQ(bids[2].quantity, 30u);
    EXPECT_TRUE(book.depth(Side::Sell, 10).empty());
}

TEST(Depth, ListsAsksFromTheLowestPriceUp) {
    OrderBook book;
    place(book, limit(1, Side::Sell, 10100, 10));
    place(book, limit(2, Side::Sell, 10050, 20));
    place(book, limit(3, Side::Sell, 10300, 30));

    const std::vector<DepthLevel> asks = book.depth(Side::Sell, 10);
    ASSERT_EQ(asks.size(), 3u);
    EXPECT_EQ(asks[0].price, 10050);
    EXPECT_EQ(asks[1].price, 10100);
    EXPECT_EQ(asks[2].price, 10300);
}

TEST(Depth, StopsAtTheRequestedNumberOfLevels) {
    OrderBook book;
    for (OrderId id = 1; id <= 8; ++id) {
        place(book, limit(id, Side::Sell, 10000 + static_cast<Price>(id) * 7, 1));
    }

    const std::vector<DepthLevel> asks = book.depth(Side::Sell, 3);
    ASSERT_EQ(asks.size(), 3u);
    EXPECT_EQ(asks[2].price, 10021);
    EXPECT_TRUE(book.depth(Side::Sell, 0).empty());
}

TEST(Depth, FollowsTradesCancelsAndModifies) {
    OrderBook book;
    place(book, limit(1, Side::Sell, 10050, 40));
    place(book, limit(2, Side::Sell, 10050, 25));
    place(book, limit(3, Side::Sell, 10100, 60));

    place(book, ioc(4, Side::Buy, 10050, 50));  // fills order 1 and 10 of order 2
    std::vector<DepthLevel> asks = book.depth(Side::Sell, 10);
    ASSERT_EQ(asks.size(), 2u);
    EXPECT_EQ(asks[0].quantity, 15u);
    EXPECT_EQ(asks[0].orders, 1u);

    Events events;
    book.cancel(2, events);  // the level at 10050 is now empty
    asks = book.depth(Side::Sell, 10);
    ASSERT_EQ(asks.size(), 1u);
    EXPECT_EQ(asks[0].price, 10100);

    book.modify(3, 10200, 7, events);
    asks = book.depth(Side::Sell, 10);
    ASSERT_EQ(asks.size(), 1u);
    EXPECT_EQ(asks[0].price, 10200);
    EXPECT_EQ(asks[0].quantity, 7u);
}

TEST(Depth, ReachesBothEdgesOfThePriceBand) {
    OrderBook book(100, 200);
    place(book, limit(1, Side::Buy, 100, 1));
    place(book, limit(2, Side::Buy, 150, 2));
    place(book, limit(3, Side::Sell, 160, 3));
    place(book, limit(4, Side::Sell, 200, 4));

    const std::vector<DepthLevel> bids = book.depth(Side::Buy, 10);
    const std::vector<DepthLevel> asks = book.depth(Side::Sell, 10);
    ASSERT_EQ(bids.size(), 2u);
    ASSERT_EQ(asks.size(), 2u);
    EXPECT_EQ(bids[1].price, 100);
    EXPECT_EQ(asks[1].price, 200);
}

TEST(OpenQuantity, IsWhatIsStillUnfilledOrZeroIfTheOrderHasGone) {
    OrderBook book;
    place(book, limit(1, Side::Sell, 10000, 50));
    EXPECT_EQ(book.open_quantity(1), 50u);
    EXPECT_EQ(book.open_quantity(2), 0u);  // never existed

    place(book, ioc(2, Side::Buy, 10000, 20));
    EXPECT_EQ(book.open_quantity(1), 30u);

    place(book, market(3, Side::Buy, 30));
    EXPECT_EQ(book.open_quantity(1), 0u);  // completely filled
}
