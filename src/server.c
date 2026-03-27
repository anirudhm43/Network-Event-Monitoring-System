/*
 * server.c  —  Network Event Monitoring Server
 *
 * Two services run in the same process via pthreads:
 *
 *   1. UDP receiver   (existing logic)    — port given as argv[1]  (e.g. 9090)
 *   2. HTTP dashboard (new)               — HTTP_PORT              (default 8080)
 *
 * Open  http://<server_ip>:8080  in any browser to see the live dashboard.
 * The dashboard polls  /api/stats  every 2 s for fresh JSON data.
 */

#define _POSIX_C_SOURCE 200112L

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "common.h"

/* ── tunables ───────────────────────────────────────────────────────────── */
#define MAX_NODES   64
#define LOG_RING    128
#define HTTP_PORT   8080
#define JSON_BUF    131072   /* 128 KB – enough for 64 nodes + 128 events   */
#define HTTP_BUF    4096

/* ── data structures ────────────────────────────────────────────────────── */
typedef struct {
    char     node_id[MAX_NODE_ID];
    uint32_t last_seq;
    uint64_t received;
    uint64_t missing;
} node_stat_t;

/* Structured log entry – used for both terminal and JSON output */
typedef struct {
    char     timebuf[32];
    uint32_t seq;
    char     node_id[MAX_NODE_ID];
    char     event_type[20];
    uint16_t severity;
    char     info[MAX_EVENT_INFO];
    int      valid;
} log_entry_t;

/* ── global shared state ────────────────────────────────────────────────── */
static node_stat_t     nodes[MAX_NODES];
static size_t          node_count = 0;
static log_entry_t     log_ring[LOG_RING];
static size_t          log_head   = 0;
static pthread_mutex_t data_lock  = PTHREAD_MUTEX_INITIALIZER;

/* ═══════════════════════════════════════════════════════════════════════════
 * Shared helpers  (caller must already hold data_lock)
 * ═════════════════════════════════════════════════════════════════════════ */

static node_stat_t *get_node(const char *node_id)
{
    for (size_t i = 0; i < node_count; i++)
        if (strncmp(nodes[i].node_id, node_id, MAX_NODE_ID) == 0)
            return &nodes[i];
    if (node_count >= MAX_NODES) return NULL;
    node_stat_t *n = &nodes[node_count++];
    memset(n, 0, sizeof(*n));
    strncpy(n->node_id, node_id, MAX_NODE_ID - 1);
    return n;
}

static const char *event_type_str(uint16_t t)
{
    switch (t) {
        case EVT_LINK_FAILURE: return "LINK_FAILURE";
        case EVT_HIGH_LATENCY: return "HIGH_LATENCY";
        case EVT_PACKET_LOSS:  return "PACKET_LOSS";
        case EVT_CPU_OVERLOAD: return "CPU_OVERLOAD";
        default:               return "UNKNOWN";
    }
}

static void add_log(const log_entry_t *e)
{
    log_ring[log_head] = *e;
    log_ring[log_head].valid = 1;
    log_head = (log_head + 1) % LOG_RING;
}

/* ═══════════════════════════════════════════════════════════════════════════
 * Terminal dashboard  (legacy – still refreshes on every UDP event)
 * ═════════════════════════════════════════════════════════════════════════ */
