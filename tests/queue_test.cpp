// Tests for the two inter-thread queues. Every check is written once as a
// template and run against both SpscQueue (lock-free) and MutexQueue
// (lock-based), since they promise the same behaviour.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <thread>

#include "ome/mutex_queue.hpp"
#include "ome/spsc_queue.hpp"

using ome::MutexQueue;
using ome::SpscQueue;

namespace {

// ---- Single-threaded behaviour -------------------------------------------

template <template <typename> class Queue>
void starts_empty() {
    Queue<int> queue(8);
    int value = -1;
    EXPECT_FALSE(queue.try_pop(value));
    EXPECT_EQ(value, -1);  // a failed pop leaves the output alone
}

template <template <typename> class Queue>
void capacity_rounds_up_to_a_power_of_two() {
    EXPECT_EQ(Queue<int>(0).capacity(), 2u);
    EXPECT_EQ(Queue<int>(1).capacity(), 2u);
    EXPECT_EQ(Queue<int>(5).capacity(), 8u);
    EXPECT_EQ(Queue<int>(8).capacity(), 8u);
    EXPECT_EQ(Queue<int>(1000).capacity(), 1024u);
}

template <template <typename> class Queue>
void items_come_out_in_the_order_they_went_in() {
    Queue<int> queue(8);
    for (int i = 1; i <= 5; ++i) {
        EXPECT_TRUE(queue.try_push(i));
    }
    for (int i = 1; i <= 5; ++i) {
        int value = 0;
        ASSERT_TRUE(queue.try_pop(value));
        EXPECT_EQ(value, i);
    }
    int value = 0;
    EXPECT_FALSE(queue.try_pop(value));
}

template <template <typename> class Queue>
void refuses_a_push_when_full_and_accepts_again_after_a_pop() {
    Queue<int> queue(4);
    for (int i = 0; i < 4; ++i) {
        ASSERT_TRUE(queue.try_push(i));
    }
    EXPECT_FALSE(queue.try_push(99));  // full: all four slots are usable

    int value = -1;
    ASSERT_TRUE(queue.try_pop(value));
    EXPECT_EQ(value, 0);
    EXPECT_TRUE(queue.try_push(4));    // one slot was freed
    EXPECT_FALSE(queue.try_push(99));  // and it is full again

    for (int expected = 1; expected <= 4; ++expected) {
        ASSERT_TRUE(queue.try_pop(value));
        EXPECT_EQ(value, expected);
    }
}

// The ring has only 4 slots, so 100,000 items go round it 25,000 times.
template <template <typename> class Queue>
void keeps_order_while_wrapping_around_the_ring() {
    Queue<int> queue(4);
    int next_in = 0;
    int next_out = 0;
    while (next_out < 100'000) {
        for (int i = 0; i < 3; ++i) {
            ASSERT_TRUE(queue.try_push(next_in++));
        }
        for (int i = 0; i < 3; ++i) {
            int value = -1;
            ASSERT_TRUE(queue.try_pop(value));
            ASSERT_EQ(value, next_out++);
        }
    }
}

// ---- Two threads -----------------------------------------------------------

// One thread pushes the numbers 0, 1, 2, ... and another pops them. The
// consumer must receive every number exactly once and in order. The queue is
// deliberately small so that it is constantly hitting full and empty, which
// is where a faulty queue loses or repeats items.
template <template <typename> class Queue>
void delivers_every_item_in_order_between_two_threads() {
    const std::uint64_t count = 300'000;
    Queue<std::uint64_t> queue(64);

    std::thread producer([&] {
        for (std::uint64_t i = 0; i < count; ++i) {
            while (!queue.try_push(i)) {
                std::this_thread::yield();
            }
        }
    });

    std::uint64_t received = 0;
    std::uint64_t out_of_order = 0;
    while (received < count) {
        std::uint64_t value = 0;
        if (queue.try_pop(value)) {
            out_of_order += (value != received) ? 1u : 0u;
            ++received;
        } else {
            std::this_thread::yield();
        }
    }
    producer.join();

    EXPECT_EQ(out_of_order, 0u);
    std::uint64_t leftover = 0;
    EXPECT_FALSE(queue.try_pop(leftover));
}

// A larger item, written as several separate fields. If the consumer could
// ever see an item before the producer had finished writing it, the fields
// would disagree with each other.
struct Record {
    std::uint64_t a, b, c, d, e, f;
};

template <template <typename> class Queue>
void never_delivers_a_half_written_item() {
    const std::uint64_t count = 200'000;
    Queue<Record> queue(16);

    std::thread producer([&] {
        for (std::uint64_t i = 0; i < count; ++i) {
            const Record record{i, i + 1, i + 2, i + 3, i + 4, i + 5};
            while (!queue.try_push(record)) {
                std::this_thread::yield();
            }
        }
    });

    std::uint64_t received = 0;
    std::uint64_t damaged = 0;
    while (received < count) {
        Record r{};
        if (queue.try_pop(r)) {
            const bool intact = r.a == received && r.b == r.a + 1 && r.c == r.a + 2 &&
                                r.d == r.a + 3 && r.e == r.a + 4 && r.f == r.a + 5;
            damaged += intact ? 0u : 1u;
            ++received;
        } else {
            std::this_thread::yield();
        }
    }
    producer.join();

    EXPECT_EQ(damaged, 0u);
}

}  // namespace

