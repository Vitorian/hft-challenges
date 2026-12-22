// Benchmark harness for Challenge 09: FIX Parser
// Do NOT modify this file — it will be overwritten during certified runs.

#include "common/benchmark_harness.h"
#include "solution/solution.h"

#include <span>
#include <string>
#include <vector>
#include <cstdio>

namespace {

// --- FIX message generator ---

static constexpr char SOH = '\x01';

const char* MSG_TYPES[] = {"D", "8", "F", "G"};
const char* SIDES[] = {"1", "2"};
const char* TIFS[] = {"0", "1", "2", "3", "4"};
const char* ORD_TYPES[] = {"1", "2", "3", "4"};
const char* CURRENCIES[] = {"USD", "EUR", "GBP", "JPY", "CHF"};
const char* EXCHANGES[] = {"XNAS", "XNYS", "ARCX", "BATS", "EDGA", "IEXG"};
const char* ACCOUNTS[] = {"ACCT001", "ACCT002", "ACCT003", "HEDGE-MAIN", "PROP-ALPHA", "CLIENT-7792"};

const char* SYMBOLS[] = {
    "AAPL", "MSFT", "GOOGL", "AMZN", "TSLA", "META", "NVDA", "AVGO",
    "JPM", "V", "JNJ", "WMT", "XOM", "LLY", "MA", "COST",
    "ORCL", "MU", "ASML", "TSM", "NFLX", "ADBE", "CRM", "AMD",
};
constexpr size_t NUM_SYMBOLS = sizeof(SYMBOLS) / sizeof(SYMBOLS[0]);

// Generate a random text field of given length
std::string random_text(std::mt19937_64& gen, int len) {
    static const char chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 -_.";
    std::string s(len, ' ');
    std::uniform_int_distribution<int> dist(0, sizeof(chars) - 2);
    for (int i = 0; i < len; ++i) s[i] = chars[dist(gen)];
    return s;
}

// Compute FIX checksum (sum of all bytes mod 256)
std::string fix_checksum(const std::string& body) {
    int sum = 0;
    for (unsigned char c : body) sum += c;
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%03d", sum & 0xFF);
    return buf;
}

// Two digits, zero-padded: FIX writes the seconds of a UTCTimestamp as SS
std::string two_digits(int v) {
    char buf[4];
    std::snprintf(buf, sizeof(buf), "%02d", v);
    return buf;
}

// Generate one FIX message
std::string generate_fix_message(std::mt19937_64& gen, int seq_num, bool bad_checksum) {
    std::uniform_int_distribution<int> msg_type_dist(0, 3);
    std::uniform_int_distribution<int> side_dist(0, 1);
    std::uniform_int_distribution<int> sym_dist(0, NUM_SYMBOLS - 1);
    std::uniform_int_distribution<int> price_whole(1, 9999);
    std::uniform_int_distribution<int> price_frac(0, 99);
    std::uniform_int_distribution<int> qty_dist(1, 50000);
    std::uniform_int_distribution<int> tif_dist(0, 4);
    std::uniform_int_distribution<int> ord_type_dist(0, 3);
    std::uniform_int_distribution<int> curr_dist(0, 4);
    std::uniform_int_distribution<int> exch_dist(0, 5);
    std::uniform_int_distribution<int> acct_dist(0, 5);
    std::uniform_int_distribution<int> text_len_dist(20, 120);

    const char* sym = SYMBOLS[sym_dist(gen)];
    int pw = price_whole(gen);
    int pf = price_frac(gen);

    // Build body (everything between BeginString and CheckSum)
    std::string body;
    body.reserve(512);

    // Tag 35 - MsgType
    body += "35="; body += MSG_TYPES[msg_type_dist(gen)]; body += SOH;
    // Tag 49 - SenderCompID
    body += "49=SENDER"; body += char('0' + (seq_num % 10)); body += "1"; body += SOH;
    // Tag 56 - TargetCompID
    body += "56=TARGET"; body += char('0' + (seq_num % 5)); body += "1"; body += SOH;
    // Tag 34 - MsgSeqNum
    body += "34="; body += std::to_string(seq_num); body += SOH;
    // Tag 52 - SendingTime
    body += "52=20260320-14:30:"; body += two_digits(seq_num % 60); body += ".";
    body += std::to_string(100 + seq_num % 900); body += SOH;
    // Tag 11 - ClOrdID
    body += "11=ORD-"; body += std::to_string(100000 + seq_num); body += SOH;
    // Tag 1 - Account
    body += "1="; body += ACCOUNTS[acct_dist(gen)]; body += SOH;
    // Tag 55 - Symbol
    body += "55="; body += sym; body += SOH;
    // Tag 54 - Side
    body += "54="; body += SIDES[side_dist(gen)]; body += SOH;
    // Tag 44 - Price
    char price_buf[32];
    std::snprintf(price_buf, sizeof(price_buf), "%d.%02d", pw, pf);
    body += "44="; body += price_buf; body += SOH;
    // Tag 38 - OrderQty
    body += "38="; body += std::to_string(qty_dist(gen)); body += SOH;
    // Tag 40 - OrdType
    body += "40="; body += ORD_TYPES[ord_type_dist(gen)]; body += SOH;
    // Tag 59 - TimeInForce
    body += "59="; body += TIFS[tif_dist(gen)]; body += SOH;
    // Tag 60 - TransactTime
    body += "60=20260320-14:30:"; body += two_digits(seq_num % 60); body += ".";
    body += std::to_string(100 + seq_num % 900); body += SOH;
    // Tag 21 - HandlInst
    body += "21=1"; body += SOH;
    // Tag 47 - OrderCapacity
    body += "47=A"; body += SOH;
    // Tag 15 - Currency
    body += "15="; body += CURRENCIES[curr_dist(gen)]; body += SOH;
    // Tag 207 - SecurityExchange
    body += "207="; body += EXCHANGES[exch_dist(gen)]; body += SOH;
    // Tag 100 - ExDestination
    body += "100="; body += EXCHANGES[exch_dist(gen)]; body += SOH;
    // Tag 167 - SecurityType
    body += "167=CS"; body += SOH;
    // Tag 58 - Text (variable-length filler)
    body += "58="; body += random_text(gen, text_len_dist(gen)); body += SOH;

    // Build full message: 8=FIX.4.4|9=<len>|<body>10=<checksum>|
    std::string header;
    header += "8=FIX.4.4"; header += SOH;
    header += "9="; header += std::to_string(body.size()); header += SOH;

    std::string pre_checksum = header + body;
    std::string cs = fix_checksum(pre_checksum);
    if (bad_checksum) {
        // Corrupt the checksum
        int bad_val = (std::stoi(cs) + 1) % 256;
        char buf[8];
        std::snprintf(buf, sizeof(buf), "%03d", bad_val);
        cs = buf;
    }

    return pre_checksum + "10=" + cs + SOH;
}

// Generate a batch of messages
struct Batch {
    std::string data;
    size_t message_count;
    size_t valid_count;
};

Batch generate_batch(size_t count, uint64_t seed, double bad_checksum_rate = 0.05) {
    std::mt19937_64 gen(seed);
    std::uniform_real_distribution<double> bad_dist(0.0, 1.0);

    Batch batch;
    batch.message_count = count;
    batch.valid_count = 0;
    batch.data.reserve(count * 350); // ~350 bytes per message average

    for (size_t i = 0; i < count; ++i) {
        bool bad = bad_dist(gen) < bad_checksum_rate;
        batch.data += generate_fix_message(gen, static_cast<int>(i + 1), bad);
        if (!bad) ++batch.valid_count;
    }
    return batch;
}

// Build ticker entries for the symbol set
std::vector<hftu::TickerEntry> build_entries() {
    static std::vector<std::string> sym_storage;
    sym_storage.clear();
    for (size_t i = 0; i < NUM_SYMBOLS; ++i) {
        sym_storage.emplace_back(SYMBOLS[i]);
    }
    std::vector<hftu::TickerEntry> entries;
    for (size_t i = 0; i < sym_storage.size(); ++i) {
        entries.push_back({sym_storage[i], static_cast<uint32_t>(i)});
    }
    return entries;
}

// --- Reference parse of one generated message, for the correctness check ---

struct Expected {
    char msg_type;
    uint32_t symbol_id;
    int64_t timestamp;
    int64_t price;
    int64_t quantity;
    bool valid;
};

std::string_view tag_value(std::string_view msg, std::string_view tag_prefix) {
    // tag_prefix is "<SOH>NN=" so that "55=" never matches inside "155=" or a text field;
    // every tag read here follows a SOH (the message starts with 8= and 9=)
    auto pos = msg.find(tag_prefix);
    if (pos == std::string_view::npos) return {};
    pos += tag_prefix.size();
    auto end = msg.find(SOH, pos);
    if (end == std::string_view::npos) return {};
    return msg.substr(pos, end - pos);
}

Expected reference_parse(std::string_view msg) {
    Expected e{};
    auto tag10 = msg.rfind("\x01" "10=");
    int sum = 0;
    for (size_t i = 0; i <= tag10; ++i) sum += static_cast<unsigned char>(msg[i]);
    int expected_cs = 0;
    for (char c : tag_value(msg, "\x01" "10=")) expected_cs = expected_cs * 10 + (c - '0');
    e.valid = (sum & 0xFF) == expected_cs;

    e.msg_type = tag_value(msg, "\x01" "35=")[0];

    auto sym = tag_value(msg, "\x01" "55=");
    for (size_t i = 0; i < NUM_SYMBOLS; ++i)
        if (sym == SYMBOLS[i]) e.symbol_id = static_cast<uint32_t>(i);

    // SendingTime (52), YYYYMMDD-HH:MM:SS.sss -> nanoseconds since the epoch
    auto ts = tag_value(msg, "\x01" "52=");
    auto num = [&](size_t from, size_t n) {
        int v = 0;
        for (size_t i = from; i < from + n; ++i) v = v * 10 + (ts[i] - '0');
        return v;
    };
    int y = num(0, 4), mo = num(4, 2), d = num(6, 2);
    if (mo <= 2) { y--; mo += 12; }
    int64_t days = 365LL * y + y / 4 - y / 100 + y / 400 + (153 * (mo - 3) + 2) / 5 + d - 719469;
    int64_t secs = days * 86400 + num(9, 2) * 3600LL + num(12, 2) * 60LL + num(15, 2);
    int64_t nanos = 0;
    int frac_digits = 0;
    for (size_t i = 18; i < ts.size(); ++i) { nanos = nanos * 10 + (ts[i] - '0'); ++frac_digits; }
    for (int i = frac_digits; i < 9; ++i) nanos *= 10;
    e.timestamp = secs * 1'000'000'000LL + nanos;

    // Price: fixed point, 8 decimal places
    int64_t whole = 0, frac = 0;
    frac_digits = 0;
    bool in_frac = false;
    for (char c : tag_value(msg, "\x01" "44=")) {
        if (c == '.') in_frac = true;
        else if (in_frac) { frac = frac * 10 + (c - '0'); ++frac_digits; }
        else whole = whole * 10 + (c - '0');
    }
    for (int i = frac_digits; i < 8; ++i) frac *= 10;
    e.price = whole * 100'000'000LL + frac;

    for (char c : tag_value(msg, "\x01" "38=")) e.quantity = e.quantity * 10 + (c - '0');
    return e;
}

std::vector<Expected> reference_parse_batch(std::string_view data) {
    std::vector<Expected> out;
    const std::string_view begin = "8=FIX.4.4\x01";
    size_t pos = 0;
    while (pos < data.size()) {
        size_t next = data.find(begin, pos + begin.size());
        if (next == std::string_view::npos) next = data.size();
        out.push_back(reference_parse(data.substr(pos, next - pos)));
        pos = next;
    }
    return out;
}

} // namespace

