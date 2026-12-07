#pragma once

// Linux only: this uses epoll.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <unordered_map>
#include <vector>

#include "ome/engine.hpp"
#include "ome/spsc_queue.hpp"

namespace ome {

// Settings for a Gateway. The defaults suit most uses.
struct GatewayOptions {
    // Accept connections only from this machine. Turn off to accept them
    // from other machines on the network.
    bool local_only = true;

    // Messages each of the engine's queues can hold.
    std::size_t queue_capacity = 65'536;

    // If more than this many bytes are waiting to be sent to one client,
    // the client is not keeping up and is disconnected.
    std::size_t max_client_backlog = 8 * 1024 * 1024;

    // What the I/O thread does when nothing is happening.
    //   false: it sleeps until a socket needs attention. This uses no
    //          processor time while idle, but being woken up costs tens of
    //          microseconds, which is added to the first reply after a quiet
    //          spell.
    //   true:  it never sleeps and keeps checking the sockets. Replies are
    //          faster, at the price of keeping one processor core fully busy
    //          even when there is no work. Low-latency systems usually make
    //          this trade.
    bool busy_poll = false;
};

// A TCP server in front of the matching engine. Clients connect, send orders
// in the binary protocol described in wire.hpp, and receive the events their
// orders produce.
//
//     clients  <--TCP-->  I/O thread  --commands-->  matching thread
//                             ^                           |
//                             +---------events------------+
//
// One I/O thread handles every connection. It never waits on any single
// client: all sockets are non-blocking, and epoll tells it which ones have
// data to read or room to write. One thread can serve thousands of
// connections this way, where "one thread per client" would spend most of its
// time switching between threads.
//
// The I/O thread is both the engine's producer (it submits commands) and its
// consumer (it collects events), which is exactly the one-producer,
// one-consumer arrangement the lock-free queues require.
//
// What it guarantees:
//   - Order IDs are private to a connection. Two clients may both use order
//     ID 1, and a client cannot cancel or modify another client's order.
//   - A client's events arrive in the order its commands were processed.
//   - A client may send its last command and close its sending side at once;
//     it still receives every reply before the server closes the connection.
//   - A client that sends bytes that are not a valid message is disconnected.
//   - A client that stops reading while events pile up for it is disconnected
//     once its backlog passes a limit, so one stuck client cannot use up the
//     server's memory or hold up the others.
//
// What it leaves out, as a deliberate simplification:
//   - Events go only to the client whose command caused them. When a waiting
//     order is filled by someone else's order, its owner is not told. A real
//     exchange sends an execution report to both sides.
//   - Orders stay in the book when their owner disconnects.
//   - No login, encryption or sequence numbers.
class Gateway {
public:
    struct Stats {
        std::uint64_t connections_accepted = 0;
        std::uint64_t commands_received = 0;
        std::uint64_t events_sent = 0;
        std::uint64_t protocol_errors = 0;  // connections closed for sending bad data
        std::uint64_t slow_clients_dropped = 0;
    };

    using Options = GatewayOptions;

    // Opens the listening socket. `port` 0 means "any free port"; use port()
    // to find out which one was chosen.
    // Throws std::runtime_error if the socket cannot be set up, for example
    // because the port is already in use.
    explicit Gateway(std::uint16_t port, Options options = Options());

    // Stops the server if it is running and closes every connection.
    ~Gateway();

    Gateway(const Gateway&) = delete;
    Gateway& operator=(const Gateway&) = delete;

    // The port actually being listened on.
    std::uint16_t port() const { return port_; }

    // Starts the matching thread and the I/O thread. Call once.
    void start();

    // Finishes the commands already received, then stops both threads and
    // closes all connections. Safe to call more than once.
    void stop();

    Stats stats() const;

private:
    struct Connection {
        int fd = -1;
        std::uint32_t id = 0;
        std::vector<std::uint8_t> incoming;  // bytes received, not yet decoded
        std::vector<std::uint8_t> outgoing;  // bytes encoded, not yet sent
        std::size_t outgoing_sent = 0;       // how much of `outgoing` has gone
        bool wants_write = false;            // registered with epoll for writability
        bool closing = false;                // will be closed at the end of this pass

        // Set when the client has finished sending. The connection is kept
        // until the engine has processed `close_after` commands in total,
        // which covers everything this client sent, and its replies are out.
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
    int wake_fd_ = -1;  // written to by stop() to interrupt epoll_wait
    std::uint16_t port_ = 0;

    // Everything below is used only by the I/O thread once it is running.
    std::unordered_map<std::uint32_t, Connection> connections_;
    std::vector<std::uint32_t> to_close_;   // connections to close after this pass
    std::vector<std::uint32_t> to_flush_;   // connections with new outgoing bytes
    std::vector<std::uint32_t> draining_;   // clients that finished sending; replies pending
    std::uint32_t next_connection_id_ = 2;  // 0 and 1 tag the listening and wake sockets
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
