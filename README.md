# Order Matching Engine

A limit order book and matching engine in C++17. It takes buy and sell orders,
matches them by **price-time priority**, and reports everything that happens
as a stream of events.

> Status: Phase 6 of 7 complete. See the roadmap below.

## What it does today

- **Limit orders**: trade at the given price or better, then wait in the book
- **Market orders**: trade at whatever prices are available, never wait
- **Immediate-or-cancel orders**: trade at the given price or better, cancel the rest
- **Cancel** a waiting order in constant time
- **Modify** a waiting order's price or quantity, with correct queue-priority rules
- **Price priority**: the highest bid and lowest ask trade first
- **Price band**: each book accepts prices in a fixed range and refuses orders outside it
- **Time priority**: at the same price, the earliest order trades first
- **Event stream**: every accept, reject, trade, cancel and modify is reported in order
- **Replay tool**: run a text file of orders through the book and print the events
- **Benchmark**: measure throughput and per-order latency on a realistic order stream
- **Multi-threaded pipeline**: the book runs on its own thread between two lock-free queues
- **TCP gateway**: clients connect over the network and trade using a compact binary protocol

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
./build/ome_pipeline_bench                        # three-thread pipeline benchmark
./build/ome_netbench                              # benchmark over a TCP connection
```

The first configure downloads GoogleTest, so it needs an internet connection.

To build with memory-error and undefined-behaviour checks (GCC/Clang):

```bash
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug -DOME_SANITIZE=ON
cmake --build build-debug
ctest --test-dir build-debug --output-on-failure
```

To build with ThreadSanitizer, which detects data races between threads:

```bash
cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=Debug -DOME_TSAN=ON
cmake --build build-tsan
ctest --test-dir build-tsan --output-on-failure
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

Results for the first version and for every optimised version are in the
optimisation log below.

## Optimisation log

Each optimisation follows the same routine: profile to find the most expensive
thing, change only that, confirm the checksum is unchanged, then measure.

### Results

The first version used the simplest correct structures: `std::map` for price
levels, `std::list` for the queue at each price, and `std::unordered_map` to
find orders by ID. Three changes replaced them one at a time.

| Version | Commands per second | vs baseline | p50 | p99 | p99.9 |
|---|---|---|---|---|---|
| Baseline | 4,118,678 | 1.00x | 204 ns | 821 ns | 2,980 ns |
| Step 1: order pool | 4,720,858 | 1.15x | 198 ns | 689 ns | 2,517 ns |
| Step 2: flat order index | 5,300,791 | 1.29x | 170 ns | 454 ns | 1,562 ns |
| Step 3: price ladder | 12,853,386 | 3.12x | 109 ns | 332 ns | 1,294 ns |

The final version processes 3.1 times as many commands per second as the
baseline. The typical command takes about half as long, and the slowest 1 in
100 takes 40% of the time it did.

How these were measured: all four versions were rebuilt from Git history and
run in turn in one session by `bench/compare.sh` (described below), on a 12th
Gen Intel Core i3-1220P laptop under WSL2 (Ubuntu) with GCC 15.2.0, Release
build, single thread. Each figure is the median of five rounds on the default
workload (2,000,000 commands, about 10,000 orders in the book, seed 42).
Latencies are per command and include about 20 ns for reading the clock. Every
version printed the same checksum, `d0dcbb1111e1afb8`, so all four made
exactly the same trades. The full output is in
`bench/results/comparison.md`.

**Read the ratios, not the absolute numbers.** A laptop's speed changes with
its power mode, temperature and background load. On this machine the baseline
alone has measured anywhere from 4.1 to 8.8 million commands per second in
different sessions (`bench/results/00-baseline.txt` is one of the faster
ones). The versions are only comparable within a single session, which is why
the table above comes from one.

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

### Step 3: price levels in an array

**Change.** Each side of the book kept its price levels in a `std::map`, a
balanced tree. Reaching a level meant walking about eight tree nodes, and a
level appearing or emptying meant allocating or freeing a node and
rebalancing the tree. Now every price in the book's band has a fixed place in
an array (`include/ome/price_ladder.hpp`), so reaching a level is one
subtraction and one array access.

An array cannot directly answer "what is the best price that has orders?", so
two things do:

