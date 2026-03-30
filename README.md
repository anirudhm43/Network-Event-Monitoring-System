# Network Event Monitoring System (C/UDP + HTTP Dashboard)

Distributed real-time network event monitoring system with client agents detecting actual network/system events and reporting to a central server via UDP. Includes a live interactive web dashboard.

## Architecture Overview

### 1. Event Classification
The system monitors five distinct event categories defined in `common.h`:
- **EVT_LINK_FAILURE** — NIC operstate status change
- **EVT_HIGH_LATENCY** — Ping RTT exceeds threshold (default 150ms)
- **EVT_PACKET_LOSS** — Ping loss% exceeds threshold (default 10%)
- **EVT_CPU_OVERLOAD** — CPU busy% exceeds threshold (default 75%)
- **EVT_UNKNOWN** — Unclassified event

Each event message carries severity (calculated proportionally based on how far the metric is past its threshold) and structured info strings.

### 2. Real Event Detection (client.c)

**Real data sources — not simulated:**
- **CPU Load**: Reads `/proc/stat` delta between sampling cycles to calculate actual CPU busy%
- **Network Latency**: Runs `ping -c 5 -W 1 <server_ip>` and parses avg RTT from output
- **Packet Loss**: Parses loss% from the same ping probe output
- **Link Status**: Reads `/sys/class/net/*/operstate` — fires if any non-loopback interface is "down"

**Severity calculation**: Proportional to overage beyond threshold (e.g., 90% CPU with 75% threshold = 60% severity)

### 3. Packet Loss Tolerance

Handled at the receiver side:
- **Server side**: Tracks sequence numbers per node and detects gaps (if `msg.seq > node->last_seq + 1`). Logs missing packets and continues running safely.
- **UDP transport**: Naturally tolerates dropped packets without connection teardown.

### 4. Edge Filtering

Client-side suppression of event storms:
- Maintains `edge_filter_t` array tracking last cycle each event type was sent
- If the same event type fires again within `DUPLICATE_WINDOW` (3 cycles), it's suppressed and logged as FILTERED
- Prevents flooding the server with redundant events

### 5. Aggregated Event Visualization — Two Views

**Terminal Dashboard** (server.c):
- Real-time refresh on every received event
- Per-node stats table: received count, missing count, packet loss%, last sequence number
- Scrolling ring buffer of the last 128 events with timestamps, node IDs, event types, severity, and info strings

**HTTP Web Dashboard** (dashboard.html):
- Accessible at `http://<server_ip>:8080`
- Three summary cards: total nodes, total events received, total packets missing
- Nodes table with individual loss% progress bars
- Color-coded live event feed (newest first), auto-updating every 2 seconds
- Fetches JSON from `/api/stats` endpoint (server.c HTTP thread)
- Dark theme, responsive design

### 6. Cross-Network Support

**Server** (server.c):
- Binds to `INADDR_ANY` (0.0.0.0) — ready to accept from any source
- No code changes needed

**Client** (client.c):
- Accepts real server IP address as command-line argument
- Three deployment options:
  1. **Same LAN**: Use server's 192.168.x.x LAN address
  2. **Different WiFi/WAN**: Port-forward UDP 9090 to server's router and use public WAN IP
  3. **Cloud**: Run server on free-tier cloud VM (AWS, GCP, Azure) and connect from anywhere

## Architecture Diagram

```
┌────────────────┐        UDP:9090        ┌──────────────────────────┐
│  Client Node A │ ─────────────────→     │   Server (UDP Listener)  │
│ (real detection)│  event_msg_t packets   │  + pthread HTTP Server   │
└────────────────┘                        │   (port 8080)            │
        ↓ (detects)                       ├──────────────────────────┤
   • CPU% in /proc/stat                   │  Shared Data (protected  │
   • Ping RTT/Loss                        │  by mutex):              │
   • NIC operstate                        │  • node_stat_t array     │
   • Edge-filtered duplicates             │  • log_entry_t ring[128] │
                                          └──────────────────────────┘
┌────────────────┐                                 ↓
│  Client Node B │ ─────────────────→  HTTP/JSON endpoint
└────────────────┘                     GET /api/stats
                                             ↓
                                       ┌─────────────┐
                                       │Web Dashboard│
                                       │(browser)    │
                                       └─────────────┘
```

## Folder Structure
```
Network-Event-Monitoring-System/
├─ Makefile                 (builds server/client with pthread support)
├─ README.md               (this file)
├─ HOW_TO_RUN.txt          (step-by-step deployment guide)
├─ Socket Programming-Guidelines_Rubrics.pdf
├─ dashboard.html          (standalone dark-theme web UI)
├─ certs/                  (CA/server/client certificates and keys)
├─ src/
│  ├─ common.h             (shared event_msg_t, event_type_t enum)
│  ├─ server.c             (UDP + HTTP server, dashboard JSON builder)
│  └─ client.c             (real event detection + edge filtering)
└─ bin/
  ├─ server                               (compiled server binary)
  ├─ client                               (compiled client binary)
  ├─ run_server_with_dtls_tunnel.sh      (DTLS server helper)
  └─ run_client_with_dtls_tunnel.sh      (DTLS client helper)
└─ scripts/
  └─ perf_eval.sh          (concurrent-client performance evaluation)
```

## Build
```bash
make clean && make
```
**Produces:**
- `bin/server` — Central monitoring server
- `bin/client` — Node agent (run on any machine)

## Quick Start

**Terminal 1 — Start server (same machine or LAN):**
```bash
./bin/server 9090
```
You'll see:
```
╔══════════════════════════════════════════════════════════╗
║      Network Event Monitoring Server  (UDP / POSIX)      ║
╚══════════════════════════════════════════════════════════╝
 Active nodes: 0     Web dashboard → http://localhost:8080
 ...
```

