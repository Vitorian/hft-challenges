// Benchmark harness for Challenge 01: Order Book (Rust)
// Do NOT modify this file — it will be overwritten during certified runs.
//
// Checks, as in the certified run (which uses its own seeds and more workloads):
//   - "correctness": order-ID cases (large IDs, IDs sharing their low bits).
//   - "heldout": a stream with random 64-bit IDs and cancels of IDs never added,
//     then every order cancelled; every best bid and ask checked.
//   - "timed": every best bid and ask given during the timed run, and the book's
//     state at the end, checked against a reference book after the timed window.

mod types;

#[path = "../solution/mod.rs"]
mod solution;

use hftu_bench::{self, black_box, check_failed, clobber, cycle_start, cycle_end, Rng};
use std::collections::{BTreeMap, HashMap, HashSet};
use types::OrderBook;

#[derive(Clone, Copy)]
enum OpType {
    Add,
    Cancel,
    BestBid,
    BestAsk,
}

#[derive(Clone, Copy)]
struct Operation {
    op: OpType,
    id: u64,
    side: i32,
    price: i64,
    quantity: i64,
}

fn generate_workload(n: usize) -> Vec<Operation> {
    let mut rng = hftu_bench::rng();
    let mut ops = Vec::with_capacity(n);
    let mut active_ids: Vec<u64> = Vec::new();
    let mut next_id: u64 = 1;

    for _ in 0..n {
        let r = rng.next_range(100) as i32;
        if r < 60 {
            let id = next_id;
            next_id += 1;
            ops.push(Operation {
                op: OpType::Add,
                id,
                side: rng.next_range(2) as i32,
                price: rng.next_i64_range(1, 1_000_000),
                quantity: rng.next_i64_range(1, 10_000),
            });
            active_ids.push(id);
        } else if r < 80 && !active_ids.is_empty() {
            let idx = rng.next_range(active_ids.len() as u64) as usize;
            let cancel_id = active_ids[idx];
            let last = active_ids.len() - 1;
            active_ids.swap(idx, last);
            active_ids.pop();
            ops.push(Operation {
                op: OpType::Cancel,
                id: cancel_id,
                side: 0,
                price: 0,
                quantity: 0,
            });
        } else if r < 90 {
            ops.push(Operation {
                op: OpType::BestBid,
                id: 0,
                side: 0,
                price: 0,
                quantity: 0,
            });
        } else {
            ops.push(Operation {
                op: OpType::BestAsk,
                id: 0,
                side: 0,
                price: 0,
                quantity: 0,
            });
        }
    }
    ops
}

// Every answer is stored; the stores are the only change to the timed loop.
fn run_workload(book: &mut impl OrderBook, ops: &[Operation], out: &mut [i64]) {
    let mut k = 0;
    for op in ops {
        match op.op {
            OpType::Add => book.add_order(op.id, op.side, op.price, op.quantity),
            OpType::Cancel => book.cancel_order(op.id),
            OpType::BestBid => { out[k] = black_box(book.best_bid()); k += 1; }
            OpType::BestAsk => { out[k] = black_box(book.best_ask()); k += 1; }
        }
    }
}

// Reference book: number of live orders per price on each side.
#[derive(Default)]
struct ReferenceBook {
    orders: HashMap<u64, (i32, i64)>,
    bids: BTreeMap<i64, u32>,
    asks: BTreeMap<i64, u32>,
}

impl ReferenceBook {
    fn apply(&mut self, op: &Operation) {
        match op.op {
            OpType::Add => {
                self.orders.insert(op.id, (op.side, op.price));
                let levels = if op.side == 0 { &mut self.bids } else { &mut self.asks };
                *levels.entry(op.price).or_insert(0) += 1;
            }
            OpType::Cancel => {
                if let Some((side, price)) = self.orders.remove(&op.id) {
                    let levels = if side == 0 { &mut self.bids } else { &mut self.asks };
                    let n = levels.get_mut(&price).unwrap();
                    *n -= 1;
                    if *n == 0 { levels.remove(&price); }
                }
            }
            _ => {}
        }
    }
    fn best_bid(&self) -> i64 { self.bids.keys().next_back().copied().unwrap_or(0) }
    fn best_ask(&self) -> i64 { self.asks.keys().next().copied().unwrap_or(0) }
    fn answer(&self, op: &Operation) -> i64 {
        if matches!(op.op, OpType::BestBid) { self.best_bid() } else { self.best_ask() }
    }
}

struct Expected {
    answers: Vec<i64>,     // one per BestBid / BestAsk, in order
    op_index: Vec<usize>,  // where each query sits in the stream
    final_bid: i64,
    final_ask: i64,
}

