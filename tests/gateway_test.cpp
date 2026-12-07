// Each test starts a real gateway on a free port and talks to it over sockets.

#include "ome/gateway.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

#include "ome/order_book.hpp"
#include "ome/replay.hpp"
#include "ome/tcp_client.hpp"
#include "ome/wire.hpp"
#include "workload.hpp"

using ome::Command;
using ome::CommandType;
using ome::Event;
using ome::EventType;
using ome::Gateway;
using ome::OrderBook;
using ome::OrderType;
using ome::RejectReason;
using ome::Side;
using ome::TcpClient;
using ome::wire::Reply;
using ome::wire::Request;

namespace {

Request limit(std::uint32_t id, Side side, std::int32_t price, std::uint32_t quantity) {
    return Request{CommandType::New, id, side, OrderType::Limit, price, quantity};
}

Request cancel(std::uint32_t id) {
    return Request{CommandType::Cancel, id, Side::Buy, OrderType::Limit, 0, 0};
}

std::unique_ptr<Gateway> running_gateway(Gateway::Options options = Gateway::Options()) {
    auto gateway = std::make_unique<Gateway>(0, options);
    gateway->start();
    return gateway;
}

}  // namespace

// ---- Basic request and reply ------------------------------------------------

TEST(Gateway, AnswersANewOrderWithAnAcceptedEvent) {
    const auto gateway = running_gateway();
    TcpClient client(gateway->port());

    ASSERT_TRUE(client.send(limit(7, Side::Buy, 10000, 50)));

    Reply reply{};
    ASSERT_TRUE(client.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Accepted);
    EXPECT_TRUE(reply.side == Side::Buy);
    EXPECT_EQ(reply.order_id, 7u);
    EXPECT_EQ(reply.price, 10000);
    EXPECT_EQ(reply.quantity, 50u);
}

TEST(Gateway, RejectionsComeBackWithTheirReason) {
    const auto gateway = running_gateway();
    TcpClient client(gateway->port());
    Reply reply{};

    ASSERT_TRUE(client.send(limit(1, Side::Buy, 10000, 0)));
    ASSERT_TRUE(client.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Rejected);
    EXPECT_TRUE(reply.reason == RejectReason::ZeroQuantity);

    ASSERT_TRUE(client.send(limit(2, Side::Buy, -5, 10)));
    ASSERT_TRUE(client.receive(reply));
    EXPECT_TRUE(reply.reason == RejectReason::InvalidPrice);

    ASSERT_TRUE(client.send(limit(3, Side::Buy, 10000, 10)));
    ASSERT_TRUE(client.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Accepted);
    ASSERT_TRUE(client.send(limit(3, Side::Buy, 10000, 10)));  // same ID again
    ASSERT_TRUE(client.receive(reply));
    EXPECT_TRUE(reply.reason == RejectReason::DuplicateId);

    ASSERT_TRUE(client.send(cancel(99)));
    ASSERT_TRUE(client.receive(reply));
    EXPECT_TRUE(reply.reason == RejectReason::UnknownOrder);
    EXPECT_EQ(reply.order_id, 99u);
}

// ---- More than one client ---------------------------------------------------

TEST(Gateway, TwoClientsCanTradeWithEachOther) {
    const auto gateway = running_gateway();
    TcpClient seller(gateway->port());
    TcpClient buyer(gateway->port());
    Reply reply{};

    ASSERT_TRUE(seller.send(limit(1, Side::Sell, 10000, 10)));
    ASSERT_TRUE(seller.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Accepted);

    ASSERT_TRUE(buyer.send(limit(1, Side::Buy, 10000, 10)));
    ASSERT_TRUE(buyer.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Accepted);
    ASSERT_TRUE(buyer.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Trade);
    EXPECT_EQ(reply.order_id, 1u);
    EXPECT_EQ(reply.price, 10000);
    EXPECT_EQ(reply.quantity, 10u);
    EXPECT_EQ(reply.resting_id, 0u);  // other clients' IDs are not revealed
}

