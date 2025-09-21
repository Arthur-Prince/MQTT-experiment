#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/util.sh"

# Idle: mede por DURATION (padrão 30s) e encerra
IFACE="$(resolve_iface "${1:-}")"
run_bench "0-mosquitto" "mosquitto -p 1883 -v" "$IFACE"