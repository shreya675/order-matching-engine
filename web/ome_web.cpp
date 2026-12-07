#include "ome_web.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <type_traits>
#include <vector>

#include "checksum.hpp"
#include "flow_simulator.hpp"
#include "ome/order_book.hpp"
#include "ome/replay.hpp"
#include "ome/types.hpp"
#include "workload.hpp"

namespace {

using ome::DepthLevel;
using ome::Event;
using ome::OrderBook;
using ome::OrderId;
using ome::Price;
using ome::Side;

// The demo book accepts Rs 90.00 to Rs 110.00.
constexpr Price kMinPrice = 9'000;
constexpr Price kMaxPrice = 11'000;

constexpr int kMaxSimulationSteps = 10'000;
constexpr int kMaxDepthLevels = 200;
constexpr int kMaxBenchCommands = 5'000'000;

struct Session {
    explicit Session(std::uint64_t seed) : simulator(seed) {}

    OrderBook book{kMinPrice, kMaxPrice};
    ome::web::FlowSimulator simulator;
    OrderBook::Events events;  // events of the most recent call
    OrderId next_order_id = 1;
    std::vector<DepthLevel> depth[2];  // last snapshot: [0] bids, [1] asks
};

std::unique_ptr<Session>& session_holder() {
    static std::unique_ptr<Session> holder;
    return holder;
}

// Created on first use, so nothing depends on static initialisation order.
Session& session() {
    std::unique_ptr<Session>& holder = session_holder();
    if (!holder) {
        holder = std::make_unique<Session>(1);
    }
    return *holder;
}

struct Bench {
    ome::bench::Workload workload;
    bool prepared = false;
    std::uint64_t checksum = 0;
};

Bench& bench() {
    static Bench current;
    return current;
}

// Results cross to JavaScript as 32-bit ints; saturate instead of wrapping.
template <typename T>
int to_int(T value) {
    constexpr auto limit = static_cast<std::uint64_t>(std::numeric_limits<int>::max());
    if constexpr (std::is_signed_v<T>) {
        if (value < 0) {
            return 0;
        }
    }
    return static_cast<std::uint64_t>(value) > limit ? std::numeric_limits<int>::max()
                                                     : static_cast<int>(value);
}

// These values are part of the JavaScript interface.
static_assert(static_cast<int>(ome::OrderType::Limit) == 0);
static_assert(static_cast<int>(ome::OrderType::ImmediateOrCancel) == 1);
static_assert(static_cast<int>(ome::OrderType::Market) == 2);
static_assert(static_cast<int>(Side::Buy) == 0 && static_cast<int>(Side::Sell) == 1);
static_assert(static_cast<int>(ome::EventType::Accepted) == 0);
static_assert(static_cast<int>(ome::EventType::Rejected) == 1);
static_assert(static_cast<int>(ome::EventType::Trade) == 2);
static_assert(static_cast<int>(ome::EventType::Cancelled) == 3);
static_assert(static_cast<int>(ome::EventType::Modified) == 4);
static_assert(static_cast<int>(ome::RejectReason::ZeroQuantity) == 1);
static_assert(static_cast<int>(ome::RejectReason::InvalidPrice) == 2);
static_assert(static_cast<int>(ome::RejectReason::DuplicateId) == 3);
static_assert(static_cast<int>(ome::RejectReason::UnknownOrder) == 4);

bool valid_side(int side) { return side == 0 || side == 1; }

const Event* event_at(int index) {
    const OrderBook::Events& events = session().events;
    if (index < 0 || static_cast<std::size_t>(index) >= events.size()) {
        return nullptr;
    }
    return &events[static_cast<std::size_t>(index)];
}

const DepthLevel* level_at(int side, int level) {
    if (!valid_side(side)) {
        return nullptr;
    }
    const std::vector<DepthLevel>& levels = session().depth[static_cast<std::size_t>(side)];
    if (level < 0 || static_cast<std::size_t>(level) >= levels.size()) {
        return nullptr;
    }
    return &levels[static_cast<std::size_t>(level)];
}

// Negative input becomes 0, which the engine rejects.
std::uint64_t not_negative(int value) { return value > 0 ? static_cast<std::uint64_t>(value) : 0; }

}  // namespace

