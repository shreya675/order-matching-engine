// ome_pipeline_bench: measures the three-thread pipeline
//
//     producer thread  ->  matching thread  ->  consumer thread
//
// once with the lock-free queue and once with the mutex queue, so the two can
// be compared. Nothing else differs between the two runs.
//
// It reports:
//
//   Throughput  Commands per second from the first command being sent to the
//               last event being received, with the producer sending as fast
//               as the pipeline accepts.
//
//   Latency     Time from when a command was due to be sent to when its
//               first event reached the consumer. For this the producer sends
//               at a steady rate below the pipeline's limit, as real order
//               flow would arrive. (Sending flat out would only measure how
//               long commands sit in a full queue.) Timing starts from when
//               each command was due, not when it was actually sent, so a
//               stall in the pipeline counts against every command it delays.
//
// Every run also checks that the events received match, in order, what the
// order book produces when called directly on a single thread.
//
// Usage: ome_pipeline_bench [--commands N] [--depth N] [--seed N] [--runs N]
//                           [--rate N] [--capacity N]

#include <algorithm>
#include <atomic>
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
#include "ome/mutex_queue.hpp"
#include "ome/order_book.hpp"
#include "ome/replay.hpp"
#include "ome/spsc_queue.hpp"
#include "workload.hpp"

namespace {

using ome::Command;
using ome::Event;
using ome::EventMessage;
using ome::MatchingEngine;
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
    std::uint64_t rate = 500'000;         // commands per second in the latency test
    std::size_t queue_capacity = 65'536;  // messages each queue can hold
};

void print_usage() {
    std::puts(
        "usage: ome_pipeline_bench [--commands N] [--depth N] [--seed N] [--runs N]\n"
        "                          [--rate N] [--capacity N]\n"
        "  --commands N   commands in the measured stream (default 2000000)\n"
        "  --depth N      waiting orders the book hovers around (default 10000)\n"
        "  --seed N       random seed; same seed, same stream (default 42)\n"
        "  --runs N       throughput runs per queue type (default 5)\n"
        "  --rate N       commands per second in the latency test (default 500000)\n"
        "  --capacity N   messages each queue can hold (default 65536)");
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
        } else if (name == "--capacity") {
            ok = parse_number(value, options.queue_capacity) && options.queue_capacity > 0;
        }

        if (!ok) {
            return false;
        }
    }
    return true;
}

// ---- The single-threaded reference -----------------------------------------

// What the pipeline must reproduce: how many events the stream generates and
// their checksum, found by calling the order book directly.
struct Reference {
    std::uint64_t prefill_events = 0;
    std::uint64_t events = 0;
    std::uint64_t checksum = 0;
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
    for (const Command& command : workload.commands) {
        events.clear();
        ome::apply(book, command, events);
        reference.events += events.size();
        for (const Event& event : events) {
            checksum.add(event);
        }
    }
    reference.checksum = checksum.value();
    return reference;
}

// ---- One run of the pipeline -----------------------------------------------

std::uint64_t nanoseconds_between(Clock::time_point from, Clock::time_point to) {
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(to - from).count();
    return ns > 0 ? static_cast<std::uint64_t>(ns) : 0;
}

struct RunResult {
    double seconds = 0;                  // first command sent to last event received
    std::uint64_t checksum = 0;          // of the events the consumer received
    std::vector<Nanoseconds> latencies;  // one per command, if the run was paced
};

