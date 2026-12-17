#!/bin/bash
set -euo pipefail

cd "$(dirname "$0")/.."

if [[ $# == 1 && $1 == --install-deps ]]; then
    sudo apt-get update
    sudo apt-get install -y --no-remove --no-upgrade build-essential python3 python3-pip zstd
elif (( $# )); then
    echo "Usage: bash scripts/build_accuracy.sh [--install-deps]" >&2
    exit 2
fi

make -C accuracy lfs_simulator
