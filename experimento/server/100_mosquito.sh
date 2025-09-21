#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/util.sh"

# Carga: encerra após 10s sem tráfego (clientes em outra máquina)
IFACE="$(resolve_iface "${1:-}")"
run_bench "100-mosquitto" "mosquitto -p 1883 -v" "$IFACE"
