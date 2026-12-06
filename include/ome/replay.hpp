#pragma once

#include <cstddef>
#include <iosfwd>
#include <optional>
#include <string>

#include "ome/order_book.hpp"
#include "ome/types.hpp"

// A plain-text format for feeding orders to the book and reading back what
// happened. It makes behaviour easy to test: a file of commands must always
// produce exactly the same file of events.
//
// Commands, one per line (prices in ticks):
//
//   NEW <id> <BUY|SELL> LIMIT <price> <quantity>
//   NEW <id> <BUY|SELL> IOC <price> <quantity>
//   NEW <id> <BUY|SELL> MARKET <quantity>
//   CANCEL <id>
//   MODIFY <id> <new price> <new quantity>
//
// Blank lines and lines starting with '#' are ignored.
//
// Events, one per line:
//
//   ACCEPTED id=<id> side=<BUY|SELL> price=<price> qty=<quantity>
//   REJECTED id=<id> reason=<ZERO_QUANTITY|INVALID_PRICE|DUPLICATE_ID|UNKNOWN_ORDER>
//   TRADE incoming=<id> resting=<id> price=<price> qty=<quantity>
//   CANCELLED id=<id> qty=<quantity>
//   MODIFIED id=<id> price=<price> qty=<quantity>

namespace ome {

enum class CommandType : std::uint8_t { New, Cancel, Modify };

// One instruction for the book. Which fields are used depends on the type:
// New uses all of them, Cancel only `id`, Modify uses `id`, `price`, `quantity`.
struct Command {
    CommandType type;
    OrderId id;
    Side side;
    OrderType order_type;
    Price price;
    Quantity quantity;
};

// True for lines that carry no command: blank, or a '#' comment.
bool is_blank_or_comment(const std::string& line);

// Turns one line of text into a Command. Empty if the line is malformed.
std::optional<Command> parse_command(const std::string& line);

// Runs one command against the book, appending its events to `out`.
void apply(OrderBook& book, const Command& command, OrderBook::Events& out);

// One line of text describing an event (no trailing newline).
std::string format_event(const Event& event);

struct ReplayStats {
    std::size_t commands = 0;   // commands run
    std::size_t events = 0;     // event lines written
    std::size_t bad_lines = 0;  // lines that could not be parsed
};

// Reads commands from `in`, runs them against `book`, and writes one line per
// event to `out`. A line that cannot be parsed is reported as
// "INVALID line=<number>" and skipped.
ReplayStats replay(std::istream& in, std::ostream& out, OrderBook& book);

}  // namespace ome
