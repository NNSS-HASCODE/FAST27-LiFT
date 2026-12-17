#!/bin/bash
# Huaicheng Li <huaicheng@cs.uchicago.edu>
# Run FEMU as a black-box SSD (FTL managed by the device)
set -euo pipefail

# image directory
IMGDIR=$HOME/images
# Virtual machine disk image
OSIMGF=${FEMU_IMAGE_PATH:-$IMGDIR/u20s.qcow2}

secsz=512 # sector size in bytes
secs_per_pg=8 # number of sectors in a flash page
pls_per_lun=1 # keep it at one, no multiplanes support
luns_per_ch=8 # number of chips per channel
nchs=16 # number of channels

# Latency in nanoseconds
pg_rd_lat=40000 # page read latency
pg_wr_lat=400000 # page write latency
blk_er_lat=6000000 # block erase latency
ch_xfer_lat=0 # channel transfer time, ignored for now
headless_mode=1

size=128
segment_mib=1024
subsegment_mib=32
op_percent=15
gc_policy=cost-benefit
classifier=1
tracker=3
tier=0
matchfile=
numabind=0
numanode=0
preview=0

fail() {
    echo "$*" >&2
    exit 2
}

for arg in "$@"; do
    value=${arg#*=}
    case "$arg" in
        --help)
            echo "Usage: $0 [--show-config | --show-image] [size=128] [tracker=3] [classifier=1]"
            echo "  segment_mib=1024 subsegment_mib=32 op_percent=15 gc_policy=cost-benefit|greedy"
            echo "  tier=16|64 or matchfile=PATH (Chunk/LRU only), numabind=0 numanode=0"
            exit 0 ;;
        --show-image)
            printf '%s\n' "$OSIMGF"
            exit 0 ;;
        --show-config)    preview=1 ;;
        size=*)           size=$value ;;
        segment_mib=*)    segment_mib=$value ;;
        subsegment_mib=*) subsegment_mib=$value ;;
        op_percent=*)     op_percent=$value ;;
        gc_policy=*)      gc_policy=$value ;;
        classifier=*)     classifier=$value ;;
        tracker=*)        tracker=$value ;;
        tier=*)           tier=$value ;;
        numabind=*)       numabind=$value ;;
        numanode=*)       numanode=$value ;;
        matchfile=*)
            [[ -f $value && -r $value ]] || fail "Cannot read LiFT log"
            matchfile=$(realpath -- "$value")
            [[ $matchfile != *,* ]] || fail "Log path cannot contain commas" ;;
        *) fail "Unknown option: $arg" ;;
    esac
done

for value in "$size" "$segment_mib" "$subsegment_mib" "$op_percent" "$tracker" "$classifier" \
             "$tier" "$numabind" "$numanode"; do
    [[ $value =~ ^(0|[1-9][0-9]{0,9})$ && $value -le 4294967295 ]] ||
        fail "Expected an unsigned integer, got '$value'"
done
case "$gc_policy" in
    cost-benefit) gc_id=0 ;;
    greedy)       gc_id=1 ;;
    *) fail "Choose cost-benefit or greedy" ;;
esac
case "$classifier:$tracker" in
    0:0|1:0|1:3) [[ $tier == 0 && -z $matchfile ]] || fail "Only Chunk and LRU use budgets" ;;
    1:1|1:2)
        if [[ -n $matchfile ]]; then
            (( tier == 0 )) || fail "Use either tier or matchfile"
        else
            (( tier == 16 || tier == 64 )) || fail "Select tier=16, tier=64 or matchfile=PATH"
        fi ;;
    *) fail "NoSep requires tracker=0. K-Means supports trackers 0 to 3." ;;
esac
(( numabind <= 1 && headless_mode <= 1 )) || fail "Invalid switch"

(( size > 0 && size <= 8191 )) || fail "Invalid logical capacity"
(( segment_mib > 0 && subsegment_mib > 0 && segment_mib % subsegment_mib == 0 )) ||
    fail "Subsegment size must divide segment size"
ssd_size=$((size * 1024))
physical_mib=$((ssd_size * (100 + op_percent) / 100))
blks_per_pl=$(((physical_mib + segment_mib - 1) / segment_mib))
luns=$((nchs * luns_per_ch))
pages=$((segment_mib * 256))
(( nchs > 0 && nchs <= 128 && luns_per_ch > 0 && luns_per_ch <= 256 &&
   pages % luns == 0 && pages / luns <= 65536 && blks_per_pl <= 65536 &&
   blks_per_pl * pages <= 2147483647 && blks_per_pl * pages / nchs <= 268435455 &&
   blks_per_pl * segment_mib >= ssd_size + 7 * segment_mib )) || fail "Invalid NAND geometry or OP"
pgs_per_blk=$((pages / luns))

