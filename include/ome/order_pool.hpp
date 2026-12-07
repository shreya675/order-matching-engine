#pragma once

#include <cstdint>
#include <limits>
#include <vector>

#include "ome/types.hpp"

namespace ome {

// Slab storage for resting orders. Slots are recycled through a free list, so
// steady-state operation does not allocate. Each node carries prev/next slot
// indices, which makes every price level an intrusive doubly linked list.
class OrderPool {
public:
    using Slot = std::uint32_t;

    static constexpr Slot kNone = std::numeric_limits<Slot>::max();

    struct Node {
        Order order;
        Slot prev;  // towards the front of the level
        Slot next;  // towards the back; next free slot when unused
    };

    // May grow the underlying vector, which invalidates references to nodes.
    Slot allocate(const Order& order) {
        if (free_head_ == kNone) {
            nodes_.push_back(Node{order, kNone, kNone});
            return static_cast<Slot>(nodes_.size() - 1);
        }

        const Slot slot = free_head_;
        free_head_ = nodes_[slot].next;
        nodes_[slot] = Node{order, kNone, kNone};
        return slot;
    }

    // The slot must already be unlinked from its level.
    void release(Slot slot) {
        nodes_[slot].next = free_head_;
        free_head_ = slot;
    }

    Node& operator[](Slot slot) { return nodes_[slot]; }
    const Node& operator[](Slot slot) const { return nodes_[slot]; }

    // Slots ever created, in use or free.
    std::size_t capacity_used() const { return nodes_.size(); }

private:
    std::vector<Node> nodes_;
    Slot free_head_ = kNone;
};

}  // namespace ome
