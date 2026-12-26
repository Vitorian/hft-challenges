# Challenge 21: Implied Curve

An energy futures curve trades as many products at once: monthly contracts, spreads between two
months, quarters, seasons, calendar years, spreads between strips. Any product can be bought in
more ways than one. A quarter can be bought as itself, or as its three months, or as one month and
a spread, or as a season minus another quarter. Each route has its own prices, depths and fees. The
best route changes as the books move.

Your program keeps, for every product and both sides, the cheapest way to buy or sell **Q = 24
lots** of it right now, while the market updates arrive.

## The problem

**Products.** A product is a vector of month quantities. A month is `{m: 1}`, a spread
`{a: 1, b: -1}`, a quarter `{a: 1, a+1: 1, a+2: 1}`. You get the vectors, not the names, and
nothing else about a product is special.

**An answer** for target `t`, side buy, is a set of net positions `x_k` in any products with

    sum over k of x_k * vec_k  =  Q * vec_t        (sell: -Q * vec_t)

and `|x_k| <= U = 48`. Its cost is what those lots cost on the books:

- for each product with `x_k != 0`, the first `|x_k|` lots of its book on the side you trade, best
  first (`Market::lots()`);
- plus `fee_lot` = 25 cash per lot traded, plus `fee_fixed` = 300 cash per product used. The fees
  are fixed cash amounts for every product (0.25 and 3 month ticks), not ticks of the product.

You report the positions and the cost. If no positions can make Q lots, you report no answer.

**The book of a product** has two kinds of lots, merged best first:

- *aggressive lots*: the resting levels you can take;
- *passive lots*: lots you could expect to get filled by quoting at the touch. Their price comes
  from a published fill-probability model (tables `P` and `C`, by market regime, expected volume
  and queue position). They are offered while the fill probability is at least `P_MIN`.

The expected volume of a product depends on the time-of-day bucket (a published profile per kind
of product) and the market regime (published multipliers and transition weights). Both change
during the run, so the cheapest route rotates during the day.

Every rule above is code, in [implied_curve.h](implied_curve.h). The benchmark uses exactly that
code to check you. `Market::price_net()` is the price of an answer.

**Units.** Prices are integers. "Cash" is 1/100 of one tick of one month on one lot. A product's
price tick is worth `cpt` cash: 100 for a month or a spread of months, 100 times the months for a
strip, and for a spread of strips 100 times the months of one leg (300 for a quarter spread).

## The API

```cpp
class Solution {
public:
    void setup(const Static& s);                                // once, untimed
    void on_packet(std::span<const Update> packet,              // every packet, timed
                   std::vector<Answer>& out);
    void rebalance(std::vector<Answer>& out);                   // now and then
};
```

`out` is empty at every call, with capacity reserved for one answer per product and side (as long
as you keep the vector you were given: swap in another and the next call gets that one); the
benchmark copies what you added after the call, off the clock. An `Answer` is the target, the side,
`present`, the cost and `net`, its legs. In `implied_curve.h`: `Term` (month, qty) makes up a
product, `Level` (price, qty) is a resting level of a book, `Leg` (product, lots) is a part of an
answer.

- `setup` gets everything static: Q, U, fees, the products, the fill-probability tables, the
  profiles, the regime matrix. Memory: at most **1 GB** for the whole run, counted from before your
  `Solution` is constructed.
- Then the **warmup**: the updates that build the opening books and marks go to `on_packet` as
  one packet, off the clock. The answers you add then carry into the stream. `setup` and the warmup together may
  take at most **5 s**.
- `on_packet` gets one **packet**: the market updates of one event, in order, as an exchange
  sends them together. An update is an add, modify or delete of a level of a product's book, a
  mark set or shifted for a range of months, a new regime, a new time-of-day bucket, or a new base
  volume for a product (`Market::apply()` defines each one). A packet is a single book change, or
  a move of the curve with every mark shift and every order it pulls, or a large order arriving or
  leaving. Apply them all; then add to `out` **every answer that changed**: a new or re-priced
  answer (`present = true`, its positions and its cost), or a withdrawn one (`present = false`).
  If one target and side appears twice in `out`, the last one counts. An answer you do not touch
  stays as you last gave it. You only need answers right for the state after the whole packet.
