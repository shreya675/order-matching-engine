#pragma once

#include <cstddef>
#include <iosfwd>
#include <optional>
#include <string>

#include "ome/order_book.hpp"
#include "ome/types.hpp"

// Text format for commands and events (prices in ticks).
//
// Commands:
//   NEW <id> <BUY|SELL> LIMIT <price> <quantity>
//   NEW <id> <BUY|SELL> IOC <price> <quantity>
//   NEW <id> <BUY|SELL> MARKET <quantity>
//   CANCEL <id>
//   MODIFY <id> <new price> <new quantity>
//
// Events:
//   ACCEPTED id=<id> side=<BUY|SELL> price=<price> qty=<quantity>
//   REJECTED id=<id> reason=<ZERO_QUANTITY|INVALID_PRICE|DUPLICATE_ID|UNKNOWN_ORDER>
//   TRADE incoming=<id> resting=<id> price=<price> qty=<quantity>
//   CANCELLED id=<id> qty=<quantity>
//   MODIFIED id=<id> price=<price> qty=<quantity>
//
// Blank lines and lines starting with '#' are ignored.

namespace ome {

enum class CommandType : std::uint8_t { New, Cancel, Modify };

// Cancel uses only `id`; Modify uses `id`, `price` and `quantity`.
struct Command {
    CommandType type;
    OrderId id;
    Side side;
    OrderType order_type;
    Price price;
    Quantity quantity;
};

bool is_blank_or_comment(const std::string& line);

// Returns nullopt if the line is malformed.
std::optional<Command> parse_command(const std::string& line);

void apply(OrderBook& book, const Command& command, OrderBook::Events& out);

std::string format_event(const Event& event);

struct ReplayStats {
    std::size_t commands = 0;
    std::size_t events = 0;
    std::size_t bad_lines = 0;  // unparseable lines
};

// Applies every command read from `in` and writes one line per event to `out`.
// Unparseable lines are reported as "INVALID line=<n>" and skipped.
ReplayStats replay(std::istream& in, std::ostream& out, OrderBook& book);

}  // namespace ome
