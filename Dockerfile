FROM ubuntu:24.04 AS microbench

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential ca-certificates clang cmake git libclang-rt-dev lld llvm \
    llvm-dev ninja-build python3 zlib1g-dev libzstd-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /opt/dynamic-control
COPY . .

RUN make test test-plugin
CMD ["/bin/bash"]

FROM microbench AS default
