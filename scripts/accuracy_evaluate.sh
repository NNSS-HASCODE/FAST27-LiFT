#!/bin/bash
set -euo pipefail

if [[ $# != 1 || ${1:-} == --help ]]; then
    echo "Usage: bash scripts/accuracy_evaluate.sh TRACE.csv"
    echo "Example: bash scripts/accuracy_evaluate.sh /mnt/data/alibaba/470.csv"
    [[ ${1:-} == --help ]] && exit 0
    exit 2
fi

if [[ ! -f $1 || ! -r $1 ]]; then
    echo "Cannot read trace: $1" >&2
    exit 1
fi
trace=$(realpath -- "$1")
path=$(basename "$(dirname "$trace")")/$(basename "$trace")
cd "$(dirname "$0")/.."

row=$(awk -F, -v path="$path" '$3 == path {print; exit}' scripts/figure9.csv FEMU/benchmark/figure12.csv)
if [[ -z $row ]]; then
    echo "Unknown trace: $trace" >&2
    exit 1
fi
IFS=, read -r format id _ group pages _ <<< "$row"
name=$id
if [[ $group == Alibaba || $group == Tencent ]]; then
    name=${group:0:1}$id
fi
budgets=(64 16 4)
out=results/accuracy/$name/.replay

if [[ ! -x ./accuracy/lfs_simulator ]]; then
    echo "Run 'bash scripts/build_accuracy.sh' first." >&2
    exit 1
fi

echo "Trace: $name ($group) | 2 streams | Cost-Benefit GC"

# Use LiFT's peak memory for the aligned baselines.
echo "[1/2] Measuring LiFT peak memory..."
./accuracy/lfs_simulator --trace "$trace" --format "$format" --pages "$pages" \
    --streams 2 --segment-mib 128 --subsegment-mib 32 \
    --gc-policy cost-benefit \
    --tracker lift --output-mode summary --output "$out/lift" > /dev/null

# Read LiFT's peak metadata cost from the simulator output.
peak=$(awk -F, '$1 == "LiFT" {print $10}' "$out/lift/metrics.csv")
echo "Memory budgets: ${budgets[*]} MiB/TiB | Aligned: $peak bytes"

options=()
for rate in "${budgets[@]}"; do
    options+=(--budget-mib-per-tib "$rate")
done

echo "[2/2] Running Accurate, LiFT, Chunk and LRU..."
./accuracy/lfs_simulator --trace "$trace" --format "$format" --pages "$pages" \
    --streams 2 --segment-mib 128 --subsegment-mib 32 --gc-policy cost-benefit \
    --tracker all "${options[@]}" --aligned-bytes "$peak" --output "$out/all" > /dev/null

python3 scripts/accuracy_report.py "$out" "$name" "$pages" "${budgets[@]}"

unlink "$out/all/uid.csv"
for tracker in lift all; do
    unlink "$out/$tracker/metrics.csv"
    unlink "$out/$tracker/quantiles.csv"
    rmdir "$out/$tracker"
done
rmdir "$out"
