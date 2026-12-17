#!/bin/bash
set -euo pipefail

cd "$(dirname "$0")/.."

if [[ $# == 1 && $1 == --install-deps ]]; then
    sudo apt-get update
    sudo apt-get install -y --no-remove --no-upgrade build-essential python3 python3-venv ninja-build \
        libglib2.0-dev libpixman-1-dev zlib1g-dev libslirp-dev libaio-dev libfdt-dev \
        libattr1-dev libcap-ng-dev openssh-client iproute2 tar qemu-utils \
        numactl netcat-openbsd tmux util-linux zstd
elif (( $# )); then
    echo "Usage: bash scripts/build_vm.sh [--install-deps]" >&2
    exit 2
fi

bash FEMU/femu-scripts/femu-compile.sh
