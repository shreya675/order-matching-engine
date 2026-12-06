# Order Matching Engine

A limit order book and matching engine in C++17. It takes buy and sell orders,
matches them by **price-time priority**, and reports everything that happens
as a stream of events.

> Status: Phase 4 of 7 in progress (optimisation, step 2 of 3 done). See the roadmap below.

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
- **Benchmark**: measure throughput and per-order latency on a realistic order stream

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

You need CMake 3.16+ and a C++17 compiler. It is built and tested with GCC
and Clang on Linux (including WSL); other compilers are untested.

```bash
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure        # all tests
./build/ome_demo                                  # walkthrough
./build/ome_replay tests/data/basic_scenario.txt  # replay a file of orders
./build/ome_bench                                 # benchmark (takes a few seconds)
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

## Benchmark

`ome_bench` generates a stream of orders, runs it through the book, and
reports how fast the book handled it.

```bash
./build/ome_bench                       # 2,000,000 commands, book of about 10,000 orders
./build/ome_bench --commands 5000000    # a longer run
./build/ome_bench --depth 100000        # a deeper book
./build/ome_bench --seed 7              # a different, equally repeatable, stream
```

Always benchmark a normal (Release) build. The program prints a warning if it
was built without optimisation or with sanitizers.

**What it measures**

- **Throughput**: commands per second, timing the whole stream with one start
  and one stop. Repeated five times; the median is the headline figure.
- **Latency**: the time taken by each individual command, reported as
  percentiles. p50 is the typical command, p99 the slowest 1 in 100, and p99.9
  the slowest 1 in 1,000. Tail latency matters in trading systems because one
  slow order can miss its price.

The two are measured in separate passes, because timing every command adds
two clock reads per command and would lower the throughput figure. The cost of
those clock reads is measured and printed alongside the latencies.

**What the order stream looks like**

The stream is shaped like real market activity rather than uniform noise:

| Command | Share | Behaviour |
|---|---|---|
| New limit order | about 46% | Priced away from the market, so it waits in the book |
| Cancel | about 41% | Most waiting orders are cancelled, not traded |
| Immediate-or-cancel | about 6% | Priced through the market, trades at once |
| Modify | about 5% | Half change quantity, half move to a new price |
| Market order | about 3% | Trades at once at any price |

A fair value drifts up and down, quotes are placed around it, and aggressive
orders push the book towards it, so the best price levels are emptied and
re-created throughout the run. The number of waiting orders stays close to the
chosen depth. Measurement starts only after the book has been filled.

The same seed always produces exactly the same stream. The program also prints
a checksum of every event produced, so two builds that print the same checksum
are known to have behaved identically. That is how the optimised versions in
Phase 4 are shown to be faster without being different.

**Baseline results**

These are the numbers for the first version, which used `std::map`,
`std::list` and `std::unordered_map`, before any optimisation. The
optimisation log below is measured against them.

Machine: 12th Gen Intel Core i3-1220P, WSL2 (Ubuntu), GCC 15.2.0, Release
build, single thread. Workload: the default (2,000,000 commands, about 10,000 orders
in the book, seed 42, checksum `d0dcbb1111e1afb8`).

| Throughput | Commands per second |
|---|---|
| Median of 5 runs | 8,813,661 |
| Best run | 8,915,717 |
| Worst run | 8,110,057 |

| Latency (nanoseconds) | p50 | p90 | p99 | p99.9 |
|---|---|---|---|---|
| All commands | 136 | 197 | 318 | 596 |
| New limit order | 120 | 162 | 279 | 582 |
| New IOC order | 105 | 197 | 335 | 629 |
| New market order | 109 | 199 | 333 | 541 |
| Cancel | 157 | 200 | 278 | 577 |
| Modify | 225 | 304 | 402 | 757 |

Each latency figure includes about 21 ns spent reading the clock. The slowest
single command in the run took 459 microseconds. Outliers of that size are
most likely the operating system pausing the program or a slow memory
allocation rather than the matching logic; Phase 4 investigates.

## Optimisation log

Each optimisation follows the same routine: profile to find the most expensive
thing, change only that, confirm the checksum is unchanged, then measure. The
raw benchmark output for every step is kept in `bench/results/`.

### Where the time went

The baseline was profiled with Callgrind, which counts the processor
instructions executed by each function, on a 400,000-command stream. It
averaged 502 instructions per command:

| Share | Instructions per command | Spent on |
|---|---|---|
| 34% | 171 | Memory allocation (`malloc` and `free`) |
| 21% | 105 | The matching logic itself |
| 17% | 86 | Looking up orders by ID (`std::unordered_map`) |
| 13% | 66 | Finding price levels (`std::map`) |
| 11% | 57 | Appending to the event list |
| 4% | 18 | Order queues and everything else |

The matching logic was a fifth of the work. The largest single cost was
memory allocation: every order that waited in the book needed two allocations
(a `std::list` node and a hash-map node) and two matching frees when it left.

### Step 1: order pool and intrusive queues

**Change.** Waiting orders now live in a pool: one array whose slots are
recycled as orders leave and arrive (`include/ome/order_pool.hpp`). Each slot
carries `prev` and `next` links, so the queue at a price level is threaded
through the orders themselves instead of through separately allocated
`std::list` nodes. A price level shrinks to two indices: the front and the
back of its queue.

**Why it helps.** Once the pool has grown to the size the book needs, placing
an order takes a slot off the free list instead of calling `malloc`, and the
orders sit next to each other in memory rather than scattered across the heap.

**Effect on the profile.** Instructions per command fell from 502 to 428.
Allocation fell from 171 to 86, exactly half, because the hash map still
allocates one node per order. That is the next target.

### Step 2: flat hash table for order IDs

**Change.** The map from order ID to pool slot was a `std::unordered_map`,
which keeps every entry in its own allocated node. It is now an
open-addressing table (`include/ome/order_index.hpp`): all entries sit
directly in one array, a lookup hashes the ID to a starting position and walks
forward until it finds the ID or an empty position, and the array is kept at
most half full so the walk is nearly always one or two steps.

Two details matter:

- **Hashing.** Order IDs are consecutive numbers, which would pile up in long
  runs if used directly. Each ID is multiplied by a large odd constant
  (Fibonacci hashing) to spread neighbours evenly across the table.
- **Erasing.** Removing an entry slides the following entries back to close
  the gap (backward-shift deletion), so no "deleted" markers accumulate and
  lookups stay short however long the engine runs.

**Why it helps.** Placing or cancelling an order no longer allocates or frees
anything, and a lookup touches one or two neighbouring array positions instead
of following pointers to scattered nodes.

**Effect on the profile.** Instructions per command fell from 428 to 325.
Allocation fell from 86 to 1 (what remains is `std::map` creating a node when
a new price level appears), and simulated data-cache misses fell by 27%.

## How it is tested

| Test | What it checks |
|---|---|
| Unit tests (`order_book_test.cpp`) | One behaviour each: fills, priority, each order type, cancel, modify, rejects |
| Replay tests (`replay_test.cpp`) | The text format, and that a scenario file produces exactly the expected event file |
| Differential test (`differential_test.cpp`) | 100,000 random commands produce exactly the same events as a second, deliberately simple implementation |
| Pool tests (`order_pool_test.cpp`) | Slots are recycled, reused slots start clean, and the pool stops growing once it is recycling |
| Index tests (`order_index_test.cpp`) | The hash table stays in agreement with `std::unordered_map` through 400,000 random inserts and erases |
| Workload tests (`workload_test.cpp`) | The benchmark's order generator is repeatable and produces the mix it claims: orders trade, prices move, the book stays near its target depth |

The differential test is the safety net for later phases. When the data
structures are replaced with faster ones, it proves the behaviour is unchanged.

## Layout

```
include/ome/types.hpp          orders, events and the basic types
include/ome/order_book.hpp     OrderBook interface
include/ome/order_pool.hpp     recycled storage for waiting orders
include/ome/order_index.hpp    hash table from order ID to pool slot
include/ome/replay.hpp         text format for commands and events
src/order_book.cpp             matching, resting, cancel and modify logic
src/replay.cpp                 parsing commands, formatting events
src/main.cpp                   ome_demo
src/replay_main.cpp            ome_replay
bench/workload.hpp, .cpp       generator of realistic order streams
bench/benchmark.cpp            ome_bench
bench/results/                 saved benchmark output for each optimisation step
tests/                         unit, replay, differential and workload tests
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

**Each price level is a FIFO queue.** New orders join the back and fills come
from the front, which is what gives time priority. The queue is an intrusive
doubly linked list through the order pool (see the optimisation log).

**Cancel is O(1).** A hash table from order ID to the order's pool slot means
a cancel does not search the book, and the order's own links let it be removed
from the middle of its queue directly.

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

The first version used the simplest correct structures throughout
(`std::map`, `std::list`, `std::unordered_map`). Phase 4 replaces them one at
a time and records what each change gained.

## Roadmap

- [x] Phase 0: project setup (CMake, GoogleTest, CI)
- [x] Phase 1: basic order book (limit orders, matching, cancel)
- [x] Phase 2: market orders, immediate-or-cancel, modify, event stream, replay
- [x] Phase 3: benchmark harness and baseline results
- [ ] Phase 4: optimisation (flat price array, memory pool, intrusive lists)
- [ ] Phase 5: lock-free SPSC queue and multi-threaded pipeline
- [ ] Phase 6: TCP gateway with a binary protocol (optional)
- [ ] Phase 7: results write-up
