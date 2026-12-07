#pragma once

// Linux only (epoll).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <unordered_map>
#include <vector>

#include "ome/engine.hpp"
#include "ome/spsc_queue.hpp"

namespace ome {

struct GatewayOptions {
    // Bind to loopback only.
    bool local_only = true;

    // Capacity of each engine queue, in messages.
    std::size_t queue_capacity = 65'536;

    // A client with more than this many unsent bytes is disconnected.
    std::size_t max_client_backlog = 8 * 1024 * 1024;

    // false: block in epoll_wait when idle.
    // true:  never block. Lower latency, at the cost of one busy core.
    bool busy_poll = false;
};

// TCP front end for the matching engine (protocol in wire.hpp).
//
//   clients <--TCP--> I/O thread --commands--> matching thread
//                         ^                         |
//                         +---------events----------+
//
// A single epoll-driven I/O thread owns every connection and is both the
// producer and the consumer of the engine's SPSC queues.
//
// - Order IDs are scoped to a connection.
// - A client's events arrive in the order its commands were processed.
// - After a half-close the client still receives all outstanding replies.
// - Malformed input closes that connection only.
// - A client that stops reading is dropped once its backlog exceeds
//   max_client_backlog.
//
// Not implemented: execution reports to the resting side, cancel-on-disconnect,
// authentication, sequence numbers.
class Gateway {
public:
    struct Stats {
        std::uint64_t connections_accepted = 0;
        std::uint64_t commands_received = 0;
        std::uint64_t events_sent = 0;
        std::uint64_t protocol_errors = 0;
        std::uint64_t slow_clients_dropped = 0;
    };

    using Options = GatewayOptions;

    // Port 0 picks a free port. Throws std::runtime_error if the socket cannot be set up.
    explicit Gateway(std::uint16_t port, Options options = Options());

    ~Gateway();

    Gateway(const Gateway&) = delete;
    Gateway& operator=(const Gateway&) = delete;

    std::uint16_t port() const { return port_; }

    void start();

    // Processes the commands already received, then stops. Idempotent.
    void stop();

    Stats stats() const;

private:
    struct Connection {
        int fd = -1;
        std::uint32_t id = 0;
        std::vector<std::uint8_t> incoming;  // received, not yet decoded
        std::vector<std::uint8_t> outgoing;  // encoded, not yet sent
        std::size_t outgoing_sent = 0;
        bool wants_write = false;  // registered with epoll for writability
        bool closing = false;

        // Set on half-close. The connection is closed once the engine has processed
        // `close_after` commands and the outgoing buffer is empty.
        bool read_closed = false;
        std::uint64_t close_after = 0;
    };

    void io_loop();
    void accept_connections();
    void read_from(Connection& connection);
    bool decode_and_submit(Connection& connection);
    void deliver_events();
    void flush(Connection& connection);
    void watch_for_writability(Connection& connection, bool enable);
    void update_interest(Connection& connection);
    void mark_for_close(Connection& connection);
    void finish_drained_connections(std::uint64_t processed);
    void close_marked_connections();

    Options options_;
    MatchingEngine<SpscQueue> engine_;

    int listen_fd_ = -1;
    int epoll_fd_ = -1;
    int wake_fd_ = -1;  // eventfd used to interrupt epoll_wait
    std::uint16_t port_ = 0;

    // I/O thread only.
    std::unordered_map<std::uint32_t, Connection> connections_;
    std::vector<std::uint32_t> to_close_;
    std::vector<std::uint32_t> to_flush_;
    std::vector<std::uint32_t> draining_;   // half-closed, replies pending
    std::uint32_t next_connection_id_ = 2;  // 0 and 1 are the listen and wake tags
    std::uint64_t commands_submitted_ = 0;

    std::thread io_thread_;
    std::atomic<bool> stop_requested_{false};
    bool started_ = false;
    bool stopped_ = false;

    std::atomic<std::uint64_t> connections_accepted_{0};
    std::atomic<std::uint64_t> commands_received_{0};
    std::atomic<std::uint64_t> events_sent_{0};
    std::atomic<std::uint64_t> protocol_errors_{0};
    std::atomic<std::uint64_t> slow_clients_dropped_{0};
};

}  // namespace ome
