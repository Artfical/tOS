#include "udp.h"
#include "ip.h"
#include "net.h"
#include "string.h"
#include "memory.h"
#include "scheduler.h"
#include "wgtun.h"

typedef struct dgram {
    struct dgram *next;
    int      len;
    uint32_t src_ip;
    uint16_t src_port;
    uint8_t  data[];
} dgram_t;

typedef struct {
    int      used;
    uint16_t port;
    dgram_t *first, *last;                  /* what came and was not taken yet */
    uint32_t bytes;
    int      local_only;                    /* bound to 127.0.0.1: only this machine's programs reach it */
} udp_socket_t;

#define UDP_SOCKETS 64
#define UDP_QUEUE   (256u * 1024u)          /* bytes that wait for one socket at most (with DGRAM_COST for each); what comes then is lost, as UDP may be */
#define DGRAM_COST  256u
static udp_socket_t udp_sockets[UDP_SOCKETS];

void udp_init(void)
{
    for (int i = 0; i < UDP_SOCKETS; i++)
        udp_sockets[i].used = 0;
}

static udp_socket_t *of_port(uint16_t port)
{
    for (int i = 0; i < UDP_SOCKETS; i++) if (udp_sockets[i].used && udp_sockets[i].port == port) return &udp_sockets[i];
    return 0;
}

static dgram_t *take_first(udp_socket_t *u)
{
    dgram_t *d = u->first;
    if (!d) return 0;
    u->first = d->next;
    if (!u->first) u->last = 0;
    u->bytes -= (uint32_t)d->len + DGRAM_COST;
    return d;
}

static int udp_get(uint16_t port, uint8_t *resp, int max_len, uint32_t *src_ip, uint16_t *src_port, int keep)
{
    task_preempt_disable();
    udp_socket_t *u = of_port(port);
    dgram_t *d = u ? keep ? u->first : take_first(u) : 0;
    int n = -1;
    if (d) {
        n = d->len < max_len ? d->len : max_len;
        memcpy(resp, d->data, (size_t)n);
        if (src_ip) *src_ip = d->src_ip;
        if (src_port) *src_port = d->src_port;
    }
    task_preempt_enable();
    if (d && !keep) free(d);
    return n;
}

int udp_listen(uint16_t port, uint8_t *resp, int max_len, uint32_t *src_ip, uint16_t *src_port) { return udp_get(port, resp, max_len, src_ip, src_port, 0); }
int udp_peek(uint16_t port, uint8_t *resp, int max_len, uint32_t *src_ip, uint16_t *src_port) { return udp_get(port, resp, max_len, src_ip, src_port, 1); }

/* a datagram waiting on the port? (without taking it) */
int udp_has_data(uint16_t port)
{
    task_preempt_disable();
    udp_socket_t *u = of_port(port);
    int n = u && u->first ? u->first->len : -1;
    task_preempt_enable();
    return n;
}

int udp_port_open(uint16_t port) { return of_port(port) != 0; }

static void empty(udp_socket_t *u)
{
    task_preempt_disable();
    dgram_t *d = u->first;
    u->first = u->last = 0;
    u->bytes = 0;
    task_preempt_enable();
    while (d) { dgram_t *n = d->next; free(d); d = n; }
}

void udp_close(uint16_t port)
{
    udp_socket_t *u = of_port(port);
    if (!u) return;
    empty(u);
    u->used = 0;
}

int udp_open(uint16_t port)
{
    udp_socket_t *u = of_port(port);
    if (u) return (int)(u - udp_sockets);                /* the one there is (dns_resolve() opens the same port again and again) */
    for (int i = 0; i < UDP_SOCKETS; i++) {
        if (udp_sockets[i].used) continue;
        memset(&udp_sockets[i], 0, sizeof(udp_sockets[i]));
        udp_sockets[i].port = port;
        udp_sockets[i].used = 1;
        return i;
    }
    return -1;
}

void udp_local_only(uint16_t port) { udp_socket_t *u = of_port(port); if (u) u->local_only = 1; }

/* The UDP checksum over the IPv4 pseudo-header (addresses in network order as they sit in the
 * packet) and the segment. Everything is read a byte at a time: the pseudo-header used to be a
 * struct read through a uint16_t pointer, and GCC 13 (the one CI builds releases with) was
 * entitled to drop the address stores before that read -- every DNS query from a released
 * kernel went out with a checksum made from zero addresses and was thrown away. */
