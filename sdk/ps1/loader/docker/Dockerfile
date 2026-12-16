# Build environment for ps1-devlink-loader: clang/lld cross build + host tests.
# Same Debian base as the MMCE Suite builder. LLVM comes from apt.llvm.org:
# Debian's clang 19 emits load-delay hazards for MIPS I (caught by
# tools/check_isa.py), so a newer LLVM is required.
FROM debian:trixie-slim@sha256:d7e12182ce18b85b93007c1dedf31f2d29e01ccf3182cc4017c709b6259bc132
ARG LLVM_VERSION=22
RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates curl gnupg cmake make python3 gcc libc6-dev git \
    && curl -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key | gpg --dearmor -o /usr/share/keyrings/llvm.gpg \
    && echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] https://apt.llvm.org/trixie/ llvm-toolchain-trixie-${LLVM_VERSION} main" \
        > /etc/apt/sources.list.d/llvm.list \
    && apt-get update && apt-get install -y --no-install-recommends \
        clang-${LLVM_VERSION} lld-${LLVM_VERSION} llvm-${LLVM_VERSION} \
    && rm -rf /var/lib/apt/lists/*
ENV PATH=/usr/lib/llvm-${LLVM_VERSION}/bin:$PATH
WORKDIR /work