- The current best level is remembered, so the common case costs nothing.
- A bitmap holds one bit per price, set when that level has orders. When the
  best level empties, the next one is found by scanning the bitmap 64 prices
  at a time, using a single processor instruction per 64-bit word.

This requires knowing the range of valid prices in advance. The book now
takes a price band when it is created and refuses limit prices outside it,
which is also how real exchanges behave: each instrument has a daily price
band.

**Why it helps.** A tree walk is a chain of memory reads where each address
depends on the previous read, and each read is likely to miss the cache. The
array replaces that chain with a single read at a known address, and the
levels near the market sit next to each other in memory.

**Effect on the profile.** Instructions per command fell from 325 to 238, and
no memory is allocated per command at all. Simulated data-cache read misses
are now half the baseline's.

**A lesson from this step.** In the baseline profile `std::map` accounted for
only 13% of instructions, yet removing it gave the largest speed-up of the
three steps. Instruction counts understate the cost of pointer chasing,
because a cache miss costs far more time than the instruction that causes it.

### Comparing the versions fairly

A single run on a laptop can vary by 20% with temperature and background
activity, so the versions are compared by `bench/compare.sh`. It rebuilds each
one from Git history with identical settings, runs them in turn for several
rounds so they all see the same conditions, reports the median of every
figure, and checks that all versions print the same checksum.

```bash
bash bench/compare.sh
```

## Multi-threaded pipeline

In a real system, orders arrive over a network and results are sent back out.
Both are slow and unpredictable next to matching. If one thread did
everything, a slow network write would delay every order behind it. So the
engine (`include/ome/engine.hpp`) splits the work across three threads joined
by two queues:

```
producer thread  --commands-->  matching thread  --events-->  consumer thread
```

The matching thread does nothing but take a command from one queue, run it
through the order book, and put the resulting events on the other.

**One matching thread, on purpose.** All matching happens on a single thread
in the order commands were queued. The same input therefore always produces
the same trades, and the order book needs no locks at all.

**Bounded queues.** Each queue has a fixed capacity. When a stage falls
behind, the stage feeding it has to wait, rather than memory growing without
limit. This is called back-pressure.

### The lock-free queue

Each queue has exactly one thread writing and one thread reading, which
allows a design with no locks (`include/ome/spsc_queue.hpp`, where SPSC means
single producer, single consumer):

- **A ring of slots and two counters.** `tail_` counts items pushed and is
  written only by the producer. `head_` counts items popped and is written
  only by the consumer. Because each counter has a single writer, neither
  thread can overwrite the other's update.
- **Atomics with release and acquire ordering.** The producer writes the item
  first and then publishes the new `tail_` with a release store. The consumer
  reads `tail_` with an acquire load. That pairing guarantees the consumer
  never sees the new count without also seeing the finished item.
- **Each counter on its own cache line.** If the two counters shared a cache
  line, every write by one thread would force the other core to reload the
  line, although the threads never touch the same variable. This is false
  sharing. `alignas(64)` keeps them apart.
- **Cached copies of the other side's counter.** The producer only needs to
  know that there is room, not the exact `head_`. It keeps its last known
  value and re-reads the real one only when the queue looks full, and the
  consumer does the same with `tail_`. In steady flow most operations touch
  only the thread's own cache line.

For comparison there is a queue with the same interface and storage that
protects everything with one `std::mutex` (`include/ome/mutex_queue.hpp`).
The engine is a template over the queue type, so the two pipelines differ in
nothing else.

### Checking for data races

A lock-free structure can be wrong in ways that ordinary tests never notice.
As an experiment, the queue's counters were changed from `std::atomic` to
plain variables: the queue's own tests still passed, and only ThreadSanitizer
reported the data races. The queue tests, the engine tests and the pipeline
benchmark have therefore all been run under ThreadSanitizer as well, and it
reports no races.

### Pipeline benchmark

```bash
./build/ome_pipeline_bench
./build/ome_pipeline_bench --rate 200000    # latency test at a lower rate
```

It runs the same workload as `ome_bench` through the pipeline, once with the
lock-free queue and once with the mutex queue, taking turns so both see the
same conditions. It reports end-to-end throughput, and end-to-end latency
with commands sent at a steady rate. Latency is timed from when each command
was due to be sent, not when it actually was, so a stall counts against every
command it delays. Every run is also checked, event by event, against the
checksum of the single-threaded book.

