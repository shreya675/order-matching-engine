#include <gtest/gtest.h>

#include "ome/order_book.hpp"

using ome::AddResult;
using ome::OrderBook;
using ome::Side;

// Prices in these tests are in ticks: 10000 means Rs 100.00.

// ---- Resting orders ------------------------------------------------------

TEST(OrderBook, EmptyBookHasNoBestPrices) {
    OrderBook book;
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_FALSE(book.best_ask().has_value());
    EXPECT_EQ(book.order_count(), 0u);
}

TEST(OrderBook, OrdersThatDoNotCrossWaitInTheBook) {
    OrderBook book;
    const AddResult buy = book.add_limit_order(1, Side::Buy, 10000, 50);
    const AddResult sell = book.add_limit_order(2, Side::Sell, 10100, 30);

    EXPECT_TRUE(buy.accepted);
    EXPECT_TRUE(sell.accepted);
    EXPECT_TRUE(buy.trades.empty());
    EXPECT_TRUE(sell.trades.empty());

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
    book.add_limit_order(1, Side::Buy, 9900, 10);
    book.add_limit_order(2, Side::Buy, 10000, 10);
    book.add_limit_order(3, Side::Buy, 9950, 10);
    book.add_limit_order(4, Side::Sell, 10200, 10);
    book.add_limit_order(5, Side::Sell, 10100, 10);
    book.add_limit_order(6, Side::Sell, 10150, 10);

    EXPECT_EQ(*book.best_bid(), 10000);
    EXPECT_EQ(*book.best_ask(), 10100);
}

// ---- Fills ---------------------------------------------------------------

TEST(OrderBook, EqualQuantitiesFillCompletely) {
    OrderBook book;
    book.add_limit_order(1, Side::Sell, 10000, 50);
    const AddResult result = book.add_limit_order(2, Side::Buy, 10000, 50);

    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].resting_id, 1u);
    EXPECT_EQ(result.trades[0].incoming_id, 2u);
    EXPECT_EQ(result.trades[0].price, 10000);
    EXPECT_EQ(result.trades[0].quantity, 50u);

    EXPECT_EQ(book.order_count(), 0u);
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_FALSE(book.best_ask().has_value());
}

TEST(OrderBook, LargerIncomingOrderRestsItsRemainder) {
    OrderBook book;
    book.add_limit_order(1, Side::Sell, 10000, 30);
    const AddResult result = book.add_limit_order(2, Side::Buy, 10000, 50);

    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].quantity, 30u);

    // The seller is gone; the buyer's last 20 now wait as a bid.
    EXPECT_FALSE(book.best_ask().has_value());
    EXPECT_FALSE(book.contains(1));
    EXPECT_TRUE(book.contains(2));
    EXPECT_EQ(book.volume_at(Side::Buy, 10000), 20u);
}

TEST(OrderBook, SmallerIncomingOrderLeavesRestingRemainder) {
    OrderBook book;
    book.add_limit_order(1, Side::Sell, 10000, 50);
    const AddResult result = book.add_limit_order(2, Side::Buy, 10000, 20);

    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].quantity, 20u);

    EXPECT_TRUE(book.contains(1));
    EXPECT_FALSE(book.contains(2));
    EXPECT_EQ(book.volume_at(Side::Sell, 10000), 30u);
}

TEST(OrderBook, TradeHappensAtTheRestingOrdersPrice) {
    OrderBook book;
    book.add_limit_order(1, Side::Sell, 10000, 10);
    // The buyer was willing to pay 105 but the seller only asked 100.
    const AddResult result = book.add_limit_order(2, Side::Buy, 10500, 10);

    ASSERT_EQ(result.trades.size(), 1u);
    EXPECT_EQ(result.trades[0].price, 10000);
}

// ---- Price priority ------------------------------------------------------

TEST(OrderBook, BuySweepsAskLevelsCheapestFirst) {
    OrderBook book;
    book.add_limit_order(1, Side::Sell, 10200, 10);
    book.add_limit_order(2, Side::Sell, 10000, 10);
    book.add_limit_order(3, Side::Sell, 10100, 10);

    const AddResult result = book.add_limit_order(4, Side::Buy, 10100, 25);

    ASSERT_EQ(result.trades.size(), 2u);
    EXPECT_EQ(result.trades[0].resting_id, 2u);
    EXPECT_EQ(result.trades[0].price, 10000);
    EXPECT_EQ(result.trades[0].quantity, 10u);
    EXPECT_EQ(result.trades[1].resting_id, 3u);
    EXPECT_EQ(result.trades[1].price, 10100);
    EXPECT_EQ(result.trades[1].quantity, 10u);

    // 102 was above the buyer's limit, so it is untouched and the buyer's
    // last 5 wait as the new best bid.
    EXPECT_EQ(*book.best_ask(), 10200);
    EXPECT_EQ(*book.best_bid(), 10100);
    EXPECT_EQ(book.volume_at(Side::Buy, 10100), 5u);
}

TEST(OrderBook, SellSweepsBidLevelsHighestFirst) {
    OrderBook book;
    book.add_limit_order(1, Side::Buy, 9900, 10);
    book.add_limit_order(2, Side::Buy, 10000, 10);

    const AddResult result = book.add_limit_order(3, Side::Sell, 9900, 15);

    ASSERT_EQ(result.trades.size(), 2u);
    EXPECT_EQ(result.trades[0].resting_id, 2u);
    EXPECT_EQ(result.trades[0].price, 10000);
    EXPECT_EQ(result.trades[0].quantity, 10u);
    EXPECT_EQ(result.trades[1].resting_id, 1u);
    EXPECT_EQ(result.trades[1].price, 9900);
    EXPECT_EQ(result.trades[1].quantity, 5u);

    EXPECT_EQ(book.volume_at(Side::Buy, 9900), 5u);
    EXPECT_FALSE(book.best_ask().has_value());
}

