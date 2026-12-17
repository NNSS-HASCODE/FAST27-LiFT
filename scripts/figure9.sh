#!/bin/bash
set -euo pipefail

open_streams=(2 4 8 16 32)
budgets=(64 16 4)
JOBS=${JOBS:-4}
traces=${TRACES:-/mnt/data}
preview=no

while (( $# )); do
    case $1 in
        --trace-home) traces=$2; shift 2 ;;
        --preview) preview=yes; shift ;;
        -h|--help)
            echo "Usage: bash scripts/figure9.sh [--trace-home DIR] [--preview]"
            exit 0 ;;
        *) echo "Unknown argument: $1" >&2; exit 2 ;;
    esac
done

traces=$(realpath "$traces")
cd "$(dirname "$0")/.."
output=results/figure9

# Start the largest traces first and check the paths before a long run.
mapfile -t workloads < <(tail -n +2 scripts/figure9.csv | sort -t, -k6,6nr)
echo "${#workloads[@]} traces | ${open_streams[*]} streams | JOBS=$JOBS"
[[ $JOBS =~ ^[1-9][0-9]*$ && ${#workloads[@]} -gt 0 ]] || exit 1
paths=()
for row in "${workloads[@]}"; do
    IFS=, read -r _ _ path _ <<< "$row"
    trace=$traces/$path
    if [[ ! -r $trace ]]; then
        echo "Missing trace: $trace" >&2
        exit 1
    fi
    paths+=("$trace")
done
if [[ $preview == yes ]]; then
    exit 0
fi

if [[ ! -x ./accuracy/lfs_simulator ]]; then
    echo "Run 'bash scripts/build_accuracy.sh' first." >&2
    exit 1
fi

mkdir -p "$output"
echo "Results: $output"

# Only the two-stream experiment compares Chunk and LRU against LiFT.
run_trace() {
    local row=$1 trace=$2
    local id format group pages streams dir peak rate
    local options=()
    IFS=, read -r format id _ group pages _ <<< "$row"
    id=${group:0:1}$id

    for streams in "${open_streams[@]}"; do
        dir=$output/$id/$streams
        if [[ ! -s $dir/lift/metrics.csv || ! -s $dir/lift/quantiles.csv ]]; then
            echo "$id $streams streams lift"
            ./accuracy/lfs_simulator --trace "$trace" --format "$format" --pages "$pages" \
                --streams "$streams" --segment-mib 128 --subsegment-mib 32 --gc-policy cost-benefit \
                --tracker lift --output-mode summary --output "$dir/lift" > /dev/null
        fi
        if (( streams != 2 )) || [[ -s $dir/all/metrics.csv && -s $dir/all/quantiles.csv ]]; then
            continue
        fi

        peak=$(awk -F, '$1 == "LiFT" {print $10}' "$dir/lift/metrics.csv")
        for rate in "${budgets[@]}"; do
            options+=(--budget-mib-per-tib "$rate")
        done
        echo "$id 2 streams all"
        ./accuracy/lfs_simulator --trace "$trace" --format "$format" --pages "$pages" \
            --streams 2 --segment-mib 128 --subsegment-mib 32 --gc-policy cost-benefit \
            --tracker all "${options[@]}" --aligned-bytes "$peak" \
            --output-mode summary --output "$dir/all" > /dev/null
    done
}

# Each worker processes one trace at a time.
set -m
stop_workers() {
    local pid
    for pid in $(jobs -pr); do
        kill -- "-$pid" 2>/dev/null || true
    done
    wait
}
trap stop_workers EXIT
trap 'exit 130' INT TERM HUP
workers=()
for ((i=0; i<JOBS && i<${#workloads[@]}; i++)); do
    (
        for ((j=i; j<${#workloads[@]}; j+=JOBS)); do
            run_trace "${workloads[j]}" "${paths[j]}"
        done
    ) &
    workers+=("$!")
done
for pid in "${workers[@]}"; do
    wait "$pid"
done
trap - EXIT INT TERM HUP
set +m

python3 scripts/accuracy_report.py --batch "$output" scripts/figure9.csv "${budgets[@]}"