TEST(Gateway, OrderIdsArePrivateToEachConnection) {
    const auto gateway = running_gateway();
    TcpClient first(gateway->port());
    TcpClient second(gateway->port());
    Reply reply{};

    // Both use order ID 1 without clashing.
    ASSERT_TRUE(first.send(limit(1, Side::Buy, 10000, 10)));
    ASSERT_TRUE(first.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Accepted);
    ASSERT_TRUE(second.send(limit(1, Side::Buy, 9900, 10)));
    ASSERT_TRUE(second.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Accepted);

    // Cancels its own order 1.
    ASSERT_TRUE(second.send(cancel(1)));
    ASSERT_TRUE(second.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Cancelled);
    EXPECT_EQ(reply.price, 9900);

    // Nothing left to cancel; the other client's order 1 is out of reach.
    ASSERT_TRUE(second.send(cancel(1)));
    ASSERT_TRUE(second.receive(reply));
    EXPECT_TRUE(reply.reason == RejectReason::UnknownOrder);

    // The first client's order is still there.
    ASSERT_TRUE(first.send(cancel(1)));
    ASSERT_TRUE(first.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Cancelled);
    EXPECT_EQ(reply.price, 10000);
}

TEST(Gateway, AClientSeesTheRestingIdWhenItTradesWithItself) {
    const auto gateway = running_gateway();
    TcpClient client(gateway->port());
    Reply reply{};

    ASSERT_TRUE(client.send(limit(5, Side::Sell, 10000, 10)));
    ASSERT_TRUE(client.receive(reply));
    ASSERT_TRUE(client.send(limit(6, Side::Buy, 10000, 10)));
    ASSERT_TRUE(client.receive(reply));  // accepted
    ASSERT_TRUE(client.receive(reply));  // trade
    EXPECT_TRUE(reply.type == EventType::Trade);
    EXPECT_EQ(reply.order_id, 6u);
    EXPECT_EQ(reply.resting_id, 5u);
}

TEST(Gateway, ServesManyClientsAtOnce) {
    const auto gateway = running_gateway();
    const int clients = 20;
    const std::uint32_t orders_each = 100;

    std::vector<std::unique_ptr<TcpClient>> connections;
    for (int i = 0; i < clients; ++i) {
        connections.push_back(std::make_unique<TcpClient>(gateway->port()));
    }

    // All clients send first, interleaved, before anyone reads.
    for (std::uint32_t id = 1; id <= orders_each; ++id) {
        for (auto& connection : connections) {
            ASSERT_TRUE(connection->send(limit(id, Side::Buy, 9000, 1)));
        }
    }
    for (auto& connection : connections) {
        for (std::uint32_t id = 1; id <= orders_each; ++id) {
            Reply reply{};
            ASSERT_TRUE(connection->receive(reply));
            ASSERT_TRUE(reply.type == EventType::Accepted);
            ASSERT_EQ(reply.order_id, id);
        }
    }

    const Gateway::Stats stats = gateway->stats();
    EXPECT_EQ(stats.connections_accepted, 20u);
    EXPECT_EQ(stats.commands_received, 2000u);
    EXPECT_EQ(stats.events_sent, 2000u);
}

TEST(Gateway, OrdersOutliveTheirOwnersConnection) {
    const auto gateway = running_gateway();
    Reply reply{};
    {
        TcpClient seller(gateway->port());
        ASSERT_TRUE(seller.send(limit(1, Side::Sell, 10000, 10)));
        ASSERT_TRUE(seller.receive(reply));
    }  // seller disconnects

    TcpClient buyer(gateway->port());
    ASSERT_TRUE(buyer.send(limit(1, Side::Buy, 10000, 10)));
    ASSERT_TRUE(buyer.receive(reply));  // accepted
    ASSERT_TRUE(buyer.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Trade);
}

// ---- How bytes arrive ---------------------------------------------------------

TEST(Gateway, AssemblesAMessageThatArrivesOneByteAtATime) {
    const auto gateway = running_gateway();
    TcpClient client(gateway->port());

    std::uint8_t bytes[ome::wire::kMaxMessageSize];
    const std::size_t size = ome::wire::encode(limit(42, Side::Sell, 10100, 5), bytes);
    for (std::size_t i = 0; i < size; ++i) {
        ASSERT_TRUE(client.send_bytes(bytes + i, 1));
    }

    Reply reply{};
    ASSERT_TRUE(client.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Accepted);
    EXPECT_EQ(reply.order_id, 42u);
}

