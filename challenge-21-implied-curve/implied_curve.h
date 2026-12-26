// Implied Curve: the challenge's definitions.  Every rule of the market and of the price of an
// answer is in this file; the benchmark uses exactly this code to check you.  You may include it,
// copy it, or replace any part of it in your solution.
//
// Units.  Prices are integers.  "Cash" is 1/100 of one tick of one month on one lot, so a product
// worth vec = {(m, q)} moves sum q * 100 cash per lot when every month moves one tick.  A
// product's price tick is worth `cpt` cash (100 for a month or a spread, 100 x months for a strip).
//
// Products.  A product is a vector of month quantities: a month {m:1}, a spread {a:1, b:-1}, a
// quarter {a:1, a+1:1, a+2:1}, and so on.  Nothing else about a product is special: names are not
// given, and the certified product set differs from the public one.
//
// The book of a product: aggressive lots (the resting levels you can take) and passive lots (the
// lots you could expect to get filled by quoting at the touch, offered while their published fill
// probability is at least P_MIN).  Market::lots() merges both, best first.
//
// An answer: for every product t ("target") and side, the cheapest way to make Q lots of t from
// net positions in any products, sum x_k vec_k = Q vec_t (sell: -Q), |x_k| <= U, priced with
// Market::price_net(): each product's lots from its own curve, plus fee_lot per lot traded plus
// fee_fixed per product used.
#pragma once
#include <algorithm>
#include <array>
#include <compare>
#include <functional>
#include <memory>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace hftu {

using i64 = int64_t;
constexpr i64 NONE = std::numeric_limits<i64>::min();   // "cannot be filled"
enum { BID = 0, ASK = 1 };
enum { SELL = 0, BUY = 1 };
enum { ADD = 0, MODIFY = 1, DELETE = 2, MARK_SET = 3, MARK_SHIFT = 4, REGIME = 5, BUCKET = 6, VOLUME = 7 };

// One market update.  What each field means depends on the action (Market::apply() is the rule):
//   ADD, MODIFY, DELETE  a level of product inst's book: side BID or ASK, price in ticks of that
//                        product, qty the new lots at the level (ADD, MODIFY; unused by DELETE)
//   VOLUME               product inst's base expected volume becomes price
//   MARK_SET             month inst's mark becomes price, in half ticks
//   MARK_SHIFT           the marks of months inst..qty (both included) move by price half ticks
//   REGIME, BUCKET       the market regime (0..3) or the time-of-day bucket (0..4) becomes price
// A field an action does not use is 0.
struct Update {
    int inst;      // product (book actions, VOLUME) or first month (marks); unused otherwise
    int side;      // BID or ASK for book actions
    int action;    // ADD .. VOLUME
    i64 price;     // see above
    int qty;       // lots (ADD, MODIFY) or last month (MARK_SHIFT)
};

struct Term {                              // one month of a product
    int month;
    int qty;
    auto operator<=>(const Term&) const = default;
};

struct Product {
    int cpt;                               // cash per tick per lot: 100 for a month or a spread,
                                           // 100 x its months for a strip, 100 x the months of
                                           // one leg for a spread of strips
    int cls;                               // kind, row of Static::profile: 0 front month, 1 back
                                           // month, 2 spread, 3 strip, 4 spread of strips
    int mean_lot;                          // mean lots per level at a 100% profile
    int depth;                             // typical levels per side
    std::vector<Term> vec;                 // its months, sorted by month
};

struct Level {                             // one resting price level
    i64 price;
    int qty;
};

// The fill model: for regime r (0..3), expected volume m (0..M_MAX, Market::mu()) and queue
// position n (1..N_MAX), p() is the fill probability in 1/10000 and c() a cash term.
struct Tables {
    int M_MAX = 0;                         // largest expected volume
    int N_MAX = 0;                         // largest queue position
    std::vector<int> P, C;                 // [r][m][n], n stored at n - 1
    int p(int r, int m, int n) const { return P[(size_t(r) * (M_MAX + 1) + m) * N_MAX + (n - 1)]; }
    int c(int r, int m, int n) const { return C[(size_t(r) * (M_MAX + 1) + m) * N_MAX + (n - 1)]; }
};

