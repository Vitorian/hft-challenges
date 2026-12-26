// Implied Curve benchmark: replays a dataset on a market clock and scores your answers.
//
//   ./benchmark [data/public.icv]          the published rate (50 updates per second on average)
//   C=0 ./benchmark                        no clock: every update is handled before its checkpoint
//   C=<cycles> ./benchmark                 TSC cycles per mean gap between updates
//
// What it does (README has the rules): setup and warmup (cap 5 s together), off the clock; then the
// stream on one clock, in packets (the updates of one event).  Packet j arrives at arrival[j] * C
// / 1000 cycles; your solution is one core: it takes packet j when it arrives or when it is free, and the answers of a call land when the call
// ends.  Rebalances come on a published schedule and take clock time too.  At each hidden
// checkpoint (always between packets): if you have handled every packet so far, every answer must be exact (else the run
// fails); if you lag, each answer is scored at what its lots cost now.  Regret against the exact
// optimum, a missing answer at the trivial cost plus a surcharge.
#include <cmath>
#include <span>
#include <chrono>
#include <deque>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <x86intrin.h>
#include <sys/resource.h>
#include <unistd.h>

#include "solution/solution.h"
#include <thread>

using namespace hftu;

namespace {

struct OptLine { int ckpt, target, side, status; i64 cost, trivial; };

struct Dataset {
    Static st;
    std::vector<Update> warmup, stream;
    std::vector<size_t> pk;                            // packet p = stream[pk[p], pk[p+1])
    std::vector<i64> arrival;                          // per packet, in 1/1000 of the mean update gap
    std::vector<int> ckpts;
    std::vector<OptLine> opt;
    std::map<std::tuple<int, int, int>, i64> greedy;   // (ckpt, target, side) -> cost
};

void expect(std::istream& in, const char* word) {
    std::string w;
    in >> w;
    if (w != word) throw std::runtime_error(std::string("expected ") + word + ", got " + w);
}

Dataset load(const char* path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open dataset");
    Dataset d;
    Static& s = d.st;
    expect(in, "ICV2");
    int ver;
    in >> ver;
    in >> s.Q >> s.U >> s.fee_lot >> s.fee_fixed >> s.rebalance_every >> s.n_basis >> s.P_MIN
       >> s.trivial_T >> s.missing_S;
    int n;
    expect(in, "products");
    in >> n;
    s.products.resize(n);
    for (auto& p : s.products) {
        int nv;
        in >> p.cpt >> p.cls >> p.mean_lot >> p.depth >> nv;
        p.vec.resize(nv);
        for (auto& e : p.vec) in >> e.month >> e.qty;
    }
    expect(in, "profile");
    for (auto& row : s.profile) for (int& v : row) in >> v;
    expect(in, "lambda");
    for (int& v : s.lambda) in >> v;
    expect(in, "regime_matrix");
    for (auto& row : s.regime_matrix) for (int& v : row) in >> v;
    expect(in, "tables");
    in >> s.tables.M_MAX >> s.tables.N_MAX;
    size_t cells = size_t(4) * (s.tables.M_MAX + 1) * s.tables.N_MAX;
    s.tables.P.resize(cells);
    s.tables.C.resize(cells);
    for (int& v : s.tables.P) in >> v;
    for (int& v : s.tables.C) in >> v;
    for (auto [name, vec] : {std::pair{"warmup", &d.warmup}, std::pair{"stream", &d.stream}}) {
        expect(in, name);
        in >> n;
        vec->resize(n);
        for (auto& u : *vec) in >> u.inst >> u.side >> u.action >> u.price >> u.qty;
    }
    if (ver >= 3) {                                    // the updates of one event travel together
        expect(in, "packets");
        in >> n;
        d.pk.assign(1, 0);
        for (int p = 0; p < n; ++p) { int z; in >> z; if (z <= 0) throw std::runtime_error("empty packet"); d.pk.push_back(d.pk.back() + size_t(z)); }
        if (d.pk.back() != d.stream.size()) throw std::runtime_error("packets do not cover the stream");
    } else {                                           // version 2: one update per packet
        d.pk.resize(d.stream.size() + 1);
        for (size_t j = 0; j < d.pk.size(); ++j) d.pk[j] = j;
    }
    if (ver >= 2) {
        expect(in, "arrivals");
        in >> n;
        d.arrival.resize(n);
        for (i64& t : d.arrival) in >> t;
    } else {
        d.arrival.resize(d.stream.size());
        for (size_t j = 0; j < d.arrival.size(); ++j) d.arrival[j] = i64(j) * 1000;
    }
    if (d.arrival.size() + 1 != d.pk.size()) throw std::runtime_error("one arrival per packet expected");
    expect(in, "checkpoints");
    in >> n;
    d.ckpts.resize(n);
    for (int& c : d.ckpts) in >> c;
    {
        std::vector<char> end(d.stream.size(), 0);
        for (size_t p = 0; p + 1 < d.pk.size(); ++p) end[d.pk[p + 1] - 1] = 1;
        for (int c : d.ckpts)
            if (c < 0 || size_t(c) >= end.size() || !end[size_t(c)]) throw std::runtime_error("checkpoint inside a packet");
    }
    expect(in, "optimum");
    in >> n;
    d.opt.resize(n);
    for (auto& o : d.opt) in >> o.ckpt >> o.target >> o.side >> o.status >> o.cost >> o.trivial;
    expect(in, "greedy");
    in >> n;
    for (int i = 0; i < n; ++i) {
        int c, t, sd;
        i64 cost;
        in >> c >> t >> sd >> cost;
        d.greedy[{c, t, sd}] = cost;
    }
    if (!in) throw std::runtime_error("dataset truncated");
    return d;
}

double pct(std::vector<uint64_t> v, double p) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return double(v[std::min(v.size() - 1, size_t(p * v.size()))]);
}

}  // namespace

