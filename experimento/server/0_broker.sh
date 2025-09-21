#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/util.sh"

IFACE="$(resolve_iface "${1:-}")"   # "local" -> lo, senão eth0 (ou $IFACE exportado)
run_bench_interactive "0-broker" "./broker 1883" "$IFACE"