The pipeline keeps three threads busy, so it needs at least three processors
to give meaningful numbers.

### Pipeline results

One run of `ome_pipeline_bench` on the same laptop (12th Gen Intel Core
i3-1220P, WSL2, GCC 15.2.0, Release build; full output in
`bench/results/04-pipeline.txt`). The two pipelines are identical except for
the queue.

| | Lock-free queue | Mutex queue |
|---|---|---|
| Throughput, median of 5 runs | 4,666,488 commands/s | 688,064 commands/s |
| Latency at 500,000 commands/s, p50 | 881 ns | 194,374 ns |
| Latency, p90 | 0.57 ms | 4.26 ms |
| Latency, p99 | 6.86 ms | 18.20 ms |

With the lock-free queue the pipeline carries 6.8 times as many commands per
second, and the typical command gets its first response in under a
microsecond instead of about 0.2 milliseconds. Every run delivered exactly the
events of the single-threaded book, in the same order.

Two things about these numbers need explaining.

**The pipeline is slower than the single-threaded book.** `ome_bench`
measured 12.9 million commands per second on one thread the same afternoon;
the pipeline manages 4.7 million. That is expected. Handing a command from one
processor core to another means moving cache lines between cores, and that
costs more than matching the command does. The pipeline is not there to raise
the in-memory figure. It is there so that slow, unpredictable work such as
network input and output cannot delay the matching thread.

**The slowest commands took milliseconds.** From the 90th percentile upwards
the latencies are in milliseconds for both queues. In testing, the same
pattern appeared at lower sending rates and with different idle strategies,
which points to the operating system and hypervisor pausing the busy threads
rather than to the queues: a pause of a few milliseconds delays every command
that was due during it, and the benchmark deliberately counts that delay. The
median is the figure that reflects the code. A production system would pin
each thread to a core reserved for it.

## Network gateway

The gateway (`include/ome/gateway.hpp`) puts the engine behind a TCP server,
so that separate programs can connect to it and trade, the way a broker's
system connects to an exchange. It needs Linux, because it uses `epoll`.

```
clients  <--TCP-->  I/O thread  --commands-->  matching thread
                        ^                           |
                        +---------events------------+
```

### Trying it

In one terminal, start the server:

```bash
./build/ome_gateway --port 9000
```

In another, send it a file of orders:

```bash
./build/ome_send --port 9000 tests/data/basic_scenario.txt
```

`ome_send` reads the same text commands as `ome_replay`, sends each one to the
server in binary, and prints the events that come back. For this file the
output is identical to `tests/data/basic_scenario.expected`: the same results
as calling the book directly, now from another process over a socket.

### One thread for every connection

A simple server gives each client its own thread, and each thread sits blocked
waiting for its client. That stops scaling after a few hundred clients, and
most of the machine's time goes on switching between threads.

Here a single I/O thread serves every client. All sockets are non-blocking, so
no call ever waits, and `epoll` reports which sockets have data to read or
room to write. The thread sleeps in `epoll_wait` when nothing is happening and
polls without sleeping while the engine is still working on commands, so
replies are picked up as soon as they exist.

Sleeping while idle costs nothing in processor time, but being woken up takes
tens of microseconds, which lands on the first reply after a quiet spell. The
gateway can instead be configured to keep polling and never sleep
(`GatewayOptions::busy_poll`). That gives faster replies at the price of one
processor core running flat out even with no work, which is the trade
low-latency systems usually make. The benchmark measures both.

The I/O thread is both the producer and the consumer of the engine's
lock-free queues, which is exactly the one-producer, one-consumer arrangement
they require.

### The binary protocol

Text is easy to read but slow to parse: every number has to be converted
digit by digit. In the binary protocol (`include/ome/wire.hpp`) every field
sits at a fixed position, so reading a message is a handful of byte copies.

| Message | Direction | Size | Fields after the 4-byte header |
|---|---|---|---|
| New order `N` | client to server | 20 bytes | order ID, side, kind, price, quantity |
| Cancel `C` | client to server | 8 bytes | order ID |
| Modify `M` | client to server | 16 bytes | order ID, new price, new quantity |
| Event `E` | server to client | 24 bytes | event type, reject reason, side, order ID, resting order ID, price, quantity |

