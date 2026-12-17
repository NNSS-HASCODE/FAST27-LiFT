#!/bin/bash
set -euo pipefail

all_policies=(LiFT NoSep Accurate Chunk64 Chunk16 Chunk-Aligned LRU64 LRU16 LRU-Aligned)
segment=1024
subsegment=32
op=15
gc=cost-benefit

jobs=1
sample=no
fresh=no
requested=all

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

if (( $# == 0 )); then
    set -- --help
elif [[ $1 != -* ]]; then
    if [[ $1 == *.csv ]]; then
        [[ -f $1 && -r $1 ]] || fail "Cannot read trace: $1"
        trace=$(realpath -- "$1")
    else
        ids=("$1")
    fi
    jobs=${JOBS:-7}
    action=run
    fresh=yes
    shift
fi
while (( $# )); do
    case $1 in
        --id) ids+=("$2") ;;
        --policy) requested=$2 ;;
        --manifest) manifest=$2 ;;
        --trace-home) traces=$2 ;;
        --segment-mib) segment_override=$2 ;;
        --subsegment-mib) subsegment_override=$2 ;;
        --op-percent) op=$2 ;;
        --gc-policy) gc=$2 ;;
        --output) output=$2 ;;
        --jobs) jobs=$2 ;;
        --sample) sample=yes; shift; continue ;;
        --run|--preview|--collect) action=${1#--}; shift; continue ;;
        -h|--help)
            echo "bash scripts/waf_evaluate.sh TRACE.csv [--policy all|LIST] [--trace-home DIR]"
            echo "  --id ID | --manifest CSV"
            echo "  --segment-mib N --subsegment-mib N --op-percent N --gc-policy cost-benefit|greedy"
            echo "  --jobs N --sample --output DIR [--run | --preview | --collect]"
            exit 0 ;;
        *) fail "Unknown option: $1" ;;
    esac
    shift 2
done
if [[ $sample == yes ]]; then
    segment=4
    subsegment=1
fi
segment=${segment_override:-$segment}
subsegment=${subsegment_override:-$subsegment}
[[ $jobs =~ ^[1-9][0-9]*$ ]] || fail "Invalid job count"
if [[ -n $output ]]; then
    fresh=no
fi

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

# Run LiFT first whenever an aligned policy needs its peak.
policies=()
if [[ $requested == *-Aligned* ]]; then
    requested=LiFT,$requested
fi
IFS=, read -ra selection <<< "$requested"
for policy in "${selection[@]}"; do
    [[ $requested == all || " ${all_policies[*]} " == *" $policy "* ]] || fail "Unknown policy: $policy"
done
for policy in "${all_policies[@]}"; do
    if [[ $requested == all || ,$requested, == *",$policy,"* ]]; then
        policies+=("$policy")
    fi
done
(( ${#policies[@]} )) || fail "Select at least one policy"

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

batch=${rows[0]%%,*}
[[ $batch =~ ^[A-Za-z0-9][A-Za-z0-9_.-]*$ ]] || fail "Invalid workload ID"
if (( ${#rows[@]} > 1 )); then
    batch=$(date +%Y%m%d-%H%M%S)
fi
output=$(realpath -m "${output:-$scripts/../results/waf/$batch}")
state=$output/.state
if [[ $action == collect ]]; then
    exec python3 "$scripts/collect.py" "$output"
fi

if [[ $action == run ]]; then
    [[ -x $scripts/../FEMU/benchmark/replay/ftl-replay ]] || fail "Run 'bash scripts/build_waf.sh' first."

    # Save the replay windows and settings for collection.
    if [[ ! -f $state/run.conf && -d $output && -n $(ls -A "$output") ]]; then
        fail "Choose an empty output directory"
    fi
    mkdir -p -m 700 "$state"
    settings="mode=userspace
policies=$(IFS=,; echo "${policies[*]}")
segment_mib=$segment
subsegment_mib=$subsegment
op_percent=$op
gc_policy=$gc
sample=$sample
numa="
    if [[ -f $state/run.conf && $fresh == no ]]; then
        [[ $(cat "$state/run.conf") == "$settings" ]] || fail "Settings changed. Use a new output directory."
        [[ $(tail -n +2 "$state/inputs.csv") == "$(printf '%s\n' "${rows[@]}")" ]] || fail "Workloads changed"
    else
        echo "$settings" > "$state/run.conf"
        echo "name,group,file,format,logical_pages,warm_lines,measure_lines,sha256" > "$state/inputs.csv"
        printf '%s\n' "${rows[@]}" >> "$state/inputs.csv"
    fi
fi

# Wait for LiFT before starting either aligned tracker.
pids=()
wait_batch() {
    local pid
    for pid in "${pids[@]}"; do
        wait "$pid"
    done
    pids=()
    lift_pid=
}
stop_batch() {
    local pid
    for pid in $(jobs -pr); do
        kill "$pid" 2>/dev/null || true
    done
    wait
}
trap stop_batch EXIT
trap 'exit 130' INT TERM HUP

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
    [[ $sample == no || $pages == 262144 ]] || fail "Use a 1 GiB trace for --sample"

    lift_pid=
    for policy in "${policies[@]}"; do
        case $policy in
            LiFT)        placement=(tracker=3 classifier=1) ;;
            NoSep)       placement=(tracker=0 classifier=0) ;;
            Accurate)    placement=(tracker=0 classifier=1) ;;
            Chunk*)      placement=(tracker=1 classifier=1) ;;
            LRU*)        placement=(tracker=2 classifier=1) ;;
        esac
        options=("size=$((pages / 262144))" "${placement[@]}" "segment_mib=$segment"
                 "subsegment_mib=$subsegment" "op_percent=$op" "gc_policy=$gc")
        case $policy in
            *64) options+=(tier=64) ;;
            *16) options+=(tier=16) ;;
            *Aligned) options+=("matchfile=$dir/logs/LiFT.log") ;;
        esac
        if [[ $action == preview ]]; then
            echo "$name $policy ${options[*]}"
            continue
        fi

        log=$dir/logs/$policy.log
        if [[ $fresh == no && -s $log ]] && grep -q 'FTL writes: ' "$log"; then
            echo "$name $policy already complete"
            continue
        fi
        if [[ $policy == *-Aligned && -n $lift_pid ]]; then
            wait "$lift_pid"
            lift_pid=
        fi
        mkdir -p "$dir/logs"
        echo "Running $name $policy"
        "$scripts/../FEMU/benchmark/replay/ftl-replay" "${options[@]}" \
            "trace=$path" "format=$fmt" "warm=$warm" "measure=$measure" > "$log" 2>&1 &
        pids+=("$!")
        if [[ $policy == LiFT ]]; then
            lift_pid=$!
        fi
        if (( ${#pids[@]} == jobs )); then
            wait_batch
        fi
    done
    wait_batch
done
trap - EXIT INT TERM HUP

if [[ $action == run ]]; then
    python3 "$scripts/collect.py" "$output"
fi
