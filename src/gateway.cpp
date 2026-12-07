#include "ome/gateway.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <string>

#include "ome/wire.hpp"

namespace ome {

namespace {

// epoll hands back a number we chose for each socket. Connections use their
// ID; these two values mark the sockets that are not connections.
constexpr std::uint64_t kListenTag = 0;
constexpr std::uint64_t kWakeTag = 1;

constexpr std::size_t kReadChunk = 64 * 1024;

std::runtime_error system_error(const char* what) {
    return std::runtime_error(std::string(what) + ": " + std::strerror(errno));
}

bool would_block() { return errno == EAGAIN || errno == EWOULDBLOCK; }

// What the client is shown for an event. Inside the engine an order ID is
// (connection ID << 32) | the client's own ID, which is what keeps clients'
// orders apart. The client only ever sees its own half.
wire::Reply to_reply(const Event& event, std::uint32_t connection_id) {
    wire::Reply reply{};
    reply.type = event.type;
    reply.reason = event.reason;
    reply.side = event.side;
    reply.order_id = static_cast<std::uint32_t>(event.order_id);
    const bool resting_is_own = (event.resting_id >> 32) == connection_id;
    reply.resting_id = resting_is_own ? static_cast<std::uint32_t>(event.resting_id) : 0;
    reply.price = static_cast<std::int32_t>(event.price);
    reply.quantity = static_cast<std::uint32_t>(event.quantity);
    return reply;
}

}  // namespace

// ---- Setting up and shutting down ---------------------------------------

Gateway::Gateway(std::uint16_t port, Options options)
    : options_(options), engine_(options.queue_capacity) {
    const auto close_everything = [this] {
        for (int* fd : {&listen_fd_, &epoll_fd_, &wake_fd_}) {
            if (*fd >= 0) {
                ::close(*fd);
                *fd = -1;
            }
        }
    };

    try {
        // Non-blocking from the start: no call on this socket may ever wait.
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (listen_fd_ < 0) {
            throw system_error("socket");
        }

        // Lets the server restart straight away on the same port.
        const int yes = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        address.sin_addr.s_addr = htonl(options_.local_only ? INADDR_LOOPBACK : INADDR_ANY);
        if (::bind(listen_fd_, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
            throw system_error("bind");
        }
        if (::listen(listen_fd_, 128) != 0) {
            throw system_error("listen");
        }

        // Ask which port was assigned, for the "any free port" case.
        socklen_t length = sizeof address;
        if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
            throw system_error("getsockname");
        }
        port_ = ntohs(address.sin_port);

        epoll_fd_ = ::epoll_create1(EPOLL_CLOEXEC);
        if (epoll_fd_ < 0) {
            throw system_error("epoll_create1");
        }
        wake_fd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (wake_fd_ < 0) {
            throw system_error("eventfd");
        }

        epoll_event interest{};
        interest.events = EPOLLIN;
        interest.data.u64 = kListenTag;
        if (::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, listen_fd_, &interest) != 0) {
            throw system_error("epoll_ctl");
        }
        interest.data.u64 = kWakeTag;
        if (::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, wake_fd_, &interest) != 0) {
            throw system_error("epoll_ctl");
        }
    } catch (...) {
        close_everything();
        throw;
    }
}

Gateway::~Gateway() {
    stop();
    for (const int fd : {listen_fd_, epoll_fd_, wake_fd_}) {
        if (fd >= 0) {
            ::close(fd);
        }
    }
}

void Gateway::start() {
    if (started_) {
        return;
    }
    started_ = true;
    engine_.start();
    io_thread_ = std::thread(&Gateway::io_loop, this);
}

void Gateway::stop() {
    if (!started_ || stopped_) {
        return;
    }
    stopped_ = true;
    stop_requested_.store(true, std::memory_order_release);

    // The I/O thread may be asleep in epoll_wait; writing here wakes it.
    const std::uint64_t one = 1;
    const ssize_t written = ::write(wake_fd_, &one, sizeof one);
    (void)written;

    io_thread_.join();
}

Gateway::Stats Gateway::stats() const {
    Stats stats;
    stats.connections_accepted = connections_accepted_.load(std::memory_order_relaxed);
    stats.commands_received = commands_received_.load(std::memory_order_relaxed);
    stats.events_sent = events_sent_.load(std::memory_order_relaxed);
    stats.protocol_errors = protocol_errors_.load(std::memory_order_relaxed);
    stats.slow_clients_dropped = slow_clients_dropped_.load(std::memory_order_relaxed);
    return stats;
}

// ---- The I/O thread --------------------------------------------------------