static uint16_t udp_checksum(uint32_t src, uint32_t dst, const void *udp_seg, int seg_len)
{
    uint8_t ph[12];
    memcpy(ph, &src, 4);
    memcpy(ph + 4, &dst, 4);
    ph[8] = 0;
    ph[9] = IPPROTO_UDP;
    ph[10] = (uint8_t)(seg_len >> 8);
    ph[11] = (uint8_t)seg_len;
    uint32_t sum = 0;
    for (int i = 0; i < 12; i += 2) sum += (uint32_t)ph[i] << 8 | ph[i + 1];
    const uint8_t *p = (const uint8_t *)udp_seg;
    for (int i = 0; i + 1 < seg_len; i += 2) sum += (uint32_t)p[i] << 8 | p[i + 1];
    /* a trailing odd byte is padded with an implicit zero low byte */
    if (seg_len & 1) sum += (uint32_t)p[seg_len - 1] << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return htons(sum == 0 ? 0xFFFF : ~sum & 0xFFFF);
}

int udp_send(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port, void *data, int len)
{
    if (len < 0 || len > IP_MAX_PAYLOAD - (int)sizeof(udp_hdr_t)) return IP_ERR_TOOBIG;
    int total = sizeof(udp_hdr_t) + len;
    uint8_t *buf = (uint8_t *)malloc(total);
    if (!buf) return IP_ERR_NOMEM; /* same class of failure as ip_send()'s own OOM check */

    udp_hdr_t *udp = (udp_hdr_t *)buf;
    udp->src_port = htons(src_port);
    udp->dst_port = htons(dst_port);
    udp->length = htons(total);
    udp->checksum = 0;
    memcpy(buf + sizeof(udp_hdr_t), data, len);

    udp->checksum = udp_checksum(ip_is_loopback(dst_ip) ? ip_loopback_addr() : net_ip, dst_ip, buf, total);

    int r = ip_send(dst_ip, IPPROTO_UDP, buf, total);
    free(buf);
    return r;
}

#define UDP_MAX_DATAGRAM 65507   /* 65535 - 20 (IPv4) - 8 (UDP) */

void udp_handle(ip_hdr_t *ip, void *pkt, int len)
{
    if (len < (int)sizeof(udp_hdr_t)) return;
    udp_hdr_t *udp = (udp_hdr_t *)pkt;
    /* The UDP length field is attacker-controlled: it must cover at least
     * the header and not claim more than the IP layer delivered. Anything
     * past it (e.g. Ethernet padding) is not payload. */
    int ulen = ntohs(udp->length);
    if (ulen < (int)sizeof(udp_hdr_t) || ulen > len) return;
    int data_len = ulen - (int)sizeof(udp_hdr_t);
    if (data_len > UDP_MAX_DATAGRAM) return;
    uint16_t dst_port = ntohs(udp->dst_port);

    /* A non-zero UDP checksum is verified (0 means the sender did not compute one,
     * which IPv4 allows). It was never checked, so datagrams damaged in transit
     * were handed to DNS, the tunnel and applications as if intact. */
    if (udp->checksum != 0) {
        uint8_t *copy = (uint8_t *)malloc((size_t)ulen);
        if (!copy) return;
        memcpy(copy, pkt, (size_t)ulen);
        ((udp_hdr_t *)copy)->checksum = 0;
        uint16_t want = udp_checksum(ip->src_ip, ip->dst_ip, copy, ulen);
        free(copy);
        if (want != udp->checksum) return;
    }

    /* datagrams for an encrypted tunnel's local port belong to the tunnel (they
     * were never handed to wgtun_rx(): the tunnel could not receive anything) */
    if (wgtun_owns_port(dst_port)) {
        wgtun_rx(ip->src_ip, ntohs(udp->src_port), (const uint8_t *)pkt + sizeof(udp_hdr_t), data_len);
        return;
    }

    udp_socket_t *u = of_port(dst_port);
    if (!u || (u->local_only && !ip_is_loopback(ip->src_ip)) || u->bytes + (uint32_t)data_len + DGRAM_COST > UDP_QUEUE) return;
    dgram_t *d = malloc(sizeof(*d) + (size_t)data_len);
    if (!d) return;
    d->next = 0;
    d->len = data_len;
    d->src_ip = ip->src_ip;
    d->src_port = ntohs(udp->src_port);
    memcpy(d->data, (uint8_t *)pkt + sizeof(udp_hdr_t), (size_t)data_len);
    task_preempt_disable();
    int there = u->used && u->port == dst_port;
    if (there) {
        if (u->last) u->last->next = d; else u->first = d;
        u->last = d;
        u->bytes += (uint32_t)data_len + DGRAM_COST;
    }
    task_preempt_enable();
    if (!there) free(d);
}

/* Read-only query API for Network Monitor */
int udp_get_sockets(udp_sock_info_t *out, int max)
{
    int n = 0, i;
    for (i = 0; i < UDP_SOCKETS && n < max; i++) {
        if (!udp_sockets[i].used) continue;
        out[n].port     = udp_sockets[i].port;
        out[n].has_data = udp_sockets[i].first != 0;
        n++;
    }
    return n;
}