**Terminal 2+ — Start clients (can be on different machines on the LAN):**
```bash
./bin/client 192.168.1.42 9090 nodeA
./bin/client 192.168.1.42 9090 nodeB
```

Replace `192.168.1.42` with your server's actual LAN IP (find it with `ip addr show`).

**Browser — Open the web dashboard:**
```
http://<server_ip>:8080
```
Auto-refreshing every 2 seconds with live event feed and per-node loss statistics.

## DTLS (SSL over UDP) — Easy Mode (No C code changes)

> For rubric evaluation where secure communication is mandatory, run in this DTLS mode.

This project includes helper scripts to run the existing UDP app through a DTLS tunnel:

- `bin/run_server_with_dtls_tunnel.sh`
- `bin/run_client_with_dtls_tunnel.sh`

### 1) One-time setup (server machine)
```bash
sudo apt update
sudo apt install -y socat openssl
mkdir -p certs

# CA
openssl req -x509 -new -nodes -newkey rsa:2048 -days 3650 \
  -keyout certs/ca.key -out certs/ca.crt -subj "/CN=nems-ca"

# Server cert
openssl req -new -nodes -newkey rsa:2048 \
  -keyout certs/server.key -out certs/server.csr -subj "/CN=nems-server"
openssl x509 -req -in certs/server.csr -CA certs/ca.crt -CAkey certs/ca.key \
  -CAcreateserial -out certs/server.crt -days 365

# Client cert
openssl req -new -nodes -newkey rsa:2048 \
  -keyout certs/client.key -out certs/client.csr -subj "/CN=nems-client"
openssl x509 -req -in certs/client.csr -CA certs/ca.crt -CAkey certs/ca.key \
  -CAcreateserial -out certs/client.crt -days 365
```

### 2) Build binaries
```bash
make clean && make
chmod +x bin/server bin/client
chmod +x bin/run_server_with_dtls_tunnel.sh bin/run_client_with_dtls_tunnel.sh
```

### 3) Start server + DTLS tunnel (server machine)
```bash
./bin/run_server_with_dtls_tunnel.sh 9091 9090
```

- UDP app listens internally on `9091`
- DTLS tunnel listens externally on `9090`

### 4) Start client through DTLS tunnel (same machine test)
```bash
./bin/run_client_with_dtls_tunnel.sh 127.0.0.1 nodeA 9090 10090 10090
```

### 5) Start client from another machine

Copy these files from server `certs/` to client `certs/`:
- `ca.crt`
- `client.crt`
- `client.key`

Then run:
```bash
./bin/run_client_with_dtls_tunnel.sh <SERVER_IP> nodeA 9090 10090 10090
```

### 6) Open dashboard
```text
http://<server_ip>:8080
```

If no events appear, check firewall for UDP `9090` and ensure both DTLS scripts are running.

## Performance Evaluation (Deliverable)

Use the built-in benchmark helper to test under concurrent clients.

### UDP mode benchmark
```bash
./scripts/perf_eval.sh udp 5 20 127.0.0.1
```

### DTLS mode benchmark
(Keep DTLS server/client tunnel setup running first)
```bash
./scripts/perf_eval.sh dtls 5 20 127.0.0.1
```

Reported metrics include:
- active node count
- received event delta
- missing packet delta
- estimated throughput (events/sec)

Client logs are written under `/tmp/nems_perf/` for analysis.

## Rubric Mapping (Quick)

1. **Problem & Architecture**: This README sections + architecture diagram.
2. **Core Socket Implementation**: `src/server.c`, `src/client.c`, raw UDP/HTTP sockets.
3. **Feature Deliverable 1**: Event detection + multi-client + DTLS security mode.
4. **Performance Evaluation**: `scripts/perf_eval.sh` + metrics above.
5. **Optimization & Fixes**: Input validation, sequence-gap handling, duplicate suppression, thread-safe shared state.
6. **Final Demo Deliverable 2**: Full source + docs (`README.md`, `HOW_TO_RUN.txt`) + runnable scripts.

## See Also

- [HOW_TO_RUN.txt](HOW_TO_RUN.txt) — Detailed scenarios:
  - Same LAN / same WiFi
  - Different WiFi (port-forwarding)
  - Cloud VM deployment
  - Firewall configuration
  - Windows cross-compilation notes

## Configuration

Edit thresholds in `src/client.c`:
- `CPU_THRESHOLD` — % busy to trigger CPU_OVERLOAD (default: 75%)
- `LATENCY_THRESHOLD_MS` — ms avg RTT to trigger HIGH_LATENCY (default: 150ms)
- `LOSS_THRESHOLD_PCT` — % loss to trigger PACKET_LOSS (default: 10%)
- `EVENT_INTERVAL_MS` — how often client samples & probes (default: 3000ms)
- `DUPLICATE_WINDOW` — cycles within which to suppress duplicate events (default: 3)

## Key Features

✅ **Real-time monitoring** — Detects actual system/network metrics, not simulated random events
✅ **High availability** — Packet loss tolerance via sequence number tracking
✅ **Storm prevention** — Edge filtering suppresses redundant event floods
✅ **Multi-network** — Same LAN, different WiFi, or cloud – one config option change
✅ **Live dashboard** — Web-based terminal + JSON API for integration
✅ **Thread-safe** — Mutex-protected shared data between UDP and HTTP threads
✅ **Scalable** — Supports up to 64 concurrent nodes and 128-entry event ring buffer

## Technologies

- **Language**: C (C99 standard)
- **Protocols**: UDP (events), HTTP (dashboard)
- **Threading**: POSIX pthreads
- **Frontend**: Vanilla HTML/CSS/JS (no frameworks)
- **System calls**: /proc/stat, /sys/class/net, ping
