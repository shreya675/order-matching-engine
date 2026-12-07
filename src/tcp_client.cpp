#include "ome/tcp_client.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <string>

namespace ome {

namespace {

constexpr long kTimedOut = -2;

}  // namespace

TcpClient::TcpClient(std::uint16_t port) {
    fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd_ < 0) {
        throw std::runtime_error(std::string("socket: ") + std::strerror(errno));
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd_, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
        const std::string reason = std::strerror(errno);
        ::close(fd_);
        fd_ = -1;
        throw std::runtime_error("connect: " + reason);
    }

    // Send each request immediately instead of letting TCP hold small writes
    // back to combine them.
    const int yes = 1;
    ::setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes);
}

TcpClient::~TcpClient() {
    if (fd_ >= 0) {
        ::close(fd_);
    }
}

bool TcpClient::send(const wire::Request& request) {
    std::uint8_t bytes[wire::kMaxMessageSize];
    const std::size_t size = wire::encode(request, bytes);
    return send_bytes(bytes, size);
}

bool TcpClient::send_bytes(const std::uint8_t* data, std::size_t size) {
    // One call to send() may take only part of the data, so keep going until
    // all of it has been handed over.
    std::size_t sent = 0;
    while (sent < size) {
        const ssize_t result = ::send(fd_, data + sent, size - sent, MSG_NOSIGNAL);
        if (result < 0 && errno == EINTR) {
            continue;
        }
        if (result <= 0) {
            return false;
        }
        sent += static_cast<std::size_t>(result);
    }
    return true;
}

long TcpClient::read_more(int timeout_ms) {
    pollfd waiting{fd_, POLLIN, 0};
    const int ready = ::poll(&waiting, 1, timeout_ms);
    if (ready == 0) {
        return kTimedOut;
    }
    if (ready < 0) {
        return -1;
    }

    std::uint8_t buffer[16 * 1024];
    const ssize_t got = ::recv(fd_, buffer, sizeof buffer, 0);
    if (got > 0) {
        received_.insert(received_.end(), buffer, buffer + got);
    }
    return static_cast<long>(got);
}

bool TcpClient::receive(wire::Reply& reply, int timeout_ms) {
    while (true) {
        std::size_t consumed = 0;
        const wire::DecodeResult result =
            wire::decode(received_.data() + decoded_, received_.size() - decoded_, reply, consumed);
        if (result == wire::DecodeResult::Ok) {
            decoded_ += consumed;
            if (decoded_ == received_.size()) {  // everything used: start afresh
                received_.clear();
                decoded_ = 0;
            }
            return true;
        }
        if (result == wire::DecodeResult::Malformed) {
            return false;
        }
        if (read_more(timeout_ms) <= 0) {
            return false;  // timed out, closed, or failed before a reply arrived
        }
    }
}

bool TcpClient::wait_for_close(int timeout_ms) {
    while (true) {
        const long got = read_more(timeout_ms);
        if (got == 0) {
            return true;  // the server hung up
        }
        if (got == kTimedOut) {
            return false;
        }
        if (got < 0) {
            return errno == ECONNRESET;  // a reset connection also counts as closed
        }
    }
}

void TcpClient::finish_sending() { ::shutdown(fd_, SHUT_WR); }

}  // namespace ome
