#!/bin/bash
set -euo pipefail

scripts=$(dirname "$(realpath "$0")")
results=${1:-"$(dirname "$scripts")/results/figure12"}
output=${2:-$results/performance.pdf}

if (( $# > 2 )) || [[ $output != *.pdf ]]; then
    echo "Usage: bash scripts/plot12.sh [RESULTS_DIR [OUTPUT.pdf]]" >&2
    exit 2
fi
if [[ ! -d $results ]]; then
    echo "Missing results directory: $results" >&2
    exit 1
fi

export MPLBACKEND=Agg
export MPLCONFIGDIR=${MPLCONFIGDIR:-$results/.matplotlib}
python3 "$scripts/plots/figure12.py" "$results" "$output"