TEST(Gateway, SeparatesManyMessagesThatArriveTogether) {
    const auto gateway = running_gateway();
    TcpClient client(gateway->port());

    std::vector<std::uint8_t> batch;
    for (std::uint32_t id = 1; id <= 500; ++id) {
        std::uint8_t bytes[ome::wire::kMaxMessageSize];
        const std::size_t size = ome::wire::encode(limit(id, Side::Buy, 9000, 1), bytes);
        batch.insert(batch.end(), bytes, bytes + size);
    }
    ASSERT_TRUE(client.send_bytes(batch.data(), batch.size()));

    for (std::uint32_t id = 1; id <= 500; ++id) {
        Reply reply{};
        ASSERT_TRUE(client.receive(reply));
        ASSERT_EQ(reply.order_id, id);
    }
}

// After a half-close the server must still reply to everything before closing.
TEST(Gateway, AnswersEverythingFromAClientThatHasFinishedSending) {
    const auto gateway = running_gateway();
    TcpClient client(gateway->port());

    std::vector<std::uint8_t> batch;
    for (std::uint32_t id = 1; id <= 5000; ++id) {
        std::uint8_t bytes[ome::wire::kMaxMessageSize];
        const std::size_t size = ome::wire::encode(limit(id, Side::Sell, 10100, 1), bytes);
        batch.insert(batch.end(), bytes, bytes + size);
    }
    ASSERT_TRUE(client.send_bytes(batch.data(), batch.size()));
    client.finish_sending();

    for (std::uint32_t id = 1; id <= 5000; ++id) {
        Reply reply{};
        ASSERT_TRUE(client.receive(reply));
        ASSERT_EQ(reply.order_id, id);
    }
    EXPECT_TRUE(client.wait_for_close());
}

// ---- Clients that misbehave ---------------------------------------------------

TEST(Gateway, DisconnectsAClientThatSendsInvalidData) {
    const auto gateway = running_gateway();
    TcpClient bad(gateway->port());

    const std::uint8_t garbage[] = {0xFF, 0xFF, 'N', 0};
    ASSERT_TRUE(bad.send_bytes(garbage, sizeof garbage));
    EXPECT_TRUE(bad.wait_for_close());
    EXPECT_EQ(gateway->stats().protocol_errors, 1u);

    // The server keeps serving other clients.
    TcpClient good(gateway->port());
    Reply reply{};
    ASSERT_TRUE(good.send(limit(1, Side::Buy, 10000, 10)));
    ASSERT_TRUE(good.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Accepted);
}

// A client that never reads is dropped once its backlog passes the limit.
TEST(Gateway, DropsAClientThatNeverReadsItsReplies) {
    Gateway::Options options;
    options.max_client_backlog = 64 * 1024;
    const auto gateway = running_gateway(options);
    TcpClient stuck(gateway->port());

    // An 8-byte cancel of an unknown order produces a 24-byte reply.
    std::vector<std::uint8_t> batch;
    for (std::uint32_t id = 1; id <= 4000; ++id) {
        std::uint8_t bytes[ome::wire::kMaxMessageSize];
        const std::size_t size = ome::wire::encode(cancel(id), bytes);
        batch.insert(batch.end(), bytes, bytes + size);
    }

    // Up to 64 MB of replies, far more than the kernel will buffer. Sends start
    // failing once the server has dropped the client.
    bool dropped = false;
    for (int round = 0; round < 700 && !dropped; ++round) {
        dropped = !stuck.send_bytes(batch.data(), batch.size());
    }
    dropped = dropped || stuck.wait_for_close();

    EXPECT_TRUE(dropped);
    EXPECT_EQ(gateway->stats().slow_clients_dropped, 1u);

    // Other clients are unaffected.
    TcpClient healthy(gateway->port());
    Reply reply{};
    ASSERT_TRUE(healthy.send(limit(1, Side::Buy, 10000, 10)));
    ASSERT_TRUE(healthy.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Accepted);
}

