// Benchmark harness for Challenge 04: Event Scheduler No Cancel (Rust)
// Do NOT modify this file — it will be overwritten during certified runs.
// The certified run is this file with its own seeds.

mod types;
#[path = "../solution/mod.rs"]
mod solution;
// Since 2026-12-03: every answer of the timed run (advance count and fire calls,
// size(), next_event_time()) is folded into a hash after each operation's timing
// window and checked against a reference after the run (check "timed"); "correctness"
// and "heldout" replay streams op by op, with fired events rescheduled, and "heldout"
// ends with advance(i64::MAX). Until then only a 3-event case was validated. The
// scored run still schedules nothing after the prefill (RESCHEDULE below).
use hftu_bench::{self, black_box, check_failed, clobber, cycle_start, cycle_end, Rng};
use std::collections::BTreeSet;
use types::EventScheduler;

#[derive(Clone, Copy)]
enum OpType { Schedule, Advance, QuerySize, QueryNext }

#[derive(Clone, Copy)]
struct Operation { op: OpType, time_ns: i64, event_idx: usize }

// Scored workload: no reschedule. The timed operations are advance, size() and
// next_event_time() after a 500k prefill (decided 2026-12-03: kept so scores stay
// comparable; the validations reschedule fired events).
const RESCHEDULE: bool = false;

// reschedule: fired events go back to the pool and are scheduled again (40% of the
// timed operations once the pool has events). quantum > 1: every schedule time is
// rounded up and every advance time down to a multiple of `quantum` ns, so many events share a
// time and advances land exactly on event times. reschedule = false is the mix
// scored until 2026-12-03: no schedule after the prefill.
fn generate_workload(seed: u64, num_events: usize, timed_ops: usize, reschedule: bool, quantum: i64)
    -> (Vec<Operation>, Vec<Operation>) {
    let mut rng = Rng::new(seed);
    let start_time: i64 = 1_000_000_000;
    let q = |t: i64| if quantum > 1 { (t + quantum - 1) / quantum * quantum } else { t };
    let qd = |t: i64| if quantum > 1 { t / quantum * quantum } else { t };

    let pick_offset = |rng: &mut Rng| -> i64 {
        let r = rng.next_range(100);
        if r < 50 { rng.next_i64_range(1, 1_000_000) }
        else if r < 80 { rng.next_i64_range(1_000_000, 100_000_000) }
        else { rng.next_i64_range(100_000_000, 60_000_000_000) }
    };

    let mut pending: BTreeSet<(i64, usize)> = BTreeSet::new();
    let mut setup = Vec::with_capacity(num_events);
    for i in 0..num_events {
        let t = q(start_time + pick_offset(&mut rng));
        setup.push(Operation { op: OpType::Schedule, time_ns: t, event_idx: i });
        if reschedule { pending.insert((t, i)); }
    }

    let mut timed = Vec::with_capacity(timed_ops);
    let mut current_time = start_time;
    let mut free_events: Vec<usize> = Vec::new();
    for _ in 0..timed_ops {
        let r = rng.next_range(100) as i32;
        if !reschedule {
            // The mix scored until 2026-12-03, kept draw for draw.
            if r < 70 {
                current_time += rng.next_i64_range(1_000, 1_000_000);
                timed.push(Operation { op: OpType::Advance, time_ns: current_time, event_idx: 0 });
            } else if r < 85 {
                timed.push(Operation { op: OpType::QuerySize, time_ns: 0, event_idx: 0 });
            } else {
                timed.push(Operation { op: OpType::QueryNext, time_ns: 0, event_idx: 0 });
            }
            continue;
        }
        if r < 40 && !free_events.is_empty() {
            let idx = free_events.pop().unwrap();
            let t = q(current_time + pick_offset(&mut rng));
            timed.push(Operation { op: OpType::Schedule, time_ns: t, event_idx: idx });
            pending.insert((t, idx));
        } else if r < 70 {
            // Rounded down to the grid, so a step never exceeds 1 ms.
            current_time = (current_time + 1).max(qd(current_time + rng.next_i64_range(1_000, 1_000_000)));
            timed.push(Operation { op: OpType::Advance, time_ns: current_time, event_idx: 0 });
            while let Some(&(t, idx)) = pending.first() {
                if t > current_time { break; }
                pending.pop_first();
                free_events.push(idx);
            }
        } else if r < 85 {
            timed.push(Operation { op: OpType::QuerySize, time_ns: 0, event_idx: 0 });
        } else {
            timed.push(Operation { op: OpType::QueryNext, time_ns: 0, event_idx: 0 });
        }
    }
    (setup, timed)
}

