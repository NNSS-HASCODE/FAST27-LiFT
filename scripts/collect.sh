#!/bin/bash
set -euo pipefail

if (( $# != 1 )); then
    echo "Usage: $0 RESULTS_DIRECTORY" >&2
    exit 2
fi

python3 "$(dirname "$0")/collect.py" "$1"
