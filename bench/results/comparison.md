# Benchmark comparison

Machine: 12th Gen Intel(R) Core(TM) i3-1220P. Compiler: GCC 15.2.0. Release build, single thread.
Each version was run 5 times in turn; every figure is the median across those rounds.
Workload: 2,000,000 commands, book of about 10,000 orders, seed 42.

All versions produced the same checksum (`d0dcbb1111e1afb8`), so they made exactly the same trades.

| Version | Commit | Commands per second | vs baseline | p50 | p90 | p99 | p99.9 | Cancel p50 | Modify p50 |
|---|---|---|---|---|---|---|---|---|---|
| baseline | `e8b1dc4` | 4,118,678 | 1.00x | 204 ns | 337 ns | 821 ns | 2980 ns | 237 ns | 330 ns |
| order-pool | `0991e3c` | 4,720,858 | 1.15x | 198 ns | 326 ns | 689 ns | 2517 ns | 232 ns | 315 ns |
| flat-index | `3b333ee` | 5,300,791 | 1.29x | 170 ns | 254 ns | 454 ns | 1562 ns | 182 ns | 254 ns |
| price-ladder | `41cf365` | 12,853,386 | 3.12x | 109 ns | 166 ns | 332 ns | 1294 ns | 116 ns | 144 ns |

Latencies are per command and include about 20 ns for reading the clock.
