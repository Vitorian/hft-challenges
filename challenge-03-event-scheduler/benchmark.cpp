// Public benchmark for Challenge 03: Event Scheduler
//
// Workload: millions of events with varying time horizons, mixed
// schedule/cancel/advance operations. Measures per-operation P99 latency.
//
// Invariants:
//   - advance() is always called with monotonically increasing time
//   - Events fire in time order; events at the same microsecond may fire in any order
//   - This workload never reuses an event_id, but a solution must still handle it:
//     schedule() on an id that is already pending replaces it (see solution/solution.h)

// Checks (they run with the benchmark; a solution that fails one is not scored on the
// server, which runs the same kinds of checks on other data):
//   - correctness: a small stream, every answer compared with a reference scheduler
//   - reschedule:  schedule() on events that are still pending
//   - heldout:     three large streams (mixed, wide horizon, cascade), compared the same way
//   - time_order:  in the streams above, no event fires after one with a later time

#include "common/benchmark_harness.h"
#include "solution/solution.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// Operation types
// ---------------------------------------------------------------------------

struct Operation {
    enum Type : uint8_t {
        SCHEDULE,
        CANCEL,
        ADVANCE,
        QUERY_SIZE,
        QUERY_NEXT,
    };
    Type type;
    uint64_t event_id;
    int64_t time_us;
};

// ---------------------------------------------------------------------------
// Noop callback — just counts
// ---------------------------------------------------------------------------

void noop_callback(uint64_t, int64_t, void* user) {
    (*static_cast<uint64_t*>(user))++;
}

// ---------------------------------------------------------------------------
// Workload config
// ---------------------------------------------------------------------------

struct WorkloadConfig {
    size_t num_events = 500'000;      // events to prefill
    size_t timed_ops = 200'000;       // operations to measure
    int64_t time_horizon_us = 60'000'000;  // 60 seconds in microseconds
    int64_t advance_step_us = 1'000;  // advance 1ms at a time
    uint64_t seed = 42;

    // Operation mix (%); what is left is next_event_time()
    int pct_schedule = 35;
    int pct_cancel = 20;
    int pct_advance = 20;
    int pct_query_size = 15;

    // Events scheduled for one and the same microsecond (the checks only)
    size_t cascade_count = 0;
    int64_t cascade_time_us = 0;
};

struct GeneratedWorkload {
    std::vector<Operation> setup;     // prefill events (all SCHEDULE)
    std::vector<Operation> timed;     // measured operations
    int64_t start_time_us;
};

// ---------------------------------------------------------------------------
// Workload generation
// ---------------------------------------------------------------------------

