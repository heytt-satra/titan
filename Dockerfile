FROM ubuntu:24.04 AS build
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    g++ cmake ninja-build pkg-config libssl-dev libgrpc++-dev \
    libprotobuf-dev protobuf-compiler-grpc librocksdb-dev \
    libcpp-httplib-dev libtinyxml2-dev python3-boto3 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
RUN cmake -S . -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release && \
    cmake --build /build -j 3 && ctest --test-dir /build --output-on-failure

FROM ubuntu:24.04
RUN apt-get update && apt-get install -y --no-install-recommends \
    libgrpc++1.51t64 libprotobuf32t64 librocksdb8.9 libcpp-httplib0.14t64 libtinyxml2-10 && \
    rm -rf /var/lib/apt/lists/* && mkdir /data && chown 10001:10001 /data
COPY --from=build /build/titan-* /usr/local/bin/
USER 10001:10001
ENV DATA_DIR=/data
CMD ["titan-gateway"]
