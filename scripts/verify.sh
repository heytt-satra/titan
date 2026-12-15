#!/bin/sh
set -eu
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j "${JOBS:-3}"
ctest --test-dir build --output-on-failure
python3 deploy/kubernetes.py > build/resources.yaml
sh scripts/init.sh
docker compose config -q
docker build -t titan:local .
docker compose up -d --no-build --pull never
set -a
. ./.env
set +a
python3 scripts/smoke.py
python3 examples/replay.py
