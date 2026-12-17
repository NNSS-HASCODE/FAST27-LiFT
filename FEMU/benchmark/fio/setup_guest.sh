#!/bin/bash
set -euo pipefail

case $(systemd-detect-virt --vm) in
    kvm|qemu) ;;
    *) echo "Run this script inside the FEMU guest." >&2; exit 1 ;;
esac

cd "$(dirname "$0")"
sudo apt-get update
sudo apt-get install -y --no-remove --no-upgrade openssh-server tar util-linux nvme-cli \
    build-essential ca-certificates git libaio-dev patch

src=$HOME/lift-fio-3.41
git clone --depth 1 --branch fio-3.41 https://github.com/axboe/fio.git "$src"
STATIC_FIO=1 bash build.sh "$src"
sudo install -m 755 "$src/fio" /usr/local/bin/fio
