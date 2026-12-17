#!/bin/bash
set -euo pipefail

scripts=$(dirname "$(realpath "$0")")
results=${1:-"$(dirname "$scripts")/results/figure11"}
output=${2:-$results/breakdown.pdf}

if (( $# > 2 )) || [[ $output != *.pdf ]]; then
    echo "Usage: bash scripts/plot11.sh [RESULTS_DIR [OUTPUT.pdf]]" >&2
    exit 2
fi
if [[ ! -d $results ]]; then
    echo "Missing results directory: $results" >&2
    exit 1
fi

export MPLBACKEND=Agg
export MPLCONFIGDIR=${MPLCONFIGDIR:-$results/.matplotlib}
python3 "$scripts/plots/figure11.py" "$results" "$output"
