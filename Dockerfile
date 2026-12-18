# syntax=docker/dockerfile:1
FROM ubuntu:24.04 AS microbench

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential ca-certificates clang cmake git libclang-rt-dev lld llvm \
    llvm-dev ninja-build python3 zlib1g-dev libzstd-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /opt/dynamic-control
COPY . .

RUN make test test-plugin test-acc
CMD ["/bin/bash"]

# Optional archival x86-64 image from the pre-rename Shenango netbench study;
# results/netbench-shenango/netbench.patch targets the historical dc_* API.
FROM microbench AS shenango
COPY --from=cloudlab setup.sh compatibility.patch /opt/shenango-recipe/
RUN apt-get update && apt-get install -y --no-install-recommends kmod procps iproute2 \
    && bash /opt/shenango-recipe/setup.sh --userspace-only \
    && git -C /local/shenango apply /opt/dynamic-control/results/netbench-shenango/netbench.patch \
    && make -C /local/shenango/breakwater/apps/netbench/src -f Makefile.parity \
        MODE=hardcoded DC_ROOT=/opt/dynamic-control DC_CXX=clang++ DC_ARCH=x86-64-v2 -j16 \
    && make -C /local/shenango/breakwater/apps/netbench/src -f Makefile.parity \
        MODE=auto DC_ROOT=/opt/dynamic-control DC_CXX=clang++ \
        DC_PLUGIN=/opt/dynamic-control/build/plugin/ShuntPlugin.so \
        DC_ARCH=x86-64-v2 -j16 \
    && rm -rf /var/lib/apt/lists/*
COPY --from=cloudlab node.py container.py /opt/shenango-recipe/
ENTRYPOINT ["python3", "/opt/shenango-recipe/container.py"]

# Keep the ordinary, multiarchitecture build as the default.
FROM microbench AS default
