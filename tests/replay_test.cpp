#include "ome/replay.hpp"

#include <gtest/gtest.h>

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "ome/order_book.hpp"

using ome::CommandType;
using ome::OrderBook;
using ome::OrderType;
using ome::Side;

namespace {

// OME_TEST_DATA_DIR is set by CMake to the tests/data folder.
std::string data_path(const std::string& name) {
    return std::string(OME_TEST_DATA_DIR) + "/" + name;
}

// Reads every line, dropping a trailing '\r' so files saved with Windows
// line endings compare equal to output produced on Linux.
std::vector<std::string> read_lines(std::istream& in) {
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(line);
    }
    return lines;
}

std::vector<std::string> replay_text(const std::string& commands) {
    std::istringstream in(commands);
    std::ostringstream out;
    OrderBook book;
    ome::replay(in, out, book);
    std::istringstream produced(out.str());
    return read_lines(produced);
}

}  // namespace

// ---- Reading commands ----------------------------------------------------

TEST(ParseCommand, NewLimitOrder) {
    const auto command = ome::parse_command("NEW 7 BUY LIMIT 10050 60");
    ASSERT_TRUE(command.has_value());
    EXPECT_TRUE(command->type == CommandType::New);
    EXPECT_TRUE(command->side == Side::Buy);
    EXPECT_TRUE(command->order_type == OrderType::Limit);
    EXPECT_EQ(command->id, 7u);
    EXPECT_EQ(command->price, 10050);
    EXPECT_EQ(command->quantity, 60u);
}

TEST(ParseCommand, NewImmediateOrCancelOrder) {
    const auto command = ome::parse_command("NEW 8 SELL IOC 9950 5");
    ASSERT_TRUE(command.has_value());
    EXPECT_TRUE(command->side == Side::Sell);
    EXPECT_TRUE(command->order_type == OrderType::ImmediateOrCancel);
    EXPECT_EQ(command->price, 9950);
    EXPECT_EQ(command->quantity, 5u);
}

TEST(ParseCommand, NewMarketOrderHasNoPrice) {
    const auto command = ome::parse_command("NEW 9 SELL MARKET 100");
    ASSERT_TRUE(command.has_value());
    EXPECT_TRUE(command->order_type == OrderType::Market);
    EXPECT_EQ(command->id, 9u);
    EXPECT_EQ(command->quantity, 100u);
}

TEST(ParseCommand, Cancel) {
    const auto command = ome::parse_command("CANCEL 12");
    ASSERT_TRUE(command.has_value());
    EXPECT_TRUE(command->type == CommandType::Cancel);
    EXPECT_EQ(command->id, 12u);
}

TEST(ParseCommand, Modify) {
    const auto command = ome::parse_command("MODIFY 3 10100 20");
    ASSERT_TRUE(command.has_value());
    EXPECT_TRUE(command->type == CommandType::Modify);
    EXPECT_EQ(command->id, 3u);
    EXPECT_EQ(command->price, 10100);
    EXPECT_EQ(command->quantity, 20u);
}

TEST(ParseCommand, ToleratesExtraSpacesAndWindowsLineEndings) {
    const auto command = ome::parse_command("  NEW 1   SELL LIMIT 10000 5\r");
    ASSERT_TRUE(command.has_value());
    EXPECT_EQ(command->id, 1u);
    EXPECT_EQ(command->quantity, 5u);
}

TEST(ParseCommand, RejectsMalformedLines) {
    const std::vector<std::string> bad_lines = {
        "",
        "HELLO",
        "NEW",
        "NEW 1 BUY LIMIT 10000",                          // quantity missing
        "NEW 1 BUY LIMIT 10000 5 extra",                  // too many words
        "NEW x BUY LIMIT 10000 5",                        // ID is not a number
        "NEW 1 HOLD LIMIT 10000 5",                       // unknown side
        "NEW 1 BUY STOP 10000 5",                         // unknown order type
        "NEW 1 BUY LIMIT 100.5 5",                        // prices are whole ticks
        "NEW 1 BUY LIMIT 10000 -5",                       // quantity cannot be negative
        "NEW 1 BUY LIMIT 10000 5x",                       // trailing junk on a number
        "NEW 1 BUY MARKET",                               // quantity missing
        "NEW 1 BUY MARKET 10000 5",                       // market orders take no price
        "NEW 99999999999999999999999 BUY LIMIT 10000 5",  // ID too large
        "CANCEL",
        "CANCEL 1 2",
        "CANCEL -1",
        "MODIFY 1 10000",
        "new 1 buy limit 10000 5",  // keywords are upper case
    };
    for (const std::string& line : bad_lines) {
        EXPECT_FALSE(ome::parse_command(line).has_value()) << "line: \"" << line << "\"";
    }
}

