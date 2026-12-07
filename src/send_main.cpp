// ome_send: reads text commands, sends them to ome_gateway and prints the replies.
//
//   ome_send --port 9000 tests/data/basic_scenario.txt
//   ome_send --port 9000                (reads from stdin)

#include <charconv>
#include <cstdint>
#include <cstring>
#include <exception>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <thread>

#include "ome/replay.hpp"
#include "ome/tcp_client.hpp"
#include "ome/wire.hpp"

namespace {

// Returns nullopt if a value does not fit the protocol's 32-bit fields.
std::optional<ome::wire::Request> to_request(const ome::Command& command) {
    const auto max_u32 = std::numeric_limits<std::uint32_t>::max();
    const auto max_i32 = std::numeric_limits<std::int32_t>::max();
    const auto min_i32 = std::numeric_limits<std::int32_t>::min();
    if (command.id > max_u32 || command.quantity > max_u32 || command.price > max_i32 ||
        command.price < min_i32) {
        return std::nullopt;
    }
    return ome::wire::Request{command.type,
                              static_cast<std::uint32_t>(command.id),
                              command.side,
                              command.order_type,
                              static_cast<std::int32_t>(command.price),
                              static_cast<std::uint32_t>(command.quantity)};
}

ome::Event to_event(const ome::wire::Reply& reply) {
    return ome::Event{reply.type,       reply.reason, reply.side,    reply.order_id,
                      reply.resting_id, reply.price,  reply.quantity};
}

}  // namespace

int main(int argc, char** argv) {
    std::uint16_t port = 0;
    std::string path;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--port" && i + 1 < argc) {
            const char* text = argv[++i];
            const char* end = text + std::strlen(text);
            const auto parsed = std::from_chars(text, end, port);
            if (parsed.ec != std::errc() || parsed.ptr != end) {
                port = 0;
            }
        } else if (path.empty() && argument.rfind("--", 0) != 0) {
            path = argument;
        } else {
            port = 0;
            break;
        }
    }
    if (port == 0) {
        std::cerr << "usage: ome_send --port N [command-file]\n";
        return 2;
    }

    std::ifstream file;
    if (!path.empty()) {
        file.open(path);
        if (!file) {
            std::cerr << "cannot open " << path << "\n";
            return 2;
        }
    }
    std::istream& input = path.empty() ? std::cin : file;

    try {
        ome::TcpClient client(port);

        // Replies are printed on a second thread so sending never blocks on reading.
        std::size_t replies = 0;
        std::thread printer([&] {
            ome::wire::Reply reply{};
            // The server closes the connection once everything has been answered.
            while (client.receive(reply, 30'000)) {
                std::cout << ome::format_event(to_event(reply)) << "\n";
                ++replies;
            }
        });

        std::size_t sent = 0;
        std::size_t skipped = 0;
        std::size_t line_number = 0;
        bool connected = true;
        std::string line;
        while (connected && std::getline(input, line)) {
            ++line_number;
            if (ome::is_blank_or_comment(line)) {
                continue;
            }
            const std::optional<ome::Command> command = ome::parse_command(line);
            const std::optional<ome::wire::Request> request =
                command ? to_request(*command) : std::nullopt;
            if (!request) {
                std::cerr << "skipped line " << line_number
                          << ": not a command the protocol can carry\n";
                ++skipped;
                continue;
            }
            connected = client.send(*request);
            sent += connected ? 1u : 0u;
        }

        // Half-close; the server replies to everything and then closes.
        client.finish_sending();
        printer.join();

        std::cerr << sent << " commands sent, " << replies << " events received";
        if (skipped > 0) {
            std::cerr << ", " << skipped << " lines skipped";
        }
        std::cerr << "\n";
        return (connected && skipped == 0) ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "could not connect to port " << port << ": " << error.what() << "\n";
        return 1;
    }
}
