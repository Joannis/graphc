#!/usr/bin/env bash
# Install the pinned toolchain in a fresh Ubuntu 24.04 CI job or container.
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get install -y --no-install-recommends ca-certificates curl gpg
key=/usr/share/keyrings/graphc-llvm.asc
curl -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key -o "$key"
test "$(gpg --show-keys --with-colons "$key" | awk -F: '/^fpr/ {print $10;exit}')" = 6084F3CF814B57C1CF12EFD515CF4D18AF4F7421
echo "deb [signed-by=$key] https://apt.llvm.org/noble/ llvm-toolchain-noble-22 main" > /etc/apt/sources.list.d/graphc-llvm.list
apt-get update
apt-get install -y --no-install-recommends \
  cmake ninja-build build-essential python3 libgtest-dev libsqlite3-dev libz3-dev libsodium-dev \
  llvm-22-dev libmlir-22-dev mlir-22-tools libzstd-dev zlib1g-dev libedit-dev
