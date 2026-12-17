#!/bin/bash
set -euo pipefail

traces=${TRACES:-/mnt/data}
action=--run

while (( $# )); do
    case $1 in
        --trace-home) traces=$2; shift 2 ;;
        --preview) action=--preview; shift ;;
        -h|--help)
            echo "Usage: bash scripts/figure12.sh [--trace-home DIR] [--preview]"
            exit 0 ;;
        *) echo "Unknown argument: $1" >&2; exit 2 ;;
    esac
done

traces=$(realpath "$traces")
cd "$(dirname "$0")/.."

# Run every tracker on each workload, one VM at a time.
exec bash scripts/vm_evaluate.sh --manifest FEMU/benchmark/figure12.csv \
    --trace-home "$traces" --tracker all --output results/figure12 --guest-device /dev/nvme0n1 "$action"
