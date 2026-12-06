// ome_bench: measures how fast the order book processes a realistic stream
// of commands.
//
// It reports two things, measured separately because measuring one disturbs
// the other:
//
//   Throughput  How many commands per second, timing the whole stream with a
//               single start and stop. Repeated several times.
//
//   Latency     How long each individual command takes, timing every command
//               on its own. Reported as percentiles: p50 is the typical
//               command, p99 is the slowest 1 in 100, p99.9 the slowest 1 in
//               1000. Reading the clock twice per command adds a small fixed
//               cost, which is measured and printed.
//
// Usage: ome_bench [--commands N] [--depth N] [--seed N] [--runs N]

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "ome/order_book.hpp"
#include "ome/replay.hpp"
#include "workload.hpp"

namespace {

using ome::Command;
using ome::CommandType;
using ome::Event;
using ome::EventType;
using ome::OrderBook;
using ome::OrderType;
using ome::bench::Workload;
using ome::bench::WorkloadConfig;

using Clock = std::chrono::steady_clock;

// ---- Command-line options --------------------------------------------------

struct Options {
    WorkloadConfig workload;
    int runs = 5;
};

void print_usage() {
    std::puts(
        "usage: ome_bench [--commands N] [--depth N] [--seed N] [--runs N]\n"
        "  --commands N   commands in the measured stream (default 2000000)\n"
        "  --depth N      waiting orders the book hovers around (default 10000)\n"
        "  --seed N       random seed; same seed, same stream (default 42)\n"
        "  --runs N       throughput runs (default 5)");
}

template <typename T>
bool parse_number(const char* text, T& value) {
    const char* end = text + std::strlen(text);
    const auto result = std::from_chars(text, end, value);
    return result.ec == std::errc() && result.ptr == end;
}

// Returns false if the arguments are invalid or --help was requested.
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
        }

        if (!ok) {
            return false;
        }
    }
    return true;
}

// ---- Describing the workload -----------------------------------------------

enum Kind : std::size_t { kLimit, kIoc, kMarket, kCancel, kModify, kKinds };

const std::array<const char*, kKinds> kKindNames = {"new limit", "new IOC", "new market", "cancel",
                                                    "modify"};

Kind kind_of(const Command& command) {
    switch (command.type) {
        case CommandType::Cancel:
            return kCancel;
        case CommandType::Modify:
            return kModify;
        case CommandType::New:
            break;
    }
    switch (command.order_type) {
        case OrderType::ImmediateOrCancel:
            return kIoc;
        case OrderType::Market:
            return kMarket;
        case OrderType::Limit:
            break;
    }
    return kLimit;
}

// Applies the prefill so a run starts from a realistically full book.
void prefill(OrderBook& book, const Workload& workload, OrderBook::Events& events) {
    for (const Command& command : workload.prefill) {
        events.clear();
        ome::apply(book, command, events);
    }
}

struct Summary {
    std::array<std::uint64_t, kKinds> commands{};
    std::uint64_t trades = 0;
    std::uint64_t rejects = 0;
    std::uint64_t events = 0;
    std::size_t start_depth = 0;
    std::size_t min_depth = 0;
    std::size_t max_depth = 0;
    std::size_t end_depth = 0;
    ome::Price lowest_trade = 0;
    ome::Price highest_trade = 0;
    std::uint64_t checksum = 14695981039346656037ULL;  // FNV-1a starting value
};

void mix(std::uint64_t& checksum, std::uint64_t value) {
    checksum ^= value;
    checksum *= 1099511628211ULL;  // FNV-1a prime
}

// One untimed pass that counts what the stream contains and folds every
// event into a checksum. Two builds that print the same checksum produced
// exactly the same events, which is how an optimised book is shown to behave
// identically to the original.
Summary summarise(const Workload& workload) {
    Summary summary;
    OrderBook book;
    OrderBook::Events events;
    prefill(book, workload, events);

    summary.start_depth = summary.min_depth = summary.max_depth = book.order_count();

    for (const Command& command : workload.commands) {
        events.clear();
        ome::apply(book, command, events);

        ++summary.commands[kind_of(command)];
        summary.events += events.size();
        for (const Event& event : events) {
            if (event.type == EventType::Trade) {
                const bool first = (summary.trades == 0);
                summary.lowest_trade =
                    first ? event.price : std::min(summary.lowest_trade, event.price);
                summary.highest_trade =
                    first ? event.price : std::max(summary.highest_trade, event.price);
                ++summary.trades;
            }
            summary.rejects += (event.type == EventType::Rejected) ? 1u : 0u;
            mix(summary.checksum, static_cast<std::uint64_t>(event.type));
            mix(summary.checksum, static_cast<std::uint64_t>(event.reason));
            mix(summary.checksum, event.order_id);
            mix(summary.checksum, event.resting_id);
            mix(summary.checksum, static_cast<std::uint64_t>(event.price));
            mix(summary.checksum, event.quantity);
        }
        summary.min_depth = std::min(summary.min_depth, book.order_count());
        summary.max_depth = std::max(summary.max_depth, book.order_count());
    }
    summary.end_depth = book.order_count();
    return summary;
}

