# STAGE 1: build the binary and generate the dataset
FROM ubuntu:22.04 AS builder

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        g++ cmake make python3 \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app
COPY CMakeLists.txt main.cpp generate_data.py ./
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
# data.csv is not in git, so it is generated during the build
RUN python3 generate_data.py

# STAGE 2: runtime image with only the binary and the data, no toolchain
FROM ubuntu:22.04

RUN useradd --create-home ingestor
WORKDIR /home/ingestor
COPY --from=builder /app/build/DataIngestor /app/data.csv ./
USER ingestor

CMD ["./DataIngestor"]
