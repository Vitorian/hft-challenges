#pragma once
// Your solution.  The benchmark calls, in this order:
//   setup(s)            once, off the clock
//   on_packet(p, out)   once with the whole warmup as one packet, off the clock (setup and
//                       warmup: at most 5 s), then for every packet of the stream, on the clock:
//                       apply its updates and add every answer that changed to out (if one
//                       target and side appears twice, the last one counts)
//   rebalance(out)      after some packets, on a published schedule (at most 1 s each);
//                       it takes clock time like any call (see README)
// Memory: at most 1 GB for the whole run.
// Everything you may use is in ../implied_curve.h.  You may change anything in this directory.
#include <span>
#include <vector>

#include "../implied_curve.h"

namespace hftu {

class Solution {
public:
    void setup(const Static& s);
    void on_packet(std::span<const Update> packet, std::vector<Answer>& out);
    void rebalance(std::vector<Answer>& out);

private:
    void refresh(int target, std::vector<Answer>& out);

    const Static* s_ = nullptr;
    std::unique_ptr<Market> m_;
    struct Held { bool present = false; i64 cost = 0; };
    std::vector<Held> held_;            // [target * 2 + side]
    std::vector<char> touched_;         // [product]: changed by this packet
    std::vector<int> list_;             // the products in touched_
};

}  // namespace hftu
