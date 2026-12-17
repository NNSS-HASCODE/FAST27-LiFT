#!/bin/bash
set -euo pipefail

all_trackers=(LiFT NoSep Accurate Chunk64 Chunk16 Chunk-Aligned LRU64 LRU16 LRU-Aligned)
segment=1024
subsegment=32
op=15
gc=cost-benefit

trace_ids=(470)
# trace_ids=(106 109 150 470 1730 2627 2982 MongoDB MySQL varmail webproxy)
default_trackers=LiFT,Accurate
# default_trackers=all

port=${FEMU_SSH_PORT:-2333}
user=${FEMU_GUEST_USER:-femu}
numa=${FEMU_NUMA_NODE:-}
boot_timeout=240
keep_on_error=no
device=
requested=

scripts=$(dirname "$(realpath "$0")")
manifest=
traces=
ids=()
trace=
output=
action=preview

fail() {
    echo "$*" >&2
    exit 1
}

if [[ $# -gt 0 && $1 != -* ]]; then
    [[ -f $1 && -r $1 ]] || fail "Cannot read trace: $1"
    trace=$(realpath -- "$1")
    requested=$default_trackers
    action=run
    device=/dev/nvme0n1
    shift
fi
while (( $# )); do
    case $1 in
        --id) ids+=("$2") ;;
        --tracker) requested=$2 ;;
        --manifest) manifest=$2 ;;
        --trace-home) traces=$2 ;;
        --segment-mib) segment=$2 ;;
        --subsegment-mib) subsegment=$2 ;;
        --op-percent) op=$2 ;;
        --gc-policy) gc=$2 ;;
        --output) output=$2 ;;
        --numa) numa=$2 ;;
        --guest-device) device=$2 ;;
        --boot-timeout) boot_timeout=$2 ;;
        --keep-on-error) keep_on_error=yes; shift; continue ;;
        --run|--preview|--collect) action=${1#--}; shift; continue ;;
        -h|--help)
            echo "bash scripts/vm_evaluate.sh TRACE.csv [--tracker all|LIST] [--preview]"
            echo "  --id ID | --manifest CSV [--trace-home DIR]"
            echo "  --segment-mib N --subsegment-mib N --op-percent N --gc-policy cost-benefit|greedy"
            echo "  --numa NODE --guest-device DEVICE --boot-timeout SEC --keep-on-error --output DIR [--run | --preview | --collect]"
            exit 0 ;;
        *) fail "Unknown option: $1" ;;
    esac
    shift 2
done

