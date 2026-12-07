#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ome/order_pool.hpp"
#include "ome/types.hpp"

namespace ome {

// Open-addressing hash map from order ID to pool slot. Linear probing, load
// factor <= 0.5, backward-shift deletion (no tombstones).
class OrderIndex {
public:
    using Slot = OrderPool::Slot;

    OrderIndex() : table_(kInitialCapacity, Entry{0, OrderPool::kNone}) {}

    // Returns OrderPool::kNone if `id` is not present.
    Slot find(OrderId id) const {
        for (std::size_t at = home_of(id);; at = next(at)) {
            const Entry& entry = table_[at];
            if (entry.slot == OrderPool::kNone) {
                return OrderPool::kNone;  // empty slot ends the probe
            }
            if (entry.id == id) {
                return entry.slot;
            }
        }
    }

    bool contains(OrderId id) const { return find(id) != OrderPool::kNone; }

    // `id` must not already be present.
    void insert(OrderId id, Slot slot) {
        if ((size_ + 1) * 2 > table_.size()) {
            grow();  // keep load factor <= 0.5
        }
        place(id, slot);
        ++size_;
    }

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

        // Backward shift: move later entries of the probe chain into the hole, unless
        // that would place an entry before its home position.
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

    // Always a power of two.
    std::size_t capacity() const { return table_.size(); }

private:
    struct Entry {
        OrderId id;
        Slot slot;  // OrderPool::kNone marks an empty position
    };

    static constexpr std::size_t kInitialCapacity = 16;

    std::size_t mask() const { return table_.size() - 1; }
    std::size_t next(std::size_t at) const { return (at + 1) & mask(); }

    // Fibonacci hashing, so that sequential IDs do not cluster.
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
