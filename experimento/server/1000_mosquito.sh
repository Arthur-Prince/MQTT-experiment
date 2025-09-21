#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/util.sh"

IFACE="$(resolve_iface "${1:-}")"
run_bench "1000-mosquitto" "mosquitto -p 1883 -v" "$IFACE"
