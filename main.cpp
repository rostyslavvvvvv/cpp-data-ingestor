/**
 * @file main.cpp
 * @brief Multithreaded CSV ingestion engine.
 *
 * Reads a CSV of transactions into memory, gives each hardware thread one
 * contiguous range of rows, and parses the ranges in parallel. Each thread
 * aggregates locally and publishes its result once, so threads do not
 * contend on shared state while parsing.
 *
 * Timing covers only the parallel parse (file reading is excluded) and is
 * repeated many times, because a single measurement is mostly noise.
 *
 * Usage: ./DataIngestor [runs]    (default: 30 runs)
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

struct ThreadResult {
    double total = 0.0;
    uint64_t dropped = 0;
};

// Rows parsed by all threads. Each thread adds to it once, at the end;
// relaxed ordering is enough because the value is only read after join().
std::atomic<uint64_t> g_parsedRows{0};

// Parses rows [begin, end). Threads share `lines` read-only, so no copies are
// needed; each thread writes only its own ThreadResult.
void processRange(const std::vector<std::string>& lines, size_t begin, size_t end,
                  ThreadResult& out) {
    ThreadResult local;
    uint64_t parsed = 0;

    for (size_t i = begin; i < end; ++i) {
        std::stringstream ss(lines[i]);
        std::string id, name, amount, timestamp;
        if (!std::getline(ss, id, ',') || !std::getline(ss, name, ',') ||
            !std::getline(ss, amount, ',') || !std::getline(ss, timestamp)) {
            ++local.dropped;            // too few fields
            continue;
        }
        try {
            (void)std::stoi(id);        // validate the id column
            local.total += std::stod(amount);
            ++parsed;
        } catch (const std::exception&) {
            ++local.dropped;            // malformed number: count it, keep going
        }
    }

    g_parsedRows.fetch_add(parsed, std::memory_order_relaxed);
    out = local;
}

int main(int argc, char* argv[]) {
    const int runs = (argc > 1) ? std::max(1, std::atoi(argv[1])) : 30;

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
            threads.emplace_back(processRange, std::cref(lines), begin, end,
                                 std::ref(results[t]));
        }
        for (auto& th : threads) th.join();

        auto stop = std::chrono::steady_clock::now();
        timesMs.push_back(std::chrono::duration<double, std::milli>(stop - start).count());
    }

    double total = 0.0;
    uint64_t dropped = 0;
    for (const auto& r : results) {
        total += r.total;
        dropped += r.dropped;
    }

    std::sort(timesMs.begin(), timesMs.end());
    std::cout << std::fixed << std::setprecision(2)
              << "Rows: " << lines.size() << " | parsed: " << g_parsedRows.load()
              << " | dropped: " << dropped << " | threads: " << numThreads << "\n"
              << "Total amount: " << total << "\n"
              << "Parse time over " << runs << " runs: median "
              << timesMs[timesMs.size() / 2] << " ms, min " << timesMs.front()
              << " ms, max " << timesMs.back() << " ms\n";
    return 0;
}
