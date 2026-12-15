# Running TITAN

## Local operations

Start with the [root instructions](../README.md). Only port 9000 on loopback is published by Compose. The generated .env contains credentials. Keep it private, including on Windows mounts where POSIX modes may be emulated.

| Signal | Interpretation and response |
|---|---|
| GET /healthz | HTTP handler is alive. |
| GET /readyz | A metadata majority responded and the most recent live disk count reached WRITE_QUORUM. Check for six live disks separately before RS writes. |
| titan_live_disks | Expect seven. At six the spare capacity is exhausted. At five new RS writes fail. |
| titan_checksum_failures_total | The gateway rejected a returned shard against the manifest. Investigate that disk and compare with repair counters. |
| titan_repaired_shards_total, titan_rebalanced_versions_total | Replacement writes and successful manifest changes. A repair at the original location need not change a manifest. |
| titan_repair_errors_total | Failed scans, unreadable versions and compare-and-swap conflicts. Repeated increases warrant checking Raft availability and shard count. |
| titan_requests_total, titan_errors_total | Object handler traffic and errors, including expected client errors. |
| titan_shard_bytes_written_total, titan_logical_bytes_written_total | Foreground shard bytes acknowledged and logical bytes reaching data quorum. Includes staged parts. Excludes background repair, metadata and WAL. |

Scrape /metrics as Prometheus text on a trusted network. Counters restart with the gateway. Check disk space independently with docker system df -v. Metadata logs and unreachable payloads accumulate.

```sh
docker compose ps
docker compose logs --tail 50 meta0 meta1 meta2
docker compose stop disk0
curl -fsS http://127.0.0.1:9000/metrics
docker compose start disk0
```

For a leader drill, find the most recent leader message with the highest term. Stop that one member and wait for another term. Restart it with the same volume. Allow recovery before interrupting another member. A node may still print an old leader message during a partition. Only a confirmed majority can serve metadata. Never bootstrap a second group from partial state.

Use docker compose down to stop while preserving named volumes. Keep .env alongside the checkout. Stop client traffic and all services before taking a coordinated, offline backup of every volume, the deployment configuration and keys. Restore as a set into an isolated environment with identical IDs and run signed reads of known versions. A cold backup and restore exercise is still needed before entrusting real data to this system.

## Kubernetes on an existing cluster

The generator emits eleven resources. Two StatefulSets provide stable Raft and disk DNS identities, separate claims and headless services. A Deployment runs one gateway behind a ClusterIP. Two disruption budgets limit voluntary disruptions. Three ingress policies isolate backend traffic on a CNI that enforces NetworkPolicy. Hostname spread is a preference. One machine remains one failure domain.

**Cost boundary.** Rendering and schema validation run locally. Applying the resources requests ten 2 GiB ReadWriteOnce volumes and compute. A cloud provider may bill both. No cloud account, node pool, load balancer, public IP or paid registry is provisioned by the scripts. Use only an existing cluster with unmetered compute and a known free default StorageClass to stay within a zero budget. Otherwise stay with Compose.

```sh
mkdir -p build
python3 deploy/kubernetes.py > build/resources.yaml
docker run --rm -i ghcr.io/yannh/kubeconform:v0.6.7 -strict -summary -kubernetes-version 1.31.0 < build/resources.yaml
```

For an existing local cluster, load titan:local onto every node using the cluster's image loader first. Alternatively set TITAN_IMAGE to an accessible immutable image reference before rendering. Inspect the active context, storage and generated objects before applying. Use a clean .env from scripts/init.sh with only the three generated key lines.

```sh
kubectl config current-context
kubectl get storageclass
kubectl create namespace titan
kubectl -n titan create secret generic titan-keys --from-env-file=.env
kubectl apply -f build/resources.yaml
kubectl -n titan rollout status statefulset/meta
kubectl -n titan rollout status statefulset/disk
kubectl -n titan rollout status deployment/gateway
kubectl -n titan port-forward svc/gateway 19000:9000
```

In a second shell source .env as in the root README, then run TITAN_URL=http://127.0.0.1:19000 python3 scripts/smoke.py. In-cluster clients in the same namespace need labels app.kubernetes.io/name=titan and app.kubernetes.io/component=client. Protect traffic with an authenticated, encrypted network before using multiple hosts. The native wire protocols are plaintext.

For an update, render a new image digest and review kubectl diff -f build/resources.yaml. Roll one role at a time, verify quorum and reads between changes, and keep the previous digest for rollback. Kubernetes TCP readiness on a member only verifies a listening socket. Confirm catch-up separately before the next restart. Do not scale the Raft set or change its peer list in place. A rollback assumes compatible disk formats. Deleting workloads can leave claims behind.

## Local CI

The GitHub workflow is gated by the repository variable TITAN_ENABLE_LOCAL_CI and requests only a dedicated disposable Linux x64 self-hosted runner labeled titan-ephemeral. It never selects a GitHub-hosted runner. Keep the variable unset to avoid usage. If enabled, use a fresh isolated VM with the README dependencies and an empty Docker daemon per run. It checks out the commit without saving credentials, runs the local verification script, validates the generated resources and stops the stack. It never applies manifests or publishes images. No untrusted PR jobs run. Verify the provider's current billing terms before enabling any hosted service.
