// A small walkthrough of the order book. It builds a book, then sends in a
// few orders of different kinds and prints every event the book reports.

#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>

#include "ome/order_book.hpp"
#include "ome/replay.hpp"

namespace {

using ome::OrderBook;
using ome::OrderType;
using ome::Side;

// Prices are stored in paise (ticks). Show them as rupees.
std::string rupees(ome::Price ticks) {
    std::ostringstream out;
    out << ticks / 100 << '.' << std::setw(2) << std::setfill('0') << ticks % 100;
    return out.str();
}

std::string show(std::optional<ome::Price> price) { return price ? rupees(*price) : "none"; }

void print_top(const OrderBook& book) {
    std::cout << "  [book] best bid: " << show(book.best_bid())
              << "   best ask: " << show(book.best_ask())
              << "   orders waiting: " << book.order_count() << "\n\n";
}

// Prints the events from one step, then empties the list for the next step.
void print_events(const std::string& heading, OrderBook::Events& events, const OrderBook& book) {
    std::cout << heading << "\n";
    for (const ome::Event& event : events) {
        std::cout << "  " << ome::format_event(event) << "\n";
    }
    events.clear();
    print_top(book);
}

}  // namespace

int main() {
    OrderBook book;
    OrderBook::Events events;

    // Buyers.
    book.submit({1, Side::Buy, OrderType::Limit, 10000, 50}, events);
    book.submit({2, Side::Buy, OrderType::Limit, 10000, 30}, events);
    book.submit({3, Side::Buy, OrderType::Limit, 9950, 40}, events);
    // Sellers. Orders 4 and 5 are at the same price; 4 arrived first.
    book.submit({4, Side::Sell, OrderType::Limit, 10050, 40}, events);
    book.submit({5, Side::Sell, OrderType::Limit, 10050, 25}, events);
    book.submit({6, Side::Sell, OrderType::Limit, 10100, 60}, events);
    print_events("Six limit orders that do not cross, so they all wait:", events, book);

    book.submit({7, Side::Buy, OrderType::Limit, 10050, 60}, events);
    print_events("Limit order: buy 60 @ 100.50 (fills against orders 4 then 5):", events, book);

    book.submit({8, Side::Sell, OrderType::Market, 0, 100}, events);
    print_events("Market order: sell 100 at any price (sweeps the bids, best first):", events,
                 book);

    book.submit({9, Side::Buy, OrderType::ImmediateOrCancel, 10050, 20}, events);
    print_events("Immediate-or-cancel: buy 20 @ 100.50 (only 5 available, rest cancelled):", events,
                 book);

    book.modify(6, 10100, 10, events);
    print_events("Modify order 6 down to 10 (same price, keeps its place):", events, book);

    book.cancel(3, events);
    print_events("Cancel order 3:", events, book);
    return 0;
}
