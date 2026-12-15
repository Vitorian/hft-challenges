# Challenge 01: Best Price Tracker

## Problem

Implement a limit order book that supports:

- **`add_order(id, side, price, quantity)`** — Insert a new order
- **`cancel_order(id)`** — Remove an order by ID
- **`best_bid()`** — Return the highest bid price (or 0 if empty)
- **`best_ask()`** — Return the lowest ask price (or 0 if empty)

## Constraints

- Prices are integers in the range `[1, 1'000'000]`
- Quantities are integers in the range `[1, 10'000]`
- Order IDs are unique `uint64_t` values
- Side is `0` for buy (bid), `1` for sell (ask)
- Up to 1,000,000 orders may be active at once

## What We Benchmark

- Mixed workload: 60% adds, 20% cancels, 10% best_bid, 10% best_ask
- Measured in x86-64 CPU cycles per operation via `rdtscp` (lower is better)

## Correctness

After the timed run, the benchmark runs a `correctness` check. Its cases use order IDs from 2^32 up to 2^63+1, IDs that share their low 21 or 32 bits, and a cancel of an ID that was never added but shares the low bits of a live order (it must not remove that order). Any unique `uint64_t` is a valid ID, so do not index an array by the ID, or by part of it, without keeping the full ID. It also runs `heldout`, a stream with random 64-bit IDs and cancels of IDs that were never added, ending with every order cancelled, and checks every best bid and ask against a reference book. Every best bid and ask your book gives during the timed run, and its state at the end, are checked the same way after the timed window (`timed`). The certified run has these checks and more, on its own seeds, and a solution that fails them is not scored.

## Files

- `solution/solution.h` — Your order book interface (edit this)
- `solution/solution.cpp` — Your implementation (edit this)
- `benchmark.cpp` — Benchmark harness (do NOT modify)
- `CMakeLists.txt` — Build config (do NOT modify)

## Limits

- Time: 60 seconds
- Memory: 2048 MB
- Daily submissions: 10
