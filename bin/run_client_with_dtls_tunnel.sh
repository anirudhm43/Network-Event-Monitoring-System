#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

if [[ $# -lt 2 ]]; then
  echo "Usage: $0 <server_ip_or_host> <node_id> [server_dtls_port=9090] [local_udp_port=10090] [app_target_port=10090] [expected_cn=nems-server]" >&2
  exit 1
fi

SERVER_HOST="$1"
NODE_ID="$2"
SERVER_DTLS_PORT="${3:-9090}"
LOCAL_UDP_PORT="${4:-10090}"
APP_TARGET_PORT="${5:-10090}"
EXPECTED_CN="${6:-nems-server}"

if [[ ! -x ./bin/client ]]; then
  echo "[error] ./bin/client not found. Build first: make" >&2
  exit 1
fi

for f in certs/client.crt certs/client.key certs/ca.crt; do
  if [[ ! -f "$f" ]]; then
    echo "[error] Missing $f" >&2
    exit 1
  fi
done

if ! command -v socat >/dev/null 2>&1; then
  echo "[error] socat is not installed. Install: sudo apt install socat" >&2
  exit 1
fi

echo "[info] Starting DTLS client tunnel: 127.0.0.1:${LOCAL_UDP_PORT} -> ${SERVER_HOST}:${SERVER_DTLS_PORT}"
socat -d -d UDP4-LISTEN:${LOCAL_UDP_PORT},reuseaddr,fork OPENSSL-DTLS-CLIENT:${SERVER_HOST}:${SERVER_DTLS_PORT},cert=certs/client.crt,key=certs/client.key,cafile=certs/ca.crt,verify=1,commonname=${EXPECTED_CN} &
TUNNEL_PID=$!

cleanup() {
  echo "[info] Stopping tunnel (pid=${TUNNEL_PID})"
  kill "$TUNNEL_PID" 2>/dev/null || true
}
trap cleanup EXIT INT TERM

echo "[info] Starting client app -> 127.0.0.1:${APP_TARGET_PORT} (node=${NODE_ID})"
exec ./bin/client 127.0.0.1 "$APP_TARGET_PORT" "$NODE_ID"
