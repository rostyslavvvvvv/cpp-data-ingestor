# C++ Multithreaded Data Ingestor

A multithreaded CSV ingestion engine in C++17. It loads 50,000 transaction records, gives each CPU core one contiguous range of rows, parses the ranges in parallel and aggregates the results, counting malformed rows instead of crashing on them.

## How it works

- **One range per core.** The engine detects the number of hardware threads and splits the rows into equal contiguous ranges. Threads read the shared row vector without copying it.
- **No contention while parsing.** Each thread sums into local variables and publishes its result once at the end: its subtotal into its own slot, and its row count through a single `std::atomic` add with relaxed ordering (the value is only read after all threads have joined).
- **Zero-copy parsing.** Each row is split with `std::string_view` and numbers are converted with `std::from_chars`, so parsing does no heap allocation (see below for why this matters).
- **Fault tolerance.** Rows with missing fields or invalid numbers are dropped and counted, so bad input shows up in the output instead of disappearing silently.
- **Honest timing.** Only the parallel parse is timed (file reading is excluded), repeated 30 times by default, and reported as median, min and max.

## Benchmarking lesson

An earlier version of this README claimed a 3x speedup (50 ms to 16.5 ms) from replacing a `std::mutex` with `std::atomic`. Measuring properly showed that claim was wrong.

The mutex in the original version only guarded printing each thread's result, and each thread took it once. It was never on the hot path, so removing it could not make parsing faster. Running both versions 40 times each, alternating, with identical compiler flags:

| version | median | min | max |
|---|---|---|---|
| original (mutex around output) | 17.1 ms | 13.5 ms | 26.9 ms |
| atomic refactor | 17.3 ms | 13.3 ms | 25.2 ms |

*Linux, 2 cores, g++ 13, -O3. Both runs timed the whole program including file reading, as the original code did.*

No measurable difference. The 50 ms figure most likely came from a single cold first run, before the file was in the OS cache. What I took from it: time only the part you changed, repeat the measurement, and find where the time actually goes before optimising. The likely real cost here is `std::stringstream` parsing, which allocates on every row; that is the next thing to profile.

## Where the time actually went: parsing

The original parser built a `std::stringstream` for every row and copied each field into a new `std::string` before converting it with `std::stod`. That is several heap allocations per row, 50,000 times per run.

The new parser splits each row with `std::string_view`, so the fields are views into the existing row and nothing is copied, and converts numbers with `std::from_chars`, which needs no stream, no allocation and no locale lookup. Amounts are parsed straight into integer cents, so the total has no floating-point rounding, and both parsers must produce the exact same total. They do: `125037939.49`.

Both parsers stay in the binary so they can be compared on the same data. Ten alternating rounds of 30 runs each:

| parser | median of round medians | range of round medians |
|---|---|---|
| `stream` (stringstream + stod) | 8.8 ms | 7.3 – 11.5 ms |
| `fast` (string_view + from_chars) | 0.9 ms | 0.86 – 1.5 ms |

*Linux, 2 cores, g++ 13, -O3, parse only (file reading excluded).*

About 10x faster, this time from changing the code that was actually on the hot path.

The fast parser is also stricter. `std::stod("12abc")` returns 12 and `std::stoi` accepts trailing junk too, so the old parser silently accepted malformed values. `std::from_chars` is checked to consume the whole field, so rows like `12abc` or `1.234` (more than two decimals) are now counted as dropped instead of being half-read.

## Run it

**With Docker:**

```bash
git clone https://github.com/rostyslavvvvvv/cpp-data-ingestor.git
cd cpp-data-ingestor
docker build -t cpp-data-engine .
docker run --rm cpp-data-engine
```

The multi-stage build compiles the binary and generates the dataset in a build stage; the runtime image contains only the binary and the data, without the compiler toolchain, and runs as a non-root user.

**Locally** (needs CMake, a C++17 compiler and Python 3):

```bash
python3 generate_data.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/DataIngestor 30          # fast parser (default)
./build/DataIngestor 30 stream   # original parser, for comparison
```

Example output:

```
Parser: fast
Rows: 50000 | parsed: 50000 | dropped: 0 | threads: 2
Total amount: 125037939.49
Parse time over 30 runs: median 0.93 ms, min 0.86 ms, max 1.62 ms
```

## Next steps

- Memory-map the input file instead of reading it line by line; now that parsing is cheap, loading the file is the larger cost.
- Parse the file buffer directly instead of first splitting it into a vector of strings.
