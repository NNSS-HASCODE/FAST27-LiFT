#!/bin/bash
set -euo pipefail

here=$(dirname "$(realpath "$0")")
if [[ $# != 1 || ! -f $1/FIO-VERSION-GEN ]]; then
    echo "Usage: $0 CLEAN_FIO_3.41_SOURCE" >&2
    exit 2
fi

cd "$1"
if ! grep -q 'fio-3\.41' FIO-VERSION-GEN; then
    echo "Expected fio 3.41" >&2
    exit 2
fi
patch --dry-run --forward -p1 < "$here/replay.patch"
patch --forward -p1 < "$here/replay.patch"

if [[ ${STATIC_FIO:-0} == 1 ]]; then
    ./configure --build-static --disable-native --disable-numa --disable-rdma --disable-http
else
    ./configure
fi
make -j "${JOBS:-4}" fio
./fio --version