// ---- Measuring ---------------------------------------------------------------

double seconds_between(Clock::time_point start, Clock::time_point stop) {
    return std::chrono::duration<double>(stop - start).count();
}

// Times the whole measured stream with one start and one stop.
// Returns commands per second. `events_seen` receives the number of events
// produced, which also stops the compiler from optimising the work away.
double measure_throughput(const Workload& workload, std::uint64_t& events_seen) {
    OrderBook book;
    OrderBook::Events events;
    events.reserve(256);
    prefill(book, workload, events);

    std::uint64_t total_events = 0;
    const Clock::time_point start = Clock::now();
    for (const Command& command : workload.commands) {
        events.clear();
        ome::apply(book, command, events);
        total_events += events.size();
    }
    const Clock::time_point stop = Clock::now();

    events_seen = total_events;
    return static_cast<double>(workload.commands.size()) / seconds_between(start, stop);
}

using Nanoseconds = std::uint32_t;  // up to about 4.2 seconds; plenty for one command

Nanoseconds elapsed_ns(Clock::time_point start, Clock::time_point stop) {
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(stop - start).count();
    const auto cap = static_cast<long long>(std::numeric_limits<Nanoseconds>::max());
    return static_cast<Nanoseconds>(std::clamp<long long>(ns, 0, cap));
}

// Times every command individually. Returns one list of timings per kind.
std::array<std::vector<Nanoseconds>, kKinds> measure_latency(const Workload& workload) {
    std::array<std::vector<Nanoseconds>, kKinds> timings;
    for (std::vector<Nanoseconds>& list : timings) {
        list.reserve(workload.commands.size() / 2);
    }

    OrderBook book;
    OrderBook::Events events;
    events.reserve(256);
    prefill(book, workload, events);

    for (const Command& command : workload.commands) {
        events.clear();
        const Clock::time_point start = Clock::now();
        ome::apply(book, command, events);
        const Clock::time_point stop = Clock::now();
        timings[kind_of(command)].push_back(elapsed_ns(start, stop));
    }
    return timings;
}

// The cost of reading the clock twice with nothing in between. Every latency
// figure includes roughly this much that is not the order book's doing.
Nanoseconds measure_timer_overhead() {
    std::vector<Nanoseconds> samples;
    samples.reserve(200'000);
    for (int i = 0; i < 200'000; ++i) {
        const Clock::time_point start = Clock::now();
        const Clock::time_point stop = Clock::now();
        samples.push_back(elapsed_ns(start, stop));
    }
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];  // the median
}

// The value below which `percent` of the sorted timings fall (nearest rank).
Nanoseconds percentile(const std::vector<Nanoseconds>& sorted, double percent) {
    if (sorted.empty()) {
        return 0;
    }
    const double rank = std::ceil(percent / 100.0 * static_cast<double>(sorted.size()));
    const std::size_t index = static_cast<std::size_t>(std::max(rank, 1.0)) - 1;
    return sorted[std::min(index, sorted.size() - 1)];
}

// ---- Printing ------------------------------------------------------------------

// 1234567 -> "1,234,567"
std::string with_commas(std::uint64_t value) {
    std::string digits = std::to_string(value);
    for (std::size_t i = digits.size(); i > 3; i -= 3) {
        digits.insert(i - 3, ",");
    }
    return digits;
}

const char* compiler_name() {
#if defined(__clang__)
    return "Clang " __clang_version__;
#elif defined(__GNUC__)
    return "GCC " __VERSION__;
#elif defined(_MSC_VER)
    return "MSVC";
#else
    return "unknown compiler";
#endif
}

bool is_optimised_build() {
#if defined(__OPTIMIZE__) || (defined(_MSC_VER) && defined(NDEBUG))
    return true;
#else
    return false;
#endif
}

