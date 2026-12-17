#!/bin/bash
set -euo pipefail

cd "$(dirname "$0")/.."

if [[ $# == 1 && $1 == --install-deps ]]; then
    sudo apt-get update
    sudo apt-get install -y --no-remove --no-upgrade build-essential libglib2.0-dev python3 python3-pip zstd
elif (( $# )); then
    echo "Usage: bash scripts/build_waf.sh [--install-deps]" >&2
    exit 2
fi

make -C FEMU/benchmark/replay ftl-replay