if [[ ${#ids[@]} == 0 && -z $manifest && -z $trace ]]; then
    ids=("${trace_ids[@]}")
    requested=${requested:-$default_trackers}
    device=${device:-/dev/nvme0n1}
fi
requested=${requested:-all}

[[ $gc == cost-benefit || $gc == greedy ]] || fail "Invalid GC policy"
[[ $segment =~ ^[1-9][0-9]*$ && $subsegment =~ ^[1-9][0-9]*$ && $op =~ ^[0-9]+$ ]] || fail "Invalid geometry"
(( segment % subsegment == 0 )) || fail "Subsegment size must divide segment size"

if [[ -z $manifest ]]; then
    manifest=$scripts/../FEMU/benchmark/figure12.csv
    traces=${traces:-${TRACES:-$scripts/../traces}}
else
    [[ $manifest -ef $scripts/../FEMU/benchmark/figure12.csv ]] || fail "Use FEMU/benchmark/figure12.csv"
    traces=${traces:-$(dirname "$manifest")}
fi

# Run LiFT first whenever an aligned tracker needs its peak.
trackers=()
if [[ $requested == *-Aligned* ]]; then
    requested=LiFT,$requested
fi
IFS=, read -ra selection <<< "$requested"
for tracker in "${selection[@]}"; do
    [[ $requested == all || " ${all_trackers[*]} " == *" $tracker "* ]] || fail "Unknown tracker: $tracker"
done
for tracker in "${all_trackers[@]}"; do
    if [[ $requested == all || ,$requested, == *",$tracker,"* ]]; then
        trackers+=("$tracker")
    fi
done
(( ${#trackers[@]} )) || fail "Select at least one tracker"

[[ -f $manifest ]] || fail "Missing manifest: $manifest"
rows=()
while IFS=, read -r fmt id file group pages warm measure hash || [[ -n $fmt ]]; do
    name=$id
    if [[ $group == Alibaba || $group == Tencent ]]; then
        name=${group:0:1}$id
    fi
    if (( ${#ids[@]} )); then
        [[ " ${ids[*]} " == *" $id "* || " ${ids[*]} " == *" $name "* ]] || continue
    fi
    if [[ -n $trace && $trace != */"$file" ]]; then
        continue
    fi
    rows+=("$name,$group,$file,$fmt,$pages,$warm,$measure,$hash")
done < <(tail -n +2 "$manifest")
(( ${#rows[@]} > 0 && ${#rows[@]} >= ${#ids[@]} )) || fail "Unknown workload: ${trace:-${ids[*]}}"
[[ -z $trace || ${#rows[@]} == 1 ]] || fail "Select one workload per trace path"

fresh=no
if (( ${#rows[@]} == 1 )) && [[ -z $output ]]; then
    fresh=yes
fi
batch=${rows[0]%%,*}
[[ $batch =~ ^[A-Za-z0-9][A-Za-z0-9_.-]*$ ]] || fail "Invalid workload ID"
if (( ${#rows[@]} > 1 )); then
    batch=$(date +%Y%m%d-%H%M%S)
fi
output=$(realpath -m "${output:-$scripts/../results/vm/$batch}")
state=$output/.state
if [[ $action == collect ]]; then
    exec python3 "$scripts/collect.py" "$output"
fi

# Only the guest benchmark may open the emulated namespace.
if [[ $action == run ]]; then
    (( EUID != 0 )) || fail "Run as an ordinary host user."
    [[ -r /dev/kvm && -w /dev/kvm ]] || fail "KVM access required"
    [[ $device =~ ^/dev/nvme[0-9]+n1$ ]] || fail "Specify --guest-device for the disposable guest"
    [[ $user =~ ^[a-z_][a-z_0-9-]*$ && $port =~ ^[1-9][0-9]{0,4}$ && $port -lt 65536 ]] || fail "Invalid guest user or port"
    [[ -z $numa || $numa =~ ^[0-9]+$ ]] || fail "Invalid NUMA node"
    [[ $boot_timeout =~ ^[1-9][0-9]*$ ]] || fail "Invalid boot timeout"
    available=$(awk '/^MemAvailable:/ {print $2}' /proc/meminfo)
    (( available >= 32 * 1024**2 )) || fail "Insufficient memory for the 32 GiB guest"
    for tool in qemu-img tmux nc flock ss sshpass; do
        command -v "$tool" >/dev/null || fail "Missing $tool"
    done
    [[ -z $(ss -H -ltn "sport = :$port") ]] || fail "SSH port $port already in use"
    image="$HOME/images/u20s.qcow2"
    password=$HOME/.config/lift/guest-password
    [[ -r $password ]] || fail "Missing guest credentials: $password"
    [[ -x $HOME/.local/share/lift/fio ]] || fail "Missing guest fio binary"
    export TRACE_HOME=/mnt/data
    [[ -f $image && ! -L $image && -r $image && -w $image ]] || fail "Expected a writable qcow2 image: $image"
    build=${FEMU_BUILD_DIR:-$scripts/../FEMU/build-femu}
    [[ -x $build/qemu-system-x86_64 ]] || fail "Build FEMU first"
    FEMU_IMAGE_PATH=$(realpath "$image")
    export FEMU_IMAGE_PATH
    export FEMU_SSH_PORT=$port
    runtime=$HOME/.local/state/lift/$port
    mkdir -p -m 700 "$runtime"
    socket=$runtime/vm.sock
    export FEMU_QMP_SOCKET=$runtime/qmp.sock
    (( ${#FEMU_QMP_SOCKET} < 108 )) || fail "QMP socket path too long"

    # One batch owns the image and forwarded port until shutdown.
    exec {image_lock}< "$image"
    flock -n "$image_lock" || fail "Image in use"
    exec {port_lock}< "$runtime"
    flock -n "$port_lock" || fail "Port in use"

    ssh_cmd=(sshpass -f "$password" ssh -F /dev/null -T -p "$port" -o NumberOfPasswordPrompts=1 -o ControlPath=none -o ConnectTimeout=4
             -o ServerAliveInterval=30 -o ServerAliveCountMax=6 -o StrictHostKeyChecking=accept-new
             -o "UserKnownHostsFile=$state/known_hosts" "$user@127.0.0.1")
    echo "VM results: $output"

    # Save the replay windows and settings for collection.
    if [[ ! -f $state/run.conf && -d $output && -n $(ls -A "$output") ]]; then
        fail "Choose an empty output directory"
    fi
    mkdir -p -m 700 "$state"
    settings="mode=vm
policies=$(IFS=,; echo "${trackers[*]}")
segment_mib=$segment
subsegment_mib=$subsegment
op_percent=$op
gc_policy=$gc
sample=no
numa=$numa"
    if [[ $fresh == no && -f $state/run.conf ]]; then
        [[ $(cat "$state/run.conf") == "$settings" ]] || fail "Settings changed. Use a new output directory."
        [[ $(tail -n +2 "$state/inputs.csv") == "$(printf '%s\n' "${rows[@]}")" ]] || fail "Workloads changed"
    else
        echo "$settings" > "$state/run.conf"
        echo "name,group,file,format,logical_pages,warm_lines,measure_lines,sha256" > "$state/inputs.csv"
        printf '%s\n' "${rows[@]}" >> "$state/inputs.csv"
    fi
fi

# Ask the guest to shut down before reusing the image.
stop_vm() {
    local deadline=$((SECONDS + 60))
    trap - EXIT
    if [[ ${identity:-} == "$FEMU_GUEST_UUID" ]]; then
        timeout 12 "${ssh_cmd[@]}" 'sudo -S -p "" bash ~/poweroff.sh' < "$password" || true
    fi
    if tmux -S "$socket" has-session -t vm 2>/dev/null; then
        printf '%s\n' '{"execute":"qmp_capabilities"}' '{"execute":"system_powerdown"}' |
            timeout 5 nc -U -q 1 "$FEMU_QMP_SOCKET" >/dev/null || true
    fi
    while tmux -S "$socket" has-session -t vm 2>/dev/null; do
        (( SECONDS < deadline )) || fail "Guest still running. Do not reuse the image."
        sleep 1
    done
    grep -qx 0 "$FEMU_VM_STATUS" || fail "FEMU stopped unexpectedly. See $FEMU_QEMU_LOG_PATH"
}

run_guest() {
    local file=$1 format=$2 size=$3 warm=$4 measure=$5 hash=$6
    local remote=.local/share/lift/benchmark
    tar -cf - -C "$scripts/../FEMU/benchmark/evaluation" benchmark-enable-lat.sh \
        -C "$HOME/.local/share/lift" fio |
        "${ssh_cmd[@]}" "mkdir -p $remote && tar -xf - -C $remote" || return 1
    "${ssh_cmd[@]}" sudo -S -p "''" bash "$remote/benchmark-enable-lat.sh" \
        "$device" "$size" "$format" "$file" "$warm" "$measure" "$FEMU_GUEST_UUID" "$hash" < "$password"
}

for row in "${rows[@]}"; do
    IFS=, read -r name group file fmt pages warm measure hash <<< "$row"
    [[ $name =~ ^[A-Za-z0-9][A-Za-z0-9_.-]*$ ]] || fail "Invalid workload"
    [[ $file =~ ^([A-Za-z0-9_-]+/)?[A-Za-z0-9][A-Za-z0-9_.-]*$ ]] || fail "Invalid trace path: $file"
    [[ $pages =~ ^[0-9]+$ && $warm =~ ^[0-9]+$ && $measure =~ ^[1-9][0-9]*$ ]] || fail "Invalid replay window"
    (( pages > 0 && pages % 262144 == 0 )) || fail "Expected a whole GiB for $name"
    path=${trace:-$traces/$file}
    [[ -r $path && -f $path ]] || fail "Missing trace: $path"
    dir=$output
    if (( ${#rows[@]} > 1 )); then
        dir=$output/$name
    fi
    [[ ! -L $path ]] || fail "Use a regular guest trace"
    [[ $fmt == alibaba || $fmt == tencent ]] || fail "Invalid trace format"
    if [[ $action == run ]]; then
        if [[ -z $hash ]]; then
            hash=$(sha256sum < "$path" | cut -d' ' -f1)
        fi
        [[ $hash =~ ^[0-9a-f]{64}$ ]] || fail "Invalid checksum"
        [[ $(realpath "$path") == "$TRACE_HOME/$file" ]] || fail "Use $TRACE_HOME/$file"
        if [[ $fresh == yes ]]; then
            for report in summary.csv gains.csv config.txt; do
                if [[ -f $output/$report ]]; then
                    unlink "$output/$report"
                fi
            done
        fi
    fi
    for tracker in "${trackers[@]}"; do
        case $tracker in
            LiFT)        placement=(tracker=3 classifier=1) ;;
            NoSep)       placement=(tracker=0 classifier=0) ;;
            Accurate)    placement=(tracker=0 classifier=1) ;;
            Chunk*)      placement=(tracker=1 classifier=1) ;;
            LRU*)        placement=(tracker=2 classifier=1) ;;
        esac
        options=("size=$((pages / 262144))" "${placement[@]}" "segment_mib=$segment"
                 "subsegment_mib=$subsegment" "op_percent=$op" "gc_policy=$gc")
        case $tracker in
            *64) options+=(tier=64) ;;
            *16) options+=(tier=16) ;;
            *Aligned) options+=("matchfile=$dir/LiFT/femu.log") ;;
        esac
        if [[ $action == preview ]]; then
            echo "$name $tracker ${options[*]}"
            continue
        fi
        folder=$dir/$tracker
        meta=$state/$name/$tracker
        if [[ $fresh == no && -s $folder/fio.json && -s $folder/guest.log && -s $folder/femu.log ]] &&
            grep -qx 0 "$meta/vm.status" &&
            python3 "$scripts/collect.py" "$output" --check-case "$name" "$tracker"; then
            echo "$name $tracker already complete"
            continue
        fi

        mkdir -p "$meta"
        if [[ $fresh == no && -d $folder ]]; then
            mv "$folder" "$meta/incomplete-$(date +%Y%m%d-%H%M%S)"
        fi
        mkdir -p "$folder"
        : > "$folder/guest.log"
        : > "$folder/fio.json"
        if [[ -n $numa ]]; then
            options+=(numabind=1 "numanode=$numa")
        fi
        FEMU_GUEST_UUID=$(cat /proc/sys/kernel/random/uuid)
        export FEMU_GUEST_UUID
        export FEMU_QEMU_LOG_PATH=$folder/femu.log FEMU_VM_STATUS=$meta/vm.status
        : > "$FEMU_VM_STATUS"
        echo "$FEMU_GUEST_UUID" > "$meta/uuid"
        echo "run-blackbox.sh ${options[*]}" > "$meta/launch.txt"
        echo "tmux -S $socket attach -t vm" >> "$meta/launch.txt"
        echo "Starting $name $tracker. Console: tmux -S $socket attach -t vm"
        tmux -S "$socket" -f /dev/null new-session -d -s vm -c "$folder" \
            "$scripts/../FEMU/femu-scripts/run-blackbox.sh" "${options[@]}"
        identity=
        trap stop_vm EXIT
        trap 'exit 130' INT TERM HUP

        # Verify that SSH reached the VM we just started.
        deadline=$((SECONDS + boot_timeout))
        until identity=$(timeout 10 "${ssh_cmd[@]}" cat /sys/class/dmi/id/product_version </dev/null 2>>"$folder/guest.log"); do
            tmux -S "$socket" has-session -t vm || fail "FEMU stopped. See $folder/femu.log"
            (( SECONDS < deadline )) || fail "SSH timeout. See $folder/guest.log"
            sleep 3
        done
        tmux -S "$socket" has-session -t vm || fail "FEMU stopped during boot"
        [[ $identity == "$FEMU_GUEST_UUID" ]] || fail "SSH endpoint does not match this VM."
        if ! run_guest "$file" "$fmt" "$((pages / 262144))" "$warm" "$measure" "$hash" \
                > "$folder/fio.json" 2>> "$folder/guest.log" || [[ ! -s $folder/fio.json ]]; then
            tail -8 "$folder/guest.log" >&2
            if [[ $keep_on_error == yes ]]; then
                echo "Press Ctrl+C to stop the guest."
                while tmux -S "$socket" has-session -t vm; do
                    sleep 2
                done
            fi
            fail "Guest replay failed"
        fi
        stop_vm
        python3 "$scripts/collect.py" "$output" --check-case "$name" "$tracker"
    done

done

if [[ $action == run ]]; then
    python3 "$scripts/collect.py" "$output"
fi
