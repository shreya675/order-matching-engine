#include "ome/wire.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <vector>

using ome::CommandType;
using ome::EventType;
using ome::OrderType;
using ome::RejectReason;
using ome::Side;
using ome::wire::DecodeResult;
using ome::wire::Reply;
using ome::wire::Request;

namespace {

std::vector<std::uint8_t> bytes_of(const Request& request) {
    std::vector<std::uint8_t> bytes(ome::wire::kMaxMessageSize);
    bytes.resize(ome::wire::encode(request, bytes.data()));
    return bytes;
}

std::vector<std::uint8_t> bytes_of(const Reply& reply) {
    std::vector<std::uint8_t> bytes(ome::wire::kMaxMessageSize);
    bytes.resize(ome::wire::encode(reply, bytes.data()));
    return bytes;
}

DecodeResult decode_request(const std::vector<std::uint8_t>& bytes, Request& request,
                            std::size_t& consumed) {
    return ome::wire::decode(bytes.data(), bytes.size(), request, consumed);
}

Request new_order() {
    return Request{CommandType::New, 123456, Side::Sell, OrderType::ImmediateOrCancel, 10050, 75};
}

}  // namespace

// ---- Sizes and layout ------------------------------------------------------

TEST(Wire, MessagesHaveTheirDocumentedSizes) {
    EXPECT_EQ(bytes_of(new_order()).size(), 20u);
    EXPECT_EQ(bytes_of(Request{CommandType::Cancel, 1, Side::Buy, OrderType::Limit, 0, 0}).size(),
              8u);
    EXPECT_EQ(bytes_of(Request{CommandType::Modify, 1, Side::Buy, OrderType::Limit, 1, 1}).size(),
              16u);
    EXPECT_EQ(
        bytes_of(Reply{EventType::Accepted, RejectReason::None, Side::Buy, 1, 0, 1, 1}).size(),
        24u);
}

// The byte layout is the protocol. If this test has to change, every existing
// client stops working, so it pins the format down exactly.
TEST(Wire, NewOrderHasTheDocumentedByteLayout) {
    const Request request{CommandType::New,  0x01020304, Side::Sell,
                          OrderType::Market, 0x0A0B0C0D, 0x11223344};
    const std::vector<std::uint8_t> expected = {
        20,   0,                 // length 20, little-endian
        'N',  0,                 // type, reserved
        0x04, 0x03, 0x02, 0x01,  // order id, least significant byte first
        1,                       // side: sell
        2,                       // kind: market
        0,    0,                 // reserved
        0x0D, 0x0C, 0x0B, 0x0A,  // price
        0x44, 0x33, 0x22, 0x11,  // quantity
    };
    EXPECT_EQ(bytes_of(request), expected);
}

// ---- Round trips -----------------------------------------------------------

TEST(Wire, NewOrderSurvivesARoundTrip) {
    Request decoded{};
    std::size_t consumed = 0;
    ASSERT_TRUE(decode_request(bytes_of(new_order()), decoded, consumed) == DecodeResult::Ok);

    EXPECT_EQ(consumed, 20u);
    EXPECT_TRUE(decoded.type == CommandType::New);
    EXPECT_EQ(decoded.order_id, 123456u);
    EXPECT_TRUE(decoded.side == Side::Sell);
    EXPECT_TRUE(decoded.order_type == OrderType::ImmediateOrCancel);
    EXPECT_EQ(decoded.price, 10050);
    EXPECT_EQ(decoded.quantity, 75u);
}

TEST(Wire, CancelSurvivesARoundTrip) {
    const Request cancel{CommandType::Cancel, 4000000000u, Side::Buy, OrderType::Limit, 0, 0};
    Request decoded{};
    std::size_t consumed = 0;
    ASSERT_TRUE(decode_request(bytes_of(cancel), decoded, consumed) == DecodeResult::Ok);

    EXPECT_EQ(consumed, 8u);
    EXPECT_TRUE(decoded.type == CommandType::Cancel);
    EXPECT_EQ(decoded.order_id, 4000000000u);  // uses the full 32 bits
}