static void print_dashboard(void)
{
    fputs("\033[H\033[2J", stdout);
    printf("╔══════════════════════════════════════════════════════════╗\n");
    printf("║      Network Event Monitoring Server  (UDP / POSIX)      ║\n");
    printf("╚══════════════════════════════════════════════════════════╝\n\n");
    printf(" Active nodes: %zu     Web dashboard → http://localhost:%d\n\n",
           node_count, HTTP_PORT);

    printf(" %-14s  %-10s  %-10s  %-8s  %-10s\n",
           "Node", "Received", "Missing", "Loss%", "LastSeq");
    printf(" %s\n", "------------------------------------------------------------");
    for (size_t i = 0; i < node_count; i++) {
        double loss = 0.0;
        uint64_t total = nodes[i].received + nodes[i].missing;
        if (total > 0) loss = 100.0 * nodes[i].missing / total;
        printf(" %-14s  %-10lu  %-10lu  %-8.1f  %-10u\n",
               nodes[i].node_id,
               (unsigned long)nodes[i].received,
               (unsigned long)nodes[i].missing,
               loss,
               nodes[i].last_seq);
    }

    printf("\n Recent Events (last %d):\n", LOG_RING);
    printf(" %s\n", "------------------------------------------------------------");
    for (size_t i = 0; i < LOG_RING; i++) {
        size_t idx = (log_head + i) % LOG_RING;
        if (!log_ring[idx].valid) continue;
        printf(" %s | seq=%-5u | %-14s | %-12s | sev=%u | %s\n",
               log_ring[idx].timebuf,
               log_ring[idx].seq,
               log_ring[idx].node_id,
               log_ring[idx].event_type,
               log_ring[idx].severity,
               log_ring[idx].info);
    }
}

/* ═══════════════════════════════════════════════════════════════════════════
 * JSON builder  (acquires / releases data_lock internally)
 * ═════════════════════════════════════════════════════════════════════════ */

/* Escape a C string for use inside a JSON string value */
static void json_str(const char *src, char *dst, size_t dstsz)
{
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 6 < dstsz; i++) {
        unsigned char c = (unsigned char)src[i];
        if      (c == '"')  { dst[j++] = '\\'; dst[j++] = '"';  }
        else if (c == '\\') { dst[j++] = '\\'; dst[j++] = '\\'; }
        else if (c < 0x20)  { /* skip control chars */ }
        else                { dst[j++] = (char)c; }
    }
    dst[j] = '\0';
}

static char *build_json(void)
{
    char *buf = malloc(JSON_BUF);
    if (!buf) return NULL;

    size_t pos = 0;

    pthread_mutex_lock(&data_lock);

    /* totals */
    uint64_t total_recv = 0, total_miss = 0;
    for (size_t i = 0; i < node_count; i++) {
        total_recv += nodes[i].received;
        total_miss += nodes[i].missing;
    }

    pos += (size_t)snprintf(buf + pos, JSON_BUF - pos,
        "{\"node_count\":%zu,"
        "\"total_received\":%llu,"
        "\"total_missing\":%llu,"
        "\"nodes\":[",
        node_count,
        (unsigned long long)total_recv,
        (unsigned long long)total_miss);

    for (size_t i = 0; i < node_count; i++) {
        char eid[MAX_NODE_ID * 2];
        json_str(nodes[i].node_id, eid, sizeof(eid));
        double loss = 0.0;
        uint64_t tot = nodes[i].received + nodes[i].missing;
        if (tot > 0) loss = 100.0 * (double)nodes[i].missing / (double)tot;
        pos += (size_t)snprintf(buf + pos, JSON_BUF - pos,
            "%s{\"node_id\":\"%s\","
            "\"received\":%llu,\"missing\":%llu,"
            "\"loss_pct\":%.1f,\"last_seq\":%u}",
            i > 0 ? "," : "",
            eid,
            (unsigned long long)nodes[i].received,
            (unsigned long long)nodes[i].missing,
            loss,
            nodes[i].last_seq);
    }

    pos += (size_t)snprintf(buf + pos, JSON_BUF - pos, "],\"events\":[");

    int first = 1;
    for (size_t i = 0; i < LOG_RING; i++) {
        size_t idx = (log_head + i) % LOG_RING;
        if (!log_ring[idx].valid) continue;

        char enode[MAX_NODE_ID * 2];
        char einfo[MAX_EVENT_INFO * 2];
        char etype[40];
        json_str(log_ring[idx].node_id,    enode, sizeof(enode));
        json_str(log_ring[idx].info,       einfo, sizeof(einfo));
        json_str(log_ring[idx].event_type, etype, sizeof(etype));

        pos += (size_t)snprintf(buf + pos, JSON_BUF - pos,
            "%s{\"time\":\"%s\",\"seq\":%u,"
            "\"node_id\":\"%s\",\"type\":\"%s\","
            "\"severity\":%u,\"info\":\"%s\"}",
            first ? "" : ",",
            log_ring[idx].timebuf,
            log_ring[idx].seq,
            enode, etype,
            log_ring[idx].severity,
            einfo);
        first = 0;
    }

    pos += (size_t)snprintf(buf + pos, JSON_BUF - pos, "]}");

    pthread_mutex_unlock(&data_lock);
    return buf;
}