TEST(ParseCommand, RecognisesBlankAndCommentLines) {
    EXPECT_TRUE(ome::is_blank_or_comment(""));
    EXPECT_TRUE(ome::is_blank_or_comment("   \t"));
    EXPECT_TRUE(ome::is_blank_or_comment("\r"));
    EXPECT_TRUE(ome::is_blank_or_comment("# a note"));
    EXPECT_TRUE(ome::is_blank_or_comment("   # an indented note"));
    EXPECT_FALSE(ome::is_blank_or_comment("CANCEL 1"));
}

// ---- Writing events ------------------------------------------------------

TEST(FormatEvent, OneLineForEachKindOfEvent) {
    const std::vector<std::string> lines = replay_text(
        "NEW 1 SELL LIMIT 10000 10\n"
        "NEW 2 BUY IOC 10000 15\n"
        "NEW 3 BUY LIMIT 9900 8\n"
        "MODIFY 3 9900 5\n"
        "CANCEL 77\n");

    const std::vector<std::string> expected = {
        "ACCEPTED id=1 side=SELL price=10000 qty=10",
        "ACCEPTED id=2 side=BUY price=10000 qty=15",
        "TRADE incoming=2 resting=1 price=10000 qty=10",
        "CANCELLED id=2 qty=5",
        "ACCEPTED id=3 side=BUY price=9900 qty=8",
        "MODIFIED id=3 price=9900 qty=5",
        "REJECTED id=77 reason=UNKNOWN_ORDER",
    };
    EXPECT_EQ(lines, expected);
}

// ---- Replaying a whole file ----------------------------------------------

TEST(Replay, ScenarioFileProducesExactlyTheExpectedEvents) {
    std::ifstream commands(data_path("basic_scenario.txt"));
    std::ifstream expected_file(data_path("basic_scenario.expected"));
    ASSERT_TRUE(commands.is_open()) << "cannot open " << data_path("basic_scenario.txt");
    ASSERT_TRUE(expected_file.is_open()) << "cannot open " << data_path("basic_scenario.expected");

    std::ostringstream out;
    OrderBook book;
    const ome::ReplayStats stats = ome::replay(commands, out, book);

    std::istringstream produced(out.str());
    const std::vector<std::string> actual = read_lines(produced);
    const std::vector<std::string> expected = read_lines(expected_file);

    EXPECT_EQ(stats.bad_lines, 0u);
    ASSERT_EQ(actual.size(), expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_EQ(actual[i], expected[i]) << "event line " << (i + 1);
    }

    // The scenario ends with a single sell order left in the book.
    EXPECT_EQ(book.order_count(), 1u);
    EXPECT_EQ(book.volume_at(Side::Sell, 10200), 10u);
    EXPECT_FALSE(book.best_bid().has_value());
}

TEST(Replay, ReportsInvalidLinesAndKeepsGoing) {
    std::istringstream in(
        "NEW 1 BUY LIMIT 10000 10\n"
        "this is not a command\n"
        "# comments and blank lines are skipped silently\n"
        "\n"
        "NEW 2 SELL LIMIT -5 10\n"
        "CANCEL 1\n");
    std::ostringstream out;
    OrderBook book;
    const ome::ReplayStats stats = ome::replay(in, out, book);

    EXPECT_EQ(stats.commands, 3u);
    EXPECT_EQ(stats.bad_lines, 1u);
    EXPECT_EQ(stats.events, 3u);

    std::istringstream produced(out.str());
    const std::vector<std::string> expected = {
        "ACCEPTED id=1 side=BUY price=10000 qty=10",
        "INVALID line=2",
        // A negative price is well-formed text; the book is what refuses it.
        "REJECTED id=2 reason=INVALID_PRICE",
        "CANCELLED id=1 qty=10",
    };
    EXPECT_EQ(read_lines(produced), expected);
}

TEST(Replay, SameInputAlwaysGivesSameOutput) {
    const std::string commands =
        "NEW 1 BUY LIMIT 10000 10\n"
        "NEW 2 SELL LIMIT 10000 4\n"
        "NEW 3 SELL MARKET 20\n"
        "MODIFY 1 10100 3\n";
    EXPECT_EQ(replay_text(commands), replay_text(commands));
}
