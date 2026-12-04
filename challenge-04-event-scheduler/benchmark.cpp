// Benchmark harness for Challenge 04: Event Scheduler (No Cancel)
// Do NOT modify this file — it will be overwritten during certified runs.
//
// Checks, as in the certified run (which uses its own seeds):
//   - "correctness": a stream with fired events rescheduled, every advance (count and
//     the events fired), size() and next_event_time() checked against a reference.
//   - "heldout": another stream with times on a 4096 ns grid (many equal times),
//     ending with advance(INT64_MAX).
//   - "timed": every answer of the timed run checked against the reference after it.
#include "common/benchmark_harness.h"
#include "solution/solution.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <unordered_set>
#include <vector>

#ifndef CH04_RESCHEDULE
#define CH04_RESCHEDULE 0
#endif

namespace {

// Scored workload: no reschedule. The timed operations are advance, size() and
// next_event_time() after a 500k prefill (decided 2026-12-03: kept so scores stay
// comparable; the validations reschedule fired events).
constexpr bool RESCHEDULE = CH04_RESCHEDULE;

// Concrete scheduler that tracks fired events
struct TestScheduler : public hftu::EventScheduler<TestScheduler> {
    uint64_t fire_count = 0;
    std::vector<hftu::Event*> fired_events;
    void fire(hftu::Event* e, int64_t) {
        ++fire_count;
        fired_events.push_back(e);
    }
    void clear_fired() { fired_events.clear(); }
};

struct Operation {
    enum Type : uint8_t { SCHEDULE, ADVANCE, QUERY_SIZE, QUERY_NEXT };
    Type type;
    int64_t time_ns;
    uint32_t event_idx;
};

struct Workload {
    std::vector<Operation> setup;
    std::vector<Operation> timed;
    std::vector<hftu::Event> events;
    int64_t start_time_ns;
};

// reschedule: fired events go back to the pool and are scheduled again (40% of
// the timed operations once the pool has events). quantum > 1: every schedule
// time is rounded up and every advance time down to a multiple of `quantum` ns, so many
// events share a time and advances land exactly on event times.
Workload generate_workload(uint64_t seed = 42, size_t num_events = 500'000,
                            size_t timed_ops = 200'000, bool reschedule = RESCHEDULE,
                            int64_t quantum = 1) {
    std::mt19937_64 gen(seed);
    Workload wl;
    wl.start_time_ns = 1'000'000'000LL;

    wl.events.resize(num_events);

    std::uniform_int_distribution<int64_t> near_dist(1, 1'000'000);
    std::uniform_int_distribution<int64_t> mid_dist(1'000'000, 100'000'000);
    std::uniform_int_distribution<int64_t> far_dist(100'000'000, 60'000'000'000LL);
    std::uniform_real_distribution<double> pct(0.0, 1.0);

    auto pick_offset = [&]() -> int64_t {
        double r = pct(gen);
        if (r < 0.5) return near_dist(gen);
        if (r < 0.8) return mid_dist(gen);
        return far_dist(gen);
    };
    auto q = [&](int64_t t) { return quantum > 1 ? (t + quantum - 1) / quantum * quantum : t; };
    auto qd = [&](int64_t t) { return quantum > 1 ? t / quantum * quantum : t; };
    // Which events are pending, to know which ones an advance frees.
    std::multimap<int64_t, uint32_t> pending;

    wl.setup.reserve(num_events);
    for (uint32_t i = 0; i < num_events; ++i) {
        const int64_t t = q(wl.start_time_ns + pick_offset());
        wl.setup.push_back({Operation::SCHEDULE, t, i});
        if (reschedule) pending.emplace(t, i);
    }

    wl.timed.reserve(timed_ops);
    int64_t current_time = wl.start_time_ns;
    std::vector<uint32_t> free_events;
    free_events.reserve(num_events);

    std::uniform_int_distribution<int> op_dist(0, 99);
    std::uniform_int_distribution<int64_t> advance_step(1'000, 1'000'000);

    for (size_t i = 0; i < timed_ops; ++i) {
        int r = op_dist(gen);
        if (r < 40 && !free_events.empty()) {
            uint32_t idx = free_events.back();
            free_events.pop_back();
            const int64_t t = q(current_time + pick_offset());
            wl.timed.push_back({Operation::SCHEDULE, t, idx});
            pending.emplace(t, idx);
        } else if (r < 70) {
            // Rounded down to the grid, so a step never exceeds advance_step's 1 ms.
            current_time = std::max(current_time + 1, qd(current_time + advance_step(gen)));
            wl.timed.push_back({Operation::ADVANCE, current_time, 0});
            // Until 2026-12-03 nothing was ever freed, so the timed run never scheduled.
            while (reschedule && !pending.empty() && pending.begin()->first <= current_time) {
                free_events.push_back(pending.begin()->second);
                pending.erase(pending.begin());
            }
        } else if (r < 85) {
            wl.timed.push_back({Operation::QUERY_SIZE, 0, 0});
        } else {
            wl.timed.push_back({Operation::QUERY_NEXT, 0, 0});
        }
    }

    return wl;
}

// ---------------------------------------------------------------------------
// Reference scheduler for correctness validation
// ---------------------------------------------------------------------------

class ReferenceScheduler {
    std::multimap<int64_t, hftu::Event*> timeline_;
public:
    void schedule(hftu::Event* e, int64_t t) {
        timeline_.emplace(t, e);
    }
    std::vector<hftu::Event*> advance(int64_t new_time) {
        std::vector<hftu::Event*> fired;
        while (!timeline_.empty() && timeline_.begin()->first <= new_time) {
            auto it = timeline_.begin();
            fired.push_back(it->second);
            timeline_.erase(it);
        }
        return fired;
    }
    uint64_t size() const { return timeline_.size(); }
    int64_t next_event_time() const {
        return timeline_.empty() ? INT64_MAX : timeline_.begin()->first;
    }
};

// ---------------------------------------------------------------------------
// Correctness validation
// ---------------------------------------------------------------------------

// Replays a workload on the solution and the reference, checking every answer.
bool check_stream(const char* name, Workload wl, bool drain = false) {

    TestScheduler user_sched;
    ReferenceScheduler ref_sched;

    // Prefill
    for (const auto& op : wl.setup) {
        user_sched.schedule(&wl.events[op.event_idx], op.time_ns);
        ref_sched.schedule(&wl.events[op.event_idx], op.time_ns);
    }

    bool all_pass = true;
    int checks = 0;
    int op_index = 0;
    char msg[512];

    for (const auto& op : wl.timed) {
        switch (op.type) {
            case Operation::SCHEDULE:
                user_sched.schedule(&wl.events[op.event_idx], op.time_ns);
                ref_sched.schedule(&wl.events[op.event_idx], op.time_ns);
                break;

            case Operation::ADVANCE: {
                user_sched.clear_fired();
                uint32_t user_count = user_sched.advance(op.time_ns);
                auto ref_fired = ref_sched.advance(op.time_ns);

                if (user_count != ref_fired.size()) {
                    std::snprintf(msg, sizeof(msg),
                        "advance(%ld): fired %u events, expected %zu (op #%d)",
                        op.time_ns, user_count, ref_fired.size(), op_index);
                    hftu::check_failed(name, msg);
                    all_pass = false;
                }

                // Verify the same events fired (order may differ). Until 2026-12-03 a
                // size mismatch skipped this check, so a solution that bypassed fire()
                // and returned the right count passed.
                if (all_pass && user_sched.fired_events.size() != ref_fired.size()) {
                    std::snprintf(msg, sizeof(msg),
                        "advance(%ld): fire() called %zu times, expected %zu (op #%d)",
                        op.time_ns, user_sched.fired_events.size(), ref_fired.size(), op_index);
                    hftu::check_failed(name, msg);
                    all_pass = false;
                }
                if (all_pass && user_sched.fired_events.size() == ref_fired.size()) {
                    std::unordered_set<hftu::Event*> user_set(
                        user_sched.fired_events.begin(), user_sched.fired_events.end());
                    std::unordered_set<hftu::Event*> ref_set(
                        ref_fired.begin(), ref_fired.end());
                    if (user_set != ref_set) {
                        std::snprintf(msg, sizeof(msg),
                            "advance(%ld): wrong events fired (op #%d)",
                            op.time_ns, op_index);
                        hftu::check_failed(name, msg);
                        all_pass = false;
                    }
                }
                checks++;
                break;
            }

            case Operation::QUERY_SIZE: {
                uint64_t u = user_sched.size();
                uint64_t r = ref_sched.size();
                if (u != r) {
                    std::snprintf(msg, sizeof(msg),
                        "size(): got %lu expected %lu (op #%d)", u, r, op_index);
                    hftu::check_failed(name, msg);
                    all_pass = false;
                }
                checks++;
                break;
            }

            case Operation::QUERY_NEXT: {
                int64_t u = user_sched.next_event_time();
                int64_t r = ref_sched.next_event_time();
                if (u != r) {
                    std::snprintf(msg, sizeof(msg),
                        "next_event_time(): got %ld expected %ld (op #%d)",
                        u, r, op_index);
                    hftu::check_failed(name, msg);
                    all_pass = false;
                }
                checks++;
                break;
            }
        }
        op_index++;
        if (!all_pass) break;
    }

    // Drain: advance(INT64_MAX) fires everything still pending.
    if (all_pass && drain) {
        user_sched.clear_fired();
        const uint32_t n = user_sched.advance(INT64_MAX);
        const size_t want = ref_sched.advance(INT64_MAX).size();
        if (n != want || user_sched.fired_events.size() != want || user_sched.size() != 0 ||
            user_sched.next_event_time() != INT64_MAX) {
            std::snprintf(msg, sizeof(msg), "advance(INT64_MAX) returned %u, fire() called %zu times, "
                          "size() %llu, next_event_time() %lld; expected %zu, %zu, 0 and INT64_MAX",
                          n, user_sched.fired_events.size(), (unsigned long long)user_sched.size(),
                          (long long)user_sched.next_event_time(), want, want);
            hftu::check_failed(name, msg);
            all_pass = false;
        }
        checks++;
    }

    if (all_pass)
        std::fprintf(stderr, "  %s: %d checks passed\n", name, checks);
    return all_pass;
}

static hftu::RegisterValidation val_correctness("correctness", []() -> bool {
    return check_stream("correctness", generate_workload(0x0B11'C004'0000'0001ULL, 5'000, 10'000, true));
});

// Another seed, 50k events, 100k operations, times on a 4096 ns grid: many events
// share a time and advances land exactly on event times. Ends with advance(INT64_MAX).
static hftu::RegisterValidation val_heldout("heldout", []() -> bool {
    return check_stream("heldout", generate_workload(0x0B11'C004'0000'0002ULL, 50'000, 100'000, true, 4096), true);
});

// ---------------------------------------------------------------------------
// Benchmarks
// ---------------------------------------------------------------------------

[[noreturn]] void fail_timed(const char* msg) {
    hftu::check_failed("timed", msg);
    std::printf("{\"error\": \"Validation failed\", \"benchmarks\": []}\n");
    std::fflush(stdout);
    std::fflush(stderr);
    std::_Exit(0);
}

// Folds one answer into the running hash of the timed run (registers only: storing
// 200k answers between the timed operations moved some P99 scores by a 62-cycle step).
inline uint64_t fold(uint64_t h, uint64_t v) { return (h ^ v) * 0x100000001B3ULL + 0x9E3779B97F4A7C15ULL; }

// The expected hash: the reference on the same operations. Per op: advance folds the
// count returned and the number of fire() calls, size and next their answer.
uint64_t expected_hash(Workload& wl, std::vector<uint32_t>* counts) {
    ReferenceScheduler ref;
    for (const auto& op : wl.setup) ref.schedule(&wl.events[op.event_idx], op.time_ns);
    uint64_t h = 0;
    for (const auto& op : wl.timed) {
        switch (op.type) {
            case Operation::SCHEDULE: ref.schedule(&wl.events[op.event_idx], op.time_ns); break;
            case Operation::ADVANCE: {
                const uint64_t n = ref.advance(op.time_ns).size();
                if (counts) counts->push_back((uint32_t)n);
                h = fold(fold(h, n), n);
                break;
            }
            case Operation::QUERY_SIZE: h = fold(h, ref.size()); break;
            case Operation::QUERY_NEXT: h = fold(h, (uint64_t)ref.next_event_time()); break;
        }
    }
    return h;
}

// Untimed replay on a fresh scheduler to name the first wrong answer.
[[noreturn]] void locate_timed_failure(Workload& wl) {
    TestScheduler sched;
    ReferenceScheduler ref;
    for (const auto& op : wl.setup) {
        sched.schedule(&wl.events[op.event_idx], op.time_ns);
        ref.schedule(&wl.events[op.event_idx], op.time_ns);
    }
    char msg[256];
    for (size_t i = 0; i < wl.timed.size(); ++i) {
        const auto& op = wl.timed[i];
        switch (op.type) {
            case Operation::SCHEDULE:
                sched.schedule(&wl.events[op.event_idx], op.time_ns);
                ref.schedule(&wl.events[op.event_idx], op.time_ns);
                break;
            case Operation::ADVANCE: {
                const size_t before = sched.fired_events.size();
                const uint32_t n = sched.advance(op.time_ns);
                const size_t calls = sched.fired_events.size() - before;
                const size_t want = ref.advance(op.time_ns).size();
                if (n != want || calls != want) {
                    std::snprintf(msg, sizeof(msg), "operation %zu: advance(%lld) returned %u and called fire() "
                                  "%zu times, expected %zu", i, (long long)op.time_ns, n, calls, want);
                    fail_timed(msg);
                }
                break;
            }
            case Operation::QUERY_SIZE:
                if (sched.size() != ref.size()) {
                    std::snprintf(msg, sizeof(msg), "operation %zu: size() = %llu, expected %llu", i,
                                  (unsigned long long)sched.size(), (unsigned long long)ref.size());
                    fail_timed(msg);
                }
                break;
            case Operation::QUERY_NEXT:
                if (sched.next_event_time() != ref.next_event_time()) {
                    std::snprintf(msg, sizeof(msg), "operation %zu: next_event_time() = %lld, expected %lld", i,
                                  (long long)sched.next_event_time(), (long long)ref.next_event_time());
                    fail_timed(msg);
                }
                break;
        }
    }
    fail_timed("an answer given during the timed run differed from the reference (not reproduced untimed)");
}

// After the timed run: the hash of its answers must match the reference's; then the
// events fired by each advance (fired_events, filled by fire() as before) must be the
// ones the reference fires.
void check_timed(Workload& wl, uint64_t h, const std::vector<hftu::Event*>& fired) {
    std::vector<uint32_t> counts;
    if (h != expected_hash(wl, &counts)) locate_timed_failure(wl);
    ReferenceScheduler ref;
    for (const auto& op : wl.setup) ref.schedule(&wl.events[op.event_idx], op.time_ns);
    size_t k = 0, begin = 0;
    for (size_t i = 0; i < wl.timed.size(); ++i) {
        const auto& op = wl.timed[i];
        if (op.type == Operation::SCHEDULE) ref.schedule(&wl.events[op.event_idx], op.time_ns);
        if (op.type != Operation::ADVANCE) continue;
        auto want = ref.advance(op.time_ns);
        const size_t end = begin + counts[k++];
        std::vector<hftu::Event*> got(fired.begin() + begin, fired.begin() + end);
        begin = end;
        std::sort(got.begin(), got.end());
        std::sort(want.begin(), want.end());
        if (got != want) {
            char msg[160];
            std::snprintf(msg, sizeof(msg), "operation %zu: advance(%lld) fired the wrong events", i, (long long)op.time_ns);
            fail_timed(msg);
        }
    }
}

struct LatencyStats {
    uint64_t p50, p99, p999, max;
    double avg;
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
    };
}

static hftu::RegisterBenchmark reg_solution(
    "BM_Solution", 100'000,
    [](int iterations) -> uint64_t {
        auto wl = generate_workload();
        std::vector<uint64_t> all_latencies;
        all_latencies.reserve(wl.timed.size() * iterations);

        for (int iter = 0; iter < iterations; ++iter) {
            TestScheduler sched;
            sched.fire_count = 0;

            for (const auto& op : wl.setup)
                sched.schedule(&wl.events[op.event_idx], op.time_ns);
            if (!sched.fired_events.empty()) fail_timed("an event fired during schedule(), before any advance");

            uint64_t h = 0;
            for (const auto& op : wl.timed) {
                uint64_t v = 0, calls = 0;
                const size_t before = sched.fired_events.size();
                uint64_t t0 = hftu::cycle_start();
                switch (op.type) {
                    case Operation::SCHEDULE:
                        sched.schedule(&wl.events[op.event_idx], op.time_ns);
                        break;
                    case Operation::ADVANCE: {
                        uint32_t n = sched.advance(op.time_ns);
                        v = n;   // copied before do_not_optimize, which may clobber n
                        hftu::do_not_optimize(n);
                        break;
                    }
                    case Operation::QUERY_SIZE: {
                        uint64_t n = sched.size();
                        v = n;
                        hftu::do_not_optimize(n);
                        break;
                    }
                    case Operation::QUERY_NEXT: {
                        int64_t t = sched.next_event_time();
                        v = (uint64_t)t;
                        hftu::do_not_optimize(t);
                        break;
                    }
                }
                hftu::clobber();
                uint64_t t1 = hftu::cycle_end();
                all_latencies.push_back(t1 - t0);
                // After the timing window: fold the answer into the run's hash.
                if (op.type == Operation::ADVANCE) {
                    calls = sched.fired_events.size() - before;
                    h = fold(fold(h, v), calls);
                } else if (op.type != Operation::SCHEDULE) {
                    h = fold(h, v);
                }
            }
            check_timed(wl, h, sched.fired_events);
        }

        auto stats = compute_stats(all_latencies);
        std::fprintf(stderr, "  Latency (cycles): p50=%lu  p99=%lu  p999=%lu  max=%lu  avg=%.0f\n",
                     stats.p50, stats.p99, stats.p999, stats.max, stats.avg);

        return stats.p99 * static_cast<uint64_t>(iterations) * wl.timed.size();
    }
);

} // anonymous namespace

int main() {
    hftu::run_benchmarks();
    return 0;
}
