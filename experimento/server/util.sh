#!/usr/bin/env bash
set -euo pipefail

# ========= Helpers =========

# Retorna todos os PIDs descendentes (inclui o próprio root)
list_descendants() {
  local root="$1"
  local queue=("$root")
  local all=()
  local cur
  while ((${#queue[@]})); do
    cur="${queue[0]}"; queue=("${queue[@]:1}")
    all+=("$cur")
    # filhos diretos do 'cur'
    while IFS= read -r child; do
      [[ -n "$child" ]] && queue+=("$child")
    done < <(ps -o pid= --ppid "$cur" 2>/dev/null | awk '{print $1}')
  done
  printf '%s\n' "${all[@]}"
}

# Mata um processo e toda a árvore (TERM -> grace -> KILL)
kill_tree() {
  local root="$1" grace="${2:-0.4}"
  mapfile -t pids < <(list_descendants "$root" | tac) || true  # tac: mata folhas primeiro
  if ((${#pids[@]})); then
    kill -TERM "${pids[@]}" 2>/dev/null || true
    sleep "$grace"
    # ainda vivos?
    local still=()
    for p in "${pids[@]}"; do
      kill -0 "$p" 2>/dev/null && still+=("$p")
    done
    ((${#still[@]})) && kill -KILL "${still[@]}" 2>/dev/null || true
  fi
}

# Decide interface
resolve_iface() {
  # se pediram "local", use loopback
  if [[ "${1:-}" == "local" ]]; then
    echo "lo"
    return
  fi

  # se IFACE estiver setada, respeite
  if [[ -n "${IFACE:-}" ]]; then
    echo "$IFACE"
    return
  fi

  # tenta detectar a interface de saída (default route)
  local dev=""
  dev="$(ip -o route get 1.1.1.1 2>/dev/null \
        | awk '{for(i=1;i<=NF;i++) if ($i=="dev"){print $(i+1); exit}}')"
  if [[ -n "$dev" ]]; then
    echo "$dev"
    return
  fi

  # fallback antigo
  echo "eth0"
}


# ========= Bench interativo =========

# Fluxo:
#  1) Sobe broker
#  2) Inicia coletores (cpu.csv, net.csv)
#  3) Espera ENTER (ou Ctrl+C)
#  4) Finaliza coletores e broker (pai + filhos) e gera summary.csv
run_bench_interactive() {
  local label="$1"          # ex.: 0-broker | 100-broker | 1000-broker
  local broker_cmd="$2"     # ex.: "mosquitto -p 1883 -v" ou "./broker 1883"
  local iface="${3:-$(resolve_iface)}"
  local RUN_SECONDS="${RUN_SECONDS:-90}"

  local PORT="${PORT:-1883}"
  local SAMPLE_SEC="${SAMPLE_SEC:-1}"
  local NICE="${NICE:-19}"
  local PIN_CPU="${PIN_CPU:-}"
  local RESULTS_DIR="${RESULTS_DIR:-./results}"

  command -v ifstat >/dev/null || { echo "precisa de ifstat (sudo apt-get install -y ifstat)"; exit 1; }

  local ts out
  ts="$(date +%Y%m%d_%H%M%S)"
  out="$RESULTS_DIR/${ts}-${label}"
  mkdir -p "$out"

  {
    echo "timestamp=$(date -Is)"
    echo "label=$label"
    echo "iface=$iface"
    echo "port=$PORT"
    echo "broker_cmd=$broker_cmd"
    echo "run_seconds=$RUN_SECONDS"
    uname -a | sed 's/^/kernel= /'
    lscpu 2>/dev/null | sed 's/^/lscpu: /' || true
  } > "$out/env.txt"

  # Se o comando começa com "mosquitto", decida de onde virá a config
  if [[ "$broker_cmd" =~ ^mosquitto ]]; then
    if [[ "${USE_SYSTEM_MOSQ:-1}" == "1" && -r /etc/mosquitto/mosquitto.conf ]]; then
      # Usa a config do sistema
      broker_cmd="mosquitto -c /etc/mosquitto/mosquitto.conf -v"
    else
      # Fallback: expõe na rede sem criar arquivo (inline)
      broker_cmd="mosquitto -v -c <(printf '%s\n' \
        "listener $PORT 0.0.0.0" \
        "allow_anonymous true" \
        "persistence false" \
        "log_type all" \
      )"
    fi
  fi


  echo "==> Iniciando broker: $broker_cmd"

  if [[ -n "$PIN_CPU" ]]; then
    bash -lc "exec nice -n $NICE taskset -c $PIN_CPU $broker_cmd" >"$out/broker.log" 2>&1 &
  else
    bash -lc "exec nice -n $NICE $broker_cmd" >"$out/broker.log" 2>&1 &
  fi

  local BROKER_PID=$!
  echo "$BROKER_PID" > "$out/broker.pid"

  # Espera porta abrir (até 5s)
  for _ in {1..50}; do
    ss -ltn "sport = :$PORT" | grep -q ":$PORT" && break
    sleep 0.1
  done

  echo "ts,cpu_usr,cpu_sys,cpu_total" > "$out/cpu.csv"
  echo "ts,rx_kBps,tx_kBps"           > "$out/net.csv"

  local start_ts; start_ts=$(date +%s)
  echo "$start_ts" > "$out/run_started_at.txt"

  # CPU (preferir cgroup v2; fallback para ps)
  (
    export LC_ALL=C
    local end_at=$(( start_ts + RUN_SECONDS ))

    # Descobre o caminho do cgroup do broker (v2)
    local cgrel
    cgrel="$(awk -F: '{print $3}' "/proc/$BROKER_PID/cgroup" 2>/dev/null | head -n1)"
    local cgdir="/sys/fs/cgroup${cgrel:-/}"

    # função: lê campos do cpu.stat (v2)
    cg_read() {
      local f="$1/cpu.stat"
      local u s t
      u=$(awk '$1=="user_usec"{print $2}' "$f" 2>/dev/null)
      s=$(awk '$1=="system_usec"{print $2}' "$f" 2>/dev/null)
      if [[ -z "$u" && -z "$s" ]]; then
        t=$(awk '$1=="usage_usec"{print $2}' "$f" 2>/dev/null)
        echo "0 0 ${t:-0}"
      else
        t=$(( (${u:-0}) + (${s:-0}) ))
        echo "${u:-0} ${s:-0} $t"
      fi
    }

    local have_cg=0
    [[ -r "$cgdir/cpu.stat" ]] && have_cg=1

    local ncpu
    ncpu=$(getconf _NPROCESSORS_ONLN 2>/dev/null || nproc 2>/dev/null || echo 1)

    # semente inicial ANTES do while: leia counters e durma 1 período
    # semente inicial ANTES do while: leia counters e durma 1 período
read prev_user prev_sys prev_tot < <(cg_read "$cgdir")
# prev_ts não vai ser usado se fixarmos wall
sleep "$SAMPLE_SEC"

# -> NOVO: escolha de escala e uso de wall fixo
: "${SCALE:=top}"          # 'top' = 100% == 1 vCPU (igual monitor)
: "${USE_FIXED_WALL:=1}"   # 1 = usa SAMPLE_SEC como 'wall'

while : ; do
  local now_s=$(date +%s)
  (( now_s >= end_at )) && break

  # leitura atual
  local cur_user cur_sys cur_tot
  read cur_user cur_sys cur_tot < <(cg_read "$cgdir")

  # deltas (µs)
  local du=$(( cur_user - prev_user ))
  local ds=$(( cur_sys  - prev_sys  ))
  local dt=$(( cur_tot  - prev_tot  ))

  # -> NOVO: parede (segundos)
  local wall
  if [[ "$USE_FIXED_WALL" == "1" ]]; then
    wall="$SAMPLE_SEC"
  else
    # fallback monotônico, se quiser comparar
    local cur_wall prev_ts
    cur_wall=$(cut -d' ' -f1 /proc/uptime)
    wall=$(awk -v a="$cur_wall" -v b="${prev_ts:-$cur_wall}" 'BEGIN{printf "%.6f",(a-b)}')
    wall=$(awk -v w="$wall" -v s="$SAMPLE_SEC" 'BEGIN{printf "%.6f",(w>0.01?w:s)}')
    prev_ts="$cur_wall"
  fi

  # %CPU
  local pc_user pc_sys pc_tot
  if [[ "$SCALE" == "top" ]]; then
    # estilo top/monitor: 100% = 1 vCPU cheia
    pc_user=$(awk -v x="$du" -v w="$wall" 'BEGIN{printf "%.3f", (x/1e6)/w*100}')
    pc_sys=$(awk  -v x="$ds" -v w="$wall" 'BEGIN{printf "%.3f", (x/1e6)/w*100}')
    pc_tot=$(awk  -v x="$dt" -v w="$wall" 'BEGIN{printf "%.3f", (x/1e6)/w*100}')
  else
    # % da máquina inteira: 100% = todas as vCPUs cheias
    local ncpu
    ncpu=$(getconf _NPROCESSORS_ONLN 2>/dev/null || nproc 2>/dev/null || echo 1)
    pc_user=$(awk -v x="$du" -v w="$wall" -v n="$ncpu" 'BEGIN{printf "%.3f", (x/1e6)/(w*n)*100}')
    pc_sys=$(awk  -v x="$ds" -v w="$wall" -v n="$ncpu" 'BEGIN{printf "%.3f", (x/1e6)/(w*n)*100}')
    pc_tot=$(awk  -v x="$dt" -v w="$wall" -v n="$ncpu" 'BEGIN{printf "%.3f", (x/1e6)/(w*n)*100}')
  fi

  echo "$now_s,$pc_user,$pc_sys,$pc_tot"

  # atualiza estado
  prev_user=$cur_user; prev_sys=$cur_sys; prev_tot=$cur_tot

  sleep "$SAMPLE_SEC"
done

  ) >> "$out/cpu.csv" &
  local PID_CPU_LOOP=$!

  # Rede (interface inteira)
  LC_ALL=C ifstat -i "$iface" "$SAMPLE_SEC" \
  | awk -v OFS=',' -v out="$out/net.csv" -v till=$((start_ts + RUN_SECONDS)) '
      /^[[:space:]]*[0-9.]+[[:space:]]+[0-9.]+[[:space:]]*$/ {
        cmd="date +%s"; cmd | getline now; close(cmd);
        if (now >= till) { exit 0 }
        print now, $1, $2 >> out; fflush(out)
      }' &
  local PID_IFSTAT=$!

  # Espera a janela acabar
  sleep "$RUN_SECONDS"

  # Marca fim e encerra
  local ended_ts; ended_ts=$(date +%s)
  echo "$ended_ts" > "$out/run_ended_at.txt"

  kill "$PID_CPU_LOOP" "$PID_IFSTAT" 2>/dev/null || true
  wait "$PID_CPU_LOOP" "$PID_IFSTAT" 2>/dev/null || true

  # Mata broker + filhos
  kill_tree "$BROKER_PID" 0.4

  # summary.csv
  {
    set +e
    read cpu_avg cpu_max cpu_min < <(
      awk -F, 'NR>1{n++; s+=$4; if(n==1||$4>max)max=$4; if(n==1||$4<min)min=$4}
               END{ if(n) printf "%.3f %.3f %.3f", s/n, max, min; else print "NA NA NA" }' "$out/cpu.csv" 2>/dev/null
    )
    read rx_avg rx_max rx_min < <(
      awk -F, 'NR>1{n++; s+=$2; if(n==1||$2>max)max=$2; if(n==1||$2<min)min=$2}
               END{ if(n) printf "%.3f %.3f %.3f", s/n, max, min; else print "NA NA NA" }' "$out/net.csv" 2>/dev/null
    )
    read tx_avg tx_max tx_min < <(
      awk -F, 'NR>1{n++; s+=$3; if(n==1||$3>max)max=$3; if(n==1||$3<min)min=$3}
               END{ if(n) printf "%.3f %.3f %.3f", s/n, max, min; else print "NA NA NA" }' "$out/net.csv" 2>/dev/null
    )
    set -e
    {
      echo "run_started_at,$start_ts"
      echo "run_ended_at,$ended_ts"
      echo "end_reason,fixed_window"
      echo "cpu_total_avg,${cpu_avg:-NA}"
      echo "cpu_total_max,${cpu_max:-NA}"
      echo "cpu_total_min,${cpu_min:-NA}"
      echo "rx_kBps_avg,${rx_avg:-NA}"
      echo "rx_kBps_max,${rx_max:-NA}"
      echo "rx_kBps_min,${rx_min:-NA}"
      echo "tx_kBps_avg,${tx_avg:-NA}"
      echo "tx_kBps_max,${tx_max:-NA}"
      echo "tx_kBps_min,${tx_min:-NA}"
    } > "$out/summary.csv"
  }

  echo "✅ Resultados em: $out"
  echo "   (env.txt, broker.log, cpu.csv, net.csv, summary.csv)"
}

# Retrocompatibilidade: se alguém ainda chamar run_bench, redireciona
run_bench() { run_bench_interactive "$@"; }
