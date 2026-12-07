#pragma once

// C interface to the engine for the browser demo (WebAssembly).
//
// Every function takes and returns plain ints. Lists (events, depth levels) are
// read one field at a time by index. The file also builds natively, which is
// how the unit tests use it.
//
//   side   0 buy, 1 sell
//   type   0 limit, 1 immediate-or-cancel, 2 market
//   price  ticks (10000 = Rs 100.00)
//
// Getters return -1 for an index that does not exist.

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#define OME_WEB_EXPORT EMSCRIPTEN_KEEPALIVE
#else
#define OME_WEB_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

// ---- Live book ---------------------------------------------------------------

// Empty book and a new simulated market. The same seed replays the same market.
OME_WEB_EXPORT int ome_reset(int seed);

// Price band of the demo book.
OME_WEB_EXPORT int ome_min_price(void);
OME_WEB_EXPORT int ome_max_price(void);

// Places a user order. Returns the order ID assigned (1, 2, 3...) whether or
// not it was accepted, or -1 for an invalid side or type.
OME_WEB_EXPORT int ome_submit(int side, int type, int price, int quantity);

// Return 1 if accepted, 0 if rejected.
OME_WEB_EXPORT int ome_cancel(int id);
OME_WEB_EXPORT int ome_modify(int id, int price, int quantity);

// Runs `steps` simulated commands (at most 10,000). Returns the number of events.
OME_WEB_EXPORT int ome_simulate(int steps);

// ---- Events of the most recent submit / cancel / modify / simulate -----------
//   type    0 accepted, 1 rejected, 2 trade, 3 cancelled, 4 modified
//   reason  0 none, 1 zero quantity, 2 invalid price, 3 duplicate ID,
//           4 unknown order

OME_WEB_EXPORT int ome_event_count(void);
OME_WEB_EXPORT int ome_event_type(int index);
OME_WEB_EXPORT int ome_event_reason(int index);
OME_WEB_EXPORT int ome_event_side(int index);
OME_WEB_EXPORT int ome_event_order_id(int index);
OME_WEB_EXPORT int ome_event_resting_id(int index);
OME_WEB_EXPORT int ome_event_price(int index);
OME_WEB_EXPORT int ome_event_quantity(int index);

// ---- Book state --------------------------------------------------------------

// 0 if that side is empty.
OME_WEB_EXPORT int ome_best_bid(void);
OME_WEB_EXPORT int ome_best_ask(void);

OME_WEB_EXPORT int ome_order_count(void);

// Remaining quantity of a resting order, or 0.
OME_WEB_EXPORT int ome_open_quantity(int id);

// The simulator's current fair value.
OME_WEB_EXPORT int ome_fair_value(void);

// Snapshots the best `max_levels` levels on each side and returns the total
// number captured. Level 0 is the best price.
OME_WEB_EXPORT int ome_depth_refresh(int max_levels);
OME_WEB_EXPORT int ome_depth_levels(int side);
OME_WEB_EXPORT int ome_depth_price(int side, int level);
OME_WEB_EXPORT int ome_depth_quantity(int side, int level);
OME_WEB_EXPORT int ome_depth_orders(int side, int level);

// ---- Benchmark ---------------------------------------------------------------
// Runs the ome_bench stream through a separate book. Generation and matching
// are separate calls so that only matching is timed.

// Seed 42, 10,000 resting orders, as in ome_bench. Returns the command count.
OME_WEB_EXPORT int ome_bench_prepare(int commands);

// Returns the number of trades, or -1 if nothing has been prepared.
OME_WEB_EXPORT int ome_bench_run(void);

// Event checksum of the last run, as two 32-bit halves.
OME_WEB_EXPORT int ome_bench_checksum_high(void);
OME_WEB_EXPORT int ome_bench_checksum_low(void);

OME_WEB_EXPORT int ome_bench_release(void);

#ifdef __cplusplus
}  // extern "C"
#endif
