#include "ome/replay.hpp"

#include <charconv>
#include <istream>
#include <ostream>
#include <sstream>
#include <vector>

namespace ome {

namespace {

// Splits a line into whitespace-separated words. A trailing '\r' (from files
// saved with Windows line endings) counts as whitespace and is dropped.
std::vector<std::string> split_words(const std::string& line) {
    std::vector<std::string> words;
    std::istringstream stream(line);
    std::string word;
    while (stream >> word) {
        words.push_back(word);
    }
    return words;
}

// Strict number parsing: the whole word must be a number that fits in T.
// Unlike `stream >> value`, this refuses "-5" for unsigned types and "12abc".
template <typename T>
bool parse_number(const std::string& word, T& value) {
    const char* first = word.data();
    const char* last = first + word.size();
    const auto result = std::from_chars(first, last, value);
    return result.ec == std::errc() && result.ptr == last;
}

bool parse_side(const std::string& word, Side& side) {
    if (word == "BUY") {
        side = Side::Buy;
        return true;
    }
    if (word == "SELL") {
        side = Side::Sell;
        return true;
    }
    return false;
}

const char* to_text(Side side) { return side == Side::Buy ? "BUY" : "SELL"; }

const char* to_text(RejectReason reason) {
    switch (reason) {
        case RejectReason::ZeroQuantity:
            return "ZERO_QUANTITY";
        case RejectReason::InvalidPrice:
            return "INVALID_PRICE";
        case RejectReason::DuplicateId:
            return "DUPLICATE_ID";
        case RejectReason::UnknownOrder:
            return "UNKNOWN_ORDER";
        case RejectReason::None:
            break;
    }
    return "NONE";
}

}  // namespace

bool is_blank_or_comment(const std::string& line) {
    const std::size_t first = line.find_first_not_of(" \t\r\n");
    return first == std::string::npos || line[first] == '#';
}

std::optional<Command> parse_command(const std::string& line) {
    const std::vector<std::string> words = split_words(line);
    if (words.empty()) {
        return std::nullopt;
    }

    Command command{CommandType::New, 0, Side::Buy, OrderType::Limit, 0, 0};

    if (words[0] == "CANCEL") {
        // CANCEL <id>
        if (words.size() != 2 || !parse_number(words[1], command.id)) {
            return std::nullopt;
        }
        command.type = CommandType::Cancel;
        return command;
    }

    if (words[0] == "MODIFY") {
        // MODIFY <id> <new price> <new quantity>
        if (words.size() != 4 || !parse_number(words[1], command.id) ||
            !parse_number(words[2], command.price) || !parse_number(words[3], command.quantity)) {
            return std::nullopt;
        }
        command.type = CommandType::Modify;
        return command;
    }

    if (words[0] == "NEW") {
        // NEW <id> <side> MARKET <quantity>
        // NEW <id> <side> LIMIT|IOC <price> <quantity>
        if (words.size() < 5 || !parse_number(words[1], command.id) ||
            !parse_side(words[2], command.side)) {
            return std::nullopt;
        }
        command.type = CommandType::New;

        if (words[3] == "MARKET") {
            if (words.size() != 5 || !parse_number(words[4], command.quantity)) {
                return std::nullopt;
            }
            command.order_type = OrderType::Market;
            return command;
        }

        if (words[3] == "LIMIT") {
            command.order_type = OrderType::Limit;
        } else if (words[3] == "IOC") {
            command.order_type = OrderType::ImmediateOrCancel;
        } else {
            return std::nullopt;
        }
        if (words.size() != 6 || !parse_number(words[4], command.price) ||
            !parse_number(words[5], command.quantity)) {
            return std::nullopt;
        }
        return command;
    }

    return std::nullopt;
}

void apply(OrderBook& book, const Command& command, OrderBook::Events& out) {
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

std::string format_event(const Event& event) {
    std::ostringstream text;
    switch (event.type) {
        case EventType::Accepted:
            text << "ACCEPTED id=" << event.order_id << " side=" << to_text(event.side)
                 << " price=" << event.price << " qty=" << event.quantity;
            break;
        case EventType::Rejected:
            text << "REJECTED id=" << event.order_id << " reason=" << to_text(event.reason);
            break;
        case EventType::Trade:
            text << "TRADE incoming=" << event.order_id << " resting=" << event.resting_id
                 << " price=" << event.price << " qty=" << event.quantity;
            break;
        case EventType::Cancelled:
            text << "CANCELLED id=" << event.order_id << " qty=" << event.quantity;
            break;
        case EventType::Modified:
            text << "MODIFIED id=" << event.order_id << " price=" << event.price
                 << " qty=" << event.quantity;
            break;
    }
    return text.str();
}

ReplayStats replay(std::istream& in, std::ostream& out, OrderBook& book) {
    ReplayStats stats;
    OrderBook::Events events;  // reused for every command
    std::string line;
    std::size_t line_number = 0;

    while (std::getline(in, line)) {
        ++line_number;
        if (is_blank_or_comment(line)) {
            continue;
        }

        const std::optional<Command> command = parse_command(line);
        if (!command) {
            out << "INVALID line=" << line_number << "\n";
            ++stats.bad_lines;
            continue;
        }

        events.clear();
        apply(book, *command, events);
        ++stats.commands;

        for (const Event& event : events) {
            out << format_event(event) << "\n";
            ++stats.events;
        }
    }
    return stats;
}

}  // namespace ome
