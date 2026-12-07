#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ome/replay.hpp"

// Deterministic synthetic order flow for the benchmarks.
//
// A fair value drifts as a random walk. Most orders are passive limits quoted
// around it and most of those are later cancelled; a minority are aggressive
// (IOC and market) and trade. The cancel rate adapts so that the number of
// resting orders stays near `target_depth`. A given seed produces the same
// stream on every platform.

namespace ome::bench {

struct WorkloadConfig {
    std::size_t commands = 2'000'000;
    std::size_t target_depth = 10'000;  // resting orders to hover around
    std::uint64_t seed = 42;
};

struct Workload {
    // Passive orders that build the book to the target depth; not measured.
    std::vector<Command> prefill;

    std::vector<Command> commands;
};

Workload generate_workload(const WorkloadConfig& config);

}  // namespace ome::bench
