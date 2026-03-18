

#ifndef COMMON_H
#define COMMON_H


#include <stdint.h>


#define MAX_NODE_ID   32
#define MAX_EVENT_INFO 64


typedef struct {
    uint32_t seq;                
    uint32_t ts_sec;             
    uint16_t event_type;         
    uint16_t severity;           
    char     node_id[MAX_NODE_ID];  
    char     info[MAX_EVENT_INFO];  
} event_msg_t;


typedef enum {
    EVT_LINK_FAILURE = 1,
    EVT_HIGH_LATENCY = 2,
    EVT_PACKET_LOSS  = 3,
    EVT_CPU_OVERLOAD = 4,
    EVT_UNKNOWN      = 99
} event_type_t;

#endif 
