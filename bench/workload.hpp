#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ome/replay.hpp"

// Generates streams of order commands for benchmarking.
//
// A benchmark is only as meaningful as its input, so the stream is shaped
// like real market activity rather than uniform random noise:
//
//   - There is a "fair value" that drifts up and down over time. Traders
//     quote around it, and the prices in the book follow it.
//   - Most orders are passive: buyers bid below the fair value, sellers ask
//     above it, and the orders wait in the book.
//   - Most of those are later cancelled, not traded. That is how real order
//     flow behaves, and it makes cancel speed matter as much as match speed.
//   - A minority are aggressive (immediate-or-cancel and market orders).
//     They trade against the waiting orders and push the book towards the
//     fair value, so price levels are emptied and created continuously.
//   - The number of waiting orders hovers around a chosen depth. When the
//     book gets deeper, cancels become more likely, and the reverse.
//
// The same seed always produces exactly the same stream, on any machine and
// any compiler, so results are comparable from one run to the next.

namespace ome::bench {

struct WorkloadConfig {
    std::size_t commands = 2'000'000;   // commands in the measured stream
    std::size_t target_depth = 10'000;  // waiting orders the book hovers around
    std::uint64_t seed = 42;
};

struct Workload {
    // Passive orders that build the book up to the target depth. Applied
    // before measurement starts, so timing begins on a realistically full
    // book instead of an empty one.
    std::vector<Command> prefill;

    // The stream that is measured.
    std::vector<Command> commands;
};

Workload generate_workload(const WorkloadConfig& config);

}  // namespace ome::bench
