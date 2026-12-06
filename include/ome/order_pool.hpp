#pragma once

#include <cstdint>
#include <limits>
#include <vector>

#include "ome/types.hpp"

namespace ome {

// Storage for waiting orders that does not ask the system for memory every
// time an order arrives.
//
// The simple approach, one `new` per order and one `delete` when it leaves,
// costs far more than the matching itself: profiling showed about a third of
// all instructions being spent inside malloc and free. A pool avoids that. It
// holds every order in one growing array and recycles the slots: when an
// order leaves, its slot goes on a free list, and the next order to arrive
// takes it. Once the pool has grown to the size the book needs, no more
// memory is requested at all.
//
// Each slot also carries `prev` and `next`, so the orders at one price can be
// chained into a queue without a separate list node. This is called an
// intrusive list: the links live inside the element instead of around it.
// Slots are referred to by index rather than by pointer, because an index
// stays valid when the array grows and moves, and is half the size.
class OrderPool {
public:
    using Slot = std::uint32_t;

    // "No slot": marks the end of a queue or of the free list.
    static constexpr Slot kNone = std::numeric_limits<Slot>::max();

    struct Node {
        Order order;
        Slot prev;  // the order ahead of this one in its price level's queue
        Slot next;  // the order behind it; for an unused slot, the next unused slot
    };

    // Stores a copy of `order` and returns the slot it was given.
    // This can grow the array, which moves every Node. Do not keep a Node&
    // or Order& from before this call and use it afterwards.
    Slot allocate(const Order& order) {
        if (free_head_ == kNone) {
            nodes_.push_back(Node{order, kNone, kNone});
            return static_cast<Slot>(nodes_.size() - 1);
        }

        // Reuse the most recently released slot. It was touched a moment ago,
        // so it is likely to still be in the processor's cache.
        const Slot slot = free_head_;
        free_head_ = nodes_[slot].next;
        nodes_[slot] = Node{order, kNone, kNone};
        return slot;
    }

    // Returns a slot to the pool. The caller must already have unlinked it
    // from any queue.
    void release(Slot slot) {
        nodes_[slot].next = free_head_;
        free_head_ = slot;
    }

    Node& operator[](Slot slot) { return nodes_[slot]; }
    const Node& operator[](Slot slot) const { return nodes_[slot]; }

    // Number of slots ever created (in use or free). Does not shrink.
    std::size_t capacity_used() const { return nodes_.size(); }

private:
    std::vector<Node> nodes_;
    Slot free_head_ = kNone;
};

}  // namespace ome
