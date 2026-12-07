#include "ome/price_ladder.hpp"

#include <gtest/gtest.h>

#include <random>
#include <set>
#include <vector>

using ome::BestIs;
using ome::Price;
using ome::PriceLadder;

namespace {

using Bids = PriceLadder<BestIs::Highest>;
using Asks = PriceLadder<BestIs::Lowest>;

// The ladder itself does not store orders; the book tells it when a level
// gains its first order or loses its last one. These helpers stand in for
// the book by making the level look non-empty or empty to match.
template <typename Ladder>
void fill(Ladder& ladder, Price price) {
    ladder.level(price).head = 0;
    ladder.level(price).tail = 0;
    ladder.mark_occupied(price);
}

template <typename Ladder>
void drain(Ladder& ladder, Price price) {
    ladder.level(price) = ome::Level{};
    ladder.mark_empty(price);
}

}  // namespace

TEST(PriceLadder, StartsEmptyWithEveryLevelEmpty) {
    Bids bids(100, 200);
    EXPECT_TRUE(bids.empty());
    EXPECT_TRUE(bids.level(100).empty());
    EXPECT_TRUE(bids.level(200).empty());
}

TEST(PriceLadder, BestBidIsTheHighestOccupiedPrice) {
    Bids bids(100, 200);
    fill(bids, 150);
    EXPECT_EQ(bids.best_price(), 150);
    fill(bids, 140);  // worse: best unchanged
    EXPECT_EQ(bids.best_price(), 150);
    fill(bids, 160);  // better: best moves
    EXPECT_EQ(bids.best_price(), 160);
}

TEST(PriceLadder, BestAskIsTheLowestOccupiedPrice) {
    Asks asks(100, 200);
    fill(asks, 150);
    EXPECT_EQ(asks.best_price(), 150);
    fill(asks, 160);  // worse: best unchanged
    EXPECT_EQ(asks.best_price(), 150);
    fill(asks, 140);  // better: best moves
    EXPECT_EQ(asks.best_price(), 140);
}

TEST(PriceLadder, EmptyingTheBestBidMovesToTheNextLowerOne) {
    Bids bids(100, 200);
    fill(bids, 120);
    fill(bids, 150);
    fill(bids, 180);

    drain(bids, 180);
    EXPECT_EQ(bids.best_price(), 150);
    drain(bids, 150);
    EXPECT_EQ(bids.best_price(), 120);
    drain(bids, 120);
    EXPECT_TRUE(bids.empty());
}

TEST(PriceLadder, EmptyingTheBestAskMovesToTheNextHigherOne) {
    Asks asks(100, 200);
    fill(asks, 120);
    fill(asks, 150);
    fill(asks, 180);

    drain(asks, 120);
    EXPECT_EQ(asks.best_price(), 150);
    drain(asks, 150);
    EXPECT_EQ(asks.best_price(), 180);
    drain(asks, 180);
    EXPECT_TRUE(asks.empty());
}

TEST(PriceLadder, EmptyingALevelThatIsNotTheBestLeavesTheBestAlone) {
    Bids bids(100, 200);
    fill(bids, 120);
    fill(bids, 150);
    drain(bids, 120);
    EXPECT_EQ(bids.best_price(), 150);

    Asks asks(100, 200);
    fill(asks, 120);
    fill(asks, 150);
    drain(asks, 150);
    EXPECT_EQ(asks.best_price(), 120);
}

TEST(PriceLadder, WorksAtBothEdgesOfTheBand) {
    Bids bids(100, 200);
    fill(bids, 100);
    EXPECT_EQ(bids.best_price(), 100);
    fill(bids, 200);
    EXPECT_EQ(bids.best_price(), 200);
    drain(bids, 200);
    EXPECT_EQ(bids.best_price(), 100);

    Asks asks(100, 200);
    fill(asks, 200);
    EXPECT_EQ(asks.best_price(), 200);
    fill(asks, 100);
    EXPECT_EQ(asks.best_price(), 100);
    drain(asks, 100);
    EXPECT_EQ(asks.best_price(), 200);
}

TEST(PriceLadder, ABandOfASinglePriceWorks) {
    Asks asks(500, 500);
    EXPECT_TRUE(asks.empty());
    fill(asks, 500);
    EXPECT_EQ(asks.best_price(), 500);
    drain(asks, 500);
    EXPECT_TRUE(asks.empty());
}

// The bitmap is searched 64 prices at a time, so the positions most likely to
// hide a mistake are the first and last bit of each 64-price block.
TEST(PriceLadder, FindsTheNextLevelAcrossLongGapsAndBlockBoundaries) {
    const Price base = 1;
    const std::vector<Price> offsets = {0,   1,   62,  63,  64,   65,    127,
                                        128, 129, 191, 192, 5000, 99'999};

    Asks asks(base, base + 99'999);
    Bids bids(base, base + 99'999);
    for (const Price offset : offsets) {
        fill(asks, base + offset);
        fill(bids, base + offset);
    }

    // Asks are consumed from the lowest price upwards.
    for (const Price offset : offsets) {
        ASSERT_FALSE(asks.empty());
        ASSERT_EQ(asks.best_price(), base + offset);
        drain(asks, base + offset);
    }
    EXPECT_TRUE(asks.empty());

    // Bids are consumed from the highest price downwards.
    for (auto offset = offsets.rbegin(); offset != offsets.rend(); ++offset) {
        ASSERT_FALSE(bids.empty());
        ASSERT_EQ(bids.best_price(), base + *offset);
        drain(bids, base + *offset);
    }
    EXPECT_TRUE(bids.empty());
}

// A long random mix of levels filling and emptying, checked against std::set,
// which keeps its contents sorted and so always knows the true best price.
TEST(PriceLadder, MatchesASortedSetOnRandomFillsAndDrains) {
    const Price low = 9'000;
    const Price high = 9'000 + 700;  // about eleven 64-price blocks

    for (unsigned seed = 1; seed <= 10; ++seed) {
        std::mt19937_64 rng(seed);
        Bids bids(low, high);
        Asks asks(low, high);
        std::set<Price> occupied;

        for (int step = 0; step < 20'000; ++step) {
            // Some seeds keep the ladder sparse, others dense.
            const Price price = low + static_cast<Price>(rng() % (seed % 2 == 0 ? 701 : 90));
            if (occupied.count(price) == 0) {
                fill(bids, price);
                fill(asks, price);
                occupied.insert(price);
            } else {
                drain(bids, price);
                drain(asks, price);
                occupied.erase(price);
            }

            ASSERT_EQ(bids.empty(), occupied.empty()) << "seed " << seed << ", step " << step;
            ASSERT_EQ(asks.empty(), occupied.empty()) << "seed " << seed << ", step " << step;
            if (!occupied.empty()) {
                ASSERT_EQ(bids.best_price(), *occupied.rbegin())
                    << "seed " << seed << ", step " << step;
                ASSERT_EQ(asks.best_price(), *occupied.begin())
                    << "seed " << seed << ", step " << step;
            }
        }
    }
}
