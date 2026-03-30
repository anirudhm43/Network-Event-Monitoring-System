#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

UDP_APP_PORT="${1:-9091}"
DTLS_PUBLIC_PORT="${2:-9090}"

if [[ ! -x ./bin/server ]]; then
  echo "[error] ./bin/server not found. Build first: make" >&2
  exit 1
fi

for f in certs/server.crt certs/server.key certs/ca.crt; do
  if [[ ! -f "$f" ]]; then
    echo "[error] Missing $f" >&2
    exit 1
  fi
done

if ! command -v socat >/dev/null 2>&1; then
  echo "[error] socat is not installed. Install: sudo apt install socat" >&2
  exit 1
fi

echo "[info] Starting application server: UDP ${UDP_APP_PORT}"
./bin/server "$UDP_APP_PORT" &
APP_PID=$!

cleanup() {
  echo "[info] Stopping app server (pid=${APP_PID})"
  kill "$APP_PID" 2>/dev/null || true
}
trap cleanup EXIT INT TERM

echo "[info] Starting DTLS server tunnel: UDP ${DTLS_PUBLIC_PORT} -> 127.0.0.1:${UDP_APP_PORT}"
exec socat -d -d OPENSSL-DTLS-SERVER:${DTLS_PUBLIC_PORT},reuseaddr,fork,cert=certs/server.crt,key=certs/server.key,cafile=certs/ca.crt,verify=1 UDP:127.0.0.1:${UDP_APP_PORT}
