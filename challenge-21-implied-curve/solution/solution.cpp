// The skeleton: every answer from the target's own book only.  It is correct (every answer it
// gives is exact) and very weak: most answers need other products, and this gives none for them.
#include "solution.h"

namespace hftu {

void Solution::setup(const Static& s) {
    s_ = &s;
    m_ = std::make_unique<Market>(s);
    held_.assign(s.products.size() * 2, {});
    touched_.assign(s.products.size(), 0);
}

void Solution::on_packet(std::span<const Update> packet, std::vector<Answer>& out) {
    // Apply the whole packet first, then price each product it touched once.
    bool all = false;
    for (const Update& u : packet) {
        int k = m_->apply(u);          // the product the update touches, -1 = every product
        if (k < 0) all = true;
        else if (!touched_[size_t(k)]) { touched_[size_t(k)] = 1; list_.push_back(k); }
    }
    if (all)
        for (int t = 0; t < int(s_->products.size()); ++t) refresh(t, out);
    else
        for (int k : list_) refresh(k, out);
    for (int k : list_) touched_[size_t(k)] = 0;
    list_.clear();
}

void Solution::rebalance(std::vector<Answer>&) {}

void Solution::refresh(int t, std::vector<Answer>& out) {
    for (int side : {BUY, SELL}) {
        int x = side == BUY ? s_->Q : -s_->Q;
        i64 cost = m_->leg_total(t, x);      // Q lots of t on its own book, fees included
        bool present = cost != NONE;
        Held& h = held_[size_t(t) * 2 + side];
        if (h.present == present && (!present || h.cost == cost)) continue;
        h = {present, present ? cost : 0};
        Answer a{t, side, present, present ? cost : 0, {}};
        if (present) a.net = {{t, x}};      // one leg: x lots of the target itself
        out.push_back(std::move(a));
    }
}

}  // namespace hftu
