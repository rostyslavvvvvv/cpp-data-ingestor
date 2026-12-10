/**
 * @file main.cpp
 * @brief Multithreaded CSV ingestion engine.
 *
 * Reads a CSV of transactions into memory, gives each hardware thread one
 * contiguous range of rows, and parses the ranges in parallel. Each thread
 * aggregates locally and publishes its result once, so threads do not
 * contend on shared state while parsing.
 *
 * Two row parsers are included so they can be compared on the same data:
 *   stream - std::stringstream + std::getline + std::stod (the original)
 *   fast   - std::string_view + std::from_chars (no copies, no allocations)
 * Amounts are summed as integer cents, so both parsers must produce exactly
 * the same total; if they don't, one of them is wrong.
 *
 * Timing covers only the parallel parse (file reading is excluded) and is
 * repeated many times, because a single measurement is mostly noise.
 *
 * Usage: ./DataIngestor [runs] [stream|fast] [threads]
 *        (default: 30 runs, fast parser, one thread per CPU core)
 */

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

enum class Parser { Stream, Fast };

struct ThreadResult {
    int64_t totalCents = 0;
    uint64_t dropped = 0;
};

// Rows parsed by all threads. Each thread adds to it once, at the end;
// relaxed ordering is enough because the value is only read after join().
std::atomic<uint64_t> g_parsedRows{0};

// --- Original parser -------------------------------------------------------
// Every row creates a stream and copies each field into a new std::string.
bool parseRowStream(const std::string& row, int64_t& cents) {
    std::stringstream ss(row);
    std::string id, name, amount, timestamp;
    if (!std::getline(ss, id, ',') || !std::getline(ss, name, ',') ||
        !std::getline(ss, amount, ',') || !std::getline(ss, timestamp)) {
        return false;                   // too few fields
    }
    try {
        (void)std::stoi(id);            // validate the id column
        cents = std::llround(std::stod(amount) * 100.0);
        return true;
    } catch (const std::exception&) {
        return false;                   // malformed number
    }
}

// --- Fast parser -----------------------------------------------------------
// Converts a whole field to an unsigned number. Fails on empty input, signs,
// or any trailing characters ("12abc"), which std::stoi would let through.
bool toUnsigned(std::string_view s, uint64_t& out) {
    const char* end = s.data() + s.size();
    auto [ptr, ec] = std::from_chars(s.data(), end, out);
    return ec == std::errc() && ptr == end;
}

// Parses "249.99", "250.5" or "12" into cents without going through double.
bool toCents(std::string_view s, int64_t& cents) {
    const bool negative = !s.empty() && s.front() == '-';
    if (negative) s.remove_prefix(1);

    const size_t dot = s.find('.');
    std::string_view whole = s.substr(0, dot);
    std::string_view frac = (dot == std::string_view::npos) ? std::string_view{}
                                                             : s.substr(dot + 1);
    uint64_t w = 0, f = 0;
    if (!toUnsigned(whole, w)) return false;
    if (dot != std::string_view::npos && (frac.empty() || frac.size() > 2 ||
                                          !toUnsigned(frac, f))) {
        return false;
    }
    if (frac.size() == 1) f *= 10;      // "250.5" means 50 cents, not 5

    cents = static_cast<int64_t>(w * 100 + f);
    if (negative) cents = -cents;
    return true;
}

// Splits the row in place: each field is a view into `row`, nothing is copied.
bool parseRowFast(std::string_view row, int64_t& cents) {
    std::string_view fields[4];
    size_t pos = 0;
    for (int f = 0; f < 3; ++f) {
        const size_t comma = row.find(',', pos);
        if (comma == std::string_view::npos) return false;   // too few fields
        fields[f] = row.substr(pos, comma - pos);
        pos = comma + 1;
    }
    fields[3] = row.substr(pos);
    if (fields[3].empty()) return false;

    uint64_t id = 0;
    return toUnsigned(fields[0], id) && toCents(fields[2], cents);
}