// One clock, like a live feed.  Packet j of the stream arrives at arrival[j]*C/1000 TSC cycles (C =
// the published cycles per mean gap between updates; the arrival times are bursty, from the dataset).  The solution is one core: it takes packet j when it arrives or
// when it is free, and the answers it returns land when that call ends.  A rebalance is the same,
// only longer.  A checkpoint is the last update i of a packet; it is read just before the next
// packet arrives, against the true books after update i.  If the solution has handled that packet
// and nothing is still in flight, it
// is "current" and every answer must be exact (else the run fails).  Otherwise it is "lagging":
// each answer is scored at what its lots really cost now, and one that cannot be filled counts as
// missing.  The shape of an answer (lots add up to Q of the target) is always checked.
// Resident memory now, in KB (the baseline of the memory cap, taken before the solution exists).
// Peak resident memory of this program, in KB.  VmHWM starts afresh at exec, unlike ru_maxrss,
// which keeps the peak of the program that started the benchmark.
static long peak_kb() {
    long kb = 0;
    if (FILE* f = std::fopen("/proc/self/status", "r")) {
        char line[256];
        while (std::fgets(line, sizeof line, f))
            if (std::sscanf(line, "VmHWM: %ld", &kb) == 1) break;
        std::fclose(f);
    }
    return kb;
}
static long rss_now_kb() {
    long pages = 0, resident = 0;
    if (FILE* f = std::fopen("/proc/self/statm", "r")) {
        if (std::fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0;
        std::fclose(f);
    }
    return resident * (sysconf(_SC_PAGESIZE) / 1024);
}

// The validation report on stderr, in the certified worker's format (hft-worker manifest.py):
// every run prints the four checks in this order, and a failed run prints {"error": ...} on
// stdout instead of a score.  The names are all a member is told about a failed check.
static void report(bool exact, bool shape, bool time, bool memory) {
    std::fprintf(stderr, "Running 4 validation(s)...\n");
    std::fprintf(stderr, "  exact_answers: %s\n", exact ? "PASS" : "FAIL");
    std::fprintf(stderr, "  well_formed_answers: %s\n", shape ? "PASS" : "FAIL");
    std::fprintf(stderr, "  time_limits: %s\n", time ? "PASS" : "FAIL");
    std::fprintf(stderr, "  memory: %s\n", memory ? "PASS" : "FAIL");
}

template <class Sol>
int run(Sol& sol, const Dataset& d, const std::string& which, int T_arg, double C, long base_kb) {
    Static s = d.st;
    const int REB_MEAN = s.rebalance_every;      // the schedule is published (below)
    const bool noclock = C <= 0;                 // C=0: every update handled before its checkpoint
    const double SETUP_CAP_S = 5.0, REB_CAP_S = 1.0, MEM_CAP_MB = 1024.0;
    int n = int(s.products.size());
    Market truth(s);

    auto t0 = std::chrono::steady_clock::now();  // the setup cap covers setup and the warmup
    sol.setup(s);

    // out arrives empty at every call with room for one answer per product and side: after the
    // call (off the clock) the harness copies the answers and clears it, which keeps its capacity.
    std::vector<Answer> changes;
    changes.reserve(size_t(n) * 2);
    std::vector<char> have(size_t(n) * 2, 0);
    std::vector<Answer> table(size_t(n) * 2);
    std::vector<i64> acc;
    std::vector<char> seen;
    size_t bad_shape = 0;
    auto keep = [&](std::vector<Answer>& o) {
        std::vector<Answer> ch;
        ch.reserve(o.size());
        for (const Answer& a : o) {
            std::string why = check_shape(s, a, acc, seen);
            if (!why.empty()) { if (++bad_shape <= 5) std::cerr << "BAD ANSWER target " << a.target << ": " << why << "\n"; continue; }
            ch.push_back(a);
        }
        o.clear();
        return ch;
    };
    auto take = [&](std::vector<Answer>& ch) {
        for (auto& a : ch) {
            size_t i = size_t(a.target) * 2 + a.side;
            have[i] = a.present;
            if (a.present) table[i] = std::move(a);
        }
        ch.clear();
    };
    {                                             // the warmup: one packet, untimed, off the clock
        for (auto& u : d.warmup) truth.apply(u);
        sol.on_packet(std::span<const Update>(d.warmup), changes);
        auto ch = keep(changes);
        take(ch);
    }
    double setup_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (setup_s > SETUP_CAP_S || bad_shape) {
        if (setup_s > SETUP_CAP_S) std::cerr << "setup and warmup took " << setup_s << " s, cap " << SETUP_CAP_S << "\n";
        report(true, bad_shape == 0, setup_s <= SETUP_CAP_S, true);
        std::printf("{\"error\": \"validation failed\"}\n");
        return 1;
    }

    // rebalances: gaps uniform in [REB_MEAN/2, 3 REB_MEAN/2] stream updates, this fixed seed (the
    // certified run uses the same schedule)
    std::vector<char> reb_after(d.stream.size(), 0);
    {
        uint64_t x = 0x9E3779B97F4A7C15ull;
        auto rnd = [&] { x ^= x << 13; x ^= x >> 7; x ^= x << 17; return x; };
        for (size_t at = 0;;) {
            at += size_t(REB_MEAN / 2 + rnd() % uint64_t(REB_MEAN + 1));
            if (at >= d.stream.size()) break;
            reb_after[at - 1] = 1;
        }
    }

    struct Pending { i64 land; std::vector<Answer> ch; size_t updates; };   // updates of the packet; 0 = a rebalance
    std::deque<Pending> inflight;
    // Virtual time in whole TSC cycles, so a call that ends exactly at a checkpoint ties exactly
    // (in floating point a tie could come out a fraction late).
    const i64 Ci = noclock ? 0 : i64(std::llround(C));
    auto at = [&](i64 a) { return a * Ci / 1000; };   // arrival in 1/1000 mean gaps -> cycles
    const i64 T_end = d.arrival.empty() ? 0 : at(d.arrival.back() + 1000);   // the run's virtual end
    i64 busy = 0;                                 // virtual time the solution is free again
    const size_t NP = d.pk.size() - 1;            // packets in the stream
    size_t next = 0;                              // next packet the solution has not had
    std::vector<uint64_t> cyc;                    // cycles per packet
    cyc.reserve(NP);
    std::vector<uint64_t> reb_cyc;
    double reb_max_s = 0;
    size_t nchanged = 0;
    unsigned aux;
    // Feed the solution everything it can start before virtual time T (it never sees an update
    // before it arrives, and the truth has already applied every update it is given).
    auto advance = [&](i64 T, size_t upto) {
        while (next <= upto) {
            i64 start = std::max(at(d.arrival[next]), busy);
            if (!noclock && start >= T) break;
            uint64_t a = __rdtscp(&aux);
            std::span<const Update> pkt(d.stream.data() + d.pk[next], d.pk[next + 1] - d.pk[next]);
            sol.on_packet(pkt, changes);
            uint64_t b = __rdtscp(&aux);
            cyc.push_back(b - a);
            busy = start + i64(b - a);
            nchanged += changes.size();
            inflight.push_back({busy, keep(changes), pkt.size()});
            bool reb = false;                         // a scheduled rebalance falls in this packet
            for (size_t j = d.pk[next]; j < d.pk[next + 1]; ++j) reb |= reb_after[j] != 0;
            if (reb && (noclock || busy < T_end)) {   // never after the run's end
                auto r0 = std::chrono::steady_clock::now();
                uint64_t ra = __rdtscp(&aux);
                sol.rebalance(changes);
                uint64_t rb = __rdtscp(&aux);
                double rs = std::chrono::duration<double>(std::chrono::steady_clock::now() - r0).count();
                reb_max_s = std::max(reb_max_s, rs);
                reb_cyc.push_back(rb - ra);
                busy += i64(rb - ra);
                inflight.push_back({busy, keep(changes), 0});
            }
            ++next;
        }
    };
    auto land = [&](i64 T) {
        while (!inflight.empty() && (noclock || inflight.front().land <= T)) { take(inflight.front().ch); inflight.pop_front(); }
    };

    size_t ck = 0, verified = 0, wrong = 0, ck_lagging = 0;
    double lag_updates_sum = 0, lag_updates_max = 0;
    std::map<int, std::vector<const OptLine*>> opt_at;
    for (auto& o : d.opt) opt_at[o.ckpt].push_back(&o);
    int T = T_arg >= 0 ? T_arg : s.trivial_T;
    size_t trivial_checked = 0, trivial_mismatch = 0;
    std::vector<i64> lotbuf;
    auto trivial = [&](int t, int side, int TT) {
        const Product& p = s.products[t];
        bool buying = side == BUY;
        truth.lots(t, buying, s.Q, lotbuf);
        i64 sum = 0;
        for (i64 v : lotbuf) sum += v;
        i64 rest = s.Q - i64(lotbuf.size()), mark = truth.mark_cash(t);
        i64 cash = buying ? sum + rest * (mark + i64(TT) * p.cpt) : -sum - rest * (mark - i64(TT) * p.cpt);
        return cash + i64(s.fee_lot) * s.Q + s.fee_fixed;
    };
    double regret_cash = 0, triv_minus_opt = 0, yours_minus_opt_present = 0, regret_lag_cash = 0;
    size_t sampled = 0, missing = 0, unfillable = 0, exact = 0, bounded = 0, present_n = 0, worse_than_trivial = 0, stale_unfillable = 0;
    double max_present_regret = 0, max_trivial_regret = 0;

    for (size_t p = 0; p < NP; ++p) {
        for (size_t j = d.pk[p]; j < d.pk[p + 1]; ++j) truth.apply(d.stream[j]);
        const size_t i = d.pk[p + 1] - 1;         // the packet's last update
        i64 Tck = at(p + 1 < NP ? d.arrival[p + 1] : d.arrival[p] + 1000);   // read when the next packet arrives
        advance(Tck, p);
        land(Tck);
        if (ck >= d.ckpts.size() || int(i) != d.ckpts[ck]) continue;
        ++ck;
        bool current = next > p && inflight.empty();
        if (!current) {
            ++ck_lagging;
            double behind = double(d.pk[p + 1]) - double(d.pk[std::min(next, p + 1)]);   // updates not yet handed over
            for (const Pending& q : inflight) behind += double(q.updates);   // handed over, answers not landed
            lag_updates_sum += behind;
            lag_updates_max = std::max(lag_updates_max, behind);
        }
        // the true cost of every answer in the table now
        std::vector<i64> now(size_t(n) * 2, NONE);
        for (int t = 0; t < n; ++t)
            for (int sd : {SELL, BUY}) {
                size_t k = size_t(t) * 2 + sd;
                if (!have[k]) continue;
                ++verified;
                now[k] = truth.price_net(table[k].net);
                if (!current) continue;
                std::string why = now[k] == NONE ? std::string("cannot be filled")
                                : now[k] != table[k].cost ? "cost " + std::to_string(table[k].cost) + " reported, " + std::to_string(now[k]) + " true"
                                : std::string();
                if (!why.empty() && ++wrong <= 5)
                    std::cerr << "WRONG at update " << i << " target " << t << " side " << sd << ": " << why << "\n";
            }
        for (const OptLine* o : opt_at[int(i)]) {
            ++sampled;
            size_t k = size_t(o->target) * 2 + o->side;
            if (o->status == 2) { ++unfillable; continue; }
            ++trivial_checked;
            trivial_mismatch += trivial(o->target, o->side, s.trivial_T) != o->trivial;
            i64 triv = trivial(o->target, o->side, T);
            if (o->status == 1) { ++bounded; continue; }   // only a lower bound is known: not scored
            i64 surcharge = i64(s.missing_S) * s.products[o->target].cpt * s.Q;
            triv_minus_opt += double(triv - o->cost);
            max_trivial_regret = std::max(max_trivial_regret, double(triv - o->cost) / double(s.Q));
            if (!have[k] || now[k] == NONE) {
                ++missing;
                stale_unfillable += have[k];
                // never below the surcharge: withholding an answer must not beat the optimum
                double miss = double(std::max<i64>(triv - o->cost, 0) + surcharge);
                regret_cash += miss;
                if (!current) regret_lag_cash += miss;
            } else {
                i64 r = now[k] - o->cost;
                if (r < 0) { std::cerr << "NEGATIVE regret: reference optimum is wrong\n"; return 1; }
                regret_cash += double(r);
                if (!current) regret_lag_cash += double(r);
                yours_minus_opt_present += double(r);
                worse_than_trivial += now[k] > triv;
                max_present_regret = std::max(max_present_regret, double(r) / double(s.Q));
                exact += r == 0;
                ++present_n;
            }
        }
    }
    double mem_mb = double(peak_kb() - base_kb) / 1024.0;
    bool cap_fail = reb_max_s > REB_CAP_S || mem_mb > MEM_CAP_MB || bad_shape;

    double mean = 0;
    for (auto c : cyc) mean += double(c);
    mean /= double(std::max<size_t>(1, cyc.size()));
    double rmean = 0;
    for (auto c : reb_cyc) rmean += double(c);
    rmean /= double(std::max<size_t>(1, reb_cyc.size()));
    size_t scored = sampled - unfillable - bounded;
    if (scored == 0) { std::cerr << "no scored sample: the dataset cannot score a run\n"; return 1; }
    // The certified score is rounded once, from the exact total: regret is a sum of
    // whole cash amounts, never negative, far below 2^53, so the double holds it exactly.
    const i64 regret_total = i64(std::llround(regret_cash)), denom = i64(scored) * s.Q;
    const i64 score_certified = (2 * regret_total + denom) / (2 * denom);   // round half up
    double per_lot = s.Q;   // scores in cash per lot (1 cash = 1/100 of a month tick)
    const bool failed = wrong || cap_fail;
    report(wrong == 0, bad_shape == 0, reb_max_s <= REB_CAP_S, mem_mb <= MEM_CAP_MB);
    std::printf("{\n");
    if (failed) std::printf(" \"error\": \"validation failed\",\n");
    else        // the score the worker records: regret, cash per lot, rounded once (0 = optimal)
        std::printf(" \"benchmarks\": [{\"name\": \"BM_Solution\", \"score\": %lld, \"ops_per_iteration\": 1, \"iterations\": 1}],\n",
                    (long long)score_certified);
    std::printf(" \"score_certified\": %lld, \"regret_cash_total\": %lld, \"scored_samples\": %zu,\n",
                (long long)score_certified, (long long)regret_total, scored);
    std::printf(" \"solution\": \"%s\", \"products\": %d, \"Q\": %d, \"C_cycles_per_update\": %.0f,\n", which.c_str(), n, s.Q, C);
    std::printf(" \"setup_s\": %.4f, \"mem_mb\": %.1f, \"rebalances\": %zu, \"rebalance_cycles_mean\": %.0f, \"rebalance_max_s\": %.4f, \"cap_fail\": %d, \"bad_shape\": %zu,\n",
                setup_s, mem_mb, reb_cyc.size(), rmean, reb_max_s, int(cap_fail), bad_shape);
    std::printf(" \"updates\": %zu, \"packets\": %zu, \"handled\": %zu, \"cycles_per_packet_mean\": %.0f, \"p50\": %.0f, \"p99\": %.0f, \"max\": %.0f,\n",
                d.stream.size(), NP, cyc.size(), mean, pct(cyc, 0.5), pct(cyc, 0.99), pct(cyc, 1.0));
    std::printf(" \"answers_changed_mean\": %.2f,\n", double(nchanged) / double(std::max<size_t>(1, cyc.size())));
    std::printf(" \"checkpoints\": %zu, \"lagging\": %zu, \"lag_updates_mean\": %.1f, \"lag_updates_max\": %.0f, \"verified\": %zu, \"wrong\": %zu,\n",
                ck, ck_lagging, ck_lagging ? lag_updates_sum / ck_lagging : 0.0, lag_updates_max, verified, wrong);
    std::printf(" \"sampled\": %zu, \"unfillable\": %zu, \"lower_bound_only\": %zu, \"missing\": %zu, \"stale_unfillable\": %zu, \"present\": %zu, \"exact\": %zu,\n",
                sampled, unfillable, bounded, missing, stale_unfillable, present_n, exact);
    std::printf(" \"score\": %.3f,\n", scored ? regret_cash / scored / per_lot : 0.0);   // regret, cash per lot, lower is better
    std::printf(" \"of_which_at_lagging_checkpoints\": %.3f,\n", scored ? regret_lag_cash / scored / per_lot : 0.0);
    std::printf(" \"regret_cash_per_lot_present_only\": %.3f,\n", present_n ? yours_minus_opt_present / present_n / per_lot : 0.0);
    std::printf(" \"trivial_T_ticks\": %d, \"trivial_checked_vs_python\": %zu, \"trivial_mismatch\": %zu,\n", T, trivial_checked, trivial_mismatch);
    std::printf(" \"trivial_regret_cash_per_lot\": %.3f,\n", scored ? triv_minus_opt / scored / per_lot : 0.0);
    std::printf(" \"present_worse_than_trivial\": %zu, \"max_present_regret_cash_per_lot\": %.3f, \"max_trivial_regret_cash_per_lot\": %.3f\n",
                worse_than_trivial, max_present_regret, max_trivial_regret);
    std::printf("}\n");
    return failed ? 1 : 0;
}

static double tsc_hz() {
    auto t0 = std::chrono::steady_clock::now();
    uint64_t a = __rdtsc();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    uint64_t b = __rdtsc();
    return double(b - a) / std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

int main(int argc, char** argv) {
    // The certified run has no arguments and finds data/certified.icv; your copy has only the public set.
    const char* path = argc > 1 ? argv[1]
                     : std::ifstream("data/certified.icv").good() ? "data/certified.icv" : "data/public.icv";
    constexpr double RATE = 50.0;                      // published mean updates per second
    double C = getenv("C") ? atof(getenv("C")) : tsc_hz() / RATE;
    Dataset d = load(path);
    long base_kb = rss_now_kb();                       // before the solution exists
    Solution sol;
    return run(sol, d, "solution", -1, C, base_kb);
}
