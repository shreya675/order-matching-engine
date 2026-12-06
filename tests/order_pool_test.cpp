#include <gtest/gtest.h>

#include <vector>

#include "ome/order_pool.hpp"

using ome::Order;
using ome::OrderId;
using ome::OrderPool;
using ome::Side;

namespace {

Order order_with_id(OrderId id) { return Order{id, Side::Buy, 10000, 10}; }

}  // namespace

TEST(OrderPool, StoresTheOrderAndStartsUnlinked) {
    OrderPool pool;
    const OrderPool::Slot slot = pool.allocate(Order{7, Side::Sell, 10100, 25});

    EXPECT_EQ(pool[slot].order.id, 7u);
    EXPECT_TRUE(pool[slot].order.side == Side::Sell);
    EXPECT_EQ(pool[slot].order.price, 10100);
    EXPECT_EQ(pool[slot].order.quantity, 25u);
    EXPECT_EQ(pool[slot].prev, OrderPool::kNone);
    EXPECT_EQ(pool[slot].next, OrderPool::kNone);
}

TEST(OrderPool, GivesEachLiveOrderItsOwnSlot) {
    OrderPool pool;
    const OrderPool::Slot a = pool.allocate(order_with_id(1));
    const OrderPool::Slot b = pool.allocate(order_with_id(2));
    const OrderPool::Slot c = pool.allocate(order_with_id(3));

    EXPECT_TRUE(a != b && b != c && a != c);
    EXPECT_EQ(pool[a].order.id, 1u);
    EXPECT_EQ(pool[b].order.id, 2u);
    EXPECT_EQ(pool[c].order.id, 3u);
}

TEST(OrderPool, ReusesTheMostRecentlyReleasedSlotFirst) {
    OrderPool pool;
    const OrderPool::Slot a = pool.allocate(order_with_id(1));
    const OrderPool::Slot b = pool.allocate(order_with_id(2));
    pool.release(a);
    pool.release(b);

    // Last released, first reused.
    EXPECT_EQ(pool.allocate(order_with_id(3)), b);
    EXPECT_EQ(pool.allocate(order_with_id(4)), a);
    EXPECT_EQ(pool[b].order.id, 3u);
    EXPECT_EQ(pool[a].order.id, 4u);
}

TEST(OrderPool, ReusedSlotStartsUnlinkedAgain) {
    OrderPool pool;
    const OrderPool::Slot a = pool.allocate(order_with_id(1));
    const OrderPool::Slot b = pool.allocate(order_with_id(2));
    pool[a].next = b;  // as if the two were chained in a queue
    pool[b].prev = a;
    pool.release(b);

    const OrderPool::Slot reused = pool.allocate(order_with_id(3));
    EXPECT_EQ(reused, b);
    EXPECT_EQ(pool[reused].prev, OrderPool::kNone);
    EXPECT_EQ(pool[reused].next, OrderPool::kNone);
}

TEST(OrderPool, StopsGrowingOnceSlotsAreBeingRecycled) {
    OrderPool pool;
    std::vector<OrderPool::Slot> slots;
    for (OrderId id = 1; id <= 100; ++id) {
        slots.push_back(pool.allocate(order_with_id(id)));
    }
    EXPECT_EQ(pool.capacity_used(), 100u);

    // A long run of "one order leaves, one arrives" must not need more room.
    for (OrderId id = 101; id <= 10'000; ++id) {
        const std::size_t victim = static_cast<std::size_t>(id % 100);
        pool.release(slots[victim]);
        slots[victim] = pool.allocate(order_with_id(id));
    }
    EXPECT_EQ(pool.capacity_used(), 100u);
}

TEST(OrderPool, OrdersKeepTheirDataWhileThePoolGrows) {
    OrderPool pool;
    std::vector<OrderPool::Slot> slots;
    for (OrderId id = 1; id <= 5'000; ++id) {
        slots.push_back(pool.allocate(order_with_id(id)));
    }
    for (OrderId id = 1; id <= 5'000; ++id) {
        ASSERT_EQ(pool[slots[static_cast<std::size_t>(id - 1)]].order.id, id);
    }
}
