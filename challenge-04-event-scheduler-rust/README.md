# Challenge 04: Event Scheduler — No Cancel (Rust)

## Problem

Implement an event scheduler that supports schedule and advance (no cancel).

- **`schedule(event_idx, time_ns)`** — Schedule an event to fire at a given time
- **`advance(new_time_ns, fire_fn)`** — Fire all events with time <= new_time_ns
- **`size()`** — Number of pending events
- **`next_event_time()`** — Time of next event, or i64::MAX if empty

## Constraints

- Events are identified by index (usize), not pointers
- Time is monotonically increasing in nanoseconds
- Up to 500,000 prefilled events
- P99 latency is the scored metric

## Benchmark

500,000 events are scheduled before timing starts. The 200,000 timed operations are 70% `advance`, 15% `size` and 15% `next_event_time`.

## Correctness

Every answer your scheduler gives during the timed run is checked after the run against a reference scheduler: the count each `advance` returns, how many events it fires, `size` and `next_event_time` (check `timed`). Two more streams are checked operation by operation, with fired events scheduled again: `correctness` (5,000 events) and `heldout` (50,000 events, many sharing a time, ending with `advance(i64::MAX)`). The certified run does the same on its own seeds, and a solution that fails is not scored. `schedule` must work at any time, including after `advance`, and `advance` must accept any later time, including `i64::MAX`.

## Files

- `solution/mod.rs` — Your implementation (edit this)
- `src/types.rs` — The `EventScheduler` trait (do NOT modify)
- `src/main.rs` — Benchmark harness (do NOT modify)

## Limits

- Time: 60 seconds
- Memory: 2048 MB
- Daily submissions: 5
