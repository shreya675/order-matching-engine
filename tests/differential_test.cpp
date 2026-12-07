// Differential test: the real OrderBook is checked against a second,
// deliberately simple implementation on long random streams of commands.
//
// The reference keeps every waiting order in one flat list and finds the next
// order to trade by scanning all of them. It is far too slow for real use, but
// it is short enough to be obviously correct. If the two ever disagree about a
// single event, the test fails and prints the seed and step to reproduce it.
//
// This matters most for later phases: when the book's data structures are
// replaced with faster ones, this test proves the behaviour did not change.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "ome/order_book.hpp"
#include "ome/replay.hpp"

using ome::Command;
using ome::CommandType;
using ome::Event;
using ome::EventType;
using ome::NewOrder;
using ome::OrderBook;
using ome::OrderId;
using ome::OrderType;
using ome::Price;
using ome::Quantity;
using ome::RejectReason;
using ome::Side;

namespace {

using Events = OrderBook::Events;

// ---- The reference implementation ------------------------------------------

struct WaitingOrder {
    OrderId id;
    Side side;
    Price price;
    Quantity quantity;
    std::uint64_t arrival;  // lower = arrived earlier
};

class ReferenceBook {
public:
    bool submit(const NewOrder& request, Events& out) {
        const bool is_market = (request.type == OrderType::Market);
        if (request.quantity == 0) {
            return reject(request.id, RejectReason::ZeroQuantity, out);
        }
        if (!is_market && !in_band(request.price)) {
            return reject(request.id, RejectReason::InvalidPrice, out);
        }
        if (find(request.id) != waiting_.end()) {
            return reject(request.id, RejectReason::DuplicateId, out);
        }

        WaitingOrder incoming{request.id, request.side, is_market ? 0 : request.price,
                              request.quantity, 0};
        out.push_back(about(EventType::Accepted, incoming));
        execute(incoming, request.type, out);
        return true;
    }

    bool cancel(OrderId id, Events& out) {
        const auto order = find(id);
        if (order == waiting_.end()) {
            return reject(id, RejectReason::UnknownOrder, out);
        }
        out.push_back(about(EventType::Cancelled, *order));
        waiting_.erase(order);
        return true;
    }

    bool modify(OrderId id, Price new_price, Quantity new_quantity, Events& out) {
        const auto order = find(id);
        if (order == waiting_.end()) {
            return reject(id, RejectReason::UnknownOrder, out);
        }
        if (new_quantity == 0) {
            return reject(id, RejectReason::ZeroQuantity, out);
        }
        if (!in_band(new_price)) {
            return reject(id, RejectReason::InvalidPrice, out);
        }

        if (new_price == order->price && new_quantity <= order->quantity) {
            order->quantity = new_quantity;  // arrival unchanged: keeps its place
            out.push_back(about(EventType::Modified, *order));
            return true;
        }

        WaitingOrder replacement{id, order->side, new_price, new_quantity, 0};
        waiting_.erase(order);
        out.push_back(about(EventType::Modified, replacement));
        execute(replacement, OrderType::Limit, out);
        return true;
    }

    std::size_t order_count() const { return waiting_.size(); }

    Quantity volume_at(Side side, Price price) const {
        Quantity total = 0;
        for (const WaitingOrder& order : waiting_) {
            if (order.side == side && order.price == price) {
                total += order.quantity;
            }
        }
        return total;
    }

    std::optional<Price> best_price(Side side) const {
        std::optional<Price> best;
        for (const WaitingOrder& order : waiting_) {
            if (order.side != side) {
                continue;
            }
            const bool improves =
                !best || (side == Side::Buy ? order.price > *best : order.price < *best);
            if (improves) {
                best = order.price;
            }
        }
        return best;
    }

private:
    using Orders = std::vector<WaitingOrder>;

    // The same price band as a default OrderBook.
    static bool in_band(Price price) {
        return price >= OrderBook::kDefaultMinPrice && price <= OrderBook::kDefaultMaxPrice;
    }

    void execute(WaitingOrder incoming, OrderType type, Events& out) {
        while (incoming.quantity > 0) {
            const auto resting = next_to_trade_with(incoming, type);
            if (resting == waiting_.end()) {
                break;
            }
            const Quantity fill = std::min(incoming.quantity, resting->quantity);
            out.push_back(Event{EventType::Trade, RejectReason::None, incoming.side, incoming.id,
                                resting->id, resting->price, fill});
            incoming.quantity -= fill;
            resting->quantity -= fill;
            if (resting->quantity == 0) {
                waiting_.erase(resting);
            }
        }

        if (incoming.quantity == 0) {
            return;
        }
        if (type == OrderType::Limit) {
            incoming.arrival = next_arrival_++;
            waiting_.push_back(incoming);
        } else {
            out.push_back(about(EventType::Cancelled, incoming));
        }
    }

    // Of all waiting orders `incoming` is allowed to trade with, the one with
    // the best price, and the earliest arrival among equal prices.
    Orders::iterator next_to_trade_with(const WaitingOrder& incoming, OrderType type) {
        auto best = waiting_.end();
        for (auto order = waiting_.begin(); order != waiting_.end(); ++order) {
            if (order->side == incoming.side) {
                continue;
            }
            if (type != OrderType::Market) {
                const bool price_ok = (incoming.side == Side::Buy) ? order->price <= incoming.price
                                                                   : order->price >= incoming.price;
                if (!price_ok) {
                    continue;
                }
            }
            if (best == waiting_.end() || trades_before(*order, *best)) {
                best = order;
            }
        }
        return best;
    }

    // For two waiting orders on the same side: does `a` get filled before `b`?
    static bool trades_before(const WaitingOrder& a, const WaitingOrder& b) {
        if (a.price != b.price) {
            // The cheapest seller goes first; the highest-paying buyer goes first.
            return a.side == Side::Sell ? a.price < b.price : a.price > b.price;
        }
        return a.arrival < b.arrival;
    }