// Everything a solution gets at setup.
struct Static {
    int Q;                     // lots of the target per answer (24)
    int U;                     // most lots of one product in an answer, either side (48)
    int fee_lot;               // cash per lot traded, any product (25 = 0.25 month tick)
    int fee_fixed;             // cash per product used in an answer (300 = 3 month ticks)
    int rebalance_every;       // mean stream updates between rebalances (schedule: benchmark.cpp)
    int n_basis;               // months, numbered 0 .. n_basis - 1
    int P_MIN;                 // passive lots are offered while their fill probability is at
                               // least this, in 1/10000
    int trivial_T;             // scoring: the trivial answer prices lots its book lacks at the
                               // mark plus this many ticks (20)
    int missing_S;             // scoring: surcharge per lot of a missing answer, ticks (1)
    std::vector<Product> products;
    std::array<std::array<int, 5>, 5> profile;        // [cls][bucket]: expected volume through
                                                      // the day, percent
    std::array<int, 4> lambda;                        // [regime]: expected volume multiplier,
                                                      // percent
    std::array<std::array<int, 4>, 4> regime_matrix;  // [from][to]: relative weights of the next
                                                      // regime (diagonal 0)
    Tables tables;                                    // the fill model
};

struct Leg {                               // one product of an answer
    int product;
    int lots;                              // net lots, buy positive
    bool operator==(const Leg&) const = default;
};

// One changed answer.  net = its legs: no repeated product, no zero lots, and
// sum lots_k vec_k = (+Q buy, -Q sell) vec_target.  present = false withdraws it.
struct Answer {
    int target = 0, side = 0;
    bool present = false;
    i64 cost = 0;
    std::vector<Leg> net;
};

// ---------------------------------------------------------------------------------------------
class Market {
public:
    explicit Market(const Static& s) : s_(s) {
        size_t n = s.products.size();
        book_.assign(n, {});
        marks2_.assign(s.n_basis, 0);
        base_.assign(n, 0);
        pver_.assign(n, 0);
        cache_.assign(n, {});
    }

    // Returns the product the update touches, or -1 when it touches every product.
    int apply(const Update& u) {
        if (u.action <= DELETE) {
            auto& lv = book_[u.inst][u.side];
            auto it = std::find_if(lv.begin(), lv.end(), [&](const Level& e) { return e.price == u.price; });
            if (u.action == ADD) {
                if (it != lv.end() || u.qty <= 0) fail("bad ADD");
                bool bid = u.side == BID;
                auto pos = std::find_if(lv.begin(), lv.end(), [&](const Level& e) {
                    return bid ? e.price < u.price : e.price > u.price; });
                lv.insert(pos, {u.price, u.qty});
            } else if (u.action == MODIFY) {
                if (it == lv.end() || u.qty <= 0 || it->qty == u.qty) fail("bad MODIFY");
                it->qty = u.qty;
            } else {
                if (it == lv.end()) fail("bad DELETE");
                lv.erase(it);
            }
            ++pver_[u.inst];
            return u.inst;
        }
        switch (u.action) {
        case VOLUME: base_[u.inst] = int(u.price); ++pver_[u.inst]; return u.inst;
        case MARK_SET: marks2_[u.inst] = u.price; break;
        case MARK_SHIFT: for (int m = u.inst; m <= u.qty; ++m) marks2_[m] += u.price; break;
        case REGIME: regime_ = int(u.price); break;
        case BUCKET: bucket_ = int(u.price); break;
        default: fail("bad action");
        }
        ++gver_;
        return -1;
    }

    // Levels best first: bids high to low, asks low to high.
    const std::vector<Level>& levels(int k, int side) const { return book_[k][side]; }

    i64 mark_cash(int k) const {
        i64 v = 0;
        for (auto [m, q] : s_.products[k].vec) v += i64(q) * 50 * marks2_[m];
        return v;
    }
    int mu(int k) const {
        const Product& p = s_.products[k];
        i64 v = i64(base_[k]) * s_.profile[p.cls][bucket_] * s_.lambda[regime_] / 10000;
        return int(std::min<i64>(v, s_.tables.M_MAX));
    }

    // Net cash per lot of up to n passive lots, best first, capped at the mark, while the
    // fill probability is at least P_MIN.
    void passive_lots(int k, bool buying, int n, std::vector<i64>& out) const {
        out.clear();
        const auto& lv = book_[k][buying ? BID : ASK];
        if (lv.empty()) return;
        const Product& p = s_.products[k];
        i64 best = lv[0].price;
        int queue = lv[0].qty;
        i64 mark = mark_cash(k);
        i64 d_cash = buying ? mark - best * p.cpt : best * p.cpt - mark;
        if (d_cash <= 0) fail("level on the wrong side of the mark");
        i64 s = p.cpt / 100;
        i64 d = d_cash / s;
        int mu_ = mu(k);
        const Tables& T = s_.tables;
        for (int j = 1; j <= n; ++j) {
            int nn = queue + j;
            if (nn > T.N_MAX || T.p(regime_, mu_, nn) < s_.P_MIN) break;
            i64 imp = i64(T.p(regime_, mu_, nn)) * d / 10000 + T.c(regime_, mu_, nn);
            imp = std::min<i64>(imp * s, 0);
            out.push_back(buying ? mark - imp : mark + imp);
        }
    }

