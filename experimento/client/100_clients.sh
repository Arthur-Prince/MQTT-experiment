#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck disable=SC1091
source "${ROOT_DIR}/util.sh"

activate_venv

RUN_DIR="$(mk_run_dir)"
export RUN_DIR

# wait_port "${BROKER_PORT:-1883}" 10

N_MSGS=3000
RATE=50
PAYLOAD=100
BUFFER=3

PROC=1
SUBS=99
DURATION="$(awk -v n="$N_MSGS" -v r="$RATE" -v b="$BUFFER" 'BEGIN{print (n/r)+b}')"

echo "[RUN] dir=${RUN_DIR}"
echo "[RUN] subs: 1 processo com ${SUBS} (dur=${DURATION}s)"
python "${ROOT_DIR}/mqtt_subs_process.py" --process-id "${PROC}" --n-subs "${SUBS}" --duration "${DURATION}" --outdir "${RUN_DIR}" &
SUBS_PID=$!

sleep 10
python "${ROOT_DIR}/mqtt_pub.py" --n-msgs "${N_MSGS}" --rate "${RATE}" --payload-bytes "${PAYLOAD}" --outdir "${RUN_DIR}" --run-id "100"

wait "${SUBS_PID}"
summarize "${RUN_DIR}"