    Orders::iterator find(OrderId id) {
        return std::find_if(waiting_.begin(), waiting_.end(),
                            [id](const WaitingOrder& order) { return order.id == id; });
    }

    static Event about(EventType type, const WaitingOrder& order) {
        return Event{type, RejectReason::None, order.side,    order.id,
                     0,    order.price,        order.quantity};
    }

    static bool reject(OrderId id, RejectReason reason, Events& out) {
        out.push_back(Event{EventType::Rejected, reason, Side::Buy, id, 0, 0, 0});
        return false;
    }

    Orders waiting_;
    std::uint64_t next_arrival_ = 0;
};

// ---- Random commands -------------------------------------------------------

// Prices stay in a narrow range so that orders cross often, and now and then a
// command is deliberately bad (zero quantity, a price of zero or above the
// book's price band, a reused or unknown ID) so the rejection paths are
// exercised as well.
class CommandGenerator {
public:
    explicit CommandGenerator(unsigned seed) : rng_(seed) {}

    Command next() {
        const unsigned roll = pick(100);
        if (roll < 50) {
            return new_order(OrderType::Limit);
        }
        if (roll < 58) {
            return new_order(OrderType::ImmediateOrCancel);
        }
        if (roll < 65) {
            return new_order(OrderType::Market);
        }
        if (roll < 82) {
            return Command{
                CommandType::Cancel, existing_or_unknown_id(), Side::Buy, OrderType::Limit, 0, 0};
        }
        return Command{
            CommandType::Modify, existing_or_unknown_id(), Side::Buy, OrderType::Limit, price(),
            quantity()};
    }

private:
    unsigned pick(unsigned bound) { return static_cast<unsigned>(rng_() % bound); }

    Command new_order(OrderType type) {
        // Usually a fresh ID; sometimes an old one, which is a duplicate if
        // that order is still waiting.
        const bool reuse = next_id_ > 1 && pick(25) == 0;
        const OrderId id = reuse ? 1 + pick(static_cast<unsigned>(next_id_ - 1)) : next_id_++;
        const Side side = pick(2) == 0 ? Side::Buy : Side::Sell;
        return Command{CommandType::New, id, side, type, price(), quantity()};
    }

    OrderId existing_or_unknown_id() { return 1 + pick(static_cast<unsigned>(next_id_ + 2)); }

    Price price() {
        const unsigned roll = pick(100);
        if (roll == 0) {
            return 0;  // below the band
        }
        if (roll == 1) {
            return OrderBook::kDefaultMaxPrice + 1;  // above the band
        }
        return 9990 + static_cast<Price>(pick(21));
    }

    Quantity quantity() { return pick(50) == 0 ? 0 : 1 + pick(40); }

    std::mt19937 rng_;
    OrderId next_id_ = 1;
};

template <typename Book>
void run(Book& book, const Command& command, Events& out) {
    switch (command.type) {
        case CommandType::New:
            book.submit(NewOrder{command.id, command.side, command.order_type, command.price,
                                 command.quantity},
                        out);
            break;
        case CommandType::Cancel:
            book.cancel(command.id, out);
            break;
        case CommandType::Modify:
            book.modify(command.id, command.price, command.quantity, out);
            break;
    }
}

bool same_event(const Event& a, const Event& b) {
    return a.type == b.type && a.reason == b.reason && a.side == b.side &&
           a.order_id == b.order_id && a.resting_id == b.resting_id && a.price == b.price &&
           a.quantity == b.quantity;
}

bool same_events(const Events& a, const Events& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), same_event);
}

std::string describe(const Events& events) {
    std::string text;
    for (const Event& event : events) {
        text += "    " + ome::format_event(event) + "\n";
    }
    return text.empty() ? "    (no events)\n" : text;
}

}  // namespace

TEST(Differential, MatchesReferenceOnRandomCommandStreams) {
    const unsigned seeds = 25;
    const int commands_per_seed = 4000;

    for (unsigned seed = 1; seed <= seeds; ++seed) {
        CommandGenerator generator(seed);
        OrderBook book;
        ReferenceBook reference;
        Events actual;
        Events expected;

        for (int step = 0; step < commands_per_seed; ++step) {
            const Command command = generator.next();
            actual.clear();
            expected.clear();
            run(book, command, actual);
            run(reference, command, expected);

            ASSERT_TRUE(same_events(actual, expected))
                << "seed " << seed << ", step " << step << "\n  order book produced:\n"
                << describe(actual) << "  reference produced:\n"
                << describe(expected);
            ASSERT_EQ(book.order_count(), reference.order_count())
                << "seed " << seed << ", step " << step;

            // The book must never be left crossed: if a bid is at or above an
            // ask, those two orders should already have traded.
            const auto bid = book.best_bid();
            const auto ask = book.best_ask();
            if (bid && ask) {
                ASSERT_LT(*bid, *ask) << "seed " << seed << ", step " << step;
            }
        }

        // At the end of each stream, compare everything that can be queried.
        ASSERT_TRUE(book.best_bid() == reference.best_price(Side::Buy)) << "seed " << seed;
        ASSERT_TRUE(book.best_ask() == reference.best_price(Side::Sell)) << "seed " << seed;
        for (Price price = 9990; price <= 10010; ++price) {
            ASSERT_EQ(book.volume_at(Side::Buy, price), reference.volume_at(Side::Buy, price))
                << "seed " << seed << ", price " << price;
            ASSERT_EQ(book.volume_at(Side::Sell, price), reference.volume_at(Side::Sell, price))
                << "seed " << seed << ", price " << price;
        }
    }
}