GeneratedWorkload generate_workload(const WorkloadConfig& cfg) {
    std::mt19937_64 gen(cfg.seed);
    GeneratedWorkload wl;
    wl.start_time_us = 1'000'000;  // start at 1 second

    // Time distribution for new events:
    //   50% within 1ms (near-term, hot)
    //   30% within 100ms (medium)
    //   20% within full horizon (far future)
    std::uniform_int_distribution<int64_t> near_dist(1, 1'000);
    std::uniform_int_distribution<int64_t> mid_dist(1'000, 100'000);
    std::uniform_int_distribution<int64_t> far_dist(100'000, cfg.time_horizon_us);
    std::uniform_real_distribution<double> pct(0.0, 1.0);

    auto pick_offset = [&]() -> int64_t {
        double r = pct(gen);
        if (r < 0.5) return near_dist(gen);
        if (r < 0.8) return mid_dist(gen);
        return far_dist(gen);
    };

    // --- Prefill ---
    wl.setup.reserve(cfg.num_events);
    for (size_t i = 0; i < cfg.num_events; ++i) {
        wl.setup.push_back({Operation::SCHEDULE,
                            static_cast<uint64_t>(i + 1),
                            wl.start_time_us + pick_offset()});
    }
    for (size_t i = 0; i < cfg.cascade_count; ++i)
        wl.setup.push_back({Operation::SCHEDULE,
                            static_cast<uint64_t>(cfg.num_events + i + 1), cfg.cascade_time_us});

    // --- Timed operations ---
    wl.timed.reserve(cfg.timed_ops);
    const size_t prefilled = wl.setup.size();
    uint64_t next_event_id = prefilled + 1;
    int64_t current_time = wl.start_time_us;
    std::vector<uint64_t> live_ids;
    live_ids.reserve(prefilled);
    for (size_t i = 0; i < prefilled; ++i)
        live_ids.push_back(i + 1);
    const int t1 = cfg.pct_schedule, t2 = t1 + cfg.pct_cancel;
    const int t3 = t2 + cfg.pct_advance, t4 = t3 + cfg.pct_query_size;

    std::uniform_int_distribution<int> op_dist(0, 99);

    for (size_t i = 0; i < cfg.timed_ops; ++i) {
        int r = op_dist(gen);

        if (r < t1) {
            // SCHEDULE
            uint64_t eid = next_event_id++;
            wl.timed.push_back({Operation::SCHEDULE, eid, current_time + pick_offset()});
            live_ids.push_back(eid);

        } else if (r < t2 && live_ids.size() > 1000) {
            // CANCEL
            std::uniform_int_distribution<size_t> idx(0, live_ids.size() - 1);
            size_t ci = idx(gen);
            wl.timed.push_back({Operation::CANCEL, live_ids[ci], 0});
            live_ids[ci] = live_ids.back();
            live_ids.pop_back();

        } else if (r < t3) {
            // ADVANCE — monotonically increasing
            current_time += cfg.advance_step_us;
            wl.timed.push_back({Operation::ADVANCE, 0, current_time});

        } else if (r < t4) {
            // QUERY_SIZE
            wl.timed.push_back({Operation::QUERY_SIZE, 0, 0});

        } else {
            // QUERY_NEXT
            wl.timed.push_back({Operation::QUERY_NEXT, 0, 0});
        }
    }

    return wl;
}

// ---------------------------------------------------------------------------
// Latency stats
// ---------------------------------------------------------------------------

struct LatencyStats {
    uint64_t p50, p99, p999, max;
    double avg;
    size_t count;
};

LatencyStats compute_stats(std::vector<uint64_t>& lat) {
    if (lat.empty()) return {};
    std::sort(lat.begin(), lat.end());
    size_t n = lat.size();
    uint64_t sum = 0;
    for (auto l : lat) sum += l;
    return {
        lat[n * 50 / 100],
        lat[std::min(n - 1, n * 99 / 100)],
        lat[std::min(n - 1, n * 999 / 1000)],
        lat.back(),
        static_cast<double>(sum) / static_cast<double>(n),
        n,
    };
}

// ---------------------------------------------------------------------------
// Execute one operation
// ---------------------------------------------------------------------------

inline void execute_op(hftu::EventScheduler& sched, const Operation& op,
                       uint64_t& fire_count) {
    switch (op.type) {
        case Operation::SCHEDULE:
            sched.schedule(op.event_id, op.time_us);
            break;
        case Operation::CANCEL:
            hftu::do_not_optimize(sched.cancel(op.event_id));
            break;
        case Operation::ADVANCE: {
            uint32_t n = sched.advance(op.time_us, noop_callback, &fire_count);
            hftu::do_not_optimize(n);
            break;
        }
        case Operation::QUERY_SIZE:
            hftu::do_not_optimize(sched.size());
            break;
        case Operation::QUERY_NEXT:
            hftu::do_not_optimize(sched.next_event_time());
            break;
    }
}

// ---------------------------------------------------------------------------
// Checks: a reference scheduler, and the comparison with it
// ---------------------------------------------------------------------------

struct Fired { uint64_t event_id; int64_t time_us; };

class ReferenceScheduler {
    std::multimap<int64_t, uint64_t> timeline_;
    std::unordered_map<uint64_t, std::multimap<int64_t, uint64_t>::iterator> lookup_;
public:
    void schedule(uint64_t eid, int64_t t) {
        auto it = lookup_.find(eid);
        if (it != lookup_.end()) { timeline_.erase(it->second); lookup_.erase(it); }
        lookup_[eid] = timeline_.emplace(t, eid);
    }
    bool cancel(uint64_t eid) {
        auto it = lookup_.find(eid);
        if (it == lookup_.end()) return false;
        timeline_.erase(it->second); lookup_.erase(it);
        return true;
    }
    // Returns the fired events, in time order
    std::vector<Fired> advance(int64_t new_time) {
        std::vector<Fired> fired;
        while (!timeline_.empty() && timeline_.begin()->first <= new_time) {
            auto it = timeline_.begin();
            fired.push_back({it->second, it->first});
            lookup_.erase(it->second);
            timeline_.erase(it);
        }
        return fired;
    }
    uint64_t size() const { return lookup_.size(); }
    int64_t next_event_time() const {
        return timeline_.empty() ? INT64_MAX : timeline_.begin()->first;
    }
};

// ---------------------------------------------------------------------------
// Comparing one advance()
// ---------------------------------------------------------------------------

void record_callback(uint64_t eid, int64_t t, void* user) {
    static_cast<std::vector<Fired>*>(user)->push_back({eid, t});
}

// The first event fired after one with a later time, in any checked stream. Reported
// by its own validation, so that a member whose only mistake is the order reads that and
// not "correctness".
std::string first_order_violation;

// Compares what one advance() fired with the reference: count returned, events, the time
// given to the callback. Writes what differed to msg and returns false, or records an
// order violation and returns true.
bool same_advance(int64_t now, uint32_t returned, std::vector<Fired> got, std::vector<Fired> want,
                  const char* stream, size_t op_index, char* msg, size_t msg_size) {
    if (returned != got.size()) {
        std::snprintf(msg, msg_size, "advance(%ld): returned %u but called the callback %zu times (op #%zu)",
                      now, returned, got.size(), op_index);
        return false;
    }
    std::string order;
    for (size_t i = 1; i < got.size() && first_order_violation.empty(); ++i) {
        if (got[i].time_us >= got[i - 1].time_us) continue;
        char text[256];
        std::snprintf(text, sizeof(text), "%s stream, advance(%ld): event %lu (time %ld) fired after event %lu "
                      "(time %ld) (op #%zu)", stream, now, got[i].event_id, got[i].time_us,
                      got[i - 1].event_id, got[i - 1].time_us, op_index);
        order = text;
        break;
    }
    auto by_id = [](const Fired& a, const Fired& b) { return a.event_id < b.event_id; };
    std::sort(got.begin(), got.end(), by_id);
    std::sort(want.begin(), want.end(), by_id);
    size_t missing = 0, extra = 0, i = 0, j = 0;
    const Fired* wrong_time = nullptr;
    int64_t right_time = 0;
    while (i < got.size() || j < want.size()) {
        if (j == want.size() || (i < got.size() && got[i].event_id < want[j].event_id)) { ++extra; ++i; }
        else if (i == got.size() || want[j].event_id < got[i].event_id) { ++missing; ++j; }
        else {
            if (got[i].time_us != want[j].time_us && !wrong_time) { wrong_time = &got[i]; right_time = want[j].time_us; }
            ++i; ++j;
        }
    }
    if (missing || extra) {
        std::snprintf(msg, msg_size, "advance(%ld): fired %zu events, expected %zu (%zu not due or fired twice, "
                      "%zu due but not fired) (op #%zu)", now, got.size(), want.size(), extra, missing, op_index);
        return false;
    }
    if (wrong_time) {
        std::snprintf(msg, msg_size, "advance(%ld): event %lu fired with time %ld, it was scheduled for %ld (op #%zu)",
                      now, wrong_time->event_id, wrong_time->time_us, right_time, op_index);
        return false;
    }
    if (!order.empty()) first_order_violation = order;
    return true;
}

// Replays a workload on the solution and the reference, comparing every answer.
bool check_stream(const char* name, const char* stream, const WorkloadConfig& cfg) {
    const auto wl = generate_workload(cfg);
    auto user = std::make_unique<hftu::EventScheduler>();
    auto ref = std::make_unique<ReferenceScheduler>();
    for (const auto& op : wl.setup) {
        user->schedule(op.event_id, op.time_us);
        ref->schedule(op.event_id, op.time_us);
    }
    char what[400], msg[512];
    size_t i = 0, checks = 0;
    for (const auto& op : wl.timed) {
        bool ok = true;
        switch (op.type) {
            case Operation::SCHEDULE:
                user->schedule(op.event_id, op.time_us);
                ref->schedule(op.event_id, op.time_us);
                --checks;
                break;
            case Operation::CANCEL: {
                const bool u = user->cancel(op.event_id), r = ref->cancel(op.event_id);
                ok = u == r;
                if (!ok) std::snprintf(what, sizeof(what), "cancel(%lu): got %d expected %d (op #%zu)", op.event_id, u, r, i);
                break;
            }
            case Operation::ADVANCE: {
                std::vector<Fired> fired;
                const uint32_t n = user->advance(op.time_us, record_callback, &fired);
                ok = same_advance(op.time_us, n, std::move(fired), ref->advance(op.time_us), stream, i, what, sizeof(what));
                break;
            }
            case Operation::QUERY_SIZE: {
                const uint64_t u = user->size(), r = ref->size();
                ok = u == r;
                if (!ok) std::snprintf(what, sizeof(what), "size(): got %lu expected %lu (op #%zu)", u, r, i);
                break;
            }
            case Operation::QUERY_NEXT: {
                const int64_t u = user->next_event_time(), r = ref->next_event_time();
                ok = u == r;
                if (!ok) std::snprintf(what, sizeof(what), "next_event_time(): got %ld expected %ld (op #%zu, size=%lu)", u, r, i, ref->size());
                break;
            }
        }
        if (!ok) {
            std::snprintf(msg, sizeof(msg), "%s stream, %s", stream, what);
            return hftu::check_failed(name, msg);
        }
        ++checks;
        ++i;
    }
    std::fprintf(stderr, "  %s: %zu checks passed\n", stream, checks);
    return true;
}

} // anonymous namespace

static hftu::RegisterValidation val_correctness("correctness", []() -> bool {
    WorkloadConfig cfg;
    cfg.num_events = 5'000;
    cfg.timed_ops = 10'000;
    cfg.seed = 1;
    return check_stream("correctness", "small", cfg);
});

// schedule() on an id that is still pending replaces it.
static hftu::RegisterValidation val_reschedule("reschedule", []() -> bool {
    WorkloadConfig cfg;
    cfg.num_events = 5'000;
    cfg.timed_ops = 0;
    cfg.seed = 7;
    const auto wl = generate_workload(cfg);

    auto user_sched = std::make_unique<hftu::EventScheduler>();
    auto ref_sched = std::make_unique<ReferenceScheduler>();
    std::vector<uint64_t> pending;                 // ids pending in the reference
    std::unordered_map<uint64_t, size_t> slot;     // id -> index in pending
    auto add_pending = [&](uint64_t eid) {
        if (slot.emplace(eid, pending.size()).second) pending.push_back(eid);
    };
    auto drop_pending = [&](uint64_t eid) {
        auto it = slot.find(eid);
        if (it == slot.end()) return;
        const size_t i = it->second;
        slot[pending.back()] = i;
        pending[i] = pending.back();
        pending.pop_back();
        slot.erase(eid);
    };
    for (const auto& op : wl.setup) {
        user_sched->schedule(op.event_id, op.time_us);
        ref_sched->schedule(op.event_id, op.time_us);
        add_pending(op.event_id);
    }

    std::mt19937_64 gen(8);
    std::uniform_int_distribution<int64_t> near_dist(1, 1'000);
    std::uniform_int_distribution<int64_t> mid_dist(1'000, 100'000);
    std::uniform_int_distribution<int64_t> far_dist(100'000, cfg.time_horizon_us);
    std::uniform_real_distribution<double> pct(0.0, 1.0);
    auto pick_offset = [&]() -> int64_t {
        const double r = pct(gen);
        return r < 0.5 ? near_dist(gen) : r < 0.8 ? mid_dist(gen) : far_dist(gen);
    };
    std::uniform_int_distribution<int> op_dist(0, 99);

    int64_t now = wl.start_time_us;
    uint64_t next_id = cfg.num_events + 1;
    int checks = 0, reschedules = 0;
    char msg[512];
    constexpr int OPS = 10'000;

    for (int op_index = 0; op_index < OPS; op_index++) {
        const int r = op_dist(gen);
        if (r < 30 && !pending.empty()) {
            // Replace a pending event: a new time, later or earlier than its current one.
            std::uniform_int_distribution<size_t> pick(0, pending.size() - 1);
            const uint64_t eid = pending[pick(gen)];
            const int64_t t = now + pick_offset();
            user_sched->schedule(eid, t);
            ref_sched->schedule(eid, t);
            reschedules++;
        } else if (r < 42) {
            const uint64_t eid = next_id++;
            const int64_t t = now + pick_offset();
            user_sched->schedule(eid, t);
            ref_sched->schedule(eid, t);
            add_pending(eid);
        } else if (r < 52 && !pending.empty()) {
            std::uniform_int_distribution<size_t> pick(0, pending.size() - 1);
            const uint64_t eid = pending[pick(gen)];
            const bool u = user_sched->cancel(eid);
            const bool e = ref_sched->cancel(eid);
            drop_pending(eid);
            if (u != e) {
                std::snprintf(msg, sizeof(msg),
                    "cancel(%lu) of a rescheduled event: got %d expected %d (op #%d)",
                    eid, u, e, op_index);
                return hftu::check_failed("reschedule", msg);
            }
            checks++;
        } else if (r < 72) {
            now += cfg.advance_step_us;
            std::vector<Fired> user_fired;
            const uint32_t n = user_sched->advance(now, record_callback, &user_fired);
            const auto ref_fired = ref_sched->advance(now);
            for (const auto& f : ref_fired) drop_pending(f.event_id);
            if (!same_advance(now, n, std::move(user_fired), ref_fired, "reschedule",
                              static_cast<size_t>(op_index), msg, sizeof(msg)))
                return hftu::check_failed("reschedule", msg);
            checks++;
        } else if (r < 86) {
            const uint64_t u = user_sched->size(), e = ref_sched->size();
            if (u != e) {
                std::snprintf(msg, sizeof(msg),
                    "size() after rescheduling: got %lu expected %lu (op #%d)", u, e, op_index);
                return hftu::check_failed("reschedule", msg);
            }
            checks++;
        } else {
            const int64_t u = user_sched->next_event_time(), e = ref_sched->next_event_time();
            if (u != e) {
                std::snprintf(msg, sizeof(msg),
                    "next_event_time() after rescheduling: got %ld expected %ld (op #%d)",
                    u, e, op_index);
                return hftu::check_failed("reschedule", msg);
            }
            checks++;
        }
    }
    std::fprintf(stderr, "  %d checks passed over %d reschedules\n", checks, reschedules);
    return true;
});

// Three large streams. They need to be right, not fast: only the benchmark below is timed.
static hftu::RegisterValidation val_heldout("heldout", []() -> bool {
    WorkloadConfig mixed;
    mixed.seed = 2;
    WorkloadConfig wide;                    // events up to 600 s ahead, advances of 100 ms
    wide.seed = 3;
    wide.time_horizon_us = 600'000'000;
    wide.advance_step_us = 100'000;
    WorkloadConfig cascade;                 // 100,000 events at one microsecond
    cascade.seed = 4;
    cascade.num_events = 400'000;
    cascade.cascade_count = 100'000;
    cascade.cascade_time_us = 2'000'000;
    cascade.pct_schedule = 25;
    cascade.pct_cancel = 10;
    cascade.pct_advance = 40;
    return check_stream("heldout", "mixed", mixed) && check_stream("heldout", "wide horizon", wide)
        && check_stream("heldout", "cascade", cascade);
});

// Registered last: reports the first order violation the checks above recorded.
static hftu::RegisterValidation val_time_order("time_order", []() -> bool {
    return first_order_violation.empty() || hftu::check_failed("time_order", first_order_violation.c_str());
});

// ---------------------------------------------------------------------------
// Benchmark
// ---------------------------------------------------------------------------

static hftu::RegisterBenchmark reg_solution(
    "BM_Solution", 100'000,
    [](int iterations) -> uint64_t {
        WorkloadConfig cfg;
        const auto wl = generate_workload(cfg);
        std::vector<uint64_t> all_latencies;
        all_latencies.reserve(wl.timed.size() * static_cast<size_t>(iterations));

        for (int iter = 0; iter < iterations; ++iter) {
            hftu::EventScheduler sched;
            uint64_t fire_count = 0;

            // Prefill
            for (const auto& op : wl.setup)
                sched.schedule(op.event_id, op.time_us);

            // Timed phase
            for (const auto& op : wl.timed) {
                uint64_t t0 = hftu::cycle_start();
                execute_op(sched, op, fire_count);
                hftu::clobber();
                uint64_t t1 = hftu::cycle_end();
                all_latencies.push_back(t1 - t0);
            }
        }

        auto stats = compute_stats(all_latencies);
        std::fprintf(stderr, "  Latency (cycles): p50=%lu  p99=%lu  p999=%lu  max=%lu  avg=%.0f\n",
                     stats.p50, stats.p99, stats.p999, stats.max, stats.avg);

        // Return total so cycles_per_op = p99
        return stats.p99 * static_cast<uint64_t>(iterations) * wl.timed.size();
    }
);

int main() {
    hftu::run_benchmarks();
    return 0;
}
