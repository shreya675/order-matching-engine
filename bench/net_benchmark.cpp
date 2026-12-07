// ome_netbench: measures the engine as a client on the network sees it.
//
//     client  --TCP-->  gateway (I/O thread)  -->  matching thread
//     client  <--TCP--  gateway (I/O thread)  <--  matching thread
//
// It starts a gateway inside this program on a free port, connects to it over
// the machine's loopback network, and sends the same workload as the other
// benchmarks through a real TCP connection in the binary protocol.
//
// It reports:
//
//   Throughput  Commands per second, from the first byte sent to the last
//               reply received, sending as fast as the connection accepts.
//
//   Latency     Round trip for one command: from when it was due to be sent
//               until its first reply arrived, with commands sent one at a
//               time at a steady rate.
//
// Every run also checks that the replies are exactly what the order book
// produces when called directly.
//
// Usage: ome_netbench [--commands N] [--depth N] [--seed N] [--runs N]
//                     [--rate N] [--seconds N]

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "checksum.hpp"
#include "ome/engine.hpp"
#include "ome/gateway.hpp"
#include "ome/order_book.hpp"
#include "ome/replay.hpp"
#include "ome/tcp_client.hpp"
#include "ome/wire.hpp"
#include "workload.hpp"

namespace {

using ome::Command;
using ome::Event;
using ome::OrderBook;
using ome::bench::Checksum;
using ome::bench::Workload;
using ome::bench::WorkloadConfig;

using Clock = std::chrono::steady_clock;
using Nanoseconds = std::uint32_t;  // up to about 4.2 seconds

// ---- Command-line options --------------------------------------------------

struct Options {
    WorkloadConfig workload;
    int runs = 5;
    std::uint64_t rate = 20'000;  // commands per second in the latency test
    std::uint64_t seconds = 4;    // how long the latency test sends for
};

void print_usage() {
    std::puts(
        "usage: ome_netbench [--commands N] [--depth N] [--seed N] [--runs N]\n"
        "                    [--rate N] [--seconds N]\n"
        "  --commands N   commands in the measured stream (default 1000000)\n"
        "  --depth N      waiting orders the book hovers around (default 10000)\n"
        "  --seed N       random seed; same seed, same stream (default 42)\n"
        "  --runs N       throughput runs (default 5)\n"
        "  --rate N       commands per second in the latency test (default 20000)\n"
        "  --seconds N    length of the latency test (default 4)");
}

template <typename T>
bool parse_number(const char* text, T& value) {
    const char* end = text + std::strlen(text);
    const auto result = std::from_chars(text, end, value);
    return result.ec == std::errc() && result.ptr == end;
}

bool parse_options(int argc, char** argv, Options& options) {
    // Arguments come in pairs: a name, then its value.
    for (int i = 1; i < argc; i += 2) {
        const std::string name = argv[i];
        const char* value = (i + 1 < argc) ? argv[i + 1] : nullptr;

        bool ok = false;
        if (value == nullptr) {
            ok = false;
        } else if (name == "--commands") {
            ok = parse_number(value, options.workload.commands) && options.workload.commands > 0;
        } else if (name == "--depth") {
            ok = parse_number(value, options.workload.target_depth) &&
                 options.workload.target_depth > 0;
        } else if (name == "--seed") {
            ok = parse_number(value, options.workload.seed);
        } else if (name == "--runs") {
            ok = parse_number(value, options.runs) && options.runs > 0;
        } else if (name == "--rate") {
            ok = parse_number(value, options.rate) && options.rate > 0 &&
                 options.rate <= 1'000'000'000;
        } else if (name == "--seconds") {
            ok = parse_number(value, options.seconds) && options.seconds > 0;
        }

        if (!ok) {
            return false;
        }
    }
    return true;
}

// ---- Preparing the stream ----------------------------------------------------

// A stream of commands already encoded as the bytes that go on the wire.
struct WireStream {
    std::vector<std::uint8_t> bytes;
    std::vector<std::size_t> start;  // start[i] is where command i begins; one extra at the end
};

WireStream encode_all(const std::vector<Command>& commands) {
    WireStream stream;
    stream.start.reserve(commands.size() + 1);
    for (const Command& command : commands) {
        const ome::wire::Request request{command.type,
                                         static_cast<std::uint32_t>(command.id),
                                         command.side,
                                         command.order_type,
                                         static_cast<std::int32_t>(command.price),
                                         static_cast<std::uint32_t>(command.quantity)};
        std::uint8_t bytes[ome::wire::kMaxMessageSize];
        const std::size_t size = ome::wire::encode(request, bytes);
        stream.start.push_back(stream.bytes.size());
        stream.bytes.insert(stream.bytes.end(), bytes, bytes + size);
    }
    stream.start.push_back(stream.bytes.size());
    return stream;
}

// What the gateway must send back, found by calling the order book directly.
struct Reference {
    std::uint64_t prefill_events = 0;
    std::vector<std::uint32_t> events_for;  // events_for[i]: how many events command i causes
    std::vector<std::uint64_t>
        checksum_after;  // checksum of all events up to and including command i
};

Reference run_reference(const Workload& workload) {
    Reference reference;
    OrderBook book;
    OrderBook::Events events;

    for (const Command& command : workload.prefill) {
        events.clear();
        ome::apply(book, command, events);
        reference.prefill_events += events.size();
    }

    Checksum checksum;
    reference.events_for.reserve(workload.commands.size());
    reference.checksum_after.reserve(workload.commands.size());
    for (const Command& command : workload.commands) {
        events.clear();
        ome::apply(book, command, events);
        for (const Event& event : events) {
            checksum.add(event);
        }
        reference.events_for.push_back(static_cast<std::uint32_t>(events.size()));
        reference.checksum_after.push_back(checksum.value());
    }
    return reference;
}

Event to_event(const ome::wire::Reply& reply) {
    return Event{reply.type,       reply.reason, reply.side,    reply.order_id,
                 reply.resting_id, reply.price,  reply.quantity};
}

// ---- One run ---------------------------------------------------------------------

std::uint64_t nanoseconds_between(Clock::time_point from, Clock::time_point to) {
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(to - from).count();
    return ns > 0 ? static_cast<std::uint64_t>(ns) : 0;
}

struct RunResult {
    bool completed = false;              // false if the connection failed part-way
    double seconds = 0;                  // first byte sent to last reply received
    std::uint64_t checksum = 0;          // of the replies received
    std::vector<Nanoseconds> latencies;  // one per command, if the run was paced
};

// Sends the first `count` measured commands through a fresh gateway.
// `rate` is commands per second; 0 means send as fast as possible.
// `busy_poll` makes the gateway's I/O thread spin instead of sleeping when idle.
RunResult run_once(const WireStream& prefill, const WireStream& measured,
                   const Reference& reference, std::size_t count, std::uint64_t rate,
                   bool busy_poll) {
    RunResult result;
    const bool paced = rate > 0;
    if (paced) {
        result.latencies.reserve(count);
    }

    // The benchmark client reads as fast as it can, but give it plenty of
    // slack so a momentary stall is not mistaken for a stuck client.
    ome::GatewayOptions options;
    options.max_client_backlog = std::size_t{1} << 30;
    options.busy_poll = busy_poll;
    ome::Gateway gateway(0, options);
    gateway.start();
    ome::TcpClient client(gateway.port());

    // Fill the book first; none of this is timed.
    ome::wire::Reply reply{};
    if (!client.send_bytes(prefill.bytes.data(), prefill.bytes.size())) {
        return result;
    }
    for (std::uint64_t i = 0; i < reference.prefill_events; ++i) {
        if (!client.receive(reply, 30'000)) {
            return result;
        }
    }

    const Clock::time_point start = Clock::now();
    const std::uint64_t gap = paced ? 1'000'000'000 / rate : 0;  // nanoseconds between commands

    // ---- Sender thread ----------------------------------------------------
    bool sent_everything = false;
    std::thread sender([&] {
        if (!paced) {
            // One call: the operating system feeds the bytes to the server as
            // fast as it will take them.
            sent_everything = client.send_bytes(measured.bytes.data(), measured.start[count]);
            return;
        }
        for (std::size_t i = 0; i < count; ++i) {
            const std::uint64_t due = static_cast<std::uint64_t>(i) * gap;
            while (nanoseconds_between(start, Clock::now()) < due) {
                ome::cpu_pause();  // wait for this command's turn
            }
            const std::size_t size = measured.start[i + 1] - measured.start[i];
            if (!client.send_bytes(measured.bytes.data() + measured.start[i], size)) {
                return;
            }
        }
        sent_everything = true;
    });

    // ---- Receiver (this thread) -------------------------------------------
    // The reference says how many replies each command produces, which is how
    // a reply is matched to the command that caused it.
    Checksum checksum;
    bool received_everything = true;
    for (std::size_t i = 0; i < count && received_everything; ++i) {
        for (std::uint32_t k = 0; k < reference.events_for[i]; ++k) {
            if (!client.receive(reply, 30'000)) {
                received_everything = false;
                break;
            }
            checksum.add(to_event(reply));
            if (paced && k == 0) {
                const std::uint64_t due = static_cast<std::uint64_t>(i) * gap;
                const std::uint64_t now = nanoseconds_between(start, Clock::now());
                const std::uint64_t waited = now > due ? now - due : 0;
                const std::uint64_t cap = std::numeric_limits<Nanoseconds>::max();
                result.latencies.push_back(static_cast<Nanoseconds>(std::min(waited, cap)));
            }
        }
    }
    const Clock::time_point finish = Clock::now();

    sender.join();
    gateway.stop();

    result.completed = sent_everything && received_everything;
    result.seconds = std::chrono::duration<double>(finish - start).count();
    result.checksum = checksum.value();
    return result;
}

// ---- Printing ------------------------------------------------------------------

std::string with_commas(std::uint64_t value) {
    std::string digits = std::to_string(value);
    for (std::size_t i = digits.size(); i > 3; i -= 3) {
        digits.insert(i - 3, ",");
    }
    return digits;
}

Nanoseconds percentile(const std::vector<Nanoseconds>& sorted, double percent) {
    if (sorted.empty()) {
        return 0;
    }
    const double rank = std::ceil(percent / 100.0 * static_cast<double>(sorted.size()));
    const std::size_t index = static_cast<std::size_t>(std::max(rank, 1.0)) - 1;
    return sorted[std::min(index, sorted.size() - 1)];
}

const char* compiler_name() {
#if defined(__clang__)
    return "Clang " __clang_version__;
#elif defined(__GNUC__)
    return "GCC " __VERSION__;
#else
    return "unknown compiler";
#endif
}

void print_latency_row(const char* name, std::vector<Nanoseconds> latencies) {
    std::sort(latencies.begin(), latencies.end());
    std::printf("  %-22s %10s %10s %10s %10s %12s\n", name,
                with_commas(percentile(latencies, 50)).c_str(),
                with_commas(percentile(latencies, 90)).c_str(),
                with_commas(percentile(latencies, 99)).c_str(),
                with_commas(percentile(latencies, 99.9)).c_str(),
                with_commas(latencies.empty() ? 0 : latencies.back()).c_str());
}

bool is_optimised_build() {
#if defined(__OPTIMIZE__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
    return true;
#else
    return false;
#endif
}

}  // namespace

int main(int argc, char** argv) {
    Options options;
    options.workload.commands = 1'000'000;
    if (!parse_options(argc, argv, options)) {
        print_usage();
        return 2;
    }

    std::printf(
        "Network benchmark: client -> TCP -> gateway -> matching engine -> TCP -> client\n");
    std::printf("  compiler      %s\n", compiler_name());
    std::printf("  processors    %u available to this program\n",
                std::thread::hardware_concurrency());
    if (!is_optimised_build()) {
        std::printf(
            "  WARNING       this is not an optimised build, so the timings below are not\n"
            "                meaningful. Configure with -DCMAKE_BUILD_TYPE=Release.\n");
    }

    const Workload workload = ome::bench::generate_workload(options.workload);
    const Reference reference = run_reference(workload);
    const WireStream prefill = encode_all(workload.prefill);
    const WireStream measured = encode_all(workload.commands);
    const std::size_t all = workload.commands.size();

    std::uint64_t total_events = 0;
    for (const std::uint32_t events : reference.events_for) {
        total_events += events;
    }

    std::printf("\nWorkload (seed %llu)\n", static_cast<unsigned long long>(options.workload.seed));
    std::printf("  commands      %s measured, after %s to pre-fill the book\n",
                with_commas(all).c_str(), with_commas(workload.prefill.size()).c_str());
    std::printf("  on the wire   %s bytes of commands, %s bytes of replies\n",
                with_commas(measured.bytes.size()).c_str(),
                with_commas(total_events * ome::wire::kEventSize).c_str());
    std::printf("  checksum      %016llx (single thread, no network)\n",
                static_cast<unsigned long long>(reference.checksum_after[all - 1]));

    bool all_match = true;
    bool all_completed = true;

    // ---- Throughput -------------------------------------------------------
    std::vector<double> rates;
    for (int run = 0; run < options.runs; ++run) {
        const RunResult result = run_once(prefill, measured, reference, all, 0, false);
        all_completed = all_completed && result.completed;
        all_match = all_match && result.checksum == reference.checksum_after[all - 1];
        rates.push_back(static_cast<double>(all) / result.seconds);
    }
    std::sort(rates.begin(), rates.end());

    std::printf("\nThroughput over TCP, in commands/second (%d %s)\n", options.runs,
                options.runs == 1 ? "run" : "runs");
    std::printf("  median        %s\n",
                with_commas(static_cast<std::uint64_t>(rates[rates.size() / 2])).c_str());
    std::printf("  best          %s\n",
                with_commas(static_cast<std::uint64_t>(rates.back())).c_str());
    std::printf("  worst         %s\n",
                with_commas(static_cast<std::uint64_t>(rates.front())).c_str());

    // ---- Latency ----------------------------------------------------------
    // Measured twice: with the gateway's I/O thread sleeping when idle (the
    // default), and with it spinning so that it never has to be woken up.
    const std::size_t paced_count =
        static_cast<std::size_t>(std::min<std::uint64_t>(all, options.rate * options.seconds));
    RunResult sleeping = run_once(prefill, measured, reference, paced_count, options.rate, false);
    RunResult spinning = run_once(prefill, measured, reference, paced_count, options.rate, true);
    for (const RunResult* run : {&sleeping, &spinning}) {
        all_completed = all_completed && run->completed;
        all_match = all_match && run->checksum == reference.checksum_after[paced_count - 1];
    }

    std::printf("\nRound-trip latency at %s commands/second, in nanoseconds\n",
                with_commas(options.rate).c_str());
    std::printf(
        "  (%s commands, each timed from when it was due to be sent until its first\n"
        "  reply arrived)\n",
        with_commas(paced_count).c_str());
    std::printf("  %-22s %10s %10s %10s %10s %12s\n", "gateway when idle", "p50", "p90", "p99",
                "p99.9", "max");
    print_latency_row("sleeps until needed", sleeping.latencies);
    print_latency_row("keeps polling", spinning.latencies);

    const double scheduled_seconds =
        static_cast<double>(paced_count) / static_cast<double>(options.rate);
    if (sleeping.seconds > 1.05 * scheduled_seconds + 0.05 ||
        spinning.seconds > 1.05 * scheduled_seconds + 0.05) {
        std::printf(
            "  NOTE          the connection could not keep up with this rate, so these\n"
            "                latencies include a growing backlog. Try a lower --rate.\n");
    }

    std::printf("\nCorrectness\n");
    if (!all_completed) {
        std::printf("  ERROR: a connection failed before the run finished\n");
        return 1;
    }
    if (!all_match) {
        std::printf("  ERROR: at least one run's replies differed from the reference\n");
        return 1;
    }
    std::printf(
        "  every run's replies were exactly the events of the single-threaded book,\n"
        "  in the same order\n");
    return 0;
}
