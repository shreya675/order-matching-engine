# Order Matching Engine

A limit order book and matching engine in C++17 with price-time priority,
a lock-free multi-threaded pipeline, a TCP gateway with a binary protocol,
and a WebAssembly build that runs in the browser.

**Live demo:** <https://shreya675.github.io/order-matching-engine/>

## Features

- Limit, market and immediate-or-cancel (IOC) orders
- Cancel and modify, with exchange-style queue priority rules
- Price band per book; orders outside it are rejected
- Event stream: every accept, reject, trade, cancel and modify is reported in order
- Market depth query (top N levels per side)
- O(1) insert, cancel and best-price lookup; no allocation in steady state
- Matching thread fed by lock-free SPSC queues
- epoll-based TCP gateway with a compact binary protocol
- Deterministic workload generator and three benchmark programs
- Browser demo: the same engine compiled to WebAssembly

## Build

Requires CMake 3.16+ and a C++17 compiler. Developed and tested with GCC and
Clang on Linux and WSL2. The gateway uses epoll, so the network targets are
built on Linux only. GoogleTest is fetched at configure time.

```bash
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

Sanitizer builds:

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DOME_SANITIZE=ON   # ASan + UBSan
cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=Debug -DOME_TSAN=ON       # ThreadSanitizer
```

## Usage

```bash
./build/ome_demo                                    # scripted walkthrough
./build/ome_replay tests/data/basic_scenario.txt    # replay a command file
./build/ome_bench                                   # single-threaded benchmark
./build/ome_pipeline_bench                          # lock-free vs mutex pipeline
./build/ome_netbench                                # benchmark over loopback TCP
```

Running the engine as a server:

```bash
./build/ome_gateway --port 9000                                  # terminal 1
./build/ome_send --port 9000 tests/data/basic_scenario.txt       # terminal 2
```

### Command and event format

`ome_replay` and `ome_send` read one command per line. Prices are integer
ticks (1 tick = 1 paisa), so `10050` is Rs 100.50.

```
NEW <id> <BUY|SELL> LIMIT <price> <quantity>
NEW <id> <BUY|SELL> IOC <price> <quantity>
NEW <id> <BUY|SELL> MARKET <quantity>
CANCEL <id>
MODIFY <id> <new price> <new quantity>
```

Input:

```
NEW 1 SELL LIMIT 10000 10
NEW 2 BUY IOC 10000 15
```

Output:

```
ACCEPTED id=1 side=SELL price=10000 qty=10
ACCEPTED id=2 side=BUY price=10000 qty=15
TRADE incoming=2 resting=1 price=10000 qty=10
CANCELLED id=2 qty=5
```

## Design

### Order book

- **Prices are integer ticks.** No floating point anywhere in the engine.
- **Price levels** are stored in an array indexed by price over a fixed band.
  The best price is cached, and a bitmap of occupied levels finds the next
  one with `ctz`/`clz` when a level empties.
- **Each level is a FIFO queue**, implemented as an intrusive doubly linked
  list. Orders live in a slab pool with a free list, so the book does not
  allocate once it has warmed up.
- **Order lookup** uses an open-addressing hash table (linear probing,
  Fibonacci hashing, backward-shift deletion) from order ID to pool slot,
  which makes cancel O(1).
- **Trades execute at the resting order's price.**
- **Modify** keeps queue position when the price is unchanged and the
  quantity is not increased. Any other change is cancel-and-replace.
- **Events** are appended to a caller-owned vector, so reporting does not
  allocate per order.

### Pipeline

```
producer --commands--> matching thread --events--> consumer
```

The book runs on a dedicated thread between two bounded single-producer /
single-consumer ring buffers. The queues are lock-free: head and tail are
atomics on separate cache lines, published with release/acquire ordering, and
each side caches the other's index. Because all matching happens on one
thread in arrival order, results are deterministic and the book itself needs
no locking. A mutex-based queue with the same interface is included as a
baseline.

### TCP gateway

A single epoll-driven I/O thread owns all connections and is both the
producer and the consumer of the engine's queues. Sockets are non-blocking
with `TCP_NODELAY`. The I/O thread blocks in `epoll_wait` when idle by
default and can be configured to busy-poll instead.

All integers are little-endian. Every message starts with a 4-byte header:
`u16 length`, `u8 type`, `u8 reserved`.

| Type | Size | Body |
|---|---|---|
| `N` new order | 20 | `u32 id`, `u8 side`, `u8 kind`, `u16 reserved`, `i32 price`, `u32 quantity` |
| `C` cancel | 8 | `u32 id` |
| `M` modify | 16 | `u32 id`, `i32 price`, `u32 quantity` |
| `E` event | 24 | `u8 event`, `u8 reason`, `u8 side`, `u8 reserved`, `u32 id`, `u32 resting id`, `i32 price`, `u32 quantity` |