FEMU_OPTIONS="femu"
FEMU_OPTIONS+=",devsz_mb=${ssd_size}"
FEMU_OPTIONS+=",namespaces=1"
FEMU_OPTIONS+=",femu_mode=1"
FEMU_OPTIONS+=",secsz=${secsz}"
FEMU_OPTIONS+=",secs_per_pg=${secs_per_pg}"
FEMU_OPTIONS+=",pgs_per_blk=${pgs_per_blk}"
FEMU_OPTIONS+=",blks_per_pl=${blks_per_pl}"
FEMU_OPTIONS+=",pls_per_lun=${pls_per_lun}"
FEMU_OPTIONS+=",luns_per_ch=${luns_per_ch}"
FEMU_OPTIONS+=",nchs=${nchs}"
FEMU_OPTIONS+=",pg_rd_lat=${pg_rd_lat}"
FEMU_OPTIONS+=",pg_wr_lat=${pg_wr_lat}"
FEMU_OPTIONS+=",blk_er_lat=${blk_er_lat}"
FEMU_OPTIONS+=",ch_xfer_lat=${ch_xfer_lat}"
FEMU_OPTIONS+=",headless_mode=${headless_mode}"
FEMU_OPTIONS+=",segment_mib=${segment_mib}"
FEMU_OPTIONS+=",subsegment_mib=${subsegment_mib}"
FEMU_OPTIONS+=",op_percent=${op_percent}"
FEMU_OPTIONS+=",gc_policy=${gc_id}"
FEMU_OPTIONS+=",tracker_strategy=${tracker}"
FEMU_OPTIONS+=",classifier_strategy=${classifier}"
FEMU_OPTIONS+=",tier=${tier}"
if [[ -n $matchfile ]]; then
    FEMU_OPTIONS+=",matchfile=$matchfile"
fi

ssh_port=${FEMU_SSH_PORT:-2333}
[[ $ssh_port =~ ^[1-9][0-9]{0,4}$ && $ssh_port -lt 65536 ]] || fail "Invalid SSH port"
echo "SSD: $size GiB, $blks_per_pl segments of $segment_mib MiB, $subsegment_mib MiB subsegments"
echo "OP: $op_percent%  GC: $gc_policy  Classifier: $classifier  Tracker: $tracker"
echo "FEMU device: $FEMU_OPTIONS"
if (( preview )); then
    exit 0
fi

FEMU_DIR=$(dirname "$(dirname "$(realpath "$0")")")
BUILD_DIR=${FEMU_BUILD_DIR:-"$FEMU_DIR/build-femu"}
vm_name=${FEMU_QEMU_NAME:-FEMU-BBSSD-VM}
qmp_socket=${FEMU_QMP_SOCKET:-"$BUILD_DIR/qmp-sock"}
log_file=${FEMU_QEMU_LOG_PATH:-"$BUILD_DIR/log"}
[[ -x $BUILD_DIR/qemu-system-x86_64 ]] || fail "Build FEMU first"
[[ -f $OSIMGF && ! -L $OSIMGF && -r $OSIMGF && -w $OSIMGF ]] || fail "Expected a writable qcow2 image at $OSIMGF"
OSIMGF=$(realpath -- "$OSIMGF")
[[ $OSIMGF != *,* && $qmp_socket != *,* ]] || fail "Paths cannot contain commas"
[[ ! $OSIMGF -ef $log_file && ! $OSIMGF -ef $qmp_socket ]] || fail "Keep the guest image separate from the log and QMP socket"
info=$(qemu-img info -f qcow2 --output=json "$OSIMGF")
if [[ $info != *'"qcow2"'* || $info == *'"backing-filename"'* || $info == *'"data-file"'* ]]; then
    fail "The guest image must be a standalone qcow2 file"
fi

identity=()
share=()
if [[ -n ${FEMU_GUEST_UUID:-} || -n ${TRACE_HOME:-} ]]; then
    [[ ${FEMU_GUEST_UUID:-} =~ ^[0-9a-f-]{36}$ ]] || fail "Missing guest UUID"
    [[ -d ${TRACE_HOME:-} && $TRACE_HOME != *,* && $(realpath -- "$TRACE_HOME") != / ]] || fail "Invalid trace directory"
    identity=(-uuid "$FEMU_GUEST_UUID" -smbios "type=1,version=$FEMU_GUEST_UUID")
    share=(-fsdev "local,id=shared_dev,path=$TRACE_HOME,security_model=none,readonly=on"
           -device "virtio-9p-pci,fsdev=shared_dev,mount_tag=shared_dir")
fi

numa=()
if (( numabind )); then
    numa=(numactl --cpunodebind="$numanode" --membind="$numanode")
fi

echo "Starting $vm_name on SSH port $ssh_port"
set -- "${numa[@]}" "$BUILD_DIR/qemu-system-x86_64" \
    -name "$vm_name" \
    "${identity[@]}" \
    -L "$FEMU_DIR/pc-bios" \
    -enable-kvm \
    -cpu host \
    -smp 16 \
    -m 32G \
    -device virtio-scsi-pci,id=scsi0 \
    -device scsi-hd,drive=hd0 \
    -drive "file=$OSIMGF,if=none,aio=native,cache=none,format=qcow2,id=hd0" \
    -device "$FEMU_OPTIONS" \
    "${share[@]}" \
    -net "user,restrict=on,hostfwd=tcp:127.0.0.1:$ssh_port-:22" \
    -net nic,model=virtio \
    -nographic \
    -qmp "unix:$qmp_socket,server,nowait"

if [[ -z ${FEMU_VM_STATUS:-} ]]; then
    exec > >(tee "$log_file") 2>&1
    exec "$@"
fi

status=0
"$@" 2>&1 | tee "$log_file" || status=$?
echo "$status" > "$FEMU_VM_STATUS"
exit "$status"
