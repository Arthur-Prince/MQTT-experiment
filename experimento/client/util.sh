#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RESULTS_DIR="${ROOT_DIR}/results"

# ===========================
# CONFIGURAÇÃO CENTRAL
# Altere aqui apenas!
# ===========================
export BROKER_HOST="18.231.255.108"
export BROKER_PORT="1883"
export TOPIC="experimento"

# ============== utilidades ==============

# Ativa venv
activate_venv() {
  # shellcheck disable=SC1091
  source "${ROOT_DIR}/venv/bin/activate"
}

# Cria diretório de execução com timestamp
mk_run_dir() {
  local ts out
  ts="$(date +%Y%m%d-%H%M%S)"
  out="${RESULTS_DIR}/${ts}"
  mkdir -p "${out}"
  echo "${out}"
}

# Mata processos por nome
kill_by_name() {
  local name="${1:-}"
  [[ -n "$name" ]] || { echo "uso: kill_by_name <nome>"; return 1; }
  pgrep -f "$name" >/dev/null 2>&1 || { echo "nenhum processo encontrado: $name"; return 0; }
  pkill -9 -f "$name" || true
}

# Aguarda porta escutando
wait_port() {
  local port="${1:-${BROKER_PORT}}" timeout_s="${2:-10}"
  for _ in $(seq 1 "$timeout_s"); do
    if ss -ltn | awk '{print $4}' | grep -qE "(:|^)$port$"; then
      return 0
    fi
    sleep 1
  done
  echo "porta $port não abriu em ${timeout_s}s" >&2
  return 1
}



# Resumo final
summarize() {
  local outdir="$1"
  activate_venv
  python "${ROOT_DIR}/summarize_results.py" --outdir "$outdir"
}
