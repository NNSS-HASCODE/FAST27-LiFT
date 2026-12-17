#!/usr/bin/env bash
set -euo pipefail

fail() {
    echo "$*" >&2
    exit 2
}

[[ $# == 8 ]] || fail "Usage: $0 DEVICE SIZE_GIB FORMAT FILE WARM_LINES MEASURE_LINES UUID SHA256"
dev=$1
size=$2
fmt=$3
file=$4
warm=$5
measure=$6
expected_uuid=$7
digest=$8

[[ $expected_uuid =~ ^[0-9a-f-]{36}$ && $digest =~ ^[0-9a-f]{64}$ ]] || fail "Invalid identity"
[[ $dev =~ ^/dev/(nvme[0-9]+)n1$ ]] || fail "Expected a whole virtual NVMe namespace"
ctrl=${BASH_REMATCH[1]}
[[ $size =~ ^[1-9][0-9]{0,3}$ && $warm =~ ^[0-9]+$ && $measure =~ ^[1-9][0-9]*$ ]] || fail "Invalid geometry or window"
[[ $file =~ ^(alibaba|tencent)/[A-Za-z0-9][A-Za-z0-9_.-]*$ && ($fmt == alibaba || $fmt == tencent) ]] || fail "Invalid input"
[[ $EUID == 0 ]] || fail "Guest root required"
case "$(systemd-detect-virt --vm)" in
    qemu|kvm) ;;
    *) fail "Refusing to run outside a QEMU guest" ;;
esac
[[ $(tr A-Z a-z </sys/class/dmi/id/product_uuid) == "$expected_uuid" ]] || fail "Foreign guest UUID"
[[ -b $dev ]] || fail "Missing guest namespace"
identity=/sys/class/nvme/$ctrl
model=$(sed 's/ *$//' "$identity/model")
serial=$(sed 's/ *$//' "$identity/serial")
[[ $model == 'FEMU BlackBox-SSD Controller' && $serial == vSSD0 ]] || fail "Unexpected controller identity"
[[ $(blockdev --getsize64 "$dev") == "$((size * 1024**3))" ]] || fail "Unexpected capacity"
[[ $(lsblk -nrpo NAME "$dev") == "$dev" ]] || fail "Refusing partitions or dependent devices"
mounts=$(lsblk -nrpo MOUNTPOINT "$dev")
[[ -z $mounts ]] || fail "Refusing mounted media"
holders=$(ls -A "/sys/class/block/${dev##*/}/holders")
[[ -z $holders ]] || fail "Device is in use"
if grep -q "^$dev " /proc/swaps; then
    fail "Refusing swap"
fi

fio=$(dirname "$(realpath "$0")")/fio
cd /home/femu/SentientSSD
[[ -x $fio && -r warm.fio && -r replay.fio ]] || fail "Missing guest fio or job files"

[[ $(grep '^filename=' warm.fio) == "filename=$dev" ]] || fail "Unexpected warmup target"
[[ $(grep '^replay_redirect=' replay.fio) == "replay_redirect=$dev" ]] || fail "Unexpected replay target"

mapfile -t shares < <(findmnt -rn -t 9p -S shared_dir -o TARGET)
case ${#shares[@]} in
    0)
        trace_dir=/mnt/lift-traces
        mkdir -p "$trace_dir"
        if mountpoint -q "$trace_dir"; then
            fail "Another filesystem is already mounted on $trace_dir"
        fi
        mount -t 9p -o trans=virtio,version=9p2000.L,ro shared_dir "$trace_dir"
        ;;
    1) trace_dir=${shares[0]} ;;
    *) fail "Ambiguous shared_dir mounts" ;;
esac
trace="$trace_dir/$file"
[[ -f $trace && ! -L $trace && -r $trace ]] || fail "Missing trace on shared_dir: $trace"
[[ $(findmnt -rn -T "$trace" -o SOURCE,FSTYPE) == "shared_dir 9p" ]] ||
    fail "Unexpected filesystem for $trace"
[[ $(findmnt -rn -T "$trace" -o OPTIONS) == ro,* ]] || fail "Expected a read-only trace share"
echo "$digest  $trace" | sha256sum --status -c - || fail "Trace digest mismatch"
echo "Guest trace: $trace (shared_dir, 9p)" >&2

flip() {
    local command=$1
    echo "FEMU admin 0xef cdw10=$command" >&2
    nvme admin-passthru "$dev" --opcode=0xef --cdw10="$command" >&2
}

replay() {
    local skip=$1 count=$2
    "$fio" replay.fio --custom_iolog_type="$fmt" \
        --read_iolog="$trace" --iolog_skip_lines="$skip" --iolog_limit_lines="$count" \
        --output-format=json
}

echo "Guest UUID, namespace and input verified" >&2
flip 4
"$fio" warm.fio >&2
flip 12
if (( warm )); then
    replay 0 "$warm" >/dev/null
fi

flip 3
flip 8
flip 10
replay "$warm" "$measure"
flip 9