bool has_sanitizers() {
#if defined(__SANITIZE_ADDRESS__)
    return true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
    return true;
#else
    return false;
#endif
#else
    return false;
#endif
}

void print_latency_row(const char* name, std::vector<Nanoseconds>& timings) {
    std::sort(timings.begin(), timings.end());
    std::printf("  %-12s %10s %8u %8u %8u %8u %10u\n", name, with_commas(timings.size()).c_str(),
                percentile(timings, 50), percentile(timings, 90), percentile(timings, 99),
                percentile(timings, 99.9), timings.empty() ? 0u : timings.back());
}

}  // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parse_options(argc, argv, options)) {
        print_usage();
        return 2;
    }

    std::printf("Order matching engine benchmark\n");
    std::printf("  compiler      %s\n", compiler_name());
    if (!is_optimised_build() || has_sanitizers()) {
        std::printf(
            "  WARNING       this is not an optimised build, so the timings below are not\n"
            "                meaningful. Configure with -DCMAKE_BUILD_TYPE=Release.\n");
    }

    // ---- Generate ---------------------------------------------------------
    const Workload workload = ome::bench::generate_workload(options.workload);
    const Summary summary = summarise(workload);
    const double total = static_cast<double>(workload.commands.size());

    std::printf("\nWorkload (seed %llu)\n", static_cast<unsigned long long>(options.workload.seed));
    std::printf("  commands      %s measured, after %s to pre-fill the book\n",
                with_commas(workload.commands.size()).c_str(),
                with_commas(workload.prefill.size()).c_str());
    for (std::size_t kind = 0; kind < kKinds; ++kind) {
        std::printf("    %-11s %5.1f%%\n", kKindNames[kind],
                    100.0 * static_cast<double>(summary.commands[kind]) / total);
    }
    std::printf("  book depth    %s orders at start, between %s and %s during the run\n",
                with_commas(summary.start_depth).c_str(), with_commas(summary.min_depth).c_str(),
                with_commas(summary.max_depth).c_str());
    std::printf("  trade prices  between %lld and %lld ticks\n",
                static_cast<long long>(summary.lowest_trade),
                static_cast<long long>(summary.highest_trade));
    std::printf("  outcome       %s trades, %s rejects, %s events in total\n",
                with_commas(summary.trades).c_str(), with_commas(summary.rejects).c_str(),
                with_commas(summary.events).c_str());
    std::printf("  checksum      %016llx\n", static_cast<unsigned long long>(summary.checksum));

    // ---- Throughput -------------------------------------------------------
    std::vector<double> rates;
    for (int run = 0; run < options.runs; ++run) {
        std::uint64_t events_seen = 0;
        rates.push_back(measure_throughput(workload, events_seen));
        if (events_seen != summary.events) {
            std::printf("ERROR: run %d produced a different number of events\n", run + 1);
            return 1;
        }
    }
    std::sort(rates.begin(), rates.end());

    std::printf("\nThroughput (%d %s of the whole stream)\n", options.runs,
                options.runs == 1 ? "run" : "runs");
    std::printf("  median        %s commands/second\n",
                with_commas(static_cast<std::uint64_t>(rates[rates.size() / 2])).c_str());
    std::printf("  best          %s commands/second\n",
                with_commas(static_cast<std::uint64_t>(rates.back())).c_str());
    std::printf("  worst         %s commands/second\n",
                with_commas(static_cast<std::uint64_t>(rates.front())).c_str());

    // ---- Latency ----------------------------------------------------------
    const Nanoseconds overhead = measure_timer_overhead();
    std::array<std::vector<Nanoseconds>, kKinds> timings = measure_latency(workload);

    std::vector<Nanoseconds> all;
    all.reserve(workload.commands.size());
    for (const std::vector<Nanoseconds>& list : timings) {
        all.insert(all.end(), list.begin(), list.end());
    }

    std::printf("\nLatency per command, in nanoseconds\n");
    std::printf("  (each figure includes about %u ns for reading the clock)\n", overhead);
    std::printf("  %-12s %10s %8s %8s %8s %8s %10s\n", "", "count", "p50", "p90", "p99", "p99.9",
                "max");
    print_latency_row("all", all);
    for (std::size_t kind = 0; kind < kKinds; ++kind) {
        print_latency_row(kKindNames[kind], timings[kind]);
    }
    return 0;
}
