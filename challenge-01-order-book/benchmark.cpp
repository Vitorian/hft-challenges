// Benchmark harness for Challenge 01: Order Book
// Do NOT modify this file — it will be overwritten during certified runs.
//
// Checks, as in the certified run (which uses its own seeds and more workloads):
//   - "correctness": order-ID cases (large IDs, IDs sharing their low bits).
//   - "heldout": a stream with random 64-bit IDs and cancels of IDs never added,
//     then every order cancelled; every best bid and ask checked.
//   - "timed": every best bid and ask given during the timed run, and the book's
//     state at the end, checked against a reference book after the timed window.

#include "common/benchmark_harness.h"
#include "solution/solution.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <random>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

struct Operation {
    enum Type : uint8_t { ADD, CANCEL, BEST_BID, BEST_ASK };
    Type type;
    uint64_t id;
    int side;
    int64_t price;
    int64_t quantity;
};

std::vector<Operation> generate_workload(size_t n) {
    auto& gen = hftu::rng();
    std::uniform_int_distribution<int> op_dist(0, 99);
    std::uniform_int_distribution<int64_t> price_dist(1, 1'000'000);
    std::uniform_int_distribution<int64_t> qty_dist(1, 10'000);
    std::uniform_int_distribution<int> side_dist(0, 1);

    std::vector<Operation> ops;
    ops.reserve(n);
    std::vector<uint64_t> active_ids;
    uint64_t next_id = 1;

    for (size_t i = 0; i < n; ++i) {
        int r = op_dist(gen);
        if (r < 60) {
            ops.push_back({Operation::ADD, next_id++, side_dist(gen),
                           price_dist(gen), qty_dist(gen)});
            active_ids.push_back(next_id - 1);
        } else if (r < 80 && !active_ids.empty()) {
            std::uniform_int_distribution<size_t> idx_dist(0, active_ids.size() - 1);
            size_t idx = idx_dist(gen);
            uint64_t cancel_id = active_ids[idx];
            active_ids[idx] = active_ids.back();
            active_ids.pop_back();
            ops.push_back({Operation::CANCEL, cancel_id, 0, 0, 0});
        } else if (r < 90) {
            ops.push_back({Operation::BEST_BID, 0, 0, 0, 0});
        } else {
            ops.push_back({Operation::BEST_ASK, 0, 0, 0, 0});
        }
    }
    return ops;
}

// Reference book: number of live orders per price on each side.
class ReferenceBook {
public:
    void add(uint64_t id, int side, int64_t price) {
        orders_[id] = {side, price};
        ++(side == 0 ? bids_ : asks_)[price];
    }
    void cancel(uint64_t id) {
        auto it = orders_.find(id);
        if (it == orders_.end()) return;
        auto& levels = it->second.first == 0 ? bids_ : asks_;
        auto lv = levels.find(it->second.second);
        if (--lv->second == 0) levels.erase(lv);
        orders_.erase(it);
    }
    int64_t best_bid() const { return bids_.empty() ? 0 : bids_.rbegin()->first; }
    int64_t best_ask() const { return asks_.empty() ? 0 : asks_.begin()->first; }
    void apply(const Operation& op) {
        if (op.type == Operation::ADD) add(op.id, op.side, op.price);
        else if (op.type == Operation::CANCEL) cancel(op.id);
    }
    int64_t answer(const Operation& op) const {
        return op.type == Operation::BEST_BID ? best_bid() : best_ask();
    }

private:
    std::unordered_map<uint64_t, std::pair<int, int64_t>> orders_;
    std::map<int64_t, int> bids_, asks_;
};

struct Expected {
    std::vector<int64_t> answers;     // one per BEST_BID / BEST_ASK, in order
    std::vector<size_t> op_index;     // where each query sits in the stream
    int64_t final_bid = 0, final_ask = 0;
};

Expected expected_answers(const std::vector<Operation>& ops) {
    Expected e;
    ReferenceBook ref;
    for (size_t i = 0; i < ops.size(); ++i) {
        const auto& op = ops[i];
        if (op.type == Operation::BEST_BID || op.type == Operation::BEST_ASK) {
            e.answers.push_back(ref.answer(op));
            e.op_index.push_back(i);
        } else {
            ref.apply(op);
        }
    }
    e.final_bid = ref.best_bid();
    e.final_ask = ref.best_ask();
    return e;
}

// Every answer is stored; the stores are the only change to the timed loop.
void run_workload(hftu::OrderBook& book, const std::vector<Operation>& ops, int64_t* out) {
    for (const auto& op : ops) {
        switch (op.type) {
            case Operation::ADD:
                book.add_order(op.id, op.side, op.price, op.quantity);
                break;
            case Operation::CANCEL:
                book.cancel_order(op.id);
                break;
            case Operation::BEST_BID: {
                int64_t v = book.best_bid();
                *out++ = v;
                hftu::do_not_optimize(v);
                break;
            }
            case Operation::BEST_ASK: {
                int64_t v = book.best_ask();
                *out++ = v;
                hftu::do_not_optimize(v);
                break;
            }
        }
    }
}

[[noreturn]] void fail_timed(const char* msg) {
    hftu::check_failed("timed", msg);
    std::printf("{\"error\": \"Validation failed\", \"benchmarks\": []}\n");
    std::fflush(stdout);
    std::fflush(stderr);
    std::_Exit(0);
}

// A wrong timed answer ends the run as a failed validation, whether the harness
// validates before or after it times. Runs after cycle_end().
void check_timed(const char* bench, const std::vector<Operation>& ops, const Expected& e,
                 const std::vector<int64_t>& out, hftu::OrderBook& book) {
    char msg[256];
    for (size_t j = 0; j < e.answers.size(); ++j) {
        if (out[j] != e.answers[j]) {
            const bool bid = ops[e.op_index[j]].type == Operation::BEST_BID;
            std::snprintf(msg, sizeof(msg), "%s: operation %zu, %s() = %lld, expected %lld",
                          bench, e.op_index[j], bid ? "best_bid" : "best_ask",
                          (long long)out[j], (long long)e.answers[j]);
            fail_timed(msg);
        }
    }
    const int64_t bid = book.best_bid(), ask = book.best_ask();
    if (bid != e.final_bid || ask != e.final_ask) {
        std::snprintf(msg, sizeof(msg), "%s: after the run best_bid() = %lld, best_ask() = %lld, "
                      "expected %lld and %lld", bench, (long long)bid, (long long)ask,
                      (long long)e.final_bid, (long long)e.final_ask);
        fail_timed(msg);
    }
}

uint64_t timed_runs(const char* bench, const std::vector<Operation>& ops, int iterations) {
    const Expected e = expected_answers(ops);
    std::vector<int64_t> out(e.answers.size() + 1);
    uint64_t total_cycles = 0;
    for (int i = 0; i < iterations; ++i) {
        hftu::OrderBook book;
        uint64_t start = hftu::cycle_start();
        run_workload(book, ops, out.data());
        hftu::clobber();
        uint64_t end = hftu::cycle_end();
        total_cycles += (end - start);
        check_timed(bench, ops, e, out, book);
    }
    return total_cycles;
}

// Held-out stream: random unique 64-bit IDs (never 0 or UINT64_MAX), 2% cancels of
// IDs that were never added, then every remaining order cancelled in random order.
std::vector<Operation> generate_heldout_workload(size_t n, uint64_t seed) {
    std::mt19937_64 gen(seed);
    std::uniform_int_distribution<int> op_dist(0, 99);
    std::uniform_int_distribution<int64_t> price_dist(1, 1'000'000);
    std::uniform_int_distribution<int64_t> qty_dist(1, 10'000);
    std::uniform_int_distribution<int> side_dist(0, 1);
    std::unordered_set<uint64_t> used;
    auto fresh_id = [&]() {
        for (;;) {
            uint64_t id = gen();
            if (id != 0 && id != UINT64_MAX && used.insert(id).second) return id;
        }
    };

    std::vector<Operation> ops;
    ops.reserve(n + n);
    std::vector<uint64_t> active_ids;
    for (size_t i = 0; i < n; ++i) {
        int r = op_dist(gen);
        if (r < 58) {
            uint64_t id = fresh_id();
            ops.push_back({Operation::ADD, id, side_dist(gen), price_dist(gen), qty_dist(gen)});
            active_ids.push_back(id);
        } else if (r < 60) {
            ops.push_back({Operation::CANCEL, fresh_id(), 0, 0, 0});   // never added
        } else if (r < 80 && !active_ids.empty()) {
            std::uniform_int_distribution<size_t> idx_dist(0, active_ids.size() - 1);
            size_t idx = idx_dist(gen);
            ops.push_back({Operation::CANCEL, active_ids[idx], 0, 0, 0});
            active_ids[idx] = active_ids.back();
            active_ids.pop_back();
        } else if (r < 90) {
            ops.push_back({Operation::BEST_BID, 0, 0, 0, 0});
        } else {
            ops.push_back({Operation::BEST_ASK, 0, 0, 0, 0});
        }
    }
    std::shuffle(active_ids.begin(), active_ids.end(), gen);
    for (size_t i = 0; i < active_ids.size(); ++i) {
        ops.push_back({Operation::CANCEL, active_ids[i], 0, 0, 0});
        if (i % 50 == 49) {
            ops.push_back({Operation::BEST_BID, 0, 0, 0, 0});
            ops.push_back({Operation::BEST_ASK, 0, 0, 0, 0});
        }
    }
    ops.push_back({Operation::BEST_BID, 0, 0, 0, 0});
    ops.push_back({Operation::BEST_ASK, 0, 0, 0, 0});
    return ops;
}

// Correctness cases on order IDs (the certified run has these and more).
// Order IDs are any unique uint64_t, not small sequential numbers: these
// cases catch books that index an array by the ID, or by its low bits
// without keeping the full ID.
struct TestOp {
    bool is_add;
    uint64_t id;
    int side;
    int64_t price;
    int64_t qty;
};

struct TestCase {
    const char* name;
    std::vector<TestOp> ops;
    int64_t expect_bid;
    int64_t expect_ask;
};

TestOp add(uint64_t id, int side, int64_t price, int64_t qty) {
    return {true, id, side, price, qty};
}
TestOp cancel(uint64_t id) { return {false, id, 0, 0, 0}; }

std::vector<TestCase> id_test_cases() {
    std::vector<TestCase> cases;

    cases.push_back({"large_ids", {
        add(4294967296ULL, 0, 100, 10),           // 2^32
        add(9223372036854775809ULL, 1, 500, 10),  // 2^63 + 1
        add(1099511627776ULL, 1, 400, 10),        // 2^40
        add(9223372036854775808ULL, 0, 200, 10),  // 2^63
        cancel(1099511627776ULL),
        cancel(9223372036854775808ULL),
    }, 100, 500});

    // 7, 2^21+7, 2^32+7 and 2^40+7 have the same low 21 bits
    cases.push_back({"ids_sharing_low_bits", {
        add(7, 0, 300, 10),
        add(2097159ULL, 0, 250, 10),
        add(4294967303ULL, 1, 400, 10),
        add(1099511627783ULL, 1, 450, 10),
        cancel(8589934599ULL),   // 2^33+7 was never added: must not remove order 7
        cancel(4294967303ULL),
    }, 300, 450});

    // IDs k * 2^32: bids for k = 1..12, asks for k = 13..24
    TestCase same_low{"many_ids_same_low_32_bits", {}, 1090, 2160};
    for (uint64_t k = 1; k <= 12; ++k)
        same_low.ops.push_back(add(k << 32, 0, 1000 + 10 * (int64_t)k, 10));
    for (uint64_t k = 13; k <= 24; ++k)
        same_low.ops.push_back(add(k << 32, 1, 2000 + 10 * (int64_t)k, 10));
    for (uint64_t k : {12, 11, 10, 13, 14, 15})
        same_low.ops.push_back(cancel(k << 32));
    cases.push_back(same_low);

    return cases;
}

} // namespace

static hftu::RegisterValidation val_correctness("correctness", []() -> bool {
    const auto cases = id_test_cases();
    bool all_pass = true;
    for (const auto& tc : cases) {
        auto book_ptr = std::make_unique<hftu::OrderBook>();
        auto& book = *book_ptr;
        for (const auto& op : tc.ops) {
            if (op.is_add)
                book.add_order(op.id, op.side, op.price, op.qty);
            else
                book.cancel_order(op.id);
        }
        const int64_t bid = book.best_bid();
        const int64_t ask = book.best_ask();
        char msg[256];
        if (bid != tc.expect_bid) {
            std::snprintf(msg, sizeof(msg), "[%s] best_bid() = %lld, expected %lld",
                          tc.name, (long long)bid, (long long)tc.expect_bid);
            all_pass = hftu::check_failed("correctness", msg);
        }
        if (ask != tc.expect_ask) {
            std::snprintf(msg, sizeof(msg), "[%s] best_ask() = %lld, expected %lld",
                          tc.name, (long long)ask, (long long)tc.expect_ask);
            all_pass = hftu::check_failed("correctness", msg);
        }
    }
    if (all_pass)
        std::fprintf(stderr, "  %zu test cases passed\n", cases.size());
    return all_pass;
});

// Held-out stream (public seed; the certified run uses its own): every answer checked against the reference book.
static hftu::RegisterValidation val_heldout("heldout", []() -> bool {
    const auto ops = generate_heldout_workload(200'000, 0x0B11'C5EE'D000'0001ULL);
    hftu::OrderBook book;
    ReferenceBook ref;
    size_t queries = 0;
    for (size_t i = 0; i < ops.size(); ++i) {
        const auto& op = ops[i];
        if (op.type == Operation::ADD) {
            book.add_order(op.id, op.side, op.price, op.quantity);
        } else if (op.type == Operation::CANCEL) {
            book.cancel_order(op.id);
        } else {
            const bool bid = op.type == Operation::BEST_BID;
            const int64_t got = bid ? book.best_bid() : book.best_ask();
            const int64_t want = ref.answer(op);
            ++queries;
            if (got != want) {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "operation %zu, %s() = %lld, expected %lld",
                              i, bid ? "best_bid" : "best_ask", (long long)got, (long long)want);
                return hftu::check_failed("heldout", msg);
            }
            continue;
        }
        ref.apply(op);
    }
    std::fprintf(stderr, "  heldout: %zu answers verified (%zu operations)\n", queries, ops.size());
    return true;
});

static hftu::RegisterBenchmark reg_solution(
    "BM_Solution", 100'000,
    [](int iterations) -> uint64_t {
        const auto ops = generate_workload(100'000);
        return timed_runs("BM_Solution", ops, iterations);
    }
);

int main() {
    hftu::run_benchmarks();
    return 0;
}