Every message starts with a 4-byte header holding its length and type. That
matters because TCP delivers a stream of bytes, not messages: one message can
arrive in several pieces, and several can arrive glued together. The server
keeps a buffer per connection and only acts once a whole message is present.
Numbers are little-endian and are written byte by byte, so the format does
not depend on how any compiler lays out a struct.

### What the gateway guarantees

- **Order IDs are private to a connection.** Inside the engine an order's ID
  is the connection's number combined with the client's own ID. Two clients
  can both use order ID 1, and a client cannot cancel or modify anyone else's
  orders.
- **Bad input ends the connection, not the server.** Bytes that cannot be a
  valid message get that client disconnected. A wrong length is rejected as
  soon as the header arrives, so a client cannot make the server wait for
  data that never comes.
- **A stuck client cannot hurt the others.** If a client stops reading while
  replies pile up for it, it is disconnected once its backlog passes a limit,
  so it cannot use up the server's memory.
- **No lost replies on a clean finish.** A client can send its last order and
  immediately close its sending side. The server answers everything it
  received and only then closes the connection.
- **Back-pressure all the way through.** When the engine's queues are full,
  the I/O thread drains replies before accepting more commands.

Deliberate simplifications: events go only to the client whose command caused
them, so the owner of a waiting order is not told when someone else fills it
(a real exchange sends an execution report to both sides); orders stay in the
book when their owner disconnects; and there is no login or encryption.

### Network benchmark

```bash
./build/ome_netbench
```

It starts a gateway on a free port inside the same program, connects to it
over the loopback network, and sends the benchmark workload through a real
TCP connection. It reports throughput when sending as fast as the connection
accepts, and round-trip latency when sending one command at a time at a
steady rate, once with the gateway sleeping when idle and once with it
polling. Every run's replies are checked against the single-threaded book.

### Network results

One run of `ome_netbench` on the same laptop (12th Gen Intel Core i3-1220P,
WSL2, GCC 15.2.0, Release build; full output in
`bench/results/05-network.txt`). Client and server are on the same machine,
so this measures the operating system's network code and the gateway, not a
real network.

| Round trip at 20,000 commands/s | p50 | p90 | p99 | max |
|---|---|---|---|---|
| Gateway sleeps when idle | 223 µs | 5.14 ms | 91.9 ms | 130.8 ms |
| Gateway keeps polling | 47 µs | 1.78 ms | 8.61 ms | 21.0 ms |

| Throughput, 5 runs of 1,000,000 commands | Commands/s |
|---|---|
| Median | 1,404,856 |
| Best | 9,929,923 |
| Worst | 538,865 |

Every run's replies were exactly the events of the single-threaded book, in
the same order.

**Polling answers about five times sooner than sleeping.** The typical round
trip is 47 microseconds when the gateway never sleeps and 223 when it does.
The difference is the time this machine takes to wake a sleeping thread, and
it is paid on every command, because at 20,000 commands a second the gateway
has time to fall asleep between one command and the next.

**The network costs far more than the matching.** Matching a command takes
about 0.1 microseconds and the in-memory pipeline answers in about 1. Over
TCP it takes 47 even with the gateway polling. Nearly all of a round trip is
spent in the operating system: at least four system calls and two trips
through its TCP code. This is why exchanges and trading firms put so much
effort into the network path.

**Throughput varied 18 times over between the best and worst run**, so the
median is not a figure to rely on. The likely cause is the same wake-up
cost: when sending flat out, the client's sender and receiver both sleep
inside the operating system and are woken as data moves, and the latency
table shows a wake-up here taking anywhere from microseconds to milliseconds.
The best run shows what the code does when nothing holds it up.
Throughput is also flattered by batching: thousands of commands travel in
each system call, which is not how a real client behaves. The round-trip
figures are the more honest measure.

**The slowest commands took milliseconds, as in the pipeline benchmark.** The
sleeping row's 99th percentile is consistent with a single pause of about 130
milliseconds: at this rate such a pause delays the 2,600 commands that were
due during it, which is 3% of the run. To check that the gateway was not
oversleeping, it was rebuilt with its idle timeout raised from 0.1 to 20
seconds, so that any wake-up it missed would show as a 20-second stall. None
appeared in 24 throughput runs and 2 paced runs (in a second virtual machine
on the same laptop, not in WSL itself). The pauses are therefore attributed
to the operating system and hypervisor, which is likely but not proven.

## How it is tested

