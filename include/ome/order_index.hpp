#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ome/order_pool.hpp"
#include "ome/types.hpp"

namespace ome {

// Finds a waiting order's pool slot from its ID.
//
// This does the job std::unordered_map<OrderId, Slot> did, without asking the
// system for memory on every insert. std::unordered_map keeps each entry in
// its own separately allocated node and reaches it through a pointer. Here
// every entry sits directly inside one array, which is called open addressing:
//
//   - To insert, hash the ID to a starting position and walk forward until an
//     empty position is found (linear probing).
//   - To find, start at the same position and walk forward until the ID is
//     found, or an empty position shows it is not there.
//   - To erase, remove the entry and then slide later entries back to close
//     the gap, so a search never stops early at a hole (backward-shift
//     deletion). This avoids leaving "deleted" markers behind that would
//     slow every later search.
//
// The array is kept at most half full, so a walk is almost always one or two
// steps, and neighbouring positions share a cache line.
class OrderIndex {
public:
    using Slot = OrderPool::Slot;

    OrderIndex() : table_(kInitialCapacity, Entry{0, OrderPool::kNone}) {}

    // The slot recorded for `id`, or OrderPool::kNone if it is not present.
    Slot find(OrderId id) const {
        for (std::size_t at = home_of(id);; at = next(at)) {
            const Entry& entry = table_[at];
            if (entry.slot == OrderPool::kNone) {
                return OrderPool::kNone;  // reached a gap: not here
            }
            if (entry.id == id) {
                return entry.slot;
            }
        }
    }

    bool contains(OrderId id) const { return find(id) != OrderPool::kNone; }

    // Records `id` -> `slot`. The ID must not already be present, and `slot`
    // must be a real slot (not kNone, which marks an empty position).
    void insert(OrderId id, Slot slot) {
        if ((size_ + 1) * 2 > table_.size()) {
            grow();  // keep the table at most half full
        }
        place(id, slot);
        ++size_;
    }

    // Removes `id`. Returns false if it was not present.
    bool erase(OrderId id) {
        std::size_t hole = home_of(id);
        while (true) {
            if (table_[hole].slot == OrderPool::kNone) {
                return false;
            }
            if (table_[hole].id == id) {
                break;
            }
            hole = next(hole);
        }

        // Close the gap. Each entry after the hole is moved back into it,
        // unless that would put the entry before its own starting position,
        // where a search for it would never look.
        for (std::size_t at = next(hole); table_[at].slot != OrderPool::kNone; at = next(at)) {
            const std::size_t distance_from_home = (at - home_of(table_[at].id)) & mask();
            const std::size_t distance_from_hole = (at - hole) & mask();
            if (distance_from_home >= distance_from_hole) {
                table_[hole] = table_[at];
                hole = at;
            }
        }
        table_[hole].slot = OrderPool::kNone;
        --size_;
        return true;
    }

    std::size_t size() const { return size_; }

    // Number of positions in the table. Always a power of two.
    std::size_t capacity() const { return table_.size(); }

private:
    struct Entry {
        OrderId id;
        Slot slot;  // OrderPool::kNone marks an empty position
    };

    static constexpr std::size_t kInitialCapacity = 16;

    std::size_t mask() const { return table_.size() - 1; }
    std::size_t next(std::size_t at) const { return (at + 1) & mask(); }

    // Where the search for `id` starts.
    //
    // Order IDs are usually consecutive numbers, and using them directly would
    // pile entries into long unbroken runs. Multiplying by a large odd
    // constant (2^64 divided by the golden ratio, known as Fibonacci hashing)
    // spreads consecutive IDs evenly across the table. The table size is a
    // power of two, so reducing to a position is a bit mask, not a division.
    std::size_t home_of(OrderId id) const {
        const std::uint64_t mixed = id * 0x9E3779B97F4A7C15ULL;
        return static_cast<std::size_t>(mixed >> 32) & mask();
    }

    void place(OrderId id, Slot slot) {
        std::size_t at = home_of(id);
        while (table_[at].slot != OrderPool::kNone) {
            at = next(at);
        }
        table_[at] = Entry{id, slot};
    }

    // Doubles the table and re-inserts everything. This is the only time the
    // index asks for memory, and it stops once the table suits the book.
    void grow() {
        std::vector<Entry> old(table_.size() * 2, Entry{0, OrderPool::kNone});
        old.swap(table_);
        for (const Entry& entry : old) {
            if (entry.slot != OrderPool::kNone) {
                place(entry.id, entry.slot);
            }
        }
    }

    std::vector<Entry> table_;
    std::size_t size_ = 0;
};

}  // namespace ome
