#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

#include "ome/order_book.hpp"
#include "ome/replay.hpp"
#include "ome/types.hpp"

namespace ome {

// Messages carried by the engine's queues. `tag` is opaque to the engine and is
// copied from a command onto every event it produces.
struct CommandMessage {
    Command command;
    std::uint64_t tag;
};

struct EventMessage {
    Event event;
    std::uint64_t tag;
};

inline void cpu_pause() {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}

// Idle strategy: spin briefly, then yield.
inline void wait_a_moment(unsigned& idle_spins) {
    if (++idle_spins < 200) {
        cpu_pause();
    } else {
        std::this_thread::yield();
    }
}

// Runs an OrderBook on a dedicated thread between two bounded queues:
//
//   producer --commands--> matching thread --events--> consumer
//
// All matching happens on one thread in arrival order, so results are
// deterministic and the book needs no locking. `Queue` is SpscQueue or
// MutexQueue. One thread submits and one thread receives.
template <template <typename> class Queue>
class MatchingEngine {
public:
    explicit MatchingEngine(std::size_t queue_capacity = 65'536,
                            Price min_price = OrderBook::kDefaultMinPrice,
                            Price max_price = OrderBook::kDefaultMaxPrice)
        : input_(queue_capacity), output_(queue_capacity), book_(min_price, max_price) {}

    ~MatchingEngine() {
        // Drop uncollected events so the destructor cannot block.
        discard_output_.store(true, std::memory_order_release);
        request_stop();
        join();
    }

    MatchingEngine(const MatchingEngine&) = delete;
    MatchingEngine& operator=(const MatchingEngine&) = delete;

    void start() { thread_ = std::thread(&MatchingEngine::run, this); }

    // ---- Producer side ----------------------------------------------------

    // Returns false if the input queue is full.
    bool try_submit(const Command& command, std::uint64_t tag = 0) {
        return input_.try_push(CommandMessage{command, tag});
    }

    // Blocks while the input queue is full.
    void submit(const Command& command, std::uint64_t tag = 0) {
        unsigned idle_spins = 0;
        while (!try_submit(command, tag)) {
            wait_a_moment(idle_spins);
        }
    }

    // Finish everything already submitted, then exit. Call from the producer
    // after its last submit.
    void request_stop() { stop_requested_.store(true, std::memory_order_release); }

    // ---- Consumer side ----------------------------------------------------

    // Returns false if no event is ready.
    bool try_receive(EventMessage& message) { return output_.try_pop(message); }

    // True once the matching thread has exited. Events may still be queued.
    bool finished() const { return finished_.load(std::memory_order_acquire); }

    // Commands fully processed, with all of their events already queued.
    // Readable from any thread.
    std::uint64_t commands_processed() const { return processed_.load(std::memory_order_acquire); }

    // The matching thread cannot exit while the output queue is full, so drain
    // events until finished() before calling this.
    void join() {
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    // Only safe before start() or after join().
    const OrderBook& book() const { return book_; }

private:
    void run() {
        OrderBook::Events events;
        events.reserve(256);
        CommandMessage message{};
        unsigned idle_spins = 0;

        while (true) {
            if (input_.try_pop(message)) {
                idle_spins = 0;
                process(message, events);
            } else if (stop_requested_.load(std::memory_order_acquire)) {
                // stop is requested after the last submit, so one more sweep drains the queue.
                while (input_.try_pop(message)) {
                    process(message, events);
                }
                break;
            } else {
                wait_a_moment(idle_spins);
            }
        }
        finished_.store(true, std::memory_order_release);
    }

    void process(const CommandMessage& message, OrderBook::Events& events) {
        events.clear();
        apply(book_, message.command, events);
        for (const Event& event : events) {
            publish(EventMessage{event, message.tag});
        }
        // Single writer, so load + store is sufficient.
        processed_.store(processed_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
    }

    // Blocks while the output queue is full.
    void publish(const EventMessage& message) {
        unsigned idle_spins = 0;
        while (!output_.try_push(message)) {
            if (discard_output_.load(std::memory_order_acquire)) {
                return;  // shutting down
            }
            wait_a_moment(idle_spins);
        }
    }

    Queue<CommandMessage> input_;
    Queue<EventMessage> output_;
    OrderBook book_;

    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> discard_output_{false};
    std::atomic<bool> finished_{false};
    std::atomic<std::uint64_t> processed_{0};
    std::thread thread_;
};

}  // namespace ome
