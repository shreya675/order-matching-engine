# Order Matching Engine

A limit order book and matching engine in C++17. It takes buy and sell orders,
matches them by **price-time priority**, and reports everything that happens
as a stream of events.

> Status: Phase 2 of 7 complete (full order handling). See the roadmap below.

## What it does today

- **Limit orders**: trade at the given price or better, then wait in the book
- **Market orders**: trade at whatever prices are available, never wait
- **Immediate-or-cancel orders**: trade at the given price or better, cancel the rest
- **Cancel** a waiting order in constant time
- **Modify** a waiting order's price or quantity, with correct queue-priority rules
- **Price priority**: the highest bid and lowest ask trade first
- **Time priority**: at the same price, the earliest order trades first
- **Event stream**: every accept, reject, trade, cancel and modify is reported in order
- **Replay tool**: run a text file of orders through the book and print the events

## Worked example

The book starts like this (prices in rupees):

| Bids (buyers) | | Asks (sellers) | |
|---|---|---|---|
| 100.00 | 50, then 30 | 100.50 | 40, then 25 |
| 99.50 | 40 | 101.00 | 60 |

A new order arrives: **buy 60 @ 100.50**.

1. It fills 40 from the first seller at 100.50 (that seller arrived first).
2. It fills the remaining 20 from the second seller at 100.50.
3. The second seller keeps 5 in the book. The buyer is fully filled.

`ome_demo` runs this and then shows a market order, an immediate-or-cancel
order, a modify and a cancel against the same book.

## Build and run

You need CMake 3.16+ and a C++17 compiler (GCC, Clang or MSVC).

```bash
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure        # all tests
./build/ome_demo                                  # walkthrough
./build/ome_replay tests/data/basic_scenario.txt  # replay a file of orders
```

The first configure downloads GoogleTest, so it needs an internet connection.

To build with memory-error and undefined-behaviour checks (GCC/Clang):

```bash
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug -DOME_SANITIZE=ON
cmake --build build-debug
ctest --test-dir build-debug --output-on-failure
```

## Command and event format

`ome_replay` reads one command per line. Prices are in ticks (paise), so
`10050` means Rs 100.50.

```
NEW <id> <BUY|SELL> LIMIT <price> <quantity>
NEW <id> <BUY|SELL> IOC <price> <quantity>
NEW <id> <BUY|SELL> MARKET <quantity>
CANCEL <id>
MODIFY <id> <new price> <new quantity>
```

For example, this input:

```
NEW 1 SELL LIMIT 10000 10
NEW 2 BUY IOC 10000 15
```

produces these events:

```
ACCEPTED id=1 side=SELL price=10000 qty=10
ACCEPTED id=2 side=BUY price=10000 qty=15
TRADE incoming=2 resting=1 price=10000 qty=10
CANCELLED id=2 qty=5
```

## How it is tested

| Test | What it checks |
|---|---|
| Unit tests (`order_book_test.cpp`) | One behaviour each: fills, priority, each order type, cancel, modify, rejects |
| Replay tests (`replay_test.cpp`) | The text format, and that a scenario file produces exactly the expected event file |
| Differential test (`differential_test.cpp`) | 100,000 random commands produce exactly the same events as a second, deliberately simple implementation |

The differential test is the safety net for later phases. When the data
structures are replaced with faster ones, it proves the behaviour is unchanged.

## Layout

```
include/ome/types.hpp          orders, events and the basic types
include/ome/order_book.hpp     OrderBook interface
include/ome/replay.hpp         text format for commands and events
src/order_book.cpp             matching, resting, cancel and modify logic
src/replay.cpp                 parsing commands, formatting events
src/main.cpp                   ome_demo
src/replay_main.cpp            ome_replay
tests/                         unit, replay and differential tests
tests/data/                    scenario file and its expected output
```

## Design notes

**Prices are integers.** A price is a whole number of ticks (paise), so
Rs 100.50 is stored as `10050`. Integers compare exactly; floating-point
prices can differ in the last bit and split one price level into two.

**Each side is a sorted map of price levels.** Bids sort from the highest
price down and asks from the lowest price up, so the best price on either side
is always the first element. Finding or creating a level is O(log L) for L
price levels.

**Each price level is a FIFO list.** New orders join the back and fills come
from the front, which is what gives time priority.

**Cancel is O(1) after the lookup.** A hash map from order ID to the order's
position in its list means a cancel does not search the book. `std::list` is
used because its iterators stay valid when other orders are added or removed.

**Trades happen at the resting order's price.** If a seller is waiting at 100
and a buyer arrives willing to pay 105, they trade at 100.

**Modify follows exchange queue rules.** Reducing an order's quantity at the
same price keeps its place in the queue, because it disadvantages nobody
behind it. Changing the price or increasing the quantity is treated as
cancel-and-replace: the order goes to the back of the queue at its new price,
and trades immediately if that price crosses the other side.

**Events go into a list the caller owns.** Each operation appends to a
`std::vector<Event>` passed in by the caller, who can clear and reuse it, so
reporting events does not require a fresh allocation per order.

These are the simple, correct choices. Phase 4 replaces several of them with
faster structures and records the measured difference.

## Roadmap

- [x] Phase 0: project setup (CMake, GoogleTest, CI)
- [x] Phase 1: basic order book (limit orders, matching, cancel)
- [x] Phase 2: market orders, immediate-or-cancel, modify, event stream, replay
- [ ] Phase 3: benchmark harness (throughput, latency percentiles)
- [ ] Phase 4: optimisation (flat price array, memory pool, intrusive lists)
- [ ] Phase 5: lock-free SPSC queue and multi-threaded pipeline
- [ ] Phase 6: TCP gateway with a binary protocol (optional)
- [ ] Phase 7: results write-up
