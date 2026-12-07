// Tests for the three-thread pipeline. The central claim is that putting the
// order book behind queues and on its own thread changes nothing about its
// results: the same commands must produce the same events in the same order
// as calling the book directly.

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

// A stream that exercises every command kind, with plenty of trades.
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

// What calling the book directly produces. Each event is tagged with the
// position of the command that caused it.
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
            while (engine.try_receive(message)) {  // anything queued just before it finished
                received.push_back(message);
            }
            return;
        } else {
            std::this_thread::yield();
        }
    }
}

// Runs the commands through an engine using three threads: this one submits,
// the engine's own thread matches, and a third collects the events.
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

// Index of the first event that differs, or the common length if none does.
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

    // The engine's book must have ended in the same state too.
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

// With room for only two items, every stage is constantly waiting for the
// next one. Nothing may be lost, repeated or reordered under that pressure.
TEST(MatchingEngine, LockFreePipelineIsCorrectWithTinyQueues) {
    produces_the_same_events_as_the_book<SpscQueue>(2);
}

TEST(MatchingEngine, MutexPipelineIsCorrectWithTinyQueues) {
    produces_the_same_events_as_the_book<MutexQueue>(2);
}

TEST(MatchingEngine, EveryEventCarriesItsCommandsTag) {
    MatchingEngine<SpscQueue> engine(1024);
    engine.start();

    // A resting sell, then a buy that trades with it and cancels its remainder.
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

// Nobody collects the events here, and there are more of them than the output
// queue can hold. Destroying the engine must still return instead of waiting
// forever for a consumer that will never come.
TEST(MatchingEngine, DestructorDoesNotHangWhenEventsAreNeverCollected) {
    {
        MatchingEngine<SpscQueue> engine(8);
        engine.start();

        // Each order produces one event. The output queue holds 8, so the
        // matching thread gets stuck trying to publish the 9th while the
        // remaining commands wait in the input queue.
        for (ome::OrderId id = 1; id <= 12; ++id) {
            engine.submit(Command{CommandType::New, id, Side::Buy, OrderType::Limit, 10000, 1});
        }
    }
    SUCCEED();  // reaching this line is the test
}

// A single thread can drive the engine by itself, as long as it keeps
// collecting events while it submits.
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
            while (engine.try_receive(message)) {  // make room downstream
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
