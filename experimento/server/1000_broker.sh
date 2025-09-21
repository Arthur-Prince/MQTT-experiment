#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/util.sh"

IFACE="$(resolve_iface "${1:-}")"
run_bench_interactive "1000-broker" "./broker 1883" "$IFACE"
