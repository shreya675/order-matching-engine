#pragma once

// Linux only (POSIX sockets).

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ome/wire.hpp"

namespace ome {

// Blocking client for the gateway, used by the tests and the network benchmark.
class TcpClient {
public:
    // Connects to localhost. Throws std::runtime_error on failure.
    explicit TcpClient(std::uint16_t port);
    ~TcpClient();

    TcpClient(const TcpClient&) = delete;
    TcpClient& operator=(const TcpClient&) = delete;

    // Returns false if the connection is broken.
    bool send(const wire::Request& request);

    // Sends raw bytes without validation.
    bool send_bytes(const std::uint8_t* data, std::size_t size);

    // Returns false on timeout or if the connection was closed.
    bool receive(wire::Reply& reply, int timeout_ms = 5000);

    // Returns true if the server closed the connection within the timeout.
    bool wait_for_close(int timeout_ms = 5000);

    // Half-close: no more sends, replies can still be read.
    void finish_sending();

    int fd() const { return fd_; }

private:
    // Returns bytes read, 0 on close, negative on timeout or error.
    long read_more(int timeout_ms);

    int fd_ = -1;
    std::vector<std::uint8_t> received_;  // read, not yet decoded
    std::size_t decoded_ = 0;
};

}  // namespace ome