| Test | What it checks |
|---|---|
| Unit tests (`order_book_test.cpp`) | One behaviour each: fills, priority, each order type, cancel, modify, rejects |
| Replay tests (`replay_test.cpp`) | The text format, and that a scenario file produces exactly the expected event file |
| Differential test (`differential_test.cpp`) | 100,000 random commands produce exactly the same events as a second, deliberately simple implementation |
| Pool tests (`order_pool_test.cpp`) | Slots are recycled, reused slots start clean, and the pool stops growing once it is recycling |
| Ladder tests (`price_ladder_test.cpp`) | Best-price search across 64-price block boundaries and long gaps, and agreement with a sorted `std::set` through 200,000 random changes |
| Index tests (`order_index_test.cpp`) | The hash table stays in agreement with `std::unordered_map` through 400,000 random inserts and erases |
| Queue tests (`queue_test.cpp`) | Both queues: order, full and empty behaviour, wrap-around, and two threads passing hundreds of thousands of items with none lost, repeated, reordered or half-written |
| Engine tests (`engine_test.cpp`) | The pipeline delivers exactly the events of the single-threaded book, in order, even with queues of two slots; clean shutdown |
| Wire tests (`wire_test.cpp`) | The byte layout of each message, every incomplete prefix asking for more data, and every kind of malformed message being refused |
| Gateway tests (`gateway_test.cpp`) | A real server and real sockets: several clients trading, private order IDs, messages split byte by byte or glued together, bad and stuck clients being dropped, and 20,000 commands matching the book exactly |
| Workload tests (`workload_test.cpp`) | The benchmark's order generator is repeatable and produces the mix it claims: orders trade, prices move, the book stays near its target depth |

The differential test is the safety net for later phases. When the data
structures are replaced with faster ones, it proves the behaviour is unchanged.

## Layout

```
include/ome/types.hpp          orders, events and the basic types
include/ome/order_book.hpp     OrderBook interface
include/ome/order_pool.hpp     recycled storage for waiting orders
include/ome/order_index.hpp    hash table from order ID to pool slot
include/ome/price_ladder.hpp   price levels in an array, with a bitmap for best-price search
include/ome/spsc_queue.hpp     lock-free queue between two threads
include/ome/mutex_queue.hpp    lock-based queue with the same interface, for comparison
include/ome/engine.hpp         the order book on its own thread between two queues
include/ome/wire.hpp           the binary network protocol
include/ome/gateway.hpp        TCP server in front of the engine (Linux)
include/ome/tcp_client.hpp     simple client used by the tests and the benchmark
include/ome/replay.hpp         text format for commands and events
src/order_book.cpp             matching, resting, cancel and modify logic
src/replay.cpp                 parsing commands, formatting events
src/wire.cpp                   encoding and decoding network messages
src/gateway.cpp                the TCP server
src/tcp_client.cpp             the TCP client
src/main.cpp                   ome_demo
src/replay_main.cpp            ome_replay
src/gateway_main.cpp           ome_gateway
src/send_main.cpp              ome_send
bench/workload.hpp, .cpp       generator of realistic order streams
bench/benchmark.cpp            ome_bench
bench/pipeline_benchmark.cpp   ome_pipeline_bench
bench/net_benchmark.cpp        ome_netbench
bench/checksum.hpp             event fingerprint shared by both benchmarks
bench/compare.sh               builds versions from Git history and benchmarks them in turn
bench/results/                 saved benchmark output, including the side-by-side comparison
tests/                         unit, replay, differential and workload tests
tests/data/                    scenario file and its expected output
```

## Design notes

**Prices are integers.** A price is a whole number of ticks (paise), so
Rs 100.50 is stored as `10050`. Integers compare exactly; floating-point
prices can differ in the last bit and split one price level into two.

**Each side is an array of price levels.** Every price in the book's band has
its own slot, so reaching a level is O(1). The best price is cached, and a
bitmap of non-empty levels finds the next best one when a level empties (see
the optimisation log).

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
- [x] Phase 4: optimisation (order pool, flat order index, price ladder): 3.1x throughput
- [x] Phase 5: lock-free SPSC queue and multi-threaded pipeline: 6.8x a mutex-based pipeline
- [x] Phase 6: TCP gateway with a binary protocol: 47 microsecond median round trip over loopback
- [ ] Phase 7: results write-up
