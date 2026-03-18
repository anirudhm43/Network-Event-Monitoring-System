# Network Event Monitoring System (C/UDP)

Mini project for Computer Networks. Distributed client nodes report network events to a central monitoring server using UDP sockets.

## Folder Structure
```
cnproject/
├─ Makefile
├─ README.md
└─ src/
   ├─ common.h
   ├─ server.c
   └─ client.c
```

## Build
```bash
make
```

## Run
Start the server (listens on UDP port 9090 by default):
```bash
./bin/server 9090
```

Start one or more clients (each client simulates events):
```bash
./bin/client 127.0.0.1 9090 nodeA
./bin/client 127.0.0.1 9090 nodeB
```

## Notes
- Clients detect events in real time (simulated with periodic random checks).
- Clients perform **edge filtering** to avoid sending duplicate/irrelevant events.
- UDP packet loss is tolerated (server logs gaps and continues without crashing).
- Server aggregates and prints a live summary of events.

## Test Ideas
- Run multiple clients at different rates (change `EVENT_INTERVAL_MS` in `client.c`).
- Kill and restart a client to see missing events logged by the server.
- Run client with `LOSS_SIM_PCT` set higher to simulate packet drops.
