// ome_gateway: runs the matching engine as a TCP server until interrupted.
//
//   ome_gateway --port 9000            accept connections from this machine
//   ome_gateway --port 9000 --public   accept connections from the network
//
// Stop it with Ctrl+C. The protocol is described in include/ome/wire.hpp, and
// ome_send is a small client for it.

#include <signal.h>

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>

#include "ome/gateway.hpp"

int main(int argc, char** argv) {
    std::uint16_t port = 9000;
    ome::GatewayOptions options;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--public") {
            options.local_only = false;
        } else if (argument == "--port" && i + 1 < argc) {
            const char* text = argv[++i];
            const char* end = text + std::strlen(text);
            const auto parsed = std::from_chars(text, end, port);
            if (parsed.ec != std::errc() || parsed.ptr != end) {
                std::fprintf(stderr, "invalid port: %s\n", text);
                return 2;
            }
        } else {
            std::fprintf(stderr, "usage: ome_gateway [--port N] [--public]\n");
            return 2;
        }
    }

    // Ctrl+C and "kill" normally end the program on the spot. Blocking them
    // here, before any thread is started, lets this thread collect them with
    // sigwait below and shut the server down in an orderly way.
    sigset_t stop_signals;
    sigemptyset(&stop_signals);
    sigaddset(&stop_signals, SIGINT);
    sigaddset(&stop_signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &stop_signals, nullptr);

    try {
        ome::Gateway gateway(port, options);
        gateway.start();
        std::printf("listening on port %u (%s). Press Ctrl+C to stop.\n", gateway.port(),
                    options.local_only ? "this machine only" : "all network interfaces");
        std::fflush(stdout);

        int received = 0;
        sigwait(&stop_signals, &received);

        gateway.stop();
        const ome::Gateway::Stats stats = gateway.stats();
        std::printf(
            "\nstopped. %llu connections, %llu commands, %llu events, "
            "%llu protocol errors, %llu slow clients dropped\n",
            static_cast<unsigned long long>(stats.connections_accepted),
            static_cast<unsigned long long>(stats.commands_received),
            static_cast<unsigned long long>(stats.events_sent),
            static_cast<unsigned long long>(stats.protocol_errors),
            static_cast<unsigned long long>(stats.slow_clients_dropped));
    } catch (const std::exception& error) {
        std::fprintf(stderr, "could not start: %s\n", error.what());
        return 1;
    }
    return 0;
}
