#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

#include "ome/order_book.hpp"
#include "ome/replay.hpp"
#include "ome/types.hpp"

namespace ome {

// What travels through the engine's queues.
//
// `tag` is any number the sender wants to attach to a command. The engine
// does not look at it; it copies it onto every event that command produces,
// so the receiver can tell which command an event belongs to. A benchmark
// uses it to carry the time the command was sent.
struct CommandMessage {
    Command command;
    std::uint64_t tag;
};

struct EventMessage {
    Event event;
    std::uint64_t tag;
};

// Tells the processor this thread is in a short wait, which saves power and
// lets a sibling hyper-thread run. Does nothing on other processors.
inline void cpu_pause() {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}

// What a thread does while it has nothing to do. It spins briefly, because
// work usually arrives within nanoseconds and going to sleep would take far
// longer than that. If nothing arrives for a while it starts letting other
// threads use the core.
inline void wait_a_moment(unsigned& idle_spins) {
    if (++idle_spins < 200) {
        cpu_pause();
    } else {
        std::this_thread::yield();
    }
}

// The order book running on its own thread, fed by one queue and reporting
// through another:
//
//     producer thread  --commands-->  matching thread  --events-->  consumer thread
//
// Why split it up. Receiving orders (network, parsing) and publishing results
// (network, logging) are slow and unpredictable compared with matching. If
// one thread did all three, a slow write would delay every order behind it.
// With queues between the stages, the matching thread never waits on input
// or output work; it only moves items between two rings in memory.
//
// Why one matching thread. All matching happens on a single thread, in the
// order commands were queued. That keeps results deterministic (the same
// input always gives the same trades) and means the book itself needs no
// locks at all.
//
// `Queue` is the queue template to use: SpscQueue for the lock-free version,
// MutexQueue for the lock-based one. Both queues are bounded, which gives
// back-pressure: when a stage falls behind, the stage feeding it is made to
// wait instead of memory growing without limit.
//
// Threading rules: one thread submits, one thread receives. They may be the
// same thread or different ones.
template <template <typename> class Queue>
class MatchingEngine {
public:
    explicit MatchingEngine(std::size_t queue_capacity = 65'536,
                            Price min_price = OrderBook::kDefaultMinPrice,
                            Price max_price = OrderBook::kDefaultMaxPrice)
        : input_(queue_capacity), output_(queue_capacity), book_(min_price, max_price) {}

    ~MatchingEngine() {
        // A destructor must not hang, so events nobody collected are dropped.
        discard_output_.store(true, std::memory_order_release);
        request_stop();
        join();
    }

    MatchingEngine(const MatchingEngine&) = delete;
    MatchingEngine& operator=(const MatchingEngine&) = delete;

    // Starts the matching thread. Call once.
    void start() { thread_ = std::thread(&MatchingEngine::run, this); }

    // ---- Producer side (one thread) --------------------------------------

    // Queues a command. Returns false, without waiting, if the input queue
    // is full.
    bool try_submit(const Command& command, std::uint64_t tag = 0) {
        return input_.try_push(CommandMessage{command, tag});
    }

    // Queues a command, waiting for room if the input queue is full.
    void submit(const Command& command, std::uint64_t tag = 0) {
        unsigned idle_spins = 0;
        while (!try_submit(command, tag)) {
            wait_a_moment(idle_spins);
        }
    }

    // Tells the matching thread to finish everything already submitted and
    // then exit. Call it from the producer thread, after its last submit.
    // Returns immediately; use finished() or join() to know when it is done.
    void request_stop() { stop_requested_.store(true, std::memory_order_release); }

    // ---- Consumer side (one thread) --------------------------------------

    // Takes the next event. Returns false, without waiting, if none is ready.
    bool try_receive(EventMessage& message) { return output_.try_pop(message); }

    // True once the matching thread has processed every command and exited.
    // Events may still be waiting in the output queue after this.
    bool finished() const { return finished_.load(std::memory_order_acquire); }

    // How many commands the matching thread has completely dealt with, all of
    // their events already queued for the consumer. Safe to read from any
    // thread. A caller that knows how many commands it has submitted can use
    // this to tell whether any are still in progress.
    std::uint64_t commands_processed() const { return processed_.load(std::memory_order_acquire); }

    // ---- Shutdown ---------------------------------------------------------

    // Waits for the matching thread to exit. The matching thread cannot exit
    // while the output queue is full, so keep receiving until finished() is
    // true before calling this, unless the output queue is known to have room.
    void join() {
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    // The book itself. Only safe to use before start() or after join().
    const OrderBook& book() const { return book_; }

private:
    // The matching thread's loop.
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
                // The producer sets the flag after its last submit, so one
                // more sweep is guaranteed to see anything it queued.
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
        // Only this thread writes the counter, so a plain load-then-store is
        // enough; it does not need an atomic increment.
        processed_.store(processed_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
    }

    // Queues an event, waiting if the consumer has fallen behind.
    void publish(const EventMessage& message) {
        unsigned idle_spins = 0;
        while (!output_.try_push(message)) {
            if (discard_output_.load(std::memory_order_acquire)) {
                return;  // shutting down with nobody listening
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
