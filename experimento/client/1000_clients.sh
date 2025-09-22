#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck disable=SC1091
source "${ROOT_DIR}/util.sh"

activate_venv

RUN_DIR="$(mk_run_dir)"
export RUN_DIR

# wait_port "${BROKER_PORT:-1883}" 10

N_MSGS=300
RATE=5
PAYLOAD=100
BUFFER=5

declare -a PROCS_SPECS=()
for p in $(seq 1 9); do PROCS_SPECS+=("$p:100"); done
PROCS_SPECS+=("10:100")

DURATION="$(awk -v n="$N_MSGS" -v r="$RATE" -v b="$BUFFER" 'BEGIN{print (n/r)+b}')"

echo "[RUN] dir=${RUN_DIR}"
echo "[RUN] subs: 10 processos (9x100 + 1x99) (dur=${DURATION}s)"
pids=()
for spec in "${PROCS_SPECS[@]}"; do
  IFS=: read -r pid nsubs <<<"$spec"
  python "${ROOT_DIR}/mqtt_subs_process.py" --process-id "${pid}" --n-subs "${nsubs}" --duration "${DURATION}" --outdir "${RUN_DIR}" &
  pids+=("$!")
done


sleep 20
python "${ROOT_DIR}/mqtt_pub.py" --n-msgs "${N_MSGS}" --rate "${RATE}" --payload-bytes "${PAYLOAD}" --outdir "${RUN_DIR}" --run-id "1000"

for p in "${pids[@]}"; do wait "$p"; done
summarize "${RUN_DIR}"