TEST(Wire, ModifySurvivesARoundTrip) {
    const Request modify{CommandType::Modify, 9, Side::Buy, OrderType::Limit, 10100, 30};
    Request decoded{};
    std::size_t consumed = 0;
    ASSERT_TRUE(decode_request(bytes_of(modify), decoded, consumed) == DecodeResult::Ok);

    EXPECT_EQ(consumed, 16u);
    EXPECT_TRUE(decoded.type == CommandType::Modify);
    EXPECT_EQ(decoded.order_id, 9u);
    EXPECT_EQ(decoded.price, 10100);
    EXPECT_EQ(decoded.quantity, 30u);
}

TEST(Wire, NegativePricesSurviveSoTheBookCanRejectThem) {
    const Request request{CommandType::New, 1, Side::Buy, OrderType::Limit, -5, 10};
    Request decoded{};
    std::size_t consumed = 0;
    ASSERT_TRUE(decode_request(bytes_of(request), decoded, consumed) == DecodeResult::Ok);
    EXPECT_EQ(decoded.price, -5);
}

TEST(Wire, ReplySurvivesARoundTrip) {
    const Reply reply{EventType::Trade, RejectReason::None, Side::Sell, 77, 66, 10050, 40};
    const std::vector<std::uint8_t> bytes = bytes_of(reply);

    Reply decoded{};
    std::size_t consumed = 0;
    ASSERT_TRUE(ome::wire::decode(bytes.data(), bytes.size(), decoded, consumed) ==
                DecodeResult::Ok);
    EXPECT_EQ(consumed, 24u);
    EXPECT_TRUE(decoded.type == EventType::Trade);
    EXPECT_TRUE(decoded.side == Side::Sell);
    EXPECT_EQ(decoded.order_id, 77u);
    EXPECT_EQ(decoded.resting_id, 66u);
    EXPECT_EQ(decoded.price, 10050);
    EXPECT_EQ(decoded.quantity, 40u);
}

TEST(Wire, RejectReasonSurvivesARoundTrip) {
    const Reply reply{EventType::Rejected, RejectReason::UnknownOrder, Side::Buy, 5, 0, 0, 0};
    const std::vector<std::uint8_t> bytes = bytes_of(reply);

    Reply decoded{};
    std::size_t consumed = 0;
    ASSERT_TRUE(ome::wire::decode(bytes.data(), bytes.size(), decoded, consumed) ==
                DecodeResult::Ok);
    EXPECT_TRUE(decoded.type == EventType::Rejected);
    EXPECT_TRUE(decoded.reason == RejectReason::UnknownOrder);
}

// ---- Data that arrives in pieces -------------------------------------------

// TCP may deliver any prefix of a message first. Every prefix shorter than
// the whole message must be reported as "wait for more", never as an error
// and never as a complete message.
TEST(Wire, EveryIncompletePrefixAsksForMoreData) {
    const std::vector<std::uint8_t> whole = bytes_of(new_order());
    for (std::size_t length = 0; length < whole.size(); ++length) {
        Request decoded{};
        std::size_t consumed = 0;
        EXPECT_TRUE(ome::wire::decode(whole.data(), length, decoded, consumed) ==
                    DecodeResult::NeedMoreData)
            << "prefix of " << length << " bytes";
    }
}