/* ═══════════════════════════════════════════════════════════════════════════
 * HTTP request handler  (one connection at a time – enough for a dashboard)
 * ═════════════════════════════════════════════════════════════════════════ */
static void handle_http(int cfd)
{
    char req[HTTP_BUF];
    ssize_t n = recv(cfd, req, sizeof(req) - 1, 0);
    if (n <= 0) { close(cfd); return; }
    req[n] = '\0';

    char method[16], path[256];
    if (sscanf(req, "%15s %255s", method, path) != 2) {
        close(cfd); return;
    }

    if (strcmp(path, "/api/stats") == 0) {
        /* ── JSON API ── */
        char *json = build_json();
        if (!json) {
            const char *e = "HTTP/1.0 500 Internal Server Error\r\n\r\nOOM\n";
            send(cfd, e, strlen(e), 0);
            close(cfd); return;
        }
        char hdr[256];
        int hlen = snprintf(hdr, sizeof(hdr),
            "HTTP/1.0 200 OK\r\n"
            "Content-Type: application/json\r\n"
            "Access-Control-Allow-Origin: *\r\n"
            "Content-Length: %zu\r\n"
            "Connection: close\r\n\r\n",
            strlen(json));
        send(cfd, hdr, (size_t)hlen, 0);
        send(cfd, json, strlen(json), 0);
        free(json);

    } else if (strcmp(path, "/") == 0 ||
               strcmp(path, "/index.html") == 0) {
        /* ── Serve dashboard.html from current working directory ── */
        FILE *f = fopen("dashboard.html", "rb");
        if (!f) {
            const char *body =
                "<html><body>"
                "<h2>dashboard.html not found</h2>"
                "<p>Run the server from the project root directory "
                "where dashboard.html lives.</p>"
                "</body></html>";
            char hdr[256];
            int hlen = snprintf(hdr, sizeof(hdr),
                "HTTP/1.0 404 Not Found\r\n"
                "Content-Type: text/html\r\n"
                "Content-Length: %zu\r\n\r\n", strlen(body));
            send(cfd, hdr, (size_t)hlen, 0);
            send(cfd, body, strlen(body), 0);
        } else {
            fseek(f, 0, SEEK_END);
            long fsz = ftell(f);
            fseek(f, 0, SEEK_SET);
            char *fbuf = malloc((size_t)fsz);
            if (fbuf && fread(fbuf, 1, (size_t)fsz, f) == (size_t)fsz) {
                char hdr[256];
                int hlen = snprintf(hdr, sizeof(hdr),
                    "HTTP/1.0 200 OK\r\n"
                    "Content-Type: text/html\r\n"
                    "Content-Length: %ld\r\n"
                    "Connection: close\r\n\r\n", fsz);
                send(cfd, hdr, (size_t)hlen, 0);
                send(cfd, fbuf, (size_t)fsz, 0);
                free(fbuf);
            }
            fclose(f);
        }

    } else {
        const char *r =
            "HTTP/1.0 404 Not Found\r\n"
            "Content-Length: 9\r\n\r\nNot Found";
        send(cfd, r, strlen(r), 0);
    }

    close(cfd);
}

