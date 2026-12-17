#!/bin/bash
set -euo pipefail

scripts=$(dirname "$(realpath "$0")")
exec python3 "$scripts/sensitivity_study.py" 10 "$@"