TEST(Wire, DecodesOneMessageAtATimeFromSeveralGluedTogether) {
    std::vector<std::uint8_t> stream = bytes_of(new_order());
    const std::vector<std::uint8_t> cancel =
        bytes_of(Request{CommandType::Cancel, 8, Side::Buy, OrderType::Limit, 0, 0});
    stream.insert(stream.end(), cancel.begin(), cancel.end());
    stream.push_back(16);  // the first byte of a third message

    Request first{};
    std::size_t consumed = 0;
    ASSERT_TRUE(ome::wire::decode(stream.data(), stream.size(), first, consumed) ==
                DecodeResult::Ok);
    EXPECT_EQ(consumed, 20u);
    EXPECT_TRUE(first.type == CommandType::New);

    Request second{};
    std::size_t offset = consumed;
    ASSERT_TRUE(ome::wire::decode(stream.data() + offset, stream.size() - offset, second,
                                  consumed) == DecodeResult::Ok);
    EXPECT_EQ(consumed, 8u);
    EXPECT_TRUE(second.type == CommandType::Cancel);
    EXPECT_EQ(second.order_id, 8u);

    Request third{};
    offset += consumed;
    EXPECT_TRUE(ome::wire::decode(stream.data() + offset, stream.size() - offset, third,
                                  consumed) == DecodeResult::NeedMoreData);
}

// ---- Data that is not a valid message --------------------------------------

TEST(Wire, RejectsAnUnknownMessageType) {
    std::vector<std::uint8_t> bytes = bytes_of(new_order());
    bytes[2] = 'X';
    Request decoded{};
    std::size_t consumed = 0;
    EXPECT_TRUE(decode_request(bytes, decoded, consumed) == DecodeResult::Malformed);
}

TEST(Wire, RejectsALengthThatDoesNotMatchTheType) {
    std::vector<std::uint8_t> too_short = bytes_of(new_order());
    too_short[0] = 12;
    std::vector<std::uint8_t> too_long = bytes_of(new_order());
    too_long[0] = 200;

    Request decoded{};
    std::size_t consumed = 0;
    EXPECT_TRUE(decode_request(too_short, decoded, consumed) == DecodeResult::Malformed);
    EXPECT_TRUE(decode_request(too_long, decoded, consumed) == DecodeResult::Malformed);
}

// A bad header must be refused as soon as the header has arrived. Otherwise a
// client could claim a huge length and leave the server waiting forever for
// bytes that never come.
TEST(Wire, RejectsABadHeaderWithoutWaitingForTheBody) {
    const std::vector<std::uint8_t> header_only = {0xFF, 0xFF, 'N', 0};
    Request decoded{};
    std::size_t consumed = 0;
    EXPECT_TRUE(decode_request(header_only, decoded, consumed) == DecodeResult::Malformed);
}

TEST(Wire, RejectsAnInvalidSideOrOrderKind) {
    std::vector<std::uint8_t> bad_side = bytes_of(new_order());
    bad_side[8] = 2;
    std::vector<std::uint8_t> bad_kind = bytes_of(new_order());
    bad_kind[9] = 3;

    Request decoded{};
    std::size_t consumed = 0;
    EXPECT_TRUE(decode_request(bad_side, decoded, consumed) == DecodeResult::Malformed);
    EXPECT_TRUE(decode_request(bad_kind, decoded, consumed) == DecodeResult::Malformed);
}

TEST(Wire, AClientCannotSendAnEventMessage) {
    const std::vector<std::uint8_t> event =
        bytes_of(Reply{EventType::Accepted, RejectReason::None, Side::Buy, 1, 0, 1, 1});
    Request decoded{};
    std::size_t consumed = 0;
    EXPECT_TRUE(decode_request(event, decoded, consumed) == DecodeResult::Malformed);
}

TEST(Wire, RejectsAReplyWithAnOutOfRangeField) {
    std::vector<std::uint8_t> bytes =
        bytes_of(Reply{EventType::Accepted, RejectReason::None, Side::Buy, 1, 0, 1, 1});
    bytes[4] = 9;  // no such event type
    Reply decoded{};
    std::size_t consumed = 0;
    EXPECT_TRUE(ome::wire::decode(bytes.data(), bytes.size(), decoded, consumed) ==
                DecodeResult::Malformed);
}
