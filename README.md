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

3. Define the shard and metadata RPCs in Protocol Buffers. A disk checks the payload and synchronously writes its RocksDB WAL before acknowledging. A shared cluster secret is required on each RPC.
4. Persist Raft terms and votes before replying. Persist each log entry before replication. Commit the applied key changes and commit index in the same RocksDB batch. A leader appends a term barrier and must confirm a majority for reads. The three-process test kills the leader, verifies catch-up, restarts the entire metadata group and checks minority refusal. Run it with CTest.

The services also require the Ubuntu packages libgrpc++-dev protobuf-compiler-grpc libprotobuf-dev librocksdb-dev pkg-config and python3.

5. Wire the HTTP gateway to the two gRPC services. Sign path-style requests with AWS Signature V4. Keep version manifests separate from the current pointer, and update both atomically. Replicate multipart parts until completion, then materialize one final version.
6. Verify each shard against committed metadata, then verify the assembled payload. Scrub old and current versions in bounded scan pages. Write replacements before a compare-and-swap publishes new locations. A spare seventh disk lets a six-shard stripe rebalance after one failure.
7. Run tests/api.py through CTest. The eleven-process suite exercises boto3 interoperability, corrupt data, repair, rebalancing, erasures and failed writes. Additional dependencies are libcpp-httplib-dev libtinyxml2-dev and python3-boto3.

8. Partition the metadata group with six independent TCP relays in tests/partition.py. Isolate the live leader, write through the remaining majority, heal the links and fail the new leader. Assert that only the majority value survives. Also race six conditional PUT requests. Exactly one may create the object.
9. Keep periodic disk probes independent of background scans. Rebuild the hash ring only on membership changes. Run python3 tests/benchmark.py build to measure signed client requests, payload amplification and nearest-rank latency percentiles.

10. Build the multi-stage Docker image and run all four suites inside its builder. Launch three metadata voters, seven disks and a loopback gateway with Compose. Run sh scripts/init.sh, docker build -t titan:local ., docker compose up -d --no-build --pull never, then load the .env variables and run python3 scripts/smoke.py.
11. Render and strictly validate the eleven Kubernetes resources described in [the deployment runbook](deploy/README.md). Keep live provisioning and CI usage disabled by default.
12. Run python3 examples/replay.py against the local gateway to verify version-pinned snapshots, late arrivals and deterministic ordering.
