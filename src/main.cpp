// A small walkthrough of the order book. It builds a book, sends in one
// buy order that matches two sellers, and prints what happened.

#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>

#include "ome/order_book.hpp"

namespace {

// Prices are stored in paise (ticks). Show them as rupees.
std::string rupees(ome::Price ticks) {
    std::ostringstream out;
    out << ticks / 100 << '.' << std::setw(2) << std::setfill('0') << ticks % 100;
    return out.str();
}

std::string show(std::optional<ome::Price> price) {
    return price ? rupees(*price) : "none";
}

void print_top(const ome::OrderBook& book) {
    std::cout << "  best bid: " << show(book.best_bid()) << "   best ask: "
              << show(book.best_ask()) << "   orders waiting: " << book.order_count() << "\n";
}

}  // namespace

int main() {
    using ome::Side;
    ome::OrderBook book;

    // Buyers.
    book.add_limit_order(1, Side::Buy, 10000, 50);
    book.add_limit_order(2, Side::Buy, 10000, 30);
    book.add_limit_order(3, Side::Buy, 9950, 40);

    // Sellers. Orders 4 and 5 are at the same price; 4 arrived first.
    book.add_limit_order(4, Side::Sell, 10050, 40);
    book.add_limit_order(5, Side::Sell, 10050, 25);
    book.add_limit_order(6, Side::Sell, 10100, 60);

    std::cout << "Book before:\n";
    print_top(book);

    std::cout << "\nOrder 7 arrives: buy 60 @ " << rupees(10050) << "\n";
    const ome::AddResult result = book.add_limit_order(7, Side::Buy, 10050, 60);

    for (const ome::Trade& trade : result.trades) {
        std::cout << "  trade: " << trade.quantity << " @ " << rupees(trade.price)
                  << "  (resting order " << trade.resting_id << ", incoming order "
                  << trade.incoming_id << ")\n";
    }

    std::cout << "\nBook after:\n";
    print_top(book);
    std::cout << "  still for sale at " << rupees(10050) << ": "
              << book.volume_at(Side::Sell, 10050) << "\n";
    return 0;
}
