#include "ome/wire.hpp"

namespace ome::wire {

namespace {

constexpr std::uint8_t kTypeNewOrder = 'N';
constexpr std::uint8_t kTypeCancel = 'C';
constexpr std::uint8_t kTypeModify = 'M';
constexpr std::uint8_t kTypeEvent = 'E';

// The numbers written on the wire are the enum values themselves, so the
// documented protocol depends on these never changing.
static_assert(static_cast<int>(Side::Buy) == 0 && static_cast<int>(Side::Sell) == 1);
static_assert(static_cast<int>(OrderType::Limit) == 0 &&
              static_cast<int>(OrderType::ImmediateOrCancel) == 1 &&
              static_cast<int>(OrderType::Market) == 2);
static_assert(static_cast<int>(EventType::Accepted) == 0 &&
              static_cast<int>(EventType::Rejected) == 1 &&
              static_cast<int>(EventType::Trade) == 2 &&
              static_cast<int>(EventType::Cancelled) == 3 &&
              static_cast<int>(EventType::Modified) == 4);
static_assert(static_cast<int>(RejectReason::None) == 0 &&
              static_cast<int>(RejectReason::ZeroQuantity) == 1 &&
              static_cast<int>(RejectReason::InvalidPrice) == 2 &&
              static_cast<int>(RejectReason::DuplicateId) == 3 &&
              static_cast<int>(RejectReason::UnknownOrder) == 4);

// ---- Little-endian reads and writes ----------------------------------------
//
// Fields are written one byte at a time rather than by copying a struct onto
// the wire. That keeps the format independent of how the compiler lays out
// structs (padding, alignment) and of the byte order of the machine.

void put_u16(std::uint8_t* at, std::uint16_t value) {
    at[0] = static_cast<std::uint8_t>(value & 0xFF);
    at[1] = static_cast<std::uint8_t>(value >> 8);
}

void put_u32(std::uint8_t* at, std::uint32_t value) {
    at[0] = static_cast<std::uint8_t>(value & 0xFF);
    at[1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    at[2] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
    at[3] = static_cast<std::uint8_t>(value >> 24);
}

std::uint16_t get_u16(const std::uint8_t* at) {
    return static_cast<std::uint16_t>(at[0] | (at[1] << 8));
}

std::uint32_t get_u32(const std::uint8_t* at) {
    return static_cast<std::uint32_t>(at[0]) | (static_cast<std::uint32_t>(at[1]) << 8) |
           (static_cast<std::uint32_t>(at[2]) << 16) | (static_cast<std::uint32_t>(at[3]) << 24);
}

void put_header(std::uint8_t* out, std::size_t length, std::uint8_t type) {
    put_u16(out, static_cast<std::uint16_t>(length));
    out[2] = type;
    out[3] = 0;
}

// Reads the header and checks it against `size`. On Ok, `length` and `type`
// describe a message that has fully arrived.
DecodeResult read_header(const std::uint8_t* data, std::size_t size, std::size_t& length,
                         std::uint8_t& type) {
    if (size < kHeaderSize) {
        return DecodeResult::NeedMoreData;
    }
    length = get_u16(data);
    type = data[2];
    return DecodeResult::Ok;
}

}  // namespace

// ---- Requests --------------------------------------------------------------

std::size_t encode(const Request& request, std::uint8_t* out) {
    switch (request.type) {
        case CommandType::New:
            put_header(out, kNewOrderSize, kTypeNewOrder);
            put_u32(out + 4, request.order_id);
            out[8] = static_cast<std::uint8_t>(request.side);
            out[9] = static_cast<std::uint8_t>(request.order_type);
            out[10] = 0;
            out[11] = 0;
            put_u32(out + 12, static_cast<std::uint32_t>(request.price));
            put_u32(out + 16, request.quantity);
            return kNewOrderSize;
        case CommandType::Cancel:
            put_header(out, kCancelSize, kTypeCancel);
            put_u32(out + 4, request.order_id);
            return kCancelSize;
        case CommandType::Modify:
            put_header(out, kModifySize, kTypeModify);
            put_u32(out + 4, request.order_id);
            put_u32(out + 8, static_cast<std::uint32_t>(request.price));
            put_u32(out + 12, request.quantity);
            return kModifySize;
    }
    return 0;
}

DecodeResult decode(const std::uint8_t* data, std::size_t size, Request& request,
                    std::size_t& consumed) {
    std::size_t length = 0;
    std::uint8_t type = 0;
    if (read_header(data, size, length, type) != DecodeResult::Ok) {
        return DecodeResult::NeedMoreData;
    }

    // The type decides the only length that is valid for it. Checking this
    // before waiting for more data means a bad header is rejected at once
    // instead of stalling the connection.
    std::size_t expected = 0;
    switch (type) {
        case kTypeNewOrder:
            expected = kNewOrderSize;
            break;
        case kTypeCancel:
            expected = kCancelSize;
            break;
        case kTypeModify:
            expected = kModifySize;
            break;
        default:
            return DecodeResult::Malformed;
    }
    if (length != expected) {
        return DecodeResult::Malformed;
    }
    if (size < length) {
        return DecodeResult::NeedMoreData;
    }

    request = Request{CommandType::New, get_u32(data + 4), Side::Buy, OrderType::Limit, 0, 0};
    if (type == kTypeNewOrder) {
        const std::uint8_t side = data[8];
        const std::uint8_t kind = data[9];
        if (side > 1 || kind > 2) {
            return DecodeResult::Malformed;
        }
        request.type = CommandType::New;
        request.side = static_cast<Side>(side);
        request.order_type = static_cast<OrderType>(kind);
        request.price = static_cast<std::int32_t>(get_u32(data + 12));
        request.quantity = get_u32(data + 16);
    } else if (type == kTypeCancel) {
        request.type = CommandType::Cancel;
    } else {
        request.type = CommandType::Modify;
        request.price = static_cast<std::int32_t>(get_u32(data + 8));
        request.quantity = get_u32(data + 12);
    }
    consumed = length;
    return DecodeResult::Ok;
}

// ---- Replies ---------------------------------------------------------------

std::size_t encode(const Reply& reply, std::uint8_t* out) {
    put_header(out, kEventSize, kTypeEvent);
    out[4] = static_cast<std::uint8_t>(reply.type);
    out[5] = static_cast<std::uint8_t>(reply.reason);
    out[6] = static_cast<std::uint8_t>(reply.side);
    out[7] = 0;
    put_u32(out + 8, reply.order_id);
    put_u32(out + 12, reply.resting_id);
    put_u32(out + 16, static_cast<std::uint32_t>(reply.price));
    put_u32(out + 20, reply.quantity);
    return kEventSize;
}

DecodeResult decode(const std::uint8_t* data, std::size_t size, Reply& reply,
                    std::size_t& consumed) {
    std::size_t length = 0;
    std::uint8_t type = 0;
    if (read_header(data, size, length, type) != DecodeResult::Ok) {
        return DecodeResult::NeedMoreData;
    }
    if (type != kTypeEvent || length != kEventSize) {
        return DecodeResult::Malformed;
    }
    if (size < length) {
        return DecodeResult::NeedMoreData;
    }

    const std::uint8_t event = data[4];
    const std::uint8_t reason = data[5];
    const std::uint8_t side = data[6];
    if (event > static_cast<std::uint8_t>(EventType::Modified) ||
        reason > static_cast<std::uint8_t>(RejectReason::UnknownOrder) || side > 1) {
        return DecodeResult::Malformed;
    }

    reply.type = static_cast<EventType>(event);
    reply.reason = static_cast<RejectReason>(reason);
    reply.side = static_cast<Side>(side);
    reply.order_id = get_u32(data + 8);
    reply.resting_id = get_u32(data + 12);
    reply.price = static_cast<std::int32_t>(get_u32(data + 16));
    reply.quantity = get_u32(data + 20);
    consumed = length;
    return DecodeResult::Ok;
}

}  // namespace ome::wire
