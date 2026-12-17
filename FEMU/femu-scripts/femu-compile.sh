#!/bin/bash
set -euo pipefail

NRCPUS=${JOBS:-$(nproc)}
FEMU_DIR=$(dirname "$(dirname "$(realpath "$0")")")
BUILD_DIR=${FEMU_BUILD_DIR:-"$FEMU_DIR/build-femu"}

mkdir -p "$BUILD_DIR"
cd "$BUILD_DIR"

if [ Makefile -ef "$FEMU_DIR/Makefile" ] && [ -f config-host.mak ]; then
    make clean
fi

"$FEMU_DIR/configure" --enable-kvm --target-list=x86_64-softmmu \
    --enable-slirp --enable-virtfs
make -j "$NRCPUS" qemu-system-x86_64

ln -sfn "$FEMU_DIR/femu-scripts/run-blackbox.sh" ./run-blackbox.sh
echo "Built $BUILD_DIR/qemu-system-x86_64"