// Correctness: the same comparison as the certified run, on public data.
// Every message: the checksum flag; every message with a good checksum:
// msg_type, symbol_id, timestamp, price and quantity. The certified run
// uses other seeds.
static hftu::RegisterValidation val_correctness("correctness", []() -> bool {
    auto entries = build_entries();
    auto batch = generate_batch(1000, 0xC4EC7, 0.1); // 10% bad checksums
    auto expected = reference_parse_batch(batch.data);
    if (expected.size() != batch.message_count)
        return hftu::check_failed("correctness", "internal: reference parse miscounted the batch");

    hftu::FixParser parser;
    parser.build(entries);
    std::vector<hftu::ParsedOrder> out;
    out.reserve(batch.message_count);
    parser.parse_batch(batch.data, out);

    char msg[160];
    if (out.size() != batch.message_count) {
        std::snprintf(msg, sizeof(msg), "expected %zu messages, got %zu", batch.message_count, out.size());
        return hftu::check_failed("correctness", msg);
    }

    size_t failures = 0;
    auto fail = [&](const char* text) {
        if (++failures <= 10) hftu::check_failed("correctness", text);
    };
    for (size_t i = 0; i < out.size(); ++i) {
        const auto& got = out[i];
        const auto& exp = expected[i];
        if (got.valid != exp.valid) {
            std::snprintf(msg, sizeof(msg), "msg %zu: valid=%d, expected %d", i, got.valid, exp.valid);
            fail(msg);
            continue;
        }
        if (!exp.valid) continue;  // fields of a bad-checksum message are not checked
        if (got.msg_type != exp.msg_type) {
            std::snprintf(msg, sizeof(msg), "msg %zu: msg_type='%c', expected '%c'", i, got.msg_type, exp.msg_type);
            fail(msg);
        }
        if (got.symbol_id != exp.symbol_id) {
            std::snprintf(msg, sizeof(msg), "msg %zu: symbol_id=%u, expected %u (%s)",
                          i, got.symbol_id, exp.symbol_id, SYMBOLS[exp.symbol_id]);
            fail(msg);
        }
        if (got.timestamp != exp.timestamp) {
            std::snprintf(msg, sizeof(msg), "msg %zu: timestamp=%lld, expected %lld",
                          i, (long long)got.timestamp, (long long)exp.timestamp);
            fail(msg);
        }
        if (got.price != exp.price) {
            std::snprintf(msg, sizeof(msg), "msg %zu: price=%lld, expected %lld",
                          i, (long long)got.price, (long long)exp.price);
            fail(msg);
        }
        if (got.quantity != exp.quantity) {
            std::snprintf(msg, sizeof(msg), "msg %zu: quantity=%lld, expected %lld",
                          i, (long long)got.quantity, (long long)exp.quantity);
            fail(msg);
        }
    }
    if (failures > 10) std::fprintf(stderr, "  ... %zu mismatches in all\n", failures);
    if (failures == 0) std::fprintf(stderr, "  %zu messages checked\n", out.size());
    return failures == 0;
});

