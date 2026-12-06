# Order Matching Engine

A limit order book and matching engine in C++17. It takes buy and sell orders,
matches them by **price-time priority**, and keeps unmatched orders waiting in
the book.

> Status: Phase 1 of 7 complete (basic order book). See the roadmap below.

## What it does today

- Limit orders: "buy/sell up to N at this price or better"
- Price priority: the highest bid and lowest ask trade first
- Time priority: at the same price, the earliest order trades first
- Partial fills: the unfilled part of an order waits in the book
- Cancel: remove a waiting order in constant time
- Rejects zero-quantity orders and duplicate order IDs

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

Run `ome_demo` to see exactly this.

## Build and run

You need CMake 3.16+ and a C++17 compiler (GCC, Clang or MSVC).

```bash
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure   # unit tests
./build/ome_demo                             # worked example
```

With Visual Studio's compiler the programs land in a `Release` or `Debug`
subfolder, so use `cmake --build build --config Release`,
`ctest --test-dir build -C Release` and `build\Release\ome_demo.exe`.

The first configure downloads GoogleTest, so it needs an internet connection.

To build with memory-error and undefined-behaviour checks (GCC/Clang):

```bash
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug -DOME_SANITIZE=ON
cmake --build build-debug
ctest --test-dir build-debug --output-on-failure
```

## Layout

```
include/ome/types.hpp        Order, Trade, Side, price and quantity types
include/ome/order_book.hpp   OrderBook interface
src/order_book.cpp           matching, resting and cancel logic
src/main.cpp                 demo program
tests/order_book_test.cpp    unit tests (GoogleTest)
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

These are the simple, correct choices. Phase 4 replaces several of them with
faster structures and records the measured difference.

## Roadmap

- [x] Phase 0: project setup (CMake, GoogleTest, CI)
- [x] Phase 1: basic order book (limit orders, matching, cancel)
- [ ] Phase 2: market orders, immediate-or-cancel, modify, event stream
- [ ] Phase 3: benchmark harness (throughput, latency percentiles)
- [ ] Phase 4: optimisation (flat price array, memory pool, intrusive lists)
- [ ] Phase 5: lock-free SPSC queue and multi-threaded pipeline
- [ ] Phase 6: TCP gateway with a binary protocol (optional)
- [ ] Phase 7: results write-up
