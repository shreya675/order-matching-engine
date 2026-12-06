#include "workload.hpp"

#include <algorithm>
#include <random>
#include <unordered_map>

#include "ome/order_book.hpp"

namespace ome::bench {

namespace {

// Every generated price stays inside this band.
constexpr Price kMinPrice = 9'000;
constexpr Price kMaxPrice = 11'000;

// The fair value wanders inside a narrower band, leaving room on either side
// for orders placed far from the market.
constexpr Price kMinFairValue = 9'400;
constexpr Price kMaxFairValue = 10'600;

// What the generator remembers about an order it believes is still waiting.
struct LiveOrder {
    OrderId id;
    Side side;
    Price price;
};

// To issue realistic cancels and modifies, the generator has to know which
// orders are still waiting and where the market currently is. It finds out
// the honest way: it runs its own OrderBook while generating and watches what
// happens to each order.
class Generator {
public:
    explicit Generator(const WorkloadConfig& config)
        : rng_(config.seed), target_depth_(std::max<std::size_t>(config.target_depth, 1)) {}

    Workload run(std::size_t commands) {
        Workload workload;

        // Fill the book with passive orders until it reaches the target depth.
        workload.prefill.reserve(target_depth_);
        while (live_.size() < target_depth_) {
            workload.prefill.push_back(record(passive_limit()));
        }

        workload.commands.reserve(commands);
        for (std::size_t i = 0; i < commands; ++i) {
            workload.commands.push_back(record(next()));
        }
        return workload;
    }

private:
    // ---- Choosing the next command -----------------------------------------

    Command next() {
        drift();
        if (pick(1000) < cancels_per_thousand()) {
            return cancel();
        }

        const std::uint64_t roll = pick(100);
        if (roll < 8 && !live_.empty()) {
            return modify();
        }
        if (roll < 18) {
            return aggressive_ioc();
        }
        if (roll < 23) {
            return market();
        }
        return passive_limit();
    }

    // About 40% of commands are cancels when the book is at its target depth.
    // The rate rises when the book is deeper and falls when it is thinner,
    // which holds the depth steady without any hard limit.
    std::uint64_t cancels_per_thousand() const {
        if (live_.empty()) {
            return 0;
        }
        const std::uint64_t rate = 400 * live_.size() / target_depth_;
        return std::min<std::uint64_t>(rate, 800);
    }

    // The fair value is what the instrument is "really" worth at this moment.
    // It moves one tick up or down on about one command in a hundred. Traders
    // quote around it and aggressive traders push the book towards it, so the
    // prices in the book follow it with a short lag.
    void drift() {
        if (pick(100) != 0) {
            return;
        }
        fair_value_ += (pick(2) == 0) ? 1 : -1;
        fair_value_ = std::clamp(fair_value_, kMinFairValue, kMaxFairValue);
    }

    // ---- Building each kind of command -------------------------------------

    // A buy priced below the lowest seller, or a sell priced above the highest
    // buyer, so it waits in the book instead of trading.
    Command passive_limit() {
        const Side side = random_side();
        return Command{CommandType::New, next_id_++,          side,
                       OrderType::Limit, passive_price(side), 1 + pick(100)};
    }

    // Priced at or through the best price on the other side, so it trades
    // immediately, reaching up to three ticks into the book.
    Command aggressive_ioc() {
        const Side side = aggressive_side();
        const Price reach = static_cast<Price>(pick(4));
        const Price price = (side == Side::Buy) ? best_ask_ + reach : best_bid_ - reach;
        return Command{CommandType::New, next_id_++,  side, OrderType::ImmediateOrCancel,
                       in_band(price),   1 + pick(60)};
    }

    Command market() {
        return Command{CommandType::New,  next_id_++, aggressive_side(),
                       OrderType::Market, 0,          1 + pick(60)};
    }

    Command cancel() {
        // One cancel in a hundred targets an old ID that has probably already
        // traded or been cancelled, as happens when a cancel arrives too late.
        const bool stale = pick(100) == 0;
        const OrderId id = stale ? 1 + pick(next_id_ - 1) : random_live().id;
        return Command{CommandType::Cancel, id, Side::Buy, OrderType::Limit, 0, 0};
    }

