#pragma once

// Linux only (POSIX sockets).

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ome/wire.hpp"

namespace ome {

// A simple client for the gateway, used by the tests and the network
// benchmark. Unlike the server it uses ordinary blocking calls: a client
// talks to one server, so it has nothing else to do while it waits.
class TcpClient {
public:
    // Connects to a gateway on this machine. Throws std::runtime_error if the
    // connection cannot be made.
    explicit TcpClient(std::uint16_t port);
    ~TcpClient();

    TcpClient(const TcpClient&) = delete;
    TcpClient& operator=(const TcpClient&) = delete;

    // Sends one request. Returns false if the connection is broken.
    bool send(const wire::Request& request);

    // Sends raw bytes exactly as given, including bytes that are not a valid
    // message. Returns false if the connection is broken.
    bool send_bytes(const std::uint8_t* data, std::size_t size);

    // Waits up to `timeout_ms` for the next reply. Returns false if none
    // arrived in time or the connection was closed.
    bool receive(wire::Reply& reply, int timeout_ms = 5000);

    // Waits up to `timeout_ms` for the server to close the connection.
    // Returns true if it did.
    bool wait_for_close(int timeout_ms = 5000);

    // Tells the server this client will send nothing more, while still
    // allowing it to read replies.
    void finish_sending();

    int fd() const { return fd_; }

private:
    // Reads whatever has arrived into the buffer, waiting up to `timeout_ms`.
    // Returns the number of bytes read, 0 if the server closed the
    // connection, and a negative number on timeout or error.
    long read_more(int timeout_ms);

    int fd_ = -1;
    std::vector<std::uint8_t> received_;  // bytes read, not yet decoded
    std::size_t decoded_ = 0;             // how much of `received_` has been used
};

}  // namespace ome