fn expected_answers(ops: &[Operation]) -> Expected {
    let mut r = ReferenceBook::default();
    let mut e = Expected { answers: Vec::new(), op_index: Vec::new(), final_bid: 0, final_ask: 0 };
    for (i, op) in ops.iter().enumerate() {
        match op.op {
            OpType::BestBid | OpType::BestAsk => { e.answers.push(r.answer(op)); e.op_index.push(i); }
            _ => r.apply(op),
        }
    }
    e.final_bid = r.best_bid();
    e.final_ask = r.best_ask();
    e
}

fn fail_timed(msg: &str) -> ! {
    check_failed("timed", msg);
    println!("{{\"error\": \"Validation failed\", \"benchmarks\": []}}");
    std::process::exit(1);
}

fn query_name(op: &Operation) -> &'static str {
    if matches!(op.op, OpType::BestBid) { "best_bid" } else { "best_ask" }
}

fn timed_runs(bench: &str, ops: &[Operation], iterations: i32) -> u64 {
    let e = expected_answers(ops);
    let mut out = vec![0i64; e.answers.len()];
    let mut total_cycles: u64 = 0;
    for _ in 0..iterations {
        let mut book = solution::MyOrderBook::new();
        let start = cycle_start();
        run_workload(&mut book, ops, &mut out);
        clobber();
        let end = cycle_end();
        total_cycles += end - start;
        // After the timed window: every answer, then the final state.
        for (j, (&got, &want)) in out.iter().zip(&e.answers).enumerate() {
            if got != want {
                let i = e.op_index[j];
                fail_timed(&format!("{bench}: operation {i}, {}() = {got}, expected {want}",
                                    query_name(&ops[i])));
            }
        }
        let (bid, ask) = (book.best_bid(), book.best_ask());
        if bid != e.final_bid || ask != e.final_ask {
            fail_timed(&format!("{bench}: after the run best_bid() = {bid}, best_ask() = {ask}, expected {} and {}",
                                e.final_bid, e.final_ask));
        }
    }
    total_cycles
}

// Held-out stream: random unique 64-bit IDs (never 0 or u64::MAX), 2% cancels of IDs
// that were never added, then every remaining order cancelled in random order.
fn generate_heldout_workload(n: usize, seed: u64) -> Vec<Operation> {
    let mut rng = Rng::new(seed);
    let mut used: HashSet<u64> = HashSet::new();
    let mut fresh_id = |rng: &mut Rng| loop {
        let id = rng.next_u64();
        if id != 0 && id != u64::MAX && used.insert(id) { return id; }
    };
    let query = |op| Operation { op, id: 0, side: 0, price: 0, quantity: 0 };
    let mut ops = Vec::with_capacity(2 * n);
    let mut active_ids: Vec<u64> = Vec::new();
    for _ in 0..n {
        let r = rng.next_range(100);
        if r < 58 {
            let id = fresh_id(&mut rng);
            ops.push(Operation {
                op: OpType::Add, id,
                side: rng.next_range(2) as i32,
                price: rng.next_i64_range(1, 1_000_000),
                quantity: rng.next_i64_range(1, 10_000),
            });
            active_ids.push(id);
        } else if r < 60 {
            let id = fresh_id(&mut rng); // never added
            ops.push(Operation { op: OpType::Cancel, id, side: 0, price: 0, quantity: 0 });
        } else if r < 80 && !active_ids.is_empty() {
            let idx = rng.next_range(active_ids.len() as u64) as usize;
            let id = active_ids.swap_remove(idx);
            ops.push(Operation { op: OpType::Cancel, id, side: 0, price: 0, quantity: 0 });
        } else if r < 90 {
            ops.push(query(OpType::BestBid));
        } else {
            ops.push(query(OpType::BestAsk));
        }
    }
    for i in (1..active_ids.len()).rev() {
        let j = rng.next_range((i + 1) as u64) as usize;
        active_ids.swap(i, j);
    }
    for (i, &id) in active_ids.iter().enumerate() {
        ops.push(Operation { op: OpType::Cancel, id, side: 0, price: 0, quantity: 0 });
        if i % 50 == 49 {
            ops.push(query(OpType::BestBid));
            ops.push(query(OpType::BestAsk));
        }
    }
    ops.push(query(OpType::BestBid));
    ops.push(query(OpType::BestAsk));
    ops
}