/* ── HTTP listen thread ─────────────────────────────────────────────────── */
static void *http_thread(void *arg)
{
    (void)arg;

    int lsock = socket(AF_INET, SOCK_STREAM, 0);
    if (lsock < 0) { perror("[http] socket"); return NULL; }

    int yes = 1;
    setsockopt(lsock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons(HTTP_PORT);

    if (bind(lsock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("[http] bind"); close(lsock); return NULL;
    }
    if (listen(lsock, 8) < 0) {
        perror("[http] listen"); close(lsock); return NULL;
    }

    fprintf(stderr, "[server] Web dashboard ready → http://localhost:%d\n",
            HTTP_PORT);

    while (1) {
        struct sockaddr_in cli;
        socklen_t clen = sizeof(cli);
        int cfd = accept(lsock, (struct sockaddr *)&cli, &clen);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            perror("[http] accept");
            continue;
        }
        handle_http(cfd);   /* synchronous – fine for a polling dashboard */
    }

    close(lsock);
    return NULL;
}

/* ═══════════════════════════════════════════════════════════════════════════
 * main
 * ═════════════════════════════════════════════════════════════════════════ */
int main(int argc, char *argv[])
{
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <udp_port>\n", argv[0]);
        return 1;
    }

    int port = atoi(argv[1]);
    if (port <= 0 || port > 65535) {
        fprintf(stderr, "Port must be 1-65535\n"); return 1;
    }

    /* ── Spawn HTTP dashboard thread ──────────────────────────────────── */
    pthread_t http_tid;
    if (pthread_create(&http_tid, NULL, http_thread, NULL) != 0) {
        perror("pthread_create"); return 1;
    }
    pthread_detach(http_tid);

    /* ── UDP socket ────────────────────────────────────────────────────── */
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) { perror("socket"); return 1; }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons((uint16_t)port);

    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind"); close(sock); return 1;
    }

    printf("[server] UDP port %d – waiting for events...\n", port);
    printf("[server] Web dashboard → http://localhost:%d\n\n", HTTP_PORT);

    /* ── UDP receive loop ─────────────────────────────────────────────── */
    while (1) {
        struct sockaddr_in src;
        socklen_t srclen = sizeof(src);
        event_msg_t msg;

        ssize_t n = recvfrom(sock, &msg, sizeof(msg), 0,
                             (struct sockaddr *)&src, &srclen);
        if (n < 0) {
            if (errno == EINTR) continue;
            perror("recvfrom"); continue;
        }
        if ((size_t)n < sizeof(event_msg_t)) {
            fprintf(stderr, "[server] Short datagram (%zd bytes) – discarded\n", n);
            continue;
        }

        /* Safety: guarantee null termination of received strings */
        msg.node_id[MAX_NODE_ID   - 1] = '\0';
        msg.info   [MAX_EVENT_INFO - 1] = '\0';

        pthread_mutex_lock(&data_lock);

        node_stat_t *node = get_node(msg.node_id);
        if (!node) {
            pthread_mutex_unlock(&data_lock);
            fprintf(stderr,
                    "[server] Node table full – datagram from '%s' dropped\n",
                    msg.node_id);
            continue;
        }

        /* Sequence-gap detection */
        if (node->last_seq != 0 && msg.seq > node->last_seq + 1) {
            uint32_t gap = msg.seq - node->last_seq - 1;
            node->missing += gap;
            fprintf(stderr,
                    "[server] Gap on '%s': expected %u got %u (%u lost)\n",
                    msg.node_id, node->last_seq + 1, msg.seq, gap);
        }
        if (msg.seq > node->last_seq) node->last_seq = msg.seq;
        node->received++;

        /* Build structured log entry */
        log_entry_t entry;
        memset(&entry, 0, sizeof(entry));
        entry.seq      = msg.seq;
        entry.severity = msg.severity;
        entry.valid    = 1;
        strncpy(entry.node_id,    msg.node_id,
                MAX_NODE_ID    - 1);
        strncpy(entry.info,       msg.info,
                MAX_EVENT_INFO - 1);
        strncpy(entry.event_type, event_type_str(msg.event_type),
                sizeof(entry.event_type) - 1);

        time_t t = (time_t)msg.ts_sec;
        struct tm tm_info;
        localtime_r(&t, &tm_info);
        strftime(entry.timebuf, sizeof(entry.timebuf), "%H:%M:%S", &tm_info);

        add_log(&entry);
        print_dashboard();   /* refresh terminal view too */

        pthread_mutex_unlock(&data_lock);
    }

    close(sock);
    return 0;
}
