#pragma once

#include <cstddef>
#include <cstdint>

#include "ome/replay.hpp"
#include "ome/types.hpp"

// Binary protocol between a client and the gateway. Integers are little-endian.
//
// Every message starts with a 4-byte header:
//   u16 length (whole message), u8 type, u8 reserved
//
//   'N' new order, 20 bytes   u32 id, u8 side, u8 kind, u16 reserved, i32 price, u32 quantity
//   'C' cancel,     8 bytes   u32 id
//   'M' modify,    16 bytes   u32 id, i32 price, u32 quantity
//   'E' event,     24 bytes   u8 event, u8 reason, u8 side, u8 reserved,
//                             u32 id, u32 resting id, i32 price, u32 quantity
//
// side: 0 buy, 1 sell. kind: 0 limit, 1 IOC, 2 market. Prices are in ticks.
// Order IDs are scoped to the connection. In a trade event the resting id is 0
// when the resting order belongs to another connection.

namespace ome::wire {

inline constexpr std::size_t kHeaderSize = 4;
inline constexpr std::size_t kNewOrderSize = 20;
inline constexpr std::size_t kCancelSize = 8;
inline constexpr std::size_t kModifySize = 16;
inline constexpr std::size_t kEventSize = 24;

inline constexpr std::size_t kMaxMessageSize = 24;

// Client -> gateway.
struct Request {
    CommandType type;
    std::uint32_t order_id;
    Side side;             // new orders only
    OrderType order_type;  // new orders only
    std::int32_t price;    // new (limit, IOC) and modify
    std::uint32_t quantity;
};

// Gateway -> client.
struct Reply {
    EventType type;
    RejectReason reason;
    Side side;
    std::uint32_t order_id;
    std::uint32_t resting_id;
    std::int32_t price;
    std::uint32_t quantity;
};

// `out` must have room for kMaxMessageSize bytes. Returns the encoded size.
std::size_t encode(const Request& request, std::uint8_t* out);
std::size_t encode(const Reply& reply, std::uint8_t* out);

enum class DecodeResult {
    Ok,            // `consumed` bytes were used
    NeedMoreData,  // incomplete message
    Malformed,     // invalid; close the connection
};

// Decodes one message from the first `size` bytes at `data`.
DecodeResult decode(const std::uint8_t* data, std::size_t size, Request& request,
                    std::size_t& consumed);
DecodeResult decode(const std::uint8_t* data, std::size_t size, Reply& reply,
                    std::size_t& consumed);

}  // namespace ome::wire