extern "C" {

// ---- Live book ---------------------------------------------------------------

OME_WEB_EXPORT int ome_reset(int seed) {
    session_holder() = std::make_unique<Session>(not_negative(seed));
    return 0;
}

OME_WEB_EXPORT int ome_min_price(void) { return to_int(kMinPrice); }
OME_WEB_EXPORT int ome_max_price(void) { return to_int(kMaxPrice); }

OME_WEB_EXPORT int ome_submit(int side, int type, int price, int quantity) {
    if (!valid_side(side) || type < 0 || type > 2) {
        return -1;
    }
    Session& current = session();
    current.events.clear();

    const OrderId id = current.next_order_id++;
    current.book.submit(
        ome::NewOrder{id, side == 0 ? Side::Buy : Side::Sell, static_cast<ome::OrderType>(type),
                      static_cast<Price>(not_negative(price)), not_negative(quantity)},
        current.events);
    return to_int(id);
}

OME_WEB_EXPORT int ome_cancel(int id) {
    Session& current = session();
    current.events.clear();
    return current.book.cancel(not_negative(id), current.events) ? 1 : 0;
}

OME_WEB_EXPORT int ome_modify(int id, int price, int quantity) {
    Session& current = session();
    current.events.clear();
    return current.book.modify(not_negative(id), static_cast<Price>(not_negative(price)),
                               not_negative(quantity), current.events)
               ? 1
               : 0;
}

OME_WEB_EXPORT int ome_simulate(int steps) {
    Session& current = session();
    current.events.clear();
    for (int i = 0; i < std::clamp(steps, 0, kMaxSimulationSteps); ++i) {
        current.simulator.step(current.book, current.events);
    }
    return to_int(current.events.size());
}

// ---- Events ------------------------------------------------------------------

OME_WEB_EXPORT int ome_event_count(void) { return to_int(session().events.size()); }

OME_WEB_EXPORT int ome_event_type(int index) {
    const Event* event = event_at(index);
    return event ? static_cast<int>(event->type) : -1;
}

OME_WEB_EXPORT int ome_event_reason(int index) {
    const Event* event = event_at(index);
    return event ? static_cast<int>(event->reason) : -1;
}

OME_WEB_EXPORT int ome_event_side(int index) {
    const Event* event = event_at(index);
    return event ? static_cast<int>(event->side) : -1;
}

OME_WEB_EXPORT int ome_event_order_id(int index) {
    const Event* event = event_at(index);
    return event ? to_int(event->order_id) : -1;
}

OME_WEB_EXPORT int ome_event_resting_id(int index) {
    const Event* event = event_at(index);
    return event ? to_int(event->resting_id) : -1;
}

OME_WEB_EXPORT int ome_event_price(int index) {
    const Event* event = event_at(index);
    return event ? to_int(event->price) : -1;
}

OME_WEB_EXPORT int ome_event_quantity(int index) {
    const Event* event = event_at(index);
    return event ? to_int(event->quantity) : -1;
}

// ---- Book state --------------------------------------------------------------

OME_WEB_EXPORT int ome_best_bid(void) { return to_int(session().book.best_bid().value_or(0)); }
OME_WEB_EXPORT int ome_best_ask(void) { return to_int(session().book.best_ask().value_or(0)); }
OME_WEB_EXPORT int ome_order_count(void) { return to_int(session().book.order_count()); }
OME_WEB_EXPORT int ome_open_quantity(int id) {
    return to_int(session().book.open_quantity(not_negative(id)));
}
OME_WEB_EXPORT int ome_fair_value(void) { return to_int(session().simulator.fair_value()); }

OME_WEB_EXPORT int ome_depth_refresh(int max_levels) {
    Session& current = session();
    const auto levels = static_cast<std::size_t>(std::clamp(max_levels, 0, kMaxDepthLevels));
    current.depth[0] = current.book.depth(Side::Buy, levels);
    current.depth[1] = current.book.depth(Side::Sell, levels);
    return to_int(current.depth[0].size() + current.depth[1].size());
}

OME_WEB_EXPORT int ome_depth_levels(int side) {
    return valid_side(side) ? to_int(session().depth[static_cast<std::size_t>(side)].size()) : -1;
}

OME_WEB_EXPORT int ome_depth_price(int side, int level) {
    const DepthLevel* found = level_at(side, level);
    return found ? to_int(found->price) : -1;
}

OME_WEB_EXPORT int ome_depth_quantity(int side, int level) {
    const DepthLevel* found = level_at(side, level);
    return found ? to_int(found->quantity) : -1;
}

OME_WEB_EXPORT int ome_depth_orders(int side, int level) {
    const DepthLevel* found = level_at(side, level);
    return found ? to_int(found->orders) : -1;
}

// ---- Benchmark ---------------------------------------------------------------

OME_WEB_EXPORT int ome_bench_prepare(int commands) {
    Bench& current = bench();
    ome::bench::WorkloadConfig config;  // same defaults as ome_bench
    config.commands = static_cast<std::size_t>(std::clamp(commands, 1, kMaxBenchCommands));
    current.workload = ome::bench::generate_workload(config);
    current.prepared = true;
    current.checksum = 0;
    return to_int(current.workload.commands.size());
}

OME_WEB_EXPORT int ome_bench_run(void) {
    Bench& current = bench();
    if (!current.prepared) {
        return -1;
    }

    OrderBook book;
    OrderBook::Events events;
    for (const ome::Command& command : current.workload.prefill) {
        events.clear();
        ome::apply(book, command, events);
    }

    ome::bench::Checksum checksum;
    std::uint64_t trades = 0;
    for (const ome::Command& command : current.workload.commands) {
        events.clear();
        ome::apply(book, command, events);
        for (const Event& event : events) {
            checksum.add(event);
            trades += (event.type == ome::EventType::Trade) ? 1u : 0u;
        }
    }
    current.checksum = checksum.value();
    return to_int(trades);
}

// Returned as the bit pattern of a signed int; the page reads it back unsigned.
OME_WEB_EXPORT int ome_bench_checksum_high(void) {
    return static_cast<int>(static_cast<std::uint32_t>(bench().checksum >> 32));
}

OME_WEB_EXPORT int ome_bench_checksum_low(void) {
    return static_cast<int>(static_cast<std::uint32_t>(bench().checksum));
}

OME_WEB_EXPORT int ome_bench_release(void) {
    Bench& current = bench();
    current.workload = ome::bench::Workload{};
    current.prepared = false;
    return 0;
}

}  // extern "C"
