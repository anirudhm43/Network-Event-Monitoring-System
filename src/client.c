/*
 * client.c  —  Network Event Monitor Agent
 *
 * Detects REAL network and system events:
 *   EVT_LINK_FAILURE  : a NIC other than loopback shows operstate=down
 *   EVT_HIGH_LATENCY  : avg ping RTT to server exceeds LATENCY_THRESHOLD_MS
 *   EVT_PACKET_LOSS   : ping loss% to server exceeds LOSS_THRESHOLD_PCT
 *   EVT_CPU_OVERLOAD  : /proc/stat CPU busy% exceeds CPU_THRESHOLD
 *
 * Works across networks — just pass the server's real LAN/public IP.
 */

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "common.h"

/* ── tunables ───────────────────────────────────────────────────────────── */

#define EVENT_INTERVAL_MS    3000   /* how often we sample & possibly send   */
#define CPU_THRESHOLD        75.0f  /* % busy — triggers CPU_OVERLOAD        */
#define LATENCY_THRESHOLD_MS 150.0f /* ms avg RTT — triggers HIGH_LATENCY    */
#define LOSS_THRESHOLD_PCT   10.0f  /* % loss  — triggers PACKET_LOSS        */
#define PING_COUNT           5      /* pings per probe                       */
#define DUPLICATE_WINDOW     3      /* suppress same event within N cycles   */

/* ── edge-filter state ──────────────────────────────────────────────────── */

typedef struct {
    event_type_t type;
    int          last_sent_cycle;
} edge_filter_t;

/* ── helpers ────────────────────────────────────────────────────────────── */

static void msleep(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

/*
 * cpu_usage()
 * Reads /proc/stat twice (delta between calls) and returns the %busy.
 * First call always returns 0.0 — give it one warm-up cycle.
 */
static float cpu_usage(void)
{
    static unsigned long long prev_idle = 0, prev_total = 0;

    FILE *f = fopen("/proc/stat", "r");
    if (!f) return 0.0f;

    unsigned long long u, n, s, idle, iow, irq, sirq, steal;
    int ok = fscanf(f, "cpu  %llu %llu %llu %llu %llu %llu %llu %llu",
                    &u, &n, &s, &idle, &iow, &irq, &sirq, &steal);
    fclose(f);
    if (ok != 8) return 0.0f;

    unsigned long long total_idle  = idle + iow;
    unsigned long long total       = u + n + s + idle + iow + irq + sirq + steal;
    float usage = 0.0f;

    if (prev_total > 0 && total > prev_total) {
        unsigned long long dtotal = total - prev_total;
        unsigned long long didle  = total_idle - prev_idle;
        usage = 100.0f * (1.0f - (float)didle / (float)dtotal);
        if (usage < 0.0f) usage = 0.0f;
        if (usage > 100.0f) usage = 100.0f;
    }

    prev_idle  = total_idle;
    prev_total = total;
    return usage;
}

/*
 * link_down()
 * Scans /sys/class/net/operstate
 * Returns 1 if ANY non-loopback interface is "down", 0 otherwise.
 */
static int link_down(void)
{
    DIR *d = opendir("/sys/class/net");
    if (!d) return 0;

    struct dirent *e;
    int found = 0;

    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.')              continue;
        if (strcmp(e->d_name, "lo") == 0)     continue;

        char path[256];
        snprintf(path, sizeof(path),
                 "/sys/class/net/%s/operstate", e->d_name);

        FILE *f = fopen(path, "r");
        if (!f) continue;

        char state[32] = {0};
        if (fgets(state, sizeof(state), f)) {
            state[strcspn(state, "\n")] = '\0';
            if (strcmp(state, "down") == 0) found = 1;
        }
        fclose(f);
        if (found) break;
    }

    closedir(d);
    return found;
}

/*
 * probe_server()
 * Runs:  ping -c PING_COUNT -W 1 <server_ip>
 * Parses the summary line to extract:
 *   *out_loss_pct    — packet loss percentage  (0–100)
 *   *out_latency_ms  — average RTT in ms       (0 if all lost)
 *
 * Falls back to loss=100 if ping is unavailable or all packets lost.
 */