- Order IDs are scoped to a connection.
- A client's events arrive in the order its commands were processed.
- After a half-close, the client still receives every outstanding reply.
- Malformed input closes only the offending connection.
- A client that stops reading is disconnected once its backlog exceeds a limit.

Not implemented: execution reports to the resting side of a trade,
cancel-on-disconnect, authentication, sequence numbers.

### Browser demo

`web/ome_web.cpp` exposes the engine through a flat C interface (ints only),
which `web/build.sh` compiles to WebAssembly with Emscripten. The page in
`docs/` contains no matching logic: it submits orders, reads back events and
depth, and renders them. A small simulator generates background order flow
against the live book. The page can also run the standard benchmark stream
and compares its event checksum with the native build's.

```bash
bash web/build.sh                                 # writes docs/ome.js, docs/ome.wasm
python3 -m http.server 8000 --directory docs      # http://localhost:8000
```

## Performance

Measured on a 12th Gen Intel Core i3-1220P laptop, WSL2 (Ubuntu), GCC 15.2.0,
Release build. Absolute figures on this machine vary between sessions; each
table below comes from a single session, so the ratios are comparable.

### Workload

`ome_bench` generates a deterministic stream (seed 42) of 2,000,000 commands
against a book of about 10,000 resting orders: roughly 46% new limit orders,
41% cancels, 6% IOC, 5% modifies and 3% market orders, around a fair value
that follows a random walk. Each run prints an FNV-1a checksum of every event
produced. Runs with the same checksum produced identical output.

### Order book optimisation

The first version used `std::map` for price levels, `std::list` for the queue
at each level and `std::unordered_map` for lookup by ID. A Callgrind profile
of that version attributed 34% of instructions to `malloc`/`free`, 21% to
matching, 17% to hash-map lookups and 13% to the tree. The three structures
were replaced one at a time.

| Version | Commands/s | vs baseline | p50 | p99 | p99.9 |
|---|---|---|---|---|---|
| Baseline | 4,118,678 | 1.00x | 204 ns | 821 ns | 2,980 ns |
| + order pool, intrusive lists | 4,720,858 | 1.15x | 198 ns | 689 ns | 2,517 ns |
| + open-addressing index | 5,300,791 | 1.29x | 170 ns | 454 ns | 1,562 ns |
| + array price ladder | 12,853,386 | 3.12x | 109 ns | 332 ns | 1,294 ns |

Single thread, median of five rounds. All four versions were built from Git
history and run alternately by `bench/compare.sh`, and all printed the same
checksum (`d0dcbb1111e1afb8`). Latencies include about 20 ns of timer
overhead.

### Pipeline

`ome_pipeline_bench`, three threads, queue capacity 65,536.

| | Lock-free queue | Mutex queue |
|---|---|---|
| Throughput (median of 5) | 4,666,488 commands/s | 688,064 commands/s |
| Latency at 500,000 commands/s, p50 | 881 ns | 194,374 ns |
| p90 | 0.57 ms | 4.26 ms |
| p99 | 6.86 ms | 18.20 ms |

Latency is measured from each command's scheduled send time to its first
event. The pipeline is slower than the single-threaded book because every
command crosses two core boundaries; its purpose is to keep I/O off the
matching thread. From p90 upwards the figures are dominated by scheduler
stalls under WSL2 rather than by the queues.

### Network

`ome_netbench`, loopback TCP, 1,000,000 commands.

| Round trip at 20,000 commands/s | p50 | p90 | p99 | max |
|---|---|---|---|---|
| I/O thread blocks when idle | 223 µs | 5.14 ms | 91.9 ms | 130.8 ms |
| I/O thread busy-polls | 47 µs | 1.78 ms | 8.61 ms | 21.0 ms |

Unthrottled throughput ranged from 0.54M to 9.93M commands/s over five runs
(median 1.40M), so it is not a stable figure on this machine. Client and
server share one host, so no real network is involved.

Raw output is in `bench/results/`.

## Testing

- Unit tests for the order book, pool, index, price ladder, queues, engine,
  wire format, gateway, replay tool and web interface (GoogleTest)
- Differential test: 100,000 random commands compared event by event with a
  naive reference implementation
- Randomised tests of each data structure against its standard-library
  equivalent
- Scenario replay: a command file must reproduce an expected event file
- Gateway tests over real sockets: fragmented and coalesced messages,
  malformed input, slow clients, half-close, and 20,000 commands checked
  against a directly called book
- The suite runs clean under AddressSanitizer and UBSan, and the threaded
  tests under ThreadSanitizer

## Project layout

```
include/ome/    public headers: order book, pool, index, price ladder,
                queues, engine, wire protocol, gateway, replay
src/            implementation and command-line tools
bench/          workload generator, benchmarks, compare.sh, results
web/            C interface and flow simulator for the browser demo
docs/           demo page (GitHub Pages)
tests/          unit, differential and scenario tests
```