// Mixed batch: 500 messages, 5% bad checksums
static hftu::RegisterBenchmark reg_solution(
    "BM_Solution", 500,
    [](int iterations) -> uint64_t {
        auto entries = build_entries();
        auto batch = generate_batch(500, 0xF1A1);

        // Compute ops = total KB
        // We report cycles/KB so ops_per_iteration = batch KB (approx)
        // Harness computes: total_cycles / (iterations * ops_per_iteration)

        uint64_t total = 0;
        for (int i = 0; i < iterations; ++i) {
            hftu::FixParser parser;
            parser.build(entries);

            std::vector<hftu::ParsedOrder> out;
            out.reserve(batch.message_count);

            uint64_t start = hftu::cycle_start();
            parser.parse_batch(batch.data, out);
            hftu::clobber();
            uint64_t end = hftu::cycle_end();
            total += (end - start);

            hftu::do_not_optimize(out);
        }
        return total;
    }
);

int main() {
    // Override ops_per_iteration to reflect KB
    // We generate and measure, then print
    auto entries = build_entries();
    auto batch = generate_batch(500, 0xF1A1);
    size_t kb = (batch.data.size() + 1023) / 1024;

    // Patch the registered benchmark's ops to KB
    auto& reg = hftu::benchmark_registry();
    for (auto& def : reg) {
        def.ops_per_iteration = kb;
    }

    hftu::run_benchmarks();
    return 0;
}