// Each thread parses rows [begin, end) of the shared vector and only
// writes its own result, so no locking is needed.
// Templated on the parser: the choice is made at compile time, not per row.
template <Parser P>
void processRange(const std::vector<std::string>& lines, size_t begin, size_t end,
                  ThreadResult& out) {
    int64_t totalCents = 0;
    uint64_t counts[2] = {0, 0};        // counts[0] = dropped, counts[1] = parsed

    for (size_t i = begin; i < end; ++i) {
        int64_t cents = 0;              // stays 0 if the row is malformed
        bool ok;
        if constexpr (P == Parser::Fast) {
            ok = parseRowFast(lines[i], cents);
        } else {
            ok = parseRowStream(lines[i], cents);
        }
        // No if/else: a bad row adds 0, and ok (0 or 1) picks the counter.
        totalCents += cents;
        ++counts[ok];
    }

    g_parsedRows.fetch_add(counts[1], std::memory_order_relaxed);
    out.totalCents = totalCents;
    out.dropped = counts[0];
}

int main(int argc, char* argv[]) {
    const int runs = (argc > 1) ? std::max(1, std::atoi(argv[1])) : 30;
    Parser parser = Parser::Fast;
    if (argc > 2) {
        if (std::strcmp(argv[2], "stream") == 0) {
            parser = Parser::Stream;
        } else if (std::strcmp(argv[2], "fast") != 0) {
            std::cerr << "Unknown parser '" << argv[2] << "'. Use: stream or fast\n";
            return 1;
        }
    }

    std::ifstream file("data.csv");
    if (!file.is_open()) {
        std::cerr << "Error: data.csv not found. Run: python3 generate_data.py\n";
        return 1;
    }
    std::vector<std::string> lines;
    std::string line;
    std::getline(file, line);                          // skip the header row
    while (std::getline(file, line)) {
        if (!line.empty()) lines.push_back(std::move(line));
    }

    unsigned numThreads = std::thread::hardware_concurrency();
    if (numThreads == 0) numThreads = 4;
    if (argc > 3) numThreads = static_cast<unsigned>(std::max(1, std::atoi(argv[3])));
    numThreads = std::max(1u, std::min<unsigned>(numThreads, lines.size()));
    const size_t chunk = lines.size() / numThreads;

    std::vector<double> timesMs;
    std::vector<ThreadResult> results(numThreads);

    for (int run = 0; run < runs; ++run) {
        g_parsedRows.store(0, std::memory_order_relaxed);
        auto start = std::chrono::steady_clock::now();

        std::vector<std::thread> threads;
        threads.reserve(numThreads);
        for (unsigned t = 0; t < numThreads; ++t) {
            size_t begin = t * chunk;
            size_t end = (t == numThreads - 1) ? lines.size() : begin + chunk;
            if (parser == Parser::Fast) {
                threads.emplace_back(processRange<Parser::Fast>, std::cref(lines),
                                     begin, end, std::ref(results[t]));
            } else {
                threads.emplace_back(processRange<Parser::Stream>, std::cref(lines),
                                     begin, end, std::ref(results[t]));
            }
        }
        for (auto& th : threads) th.join();

        auto stop = std::chrono::steady_clock::now();
        timesMs.push_back(std::chrono::duration<double, std::milli>(stop - start).count());
    }

    int64_t totalCents = 0;
    uint64_t dropped = 0;
    for (const auto& r : results) {
        totalCents += r.totalCents;
        dropped += r.dropped;
    }

    std::sort(timesMs.begin(), timesMs.end());
    std::cout << std::fixed << std::setprecision(2)
              << "Parser: " << (parser == Parser::Fast ? "fast" : "stream") << "\n"
              << "Rows: " << lines.size() << " | parsed: " << g_parsedRows.load()
              << " | dropped: " << dropped << " | threads: " << numThreads << "\n"
              << "Total amount: " << totalCents / 100 << "." << std::setw(2)
              << std::setfill('0') << std::llabs(totalCents % 100) << std::setfill(' ')
              << "\n"
              << "Parse time over " << runs << " runs: median "
              << timesMs[timesMs.size() / 2] << " ms, min " << timesMs.front()
              << " ms, max " << timesMs.back() << " ms\n";
    return 0;
}
