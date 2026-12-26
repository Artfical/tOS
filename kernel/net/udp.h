#ifndef UDP_H
#define UDP_H

#include <stdint.h>
#include "ip.h"

typedef struct {
    uint16_t src_port;
    uint16_t dst_port;
    uint16_t length;
    uint16_t checksum;
} __attribute__((packed)) udp_hdr_t;

int  udp_open(uint16_t port);
void udp_close(uint16_t port);
void udp_local_only(uint16_t port);             /* only datagrams from this machine */
int  udp_has_data(uint16_t port);
int  udp_port_open(uint16_t port);              /* someone has it open already */
int  udp_send(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port, void *data, int len);
void udp_handle(ip_hdr_t *ip, void *pkt, int len);
int  udp_peek(uint16_t port, uint8_t *resp, int max_len, uint32_t *src_ip, uint16_t *src_port);     /* (it stays) */
int  udp_listen(uint16_t port, uint8_t *resp, int max_len, uint32_t *src_ip, uint16_t *src_port);

/* Read-only query API (for Network Monitor GUI) */
typedef struct { uint16_t port; int has_data; } udp_sock_info_t;
int udp_get_sockets(udp_sock_info_t *out, int max);

#endif