// Busy polling must not change behaviour.
TEST(Gateway, BehavesTheSameWhenItNeverSleeps) {
    Gateway::Options options;
    options.busy_poll = true;
    const auto gateway = running_gateway(options);
    TcpClient seller(gateway->port());
    TcpClient buyer(gateway->port());
    Reply reply{};

    ASSERT_TRUE(seller.send(limit(1, Side::Sell, 10000, 10)));
    ASSERT_TRUE(seller.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Accepted);

    ASSERT_TRUE(buyer.send(limit(1, Side::Buy, 10000, 4)));
    ASSERT_TRUE(buyer.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Accepted);
    ASSERT_TRUE(buyer.receive(reply));
    EXPECT_TRUE(reply.type == EventType::Trade);
    EXPECT_EQ(reply.quantity, 4u);

    gateway->stop();
    EXPECT_TRUE(buyer.wait_for_close());
}

// ---- Starting and stopping ----------------------------------------------------

TEST(Gateway, ChoosesAFreePortWhenAskedForPortZero) {
    Gateway gateway(0);
    EXPECT_GT(gateway.port(), 0);
}

TEST(Gateway, RefusesAPortThatIsAlreadyInUse) {
    Gateway first(0);
    bool refused = false;
    try {
        Gateway second(first.port());
    } catch (const std::runtime_error&) {
        refused = true;
    }
    EXPECT_TRUE(refused);
}

TEST(Gateway, StopClosesConnectionsAndCanBeCalledTwice) {
    const auto gateway = running_gateway();
    TcpClient client(gateway->port());
    Reply reply{};
    ASSERT_TRUE(client.send(limit(1, Side::Buy, 10000, 10)));
    ASSERT_TRUE(client.receive(reply));

    gateway->stop();
    gateway->stop();

    EXPECT_TRUE(client.wait_for_close());
}

TEST(Gateway, CanBeDestroyedWithoutEverBeingStarted) {
    Gateway gateway(0);
    SUCCEED();
}

// ---- The whole path, checked against the book ---------------------------------

// 20,000 commands over TCP, with every reply compared against a directly called book.
TEST(Gateway, RepliesMatchTheOrderBookExactly) {
    ome::bench::WorkloadConfig config;
    config.commands = 20'000;
    config.target_depth = 300;
    config.seed = 5;
    const ome::bench::Workload workload = ome::bench::generate_workload(config);
    std::vector<Command> commands = workload.prefill;
    commands.insert(commands.end(), workload.commands.begin(), workload.commands.end());

    // Expected events.
    std::vector<Event> expected;
    {
        OrderBook book;
        OrderBook::Events events;
        for (const Command& command : commands) {
            events.clear();
            ome::apply(book, command, events);
            expected.insert(expected.end(), events.begin(), events.end());
        }
    }

    // The same commands in wire format.
    std::vector<std::uint8_t> stream;
    for (const Command& command : commands) {
        const Request request{command.type,
                              static_cast<std::uint32_t>(command.id),
                              command.side,
                              command.order_type,
                              static_cast<std::int32_t>(command.price),
                              static_cast<std::uint32_t>(command.quantity)};
        std::uint8_t bytes[ome::wire::kMaxMessageSize];
        const std::size_t size = ome::wire::encode(request, bytes);
        stream.insert(stream.end(), bytes, bytes + size);
    }

    const auto gateway = running_gateway();
    TcpClient client(gateway->port());

    // Send and receive on separate threads so neither blocks on a full buffer.
    bool sent_everything = false;
    std::thread sender([&] { sent_everything = client.send_bytes(stream.data(), stream.size()); });

    std::size_t mismatches = 0;
    std::size_t received = 0;
    for (; received < expected.size(); ++received) {
        Reply reply{};
        if (!client.receive(reply)) {
            break;
        }
        const Event& event = expected[received];
        const bool same = reply.type == event.type && reply.reason == event.reason &&
                          reply.side == event.side &&
                          reply.order_id == static_cast<std::uint32_t>(event.order_id) &&
                          reply.resting_id == static_cast<std::uint32_t>(event.resting_id) &&
                          reply.price == static_cast<std::int32_t>(event.price) &&
                          reply.quantity == static_cast<std::uint32_t>(event.quantity);
        mismatches += same ? 0u : 1u;
    }
    sender.join();

    EXPECT_TRUE(sent_everything);
    EXPECT_EQ(received, expected.size());
    EXPECT_EQ(mismatches, 0u);
    EXPECT_EQ(gateway->stats().commands_received, commands.size());
}