TEST(SpscQueue, StartsEmpty) { starts_empty<SpscQueue>(); }
TEST(SpscQueue, CapacityRoundsUpToAPowerOfTwo) {
    capacity_rounds_up_to_a_power_of_two<SpscQueue>();
}
TEST(SpscQueue, ItemsComeOutInOrder) { items_come_out_in_the_order_they_went_in<SpscQueue>(); }
TEST(SpscQueue, RefusesPushWhenFull) {
    refuses_a_push_when_full_and_accepts_again_after_a_pop<SpscQueue>();
}
TEST(SpscQueue, KeepsOrderWhileWrappingAround) {
    keeps_order_while_wrapping_around_the_ring<SpscQueue>();
}
TEST(SpscQueue, DeliversEverythingInOrderBetweenTwoThreads) {
    delivers_every_item_in_order_between_two_threads<SpscQueue>();
}
TEST(SpscQueue, NeverDeliversAHalfWrittenItem) { never_delivers_a_half_written_item<SpscQueue>(); }

TEST(MutexQueue, StartsEmpty) { starts_empty<MutexQueue>(); }
TEST(MutexQueue, CapacityRoundsUpToAPowerOfTwo) {
    capacity_rounds_up_to_a_power_of_two<MutexQueue>();
}
TEST(MutexQueue, ItemsComeOutInOrder) { items_come_out_in_the_order_they_went_in<MutexQueue>(); }
TEST(MutexQueue, RefusesPushWhenFull) {
    refuses_a_push_when_full_and_accepts_again_after_a_pop<MutexQueue>();
}
TEST(MutexQueue, KeepsOrderWhileWrappingAround) {
    keeps_order_while_wrapping_around_the_ring<MutexQueue>();
}
TEST(MutexQueue, DeliversEverythingInOrderBetweenTwoThreads) {
    delivers_every_item_in_order_between_two_threads<MutexQueue>();
}
TEST(MutexQueue, NeverDeliversAHalfWrittenItem) {
    never_delivers_a_half_written_item<MutexQueue>();
}

// The two counters must sit on different cache lines, or the two threads
// would slow each other down without ever touching the same variable.
TEST(SpscQueue, IsLaidOutInWholeCacheLines) {
    EXPECT_EQ(alignof(SpscQueue<int>), ome::kCacheLineSize);
    EXPECT_EQ(sizeof(SpscQueue<int>) % ome::kCacheLineSize, 0u);
    EXPECT_GE(sizeof(SpscQueue<int>), 3 * ome::kCacheLineSize);
}
