#pragma once

#include <cstdint>

#include "ome/types.hpp"

// FNV-1a hash over a stream of events. Two runs with equal checksums produced
// the same events in the same order.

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

    std::uint64_t value_ = 14695981039346656037ULL;  // FNV-1a offset basis
};

}  // namespace ome::bench
