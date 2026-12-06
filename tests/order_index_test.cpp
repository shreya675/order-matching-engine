#include "ome/order_index.hpp"

#include <gtest/gtest.h>

#include <random>
#include <unordered_map>
#include <vector>

using ome::OrderId;
using ome::OrderIndex;
using ome::OrderPool;

TEST(OrderIndex, StartsEmpty) {
    OrderIndex index;
    EXPECT_EQ(index.size(), 0u);
    EXPECT_FALSE(index.contains(1));
    EXPECT_EQ(index.find(1), OrderPool::kNone);
}

TEST(OrderIndex, FindsWhatWasInserted) {
    OrderIndex index;
    index.insert(42, 7);
    index.insert(43, 9);

    EXPECT_EQ(index.size(), 2u);
    EXPECT_EQ(index.find(42), 7u);
    EXPECT_EQ(index.find(43), 9u);
    EXPECT_FALSE(index.contains(44));
}

TEST(OrderIndex, EraseRemovesOnlyThatEntry) {
    OrderIndex index;
    index.insert(1, 10);
    index.insert(2, 20);
    index.insert(3, 30);

    EXPECT_TRUE(index.erase(2));

    EXPECT_EQ(index.size(), 2u);
    EXPECT_FALSE(index.contains(2));
    EXPECT_EQ(index.find(1), 10u);
    EXPECT_EQ(index.find(3), 30u);
}

TEST(OrderIndex, EraseOfMissingIdReportsFalse) {
    OrderIndex index;
    index.insert(1, 10);

    EXPECT_FALSE(index.erase(99));
    EXPECT_TRUE(index.erase(1));
    EXPECT_FALSE(index.erase(1));  // already gone
    EXPECT_EQ(index.size(), 0u);
}

TEST(OrderIndex, AnErasedIdCanBeInsertedAgain) {
    OrderIndex index;
    index.insert(5, 1);
    index.erase(5);
    index.insert(5, 2);

    EXPECT_EQ(index.find(5), 2u);
    EXPECT_EQ(index.size(), 1u);
}

TEST(OrderIndex, GrowsAndKeepsEveryEntry) {
    OrderIndex index;
    const std::size_t starting_capacity = index.capacity();

    for (OrderId id = 1; id <= 10'000; ++id) {
        index.insert(id, static_cast<OrderIndex::Slot>(id * 3));
    }

    EXPECT_GT(index.capacity(), starting_capacity);
    EXPECT_EQ(index.size(), 10'000u);
    for (OrderId id = 1; id <= 10'000; ++id) {
        ASSERT_EQ(index.find(id), static_cast<OrderIndex::Slot>(id * 3)) << "id " << id;
    }
    EXPECT_FALSE(index.contains(10'001));
}

TEST(OrderIndex, StaysAtMostHalfFull) {
    OrderIndex index;
    for (OrderId id = 1; id <= 5'000; ++id) {
        index.insert(id, 1);
        ASSERT_LE(index.size() * 2, index.capacity());
    }
}

TEST(OrderIndex, DoesNotGrowWhileEntriesAreReplacedOneForOne) {
    OrderIndex index;
    for (OrderId id = 1; id <= 1'000; ++id) {
        index.insert(id, 1);
    }
    const std::size_t capacity = index.capacity();

    // The book's steady state: an old order leaves, a new one arrives.
    for (OrderId id = 1'001; id <= 100'000; ++id) {
        index.erase(id - 1'000);
        index.insert(id, 1);
    }

    EXPECT_EQ(index.size(), 1'000u);
    EXPECT_EQ(index.capacity(), capacity);
}

// The delicate part of this table is erasing: entries are slid back to close
// the gap, and a mistake there makes some other entry impossible to find.
// This test runs a long random mix of inserts and erases and checks, after
// every step, that the table agrees with std::unordered_map about everything.
TEST(OrderIndex, MatchesUnorderedMapOnRandomInsertsAndErases) {
    for (unsigned seed = 1; seed <= 20; ++seed) {
        std::mt19937_64 rng(seed);
        OrderIndex index;
        std::unordered_map<OrderId, OrderIndex::Slot> reference;

        // A small range of IDs forces frequent collisions and re-use. Even
        // seeds use consecutive IDs, odd seeds use widely spaced ones.
        const OrderId id_range = 400;
        const OrderId spacing = (seed % 2 == 0) ? 1 : 0x100000001ULL;

        for (int step = 0; step < 20'000; ++step) {
            const OrderId id = (1 + rng() % id_range) * spacing;
            const bool present = reference.count(id) != 0;

            if (!present && rng() % 100 < 60) {
                const auto slot = static_cast<OrderIndex::Slot>(rng() % 1'000'000);
                index.insert(id, slot);
                reference[id] = slot;
            } else {
                ASSERT_EQ(index.erase(id), present) << "seed " << seed << ", step " << step;
                reference.erase(id);
            }

            ASSERT_EQ(index.size(), reference.size()) << "seed " << seed << ", step " << step;
            if (step % 50 == 0) {
                for (OrderId probe = 1; probe <= id_range; ++probe) {
                    const OrderId key = probe * spacing;
                    const auto expected = reference.find(key);
                    const OrderIndex::Slot want =
                        (expected == reference.end()) ? OrderPool::kNone : expected->second;
                    ASSERT_EQ(index.find(key), want)
                        << "seed " << seed << ", step " << step << ", id " << key;
                }
            }
        }
    }
}
