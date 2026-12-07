// The pipeline must produce exactly the events of a directly called OrderBook,
// in the same order.

#include "ome/engine.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

#include "ome/mutex_queue.hpp"
#include "ome/order_book.hpp"
#include "ome/replay.hpp"
#include "ome/spsc_queue.hpp"
#include "workload.hpp"

using ome::Command;
using ome::CommandType;
using ome::Event;
using ome::EventMessage;
using ome::MatchingEngine;
using ome::MutexQueue;
using ome::OrderBook;
using ome::OrderType;
using ome::Side;
using ome::SpscQueue;

namespace {

// Exercises every command kind, with plenty of trades.
std::vector<Command> test_commands() {
    ome::bench::WorkloadConfig config;
    config.commands = 30'000;
    config.target_depth = 500;
    config.seed = 11;
    const ome::bench::Workload workload = ome::bench::generate_workload(config);

    std::vector<Command> commands = workload.prefill;
    commands.insert(commands.end(), workload.commands.begin(), workload.commands.end());
    return commands;
}

// Expected events; each is tagged with the index of its command.
std::vector<EventMessage> run_directly(const std::vector<Command>& commands, OrderBook& book) {
    std::vector<EventMessage> result;
    OrderBook::Events events;
    for (std::size_t i = 0; i < commands.size(); ++i) {
        events.clear();
        ome::apply(book, commands[i], events);
        for (const Event& event : events) {
            result.push_back(EventMessage{event, i});
        }
    }
    return result;
}

// Collects events until the engine has finished and its output is empty.
template <template <typename> class Queue>
void receive_everything(MatchingEngine<Queue>& engine, std::vector<EventMessage>& received) {
    EventMessage message{};
    while (true) {
        if (engine.try_receive(message)) {
            received.push_back(message);
        } else if (engine.finished()) {
            while (engine.try_receive(message)) {
                received.push_back(message);
            }
            return;
        } else {
            std::this_thread::yield();
        }
    }
}

// Three threads: this one submits, the engine matches, a third collects.
template <template <typename> class Queue>
std::vector<EventMessage> run_through_engine(const std::vector<Command>& commands,
                                             MatchingEngine<Queue>& engine) {
    std::vector<EventMessage> received;
    engine.start();
    std::thread consumer([&] { receive_everything(engine, received); });

    for (std::size_t i = 0; i < commands.size(); ++i) {
        engine.submit(commands[i], i);
    }
    engine.request_stop();

    consumer.join();
    engine.join();
    return received;
}

bool same_event(const EventMessage& a, const EventMessage& b) {
    return a.tag == b.tag && a.event.type == b.event.type && a.event.reason == b.event.reason &&
           a.event.side == b.event.side && a.event.order_id == b.event.order_id &&
           a.event.resting_id == b.event.resting_id && a.event.price == b.event.price &&
           a.event.quantity == b.event.quantity;
}

// Index of the first differing event, or the common length.
std::size_t first_difference(const std::vector<EventMessage>& a,
                             const std::vector<EventMessage>& b) {
    std::size_t i = 0;
    while (i < a.size() && i < b.size() && same_event(a[i], b[i])) {
        ++i;
    }
    return i;
}

template <template <typename> class Queue>
void produces_the_same_events_as_the_book(std::size_t queue_capacity) {
    const std::vector<Command> commands = test_commands();

    OrderBook direct_book;
    const std::vector<EventMessage> expected = run_directly(commands, direct_book);

    MatchingEngine<Queue> engine(queue_capacity);
    const std::vector<EventMessage> actual = run_through_engine(commands, engine);

    ASSERT_EQ(actual.size(), expected.size());
    ASSERT_EQ(first_difference(actual, expected), expected.size());

    EXPECT_EQ(engine.book().order_count(), direct_book.order_count());
    EXPECT_TRUE(engine.book().best_bid() == direct_book.best_bid());
    EXPECT_TRUE(engine.book().best_ask() == direct_book.best_ask());
}

}  // namespace

TEST(MatchingEngine, LockFreePipelineMatchesTheBookExactly) {
    produces_the_same_events_as_the_book<SpscQueue>(65'536);
}

TEST(MatchingEngine, MutexPipelineMatchesTheBookExactly) {
    produces_the_same_events_as_the_book<MutexQueue>(65'536);
}

// Two-slot queues keep every stage blocked on the next.
TEST(MatchingEngine, LockFreePipelineIsCorrectWithTinyQueues) {
    produces_the_same_events_as_the_book<SpscQueue>(2);
}

TEST(MatchingEngine, MutexPipelineIsCorrectWithTinyQueues) {
    produces_the_same_events_as_the_book<MutexQueue>(2);
}

TEST(MatchingEngine, EveryEventCarriesItsCommandsTag) {
    MatchingEngine<SpscQueue> engine(1024);
    engine.start();

    // A resting sell, then a buy that trades and cancels its remainder.
    engine.submit(Command{CommandType::New, 1, Side::Sell, OrderType::Limit, 10000, 10}, 111);
    engine.submit(Command{CommandType::New, 2, Side::Buy, OrderType::ImmediateOrCancel, 10000, 15},
                  222);
    engine.request_stop();

    std::vector<EventMessage> received;
    receive_everything(engine, received);
    engine.join();

    ASSERT_EQ(received.size(), 4u);
    EXPECT_EQ(received[0].tag, 111u);  // order 1 accepted
    EXPECT_EQ(received[1].tag, 222u);  // order 2 accepted
    EXPECT_EQ(received[2].tag, 222u);  // order 2 trades
    EXPECT_EQ(received[3].tag, 222u);  // order 2's remainder cancelled
    EXPECT_TRUE(received[2].event.type == ome::EventType::Trade);
}

TEST(MatchingEngine, StopsCleanlyWithNothingSubmitted) {
    MatchingEngine<SpscQueue> engine(16);
    engine.start();
    engine.request_stop();
    engine.join();

    EXPECT_TRUE(engine.finished());
    EventMessage message{};
    EXPECT_FALSE(engine.try_receive(message));
}

TEST(MatchingEngine, CanBeDestroyedWithoutEverBeingStarted) {
    MatchingEngine<SpscQueue> engine(16);
    EXPECT_FALSE(engine.finished());
}

// More events than the output queue holds and nobody collecting them: the
// destructor must still return.
TEST(MatchingEngine, DestructorDoesNotHangWhenEventsAreNeverCollected) {
    {
        MatchingEngine<SpscQueue> engine(8);
        engine.start();

        // One event per order and room for 8: the matching thread blocks on the 9th.
        for (ome::OrderId id = 1; id <= 12; ++id) {
            engine.submit(Command{CommandType::New, id, Side::Buy, OrderType::Limit, 10000, 1});
        }
    }
    SUCCEED();  // must not hang
}

// A single thread can submit and receive, as long as it keeps draining events.
TEST(MatchingEngine, OneThreadCanBothSubmitAndReceive) {
    const std::vector<Command> commands = test_commands();
    OrderBook direct_book;
    const std::vector<EventMessage> expected = run_directly(commands, direct_book);

    MatchingEngine<SpscQueue> engine(64);
    engine.start();

    std::vector<EventMessage> received;
    EventMessage message{};
    for (std::size_t i = 0; i < commands.size(); ++i) {
        while (!engine.try_submit(commands[i], i)) {
            while (engine.try_receive(message)) {  // drain
                received.push_back(message);
            }
        }
    }
    engine.request_stop();
    receive_everything(engine, received);
    engine.join();

    ASSERT_EQ(received.size(), expected.size());
    EXPECT_EQ(first_difference(received, expected), expected.size());
}
