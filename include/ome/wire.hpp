#pragma once

#include <cstddef>
#include <cstdint>

#include "ome/replay.hpp"
#include "ome/types.hpp"

// The binary protocol spoken between a client and the gateway over TCP.
//
// Why binary and not text. A text line such as "NEW 7 BUY LIMIT 10050 60" has
// to be scanned character by character and converted to numbers. A binary
// message has every field at a fixed position, so reading it is a handful of
// byte copies. It is also smaller, and its size is known from its first bytes.
//
// Framing. TCP delivers a stream of bytes, not messages: one send can arrive
// in several pieces, and several sends can arrive glued together. So every
// message starts with a 4-byte header giving its total length and its type,
// and the receiver waits until that many bytes have arrived.
//
//     offset  size  field
//          0     2  length of the whole message in bytes, header included
//          2     1  type: 'N', 'C', 'M' or 'E'
//          3     1  reserved, always 0
//
// All numbers are little-endian (least significant byte first), which is what
// x86 and ARM processors use natively.
//
// Client to gateway:
//
//   'N' new order, 20 bytes        'C' cancel, 8 bytes       'M' modify, 16 bytes
//      4  4  order id                 4  4  order id            4  4  order id
//      8  1  side: 0 buy, 1 sell                                8  4  new price (ticks)
//      9  1  kind: 0 limit, 1 IOC,                             12  4  new quantity
//               2 market
//     10  2  reserved, 0
//     12  4  price in ticks (ignored for market orders)
//     16  4  quantity
//
// Gateway to client:
//
//   'E' event, 24 bytes
//      4  1  event: 0 accepted, 1 rejected, 2 trade, 3 cancelled, 4 modified
//      5  1  reject reason (0 unless rejected)
//      6  1  side: 0 buy, 1 sell
//      7  1  reserved, 0
//      8  4  order id
//     12  4  resting order id (trades only; 0 if it belongs to another client)
//     16  4  price in ticks
//     20  4  quantity
//
// Order IDs are chosen by the client and are private to its connection: two
// clients can both use order ID 1 without clashing, and neither can cancel
// the other's orders.

namespace ome::wire {

inline constexpr std::size_t kHeaderSize = 4;
inline constexpr std::size_t kNewOrderSize = 20;
inline constexpr std::size_t kCancelSize = 8;
inline constexpr std::size_t kModifySize = 16;
inline constexpr std::size_t kEventSize = 24;

// No message is longer than this, so a buffer of this size always fits one.
inline constexpr std::size_t kMaxMessageSize = 24;

// What a client asks for. Fields are the 32-bit values that travel on the wire.
struct Request {
    CommandType type;
    std::uint32_t order_id;
    Side side;             // new orders only
    OrderType order_type;  // new orders only
    std::int32_t price;    // new (limit, IOC) and modify
    std::uint32_t quantity;
};

// What the gateway reports back.
struct Reply {
    EventType type;
    RejectReason reason;
    Side side;
    std::uint32_t order_id;
    std::uint32_t resting_id;
    std::int32_t price;
    std::uint32_t quantity;
};

// Writes one message into `out`, which must have room for kMaxMessageSize
// bytes. Returns the number of bytes written.
std::size_t encode(const Request& request, std::uint8_t* out);
std::size_t encode(const Reply& reply, std::uint8_t* out);

enum class DecodeResult {
    Ok,            // a whole message was read; `consumed` says how many bytes it took
    NeedMoreData,  // the bytes so far are the start of a message; wait for the rest
    Malformed,     // the bytes cannot be a valid message; the connection should be closed
};

// Tries to read one message from the first `size` bytes at `data`.
DecodeResult decode(const std::uint8_t* data, std::size_t size, Request& request,
                    std::size_t& consumed);
DecodeResult decode(const std::uint8_t* data, std::size_t size, Reply& reply,
                    std::size_t& consumed);

}  // namespace ome::wire
