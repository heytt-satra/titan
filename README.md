# TITAN

A Linux C++20 object store for studying durability, failure recovery and tail latency.

## Build journal

1. Start with the data invariants. Hash stable node IDs onto 128 virtual tokens per node using the first 64 bits of SHA-256 in network order. Walk clockwise, skipping duplicates. Adding one node must only move primaries to that node.
2. Split bytes into four zero-padded data shards. Compute XOR parity and weighted parity in GF(256). Invert the four surviving generator rows to recover the original length. Exercise every pair of erasures across ten input sizes, including empty and binary objects.

## Run the core tests

With CMake, Ninja, OpenSSL development headers and a C++20 compiler installed, run

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4
ctest --test-dir build --output-on-failure
```