    // Half of modifies only change the quantity at the same price. The other
    // half move the order to a new price.
    Command modify() {
        const LiveOrder order = random_live();
        const Price price = (pick(2) == 0) ? order.price : passive_price(order.side);
        return Command{CommandType::Modify, order.id, order.side,
                       OrderType::Limit,    price,    1 + pick(50)};
    }

    // A passive order is priced on its own side of the fair value (buyers
    // below it, sellers above it) and never through the other side's best
    // price, so it waits rather than trades. Some sit close to the market and
    // the rest are spread over a wide range of prices, as in a real book.
    Price passive_price(Side side) {
        const bool near_market = pick(100) < 40;
        const Price distance = 1 + static_cast<Price>(near_market ? pick(25) : pick(250));
        const Price price = (side == Side::Buy) ? std::min(best_ask_ - 1, fair_value_ - distance)
                                                : std::max(best_bid_ + 1, fair_value_ + distance);
        return in_band(price);
    }

    // Aggressive traders mostly push the book towards the fair value: when the
    // book is priced below it they mostly buy, and when above they mostly sell.
    Side aggressive_side() {
        const Price twice_mid = best_bid_ + best_ask_;
        const Price twice_fair = 2 * fair_value_;
        std::uint64_t buy_percent = 50;
        if (twice_fair > twice_mid) {
            buy_percent = 75;
        } else if (twice_fair < twice_mid) {
            buy_percent = 25;
        }
        return pick(100) < buy_percent ? Side::Buy : Side::Sell;
    }

    static Price in_band(Price price) { return std::clamp(price, kMinPrice, kMaxPrice); }

    // ---- Tracking the book --------------------------------------------------

    // Runs the command on the generator's own book, updates what the generator
    // knows from the result, and hands the command back.
    Command record(const Command& command) {
        events_.clear();
        apply(book_, command, events_);

        // Any waiting order that was completely filled is no longer live.
        for (const Event& event : events_) {
            if (event.type == EventType::Trade && !book_.contains(event.resting_id)) {
                forget(event.resting_id);
            }
        }

        if (book_.contains(command.id)) {
            if (command.type != CommandType::Cancel) {
                remember(LiveOrder{command.id, command.side, command.price});
            }
        } else {
            forget(command.id);
        }

        // Remember where the market is. If one side has emptied out, keep its
        // last known price so new orders still have something to aim at.
        best_bid_ = book_.best_bid().value_or(best_bid_);
        best_ask_ = book_.best_ask().value_or(best_ask_);
        return command;
    }

    void remember(const LiveOrder& order) {
        const auto found = position_.find(order.id);
        if (found != position_.end()) {
            live_[found->second] = order;  // a modify changed its price
            return;
        }
        position_[order.id] = live_.size();
        live_.push_back(order);
    }

    // Removes an order in O(1) by moving the last one into its slot.
    void forget(OrderId id) {
        const auto found = position_.find(id);
        if (found == position_.end()) {
            return;
        }
        const std::size_t slot = found->second;
        position_.erase(found);
        if (slot != live_.size() - 1) {
            live_[slot] = live_.back();
            position_[live_[slot].id] = slot;
        }
        live_.pop_back();
    }

    // ---- Random helpers ----------------------------------------------------

    // The standard library's distribution classes may give different numbers
    // on different compilers. Plain remainder on the raw generator output does
    // not, which keeps a seed's stream identical everywhere.
    std::uint64_t pick(std::uint64_t bound) { return rng_() % bound; }

    Side random_side() { return pick(2) == 0 ? Side::Buy : Side::Sell; }

    const LiveOrder& random_live() { return live_[pick(live_.size())]; }

    std::mt19937_64 rng_;
    std::size_t target_depth_;
    OrderId next_id_ = 1;

    // The best prices in the book after the latest command. They start one
    // tick either side of Rs 100.00.
    Price best_bid_ = 9'999;
    Price best_ask_ = 10'001;
    Price fair_value_ = 10'000;

    OrderBook book_;
    OrderBook::Events events_;
    std::vector<LiveOrder> live_;
    std::unordered_map<OrderId, std::size_t> position_;
};

}  // namespace

Workload generate_workload(const WorkloadConfig& config) {
    Generator generator(config);
    return generator.run(config.commands);
}

}  // namespace ome::bench
