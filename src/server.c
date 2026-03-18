

#include <arpa/inet.h>   
#include <errno.h>       
#include <netinet/in.h>  
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>        
#include <unistd.h>      

#include "common.h"


#define MAX_NODES 64


#define LOG_RING 128






typedef struct {
    char     node_id[MAX_NODE_ID]; 
    uint32_t last_seq;             
    uint64_t received;             
    uint64_t missing;              
} node_stat_t;

typedef struct {
    char line[256];   
} log_entry_t;


static node_stat_t nodes[MAX_NODES];
static size_t      node_count = 0;
static log_entry_t log_ring[LOG_RING];
static size_t      log_head  = 0;   




static node_stat_t *get_node(const char *node_id) {
    
    for (size_t i = 0; i < node_count; i++) {
        if (strncmp(nodes[i].node_id, node_id, MAX_NODE_ID) == 0)
            return &nodes[i];
    }
    
    if (node_count < MAX_NODES) {
        
        memcpy(nodes[node_count].node_id, node_id, MAX_NODE_ID - 1);
        nodes[node_count].node_id[MAX_NODE_ID - 1] = '\0';
        nodes[node_count].last_seq = 0;
        nodes[node_count].received = 0;
        nodes[node_count].missing  = 0;
        node_count++;
        return &nodes[node_count - 1];
    }
    return NULL; 
}




static const char *event_type_str(uint16_t t) {
    switch (t) {
        case EVT_LINK_FAILURE: return "LINK_FAILURE";
        case EVT_HIGH_LATENCY: return "HIGH_LATENCY";
        case EVT_PACKET_LOSS:  return "PACKET_LOSS ";
        case EVT_CPU_OVERLOAD: return "CPU_OVERLOAD";
        default:               return "UNKNOWN     ";
    }
}





static void add_log(const char *line) {
    size_t cap = sizeof(log_ring[log_head].line) - 1;
    memcpy(log_ring[log_head].line, line, cap);
    log_ring[log_head].line[cap] = '\0';
    log_head = (log_head + 1) % LOG_RING;  
}





static void print_dashboard(void) {
    
    fputs("\033[H\033[2J", stdout);
    printf("╔══════════════════════════════════════════════════════════╗\n");
    printf("║      Network Event Monitoring Server  (UDP / POSIX)      ║\n");
    printf("╚══════════════════════════════════════════════════════════╝\n\n");

    
    printf(" Active nodes: %zu\n\n", node_count);
    printf(" %-14s  %-10s  %-10s  %-10s\n",
           "Node", "Received", "Missing", "LastSeq");
    printf(" %s\n", "------------------------------------------------------");
    for (size_t i = 0; i < node_count; i++) {
        
        printf(" %-14s  %-10lu  %-10lu  %-10u\n",
               nodes[i].node_id,
               (unsigned long)nodes[i].received,
               (unsigned long)nodes[i].missing,
               nodes[i].last_seq);
    }

    
    printf("\n Recent Events (last %d):\n", LOG_RING);
    printf(" %s\n", "------------------------------------------------------");
    for (size_t i = 0; i < LOG_RING; i++) {
        
        size_t idx = (log_head + i) % LOG_RING;
        if (log_ring[idx].line[0] != '\0')
            printf(" %s\n", log_ring[idx].line);
    }
}




int main(int argc, char *argv[]) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <port>\n", argv[0]);
        return 1;
    }

    int port = atoi(argv[1]);
    if (port <= 0 || port > 65535) {
        fprintf(stderr, "Port must be 1–65535\n");
        return 1;
    }

    
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) { perror("socket"); return 1; }

    
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons((uint16_t)port);

    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close(sock);
        return 1;
    }

    printf("[server] Bound to UDP port %d – waiting for events...\n", port);

    
    
    
    while (1) {
        struct sockaddr_in src;           
        socklen_t srclen = sizeof(src);
        event_msg_t msg;

        
        ssize_t n = recvfrom(sock, &msg, sizeof(msg), 0,
                             (struct sockaddr *)&src, &srclen);

        
        if (n < 0) {
            if (errno == EINTR) continue;    
            perror("recvfrom");              
            continue;
        }

        
        if ((size_t)n < sizeof(event_msg_t)) {
            fprintf(stderr, "[server] Short datagram (%zd bytes) – discarded\n", n);
            continue;
        }

        
        node_stat_t *node = get_node(msg.node_id);
        if (!node) {
            fprintf(stderr, "[server] Node table full – datagram from '%s' dropped\n",
                    msg.node_id);
            continue;
        }

        
        if (node->last_seq != 0) {
            if (msg.seq > node->last_seq + 1) {
                uint32_t gap = msg.seq - node->last_seq - 1;
                node->missing += gap;
                fprintf(stderr,
                        "[server] Gap on node '%s': expected seq %u, got %u (%u lost)\n",
                        msg.node_id, node->last_seq + 1, msg.seq, gap);
            }
            
        }
        if (msg.seq > node->last_seq)
            node->last_seq = msg.seq;
        node->received++;

        
        char timebuf[32];
        time_t t = (time_t)msg.ts_sec;  
        struct tm tm_info;
        localtime_r(&t, &tm_info);       
        strftime(timebuf, sizeof(timebuf), "%H:%M:%S", &tm_info);

        
        char line[256];
        snprintf(line, sizeof(line),
                 "%s | seq=%-5u | %-14s | %s | sev=%u | %s",
                 timebuf, msg.seq, msg.node_id,
                 event_type_str(msg.event_type),
                 msg.severity, msg.info);
        add_log(line);

        
        print_dashboard();
    }

    
    close(sock);
    return 0;
}
