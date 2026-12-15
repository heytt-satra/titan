# TITAN

**Distributed object storage in C++20** · Linux · v0.1.0 prototype

TITAN stores immutable object versions behind a signed, path-style S3 API. Choose three replicas for a small object or six Reed–Solomon shards for a dataset. A three-voter Raft group tracks the current version and shard checksums. The default local deployment uses eleven containers and exposes one loopback port.

[Run it](#run-it) · [Build journal](#build-journal) · [API](#object-api) · [Measurements](#measurements) · [Operations](deploy/README.md) · [Limits](#operating-limits)

## Run it

Use Linux or Ubuntu 24.04 under WSL2 with Docker Engine and Docker Compose v2. Run all commands from the repository root. The first build downloads Ubuntu packages and runs the integration suites inside the builder. A separate Docker image archive can skip compilation.

```sh
sudo apt-get update
sudo apt-get install -y openssl curl python3-boto3
sh scripts/init.sh
docker build -t titan:local .
docker compose up -d --no-build --pull never
set -a
. ./.env
set +a
python3 scripts/smoke.py
python3 examples/replay.py
curl -fsS http://127.0.0.1:9000/metrics
```

If you have the offline Linux x86-64 image, replace the docker build command with `docker load -i /path/to/titan-0.1.0-linux-amd64.tar.gz`. Run `docker compose down` to stop. Named volumes survive. The init script creates a random cluster key and one signing identity only if .env is absent. Never commit .env. Set TITAN_PORT in .env to change the host port. Pass TITAN_URL to the replay example when using a different endpoint.

The smoke test waits for seven live disks and a metadata quorum. It writes both codecs, checks HEAD and a byte range, deletes the current version, then reads the original by version ID. The [replay example](examples/replay.py) pins a dataset by version and SHA-256, overwrites its live key, and reconstructs two historical views using the time each quote became available. It uses integer price ticks and rejects duplicate event-time and sequence pairs. Keep the returned snapshot reference with the research run. Accurate availability timestamps remain the publisher's responsibility.

## Architecture

```mermaid
flowchart LR
    C[Signed S3 client] -->|HTTP| G[API gateway]
    G -->|gRPC| M[Raft metadata leader]
    M -->|AppendEntries| F[Two followers]
    G --> P[Placement and quorum writes]
    G --> R[Heartbeat and recovery workers]
    P -->|gRPC| D[Seven storage nodes]
    R -->|verify and repair| D
    R -->|guarded manifest update| M
    M --> W[(RocksDB per voter)]
    F --> W
    D --> B[(RocksDB per disk)]
```

| Responsibility | Technology and implementation |
|---|---|
| Build and runtime | C++20, GCC 13, CMake, Ninja, Linux, std::jthread, std::async, steady_clock |
| Object protocol | cpp-httplib, tinyxml2, OpenSSL HMAC-SHA256 and SHA-256, AWS Signature V4, boto3 and botocore |
| Internal transport | gRPC C++, Protocol Buffers, per-call deadlines, shared cluster key, [schema](proto/titan.proto) |
| Metadata | Custom fixed-membership Raft, RocksDB synchronous WAL and WriteBatch, [implementation](src/meta.cpp) |
| Data | RocksDB on each disk, consistent hashing with 128 virtual tokens, systematic GF(256) 4+2 coding, [codec](src/core.cpp) |
| Recovery | Live membership ring, per-shard and whole-object validation, guarded replacement, [store](src/store.hpp) |
| Verification | CTest, Python subprocesses, asyncio TCP relays, signed SDK requests, nearest-rank percentiles |
| Deployment | Multi-stage Docker, Compose v2, Kubernetes StatefulSets, PVCs, PDBs, NetworkPolicy, kubeconform, optional self-hosted GitHub Actions, Prometheus text metrics |

### Write and read contracts

1. The gateway verifies the signed payload and generates a random 128-bit version. It picks distinct live endpoints on the ring using that version. A disk validates the checksum and syncs its write before replying.
2. Replica writes require WRITE_QUORUM acknowledgements out of REPLICAS, default 2 of 3. The gateway waits for all launched calls or deadlines. An RS write requires all six shards. A failed data quorum never publishes a new head.
3. The leader logs an atomic transaction for the manifest and current pointer. Metadata voters persist entries before acknowledging. Quorum replication of a current-term entry allows the leader to apply through that index. A failed response after proposal can have an unknown outcome. Check the current version before retrying a mutation.
4. A leader must confirm a fresh majority for a read. GET resolves the pointer, reads immutable version metadata, fetches shards in parallel, and checks hashes against the manifest. It requires one intact replica or four distinct intact coded shards, followed by a full-object hash check. HEAD reads metadata only.
5. Two missed heartbeat probes remove an endpoint. A separate worker scans up to 32 version records per page, including historical versions. It reconstructs verified payloads and writes missing placements. A compare-and-swap prevents publishing over an intervening manifest change. The seventh disk is spare capacity for an individual six-shard stripe.

## Build journal

These milestones follow the Git history. Each step explains the invariant to check before adding the next layer.

1. **Define placement.** Hash node IDs and virtual token numbers with SHA-256. Use the first 64 bits in network order. Walk clockwise and skip repeated IDs. The seeded test moved 2,545 of 10,000 primaries when a fourth node joined. Every moved primary landed on the new node.
2. **Implement coding.** Pad four equal data shards. Calculate XOR parity and weighted parity with coefficients 1, 2, 4 and 8 over GF(256), polynomial 0x11d. Invert any four surviving generator rows. Test all 15 erasure pairs at ten sizes, including zero bytes.
3. **Define the RPC boundary.** Generate C++ stubs from proto/titan.proto. Add cluster authentication, message limits and deadlines. Store binary shard records with a checksum in an independent database per process.
4. **Persist consensus.** Save term and vote before replying. Implement randomized elections, previous-term checks, conflicting suffix replacement, catch-up, and a new-term barrier. Atomically persist the applied key changes and commit index. Reopen the log after a process crash and verify majority refusal.
5. **Publish object versions.** Add signed HTTP routes, XML multipart state, conditional writes, tombstones and immutable version lookup. Check the old head inside the same serialized transaction that advances it. Race six create-only writers and verify one success and five precondition failures.
6. **Repair data online.** Reject a shard carrying a self-consistent local checksum that differs from the manifest. Verify repair in place. Stop a disk, check that the manifest moves to a spare, then lose two and three coded shards in turn.
7. **Test real partitions.** Route all six directed links of the three-voter group through TCP relays. Isolate the live leader, accept a write on the majority, reject isolated reads and writes, heal the links and fail the replacement leader. Check that the majority value survives.
8. **Measure the client path.** Cache the placement ring until membership changes. Keep probing independent from scrubbing. Run signed closed-loop PUT and GET samples and validate every returned payload.
9. **Package the cluster.** Build from Ubuntu 24.04, run the four suites in the builder, and copy only service executables into a non-root runtime with shared libraries. Start the eleven-service Compose stack and verify a version across a complete container restart.
10. **Prepare deployment.** Render eleven Kubernetes objects and validate against the Kubernetes 1.31 schemas. Gate GitHub Actions on an explicitly enabled self-hosted runner. See the [runbook](deploy/README.md) for rollout, recovery, observability and cost controls.
11. **Exercise research replay.** Pin an input and a snapshot manifest, overwrite the input's current key and check point-in-time views with a late-arriving quote. This is a client example. The server stores opaque bytes.

## Native build and tests

On Ubuntu 24.04 use the distribution packages below. The integration tests spawn disposable databases and processes on loopback. No cloud credentials are used.

```sh
sudo apt-get update
sudo apt-get install -y g++ cmake ninja-build pkg-config libssl-dev libgrpc++-dev \
  libprotobuf-dev protobuf-compiler-grpc librocksdb-dev libcpp-httplib-dev \
  libtinyxml2-dev python3-boto3
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 3
ctest --test-dir build --output-on-failure
SAMPLES=120 CLIENTS=4 BYTES=65536 python3 tests/benchmark.py build
```

Set TEST_BASE to change the default port base 25300. Reserve the next 29 ports. Run `sh scripts/verify.sh` on a clean Docker host to combine native tests, rendering, image build, Compose smoke tests and replay. The local script leaves the stack running.

| CTest suite | Evidence |
|---|---|
| placement_and_coding | SHA-256 known answer, deterministic movement, 150 two-erasure reconstructions, insufficient shards |
| raft_restart | Leader kill, follower catch-up, complete metadata restart, minority rejection |
| object_api | Concurrent conditional writes, unauthorized request, signed binary and empty object I/O, ranges, HEAD, delete marker, old versions, multipart ordering and abort, corruption, spare placement, lost quorum |
| raft_partition | Live traffic isolation, conflicting log repair and second failover |

## Object API

Use path-style requests with an explicit SHA-256 payload digest and header-based SigV4. The tested client is Ubuntu's boto3 1.34.46 with payload signing enabled. Use the local endpoint and local credentials, never a real AWS secret. Bucket names act as implicit namespaces.

```python
import os
import boto3
from botocore.config import Config

s3 = boto3.client(
    "s3", endpoint_url="http://127.0.0.1:9000", region_name="us-east-1",
    aws_access_key_id=os.environ["ACCESS_KEY"],
    aws_secret_access_key=os.environ["SECRET_KEY"],
    config=Config(signature_version="s3v4",
                  s3={"addressing_style":"path", "payload_signing_enabled":True}),
)
key = {"Bucket":"prices", "Key":"ticks/day-01.bin"}
v = s3.put_object(**key, Body=b"abcdef", Metadata={"titan-codec":"rs42"})["VersionId"]
assert s3.get_object(**key, VersionId=v, Range="bytes=1-3")["Body"].read() == b"bcd"
```

| Request | Behavior |
|---|---|
| PUT /bucket/key | Create a new version. Default replica mode. Support signed If-None-Match star and If-Match ETag for atomic publication. |
| GET or HEAD /bucket/key | Return the current version, or add ?versionId=ID. GET accepts a single byte range. |
| DELETE /bucket/key | Append a delete marker. The current key returns 404 and old versions remain addressable. |
| POST ?uploads, PUT ?partNumber=N&uploadId=ID | Begin and stage replicated parts. Keep the returned ETags. |
| POST or DELETE ?uploadId=ID | Complete with an increasing part list and matching ETags, or abort. The gateway assembles completion in memory. |

## Measurements

One reproducible workload on a single Ubuntu 24.04 WSL2 instance, GCC Release build, local loopback and RocksDB with sync writes. Four clients, four warmups per codec, then 120 operations per row with deterministic 64 KiB payloads. The signed boto3 timings include client work and GET body checks. Percentiles use nearest rank. These short closed-loop samples are sensitive to host load and do not establish an SLO.

| Policy | Operation | ops/s | MiB/s | p50 ms | p95 ms | p99 ms | max ms |
|---|---|---:|---:|---:|---:|---:|---:|
| 3 copies | PUT | 86.15 | 5.38 | 45.599 | 62.110 | 68.288 | 73.854 |
| 3 copies | GET | 419.83 | 26.24 | 8.511 | 12.631 | 26.485 | 33.272 |
| RS 4+2 | PUT | 88.86 | 5.55 | 42.681 | 68.815 | 74.948 | 83.176 |
| RS 4+2 | GET | 397.99 | 24.87 | 9.430 | 14.913 | 17.465 | 22.559 |

Measured acknowledged foreground shard bytes per logical byte were **3.00×** for replicas and **1.50×** for RS. The coded ratio is six times ceil(size / 4) divided by size for nonempty objects. Both exclude RocksDB, log, manifest, abandoned upload and superseded placement bytes.

In one native failure run, the first successful majority write completed **0.946 seconds** after isolation. The missing coded shard was replaced and the updated manifest observed **1.553 seconds** after disk termination. These use polling and include detection time. They are individual observations for a small local workload. [Raw benchmark rows](docs/benchmark.jsonl) are included.

## Operating limits

- This is an experimental S3 subset. Objects and completed uploads are bounded to 32 MiB, with up to 128 parts per completion. Requests and reconstruction use memory. A range read retrieves the whole object internally. ETags use SHA-256 conventions. There is no bucket administration, listing, version purge, presigned URL, streaming SigV4 or IAM support.
- Storage and Raft peers have fixed configured identities. The log is retained in memory and on disk with no snapshots or compaction. Delete markers, orphan writes, old placements and staged payloads require capacity planning. There is no garbage collector.
- The shared-key gRPC connections and HTTP endpoint use plaintext. Keep them inside a trusted local environment. Use synthetic data. Add transport encryption, access isolation, secret rotation, audited backup and restore, and sustained load and fault testing before handling sensitive or production workloads.
- A single host shares power, storage and scheduling. Its containers demonstrate process failures only. Kubernetes resources were schema-checked. No managed infrastructure was created, no cloud availability was measured and no paid runner is required for the local workflow.