fn validate_heldout(seed: u64) -> bool {
    let ops = generate_heldout_workload(200_000, seed);
    let mut book = solution::MyOrderBook::new();
    let mut r = ReferenceBook::default();
    let mut queries = 0usize;
    for (i, op) in ops.iter().enumerate() {
        match op.op {
            OpType::Add => book.add_order(op.id, op.side, op.price, op.quantity),
            OpType::Cancel => book.cancel_order(op.id),
            OpType::BestBid | OpType::BestAsk => {
                let got = if matches!(op.op, OpType::BestBid) { book.best_bid() } else { book.best_ask() };
                let want = r.answer(op);
                queries += 1;
                if got != want {
                    return check_failed("heldout",
                        &format!("operation {i}, {}() = {got}, expected {want}", query_name(op)));
                }
                continue;
            }
        }
        r.apply(op);
    }
    eprintln!("  heldout: {queries} answers verified ({} operations)", ops.len());
    true
}

// Correctness cases on order IDs (the certified run has these and more).
// Order IDs are any unique u64, not small sequential numbers: these cases
// catch books that index an array by the ID, or by its low bits without
// keeping the full ID.
enum TestOp {
    Add(u64, i32, i64, i64),
    Cancel(u64),
}

struct TestCase {
    name: &'static str,
    ops: Vec<TestOp>,
    expect_bid: i64,
    expect_ask: i64,
}

fn id_test_cases() -> Vec<TestCase> {
    use TestOp::{Add, Cancel};
    let mut cases = Vec::new();

    cases.push(TestCase {
        name: "large_ids",
        ops: vec![
            Add(4_294_967_296, 0, 100, 10),             // 2^32
            Add(9_223_372_036_854_775_809, 1, 500, 10), // 2^63 + 1
            Add(1_099_511_627_776, 1, 400, 10),         // 2^40
            Add(9_223_372_036_854_775_808, 0, 200, 10), // 2^63
            Cancel(1_099_511_627_776),
            Cancel(9_223_372_036_854_775_808),
        ],
        expect_bid: 100,
        expect_ask: 500,
    });

    // 7, 2^21+7, 2^32+7 and 2^40+7 have the same low 21 bits
    cases.push(TestCase {
        name: "ids_sharing_low_bits",
        ops: vec![
            Add(7, 0, 300, 10),
            Add(2_097_159, 0, 250, 10),
            Add(4_294_967_303, 1, 400, 10),
            Add(1_099_511_627_783, 1, 450, 10),
            Cancel(8_589_934_599), // 2^33+7 was never added: must not remove order 7
            Cancel(4_294_967_303),
        ],
        expect_bid: 300,
        expect_ask: 450,
    });

    // IDs k * 2^32: bids for k = 1..12, asks for k = 13..24
    let mut ops = Vec::new();
    for k in 1..=12u64 {
        ops.push(Add(k << 32, 0, 1000 + 10 * k as i64, 10));
    }
    for k in 13..=24u64 {
        ops.push(Add(k << 32, 1, 2000 + 10 * k as i64, 10));
    }
    for k in [12u64, 11, 10, 13, 14, 15] {
        ops.push(Cancel(k << 32));
    }
    cases.push(TestCase {
        name: "many_ids_same_low_32_bits",
        ops,
        expect_bid: 1090,
        expect_ask: 2160,
    });

    cases
}

fn main() {
    let mut harness = hftu_bench::Harness::new();

    harness.add_validation("correctness", || {
        let cases = id_test_cases();
        let mut all_pass = true;
        for tc in &cases {
            let mut book = solution::MyOrderBook::new();
            for op in &tc.ops {
                match *op {
                    TestOp::Add(id, side, price, qty) => book.add_order(id, side, price, qty),
                    TestOp::Cancel(id) => book.cancel_order(id),
                }
            }
            let bid = book.best_bid();
            let ask = book.best_ask();
            if bid != tc.expect_bid {
                all_pass = hftu_bench::check_failed("correctness",
                    &format!("[{}] best_bid() = {}, expected {}", tc.name, bid, tc.expect_bid));
            }
            if ask != tc.expect_ask {
                all_pass = hftu_bench::check_failed("correctness",
                    &format!("[{}] best_ask() = {}, expected {}", tc.name, ask, tc.expect_ask));
            }
        }
        if all_pass {
            eprintln!("  {} test cases passed", cases.len());
        }
        all_pass
    });

    // Held-out stream (public seed; the certified run uses its own).
    harness.add_validation("heldout", || validate_heldout(0x0B11_C5EE_D000_0001));

    harness.add_benchmark("BM_Solution", 100_000, |iterations| {
        let ops = generate_workload(100_000);
        timed_runs("BM_Solution", &ops, iterations)
    }, 0);

    std::process::exit(harness.run());
}