    void lots(int k, bool buying, int n, std::vector<i64>& out) const {
        out.clear();
        const Product& p = s_.products[k];
        for (auto [price, q] : book_[k][buying ? ASK : BID]) {
            int take = std::min<int>(q, n - int(out.size()));
            for (int i = 0; i < take; ++i) out.push_back(price * p.cpt);
            if (int(out.size()) == n) break;
        }
        passive_lots(k, buying, n, tmp_);
        out.insert(out.end(), tmp_.begin(), tmp_.end());
        if (buying) std::sort(out.begin(), out.end());
        else std::sort(out.begin(), out.end(), std::greater<i64>());
        if (int(out.size()) > n) out.resize(n);
    }

    struct Curve { uint64_t g = ~0ull, p = ~0ull; std::vector<i64> buy, sell; };   // prefix sums

    const Curve& curve(int k) const {
        Curve& c = cache_[k];
        if (c.g == gver_ && c.p == pver_[k]) return c;
        for (int dir = 0; dir < 2; ++dir) {
            lots(k, dir == 0, s_.U, tmp2_);
            auto& pre = dir == 0 ? c.buy : c.sell;
            pre.assign(1, 0);
            for (i64 v : tmp2_) pre.push_back(pre.back() + v);
        }
        c.g = gver_;
        c.p = pver_[k];
        return c;
    }

    i64 leg_cost(int k, int x) const {
        if (x == 0) return 0;
        if (x < -s_.U || x > s_.U) return NONE;          // also keeps -x defined for INT_MIN
        const Curve& c = curve(k);
        if (x > 0) return x < int(c.buy.size()) ? c.buy[x] : NONE;
        return -x < int(c.sell.size()) ? -c.sell[-x] : NONE;
    }
    i64 leg_total(int k, int x) const {
        i64 c = leg_cost(k, x);
        if (c == NONE || x == 0) return c;
        return c + i64(s_.fee_lot) * std::abs(x) + s_.fee_fixed;
    }
    // x: (product, net lots), any order, no repeats.
    i64 price_net(std::span<const Leg> x) const {
        i64 t = 0;
        for (auto [k, q] : x) {
            if (q < -s_.U || q > s_.U) return NONE;
            i64 c = leg_total(k, q);
            if (c == NONE) return NONE;
            t += c;
        }
        return t;
    }

    int regime() const { return regime_; }
    int bucket() const { return bucket_; }

private:
    [[noreturn]] static void fail(const char* m) { throw std::runtime_error(m); }
    const Static& s_;
    std::vector<std::array<std::vector<Level>, 2>> book_;
    std::vector<i64> marks2_;
    std::vector<int> base_;
    int regime_ = 1, bucket_ = 0;
    uint64_t gver_ = 0;
    std::vector<uint64_t> pver_;
    mutable std::vector<Curve> cache_;
    mutable std::vector<i64> tmp_, tmp2_;
};

// Check the shape of an answer (products, netting to Q of the target).  Empty string = right; a
// withdrawal (present = false) is always right.
inline std::string check_shape(const Static& s, const Answer& a, std::vector<i64>& acc, std::vector<char>& seen) {
    int n = int(s.products.size());
    if (a.target < 0 || a.target >= n || (a.side != BUY && a.side != SELL)) return "bad answer header";
    if (!a.present) return "";                     // a withdrawal needs no legs
    if (a.net.empty()) return "empty answer";
    acc.assign(s.n_basis, 0);
    seen.assign(n, 0);
    for (auto [k, x] : a.net) {
        if (k < 0 || k >= n || x == 0 || seen[k]) return "bad product in answer";
        if (x < -s.U || x > s.U) return "more than U lots of one product";
        seen[k] = 1;
        for (auto [m, q] : s.products[k].vec) acc[m] += i64(x) * q;
    }
    i64 want = a.side == BUY ? s.Q : -s.Q;
    for (auto [m, q] : s.products[a.target].vec) acc[m] -= want * q;
    for (i64 v : acc) if (v) return "lots do not add up to Q of the target";
    return "";
}

}  // namespace hftu