// Reference scheduler: pending events ordered by (time, index).
#[derive(Default)]
struct Reference { pending: BTreeSet<(i64, usize)> }

impl Reference {
    fn schedule(&mut self, idx: usize, t: i64) { self.pending.insert((t, idx)); }
    fn advance(&mut self, t: i64) -> Vec<usize> {
        let mut fired = Vec::new();
        while let Some(&(et, idx)) = self.pending.first() {
            if et > t { break; }
            self.pending.pop_first();
            fired.push(idx);
        }
        fired
    }
    fn size(&self) -> u64 { self.pending.len() as u64 }
    fn next(&self) -> i64 { self.pending.first().map(|&(t, _)| t).unwrap_or(i64::MAX) }
}

// Replays a workload on the solution and the reference, every answer checked.
fn check_stream(name: &str, setup: &[Operation], timed: &[Operation], drain: bool) -> bool {
    let mut sched = solution::MyEventScheduler::new();
    let mut r = Reference::default();
    for op in setup { sched.schedule(op.event_idx, op.time_ns); r.schedule(op.event_idx, op.time_ns); }
    let mut checks = 0usize;
    for (i, op) in timed.iter().enumerate() {
        match op.op {
            OpType::Schedule => { sched.schedule(op.event_idx, op.time_ns); r.schedule(op.event_idx, op.time_ns); }
            OpType::Advance => {
                let mut got: Vec<usize> = Vec::new();
                let n = sched.advance(op.time_ns, &mut |idx, _| got.push(idx));
                let mut want = r.advance(op.time_ns);
                if n as usize != want.len() || got.len() != want.len() {
                    return check_failed(name, &format!("operation {i}: advance({}) returned {n} and fired {}, expected {}",
                                                       op.time_ns, got.len(), want.len()));
                }
                got.sort_unstable(); want.sort_unstable();
                if got != want { return check_failed(name, &format!("operation {i}: advance({}) fired the wrong events", op.time_ns)); }
            }
            OpType::QuerySize => {
                let (g, w) = (sched.size(), r.size());
                if g != w { return check_failed(name, &format!("operation {i}: size() = {g}, expected {w}")); }
            }
            OpType::QueryNext => {
                let (g, w) = (sched.next_event_time(), r.next());
                if g != w { return check_failed(name, &format!("operation {i}: next_event_time() = {g}, expected {w}")); }
            }
        }
        checks += 1;
    }
    // Drain: advance(i64::MAX) fires everything still pending.
    if drain {
        let mut got = 0usize;
        let n = sched.advance(i64::MAX, &mut |_, _| got += 1);
        let want = r.advance(i64::MAX).len();
        if n as usize != want || got != want || sched.size() != 0 || sched.next_event_time() != i64::MAX {
            return check_failed(name, &format!("advance(i64::MAX) returned {n}, fired {got}, size() {}, next_event_time() {}; expected {want}, {want}, 0 and i64::MAX",
                                               sched.size(), sched.next_event_time()));
        }
        checks += 1;
    }
    eprintln!("  {name}: {checks} operations checked");
    true
}

fn fail_timed(msg: &str) -> ! {
    check_failed("timed", msg);
    println!("{{\"error\": \"Validation failed\", \"benchmarks\": []}}");
    std::process::exit(1);
}

// Folds one answer into the running hash of the timed run (registers only: storing
// 200k answers between the timed operations moved some P99 scores by a 62-cycle step).
#[inline(always)]
fn fold(h: u64, v: u64) -> u64 { (h ^ v).wrapping_mul(0x100_0000_01B3).wrapping_add(0x9E37_79B9_7F4A_7C15) }

// The reference's hash for the same operations: advance folds the count returned and
// the number of fire calls, size and next their answer.
fn expected_hash(setup: &[Operation], timed: &[Operation]) -> u64 {
    let mut r = Reference::default();
    for op in setup { r.schedule(op.event_idx, op.time_ns); }
    let mut h = 0u64;
    for op in timed {
        match op.op {
            OpType::Schedule => r.schedule(op.event_idx, op.time_ns),
            OpType::Advance => { let n = r.advance(op.time_ns).len() as u64; h = fold(fold(h, n), n); }
            OpType::QuerySize => h = fold(h, r.size()),
            OpType::QueryNext => h = fold(h, r.next() as u64),
        }
    }
    h
}

