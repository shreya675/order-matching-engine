#pragma once

#include <cstdint>

#include "ome/types.hpp"

// A running fingerprint of a stream of events, shared by both benchmark
// programs so that they compute it in exactly the same way.
//
// Every event is folded into one 64-bit number (the FNV-1a hash). Two runs
// that end with the same number produced the same events in the same order.
// That is how a faster version of the book, or the book running behind
// queues on another thread, is shown to behave identically to the original.

namespace ome::bench {

class Checksum {
public:
    void add(const Event& event) {
        mix(static_cast<std::uint64_t>(event.type));
        mix(static_cast<std::uint64_t>(event.reason));
        mix(event.order_id);
        mix(event.resting_id);
        mix(static_cast<std::uint64_t>(event.price));
        mix(event.quantity);
    }

    std::uint64_t value() const { return value_; }

private:
    void mix(std::uint64_t field) {
        value_ ^= field;
        value_ *= 1099511628211ULL;  // FNV-1a prime
    }

    std::uint64_t value_ = 14695981039346656037ULL;  // FNV-1a starting value
};

}  // namespace ome::bench