- `rebalance` is called after some packets, on a published schedule: gaps drawn uniformly from
  125 to 375 updates (`Static::rebalance_every` = 250 is the mean) with the fixed seed in
  `benchmark.cpp`; the rebalance comes after the packet that holds the scheduled update. The certified run uses the same schedule. Use it, or not, for heavier work. It
  may add answers too. It may take at most **1 s**, and it is not free: it takes clock time like
  any call.

The skeleton in [solution/](solution/) answers every product from its own book only. Every answer
it gives is exact, and it gives very few.

## The clock

The market does not wait for you. The benchmark runs one clock:

- Packets arrive in bursts, at **50 updates per second on average**. Most packets are one
  update; a move of the whole curve can carry more than a hundred. The activity level itself
  swings between quiet and busy stretches, from about a quarter of the mean to about 50 times it,
  as on a real feed.
- Your solution is one core. It takes a packet when the packet arrives, or when it has finished
  the previous one. The answers of a call land when the call ends. A rebalance takes clock time
  like any call: while it runs, packets queue up.
- At hidden checkpoints the benchmark reads your answers against the true books:
  - if you have handled every update so far and every answer has landed (a rebalance still
    running counts as not landed), you are **current**: every answer you show must be exact
    (positions that add up, the right cost), or the run fails;
  - if you are behind, you are **lagging**: each answer is scored at what its lots really cost now,
    and an answer whose lots can no longer be filled counts as missing. A lagging answer that is
    still optimal scores 0.
- Checkpoints fall only between packets. A checkpoint is read at the moment the next packet
  arrives; answers that land exactly then count.
- When the stream ends, the run ends: updates you have not reached by then are never given to you.
- A malformed answer (lots that do not add up to Q of the target, a product out of range, more than
  U lots of one product) fails the run, current or lagging.

So speed is not scored separately. Being slow costs you exactly what it costs a real desk: stale
prices.

## Scoring

At a current checkpoint every answer you show is checked. The score itself uses a sample: at each
checkpoint the benchmark takes a sample of targets and sides for which an answer can be made, and
compares yours with the exact optimum (computed offline). Samples for which only a lower bound of
the optimum is known are not scored.

- **present answer**: its cost minus the optimum's;
- **missing answer** (an optimum exists, you give none): the cost of the trivial answer (the
  target's own book for as many lots as it has, the rest at the mark plus 20 ticks, or minus 20
  for a sale, fees included) minus the optimum, but never less than 0, plus a surcharge of 1 tick
  per lot. A missing answer never scores better than the optimum.

These 20 ticks and the surcharge are ticks of the target product: for a strip of n months, n times
a month's tick. The **score** is the mean in cash per lot (cash / Q; 1 cash is 1/100 of a month tick, so 100 is
one month tick per lot). Lower is better; 0 means every sampled answer was optimal (answers outside
the sample are checked for exactness when you are current, not for optimality). The certified
score is rounded once, to a whole number, from the exact total (`score_certified`). A wrong answer while current fails the run.

On the public dataset the skeleton scores about 1600.

## The certified run

The certified run uses the same rules, limits and rate, with a different product set and different
seeds. Its product set follows a real exchange's listing of an energy futures curve. The certified
dataset file (products, stream, checkpoints and the optimum of every scored answer) has SHA-256

    a26c663e6e6cdc1185ac79ea17ffeb5c36d01802870cee192de7acaf0d020a95

and the file will be published when the challenge retires, so anyone can check it. Expect up to 80 months and
300 products, and a set more densely linked or less liquid in places than the public one. Do not
tune to the public products.

The certified set is also busier for your code: each update costs more work there than on the
public set, at the same rate. A solution that just keeps up on the public set will fall behind on
the certified one. Leave headroom, and check how your score holds up with less time per update
(see `C` below).

## Build and run

    cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
    ./build/benchmark data/public.icv          # at the published rate
    C=0 ./build/benchmark data/public.icv      # no clock: always current, shows your best quality
    C=4.0e7 ./build/benchmark data/public.icv  # less time, if your TSC runs at 3 GHz or more

The environment variable `C` (not the fill table `C`) sets the mean gap between updates in TSC
cycles. By default it is your machine's TSC rate divided by 50, the published rate.

It prints JSON: `score_certified` (the whole number badges use), `score`, `missing`, `lagging`
checkpoints, cycles per packet, setup time, rebalance time, memory. A run with no scored sample
fails. On stderr it prints the four checks of the certified run: `exact_answers`,
`well_formed_answers`, `time_limits` and `memory`; if one fails, the JSON says `"error"` and the
run is not scored. A failed certified run tells you only the name of the check.