// ---- Time priority -------------------------------------------------------

TEST(OrderBook, SamePriceFillsEarliestOrderFirst) {
    OrderBook book;
    book.add_limit_order(1, Side::Sell, 10000, 10);  // arrived first
    book.add_limit_order(2, Side::Sell, 10000, 10);  // arrived second

    const AddResult result = book.add_limit_order(3, Side::Buy, 10000, 15);

    ASSERT_EQ(result.trades.size(), 2u);
    EXPECT_EQ(result.trades[0].resting_id, 1u);
    EXPECT_EQ(result.trades[0].quantity, 10u);
    EXPECT_EQ(result.trades[1].resting_id, 2u);
    EXPECT_EQ(result.trades[1].quantity, 5u);

    EXPECT_FALSE(book.contains(1));
    EXPECT_TRUE(book.contains(2));
    EXPECT_EQ(book.volume_at(Side::Sell, 10000), 5u);
}

TEST(OrderBook, WorkedExampleFromTheReadme) {
    OrderBook book;
    book.add_limit_order(1, Side::Buy, 10000, 50);
    book.add_limit_order(2, Side::Buy, 10000, 30);
    book.add_limit_order(3, Side::Buy, 9950, 40);
    book.add_limit_order(4, Side::Sell, 10050, 40);
    book.add_limit_order(5, Side::Sell, 10050, 25);
    book.add_limit_order(6, Side::Sell, 10100, 60);

    const AddResult result = book.add_limit_order(7, Side::Buy, 10050, 60);

    ASSERT_EQ(result.trades.size(), 2u);
    EXPECT_EQ(result.trades[0].resting_id, 4u);
    EXPECT_EQ(result.trades[0].quantity, 40u);
    EXPECT_EQ(result.trades[1].resting_id, 5u);
    EXPECT_EQ(result.trades[1].quantity, 20u);

    EXPECT_FALSE(book.contains(7));  // fully filled, nothing left to rest
    EXPECT_EQ(book.volume_at(Side::Sell, 10050), 5u);
    EXPECT_EQ(*book.best_bid(), 10000);
    EXPECT_EQ(*book.best_ask(), 10050);
}

// ---- Cancel --------------------------------------------------------------

TEST(OrderBook, CancelRemovesAWaitingOrder) {
    OrderBook book;
    book.add_limit_order(1, Side::Buy, 10000, 50);

    EXPECT_TRUE(book.cancel(1));
    EXPECT_FALSE(book.contains(1));
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_EQ(book.volume_at(Side::Buy, 10000), 0u);
}

TEST(OrderBook, CancelOfUnknownOrFilledOrderFails) {
    OrderBook book;
    EXPECT_FALSE(book.cancel(42));

    book.add_limit_order(1, Side::Sell, 10000, 10);
    book.add_limit_order(2, Side::Buy, 10000, 10);  // fills order 1 completely
    EXPECT_FALSE(book.cancel(1));

    book.add_limit_order(3, Side::Buy, 9900, 10);
    EXPECT_TRUE(book.cancel(3));
    EXPECT_FALSE(book.cancel(3));  // cannot cancel twice
}

TEST(OrderBook, CancelledOrderDoesNotTrade) {
    OrderBook book;
    book.add_limit_order(1, Side::Sell, 10000, 10);
    book.cancel(1);

    const AddResult result = book.add_limit_order(2, Side::Buy, 10000, 10);
    EXPECT_TRUE(result.trades.empty());
    EXPECT_EQ(book.volume_at(Side::Buy, 10000), 10u);
}

TEST(OrderBook, CancelInMiddleOfQueueKeepsOthersInOrder) {
    OrderBook book;
    book.add_limit_order(1, Side::Sell, 10000, 10);
    book.add_limit_order(2, Side::Sell, 10000, 10);
    book.add_limit_order(3, Side::Sell, 10000, 10);
    EXPECT_TRUE(book.cancel(2));

    const AddResult result = book.add_limit_order(4, Side::Buy, 10000, 20);

    ASSERT_EQ(result.trades.size(), 2u);
    EXPECT_EQ(result.trades[0].resting_id, 1u);
    EXPECT_EQ(result.trades[1].resting_id, 3u);
    EXPECT_EQ(book.order_count(), 0u);
}

// ---- Rejected orders -----------------------------------------------------

TEST(OrderBook, RejectsZeroQuantity) {
    OrderBook book;
    const AddResult result = book.add_limit_order(1, Side::Buy, 10000, 0);

    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(book.order_count(), 0u);
}

TEST(OrderBook, RejectsDuplicateIdWithoutTouchingTheBook) {
    OrderBook book;
    book.add_limit_order(1, Side::Buy, 10000, 50);
    book.add_limit_order(2, Side::Sell, 10100, 50);

    // Same ID as the waiting bid, at a price that would otherwise trade.
    const AddResult result = book.add_limit_order(1, Side::Buy, 10100, 10);

    EXPECT_FALSE(result.accepted);
    EXPECT_TRUE(result.trades.empty());
    EXPECT_EQ(book.volume_at(Side::Buy, 10000), 50u);
    EXPECT_EQ(book.volume_at(Side::Sell, 10100), 50u);
}
