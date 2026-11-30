# C++ Multithreaded Data Ingestor

A multithreaded CSV ingestion engine in C++17. It loads 50,000 transaction records, gives each CPU core one contiguous range of rows, parses the ranges in parallel and aggregates the results, counting malformed rows instead of crashing on them.

## How it works

- **One range per core.** The engine detects the number of hardware threads and splits the rows into equal contiguous ranges. Threads read the shared row vector without copying it.
- **No contention while parsing.** Each thread sums into local variables and publishes its result once at the end: its subtotal into its own slot, and its row count through a single `std::atomic` add with relaxed ordering (the value is only read after all threads have joined).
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
./build/DataIngestor 30
```

Example output:

```
Rows: 50000 | parsed: 50000 | dropped: 0 | threads: 8
Total amount: 125037939.49
Parse time over 30 runs: median 7.23 ms, min 6.23 ms, max 9.30 ms
```

## Next steps

- Replace `std::stringstream` with `std::from_chars` and `std::string_view` to remove per-row allocations, the main remaining cost.
- Memory-map the input file instead of reading it line by line.
