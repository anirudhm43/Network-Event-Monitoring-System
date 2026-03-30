#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

MODE="${1:-udp}"                 # udp | dtls
CLIENT_COUNT="${2:-5}"           # concurrent clients
DURATION_SEC="${3:-20}"          # run time per client
SERVER_IP="${4:-127.0.0.1}"
FORCE_CPU="${FORCE_CPU:-1}"      # 1 = force CPU overload events for repeatable benchmark

if [[ ! -x ./bin/client ]]; then
  echo "[error] ./bin/client not found. Build first: make"
  exit 1
fi

if [[ "$MODE" != "udp" && "$MODE" != "dtls" ]]; then
  echo "Usage: $0 [udp|dtls] [client_count] [duration_sec] [server_ip]"
  exit 1
fi

if ! [[ "$CLIENT_COUNT" =~ ^[0-9]+$ ]] || ! [[ "$DURATION_SEC" =~ ^[0-9]+$ ]]; then
  echo "[error] client_count and duration_sec must be integers"
  exit 1
fi

if ! command -v curl >/dev/null 2>&1; then
  echo "[error] curl is required"
  exit 1
fi

APP_PORT=9091
TARGET_HOST="$SERVER_IP"
if [[ "$MODE" == "dtls" ]]; then
  # In DTLS mode the app client should send to the local UDP listener created by the DTLS client tunnel.
  TARGET_HOST="127.0.0.1"
  APP_PORT=10090
fi

API_HOST="${API_HOST:-127.0.0.1}"
API_URL="http://${API_HOST}:8080/api/stats"
LOG_DIR="/tmp/nems_perf"
mkdir -p "$LOG_DIR"
rm -f "$LOG_DIR"/perf-node-*.log

read_stats() {
  local label="$1"
  local raw
  raw="$(curl -s "$API_URL")"
  python3 - "$label" "$raw" <<'PY'
import json,sys
label=sys.argv[1]
raw=sys.argv[2]
try:
    d=json.loads(raw)
    print(label, d.get('node_count',0), d.get('total_received',0), d.get('total_missing',0))
except Exception:
    print(label, 0, 0, 0)
PY
}

echo "[perf] mode=$MODE clients=$CLIENT_COUNT duration=${DURATION_SEC}s server_ip=$SERVER_IP app_port=$APP_PORT"
echo "[perf] api_url=$API_URL force_cpu=$FORCE_CPU"

if [[ "$MODE" == "dtls" ]]; then
  if ! pgrep -f "UDP4-LISTEN:${APP_PORT}" >/dev/null 2>&1; then
    echo "[error] DTLS mode selected but local DTLS client tunnel is not running on UDP ${APP_PORT}."
    echo "        Start: ./bin/run_client_with_dtls_tunnel.sh <server_ip> <node_id> 9090 ${APP_PORT} ${APP_PORT} nems-server"
    exit 1
  fi
fi

before_line="$(read_stats BEFORE)"
read -r _ before_nodes before_recv before_miss <<<"$before_line"

echo "[perf] baseline: nodes=$before_nodes recv=$before_recv miss=$before_miss"

declare -a pids=()

cleanup_stress() {
  if [[ -f "$LOG_DIR/.stress_pids" ]]; then
    xargs -r kill < "$LOG_DIR/.stress_pids" 2>/dev/null || true
    rm -f "$LOG_DIR/.stress_pids"
  fi
}
trap cleanup_stress EXIT INT TERM

if [[ "$FORCE_CPU" == "1" ]]; then
  N=$(nproc 2>/dev/null || echo 2)
  echo "[perf] forcing CPU load with $N workers to trigger reproducible events"
  for _ in $(seq 1 "$N"); do
    yes >/dev/null &
    echo $! >> "$LOG_DIR/.stress_pids"
  done
  sleep 1
fi

for i in $(seq 1 "$CLIENT_COUNT"); do
  node_id="perf-node-$i"
  timeout "${DURATION_SEC}s" stdbuf -oL -eL ./bin/client "$TARGET_HOST" "$APP_PORT" "$node_id" >"$LOG_DIR/$node_id.log" 2>&1 &
  pids+=("$!")
done

for p in "${pids[@]}"; do
  wait "$p" || true
done

cleanup_stress

after_line="$(read_stats AFTER)"
read -r _ after_nodes after_recv after_miss <<<"$after_line"

delta_recv=$((after_recv - before_recv))
delta_miss=$((after_miss - before_miss))
throughput=0
if [[ "$DURATION_SEC" -gt 0 ]]; then
  throughput=$(awk -v d="$delta_recv" -v t="$DURATION_SEC" 'BEGIN { printf "%.2f", (t>0?d/t:0) }')
fi

echo "[perf] result:"
echo "  nodes_now          : $after_nodes"
echo "  events_received    : +$delta_recv"
echo "  packets_missing    : +$delta_miss"
echo "  throughput_est(ev/s): $throughput"
echo "  client_logs        : $LOG_DIR"

echo "[perf] sample tail (client 1):"
tail -n 12 "$LOG_DIR/perf-node-1.log" 2>/dev/null || true
