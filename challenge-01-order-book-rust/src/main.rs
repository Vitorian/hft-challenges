// Benchmark harness for Challenge 01: Order Book (Rust)
// Do NOT modify this file — it will be overwritten during certified runs.

mod types;

#[path = "../solution/mod.rs"]
mod solution;

use hftu_bench::{self, black_box, clobber, cycle_start, cycle_end};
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

fn run_workload(book: &mut impl OrderBook, ops: &[Operation]) {
    for op in ops {
        match op.op {
            OpType::Add => book.add_order(op.id, op.side, op.price, op.quantity),
            OpType::Cancel => book.cancel_order(op.id),
            OpType::BestBid => {
                black_box(book.best_bid());
            }
            OpType::BestAsk => {
                black_box(book.best_ask());
            }
        }
    }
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

    harness.add_benchmark("BM_Solution", 100_000, |iterations| {
        let ops = generate_workload(100_000);
        let mut total_cycles: u64 = 0;

        for _ in 0..iterations {
            let mut book = solution::MyOrderBook::new();
            let start = cycle_start();
            run_workload(&mut book, &ops);
            clobber();
            let end = cycle_end();
            total_cycles += end - start;
        }
        total_cycles
    }, 0);

    std::process::exit(harness.run());
}