void Gateway::io_loop() {
    epoll_event ready[64];
    bool commands_in_progress = false;

    while (!stop_requested_.load(std::memory_order_acquire)) {
        // While the engine is still working on commands, their events could
        // appear at any moment, so do not sleep: just check the sockets and
        // carry on. With nothing in progress, sleep until a socket needs
        // attention (a new command will wake us through its socket), unless
        // the gateway was configured never to sleep.
        const int timeout_ms = (commands_in_progress || options_.busy_poll) ? 0 : 100;
        const int count = ::epoll_wait(epoll_fd_, ready, 64, timeout_ms);
        if (count < 0 && errno != EINTR) {
            break;
        }

        for (int i = 0; i < count; ++i) {
            const std::uint64_t tag = ready[i].data.u64;
            if (tag == kListenTag) {
                accept_connections();
                continue;
            }
            if (tag == kWakeTag) {
                std::uint64_t ignored = 0;
                const ssize_t got = ::read(wake_fd_, &ignored, sizeof ignored);
                (void)got;
                continue;
            }

            const auto found = connections_.find(static_cast<std::uint32_t>(tag));
            if (found == connections_.end()) {
                continue;  // closed earlier in this same pass
            }
            Connection& connection = found->second;
            if (ready[i].events & EPOLLIN) {
                read_from(connection);
            }
            if (ready[i].events & EPOLLOUT) {
                flush(connection);
            }
            if (ready[i].events & (EPOLLERR | EPOLLHUP)) {
                mark_for_close(connection);  // the connection is broken in both directions
            }
        }

        // Order matters here. The engine counts a command as processed only
        // after queuing all of its events. So if the count read now equals
        // the number submitted, every event already exists and the drain
        // below collects them all, and it is safe to sleep afterwards.
        const std::uint64_t processed = engine_.commands_processed();
        deliver_events();
        finish_drained_connections(processed);
        close_marked_connections();
        commands_in_progress = (processed != commands_submitted_);
    }

    // Shutting down: let the engine finish what it was given and send the
    // last events before hanging up on everyone.
    engine_.request_stop();
    while (!engine_.finished()) {
        deliver_events();
        std::this_thread::yield();
    }
    deliver_events();
    engine_.join();

    for (auto& entry : connections_) {
        ::close(entry.second.fd);
    }
    connections_.clear();
    to_close_.clear();
    draining_.clear();
}

void Gateway::accept_connections() {
    // Several clients may have connected since the last wake-up, so keep
    // accepting until there are none left.
    while (true) {
        const int fd = ::accept4(listen_fd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            return;  // no more waiting (or a transient error; try again next pass)
        }

        // Send each small message immediately. By default TCP holds small
        // writes back briefly hoping to combine them (Nagle's algorithm),
        // which would add milliseconds to every reply.
        const int yes = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes);

        const std::uint32_t id = next_connection_id_++;
        Connection& connection = connections_[id];
        connection.fd = fd;
        connection.id = id;

        epoll_event interest{};
        interest.events = EPOLLIN;
        interest.data.u64 = id;
        if (::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &interest) != 0) {
            ::close(fd);
            connections_.erase(id);
            continue;
        }
        connections_accepted_.fetch_add(1, std::memory_order_relaxed);
    }
}

void Gateway::read_from(Connection& connection) {
    if (connection.closing) {
        return;
    }

    std::uint8_t buffer[kReadChunk];
    const ssize_t got = ::recv(connection.fd, buffer, sizeof buffer, 0);
    if (got < 0 && (would_block() || errno == EINTR)) {
        return;  // nothing to read after all
    }
    if (got < 0) {
        mark_for_close(connection);
        return;
    }
    if (got == 0) {
        // The client has finished sending. It may still be waiting for
        // replies to commands that are in the engine right now, so the
        // connection is kept until those have been processed and sent.
        connection.read_closed = true;
        connection.close_after = commands_submitted_;
        update_interest(connection);  // stop asking epoll about reads
        draining_.push_back(connection.id);
        return;
    }

    // Bytes are added to whatever was left from last time, because a message
    // can arrive split across two reads.
    connection.incoming.insert(connection.incoming.end(), buffer, buffer + got);

    if (!decode_and_submit(connection)) {
        protocol_errors_.fetch_add(1, std::memory_order_relaxed);
        mark_for_close(connection);
    }
}

// Turns every complete message in the connection's buffer into a command for
// the engine. Returns false if the bytes are not valid messages.
bool Gateway::decode_and_submit(Connection& connection) {
    std::size_t offset = 0;
    while (true) {
        wire::Request request{};
        std::size_t consumed = 0;
        const wire::DecodeResult result =
            wire::decode(connection.incoming.data() + offset, connection.incoming.size() - offset,
                         request, consumed);
        if (result == wire::DecodeResult::Malformed) {
            return false;
        }
        if (result == wire::DecodeResult::NeedMoreData) {
            break;  // the rest of this message has not arrived yet
        }
        offset += consumed;

        // Prefixing the connection's ID makes this client's order IDs
        // distinct from everyone else's inside the book.
        const OrderId internal_id = (static_cast<OrderId>(connection.id) << 32) | request.order_id;
        const Command command{request.type,       internal_id,   request.side,
                              request.order_type, request.price, request.quantity};

        // If the engine's input queue is full it is usually because its
        // output queue is full too, and emptying that is this thread's job.
        while (!engine_.try_submit(command, connection.id)) {
            deliver_events();
        }
        ++commands_submitted_;
        commands_received_.fetch_add(1, std::memory_order_relaxed);
    }

    connection.incoming.erase(connection.incoming.begin(),
                              connection.incoming.begin() + static_cast<std::ptrdiff_t>(offset));
    return true;
}

