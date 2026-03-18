

#include <arpa/inet.h>   
#include <errno.h>       
#include <netinet/in.h>  
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>        
#include <unistd.h>      

#include "common.h"


#define EVENT_INTERVAL_MS 800


#define LOSS_SIM_PCT 10   


#define DUPLICATE_WINDOW 5




typedef struct {
    event_type_t type;          
    int          last_sent_cycle; 
} edge_filter_t;






static void msleep(int ms) {
    struct timespec ts;
    ts.tv_sec  = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}


static event_type_t detect_event(void) {
    int r = rand() % 100;
    if (r <  20) return EVT_LINK_FAILURE;
    if (r <  50) return EVT_HIGH_LATENCY;
    if (r <  80) return EVT_PACKET_LOSS;
    if (r <  90) return EVT_CPU_OVERLOAD;
    return EVT_UNKNOWN;
}


static const char *event_info_str(event_type_t t) {
    switch (t) {
        case EVT_LINK_FAILURE: return "Link failure detected";
        case EVT_HIGH_LATENCY: return "High latency threshold breached";
        case EVT_PACKET_LOSS:  return "Packet loss alert";
        case EVT_CPU_OVERLOAD: return "CPU overload threshold breached";
        default:               return "Unknown event";
    }
}




int main(int argc, char *argv[]) {
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <server_ip> <port> <node_id>\n", argv[0]);
        return 1;
    }

    const char *server_ip = argv[1];
    int         port      = atoi(argv[2]);
    const char *node_id   = argv[3];

    if (port <= 0 || port > 65535) {
        fprintf(stderr, "Port must be 1–65535\n");
        return 1;
    }
    if (strlen(node_id) >= MAX_NODE_ID) {
        fprintf(stderr, "node_id must be < %d characters\n", MAX_NODE_ID);
        return 1;
    }

    
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) { perror("socket"); return 1; }

    
    struct sockaddr_in server;
    memset(&server, 0, sizeof(server));
    server.sin_family = AF_INET;
    server.sin_port   = htons((uint16_t)port);
    if (inet_pton(AF_INET, server_ip, &server.sin_addr) != 1) {
        fprintf(stderr, "Invalid server IP: %s\n", server_ip);
        close(sock);
        return 1;
    }

    
    srand((unsigned int)(time(NULL) ^ (unsigned int)getpid()));

    
    edge_filter_t filters[] = {
        { EVT_LINK_FAILURE, -DUPLICATE_WINDOW },
        { EVT_HIGH_LATENCY, -DUPLICATE_WINDOW },
        { EVT_PACKET_LOSS,  -DUPLICATE_WINDOW },
        { EVT_CPU_OVERLOAD, -DUPLICATE_WINDOW },
        { EVT_UNKNOWN,      -DUPLICATE_WINDOW }
    };
    size_t filter_count = sizeof(filters) / sizeof(filters[0]);

    
    uint32_t seq   = 0;
    int      cycle = 0;   

    printf("[%s] Starting – reporting to %s:%d\n", node_id, server_ip, port);

    
    
    
    while (1) {
        cycle++;

        
        event_type_t type = detect_event();

        
        
        int allow_send = 1;
        for (size_t i = 0; i < filter_count; i++) {
            if (filters[i].type == type) {
                if (cycle - filters[i].last_sent_cycle <= DUPLICATE_WINDOW) {
                    
                    allow_send = 0;
                    printf("[%s] cycle=%d – FILTERED duplicate %d (last sent cycle=%d)\n",
                           node_id, cycle, type, filters[i].last_sent_cycle);
                } else {
                    
                    filters[i].last_sent_cycle = cycle;
                }
                break;
            }
        }

        if (!allow_send) {
            msleep(EVENT_INTERVAL_MS);
            continue;
        }

        
        
        seq++;
        if ((rand() % 100) < LOSS_SIM_PCT) {
            printf("[%s] cycle=%d seq=%u – SIMULATED LOSS (dropped before send)\n",
                   node_id, cycle, seq);
            msleep(EVENT_INTERVAL_MS);
            continue;   
        }

        
        event_msg_t msg;
        memset(&msg, 0, sizeof(msg));
        msg.seq        = seq;
        msg.ts_sec     = (uint32_t)time(NULL);         
        msg.event_type = (uint16_t)type;
        msg.severity   = (uint16_t)(1 + (rand() % 5)); 
        strncpy(msg.node_id, node_id,              MAX_NODE_ID   - 1);
        strncpy(msg.info,    event_info_str(type),  MAX_EVENT_INFO - 1);

        
        ssize_t sent = sendto(sock, &msg, sizeof(msg), 0,
                              (struct sockaddr *)&server, sizeof(server));
        if (sent < 0) {
            if (errno != EINTR)
                perror("sendto");  
        } else {
            printf("[%s] cycle=%d seq=%-4u type=%-2u sev=%u SENT\n",
                   node_id, cycle, seq, type, msg.severity);
        }

        msleep(EVENT_INTERVAL_MS);
    }

    close(sock);
    return 0;
}