static void probe_server(const char *server_ip,
                         float *out_loss_pct,
                         float *out_latency_ms)
{
    *out_loss_pct   = 100.0f;
    *out_latency_ms = 0.0f;

    char cmd[256];
    snprintf(cmd, sizeof(cmd),
             "ping -c %d -W 1 %s 2>/dev/null", PING_COUNT, server_ip);

    FILE *fp = popen(cmd, "r");
    if (!fp) return;

    char line[512];
    while (fgets(line, sizeof(line), fp)) {

        /* "N packets transmitted, M received, X% packet loss, ..." */
        float loss;
        if (sscanf(line,
                   "%*d packets transmitted, %*d received, %f%% packet loss",
                   &loss) == 1) {
            *out_loss_pct = loss;
        }

        /* "rtt min/avg/max/mdev = 0.111/0.222/0.333/0.055 ms" */
        float mn, avg, mx, mdev;
        if (sscanf(line,
                   "rtt min/avg/max/mdev = %f/%f/%f/%f ms",
                   &mn, &avg, &mx, &mdev) == 4) {
            *out_latency_ms = avg;
        }
    }
    pclose(fp);
}

/* ── event info strings ─────────────────────────────────────────────────── */

static const char *event_info_str(event_type_t t,
                                  float latency, float loss, float cpu)
{
    static char buf[MAX_EVENT_INFO];
    switch (t) {
        case EVT_LINK_FAILURE:
            snprintf(buf, sizeof(buf), "NIC operstate=down");
            break;
        case EVT_HIGH_LATENCY:
            snprintf(buf, sizeof(buf), "Avg RTT %.1f ms (thr %.0f ms)",
                     latency, LATENCY_THRESHOLD_MS);
            break;
        case EVT_PACKET_LOSS:
            snprintf(buf, sizeof(buf), "Loss %.0f%% (thr %.0f%%)",
                     loss, LOSS_THRESHOLD_PCT);
            break;
        case EVT_CPU_OVERLOAD:
            snprintf(buf, sizeof(buf), "CPU busy %.1f%% (thr %.0f%%)",
                     cpu, (float)CPU_THRESHOLD);
            break;
        default:
            snprintf(buf, sizeof(buf), "Unknown event");
            break;
    }
    return buf;
}

/* ── severity helpers ───────────────────────────────────────────────────── */

static uint16_t severity_for(event_type_t t,
                              float latency, float loss, float cpu)
{
    float ratio = 0.0f;
    switch (t) {
        case EVT_LINK_FAILURE:  return 5;   /* always critical */
        case EVT_HIGH_LATENCY:  ratio = latency / LATENCY_THRESHOLD_MS; break;
        case EVT_PACKET_LOSS:   ratio = loss    / LOSS_THRESHOLD_PCT;   break;
        case EVT_CPU_OVERLOAD:  ratio = cpu     / CPU_THRESHOLD;        break;
        default:                return 1;
    }
    /* map ratio to 1-5 */
    int sev = (int)(ratio * 2.5f);
    if (sev < 1) sev = 1;
    if (sev > 5) sev = 5;
    return (uint16_t)sev;
}

/* ═══════════════════════════════════════════════════════════════════════════
 * main
 * ═════════════════════════════════════════════════════════════════════════ */