// After the timed run: its hash must match the reference's. On a mismatch an untimed
// replay on a fresh scheduler names the first wrong answer. Which events fired is
// checked op by op in "correctness" and "heldout".
fn check_timed(setup: &[Operation], timed: &[Operation], h: u64) {
    if h == expected_hash(setup, timed) { return; }
    let mut sched = solution::MyEventScheduler::new();
    let mut r = Reference::default();
    for op in setup { sched.schedule(op.event_idx, op.time_ns); r.schedule(op.event_idx, op.time_ns); }
    for (i, op) in timed.iter().enumerate() {
        match op.op {
            OpType::Schedule => { sched.schedule(op.event_idx, op.time_ns); r.schedule(op.event_idx, op.time_ns); }
            OpType::Advance => {
                let mut calls = 0usize;
                let n = sched.advance(op.time_ns, &mut |_, _| calls += 1);
                let want = r.advance(op.time_ns).len();
                if n as usize != want || calls != want {
                    fail_timed(&format!("operation {i}: advance({}) returned {n} and fired {calls}, expected {want}", op.time_ns));
                }
            }
            OpType::QuerySize => if sched.size() != r.size() {
                fail_timed(&format!("operation {i}: size() = {}, expected {}", sched.size(), r.size()));
            },
            OpType::QueryNext => if sched.next_event_time() != r.next() {
                fail_timed(&format!("operation {i}: next_event_time() = {}, expected {}", sched.next_event_time(), r.next()));
            },
        }
    }
    fail_timed("an answer given during the timed run differed from the reference (not reproduced untimed)");
}

fn main() {
    const SCORED_SEED: u64 = 0xDEAD;
    const CORRECTNESS_SEED: u64 = 0x0B11_C004_0000_0001;
    const HELDOUT_SEED: u64 = 0x0B11_C004_0000_0002;
    let mut harness = hftu_bench::Harness::new();

    harness.add_validation("correctness", || {
        let (setup, timed) = generate_workload(CORRECTNESS_SEED, 5_000, 10_000, true, 1);
        check_stream("correctness", &setup, &timed, false)
    });
    // Another seed, 50k events, 100k operations, times on a 4096 ns grid, then advance(i64::MAX).
    harness.add_validation("heldout", || {
        let (setup, timed) = generate_workload(HELDOUT_SEED, 50_000, 100_000, true, 4096);
        check_stream("heldout", &setup, &timed, true)
    });

    harness.add_benchmark("BM_Solution", 100_000, |_iterations| {
        let (setup, timed) = generate_workload(SCORED_SEED, 500_000, 200_000, RESCHEDULE, 1);
        let mut latencies: Vec<u64> = Vec::with_capacity(timed.len());
        let mut sched = solution::MyEventScheduler::new();
        let mut fire_count: u64 = 0;
        for op in &setup { sched.schedule(op.event_idx, op.time_ns); }

        let mut h = 0u64;
        for op in &timed {
            let mut v: u64 = 0;
            let before = fire_count;
            let t0 = cycle_start();
            match op.op {
                OpType::Schedule => sched.schedule(op.event_idx, op.time_ns),
                OpType::Advance => { v = black_box(sched.advance(op.time_ns, &mut |_, _| { fire_count += 1; })) as u64; }
                OpType::QuerySize => { v = black_box(sched.size()); }
                OpType::QueryNext => { v = black_box(sched.next_event_time()) as u64; }
            }
            clobber();
            let t1 = cycle_end();
            latencies.push(t1 - t0);
            // After the timing window: fold the answer into the run's hash.
            match op.op {
                OpType::Advance => h = fold(fold(h, v), fire_count - before),
                OpType::Schedule => {}
                _ => h = fold(h, v),
            }
        }
        check_timed(&setup, &timed, h);

        latencies.sort_unstable();
        let n = latencies.len();
        let p99 = latencies[(n * 99 / 100).min(n - 1)];
        let p50 = latencies[n * 50 / 100];
        let max = latencies[n - 1];
        let avg: f64 = latencies.iter().sum::<u64>() as f64 / n as f64;
        eprintln!("  Latency: p50={p50}  p99={p99}  max={max}  avg={avg:.0}  n={n}");
        p99 * n as u64
    }, 1);

    std::process::exit(harness.run());
}