// Moves every event the engine has produced into its client's send buffer,
// then tries to send.
void Gateway::deliver_events() {
    EventMessage message{};
    while (engine_.try_receive(message)) {
        const auto connection_id = static_cast<std::uint32_t>(message.tag);
        const auto found = connections_.find(connection_id);
        if (found == connections_.end() || found->second.closing) {
            continue;  // the client has gone; nobody to tell
        }
        Connection& connection = found->second;

        std::uint8_t bytes[wire::kMaxMessageSize];
        const std::size_t size = wire::encode(to_reply(message.event, connection_id), bytes);

        if (connection.outgoing.empty()) {
            to_flush_.push_back(connection_id);
        }
        connection.outgoing.insert(connection.outgoing.end(), bytes, bytes + size);
        events_sent_.fetch_add(1, std::memory_order_relaxed);

        if (connection.outgoing.size() - connection.outgoing_sent > options_.max_client_backlog) {
            slow_clients_dropped_.fetch_add(1, std::memory_order_relaxed);
            mark_for_close(connection);
        }
    }

    for (const std::uint32_t id : to_flush_) {
        const auto found = connections_.find(id);
        if (found != connections_.end() && !found->second.closing) {
            flush(found->second);
        }
    }
    to_flush_.clear();
}

// Sends as much of the connection's waiting data as the socket will take.
void Gateway::flush(Connection& connection) {
    while (connection.outgoing_sent < connection.outgoing.size()) {
        const std::size_t remaining = connection.outgoing.size() - connection.outgoing_sent;
        // MSG_NOSIGNAL: if the client has gone, report an error instead of
        // killing the whole server with a SIGPIPE signal.
        const ssize_t sent =
            ::send(connection.fd, connection.outgoing.data() + connection.outgoing_sent, remaining,
                   MSG_NOSIGNAL);
        if (sent > 0) {
            connection.outgoing_sent += static_cast<std::size_t>(sent);
            continue;
        }
        if (sent < 0 && errno == EINTR) {
            continue;
        }
        if (sent < 0 && would_block()) {
            // The client's receive buffer is full. Keep what is left, and ask
            // epoll to say when the socket can take more.
            connection.outgoing.erase(connection.outgoing.begin(),
                                      connection.outgoing.begin() +
                                          static_cast<std::ptrdiff_t>(connection.outgoing_sent));
            connection.outgoing_sent = 0;
            watch_for_writability(connection, true);
            return;
        }
        mark_for_close(connection);
        return;
    }

    connection.outgoing.clear();
    connection.outgoing_sent = 0;
    watch_for_writability(connection, false);
}

void Gateway::watch_for_writability(Connection& connection, bool enable) {
    if (connection.wants_write == enable) {
        return;
    }
    connection.wants_write = enable;
    update_interest(connection);
}

// Tells epoll what to report for this connection: readable unless the client
// has finished sending, writable only while data is waiting to go out.
void Gateway::update_interest(Connection& connection) {
    epoll_event interest{};
    interest.events = 0;
    if (!connection.read_closed) {
        interest.events |= EPOLLIN;
    }
    if (connection.wants_write) {
        interest.events |= EPOLLOUT;
    }
    interest.data.u64 = connection.id;
    ::epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, connection.fd, &interest);
}

void Gateway::mark_for_close(Connection& connection) {
    if (!connection.closing) {
        connection.closing = true;
        to_close_.push_back(connection.id);
    }
}

// Closes the connections of clients that finished sending, once the engine
// has processed everything they sent and all of their replies have gone out.
void Gateway::finish_drained_connections(std::uint64_t processed) {
    std::size_t kept = 0;
    for (const std::uint32_t id : draining_) {
        const auto found = connections_.find(id);
        if (found == connections_.end() || found->second.closing) {
            continue;  // already closed or about to be, for another reason
        }
        Connection& connection = found->second;
        const bool all_processed = processed >= connection.close_after;
        if (all_processed && connection.outgoing.empty()) {
            mark_for_close(connection);
        } else {
            draining_[kept++] = id;  // not done yet; look again next pass
        }
    }
    draining_.resize(kept);
}

// Connections are closed here, at the end of a pass, never in the middle of
// one, so nothing is left holding a reference to a connection that has gone.
void Gateway::close_marked_connections() {
    for (const std::uint32_t id : to_close_) {
        const auto found = connections_.find(id);
        if (found == connections_.end()) {
            continue;
        }
        ::epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, found->second.fd, nullptr);
        ::close(found->second.fd);
        connections_.erase(found);
    }
    to_close_.clear();
}

}  // namespace ome