int main(int argc, char *argv[])
{
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <server_ip> <port> <node_id>\n", argv[0]);
        fprintf(stderr, "  server_ip : LAN or public IP of the server machine\n");
        fprintf(stderr, "  port      : UDP port the server is bound to\n");
        fprintf(stderr, "  node_id   : unique name for this node (< %d chars)\n",
                MAX_NODE_ID);
        return 1;
    }

    const char *server_ip = argv[1];
    int         port      = atoi(argv[2]);
    const char *node_id   = argv[3];

    if (port <= 0 || port > 65535) {
        fprintf(stderr, "Port must be 1–65535\n"); return 1;
    }
    if (strlen(node_id) >= MAX_NODE_ID) {
        fprintf(stderr, "node_id must be < %d characters\n", MAX_NODE_ID);
        return 1;
    }

    /* ── UDP socket ───────────────────────────────────────────────────── */
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) { perror("socket"); return 1; }

    struct sockaddr_in server;
    memset(&server, 0, sizeof(server));
    server.sin_family = AF_INET;
    server.sin_port   = htons((uint16_t)port);
    if (inet_pton(AF_INET, server_ip, &server.sin_addr) != 1) {
        fprintf(stderr, "Invalid server IP: %s\n", server_ip);
        close(sock); return 1;
    }

    /* ── edge-filter table ────────────────────────────────────────────── */
    edge_filter_t filters[] = {
        { EVT_LINK_FAILURE, -DUPLICATE_WINDOW },
        { EVT_HIGH_LATENCY, -DUPLICATE_WINDOW },
        { EVT_PACKET_LOSS,  -DUPLICATE_WINDOW },
        { EVT_CPU_OVERLOAD, -DUPLICATE_WINDOW },
    };
    size_t filter_count = sizeof(filters) / sizeof(filters[0]);

    uint32_t seq   = 0;
    int      cycle = 0;

    printf("[%s] Starting — server %s:%d\n", node_id, server_ip, port);
    printf("[%s] Thresholds: CPU>%.0f%%  latency>%.0fms  loss>%.0f%%\n",
           node_id, (double)CPU_THRESHOLD,
           (double)LATENCY_THRESHOLD_MS,
           (double)LOSS_THRESHOLD_PCT);
    printf("[%s] Warming up CPU sampler…\n", node_id);
    cpu_usage();            /* first call always 0 — discard it             */
    msleep(500);

    /* ── main loop ────────────────────────────────────────────────────── */
    while (1) {
        cycle++;

        /* 1. Gather real measurements */
        float cpu_pct = cpu_usage();

        float loss_pct   = 0.0f;
        float latency_ms = 0.0f;
        probe_server(server_ip, &loss_pct, &latency_ms);

        int   is_link_down = link_down();

        printf("[%s] cycle=%d  cpu=%.1f%%  rtt=%.1fms  loss=%.0f%%  link=%s\n",
               node_id, cycle, cpu_pct, latency_ms, loss_pct,
               is_link_down ? "DOWN" : "up");

        /* 2. Decide which event (if any) to fire — priority order */
        event_type_t type = 0;   /* 0 = nothing to report */

        if (is_link_down)
            type = EVT_LINK_FAILURE;
        else if (loss_pct >= LOSS_THRESHOLD_PCT)
            type = EVT_PACKET_LOSS;
        else if (latency_ms >= LATENCY_THRESHOLD_MS)
            type = EVT_HIGH_LATENCY;
        else if (cpu_pct >= CPU_THRESHOLD)
            type = EVT_CPU_OVERLOAD;

        if (type == 0) {
            printf("[%s] cycle=%d — network and CPU healthy, nothing to report\n",
                   node_id, cycle);
            msleep(EVENT_INTERVAL_MS);
            continue;
        }

        /* 3. Edge filter — suppress duplicates within DUPLICATE_WINDOW cycles */
        int allow_send = 1;
        for (size_t i = 0; i < filter_count; i++) {
            if (filters[i].type != type) continue;
            if (cycle - filters[i].last_sent_cycle <= DUPLICATE_WINDOW) {
                allow_send = 0;
                printf("[%s] cycle=%d — FILTERED duplicate evt=%d "
                       "(last sent cycle=%d)\n",
                       node_id, cycle, type, filters[i].last_sent_cycle);
            } else {
                filters[i].last_sent_cycle = cycle;
            }
            break;
        }

        if (!allow_send) { msleep(EVENT_INTERVAL_MS); continue; }

        /* 4. Build and send the event message */
        seq++;
        event_msg_t msg;
        memset(&msg, 0, sizeof(msg));
        msg.seq        = seq;
        msg.ts_sec     = (uint32_t)time(NULL);
        msg.event_type = (uint16_t)type;
        msg.severity   = severity_for(type, latency_ms, loss_pct, cpu_pct);
        strncpy(msg.node_id, node_id,                           MAX_NODE_ID    - 1);
        strncpy(msg.info,
                event_info_str(type, latency_ms, loss_pct, cpu_pct),
                MAX_EVENT_INFO - 1);

        ssize_t sent = sendto(sock, &msg, sizeof(msg), 0,
                              (struct sockaddr *)&server, sizeof(server));
        if (sent < 0) {
            if (errno != EINTR) perror("sendto");
        } else {
            printf("[%s] cycle=%d seq=%-4u evt=%-2u sev=%u SENT — %s\n",
                   node_id, cycle, seq, type, msg.severity, msg.info);
        }

        msleep(EVENT_INTERVAL_MS);
    }

    close(sock);
    return 0;
}