// Runs the whole workload through a pipeline built on `Queue`.
// `rate` is commands per second; 0 means send as fast as possible.
template <template <typename> class Queue>
RunResult run_pipeline(const Workload& workload, const Reference& reference,
                       std::size_t queue_capacity, std::uint64_t rate) {
    RunResult result;
    const bool paced = rate > 0;
    if (paced) {
        result.latencies.reserve(workload.commands.size());
    }

    MatchingEngine<Queue> engine(queue_capacity);
    engine.start();

    std::atomic<bool> book_is_filled{false};
    Clock::time_point start;   // written by this thread before the consumer needs it
    Clock::time_point finish;  // written by the consumer, read after it is joined

    // ---- Consumer thread -------------------------------------------------
    std::thread consumer([&] {
        EventMessage message{};
        unsigned idle_spins = 0;

        // The events from pre-filling the book are not part of the measurement.
        for (std::uint64_t received = 0; received < reference.prefill_events;) {
            if (engine.try_receive(message)) {
                ++received;
                idle_spins = 0;
            } else {
                ome::wait_a_moment(idle_spins);
            }
        }
        book_is_filled.store(true, std::memory_order_release);

        Checksum checksum;
        std::uint64_t previous_tag = std::numeric_limits<std::uint64_t>::max();
        for (std::uint64_t received = 0; received < reference.events;) {
            if (!engine.try_receive(message)) {
                ome::wait_a_moment(idle_spins);
                continue;
            }
            idle_spins = 0;
            ++received;
            checksum.add(message.event);

            // In a paced run the tag is the time the command was due to be
            // sent. The first event carrying a new tag is that command's
            // first response.
            if (paced && message.tag != previous_tag) {
                previous_tag = message.tag;
                const std::uint64_t now = nanoseconds_between(start, Clock::now());
                const std::uint64_t waited = now > message.tag ? now - message.tag : 0;
                const std::uint64_t cap = std::numeric_limits<Nanoseconds>::max();
                result.latencies.push_back(static_cast<Nanoseconds>(std::min(waited, cap)));
            }
        }
        finish = Clock::now();
        result.checksum = checksum.value();
    });

    // ---- Producer (this thread) -------------------------------------------
    for (const Command& command : workload.prefill) {
        engine.submit(command);
    }
    while (!book_is_filled.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    start = Clock::now();
    if (!paced) {
        for (const Command& command : workload.commands) {
            engine.submit(command);
        }
    } else {
        const std::uint64_t gap = 1'000'000'000 / rate;  // nanoseconds between commands
        for (std::size_t i = 0; i < workload.commands.size(); ++i) {
            const std::uint64_t due = static_cast<std::uint64_t>(i) * gap;
            while (nanoseconds_between(start, Clock::now()) < due) {
                ome::cpu_pause();  // wait for this command's turn
            }
            engine.submit(workload.commands[i], due);
        }
    }
    engine.request_stop();

    consumer.join();
    engine.join();
    result.seconds = std::chrono::duration<double>(finish - start).count();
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

bool is_optimised_build() {
#if defined(__OPTIMIZE__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
    return true;
#else
    return false;
#endif
}

void print_throughput_row(const char* name, std::vector<double> rates) {
    std::sort(rates.begin(), rates.end());
    std::printf("  %-16s %14s %14s %14s\n", name,
                with_commas(static_cast<std::uint64_t>(rates[rates.size() / 2])).c_str(),
                with_commas(static_cast<std::uint64_t>(rates.back())).c_str(),
                with_commas(static_cast<std::uint64_t>(rates.front())).c_str());
}

void print_latency_row(const char* name, std::vector<Nanoseconds> latencies) {
    std::sort(latencies.begin(), latencies.end());
    std::printf("  %-16s %10s %10s %10s %10s %12s\n", name,
                with_commas(percentile(latencies, 50)).c_str(),
                with_commas(percentile(latencies, 90)).c_str(),
                with_commas(percentile(latencies, 99)).c_str(),
                with_commas(percentile(latencies, 99.9)).c_str(),
                with_commas(latencies.empty() ? 0 : latencies.back()).c_str());
}

}  // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parse_options(argc, argv, options)) {
        print_usage();
        return 2;
    }

    std::printf("Pipeline benchmark: producer thread -> matching thread -> consumer thread\n");
    std::printf("  compiler      %s\n", compiler_name());
    std::printf("  processors    %u available to this program\n",
                std::thread::hardware_concurrency());
    if (!is_optimised_build()) {
        std::printf(
            "  WARNING       this is not an optimised build, so the timings below are not\n"
            "                meaningful. Configure with -DCMAKE_BUILD_TYPE=Release.\n");
    }
    if (std::thread::hardware_concurrency() < 3) {
        std::printf(
            "  WARNING       the pipeline keeps three threads busy; with fewer than three\n"
            "                processors they take turns and the timings are not meaningful.\n");
    }

    const Workload workload = ome::bench::generate_workload(options.workload);
    const Reference reference = run_reference(workload);
    const double commands = static_cast<double>(workload.commands.size());

    std::printf("\nWorkload (seed %llu)\n", static_cast<unsigned long long>(options.workload.seed));
    std::printf("  commands      %s measured, after %s to pre-fill the book\n",
                with_commas(workload.commands.size()).c_str(),
                with_commas(workload.prefill.size()).c_str());
    std::printf("  events        %s\n", with_commas(reference.events).c_str());
    std::printf("  checksum      %016llx (single thread, no queues)\n",
                static_cast<unsigned long long>(reference.checksum));
    std::printf("  queues        %s messages each\n", with_commas(options.queue_capacity).c_str());

    bool all_match = true;

    // ---- Throughput -------------------------------------------------------
    // The two queue types take turns, so both see the same conditions.
    std::vector<double> lock_free_rates;
    std::vector<double> mutex_rates;
    for (int run = 0; run < options.runs; ++run) {
        const RunResult lock_free =
            run_pipeline<ome::SpscQueue>(workload, reference, options.queue_capacity, 0);
        const RunResult mutex =
            run_pipeline<ome::MutexQueue>(workload, reference, options.queue_capacity, 0);
        lock_free_rates.push_back(commands / lock_free.seconds);
        mutex_rates.push_back(commands / mutex.seconds);
        all_match = all_match && lock_free.checksum == reference.checksum &&
                    mutex.checksum == reference.checksum;
    }

    std::printf("\nThroughput, end to end, in commands/second (%d %s each)\n", options.runs,
                options.runs == 1 ? "run" : "runs");
    std::printf("  %-16s %14s %14s %14s\n", "", "median", "best", "worst");
    print_throughput_row("lock-free queue", lock_free_rates);
    print_throughput_row("mutex queue", mutex_rates);

    // ---- Latency ----------------------------------------------------------
    const RunResult lock_free_paced =
        run_pipeline<ome::SpscQueue>(workload, reference, options.queue_capacity, options.rate);
    const RunResult mutex_paced =
        run_pipeline<ome::MutexQueue>(workload, reference, options.queue_capacity, options.rate);
    all_match = all_match && lock_free_paced.checksum == reference.checksum &&
                mutex_paced.checksum == reference.checksum;

    std::printf("\nLatency, end to end, at %s commands/second, in nanoseconds\n",
                with_commas(options.rate).c_str());
    std::printf("  (from when a command was due to be sent until its first event arrived)\n");
    std::printf("  %-16s %10s %10s %10s %10s %12s\n", "", "p50", "p90", "p99", "p99.9", "max");
    print_latency_row("lock-free queue", lock_free_paced.latencies);
    print_latency_row("mutex queue", mutex_paced.latencies);

    // If sending took noticeably longer than the schedule allows, the
    // pipeline could not sustain the rate and a backlog built up.
    const double scheduled_seconds = commands / static_cast<double>(options.rate);
    if (lock_free_paced.seconds > 1.05 * scheduled_seconds ||
        mutex_paced.seconds > 1.05 * scheduled_seconds) {
        std::printf(
            "  NOTE          at least one pipeline could not keep up with this rate, so its\n"
            "                latencies include a growing backlog. Try a lower --rate.\n");
    }

    std::printf("\nCorrectness\n");
    if (all_match) {
        std::printf(
            "  every run delivered exactly the events of the single-threaded reference,\n"
            "  in the same order\n");
        return 0;
    }
    std::printf("  ERROR: at least one run delivered different events from the reference\n");
    return 1;
}
